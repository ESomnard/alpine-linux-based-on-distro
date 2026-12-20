"""
Plume Convert — documents texte sans LibreOffice : DOCX, ODT, RTF, TXT, HTML (et PDF en sortie).

Chaque format est lu vers un petit modèle commun (paragraphes, titres, listes, tableaux, images,
gras/italique/couleurs/liens), puis réécrit dans le format voulu. On garde le contenu et la mise en
forme courante ; les mises en page complexes (colonnes, zones de texte flottantes, notes de bas de
page, en-têtes) ne sont pas reprises.
"""
import base64
import io
import os
import re
import zipfile
import xml.etree.ElementTree as ET
from dataclasses import dataclass, field
from html.parser import HTMLParser
from xml.sax.saxutils import escape, quoteattr

import gi

gi.require_version("GdkPixbuf", "2.0")
gi.require_version("Pango", "1.0")
gi.require_version("PangoCairo", "1.0")
from gi.repository import GdkPixbuf, GLib

from pdf_odt import Erreur


# ------------------------------------------------------------------ le modèle

@dataclass
class Image:
    donnees: bytes
    ext: str  # png, jpeg ou gif
    largeur: float  # points
    hauteur: float


@dataclass
class Run:
    texte: str = ""
    gras: bool = False
    ital: bool = False
    soul: bool = False
    barre: bool = False
    taille: float = None
    couleur: str = None  # "RRGGBB"
    police: str = None
    lien: str = None
    image: Image = None
    pos: int = 0  # 1 exposant, -1 indice

    def style(self):
        return (self.gras, self.ital, self.soul, self.barre, self.taille, self.couleur, self.police, self.lien, self.pos)


@dataclass
class Para:
    runs: list = field(default_factory=list)
    titre: int = 0  # 1 à 6
    align: str = "l"  # l, c, r, j
    liste: str = None  # "puce" ou "num"
    niveau: int = 0
    saut: bool = False  # saut de page avant

    @property
    def texte(self):
        return "".join(r.texte for r in self.runs)

    def vide(self):
        return not self.texte.strip() and not any(r.image for r in self.runs)


@dataclass
class Cellule:
    blocs: list = field(default_factory=list)
    fond: str = None
    span: int = 1
    gras: bool = False


@dataclass
class Tableau:
    lignes: list = field(default_factory=list)

    def colonnes(self):
        return max((sum(c.span for c in l) for l in self.lignes), default=0)


def image(donnees, largeur=None, hauteur=None, maxi=480):
    """lit une image (format, taille) ; None si elle est illisible"""
    if not donnees:
        return None
    try:
        ch = GdkPixbuf.PixbufLoader()
        ch.write(donnees)
        ch.close()
        pix, fmt = ch.get_pixbuf(), ch.get_format().get_name()
    except GLib.Error:
        return None
    if pix is None:
        return None
    w, h = pix.get_width() * .75, pix.get_height() * .75  # 96 points par pouce
    if largeur and hauteur:
        w, h = largeur, hauteur
    elif largeur:
        w, h = largeur, h * largeur / w
    elif hauteur:
        w, h = w * hauteur / h, hauteur
    if w > maxi:
        w, h = maxi, h * maxi / w
    if fmt not in ("png", "jpeg", "gif"):
        ok, buf = pix.save_to_bufferv("png", [], [])
        donnees, fmt = bytes(buf), "png"
    return Image(donnees, fmt, w, h)


def unite(v):
    """« 2.5cm », « 12pt », « 100px »… → points (None si inconnu)"""
    m = re.match(r"\s*(-?\d+(?:\.\d+)?)\s*(cm|mm|in|pt|pc|px|em)?\s*$", v or "")
    if not m:
        return None
    return float(m.group(1)) * {"cm": 28.3465, "mm": 2.83465, "in": 72, "pt": 1, "pc": 12, "px": .75, "em": 12}[m.group(2) or "px"]


def couleur_css(v):
    v = (v or "").strip().lower()
    noms = {"black": "000000", "white": "FFFFFF", "red": "FF0000", "green": "008000", "blue": "0000FF", "gray": "808080",
            "grey": "808080", "yellow": "FFFF00", "orange": "FFA500", "purple": "800080", "navy": "000080", "maroon": "800000"}
    if v in noms:
        return noms[v]
    m = re.match(r"#([0-9a-f]{6})$", v) or re.match(r"#([0-9a-f]{3})$", v)
    if m:
        h = m.group(1)
        return (h if len(h) == 6 else "".join(c * 2 for c in h)).upper()
    m = re.match(r"rgba?\(\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)", v)
    if m:
        return "%02X%02X%02X" % tuple(min(int(x), 255) for x in m.groups())
    return None


def nom(e):
    return e.tag.rpartition("}")[2] if isinstance(e.tag, str) else ""


def en_gras(p):
    if not isinstance(p, Para):
        return p
    return Para([Run(**dict(r.__dict__, gras=True)) for r in p.runs], p.titre, p.align, p.liste, p.niveau, p.saut)


def avec_numeros(blocs):
    """(bloc, préfixe de liste ou None) ; les listes numérotées sont comptées"""
    cpt = {}
    for b in blocs:
        if isinstance(b, Para) and b.liste:
            for k in [k for k in cpt if k > b.niveau]:
                del cpt[k]
            if b.liste == "num":
                cpt[b.niveau] = cpt.get(b.niveau, 0) + 1
                yield b, f"{cpt[b.niveau]}."
            else:
                cpt.pop(b.niveau, None)
                yield b, "•◦▪"[b.niveau % 3]
        else:
            if not (isinstance(b, Para) and b.vide()):
                cpt = {}
            yield b, None


def decoder(brut):
    for enc in ("utf-8-sig", "cp1252", "latin-1"):
        try:
            return brut.decode(enc)
        except UnicodeDecodeError:
            continue


# ------------------------------------------------------------------ lecture : TXT

def lire_txt(chemin):
    with open(chemin, "rb") as f:
        t = decoder(f.read())
    lignes = t.replace("\r\n", "\n").replace("\r", "\n").split("\n")
    while lignes and not lignes[-1].strip():
        lignes.pop()
    return [Para([Run(l)] if l else []) for l in lignes]


# ------------------------------------------------------------------ lecture : HTML

class LecteurHTML(HTMLParser):
    IGNORES = {"script", "style", "head", "title", "noscript", "template", "svg", "object", "iframe", "select", "button"}
    BLOCS = {"p", "div", "blockquote", "section", "article", "header", "footer", "main", "nav", "aside", "dt", "dd",
             "figure", "figcaption", "address", "center", "form", "fieldset", "caption", "dl", "body", "html", "details", "summary"}
    VIDES = {"br", "img", "hr", "meta", "link", "input", "col", "area", "base", "wbr", "source", "embed", "param", "track"}

    def __init__(self, dossier):
        super().__init__(convert_charrefs=True)
        self.dossier = dossier
        self.blocs = []
        self.conteneurs = [self.blocs]
        self.tables = []  # [(Tableau, profondeur des conteneurs)]
        self.pile = [("", Run(), "l")]  # (balise, style, alignement)
        self.para = None
        self.listes = []
        self.ignore = 0
        self.pre = 0

    # -- outils
    def fin(self):
        p, self.para = self.para, None
        if p is None or p.vide():
            return
        while p.runs and not p.runs[0].image and not p.runs[0].texte.strip():
            p.runs.pop(0)
        if p.runs and not p.runs[0].image:
            p.runs[0].texte = p.runs[0].texte.lstrip(" ")
        if p.runs and not p.runs[-1].image:
            p.runs[-1].texte = p.runs[-1].texte.rstrip(" ")
        self.conteneurs[-1].append(p)

    def nouveau(self, **kw):
        self.fin()
        self.para = Para(align=self.pile[-1][2], **kw)

    def ajoute(self, run):
        if self.para is None:
            self.para = Para(align=self.pile[-1][2])
        if (self.para.runs and not run.image and not self.para.runs[-1].image
                and self.para.runs[-1].style() == run.style()):
            self.para.runs[-1].texte += run.texte
        else:
            self.para.runs.append(run)

    def style_css(self, st, css):
        st = Run(**{k: getattr(st, k) for k in ("gras", "ital", "soul", "barre", "taille", "couleur", "police", "lien", "pos")})
        al = None
        for decl in (css or "").split(";"):
            k, _, v = decl.partition(":")
            k, v = k.strip().lower(), v.strip().lower()
            if k == "font-weight":
                st.gras = v in ("bold", "bolder") or (v.isdigit() and int(v) >= 600)
            elif k == "font-style":
                st.ital = v in ("italic", "oblique")
            elif k in ("text-decoration", "text-decoration-line"):
                st.soul, st.barre = "underline" in v or st.soul, "line-through" in v or st.barre
            elif k == "color":
                st.couleur = couleur_css(v) or st.couleur
            elif k == "font-size":
                st.taille = unite(v) or st.taille
            elif k == "font-family":
                st.police = v.split(",")[0].strip().strip("'\"").title() or st.police
            elif k == "text-align":
                al = {"center": "c", "right": "r", "end": "r", "justify": "j"}.get(v, "l")
        return st, al

    # -- analyseur
    def handle_starttag(self, tag, attrs):
        a = dict(attrs)
        if tag in self.IGNORES:
            if tag not in self.VIDES:
                self.ignore += 1
            return
        if self.ignore:
            return
        st, al = self.style_css(self.pile[-1][1], a.get("style"))
        al = al or {"center": "c", "right": "r", "justify": "j"}.get((a.get("align") or "").lower()) or self.pile[-1][2]
        if tag == "center":
            al = "c"
        if tag in ("b", "strong", "th"):
            st.gras = True
        elif tag in ("i", "em", "cite", "var", "dfn"):
            st.ital = True
        elif tag in ("u", "ins"):
            st.soul = True
        elif tag in ("s", "strike", "del"):
            st.barre = True
        elif tag == "sup":
            st.pos = 1
        elif tag == "sub":
            st.pos = -1
        elif tag in ("code", "tt", "kbd", "samp", "pre"):
            st.police = "Monospace"
        elif tag == "font":
            st.couleur = couleur_css(a.get("color")) or st.couleur
            if a.get("face"):
                st.police = a["face"].split(",")[0].strip()
        elif tag == "a" and a.get("href"):
            st.lien = a["href"]
        if tag in ("h1", "h2", "h3", "h4", "h5", "h6"):
            self.pile.append((tag, st, al))
            self.nouveau(titre=int(tag[1]))
            return
        if tag == "li":
            self.pile.append((tag, st, al))
            self.nouveau(liste=self.listes[-1] if self.listes else "puce", niveau=max(len(self.listes) - 1, 0))
            return
        if tag in ("ul", "ol", "menu"):
            self.fin()
            self.listes.append("num" if tag == "ol" else "puce")
        elif tag == "pre":
            self.fin()
            self.pre += 1
        elif tag in self.BLOCS:
            self.fin()
        elif tag == "table":
            self.fin()
            self.tables.append((Tableau(), len(self.conteneurs)))
        elif tag == "tr" and self.tables:
            self.fin()
            self.tables[-1][0].lignes.append([])
        elif tag in ("td", "th") and self.tables:
            self.fin()
            t = self.tables[-1][0]
            if not t.lignes:
                t.lignes.append([])
            try:
                span = max(1, min(int(a.get("colspan") or 1), 50))
            except ValueError:
                span = 1
            fond = couleur_css(a.get("bgcolor"))
            m = re.search(r"background(?:-color)?\s*:\s*([^;]+)", a.get("style") or "")
            fond = couleur_css(m.group(1)) if m else fond
            c = Cellule(span=span, fond=fond, gras=tag == "th")
            t.lignes[-1].append(c)
            del self.conteneurs[self.tables[-1][1]:]
            self.conteneurs.append(c.blocs)
        elif tag == "br":
            self.ajoute(Run("\n", **self._st(st)))
            return
        elif tag == "hr":
            self.fin()
            return
        elif tag == "img":
            im = self.image(a)
            if im:
                self.ajoute(Run(image=im))
            return
        if tag not in self.VIDES:
            self.pile.append((tag, st, al))

    def _st(self, st):
        return {k: getattr(st, k) for k in ("gras", "ital", "soul", "barre", "taille", "couleur", "police", "lien", "pos")}

    def image(self, a):
        src = a.get("src") or ""
        donnees = None
        if src.startswith("data:"):
            try:
                donnees = base64.b64decode(src.partition(",")[2])
            except ValueError:
                return None
        elif not re.match(r"^[a-z]+://", src) and src:
            from urllib.parse import unquote
            chemin = os.path.join(self.dossier, unquote(src.split("?")[0].split("#")[0]).removeprefix("file://"))
            if os.path.isfile(chemin) and os.path.getsize(chemin) < 50_000_000:
                with open(chemin, "rb") as f:
                    donnees = f.read()
        return image(donnees, unite(a.get("width") or ""), unite(a.get("height") or ""))

    def handle_endtag(self, tag):
        if tag in self.IGNORES:
            self.ignore = max(0, self.ignore - 1)
            return
        if self.ignore:
            return
        if tag in ("ul", "ol", "menu"):
            self.fin()
            if self.listes:
                self.listes.pop()
        elif tag == "pre":
            self.fin()
            self.pre = max(0, self.pre - 1)
        elif tag in ("h1", "h2", "h3", "h4", "h5", "h6", "li") or tag in self.BLOCS:
            self.fin()
        elif tag in ("td", "th") and self.tables:
            self.fin()
            del self.conteneurs[self.tables[-1][1]:]
        elif tag == "table" and self.tables:
            self.fin()
            t, prof = self.tables.pop()
            del self.conteneurs[prof:]
            if t.lignes:
                self.conteneurs[-1].append(t)
        # dépile jusqu'à la balise ouverte correspondante
        for i in range(len(self.pile) - 1, 0, -1):
            if self.pile[i][0] == tag:
                del self.pile[i:]
                break

    def handle_data(self, data):
        if self.ignore:
            return
        if not self.pre:
            data = re.sub(r"\s+", " ", data)
            if self.para is None or not self.para.texte or self.para.texte.endswith((" ", "\n")):
                data = data.lstrip(" ")
            if not data:
                return
        st = self.pile[-1][1]
        if self.pre:
            for i, l in enumerate(data.split("\n")):
                if i:
                    self.ajoute(Run("\n", **self._st(st)))
                if l:
                    self.ajoute(Run(l, **self._st(st)))
        else:
            self.ajoute(Run(data, **self._st(st)))

    def close(self):
        super().close()
        self.fin()
        while self.tables:
            t, prof = self.tables.pop()
            del self.conteneurs[prof:]
            if t.lignes:
                self.conteneurs[-1].append(t)


def lire_html(chemin):
    with open(chemin, "rb") as f:
        brut = f.read()
    m = re.search(rb'charset=["\']?([\w-]+)', brut[:4000])
    try:
        texte = brut.decode(m.group(1).decode()) if m else decoder(brut)
    except (LookupError, UnicodeDecodeError):
        texte = decoder(brut)
    l = LecteurHTML(os.path.dirname(os.path.abspath(chemin)))
    l.feed(texte)
    l.close()
    return l.blocs


# ------------------------------------------------------------------ lecture : DOCX

W = "http://schemas.openxmlformats.org/wordprocessingml/2006/main"
R = "http://schemas.openxmlformats.org/officeDocument/2006/relationships"


def w_(n):
    return "{%s}%s" % (W, n)


def wv(e, n="val", d=None):
    return e.get(w_(n), d) if e is not None else d


def actif(e):
    return e is not None and wv(e, "val", "1") not in ("0", "false", "off", "none")


def lire_rels(z, part):
    d, f = part.rsplit("/", 1)
    try:
        x = ET.fromstring(z.read(f"{d}/_rels/{f}.rels"))
    except (KeyError, ET.ParseError):
        return {}
    res = {}
    for l in x:
        t = l.get("Target", "")
        ext = l.get("TargetMode") == "External"
        if not ext:
            t = os.path.normpath(t.lstrip("/") if t.startswith("/") else f"{d}/{t}").replace("\\", "/")
        res[l.get("Id")] = (t, ext)
    return res


def lire_docx(chemin):
    try:
        z = zipfile.ZipFile(chemin)
        doc = ET.fromstring(z.read("word/document.xml"))
    except (zipfile.BadZipFile, KeyError, ET.ParseError, OSError):
        raise Erreur("Ce fichier DOCX est illisible ou abîmé (ou protégé par un mot de passe).")
    rels = lire_rels(z, "word/document.xml")

    def xml(p):
        try:
            return ET.fromstring(z.read(p))
        except (KeyError, ET.ParseError):
            return None

    # styles
    styles, defaut_rpr = {}, None
    sx = xml("word/styles.xml")
    if sx is not None:
        dd = sx.find(f"{w_('docDefaults')}/{w_('rPrDefault')}/{w_('rPr')}")
        defaut_rpr = dd
        for s in sx.findall(w_("style")):
            ppr = s.find(w_("pPr"))
            styles[wv(s, "styleId")] = {
                "nom": (wv(s.find(w_("name"))) or "").lower(), "base": wv(s.find(w_("basedOn"))),
                "rpr": s.find(w_("rPr")), "ppr": ppr,
                "ol": wv(ppr.find(w_("outlineLvl")) if ppr is not None else None)}

    def chaine_style(sid):
        res, vus = [], set()
        while sid in styles and sid not in vus:
            vus.add(sid)
            res.append(styles[sid])
            sid = styles[sid]["base"]
        return res

    def niveau_titre(sid):
        for s in chaine_style(sid):
            m = re.match(r"(heading|titre|überschrift|título|titolo)\s*(\d)", s["nom"])
            if m:
                return min(int(m.group(2)), 6)
            if s["nom"] == "title":
                return 1
            if s["ol"] is not None and s["ol"].isdigit() and int(s["ol"]) < 9:
                return min(int(s["ol"]) + 1, 6)
        return 0

    # listes
    abstraits, nums = {}, {}
    nx = xml("word/numbering.xml")
    if nx is not None:
        for a in nx.findall(w_("abstractNum")):
            abstraits[wv(a, "abstractNumId")] = {wv(l, "ilvl"): wv(l.find(w_("numFmt"))) for l in a.findall(w_("lvl"))}
        for n in nx.findall(w_("num")):
            nums[wv(n, "numId")] = wv(n.find(w_("abstractNumId")))

    def image_rel(rid, cx=None, cy=None):
        if rid not in rels or rels[rid][1]:
            return None
        try:
            donnees = z.read(rels[rid][0])
        except KeyError:
            return None
        return image(donnees, cx, cy)

    def run_props(rpr, chaine):
        els = [rpr] + chaine + [defaut_rpr]
        els = [e for e in els if e is not None]

        def p(n):
            return next((e.find(w_(n)) for e in els if e.find(w_(n)) is not None), None)

        u, sz, c, f, va = p("u"), p("sz"), p("color"), p("rFonts"), p("vertAlign")
        couleur = wv(c)
        return dict(gras=actif(p("b")), ital=actif(p("i")), soul=u is not None and wv(u, "val", "single") != "none",
                    barre=actif(p("strike")) or actif(p("dstrike")),
                    taille=int(wv(sz)) / 2 if sz is not None and (wv(sz) or "").isdigit() else None,
                    couleur=couleur.upper() if couleur and couleur != "auto" and len(couleur) == 6 else None,
                    police=(wv(f, "ascii") or wv(f, "hAnsi")) if f is not None else None,
                    pos={"superscript": 1, "subscript": -1}.get(wv(va), 0))

    SAUT = object()

    def runs_de(parent, chaine_p, lien, sortie):
        for c in parent:
            n = nom(c)
            if n == "r":
                rpr = c.find(w_("rPr"))
                rs = wv(rpr.find(w_("rStyle"))) if rpr is not None else None
                chaine = [s["rpr"] for s in chaine_style(rs)] + chaine_p
                props = run_props(rpr, chaine)
                if lien:
                    props["lien"] = lien
                for e in c:
                    m = nom(e)
                    if m == "t":
                        sortie.append(Run(e.text or "", **props))
                    elif m == "tab":
                        sortie.append(Run("\t", **props))
                    elif m == "br":
                        sortie.append(SAUT if wv(e, "type") == "page" else Run("\n", **props))
                    elif m == "cr":
                        sortie.append(Run("\n", **props))
                    elif m == "noBreakHyphen":
                        sortie.append(Run("‑", **props))
                    elif m == "sym":
                        try:
                            sortie.append(Run(chr(int(wv(e, "char", "2022"), 16) & 0xFFFF if int(wv(e, "char", "2022"), 16) < 0xF000 else 0x2022), **props))
                        except ValueError:
                            pass
                    elif m in ("drawing", "pict", "AlternateContent", "object"):
                        blip = next((b for b in e.iter() if nom(b) in ("blip", "imagedata")), None)
                        if blip is not None:
                            rid = blip.get("{%s}embed" % R) or blip.get("{%s}id" % R)
                            ext = next((b for b in e.iter() if nom(b) == "extent"), None)
                            cx = int(ext.get("cx", 0)) / 12700 if ext is not None else None
                            cy = int(ext.get("cy", 0)) / 12700 if ext is not None else None
                            im = image_rel(rid, cx or None, cy or None)
                            if im:
                                sortie.append(Run(image=im))
                        # zones de texte : on garde leur texte
                        for tb in (b for b in e.iter() if nom(b) == "txbxContent"):
                            for p in tb.iter(w_("p")):
                                runs_de(p, chaine_p, lien, sortie)
                                sortie.append(Run("\n", **props))
                            break
            elif n == "hyperlink":
                rid = c.get("{%s}id" % R)
                href = rels[rid][0] if rid in rels else ("#" + c.get(w_("anchor")) if c.get(w_("anchor")) else None)
                runs_de(c, chaine_p, href or lien, sortie)
            elif n in ("ins", "smartTag", "fldSimple", "customXml", "dir", "bdo", "moveTo"):
                runs_de(c, chaine_p, lien, sortie)
            elif n == "sdt":
                ct = c.find(w_("sdtContent"))
                if ct is not None:
                    runs_de(ct, chaine_p, lien, sortie)

    def para(p):
        ppr = p.find(w_("pPr"))
        sid = wv(ppr.find(w_("pStyle"))) if ppr is not None else None
        chaine = chaine_style(sid)
        jc = wv(ppr.find(w_("jc"))) if ppr is not None else None
        if jc is None:
            jc = next((wv(s["ppr"].find(w_("jc"))) for s in chaine if s["ppr"] is not None and s["ppr"].find(w_("jc")) is not None), None)
        numpr = ppr.find(w_("numPr")) if ppr is not None else None
        if numpr is None:
            numpr = next((s["ppr"].find(w_("numPr")) for s in chaine if s["ppr"] is not None and s["ppr"].find(w_("numPr")) is not None), None)
        liste, niveau = None, 0
        if numpr is not None:
            nid, ilvl = wv(numpr.find(w_("numId"))), wv(numpr.find(w_("ilvl"))) or "0"
            if nid and nid != "0":
                fmt = abstraits.get(nums.get(nid), {}).get(ilvl, "bullet")
                liste = None if fmt == "none" else "puce" if fmt == "bullet" else "num"
                niveau = int(ilvl) if ilvl.isdigit() else 0
        sortie = []
        runs_de(p, [s["rpr"] for s in chaine], None, sortie)
        base = dict(titre=niveau_titre(sid), align={"center": "c", "right": "r", "end": "r", "both": "j", "distribute": "j"}.get(jc, "l"),
                    liste=liste, niveau=niveau)
        res = [Para(saut=actif(ppr.find(w_("pageBreakBefore"))) if ppr is not None else False, **base)]
        for r in sortie:
            if r is SAUT:
                res.append(Para(saut=True, **base))
            elif res[-1].runs and not r.image and not res[-1].runs[-1].image and res[-1].runs[-1].style() == r.style():
                res[-1].runs[-1].texte += r.texte
            else:
                res[-1].runs.append(r)
        return res

    def tableau(t):
        tab = Tableau()
        for tr in t.findall(w_("tr")):
            ligne = []
            for tc in tr.findall(w_("tc")):
                tcpr = tc.find(w_("tcPr"))
                gs = wv(tcpr.find(w_("gridSpan")) if tcpr is not None else None)
                vm = tcpr.find(w_("vMerge")) if tcpr is not None else None
                shd = tcpr.find(w_("shd")) if tcpr is not None else None
                fond = wv(shd, "fill")
                fond = fond.upper() if fond and fond != "auto" and len(fond) == 6 else None
                blocs = [] if vm is not None and wv(vm, "val", "continue") != "restart" else blocs_de(tc)
                ligne.append(Cellule(blocs, fond, int(gs) if gs and gs.isdigit() else 1))
            tab.lignes.append(ligne)
        return tab

    def blocs_de(conteneur):
        res = []
        for e in conteneur:
            n = nom(e)
            if n == "p":
                res.extend(para(e))
            elif n == "tbl":
                res.append(tableau(e))
            elif n == "sdt":
                ct = e.find(w_("sdtContent"))
                if ct is not None:
                    res.extend(blocs_de(ct))
            elif n in ("customXml", "ins"):
                res.extend(blocs_de(e))
        return res

    corps = doc.find(w_("body"))
    return blocs_de(corps) if corps is not None else []


# ------------------------------------------------------------------ lecture : ODT

NS = {"office": "urn:oasis:names:tc:opendocument:xmlns:office:1.0",
      "style": "urn:oasis:names:tc:opendocument:xmlns:style:1.0",
      "text": "urn:oasis:names:tc:opendocument:xmlns:text:1.0",
      "table": "urn:oasis:names:tc:opendocument:xmlns:table:1.0",
      "draw": "urn:oasis:names:tc:opendocument:xmlns:drawing:1.0",
      "fo": "urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0",
      "xlink": "http://www.w3.org/1999/xlink",
      "svg": "urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0",
      "presentation": "urn:oasis:names:tc:opendocument:xmlns:presentation:1.0"}


def q(n):
    p, _, l = n.partition(":")
    return "{%s}%s" % (NS[p], l)


def at(e, n, d=None):
    return e.get(q(n), d) if e is not None else d


class StylesODF:
    """styles nommés et automatiques d'un fichier OpenDocument"""

    def __init__(self, *racines):
        self.st, self.listes = {}, {}
        for r in racines:
            if r is None:
                continue
            for bloc in ("office:styles", "office:automatic-styles"):
                for b in r.iter(q(bloc)):
                    for s in b:
                        if s.tag == q("style:style"):
                            self.st[(at(s, "style:family"), at(s, "style:name"))] = s
                        elif s.tag == q("text:list-style"):
                            self.listes[at(s, "style:name")] = {
                                int(at(l, "text:level", "1")): "num" if l.tag == q("text:list-level-style-number") else "puce"
                                for l in s}

    def chaine(self, famille, nom_):
        res, vus = [], set()
        while nom_ and (famille, nom_) in self.st and nom_ not in vus:
            vus.add(nom_)
            s = self.st[(famille, nom_)]
            res.append(s)
            nom_ = at(s, "style:parent-style-name")
        return res

    def texte(self, famille, nom_, base):
        """propriétés de caractère du style (et de ses parents), par-dessus base"""
        d = dict(base)
        for s in reversed(self.chaine(famille, nom_)):
            tp = s.find(q("style:text-properties"))
            if tp is None:
                continue
            fw = at(tp, "fo:font-weight")
            if fw:
                d["gras"] = fw == "bold" or (fw.isdigit() and int(fw) >= 600)
            fs = at(tp, "fo:font-style")
            if fs:
                d["ital"] = fs in ("italic", "oblique")
            u = at(tp, "style:text-underline-style")
            if u:
                d["soul"] = u != "none"
            b = at(tp, "style:text-line-through-style")
            if b:
                d["barre"] = b != "none"
            t = unite(at(tp, "fo:font-size") or "")
            if t:
                d["taille"] = t
            c = at(tp, "fo:color")
            if c and couleur_css(c):
                d["couleur"] = couleur_css(c)
            f = at(tp, "style:font-name") or at(tp, "fo:font-family")
            if f:
                d["police"] = f.strip("'\"")
            p = at(tp, "style:text-position")
            if p:
                d["pos"] = 1 if p.startswith("super") or (p[0].isdigit() and not p.startswith("0")) else -1 if p.startswith(("sub", "-")) else 0
        return d

    def para(self, nom_):
        al, saut, titre = "l", False, 0
        for s in reversed(self.chaine("paragraph", nom_)):
            pp = s.find(q("style:paragraph-properties"))
            if pp is not None:
                a = at(pp, "fo:text-align")
                if a:
                    al = {"center": "c", "end": "r", "right": "r", "justify": "j"}.get(a, "l")
                if at(pp, "fo:break-before") == "page":
                    saut = True
            ol = at(s, "style:default-outline-level")
            if ol and ol.isdigit():
                titre = min(int(ol), 6)
        return al, saut, titre


def lire_odt(chemin):
    try:
        z = zipfile.ZipFile(chemin)
        contenu = ET.fromstring(z.read("content.xml"))
    except (zipfile.BadZipFile, KeyError, ET.ParseError, OSError):
        raise Erreur("Ce fichier ODT est illisible ou abîmé (ou protégé par un mot de passe).")
    try:
        sx = ET.fromstring(z.read("styles.xml"))
    except (KeyError, ET.ParseError):
        sx = None
    S = StylesODF(sx, contenu)
    VIDE = dict(gras=False, ital=False, soul=False, barre=False, taille=None, couleur=None, police=None, pos=0, lien=None)

    def image_frame(fr):
        im = fr.find(q("draw:image"))
        if im is None:
            return None
        href = at(im, "xlink:href") or ""
        try:
            donnees = z.read(href.lstrip("./"))
        except KeyError:
            return None
        return image(donnees, unite(at(fr, "svg:width") or ""), unite(at(fr, "svg:height") or ""))

    def ajoute(runs, t, st):
        t = re.sub(r"[ \t\r\n]+", " ", t)
        if not t:
            return
        if runs and not runs[-1].image and runs[-1].style() == Run(**st).style():
            runs[-1].texte += t
        else:
            runs.append(Run(t, **st))

    def inline(el, st, runs):
        if el.text:
            ajoute(runs, el.text, st)
        for c in el:
            n = c.tag
            if n == q("text:span"):
                inline(c, S.texte("text", at(c, "text:style-name"), st), runs)
            elif n == q("text:a"):
                inline(c, dict(st, lien=at(c, "xlink:href")), runs)
            elif n == q("text:s"):
                runs.append(Run(" " * int(at(c, "text:c", "1") or 1), **st))
            elif n == q("text:tab"):
                runs.append(Run("\t", **st))
            elif n == q("text:line-break"):
                runs.append(Run("\n", **st))
            elif n == q("draw:frame"):
                im = image_frame(c)
                if im:
                    runs.append(Run(image=im))
                tb = c.find(q("draw:text-box"))
                if tb is not None:
                    for p in tb.iter():
                        if p.tag in (q("text:p"), q("text:h")):
                            inline(p, st, runs)
                            runs.append(Run("\n", **st))
            elif n == q("draw:a"):
                for fr in c.iter(q("draw:frame")):
                    im = image_frame(fr)
                    if im:
                        runs.append(Run(image=im))
            elif n in (q("text:note"), q("office:annotation"), q("text:bookmark"), q("text:bookmark-start"),
                       q("text:bookmark-end"), q("text:soft-page-break"), q("text:change"), q("text:change-start"),
                       q("text:change-end"), q("text:reference-mark-start"), q("text:reference-mark-end")):
                pass
            else:
                inline(c, st, runs)
            if c.tail:
                ajoute(runs, c.tail, st)

    def para(p, liste=None, niveau=0):
        sn = at(p, "text:style-name")
        al, saut, titre = S.para(sn)
        if p.tag == q("text:h"):
            titre = min(int(at(p, "text:outline-level", "1") or 1), 6)
        runs = []
        inline(p, S.texte("paragraph", sn, VIDE), runs)
        if runs and not runs[0].image:
            runs[0].texte = runs[0].texte.lstrip(" ")
            if not runs[0].texte:
                runs.pop(0)
        return Para(runs, titre, al, liste, niveau, saut)

    def tableau(t):
        tab = Tableau()

        def lignes(e):
            for c in e:
                if c.tag == q("table:table-row"):
                    yield c
                elif c.tag in (q("table:table-header-rows"), q("table:table-rows"), q("table:table-row-group")):
                    yield from lignes(c)

        for tr in lignes(t):
            ligne = []
            for tc in tr:
                if tc.tag != q("table:table-cell"):
                    continue
                fond = None
                for s in S.chaine("table-cell", at(tc, "table:style-name")):
                    cp = s.find(q("style:table-cell-properties"))
                    if cp is not None and at(cp, "fo:background-color"):
                        fond = couleur_css(at(cp, "fo:background-color"))
                        break
                span = int(at(tc, "table:number-columns-spanned", "1") or 1)
                rep = min(int(at(tc, "table:number-columns-repeated", "1") or 1), 50)
                for _ in range(rep):
                    ligne.append(Cellule(blocs(tc), fond, span))
            tab.lignes.append(ligne)
        return tab

    def blocs(el, liste_style=None, niveau=-1):
        res = []
        for c in el:
            n = c.tag
            if n in (q("text:p"), q("text:h")):
                if niveau >= 0:
                    res.append(para(c, S.listes.get(liste_style, {}).get(niveau + 1, "puce"), niveau))
                else:
                    res.append(para(c))
            elif n == q("text:list"):
                ls = at(c, "text:style-name") or liste_style
                for item in c:
                    if item.tag in (q("text:list-item"), q("text:list-header")):
                        res.extend(blocs(item, ls, niveau + 1))
            elif n == q("table:table"):
                res.append(tableau(c))
            elif n in (q("text:section"), q("text:index-body"), q("text:table-of-content"), q("text:alphabetical-index"),
                       q("text:illustration-index"), q("text:bibliography"), q("text:user-index"),
                       q("text:object-index"), q("text:table-index")):
                res.extend(blocs(c, liste_style, niveau))
        return res

    corps = next(contenu.iter(q("office:text")), None)
    return blocs(corps) if corps is not None else []


# ------------------------------------------------------------------ lecture : RTF

JETON = re.compile(r"\\([a-zA-Z]+)(-?\d+)? ?|\\'([0-9a-fA-F]{2})|\\([^a-zA-Z])|([{}])|([^\\{}\r\n]+)|[\r\n]+", re.S)
DESTINATIONS = {"fonttbl", "colortbl", "stylesheet", "info", "pict", "header", "footer", "headerl", "headerr", "headerf",
                "footerl", "footerr", "footerf", "footnote", "pntext", "listtext", "fldinst", "xmlnstbl", "listtable",
                "listoverridetable", "revtbl", "rsidtbl", "generator", "themedata", "colorschememapping", "datastore",
                "latentstyles", "mmathPr", "filetbl", "pgdsctbl", "objdata", "objclass", "bkmkstart", "bkmkend",
                "pnseclvl", "pntxtb", "pntxta", "annotation", "atnid", "atnauthor", "comment", "nonshppict", "shpinst"}
CAR_RTF = {"emdash": "—", "endash": "–", "bullet": "•", "lquote": "‘", "rquote": "’", "ldblquote": "“",
           "rdblquote": "”", "emspace": " ", "enspace": " ", "qmspace": " ", "zwj": "\u200d", "zwnj": "\u200c"}


def lire_rtf(chemin):
    with open(chemin, "rb") as f:
        brut = f.read().decode("latin-1")
    if not brut.lstrip().startswith("{\\rtf"):
        raise Erreur("Ce fichier RTF est illisible ou abîmé.")
    VIDE = dict(gras=False, ital=False, soul=False, barre=False, taille=None, couleur=None, police=None, pos=0)
    et = dict(VIDE, dest=None, uc=1, pict=None, etoile=False)
    pile, polices, couleurs, codec = [], {}, [], "cp1252"
    fnum, rgb = [None], [0, 0, 0]
    nom_police = {}
    blocs = []
    pp = dict(align="l", intbl=False, niveau=0)
    para = Para()
    tab, ligne, cellule = None, [], []
    sauter = [0]
    saut = [False]

    def texte(t):
        if sauter[0]:
            n = min(sauter[0], len(t))
            sauter[0] -= n
            t = t[n:]
        if not t:
            return
        d = et["dest"]
        if d is None:
            st = {k: et[k] for k in VIDE}
            if et["police"] is not None:
                st["police"] = polices.get(et["police"])
            if et["couleur"] is not None:
                st["couleur"] = couleurs[et["couleur"]] if 0 <= et["couleur"] < len(couleurs) else None
            r = Run(t, **st)
            if para.runs and not para.runs[-1].image and para.runs[-1].style() == r.style():
                para.runs[-1].texte += t
            else:
                para.runs.append(r)
        elif d == "fonttbl" and fnum[0] is not None:
            nom_police[fnum[0]] = nom_police.get(fnum[0], "") + t
        elif d == "colortbl":
            for ch in t:
                if ch == ";":
                    couleurs.append("%02X%02X%02X" % tuple(rgb) if rgb != [-1, -1, -1] else None)
                    rgb[:] = [-1, -1, -1]
        elif d == "pict":
            et["pict"]["hex"].append(t)
        elif d in ("listtext", "pntext"):
            et["liste_txt"] = et.get("liste_txt", "") + t

    def fin_para(dans_cellule=False):
        nonlocal para
        para.align, para.niveau = pp["align"], pp["niveau"]
        if saut[0]:
            para.saut, saut[0] = True, False
        if pp["intbl"] or dans_cellule:
            cellule.append(para)
        else:
            fermer_tableau()
            blocs.append(para)
        para = Para()

    def fermer_tableau():
        nonlocal tab, ligne
        if tab is not None:
            if ligne:
                tab.lignes.append(ligne)
            if tab.lignes:
                blocs.append(tab)
            tab, ligne = None, []

    for m in JETON.finditer(brut):
        mot, num, hx, sym, acc, txt = m.groups()
        if acc == "{":
            pile.append(dict(et))
            et["etoile"] = False
            continue
        if acc == "}":
            if not pile:
                break
            ferme = et
            et = pile.pop()
            if ferme["dest"] == "pict" and et["dest"] != "pict" and ferme["pict"]:
                pi = ferme["pict"]
                hx = re.sub(r"[^0-9a-fA-F]", "", "".join(pi["hex"]))
                donnees = bytes.fromhex(hx[:len(hx) // 2 * 2])
                im = image(donnees, pi.get("w"), pi.get("h")) if pi.get("ok") else None
                if im:
                    para.runs.append(Run(image=im))
            if ferme["dest"] in ("listtext", "pntext") and et["dest"] is None:
                t = ferme.get("liste_txt", "").strip()
                para.liste = "num" if any(ch.isdigit() for ch in t) or (len(t) > 1 and t[-1] in ".)") else "puce"
            continue
        if et["dest"] == "skip":
            continue
        if txt is not None:
            if et["dest"] == "fonttbl" and ";" in txt:
                texte(txt.split(";")[0])
                if fnum[0] is not None:
                    polices[fnum[0]] = nom_police.get(fnum[0], "").strip()
                continue
            texte(txt)
            continue
        if hx is not None:
            if sauter[0]:
                sauter[0] -= 1
                continue
            try:
                texte(bytes([int(hx, 16)]).decode(codec))
            except (LookupError, UnicodeDecodeError):
                texte(bytes([int(hx, 16)]).decode("cp1252", "replace"))
            continue
        if sym is not None:
            if sym == "*":
                et["etoile"] = True
            elif sym in "\\{}":
                texte(sym)
            elif sym == "~":
                texte("\u00a0")
            elif sym == "_":
                texte("‑")
            elif sym in "\r\n" and et["dest"] is None:
                fin_para()
            elif sym == "\t":
                texte("\t")
            continue
        n = int(num) if num is not None else None
        if mot == "shppict":  # image moderne : on la garde
            et["etoile"] = False
            continue
        if et["etoile"]:  # destination facultative inconnue : ignorée
            et["dest"] = "skip"
            continue
        if mot in DESTINATIONS:
            if mot in ("fonttbl", "colortbl", "pict", "listtext", "pntext"):
                et["dest"] = mot
                if mot == "pict":
                    et["pict"] = {"hex": []}
                if mot == "colortbl":
                    rgb[:] = [-1, -1, -1]
            else:
                et["dest"] = "skip"
            continue
        if et["dest"] == "fonttbl":
            if mot == "f":
                fnum[0] = n
            continue
        if et["dest"] == "colortbl":
            if mot in ("red", "green", "blue"):
                if rgb == [-1, -1, -1]:
                    rgb[:] = [0, 0, 0]
                rgb[("red", "green", "blue").index(mot)] = n or 0
            continue
        if et["dest"] == "pict":
            pi = et["pict"]
            if mot in ("pngblip", "jpegblip"):
                pi["ok"] = True
            elif mot in ("picwgoal", "pichgoal") and n:
                pi["w" if mot == "picwgoal" else "h"] = n / 20
            continue
        if et["dest"] is not None:
            continue
        # texte principal
        if mot == "par":
            fin_para()
        elif mot == "pard":
            pp.update(align="l", intbl=False, niveau=0)
        elif mot in ("line", "softline"):
            texte("\n")
        elif mot == "tab":
            texte("\t")
        elif mot == "page":
            fin_para()
            saut[0] = True
        elif mot in CAR_RTF:
            texte(CAR_RTF[mot])
        elif mot == "u" and n is not None:
            texte(chr(n + 65536 if n < 0 else n))
            sauter[0] = et["uc"]
        elif mot == "uc":
            et["uc"] = n or 0
        elif mot == "ansicpg" and n:
            codec = f"cp{n}"
        elif mot == "b":
            et["gras"] = n != 0
        elif mot == "i":
            et["ital"] = n != 0
        elif mot in ("ul", "uld", "uldb", "ulw", "uldash", "ulth"):
            et["soul"] = n != 0
        elif mot == "ulnone":
            et["soul"] = False
        elif mot in ("strike", "striked"):
            et["barre"] = n != 0
        elif mot == "fs" and n:
            et["taille"] = n / 2
        elif mot == "cf":
            et["couleur"] = n if n else None
        elif mot == "f":
            et["police"] = n
        elif mot == "super":
            et["pos"] = 1
        elif mot == "sub":
            et["pos"] = -1
        elif mot == "nosupersub":
            et["pos"] = 0
        elif mot == "plain":
            et.update(VIDE)
        elif mot in ("qc", "qr", "qj", "ql"):
            pp["align"] = {"qc": "c", "qr": "r", "qj": "j"}.get(mot, "l")
        elif mot == "intbl":
            pp["intbl"] = True
        elif mot == "ilvl":
            pp["niveau"] = n or 0
        elif mot == "trowd":
            if tab is None:
                tab = Tableau()
        elif mot == "cell":
            if tab is None:
                tab = Tableau()
            fin_para(True)
            ligne.append(Cellule([p for p in cellule if not p.vide()] or []))
            cellule.clear()
        elif mot == "row":
            if tab is not None:
                tab.lignes.append(ligne)
                ligne = []
    if para.runs:
        fin_para()
    fermer_tableau()
    for b in blocs:
        if isinstance(b, Para) and b.runs and not b.runs[0].image:
            b.runs[0].texte = b.runs[0].texte.lstrip(" ")
    return blocs


# ------------------------------------------------------------------ écriture : TXT

def ecrire_txt(blocs, sortie):
    lignes = []

    def tab_txt(t):
        for l in t.lignes:
            lignes.append("\t".join(" ".join(p.texte.replace("\n", " ") for p in c.blocs if isinstance(p, Para)) for c in l))

    for b, pre in avec_numeros(blocs):
        if isinstance(b, Tableau):
            tab_txt(b)
            lignes.append("")
            continue
        t = "".join(r.texte if not r.image else "[image]" for r in b.runs)
        if pre:
            t = "    " * b.niveau + pre + " " + t
        lignes.append(t)
        if b.titre == 1:
            lignes.append("=" * min(len(t), 80))
        elif b.titre == 2:
            lignes.append("-" * min(len(t), 80))
    with open(sortie, "w", encoding="utf-8") as f:
        f.write("\n".join(lignes).rstrip("\n") + "\n")


# ------------------------------------------------------------------ écriture : HTML

def runs_html(runs):
    res = []
    for r in runs:
        if r.image:
            b64 = base64.b64encode(r.image.donnees).decode()
            res.append(f'<img src="data:image/{r.image.ext};base64,{b64}" width="{round(r.image.largeur / .75)}" '
                       f'height="{round(r.image.hauteur / .75)}" alt="">')
            continue
        t = escape(r.texte).replace("\n", "<br>")
        if not t:
            continue
        if r.gras:
            t = f"<b>{t}</b>"
        if r.ital:
            t = f"<i>{t}</i>"
        if r.soul and not r.lien:
            t = f"<u>{t}</u>"
        if r.barre:
            t = f"<s>{t}</s>"
        if r.pos:
            t = f"<sup>{t}</sup>" if r.pos > 0 else f"<sub>{t}</sub>"
        css = []
        if r.couleur:
            css.append(f"color:#{r.couleur}")
        if r.taille:
            css.append(f"font-size:{r.taille:g}pt")
        if r.police:
            css.append(f"font-family:{quoteattr(r.police)[1:-1]}")
        if css:
            t = f'<span style="{";".join(css)}">{t}</span>'
        if r.lien:
            t = f"<a href={quoteattr(r.lien)}>{t}</a>"
        res.append(t)
    return "".join(res)


def blocs_html(blocs, sortie):
    pile = []
    ALIGN = {"c": "center", "r": "right", "j": "justify"}
    for b in blocs:
        if not (isinstance(b, Para) and b.liste):
            while pile:
                sortie.append(f"</{pile.pop()}>")
        if b.__class__ is Tableau:
            sortie.append("<table>")
            for l in b.lignes:
                sortie.append("<tr>")
                for c in l:
                    span = f' colspan="{c.span}"' if c.span > 1 else ""
                    fond = f' style="background:#{c.fond}"' if c.fond else ""
                    tag = "th" if c.gras else "td"
                    sortie.append(f"<{tag}{span}{fond}>")
                    blocs_html(c.blocs, sortie)
                    sortie.append(f"</{tag}>")
                sortie.append("</tr>")
            sortie.append("</table>")
            continue
        style = []
        if b.align in ALIGN:
            style.append(f"text-align:{ALIGN[b.align]}")
        if b.saut:
            style.append("break-before:page")
        st = f' style="{";".join(style)}"' if style else ""
        contenu = runs_html(b.runs)
        if b.liste:
            tag = "ol" if b.liste == "num" else "ul"
            while len(pile) > b.niveau + 1:
                sortie.append(f"</{pile.pop()}>")
            if len(pile) == b.niveau + 1 and pile[-1] != tag:
                sortie.append(f"</{pile.pop()}>")
            while len(pile) < b.niveau + 1:
                sortie.append(f"<{tag}>")
                pile.append(tag)
            sortie.append(f"<li{st}>{contenu}</li>")
        elif b.titre:
            sortie.append(f"<h{b.titre}{st}>{contenu}</h{b.titre}>")
        else:
            sortie.append(f"<p{st}>{contenu or '<br>'}</p>")
    while pile:
        sortie.append(f"</{pile.pop()}>")


def ecrire_html(blocs, sortie, titre="Document"):
    morceaux = []
    blocs_html(blocs, morceaux)
    page = f"""<!DOCTYPE html>
<html lang="fr">
<head>
<meta charset="utf-8">
<title>{escape(titre)}</title>
<style>
body {{ font-family: "Liberation Sans", Arial, sans-serif; max-width: 50em; margin: 2em auto; line-height: 1.4; padding: 0 1em; }}
table {{ border-collapse: collapse; margin: 1em 0; }}
td, th {{ border: 1px solid #888; padding: 4px 8px; vertical-align: top; }}
td p, th p {{ margin: 0; }}
img {{ max-width: 100%; height: auto; }}
</style>
</head>
<body>
{chr(10).join(morceaux)}
</body>
</html>
"""
    with open(sortie, "w", encoding="utf-8") as f:
        f.write(page)


# ------------------------------------------------------------------ écriture : ODT

class EcrivainODT:
    TAILLES = {1: 20, 2: 16, 3: 14, 4: 13, 5: 12, 6: 12}

    def __init__(self):
        self.auto, self.styles_auto, self.images, self.ntab = {}, [], [], 0

    def _style(self, famille, cle, props):
        if cle not in self.auto:
            n = {"text": "T", "paragraph": "P", "table-cell": "C"}[famille] + str(len(self.auto) + 1)
            self.auto[cle] = n
            self.styles_auto.append(props(n))
        return self.auto[cle]

    def style_texte(self, r):
        cle = ("t", r.gras, r.ital, r.soul, r.barre, r.taille, r.couleur, r.police, r.pos)
        if cle == ("t", False, False, False, False, None, None, None, 0):
            return None
        a = []
        if r.gras:
            a.append('fo:font-weight="bold" style:font-weight-asian="bold" style:font-weight-complex="bold"')
        if r.ital:
            a.append('fo:font-style="italic" style:font-style-asian="italic"')
        if r.soul:
            a.append('style:text-underline-style="solid" style:text-underline-width="auto" style:text-underline-color="font-color"')
        if r.barre:
            a.append('style:text-line-through-style="solid"')
        if r.taille:
            a.append(f'fo:font-size="{r.taille:g}pt"')
        if r.couleur:
            a.append(f'fo:color="#{r.couleur}"')
        if r.police:
            a.append(f"fo:font-family={quoteattr(r.police)}")
        if r.pos:
            a.append(f'style:text-position="{"super" if r.pos > 0 else "sub"} 58%"')
        return self._style("text", cle, lambda n: f'<style:style style:name="{n}" style:family="text"><style:text-properties {" ".join(a)}/></style:style>')

    def style_para(self, p):
        parent = f"Heading_20_{p.titre}" if p.titre else "Standard"
        cle = ("p", parent, p.align, p.saut)
        al = {"c": "center", "r": "end", "j": "justify"}.get(p.align)
        if not al and not p.saut:
            return parent
        a = []
        if al:
            a.append(f'fo:text-align="{al}"')
        if p.saut:
            a.append('fo:break-before="page"')
        return self._style("paragraph", cle, lambda n: f'<style:style style:name="{n}" style:family="paragraph" style:parent-style-name="{parent}"><style:paragraph-properties {" ".join(a)}/></style:style>')

    def style_cellule(self, fond):
        return self._style("table-cell", ("c", fond), lambda n: (
            f'<style:style style:name="{n}" style:family="table-cell"><style:table-cell-properties fo:padding="0.1cm" '
            f'fo:border="0.5pt solid #808080"{f" fo:background-color=" + quoteattr("#" + fond) if fond else ""}/></style:style>'))

    @staticmethod
    def texte(t):
        res = []
        for morceau in re.split(r"(\t|\n| {2,})", t):
            if morceau == "\t":
                res.append("<text:tab/>")
            elif morceau == "\n":
                res.append("<text:line-break/>")
            elif morceau.startswith("  "):
                res.append(f' <text:s text:c="{len(morceau) - 1}"/>')
            else:
                res.append(escape(morceau))
        s = "".join(res)
        if s.startswith(" "):
            s = '<text:s/>' + s[1:]
        return s

    def runs(self, runs):
        res = []
        for r in runs:
            if r.image:
                self.images.append(r.image)
                i = len(self.images)
                res.append(f'<draw:frame draw:name="Image{i}" text:anchor-type="as-char" svg:width="{r.image.largeur:.2f}pt" '
                           f'svg:height="{r.image.hauteur:.2f}pt" draw:z-index="0"><draw:image xlink:href="Pictures/image{i}.{r.image.ext}" '
                           'xlink:type="simple" xlink:show="embed" xlink:actuate="onLoad"/></draw:frame>')
                continue
            t = self.texte(r.texte)
            if not t:
                continue
            st = self.style_texte(r)
            if st:
                t = f'<text:span text:style-name="{st}">{t}</text:span>'
            if r.lien:
                t = f'<text:a xlink:type="simple" xlink:href={quoteattr(r.lien)}>{t}</text:a>'
            res.append(t)
        return "".join(res)

    def para(self, p):
        st = self.style_para(p)
        if p.titre:
            return f'<text:h text:style-name="{st}" text:outline-level="{p.titre}">{self.runs(p.runs)}</text:h>'
        return f'<text:p text:style-name="{st}">{self.runs(p.runs)}</text:p>'

    def blocs(self, blocs):
        res, pile = [], []  # pile : types des listes ouvertes

        def fermer(jusqua):
            while len(pile) > jusqua:
                pile.pop()
                res.append("</text:list-item></text:list>")

        for b in blocs:
            if isinstance(b, Para) and b.liste:
                fermer(b.niveau + 1)
                if len(pile) == b.niveau + 1 and pile[-1] != b.liste:
                    fermer(b.niveau)
                if len(pile) == b.niveau + 1:
                    res.append("</text:list-item><text:list-item>")
                while len(pile) < b.niveau + 1:
                    if pile:
                        pass  # liste imbriquée dans l'élément ouvert
                    res.append(f'<text:list text:style-name="{"LN" if b.liste == "num" else "LB"}"><text:list-item>')
                    pile.append(b.liste)
                res.append(self.para(b))
                continue
            fermer(0)
            if isinstance(b, Tableau):
                self.ntab += 1
                n = b.colonnes() or 1
                res.append(f'<table:table table:name="Tableau{self.ntab}" table:style-name="Tab">'
                           f'<table:table-column table:number-columns-repeated="{n}"/>')
                for l in b.lignes:
                    res.append("<table:table-row>")
                    tot = 0
                    for c in l:
                        span = f' table:number-columns-spanned="{c.span}"' if c.span > 1 else ""
                        contenu = self.blocs([en_gras(p) if c.gras else p for p in c.blocs])
                        res.append(f'<table:table-cell table:style-name="{self.style_cellule(c.fond)}" office:value-type="string"{span}>'
                                   f'{contenu or "<text:p/>"}</table:table-cell>')
                        res.extend("<table:covered-table-cell/>" for _ in range(c.span - 1))
                        tot += c.span
                    res.extend('<table:table-cell office:value-type="string"><text:p/></table:table-cell>' for _ in range(n - tot))
                    res.append("</table:table-row>")
                res.append("</table:table>")
            else:
                res.append(self.para(b))
        fermer(0)
        return "".join(res)

    def ecrire(self, blocs, sortie, paysage=False):
        corps = self.blocs(blocs)
        ns = ('xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0" xmlns:style="urn:oasis:names:tc:opendocument:xmlns:style:1.0" '
              'xmlns:text="urn:oasis:names:tc:opendocument:xmlns:text:1.0" xmlns:table="urn:oasis:names:tc:opendocument:xmlns:table:1.0" '
              'xmlns:draw="urn:oasis:names:tc:opendocument:xmlns:drawing:1.0" xmlns:fo="urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0" '
              'xmlns:xlink="http://www.w3.org/1999/xlink" xmlns:svg="urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0" office:version="1.3"')
        niveaux = "".join(
            f'<text:list-level-style-bullet text:level="{i}" text:bullet-char="{"•◦▪"[(i - 1) % 3]}"><style:list-level-properties '
            f'text:list-level-position-and-space-mode="label-alignment"><style:list-level-label-alignment text:label-followed-by="listtab" '
            f'fo:text-indent="-0.635cm" fo:margin-left="{0.635 * (i + 1):.3f}cm"/></style:list-level-properties></text:list-level-style-bullet>'
            for i in range(1, 11))
        nums = "".join(
            f'<text:list-level-style-number text:level="{i}" style:num-suffix="." style:num-format="1"><style:list-level-properties '
            f'text:list-level-position-and-space-mode="label-alignment"><style:list-level-label-alignment text:label-followed-by="listtab" '
            f'fo:text-indent="-0.635cm" fo:margin-left="{0.635 * (i + 1):.3f}cm"/></style:list-level-properties></text:list-level-style-number>'
            for i in range(1, 11))
        contenu = (f'<?xml version="1.0" encoding="UTF-8"?>\n<office:document-content {ns}><office:automatic-styles>'
                   '<style:style style:name="Tab" style:family="table"><style:table-properties style:width="17cm" table:align="margins"/></style:style>'
                   f'<text:list-style style:name="LB">{niveaux}</text:list-style><text:list-style style:name="LN">{nums}</text:list-style>'
                   f'{"".join(self.styles_auto)}</office:automatic-styles><office:body><office:text>{corps or "<text:p/>"}'
                   '</office:text></office:body></office:document-content>')
        titres = "".join(
            f'<style:style style:name="Heading_20_{i}" style:display-name="Heading {i}" style:family="paragraph" style:parent-style-name="Standard" '
            f'style:next-style-name="Standard" style:default-outline-level="{i}" style:class="text"><style:paragraph-properties fo:margin-top="0.42cm" '
            f'fo:margin-bottom="0.21cm" fo:keep-with-next="always"/><style:text-properties fo:font-size="{t}pt" fo:font-weight="bold"/></style:style>'
            for i, t in self.TAILLES.items())
        w, h = ("29.7cm", "21cm") if paysage else ("21cm", "29.7cm")
        styles = (f'<?xml version="1.0" encoding="UTF-8"?>\n<office:document-styles {ns}><office:styles>'
                  '<style:default-style style:family="paragraph"><style:text-properties fo:font-family="\'Liberation Sans\'" fo:font-size="11pt" fo:language="fr" fo:country="FR"/></style:default-style>'
                  '<style:style style:name="Standard" style:family="paragraph" style:class="text"><style:paragraph-properties fo:margin-bottom="0.18cm" fo:line-height="115%"/></style:style>'
                  f'{titres}</office:styles><office:automatic-styles><style:page-layout style:name="pm1"><style:page-layout-properties fo:page-width="{w}" fo:page-height="{h}" '
                  f'style:print-orientation="{"landscape" if paysage else "portrait"}" fo:margin-top="2cm" fo:margin-bottom="2cm" fo:margin-left="2cm" fo:margin-right="2cm"/></style:page-layout>'
                  '</office:automatic-styles><office:master-styles><style:master-page style:name="Standard" style:page-layout-name="pm1"/></office:master-styles></office:document-styles>')
        manifeste = ['<?xml version="1.0" encoding="UTF-8"?>\n<manifest:manifest xmlns:manifest="urn:oasis:names:tc:opendocument:xmlns:manifest:1.0" manifest:version="1.3">',
                     '<manifest:file-entry manifest:full-path="/" manifest:media-type="application/vnd.oasis.opendocument.text"/>',
                     '<manifest:file-entry manifest:full-path="content.xml" manifest:media-type="text/xml"/>',
                     '<manifest:file-entry manifest:full-path="styles.xml" manifest:media-type="text/xml"/>']
        for i, im in enumerate(self.images, 1):
            manifeste.append(f'<manifest:file-entry manifest:full-path="Pictures/image{i}.{im.ext}" manifest:media-type="image/{im.ext}"/>')
        manifeste.append("</manifest:manifest>")
        with zipfile.ZipFile(sortie, "w", zipfile.ZIP_DEFLATED) as z:
            z.writestr(zipfile.ZipInfo("mimetype"), "application/vnd.oasis.opendocument.text", zipfile.ZIP_STORED)
            z.writestr("META-INF/manifest.xml", "\n".join(manifeste))
            z.writestr("content.xml", contenu)
            z.writestr("styles.xml", styles)
            for i, im in enumerate(self.images, 1):
                z.writestr(f"Pictures/image{i}.{im.ext}", im.donnees)


def ecrire_odt(blocs, sortie, paysage=False):
    EcrivainODT().ecrire(blocs, sortie, paysage)


# ------------------------------------------------------------------ écriture : DOCX

class EcrivainDOCX:
    TAILLES = {1: 20, 2: 16, 3: 14, 4: 13, 5: 12, 6: 12}

    def __init__(self, paysage=False):
        self.rels, self.images, self.nums, self.ndoc, self.paysage = [], [], [], 0, paysage
        self.largeur = 15398 if paysage else 9638  # zone utile en vingtièmes de point

    def rel(self, type_, cible, externe=False):
        rid = f"rId{len(self.rels) + 10}"
        self.rels.append((rid, type_, cible, externe))
        return rid

    def run(self, r):
        if r.image:
            self.images.append(r.image)
            i = len(self.images)
            rid = self.rel("image", f"media/image{i}.{r.image.ext}")
            cx, cy = int(r.image.largeur * 12700), int(r.image.hauteur * 12700)
            self.ndoc += 1
            return (f'<w:r><w:drawing><wp:inline distT="0" distB="0" distL="0" distR="0"><wp:extent cx="{cx}" cy="{cy}"/>'
                    f'<wp:docPr id="{self.ndoc}" name="Image {self.ndoc}"/><a:graphic xmlns:a="http://schemas.openxmlformats.org/drawingml/2006/main">'
                    '<a:graphicData uri="http://schemas.openxmlformats.org/drawingml/2006/picture"><pic:pic xmlns:pic="http://schemas.openxmlformats.org/drawingml/2006/picture">'
                    f'<pic:nvPicPr><pic:cNvPr id="{self.ndoc}" name="image{i}.{r.image.ext}"/><pic:cNvPicPr/></pic:nvPicPr><pic:blipFill><a:blip r:embed="{rid}"/>'
                    f'<a:stretch><a:fillRect/></a:stretch></pic:blipFill><pic:spPr><a:xfrm><a:off x="0" y="0"/><a:ext cx="{cx}" cy="{cy}"/></a:xfrm>'
                    '<a:prstGeom prst="rect"><a:avLst/></a:prstGeom></pic:spPr></pic:pic></a:graphicData></a:graphic></wp:inline></w:drawing></w:r>')
        p = []
        if r.police:
            p.append(f"<w:rFonts w:ascii={quoteattr(r.police)} w:hAnsi={quoteattr(r.police)} w:cs={quoteattr(r.police)}/>")
        if r.gras:
            p.append("<w:b/>")
        if r.ital:
            p.append("<w:i/>")
        if r.barre:
            p.append("<w:strike/>")
        couleur = r.couleur or ("0563C1" if r.lien else None)
        if couleur:
            p.append(f'<w:color w:val="{couleur}"/>')
        if r.taille:
            p.append(f'<w:sz w:val="{round(r.taille * 2)}"/><w:szCs w:val="{round(r.taille * 2)}"/>')
        if r.soul or r.lien:
            p.append('<w:u w:val="single"/>')
        if r.pos:
            p.append(f'<w:vertAlign w:val="{"superscript" if r.pos > 0 else "subscript"}"/>')
        rpr = f"<w:rPr>{''.join(p)}</w:rPr>" if p else ""
        corps = []
        for m in re.split(r"(\t|\n)", r.texte):
            if m == "\t":
                corps.append("<w:tab/>")
            elif m == "\n":
                corps.append("<w:br/>")
            elif m:
                corps.append(f'<w:t xml:space="preserve">{escape(m)}</w:t>')
        if not corps:
            return ""
        x = f"<w:r>{rpr}{''.join(corps)}</w:r>"
        if r.lien:
            if r.lien.startswith("#"):
                return f"<w:hyperlink w:anchor={quoteattr(r.lien[1:])}>{x}</w:hyperlink>"
            return f'<w:hyperlink r:id="{self.rel("hyperlink", r.lien, True)}">{x}</w:hyperlink>'
        return x

    def para(self, p, num=None):
        ppr = []
        if p.titre:
            ppr.append(f'<w:pStyle w:val="Heading{p.titre}"/>')
        elif p.liste:
            ppr.append('<w:pStyle w:val="ListParagraph"/>')
        if p.saut:
            ppr.append("<w:pageBreakBefore/>")
        if p.liste and num:
            ppr.append(f'<w:numPr><w:ilvl w:val="{min(p.niveau, 8)}"/><w:numId w:val="{num}"/></w:numPr>')
        al = {"c": "center", "r": "right", "j": "both"}.get(p.align)
        if al:
            ppr.append(f'<w:jc w:val="{al}"/>')
        return f"<w:p>{'<w:pPr>' + ''.join(ppr) + '</w:pPr>' if ppr else ''}{''.join(self.run(r) for r in p.runs)}</w:p>"

    def blocs(self, blocs, largeur=None):
        largeur = largeur or self.largeur
        res, num, precedent = [], None, None
        for b in blocs:
            if isinstance(b, Para):
                if b.liste == "num" and not (isinstance(precedent, Para) and precedent.liste):
                    self.nums.append(len(self.nums) + 3)
                    num = self.nums[-1]
                res.append(self.para(b, 1 if b.liste == "puce" else num))
            else:
                n = b.colonnes() or 1
                col = largeur // n
                res.append('<w:tbl><w:tblPr><w:tblW w:w="5000" w:type="pct"/><w:tblBorders>'
                           + "".join(f'<w:{c} w:val="single" w:sz="4" w:space="0" w:color="808080"/>' for c in ("top", "left", "bottom", "right", "insideH", "insideV"))
                           + '</w:tblBorders><w:tblLayout w:type="fixed"/><w:tblCellMar><w:left w:w="85" w:type="dxa"/><w:right w:w="85" w:type="dxa"/></w:tblCellMar></w:tblPr><w:tblGrid>'
                           + f'<w:gridCol w:w="{col}"/>' * n + "</w:tblGrid>")
                for l in b.lignes:
                    res.append("<w:tr>")
                    tot = 0
                    for c in l:
                        tcpr = f'<w:tcW w:w="{col * c.span}" w:type="dxa"/>'
                        if c.span > 1:
                            tcpr += f'<w:gridSpan w:val="{c.span}"/>'
                        if c.fond:
                            tcpr += f'<w:shd w:val="clear" w:color="auto" w:fill="{c.fond}"/>'
                        cb = [en_gras(p) if c.gras else p for p in c.blocs]
                        contenu = self.blocs(cb, col * c.span)
                        if not contenu.endswith("</w:p>"):
                            contenu += "<w:p/>"
                        res.append(f"<w:tc><w:tcPr>{tcpr}</w:tcPr>{contenu}</w:tc>")
                        tot += c.span
                    for _ in range(n - tot):
                        res.append(f'<w:tc><w:tcPr><w:tcW w:w="{col}" w:type="dxa"/></w:tcPr><w:p/></w:tc>')
                    res.append("</w:tr>")
                res.append("</w:tbl>")
            precedent = b
        return "".join(res)

    def ecrire(self, blocs, sortie):
        corps = self.blocs(blocs)
        w, h = (16838, 11906) if self.paysage else (11906, 16838)
        doc = ('<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n'
               '<w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main" '
               'xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships" '
               'xmlns:wp="http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing">'
               f'<w:body>{corps}<w:sectPr><w:pgSz w:w="{w}" w:h="{h}"{" w:orient=" + chr(34) + "landscape" + chr(34) if self.paysage else ""}/>'
               '<w:pgMar w:top="1134" w:right="1134" w:bottom="1134" w:left="1134" w:header="709" w:footer="709" w:gutter="0"/></w:sectPr></w:body></w:document>')
        titres = "".join(
            f'<w:style w:type="paragraph" w:styleId="Heading{i}"><w:name w:val="heading {i}"/><w:basedOn w:val="Normal"/><w:next w:val="Normal"/>'
            f'<w:qFormat/><w:pPr><w:keepNext/><w:spacing w:before="240" w:after="120"/><w:outlineLvl w:val="{i - 1}"/></w:pPr>'
            f'<w:rPr><w:b/><w:sz w:val="{t * 2}"/><w:szCs w:val="{t * 2}"/></w:rPr></w:style>' for i, t in self.TAILLES.items())
        styles = ('<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n<w:styles xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main">'
                  '<w:docDefaults><w:rPrDefault><w:rPr><w:rFonts w:ascii="Calibri" w:hAnsi="Calibri" w:eastAsia="Calibri" w:cs="Calibri"/>'
                  '<w:sz w:val="22"/><w:szCs w:val="22"/><w:lang w:val="fr-FR"/></w:rPr></w:rPrDefault><w:pPrDefault><w:pPr>'
                  '<w:spacing w:after="100" w:line="264" w:lineRule="auto"/></w:pPr></w:pPrDefault></w:docDefaults>'
                  '<w:style w:type="paragraph" w:default="1" w:styleId="Normal"><w:name w:val="Normal"/><w:qFormat/></w:style>'
                  '<w:style w:type="paragraph" w:styleId="ListParagraph"><w:name w:val="List Paragraph"/><w:basedOn w:val="Normal"/><w:pPr><w:spacing w:after="40"/></w:pPr></w:style>'
                  f'{titres}</w:styles>')

        def niveaux(fmt):
            return "".join(
                f'<w:lvl w:ilvl="{i}"><w:start w:val="1"/><w:numFmt w:val="{fmt}"/>'
                f'<w:lvlText w:val="{("•◦▪"[i % 3]) if fmt == "bullet" else "%" + str(i + 1) + "."}"/><w:lvlJc w:val="left"/>'
                f'<w:pPr><w:ind w:left="{720 * (i + 1)}" w:hanging="360"/></w:pPr></w:lvl>' for i in range(9))

        numerotation = ('<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n<w:numbering xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main">'
                        f'<w:abstractNum w:abstractNumId="0"><w:multiLevelType w:val="hybridMultilevel"/>{niveaux("bullet")}</w:abstractNum>'
                        f'<w:abstractNum w:abstractNumId="1"><w:multiLevelType w:val="hybridMultilevel"/>{niveaux("decimal")}</w:abstractNum>'
                        '<w:num w:numId="1"><w:abstractNumId w:val="0"/></w:num>'
                        + "".join(f'<w:num w:numId="{n}"><w:abstractNumId w:val="1"/><w:lvlOverride w:ilvl="0"><w:startOverride w:val="1"/></w:lvlOverride></w:num>'
                                  for n in self.nums) + "</w:numbering>")
        T = "http://schemas.openxmlformats.org/officeDocument/2006/relationships/"
        rels = ['<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">',
                f'<Relationship Id="rId1" Type="{T}styles" Target="styles.xml"/>',
                f'<Relationship Id="rId2" Type="{T}numbering" Target="numbering.xml"/>']
        for rid, t, cible, ext in self.rels:
            rels.append(f'<Relationship Id="{rid}" Type="{T}{t}" Target={quoteattr(cible)}{" TargetMode=" + chr(34) + "External" + chr(34) if ext else ""}/>')
        rels.append("</Relationships>")
        types = ('<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">'
                 '<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>'
                 '<Default Extension="xml" ContentType="application/xml"/><Default Extension="png" ContentType="image/png"/>'
                 '<Default Extension="jpeg" ContentType="image/jpeg"/><Default Extension="gif" ContentType="image/gif"/>'
                 '<Override PartName="/word/document.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/>'
                 '<Override PartName="/word/styles.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml"/>'
                 '<Override PartName="/word/numbering.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.numbering+xml"/>'
                 '</Types>')
        racine = ('<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
                  f'<Relationship Id="rId1" Type="{T}officeDocument" Target="word/document.xml"/></Relationships>')
        with zipfile.ZipFile(sortie, "w", zipfile.ZIP_DEFLATED) as z:
            z.writestr("[Content_Types].xml", types)
            z.writestr("_rels/.rels", racine)
            z.writestr("word/document.xml", doc)
            z.writestr("word/styles.xml", styles)
            z.writestr("word/numbering.xml", numerotation)
            z.writestr("word/_rels/document.xml.rels", "".join(rels))
            for i, im in enumerate(self.images, 1):
                z.writestr(f"word/media/image{i}.{im.ext}", im.donnees)


def ecrire_docx(blocs, sortie, paysage=False):
    EcrivainDOCX(paysage).ecrire(blocs, sortie)


# ------------------------------------------------------------------ écriture : RTF

def ecrire_rtf(blocs, sortie):
    polices, couleurs = ["Liberation Sans"], []

    def idx_police(p):
        if p not in polices:
            polices.append(p)
        return polices.index(p)

    def idx_couleur(c):
        if c not in couleurs:
            couleurs.append(c)
        return couleurs.index(c) + 1

    def echappe(t):
        res = []
        for ch in t:
            o = ord(ch)
            if ch in "\\{}":
                res.append("\\" + ch)
            elif ch == "\n":
                res.append("\\line ")
            elif ch == "\t":
                res.append("\\tab ")
            elif o < 128:
                res.append(ch)
            elif o < 0x10000:
                res.append(f"\\u{o if o < 32768 else o - 65536}?")
            else:
                o -= 0x10000
                for s in (0xD800 + (o >> 10), 0xDC00 + (o & 0x3FF)):
                    res.append(f"\\u{s - 65536}?")
        return "".join(res)

    def runs(rs, gras_force=False, taille_titre=None):
        res = []
        for r in rs:
            if r.image:
                im = r.image
                if im.ext not in ("png", "jpeg"):
                    try:
                        ch = GdkPixbuf.PixbufLoader()
                        ch.write(im.donnees)
                        ch.close()
                        ok, buf = ch.get_pixbuf().save_to_bufferv("png", [], [])
                        donnees, ext = bytes(buf), "png"
                    except GLib.Error:
                        continue
                else:
                    donnees, ext = im.donnees, im.ext
                hx = donnees.hex()
                hx = "\n".join(hx[i:i + 128] for i in range(0, len(hx), 128))
                res.append(f"{{\\pict\\{'pngblip' if ext == 'png' else 'jpegblip'}\\picwgoal{round(im.largeur * 20)}\\pichgoal{round(im.hauteur * 20)}\n{hx}}}")
                continue
            c = []
            if r.gras or gras_force:
                c.append("\\b")
            if r.ital:
                c.append("\\i")
            if r.soul or r.lien:
                c.append("\\ul")
            if r.barre:
                c.append("\\strike")
            if r.pos:
                c.append("\\super" if r.pos > 0 else "\\sub")
            t = r.taille or taille_titre
            if t:
                c.append(f"\\fs{round(t * 2)}")
            if r.couleur or r.lien:
                c.append(f"\\cf{idx_couleur(r.couleur or '0563C1')}")
            if r.police:
                c.append(f"\\f{idx_police(r.police)}")
            texte = echappe(r.texte)
            if r.lien:
                res.append(f'{{\\field{{\\*\\fldinst HYPERLINK "{echappe(r.lien)}"}}{{\\fldrslt{{{"".join(c)} {texte}}}}}}}')
            else:
                res.append(f"{{{''.join(c)} {texte}}}" if c else texte)
        return "".join(res)

    TAILLES = {1: 20, 2: 16, 3: 14, 4: 13, 5: 12, 6: 12}

    def para(b, pre, intbl=False):
        al = {"c": "\\qc", "r": "\\qr", "j": "\\qj"}.get(b.align, "\\ql")
        d = "\\pard\\plain" + ("\\intbl" if intbl else "") + al + ("\\pagebb" if b.saut else "")
        if b.titre:
            d += f"\\outlinelevel{b.titre - 1}\\sb240\\sa120"
        else:
            d += "\\sa120"
        if pre:
            g = 360 * (b.niveau + 1)
            d += f"\\fi-360\\li{g}"
            pre = f"{{{echappe(pre)}\\tab}}"
        return d + " " + (pre or "") + runs(b.runs, bool(b.titre), TAILLES.get(b.titre)) + ("" if intbl else "\\par\n")

    corps = []
    for b, pre in avec_numeros(blocs):
        if isinstance(b, Tableau):
            n = b.colonnes() or 1
            col = 9638 // n
            for l in b.lignes:
                ligne = ["\\trowd\\trgaph85"]
                x = 0
                for c in l:
                    x += col * c.span
                    fond = f"\\clcbpat{idx_couleur(c.fond)}" if c.fond else ""
                    ligne.append(f"{fond}\\clbrdrt\\brdrs\\brdrw10\\clbrdrl\\brdrs\\brdrw10\\clbrdrb\\brdrs\\brdrw10\\clbrdrr\\brdrs\\brdrw10\\cellx{x}")
                corps.append("".join(ligne) + "\n")
                for c in l:
                    ps = [p for p in c.blocs if isinstance(p, Para)] or [Para()]
                    for i, p in enumerate(ps):
                        if c.gras:
                            p = en_gras(p)
                        corps.append(para(p, None, True) + ("\\par " if i < len(ps) - 1 else "\\cell\n"))
                corps.append("\\row\n")
            corps.append("\\pard\\par\n")
        else:
            corps.append(para(b, pre))
    corps = "".join(corps)  # calcule polices et couleurs avant l'en-tête
    entete = ("{\\rtf1\\ansi\\ansicpg1252\\deff0\\uc1{\\fonttbl" + "".join(f"{{\\f{i}\\fnil {echappe(p)};}}" for i, p in enumerate(polices))
              + "}{\\colortbl;" + "".join(f"\\red{int(c[0:2], 16)}\\green{int(c[2:4], 16)}\\blue{int(c[4:6], 16)};" for c in couleurs)
              + "}\\paperw11906\\paperh16838\\margl1134\\margr1134\\margt1134\\margb1134\\fs22\n")
    with open(sortie, "w", encoding="ascii") as f:
        f.write(entete + corps + "}\n")


# ------------------------------------------------------------------ écriture : PDF

class EcrivainPDF:
    TAILLES = {1: 20, 2: 16, 3: 14, 4: 13, 5: 12, 6: 11.5}

    def __init__(self, sortie, paysage=False, taille=11):
        import cairo
        self.cairo = cairo
        self.W, self.H = (841.89, 595.28) if paysage else (595.28, 841.89)
        self.M = 56.7
        self.taille = taille
        self.surf = cairo.PDFSurface(sortie, self.W, self.H)
        self.cr = cairo.Context(self.surf)
        self.y = self.M

    def page(self):
        self.surf.show_page()
        self.y = self.M

    def place(self, h):
        if self.y + h > self.H - self.M and self.y > self.M + 1:
            self.page()

    def mise_en_page(self, markup, largeur, align="l", indent=0):
        gi.require_version("Pango", "1.0")
        gi.require_version("PangoCairo", "1.0")
        from gi.repository import Pango, PangoCairo
        lay = PangoCairo.create_layout(self.cr)
        PangoCairo.context_set_resolution(lay.get_context(), 72)
        lay.context_changed()
        fd = Pango.FontDescription.from_string("Liberation Sans, DejaVu Sans")
        fd.set_size(int(self.taille * Pango.SCALE))
        lay.set_font_description(fd)
        lay.set_markup(markup, -1)
        lay.set_width(int(max(largeur, 1) * Pango.SCALE))
        lay.set_wrap(Pango.WrapMode.WORD_CHAR)
        lay.set_indent(int(indent * Pango.SCALE))
        lay.set_alignment({"c": Pango.Alignment.CENTER, "r": Pango.Alignment.RIGHT}.get(align, Pango.Alignment.LEFT))
        lay.set_justify(align == "j")
        return lay

    def balisage(self, runs, gras=False, taille=None):
        from pptx_pdf import police
        res = []
        for r in runs:
            if r.image or not r.texte:
                continue
            a = []
            if r.police:
                a.append(f"font_family={quoteattr(police(r.police))}")
            t = r.taille or taille
            if r.pos:
                t = (t or self.taille) * .7
                a.append(f'rise="{int((t or self.taille) * (400 if r.pos > 0 else -200))}"')
            if t:
                a.append(f'size="{int(t * 1024)}"')
            if r.gras or gras:
                a.append('weight="bold"')
            if r.ital:
                a.append('style="italic"')
            if r.soul or r.lien:
                a.append('underline="single"')
            if r.barre:
                a.append('strikethrough="true"')
            c = r.couleur or ("0563C1" if r.lien else None)
            if c:
                a.append(f'foreground="#{c}"')
            t = escape(r.texte).replace("\n", "\u2028")
            res.append(f"<span {' '.join(a)}>{t}</span>" if a else t)
        return "".join(res)

    def lignes(self, lay, x):
        """dessine une mise en page ligne par ligne, en changeant de page si besoin"""
        from gi.repository import Pango, PangoCairo
        it = lay.get_iter()
        haut = None
        while True:
            ext = it.get_line_extents()[1]
            h = ext.height / Pango.SCALE
            if self.y + h > self.H - self.M and self.y > self.M + 1:
                self.page()
            base = it.get_baseline() / Pango.SCALE - ext.y / Pango.SCALE
            self.cr.move_to(x + ext.x / Pango.SCALE, self.y + base)
            PangoCairo.show_layout_line(self.cr, it.get_line_readonly())
            self.y += h
            if not it.next_line():
                break

    def image(self, im, x, largeur, align):
        cairo = self.cairo
        k = min(1, largeur / im.largeur) if im.largeur else 1
        w, h = im.largeur * k, im.hauteur * k
        if h > self.H - 2 * self.M:
            k2 = (self.H - 2 * self.M) / h
            w, h = w * k2, h * k2
        self.place(h)
        try:
            ch = GdkPixbuf.PixbufLoader()
            ch.write(im.donnees)
            ch.close()
            pix = ch.get_pixbuf()
            if im.ext == "jpeg" and not pix.get_has_alpha():
                s = cairo.ImageSurface(cairo.FORMAT_RGB24, pix.get_width(), pix.get_height())
                s.set_mime_data(cairo.MIME_TYPE_JPEG, im.donnees)
            else:
                ok, png = pix.save_to_bufferv("png", [], [])
                s = cairo.ImageSurface.create_from_png(io.BytesIO(bytes(png)))
        except (GLib.Error, cairo.Error):
            return
        dx = {"c": (largeur - w) / 2, "r": largeur - w}.get(align, 0)
        self.cr.save()
        self.cr.translate(x + dx, self.y)
        self.cr.scale(w / s.get_width(), h / s.get_height())
        self.cr.set_source_surface(s, 0, 0)
        self.cr.paint()
        self.cr.restore()
        self.y += h + 4

    def para(self, p, pre, x, largeur):
        from gi.repository import Pango, PangoCairo
        if p.saut and self.y > self.M + 1:
            self.page()
        taille = self.TAILLES.get(p.titre)
        if p.titre:
            self.y += 10 if self.y > self.M else 0
        decal = 22 * (p.niveau + 1) if pre else 0
        # texte et images, dans l'ordre
        groupes, courant = [], []
        for r in p.runs:
            if r.image:
                if courant:
                    groupes.append(courant)
                    courant = []
                groupes.append(r.image)
            else:
                courant.append(r)
        if courant or not groupes:
            groupes.append(courant)
        premier = True
        for g in groupes:
            if isinstance(g, Image):
                self.image(g, x + decal, largeur - decal, p.align)
                continue
            lay = self.mise_en_page(self.balisage(g, bool(p.titre), taille), largeur - decal, p.align)
            if premier and pre:
                self.place(lay.get_iter().get_line_extents()[1].height / Pango.SCALE)
                pl = self.mise_en_page(escape(pre), 20)
                self.cr.move_to(x + decal - 16, self.y + (lay.get_baseline() - pl.get_baseline()) / Pango.SCALE)
                self.cr.set_source_rgb(0, 0, 0)
                PangoCairo.show_layout(self.cr, pl)
            self.cr.set_source_rgb(0, 0, 0)
            self.lignes(lay, x + decal)
            premier = False
        self.y += 6 if not p.liste else 2

    def tableau(self, t, x, largeur):
        from gi.repository import Pango, PangoCairo
        n = t.colonnes() or 1
        # largeur des colonnes selon la longueur des textes
        poids = [1.0] * n
        for l in t.lignes:
            j = 0
            for c in l:
                if c.span == 1 and j < n:
                    long_ = max((len(s) for p in c.blocs if isinstance(p, Para) for s in p.texte.split()), default=1)
                    tot = sum(len(p.texte) for p in c.blocs if isinstance(p, Para))
                    poids[j] = max(poids[j], min(tot, 40) + long_)
                j += c.span
        cols = [largeur * p / sum(poids) for p in poids]
        xs = [x + sum(cols[:i]) for i in range(n + 1)]
        pad = 4
        cr = self.cr
        for l in t.lignes:
            cellules, j = [], 0
            for c in l:
                if j >= n:
                    break
                w = xs[min(j + c.span, n)] - xs[j]
                texte = "\u2028".join(self.balisage(p.runs, c.gras or bool(p.titre)) for p in c.blocs if isinstance(p, Para))
                lay = self.mise_en_page(texte, w - 2 * pad, next((p.align for p in c.blocs if isinstance(p, Para)), "l"))
                cellules.append((xs[j], w, c, lay))
                j += c.span
            h = max((lay.get_extents()[1].height / Pango.SCALE for *_, lay in cellules), default=10) + 2 * pad
            self.place(h)
            for cx, w, c, lay in cellules:
                cr.rectangle(cx, self.y, w, h)
                if c.fond:
                    cr.set_source_rgb(*(int(c.fond[i:i + 2], 16) / 255 for i in (0, 2, 4)))
                    cr.fill_preserve()
                cr.set_source_rgb(.5, .5, .5)
                cr.set_line_width(.5)
                cr.stroke()
                cr.set_source_rgb(0, 0, 0)
                cr.move_to(cx + pad, self.y + pad)
                PangoCairo.show_layout(cr, lay)
            self.y += h
        self.y += 8

    def ecrire(self, blocs):
        largeur = self.W - 2 * self.M
        for b, pre in avec_numeros(blocs):
            if isinstance(b, Tableau):
                self.tableau(b, self.M, largeur)
            else:
                self.para(b, pre, self.M, largeur)
        self.surf.finish()


def ecrire_pdf(blocs, sortie, paysage=False, taille=11):
    EcrivainPDF(sortie, paysage, taille).ecrire(blocs)


# ------------------------------------------------------------------ aiguillage

LECTEURS = {"docx": lire_docx, "odt": lire_odt, "rtf": lire_rtf, "txt": lire_txt, "html": lire_html}
ECRIVAINS = {"docx": ecrire_docx, "odt": ecrire_odt, "rtf": ecrire_rtf, "txt": ecrire_txt, "html": ecrire_html, "pdf": ecrire_pdf}


def lire(chemin, ext):
    return LECTEURS[ext](chemin)


def ecrire(blocs, sortie, vers, **kw):
    if vers == "html":
        return ecrire_html(blocs, sortie, kw.get("titre", "Document"))
    if vers in ("txt", "rtf"):
        return ECRIVAINS[vers](blocs, sortie)
    return ECRIVAINS[vers](blocs, sortie, kw.get("paysage", False))
