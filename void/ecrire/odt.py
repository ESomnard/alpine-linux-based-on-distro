"""
Plume Écrire — lire et écrire des fichiers ODT.

Ouverture : content.xml devient une page HTML modifiable.
Enregistrement : la page redevient content.xml ; tout le reste du fichier (styles, en-têtes, images,
réglages…) est gardé tel quel. Ce que l'éditeur ne sait pas modifier (notes de bas de page, champs,
zones de texte, sommaires…) est affiché en bloc protégé (data-o = numéro du nœud XML d'origine) et
réécrit à l'identique.

Attributs HTML : data-p / data-t = style de paragraphe / de texte ; data-w = nœud dont on reprend les
attributs (listes, tableaux, liens) ; data-o = nœud repris entier.
"""
import hashlib
import html
import os
import re
import tempfile
import zipfile
from xml.dom import minidom
from xml.parsers.expat import ExpatError

MIME = "application/vnd.oasis.opendocument.text"
MIMES = (MIME, MIME + "-template")
TAILLE_MAX = 600 * 1024 * 1024
U = "urn:oasis:names:tc:opendocument:xmlns:"
NS = {"office": U + "office:1.0", "style": U + "style:1.0", "text": U + "text:1.0", "table": U + "table:1.0",
      "draw": U + "drawing:1.0", "fo": U + "xsl-fo-compatible:1.0", "svg": U + "svg-compatible:1.0",
      "xlink": "http://www.w3.org/1999/xlink"}
DECL = " ".join(f'xmlns:{k}="{v}"' for k, v in NS.items()) + ' office:version="1.2"'
XML = '<?xml version="1.0" encoding="UTF-8"?>\n'

# début de office:text, invisible, gardé tel quel
PRELUDE = {"text:sequence-decls", "text:variable-decls", "text:user-field-decls", "text:tracked-changes",
           "office:forms", "text:dde-connection-decls", "text:alphabetical-index-auto-mark-file"}
MUETS = {"text:bookmark", "text:bookmark-start", "text:bookmark-end", "text:reference-mark", "text:reference-mark-start",
         "text:reference-mark-end", "text:change", "text:change-start", "text:change-end", "office:annotation-end"}
BLOCS = {"p", "h1", "h2", "h3", "h4", "h5", "h6", "div", "ul", "ol", "table", "blockquote", "pre"}
TITRES = {1: "18pt", 2: "15pt", 3: "13pt", 4: "12pt", 5: "11pt", 6: "10pt"}


class Erreur(Exception):
    """Erreur à montrer telle quelle à l'utilisateur."""


def _a(n, nom):
    return n.getAttribute(nom)


def _elts(n):
    return [c for c in n.childNodes if c.nodeType == c.ELEMENT_NODE]


def _texte(n):
    if n.nodeType in (n.TEXT_NODE, n.CDATA_SECTION_NODE):
        return n.data
    return "".join(_texte(c) for c in n.childNodes)


def _px(v):
    """longueur ODF -> pixels (96 par pouce), ou None"""
    m = re.fullmatch(r"\s*(-?[\d.]+)\s*(cm|mm|in|pt|pc|px)\s*", v or "")
    try:
        return m and float(m[1]) * {"cm": 96 / 2.54, "mm": 96 / 25.4, "in": 96, "pt": 96 / 72, "pc": 16, "px": 1}[m[2]]
    except ValueError:
        return None


def _sur(v):
    """valeur CSS sans danger (le document peut venir de n'importe où)"""
    return v if v and re.fullmatch(r"[\w\s.,#%+-]+", v) else ""


def _police(v):
    v = re.sub(r"[^\w\s.-]", "", v.split(",")[0].split(";")[0]).strip()
    return f"'{v}'" if v else ""


def _nom_css(s):
    return "".join(c if re.match(r"[A-Za-z0-9_-]", c) else f"\\{ord(c):x} " for c in s)


def _entier(v, defaut, maxi):
    try:
        return max(1, min(int(v), maxi))
    except ValueError:
        return defaut


def _xml(octets):
    try:
        return minidom.parseString(octets)
    except (ExpatError, ValueError) as e:
        raise Erreur(f"Document abîmé ({e}).")


# ------------------------------------------------------------------ document vierge

def _vierge():
    st = [f'<style:style style:name="Heading_20_{n}" style:display-name="Heading {n}" style:family="paragraph" '
          f'style:parent-style-name="Standard" style:next-style-name="Standard" style:default-outline-level="{n}">'
          f'<style:paragraph-properties fo:margin-top="0.4cm" fo:margin-bottom="0.2cm" fo:keep-with-next="always"/>'
          f'<style:text-properties fo:font-size="{t}" fo:font-weight="bold"/></style:style>' for n, t in TITRES.items()]
    styles = (f"{XML}<office:document-styles {DECL}><office:styles>"
              '<style:default-style style:family="paragraph"><style:text-properties fo:font-family="Liberation Sans" '
              'fo:font-size="11pt" fo:language="fr" fo:country="FR"/></style:default-style>'
              '<style:style style:name="Standard" style:family="paragraph" style:class="text">'
              '<style:paragraph-properties fo:margin-top="0cm" fo:margin-bottom="0.2cm" fo:line-height="110%"/></style:style>'
              f'{"".join(st)}</office:styles><office:automatic-styles><style:page-layout style:name="pl">'
              '<style:page-layout-properties fo:page-width="21cm" fo:page-height="29.7cm" style:print-orientation="portrait" '
              'fo:margin-top="2cm" fo:margin-bottom="2cm" fo:margin-left="2cm" fo:margin-right="2cm"/>'
              '</style:page-layout></office:automatic-styles><office:master-styles>'
              '<style:master-page style:name="Standard" style:page-layout-name="pl"/></office:master-styles>'
              '</office:document-styles>')
    contenu = (f"{XML}<office:document-content {DECL}><office:automatic-styles/><office:body><office:text>"
               '<text:p text:style-name="Standard"/></office:text></office:body></office:document-content>')
    manif = (f'{XML}<manifest:manifest xmlns:manifest="{U}manifest:1.0" manifest:version="1.2">'
             f'<manifest:file-entry manifest:full-path="/" manifest:media-type="{MIME}"/>'
             '<manifest:file-entry manifest:full-path="content.xml" manifest:media-type="text/xml"/>'
             '<manifest:file-entry manifest:full-path="styles.xml" manifest:media-type="text/xml"/></manifest:manifest>')
    return {"content.xml": contenu.encode(), "styles.xml": styles.encode(), "META-INF/manifest.xml": manif.encode()}


class Document:
    def __init__(self, chemin=None):
        self.parts = self._lire(chemin) if chemin else _vierge()
        if "content.xml" not in self.parts:
            raise Erreur("Ce fichier n'est pas un document ODT.")
        self.content = _xml(self.parts["content.xml"])
        self.parts.setdefault("styles.xml", _vierge()["styles.xml"])
        self.sdom = _xml(self.parts["styles.xml"])
        corps = self.content.getElementsByTagName("office:text")
        if not corps:
            raise Erreur("Ce fichier n'est pas un document texte.")
        self.corps = corps[0]
        self.noeuds = []
        self._styles()

    @staticmethod
    def depuis_texte(txt):
        d = Document()
        for c in list(d.corps.childNodes):
            d.corps.removeChild(c)
        for l in txt.splitlines() or [""]:
            p = d.content.createElement("text:p")
            p.setAttribute("text:style-name", "Standard")
            _Ecriture.ecrire_texte(d.content, p, _propre(l), [True])
            d.corps.appendChild(p)
        return d

    @staticmethod
    def _lire(chemin):
        try:
            with zipfile.ZipFile(chemin) as z:
                if sum(i.file_size for i in z.infolist()) > TAILLE_MAX:
                    raise Erreur("Ce document est trop gros.")
                parts = {i.filename: z.read(i) for i in z.infolist() if not i.is_dir()}
        except zipfile.BadZipFile:
            raise Erreur("Ce fichier n'est pas un document ODT, ou il est abîmé.")
        except OSError as e:
            raise Erreur(f"Impossible de lire le fichier : {e.strerror}")
        except (RuntimeError, NotImplementedError):
            raise Erreur("Ce document est protégé par un mot de passe.")
        if b"encryption-data" in parts.get("META-INF/manifest.xml", b""):
            raise Erreur("Ce document est protégé par un mot de passe.")
        mime = parts.pop("mimetype", MIME.encode()).decode("ascii", "replace").strip()
        if mime not in MIMES:
            raise Erreur("Ce fichier n'est pas un document texte ODT.")
        return parts

    # -------------------------------------------------------------- styles

    def _styles(self):
        self.st, self.listes, self.defaut, self.polices = {}, {}, {}, {}
        for dom, zones in ((self.sdom, ("office:styles",)), (self.content, ("office:automatic-styles",))):
            for f in dom.getElementsByTagName("style:font-face"):
                self.polices[_a(f, "style:name")] = _a(f, "svg:font-family").strip("'\" ")
            for z in zones:
                for zone in dom.getElementsByTagName(z):
                    for s in _elts(zone):
                        if s.tagName == "style:style":
                            self.st[_a(s, "style:family"), _a(s, "style:name")] = s
                        elif s.tagName == "style:default-style":
                            self.defaut[_a(s, "style:family")] = s
                        elif s.tagName == "text:list-style":
                            self.listes[_a(s, "style:name")] = s
        self.autos = {(_a(s, "style:family"), _a(s, "style:name"))
                      for z in self.content.getElementsByTagName("office:automatic-styles") for s in _elts(z)}

    def _props(self, fam, nom, defaut=False):
        """propriétés d'un style, parents compris"""
        chaine, vus = [], set()
        s = self.st.get((fam, nom))
        while s is not None and id(s) not in vus:
            vus.add(id(s))
            chaine.append(s)
            s = self.st.get((fam, _a(s, "style:parent-style-name")))
        if defaut and fam in self.defaut:
            chaine.append(self.defaut[fam])
        p = {}
        for s in reversed(chaine):
            for e in _elts(s):
                if e.tagName not in ("style:text-properties", "style:paragraph-properties", "style:table-properties",
                                     "style:table-column-properties", "style:table-cell-properties"):
                    continue
                for k, v in e.attributes.items():
                    if e.tagName != "style:paragraph-properties" and k == "fo:background-color" and fam == "paragraph":
                        k = "fond-texte"
                    if k == "fo:font-size" and v.endswith("%"):
                        av = p.get(k, "")
                        m = re.match(r"([\d.]+)(\D+)$", av)
                        try:
                            v = f"{float(m[1]) * float(v[:-1]) / 100:g}{m[2]}" if m else v
                        except ValueError:
                            continue
                    if k == "style:font-name":
                        p.pop("fo:font-family", None)
                    p[k] = v
        return p

    def _css(self, p, paragraphe):
        c = []

        def pose(css, v):
            v = _sur(v)
            if v:
                c.append(f"{css}:{v}")
        for odf, css in (("fo:font-weight", "font-weight"), ("fo:font-style", "font-style"), ("fo:font-size", "font-size"),
                         ("fo:color", "color"), ("fo:font-variant", "font-variant"), ("fo:text-transform", "text-transform"),
                         ("fo:letter-spacing", "letter-spacing")):
            pose(css, p.get(odf))
        f = p.get("fo:font-family") or self.polices.get(p.get("style:font-name"), p.get("style:font-name", ""))
        if _police(f):
            c.append(f"font-family:{_police(f)}")
        traits = [t for k, t in (("style:text-underline-style", "underline"), ("style:text-line-through-style", "line-through"))
                  if p.get(k, "none") != "none"]
        if traits:
            c.append("text-decoration:" + " ".join(traits))
        pos = p.get("style:text-position", "").split()
        if pos and pos[0] not in ("0%",):
            haut = pos[0] == "super" or (pos[0][:1].isdigit())
            c.append(f"vertical-align:{'super' if haut else 'sub'};font-size:{_sur(pos[1]) if len(pos) > 1 else '58%'};line-height:1")
        if not paragraphe:
            pose("background-color", p.get("fo:background-color"))
            return ";".join(c), ""
        pose("background-color", p.get("fo:background-color"))
        pose("text-align", {"left": "start", "right": "end"}.get(p.get("fo:text-align"), p.get("fo:text-align")))
        h = p.get("fo:line-height", "")
        if h.endswith("%") and re.fullmatch(r"[\d.]+%", h):
            c.append(f"line-height:{float(h[:-1]) * 1.17 / 100:.2f}")
        elif h != "normal":
            pose("line-height", h)
        for k in ("margin-top", "margin-bottom"):
            pose(k, p.get("fo:" + k) or p.get("fo:margin"))
        for k in ("border", "border-top", "border-bottom", "border-left", "border-right", "padding"):
            pose(k, p.get("fo:" + k))
        if p.get("fo:break-before") == "page":
            c.append("break-before:page")
        # marges latérales et retrait : pas pour les listes (elles ont les leurs)
        l = []
        for k in ("margin-left", "margin-right", "text-indent"):
            v = _sur(p.get("fo:" + k) or (p.get("fo:margin") if k != "text-indent" else ""))
            if v:
                l.append(f"{k}:{v}")
        return ";".join(c), ";".join(l)

    def css(self):
        r = []
        base, _ = self._css(self._props("paragraph", "", True), True)
        r.append("#doc{font-size:12pt;font-family:'Liberation Serif'}")
        r.append(f"#doc :is(p,h1,h2,h3,h4,h5,h6,li){{{base}}}")

        def regle(sel_p, nom):
            c, l = self._css(self._props("paragraph", nom), True)
            r.append(f"#doc {sel_p}{{{c}}}")
            if l:
                r.append(f"#doc {sel_p}:not(li){{{l}}}")
        regle(":is(p,li):not([data-p])", "Standard")
        for n, t in TITRES.items():
            if ("paragraph", f"Heading_20_{n}") in self.st:
                regle(f"h{n}:not([data-p])", f"Heading_20_{n}")
            else:
                r.append(f"#doc h{n}:not([data-p]){{font-size:{t};font-weight:bold;margin:.4cm 0 .2cm}}")
        for fam, nom in self.st:
            if fam == "paragraph":
                regle(f'[data-p="{_nom_css(nom)}"]', nom)
            elif fam == "text":
                c, _ = self._css(self._props("text", nom), False)
                if c:
                    r.append(f'#doc [data-t="{_nom_css(nom)}"]{{{c}}}')
        return "\n".join(r)

    def page(self):
        """dimensions de la page et marges, en pixels"""
        d = {"w": 793.7, "h": 1122.5, "t": 75.6, "b": 75.6, "l": 75.6, "r": 75.6}
        for m in self.sdom.getElementsByTagName("style:master-page")[:1]:
            for pl in self.sdom.getElementsByTagName("style:page-layout"):
                if _a(pl, "style:name") != _a(m, "style:page-layout-name"):
                    continue
                for p in pl.getElementsByTagName("style:page-layout-properties")[:1]:
                    for k, odf in (("w", "page-width"), ("h", "page-height"), ("t", "margin-top"), ("b", "margin-bottom"),
                                   ("l", "margin-left"), ("r", "margin-right")):
                        v = _px(_a(p, "fo:" + odf) or (_a(p, "fo:margin") if k in "tblr" else ""))
                        if v is not None and v >= 0:
                            d[k] = v
        if d["w"] - d["l"] - d["r"] < 100 or d["h"] - d["t"] - d["b"] < 100:
            return {"w": 793.7, "h": 1122.5, "t": 75.6, "b": 75.6, "l": 75.6, "r": 75.6}
        return d

    # -------------------------------------------------------------- ODT -> HTML

    def html(self, dossier):
        """corps HTML ; les images sont posées dans dossier/images"""
        self.dossier = dossier
        os.makedirs(os.path.join(dossier, "images"), exist_ok=True)
        self.noeuds = []
        self.prelude = [c for c in _elts(self.corps) if c.tagName in PRELUDE]
        return self._blocs(self.corps) or "<p><br/></p>"

    def _num(self, n):
        self.noeuds.append(n)
        return len(self.noeuds) - 1

    def _blocs(self, n):
        x = []
        for c in _elts(n):
            t = c.tagName
            if t in PRELUDE or t == "text:soft-page-break":
                continue
            if t in ("text:p", "text:h"):
                x.append(self._para(c))
            elif t == "text:list":
                x.append(self._liste(c, None, 1))
            elif t == "table:table":
                x.append(self._tableau(c))
            elif t == "text:section":
                x.append(f'<div data-w="{self._num(c)}">{self._blocs(c) or "<p><br/></p>"}</div>')
            else:
                im = self._image(c) if t == "draw:frame" else None
                if im:
                    x.append(f'<div class="bloc" contenteditable="false" data-o="{self._num(c)}">{im}</div>')
                else:
                    txt = "\n".join(filter(None, (_texte(e).strip() for e in c.getElementsByTagName("text:p")))) or _texte(c).strip()
                    x.append(f'<div class="bloc protege" contenteditable="false" data-o="{self._num(c)}">'
                             f'{html.escape(txt[:20000]) or "Élément protégé"}</div>')
        return "".join(x)

    def _balise(self, c):
        if c.tagName == "text:h":
            return f"h{_entier(_a(c, 'text:outline-level'), 1, 6)}"
        return "p"

    def _para(self, c, balise=None, suite=""):
        b = balise or self._balise(c)
        x = self._inline(c, [True])
        nom = _a(c, "text:style-name")
        p = f' data-p="{html.escape(nom)}"' if nom else ""
        return f"<{b}{p}>{x or '<br/>'}{suite}</{b}>"

    def _inline(self, n, esp):
        x = []
        for c in n.childNodes:
            if c.nodeType in (c.TEXT_NODE, c.CDATA_SECTION_NODE):
                s = re.sub(r"[ \t\r\n]+", " ", c.data)
                if esp[0] and s.startswith(" "):
                    s = s[1:]
                if s:
                    esp[0] = s.endswith(" ")
                x.append(html.escape(s))
                continue
            if c.nodeType != c.ELEMENT_NODE:
                continue
            t = c.tagName
            if t == "text:s":
                x.append(" " * _entier(_a(c, "text:c"), 1, 2000))
                esp[0] = False
            elif t == "text:tab":
                x.append("\t")
                esp[0] = False
            elif t == "text:line-break":
                # en toute fin de paragraphe, le navigateur ignore le dernier <br>
                x.append("<br/>" if _suite(c) else "<br/><br/>")
                esp[0] = True
            elif t == "text:span":
                nom = _a(c, "text:style-name")
                x.append(f'<span data-t="{html.escape(nom)}">{self._inline(c, esp)}</span>' if nom else self._inline(c, esp))
            elif t == "text:a":
                x.append(f'<a data-w="{self._num(c)}" href="{html.escape(_lien(_a(c, "xlink:href")))}">{self._inline(c, esp)}</a>')
            elif t == "text:soft-page-break":
                continue
            else:
                x.append(self._opaque(c))
                esp[0] = False
        return "".join(x)

    def _opaque(self, c):
        n = self._num(c)
        t = c.tagName
        if t in MUETS:
            return f'<span class="muet" contenteditable="false" data-o="{n}"></span>'
        if t == "draw:frame":
            im = self._image(c, n)
            if im:
                return im
        if t == "text:note":
            appel = "".join(_texte(e) for e in c.getElementsByTagName("text:note-citation"))
            note = "".join(_texte(e) for e in c.getElementsByTagName("text:note-body"))
            return (f'<span class="note" contenteditable="false" data-o="{n}" title="{html.escape(note[:2000])}">'
                    f'{html.escape(appel) or "*"}</span>')
        if t == "office:annotation":
            return f'<span class="note" contenteditable="false" data-o="{n}" title="{html.escape(_texte(c)[:2000])}">💬</span>'
        return f'<span class="champ" contenteditable="false" data-o="{n}">{html.escape(_texte(c).strip()[:5000]) or "▣"}</span>'

    def _image(self, fr, num=None):
        """<img> d'un cadre qui contient une image du document, sinon None"""
        for im in _elts(fr):
            if im.tagName != "draw:image":
                continue
            src = _a(im, "xlink:href").removeprefix("./")
            ext = os.path.splitext(src)[1].lower()
            if src not in self.parts or ext not in (".png", ".jpg", ".jpeg", ".gif", ".svg", ".webp", ".bmp"):
                continue
            nom = hashlib.sha1(src.encode()).hexdigest()[:16] + ext
            with open(os.path.join(self.dossier, "images", nom), "wb") as f:
                f.write(self.parts[src])
            w, h = _px(_a(fr, "svg:width")), _px(_a(fr, "svg:height"))
            st = f"width:{w:.0f}px;height:{h:.0f}px" if w and h else ""
            o = f' data-o="{num}" data-wh="{st}"' if num is not None else ""
            return f'<img{o} src="images/{nom}" style="{st}" alt=""/>'
        return None

    def _liste(self, n, style, niv):
        nom = _a(n, "text:style-name") or style
        num = None
        for e in _elts(self.listes[nom]) if nom in self.listes else ():
            if _a(e, "text:level") == str(min(niv, 10)):
                num = e if e.tagName == "text:list-level-style-number" else None
        b = "ol" if num is not None else "ul"
        st = ""
        if num is not None:
            genre = {"a": "lower-alpha", "A": "upper-alpha", "i": "lower-roman", "I": "upper-roman",
                     "": "none"}.get(_a(num, "style:num-format"), "decimal")
            st = f' style="list-style-type:{genre}"'
        x = []
        for it in _elts(n):
            if it.tagName not in ("text:list-item", "text:list-header"):
                continue
            els = [e for e in _elts(it) if e.tagName != "text:soft-page-break"]
            deb = ""
            p = ""
            if els and els[0].tagName == "text:p":
                e = els.pop(0)
                p = _a(e, "text:style-name")
                deb = self._inline(e, [True]) or "<br/>"
            corps = []
            for e in els:
                if e.tagName == "text:list":
                    corps.append(self._liste(e, nom, niv + 1))
                elif e.tagName in ("text:p", "text:h"):
                    corps.append(self._para(e))
            val = _a(it, "text:start-value")
            val = f' value="{int(val)}"' if val.isdigit() else ""
            p = f' data-p="{html.escape(p)}"' if p else ""
            x.append(f"<li{p}{val}>{deb}{''.join(corps)}</li>")
        return f'<{b} data-w="{self._num(n)}"{st}>{"".join(x)}</{b}>'

    def _tableau(self, t):
        cols, rangs = [], []

        def parcours(n, entete):
            for e in _elts(n):
                g = e.tagName
                if g == "table:table-column":
                    w = _px(self._props("table-column", _a(e, "table:style-name")).get("style:column-width", ""))
                    for _ in range(_entier(_a(e, "table:number-columns-repeated"), 1, 64)):
                        cols.append((self._num(e), w))
                elif g == "table:table-row":
                    for _ in range(_entier(_a(e, "table:number-rows-repeated"), 1, 200)):
                        rangs.append((e, entete))
                elif g == "table:table-header-rows":
                    parcours(e, True)
                elif g.startswith("table:table-"):
                    parcours(e, entete)
        parcours(t, False)
        large = [w for _, w in cols]
        st = f"width:{sum(large):.0f}px" if large and all(large) else "width:100%"
        x = [f'<table data-w="{self._num(t)}" style="{st}"><colgroup>']
        x += [f'<col data-w="{n}"' + (f' style="width:{w:.0f}px"' if w else "") + "/>" for n, w in cols]
        x.append("</colgroup><tbody>")
        for r, entete in rangs:
            x.append(f'<tr data-w="{self._num(r)}"' + (' data-h="1"' if entete else "") + ">")
            for c in _elts(r):
                if c.tagName != "table:table-cell":
                    continue
                p = self._props("table-cell", _a(c, "table:style-name"))
                cs = [f"{k}:{_sur(p.get(odf, ''))}" for odf, k in (
                    ("fo:border", "border"), ("fo:border-top", "border-top"), ("fo:border-bottom", "border-bottom"),
                    ("fo:border-left", "border-left"), ("fo:border-right", "border-right"), ("fo:padding", "padding"),
                    ("fo:background-color", "background-color"), ("style:vertical-align", "vertical-align")) if _sur(p.get(odf, ""))]
                at = "".join(f' {h}="{_entier(_a(c, o), 1, 1000)}"' for h, o in (
                    ("colspan", "table:number-columns-spanned"), ("rowspan", "table:number-rows-spanned")) if _a(c, o))
                for _ in range(_entier(_a(c, "table:number-columns-repeated"), 1, 64)):
                    x.append(f'<td data-w="{self._num(c)}"{at} style="{";".join(cs)}">{self._blocs(c) or "<p><br/></p>"}</td>')
            x.append("</tr>")
        x.append("</tbody></table>")
        return "".join(x)

    # -------------------------------------------------------------- HTML -> ODT

    def enregistrer(self, xhtml, chemin, numeros=False):
        """xhtml = <div id="doc">…</div> sérialisé ; écrit tout d'un coup (jamais de fichier à moitié)"""
        e = _Ecriture(self, _propre(xhtml))
        parts = dict(self.parts)
        parts.update(e.images)
        parts["content.xml"] = e.dom.toxml("utf-8")
        parts["styles.xml"] = self._styles_xml(e.titres, numeros)
        parts["META-INF/manifest.xml"] = self._manifeste(e.images)
        chemin = os.path.realpath(chemin)
        try:
            fd, tmp = tempfile.mkstemp(dir=os.path.dirname(chemin), prefix=".plume-ecrire-")
        except OSError as err:
            raise Erreur(f"Impossible d'écrire dans ce dossier : {err.strerror}")
        try:
            with os.fdopen(fd, "wb") as f:
                with zipfile.ZipFile(f, "w", zipfile.ZIP_DEFLATED) as z:
                    z.writestr("mimetype", MIME, zipfile.ZIP_STORED)
                    for n, o in parts.items():
                        z.writestr(n, o)
                f.flush()
                os.fsync(f.fileno())
            try:
                mode = os.stat(chemin).st_mode & 0o777
            except FileNotFoundError:
                um = os.umask(0)
                os.umask(um)
                mode = 0o666 & ~um
            os.chmod(tmp, mode)
            os.replace(tmp, chemin)
        except OSError as err:
            try:
                os.unlink(tmp)
            except OSError:
                pass
            raise Erreur(f"Enregistrement impossible : {err.strerror}")

    def _manifeste(self, images):
        dom = _xml(self.parts.get("META-INF/manifest.xml") or _vierge()["META-INF/manifest.xml"])
        deja = set()
        for f in dom.getElementsByTagName("manifest:file-entry"):
            deja.add(_a(f, "manifest:full-path"))
            if _a(f, "manifest:full-path") == "/":
                f.setAttribute("manifest:media-type", MIME)
        for n in images:
            if n not in deja:
                f = dom.createElement("manifest:file-entry")
                f.setAttribute("manifest:full-path", n)
                ext = os.path.splitext(n)[1][1:]
                f.setAttribute("manifest:media-type", "image/" + {"jpg": "jpeg", "svg": "svg+xml"}.get(ext, ext))
                dom.documentElement.appendChild(f)
        return dom.toxml("utf-8")

    def a_un_pied(self):
        m = self.sdom.getElementsByTagName("style:master-page")[:1]
        return any(e.tagName == "style:footer" for x in m for e in _elts(x))

    def _styles_xml(self, titres, numeros):
        manque = [n for n in sorted(titres) if ("paragraph", f"Heading_20_{n}") not in self.st]
        numeros = numeros and not self.a_un_pied()
        if not manque and not numeros:
            return self.parts["styles.xml"]
        dom = _xml(self.parts["styles.xml"])
        imp = lambda x: dom.importNode(minidom.parseString(f"<x {DECL}>{x}</x>").documentElement.firstChild, True)
        for n in manque:
            dom.getElementsByTagName("office:styles")[0].appendChild(imp(
                f'<style:style style:name="Heading_20_{n}" style:display-name="Heading {n}" style:family="paragraph" '
                f'style:default-outline-level="{n}"><style:paragraph-properties fo:margin-top="0.4cm" fo:margin-bottom="0.2cm"/>'
                f'<style:text-properties fo:font-size="{TITRES[n]}" fo:font-weight="bold"/></style:style>'))
        if numeros:
            m = dom.getElementsByTagName("style:master-page")[0]
            auto = dom.getElementsByTagName("office:automatic-styles")[0]
            auto.appendChild(imp('<style:style style:name="PlumeNumero" style:family="paragraph">'
                                 '<style:paragraph-properties fo:text-align="center"/></style:style>'))
            m.appendChild(imp('<style:footer><text:p text:style-name="PlumeNumero"><text:page-number '
                              'text:select-page="current">1</text:page-number></text:p></style:footer>'))
            for pl in dom.getElementsByTagName("style:page-layout"):
                if _a(pl, "style:name") == _a(m, "style:page-layout-name"):
                    for v in pl.getElementsByTagName("style:footer-style"):
                        pl.removeChild(v)
                    pl.appendChild(imp('<style:footer-style><style:header-footer-properties fo:min-height="0.6cm" '
                                       'fo:margin-top="0.3cm"/></style:footer-style>'))
        return dom.toxml("utf-8")


def _suite(n):
    """y a-t-il du contenu après n dans son paragraphe ?"""
    while n.tagName not in ("text:p", "text:h"):
        s = n.nextSibling
        while s is not None:
            if s.nodeType == s.ELEMENT_NODE or _texte(s).strip():
                return True
            s = s.nextSibling
        n = n.parentNode
    return False


def _lien(u):
    return u if re.match(r"(https?:|mailto:|#)", u, re.I) else ""


def _propre(s):
    return re.sub("[\x00-\x08\x0b\x0c\x0e-\x1f​﻿\ud800-\udfff￾￿]", "", s)


def _decl(el):
    """attribut style="…" -> dict"""
    d = {}
    for m in re.finditer(r"([\w-]+)\s*:\s*([^;]+)", el.getAttribute("style")):
        d[m[1].lower()] = m[2].replace("!important", "").strip()
    return d


def _couleur(v):
    v = v.strip().lower()
    m = re.match(r"rgba?\(\s*(\d+)[,\s]+(\d+)[,\s]+(\d+)(?:\s*[,/]\s*([\d.]+))?", v)
    if m:
        if m[4] is not None and float(m[4]) == 0:
            return "transparent"
        return "#%02x%02x%02x" % tuple(min(255, int(x)) for x in m.groups()[:3])
    if re.fullmatch(r"#[0-9a-f]{3}", v):
        return "#" + "".join(c * 2 for c in v[1:])
    if re.fullmatch(r"#[0-9a-f]{6}", v) or v == "transparent":
        return v
    return {"black": "#000000", "white": "#ffffff", "red": "#ff0000", "blue": "#0000ff", "yellow": "#ffff00"}.get(v)


def _props_texte(el):
    """propriétés ODF de texte posées par cet élément HTML (balise + style)"""
    p, d, b = {}, _decl(el), el.tagName.lower()
    if b in ("b", "strong", "th"):
        p["fo:font-weight"] = "bold"
    if b in ("i", "em"):
        p["fo:font-style"] = "italic"
    if b in ("u", "ins"):
        p.update(SOULIGNE)
    if b in ("s", "strike", "del"):
        p.update(BARRE)
    if b in ("sub", "sup"):
        p["style:text-position"] = "super 58%" if b == "sup" else "sub 58%"
    if b in ("code", "pre"):
        p["fo:font-family"] = "Liberation Mono"
    if b == "font" and _couleur(el.getAttribute("color")):
        p["fo:color"] = _couleur(el.getAttribute("color"))
    v = d.get("font-weight")
    if v:
        p["fo:font-weight"] = "bold" if v in ("bold", "bolder") or (v.isdigit() and int(v) >= 600) else "normal"
    if d.get("font-style") in ("italic", "oblique", "normal"):
        p["fo:font-style"] = "normal" if d["font-style"] == "normal" else "italic"
    v = (d.get("text-decoration-line", "") + " " + d.get("text-decoration", "")).strip()
    if "underline" in v:
        p.update(SOULIGNE)
    if "line-through" in v:
        p.update(BARRE)
    if v == "none":
        p["style:text-underline-style"] = p["style:text-line-through-style"] = "none"
    if d.get("vertical-align") in ("sub", "super"):
        p["style:text-position"] = d["vertical-align"] + " 58%"
    elif "font-size" in d:
        m = re.fullmatch(r"([\d.]+)(pt|px)", d["font-size"])
        if m:
            p["fo:font-size"] = f"{float(m[1]) * (0.75 if m[2] == 'px' else 1):g}pt"
    if "font-family" in d and _police(d["font-family"]):
        p["fo:font-family"] = _police(d["font-family"]).strip("'")
    if "color" in d and _couleur(d["color"]) not in (None, "transparent"):
        p["fo:color"] = _couleur(d["color"])
    v = d.get("background-color") or d.get("background")
    if v and _couleur(v) and el.tagName.lower() not in BLOCS:
        p["fo:background-color"] = _couleur(v)
    return p


SOULIGNE = {"style:text-underline-style": "solid", "style:text-underline-width": "auto", "style:text-underline-color": "font-color"}
BARRE = {"style:text-line-through-style": "solid", "style:text-line-through-type": "single"}


def _props_para(el):
    p, d = {}, _decl(el)
    v = {"left": "start", "right": "end"}.get(d.get("text-align"), d.get("text-align"))
    if v in ("start", "end", "center", "justify"):
        p["fo:text-align"] = v
    for k in ("margin-left", "margin-top", "margin-bottom", "text-indent"):
        x = _px(d.get(k, ""))
        if x is not None or d.get(k) == "0":
            p["fo:" + k] = f"{(x or 0) * 0.75:g}pt"
    if re.fullmatch(r"[\d.]+", d.get("line-height", "")):
        p["fo:line-height"] = f"{float(d['line-height']) / 1.17 * 100:.0f}%"
    v = d.get("break-before") or d.get("page-break-before")
    if v:
        p["fo:break-before"] = "page" if v in ("page", "always") else "auto"
    return p


class _Ecriture:
    def __init__(self, doc, xhtml):
        self.doc = doc
        self.dom = _xml(doc.parts["content.xml"])
        self.images = {}
        self.titres = set()
        self.crees = {}
        self.ids = set()
        racine = _xml(xhtml.encode("utf-8")).documentElement
        corps = self.dom.getElementsByTagName("office:text")[0]
        for c in list(corps.childNodes):
            corps.removeChild(c)
        for n in doc.prelude:
            corps.appendChild(self.dom.importNode(n, True))
        zones = [e for e in _elts(self.dom.documentElement) if e.tagName == "office:automatic-styles"]
        if zones:
            self.auto = zones[0]
        else:
            self.auto = self.dom.createElement("office:automatic-styles")
            self.dom.documentElement.insertBefore(self.auto, corps.parentNode)
        # espaces de noms absents du fichier d'origine
        for k, v in NS.items():
            if not self.dom.documentElement.hasAttribute("xmlns:" + k):
                self.dom.documentElement.setAttribute("xmlns:" + k, v)
        self.pris = {_a(s, "style:name") for s in _elts(self.auto)} | {n for _, n in doc.st} | set(doc.listes)
        for bal, att in (("table:table", "table:name"), ("draw:frame", "draw:name"), ("text:section", "text:name")):
            self.pris |= {_a(e, att) for e in doc.content.getElementsByTagName(bal)}
        self.mixte(racine, corps, None)
        if not any(c.tagName not in PRELUDE for c in _elts(corps)):
            corps.appendChild(self.elt("text:p", {"text:style-name": "Standard"}))

    def elt(self, nom, attrs=()):
        e = self.dom.createElement(nom)
        for k, v in dict(attrs).items():
            e.setAttribute(k, v)
        return e

    def noeud(self, el, att):
        v = el.getAttribute(att)
        return self.doc.noeuds[int(v)] if v.isdigit() and int(v) < len(self.doc.noeuds) else None

    def copie(self, el, nom, sans=()):
        """élément ODF « nom », avec les attributs du nœud d'origine (data-w) du même genre"""
        e, n = self.elt(nom), self.noeud(el, "data-w")
        if n is not None and n.tagName == nom:
            for k, v in n.attributes.items():
                if k in sans or (k in ("xml:id", "text:id", "table:name", "text:name") and not self.unique(k, v)):
                    continue
                e.setAttribute(k, v)
        return e

    def unique(self, k, v):
        if (k, v) in self.ids:
            return False
        self.ids.add((k, v))
        return True

    def nom_libre(self, base="PE"):
        n = 1
        while f"{base}{n}" in self.pris:
            n += 1
        self.pris.add(f"{base}{n}")
        return f"{base}{n}"

    # styles --------------------------------------------------------

    def style(self, fam, base, para, texte):
        """style automatique = style « base » + propriétés ; renvoie son nom"""
        if not para and not texte:
            return base
        cle = (fam, base, tuple(sorted(para.items())), tuple(sorted(texte.items())))
        if cle in self.crees:
            return self.crees[cle]
        nom = self.nom_libre()
        if base and (fam, base) in self.doc.autos and (fam, base) in self.doc.st:
            s = self.dom.importNode(self.doc.st[fam, base], True)
        else:
            s = self.elt("style:style", {"style:family": fam})
            if base and (fam, base) in self.doc.st:
                s.setAttribute("style:parent-style-name", base)
        s.setAttribute("style:name", nom)
        for bal, props in (("style:paragraph-properties", para), ("style:text-properties", texte)):
            if not props:
                continue
            p = next((e for e in _elts(s) if e.tagName == bal), None)
            if p is None:
                p = self.elt(bal)
                avant = next((e for e in _elts(s) if bal.endswith("paragraph-properties") and e.tagName == "style:text-properties"), None)
                s.insertBefore(p, avant)
            if "fo:font-family" in props:
                for k in ("style:font-name", "svg:font-family"):
                    if p.hasAttribute(k):
                        p.removeAttribute(k)
            for k, v in props.items():
                p.setAttribute(k, v)
        self.auto.appendChild(s)
        self.crees[cle] = nom
        return nom

    def simple(self, cle, xml):
        """style fixe (liste, cellule…) ajouté une fois ; %s = son nom"""
        if cle not in self.crees:
            nom = self.nom_libre("Plume" + cle)
            s = minidom.parseString(f"<x {DECL}>{xml % nom}</x>").documentElement.firstChild
            self.auto.appendChild(self.dom.importNode(s, True))
            self.crees[cle] = nom
        return self.crees[cle]

    def para(self, el):
        """(élément text:p / text:h vide) pour ce bloc HTML"""
        b = el.tagName.lower()
        niv = int(b[1]) if re.fullmatch(r"h[1-6]", b) else 0
        base = el.getAttribute("data-p")
        if ("paragraph", base) not in self.doc.st:
            base = f"Heading_20_{niv}" if niv else "Standard"
        if niv:
            self.titres.add(niv)
        props = _props_para(el)
        if b in ("li", "td", "th"):
            props = {k: v for k, v in props.items() if k in ("fo:text-align", "fo:line-height")}
        if b == "blockquote":
            props.setdefault("fo:margin-left", "28pt")
        bloc = b in BLOCS or b in ("li", "th")
        nom = self.style("paragraph", base, props, _props_texte(el) if bloc else {})
        p = self.elt("text:h" if niv else "text:p", {"text:style-name": nom})
        if niv:
            p.setAttribute("text:outline-level", str(niv))
        return p

    # blocs ---------------------------------------------------------

    @staticmethod
    def est_bloc(n):
        return n.nodeType == n.ELEMENT_NODE and n.tagName.lower() in BLOCS

    def mixte(self, el, out, modele):
        """contenu d'un conteneur : blocs, et suites de texte mises en paragraphe (au style de modele)"""
        suite = []

        def vider():
            if any(n.nodeType == n.ELEMENT_NODE or n.data.strip() for n in suite):
                p = self.para(modele if modele is not None else el)
                fin = suite[-1]
                while fin.nodeType == fin.TEXT_NODE and not fin.data and len(suite) > 1:
                    suite.pop()
                    fin = suite[-1]
                self.inline(suite[:-1] if _br_final(fin) else suite, p, [True], fin)
                out.appendChild(p)
            suite.clear()
        for c in list(el.childNodes):
            if self.est_bloc(c):
                vider()
                self.bloc(c, out, modele)
            elif c.nodeType in (c.TEXT_NODE, c.ELEMENT_NODE):
                suite.append(c)
        vider()

    def bloc(self, el, out, modele=None):
        b = el.tagName.lower()
        o = self.noeud(el, "data-o")
        if o is not None:
            out.appendChild(self.dom.importNode(o, True))
        elif b in ("ul", "ol"):
            self.liste(el, out, None)
        elif b == "table":
            self.tableau(el, out)
        elif b == "div" and self.noeud(el, "data-w") is not None:
            s = self.copie(el, "text:section")
            if not s.hasAttribute("text:name"):
                s.setAttribute("text:name", self.nom_libre("Section"))
            self.mixte(el, s, None)
            # text:section-source et compagnie : en premier
            out.appendChild(s)
        elif any(self.est_bloc(c) for c in el.childNodes):
            self.mixte(el, out, el if b != "div" else modele)
        else:
            p = self.para(el)
            enf = list(el.childNodes)
            fin = enf[-1] if enf else None
            self.inline(enf[:-1] if fin is not None and _br_final(fin) else enf, p, [True], fin)
            out.appendChild(p)

    def liste(self, el, out, parent):
        b = el.tagName.lower()
        l = self.copie(el, "text:list")
        if not l.hasAttribute("text:style-name") and self.noeud(el, "data-w") is None and parent != b:
            niveaux = "".join(
                (f'<text:list-level-style-bullet text:level="{n}" text:bullet-char="{"•◦▪"[(n - 1) % 3]}">' if b == "ul" else
                 f'<text:list-level-style-number text:level="{n}" style:num-format="{"1ai"[(n - 1) % 3]}" style:num-suffix=".">')
                + '<style:list-level-properties text:list-level-position-and-space-mode="label-alignment">'
                  f'<style:list-level-label-alignment text:label-followed-by="listtab" fo:text-indent="-0.6cm" fo:margin-left="{n * .635 + .6:.2f}cm"/>'
                  f'</style:list-level-properties></text:list-level-style-{"bullet" if b == "ul" else "number"}>' for n in range(1, 11))
            l.setAttribute("text:style-name", self.simple("Puces" if b == "ul" else "Num",
                           f'<text:list-style style:name="%s">{niveaux}</text:list-style>'))
        for c in _elts(el):
            t = c.tagName.lower()
            if t == "li":
                it = self.elt("text:list-item")
                if c.getAttribute("value").isdigit():
                    it.setAttribute("text:start-value", c.getAttribute("value"))
                self.li(c, it, b)
                l.appendChild(it)
            elif t in ("ul", "ol"):     # liste posée directement dans une liste
                it = self.elt("text:list-item")
                self.liste(c, it, b)
                l.appendChild(it)
        if l.firstChild is not None:
            out.appendChild(l)

    def li(self, el, it, genre):
        debut = []
        for c in list(el.childNodes):
            if self.est_bloc(c):
                self._li_debut(el, debut, it)
                if c.tagName.lower() in ("ul", "ol"):
                    self.liste(c, it, genre)
                else:
                    self.bloc(c, it, el)
            elif c.nodeType in (c.TEXT_NODE, c.ELEMENT_NODE):
                debut.append(c)
        self._li_debut(el, debut, it)
        if it.firstChild is None:
            it.appendChild(self.para(el))

    def _li_debut(self, el, debut, it):
        if any(n.nodeType == n.ELEMENT_NODE or n.data.strip() for n in debut):
            p = self.para(el)
            fin = debut[-1]
            self.inline(debut[:-1] if _br_final(fin) else debut, p, [True], fin)
            it.appendChild(p)
        debut.clear()

    def tableau(self, el, out):
        t = self.copie(el, "table:table")
        if not t.hasAttribute("table:name"):
            t.setAttribute("table:name", self.nom_libre("Tableau"))
        if not t.hasAttribute("table:style-name") and self.noeud(el, "data-w") is None:
            t.setAttribute("table:style-name", self.simple("Table", '<style:style style:name="%s" style:family="table">'
                           '<style:table-properties table:align="margins"/></style:style>'))
        cols, rangs = [], []

        def parcours(n):
            for c in _elts(n):
                b = c.tagName.lower()
                if b == "col":
                    cols.append(c)
                elif b == "tr":
                    rangs.append(c)
                elif b in ("colgroup", "tbody", "thead", "tfoot"):
                    parcours(c)
        parcours(el)
        # grille : où tombe chaque cellule, en tenant compte des fusions
        grille, occupe = [], {}
        for y, r in enumerate(rangs):
            x, lig = 0, {}
            for c in _elts(r):
                if c.tagName.lower() not in ("td", "th"):
                    continue
                while (y, x) in occupe:
                    x += 1
                cs = _entier(c.getAttribute("colspan"), 1, 1000)
                rs = min(_entier(c.getAttribute("rowspan"), 1, 1000), len(rangs) - y)
                lig[x] = (c, cs, rs)
                for dy in range(rs):
                    for dx in range(cs):
                        occupe[y + dy, x + dx] = True
                x += cs
            grille.append(lig)
        nb = max((x for _, x in occupe), default=-1) + 1
        if not nb:
            return
        for i in range(nb):
            c = self.copie(cols[i], "table:table-column", ("table:number-columns-repeated",)) if i < len(cols) else self.elt("table:table-column")
            t.appendChild(c)
        entetes = None
        corps_vu = False
        for y, r in enumerate(rangs):
            lig = self.copie(r, "table:table-row", ("table:number-rows-repeated",))
            x = 0
            while x < nb:
                if x in grille[y]:
                    c, cs, rs = grille[y][x]
                    cel = self.copie(c, "table:table-cell", (
                        "table:number-columns-repeated", "table:number-columns-spanned", "table:number-rows-spanned",
                        "office:value", "office:value-type", "office:date-value", "office:time-value", "office:boolean-value",
                        "office:string-value", "table:formula", "office:currency"))
                    cel.setAttribute("office:value-type", "string")
                    if not cel.hasAttribute("table:style-name") and self.noeud(c, "data-w") is None:
                        cel.setAttribute("table:style-name", self.simple("Cellule", '<style:style style:name="%s" style:family="table-cell">'
                                         '<style:table-cell-properties fo:border="0.5pt solid #000000" fo:padding="0.1cm"/></style:style>'))
                    if cs > 1:
                        cel.setAttribute("table:number-columns-spanned", str(cs))
                    if rs > 1:
                        cel.setAttribute("table:number-rows-spanned", str(rs))
                    self.mixte(c, cel, None)
                    if cel.firstChild is None:
                        cel.appendChild(self.elt("text:p", {"text:style-name": "Standard"}))
                    lig.appendChild(cel)
                elif (y, x) in occupe:
                    lig.appendChild(self.elt("table:covered-table-cell"))
                else:
                    vide = self.elt("table:table-cell")
                    vide.appendChild(self.elt("text:p", {"text:style-name": "Standard"}))
                    lig.appendChild(vide)
                x += 1
            # les lignes d'en-tête sont forcément au début
            if r.getAttribute("data-h") and not corps_vu:
                if entetes is None:
                    entetes = self.elt("table:table-header-rows")
                    t.appendChild(entetes)
                entetes.appendChild(lig)
            else:
                corps_vu = True
                t.appendChild(lig)
        out.appendChild(t)

    # texte ---------------------------------------------------------

    def inline(self, noeuds, out, esp, fin=None):
        for n in noeuds:
            if n.nodeType in (n.TEXT_NODE, n.CDATA_SECTION_NODE):
                self.ecrire_texte(self.dom, out, n.data, esp)
            elif n.nodeType == n.ELEMENT_NODE:
                b = n.tagName.lower()
                enf = list(n.childNodes)
                # <br> de remplissage en toute fin de paragraphe
                if n is fin and enf and _br_final(enf[-1]):
                    enf.pop()
                suite = enf[-1] if n is fin and enf else None
                o = self.noeud(n, "data-o")
                if b == "br":
                    out.appendChild(self.elt("text:line-break"))
                    esp[0] = True
                elif b == "img":
                    self.image(n, out, o)
                    esp[0] = False
                elif o is not None:
                    out.appendChild(self.dom.importNode(o, True))
                    esp[0] = False
                elif b in ("script", "style"):
                    continue
                elif b == "a":
                    a = self.copie(n, "text:a")
                    if not a.hasAttribute("xlink:href"):
                        u = _lien(n.getAttribute("href"))
                        if not u:
                            self.inline(enf, out, esp, suite)
                            continue
                        a.setAttribute("xlink:type", "simple")
                        a.setAttribute("xlink:href", u)
                    self.inline(enf, a, esp, suite)
                    out.appendChild(a)
                else:
                    cible = out
                    t = n.getAttribute("data-t")
                    if ("text", t) in self.doc.st:
                        cible = self.elt("text:span", {"text:style-name": t})
                        out.appendChild(cible)
                    props = _props_texte(n) if b not in BLOCS else {}
                    if props:
                        s = self.elt("text:span", {"text:style-name": self.style("text", "", {}, props)})
                        cible.appendChild(s)
                        cible = s
                    self.inline(enf, cible, esp, suite)

    @staticmethod
    def ecrire_texte(dom, out, s, esp):
        """esp[0] : une espace ici serait avalée à la relecture (début de paragraphe ou après une espace)"""
        for bout in re.findall(r"\n|\t| +|[^\n\t ]+", s.replace("\r", "")):
            if bout == "\n":
                out.appendChild(dom.createElement("text:line-break"))
                esp[0] = True
            elif bout == "\t":
                out.appendChild(dom.createElement("text:tab"))
                esp[0] = True
            elif bout[0] == " ":
                n = len(bout)
                if not esp[0]:
                    out.appendChild(dom.createTextNode(" "))
                    n -= 1
                if n:
                    e = dom.createElement("text:s")
                    if n > 1:
                        e.setAttribute("text:c", str(n))
                    out.appendChild(e)
                esp[0] = True
            else:
                out.appendChild(dom.createTextNode(bout))
                esp[0] = False

    def image(self, n, out, o):
        d = _decl(n)
        w, h = _px(d.get("width", "")), _px(d.get("height", ""))
        if o is not None:
            fr = self.dom.importNode(o, True)
            if w and h and n.getAttribute("style").replace(" ", "").rstrip(";") != n.getAttribute("data-wh"):
                for k in ("style:rel-width", "style:rel-height"):
                    if fr.hasAttribute(k):
                        fr.removeAttribute(k)
                fr.setAttribute("svg:width", f"{w * .75:.1f}pt")
                fr.setAttribute("svg:height", f"{h * .75:.1f}pt")
            out.appendChild(fr)
            return
        src = os.path.join(self.doc.dossier, "images", os.path.basename(n.getAttribute("src")))
        if not n.getAttribute("src").startswith("images/") or not os.path.isfile(src):
            return
        with open(src, "rb") as f:
            octets = f.read()
        nom = "Pictures/" + hashlib.sha1(octets).hexdigest() + os.path.splitext(src)[1].lower().replace(".jpeg", ".jpg")
        self.images[nom] = octets
        st = self.simple("Image", '<style:style style:name="%s" style:family="graphic"><style:graphic-properties '
                         'style:vertical-pos="top" style:vertical-rel="baseline"/></style:style>')
        fr = self.elt("draw:frame", {"draw:style-name": st, "draw:name": self.nom_libre("Image"), "text:anchor-type": "as-char",
                                     "svg:width": f"{(w or 200) * .75:.1f}pt", "svg:height": f"{(h or 200) * .75:.1f}pt"})
        fr.appendChild(self.elt("draw:image", {"xlink:href": nom, "xlink:type": "simple", "xlink:show": "embed", "xlink:actuate": "onLoad"}))
        out.appendChild(fr)


def _br_final(n):
    return n is not None and n.nodeType == n.ELEMENT_NODE and n.tagName.lower() == "br"
