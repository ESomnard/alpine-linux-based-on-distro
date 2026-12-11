"""
Plume Convert — PDF vers ODT, sans LibreOffice.

pdftohtml (poppler) donne chaque bout de texte avec sa place, sa police et sa couleur, et extrait
les images. On reconstruit ensuite un vrai document modifiable : colonnes, paragraphes, titres,
tableaux simples, images, en-têtes et pieds de page.
Limites : les dessins vectoriels ne sont pas repris ; un PDF scanné n'a pas de texte (images seules).
"""
import html
import os
import re
import subprocess
import tempfile
import zipfile
from collections import Counter
from dataclasses import dataclass
from urllib.parse import urlsplit
from xml.sax.saxutils import escape, quoteattr

ZOOM = 3  # pdftohtml arrondit les tailles de police : on agrandit (3 = son maximum), puis on redivise


class Erreur(Exception):
    """Erreur à montrer telle quelle à l'utilisateur."""


# ------------------------------------------------------------------ lecture du PDF

@dataclass
class Seg:
    """Un bout de ligne ; runs = [(texte, style, lien)], style = (police, taille, couleur, gras, italique)"""
    x: float
    y: float
    x2: float
    y2: float
    runs: list

    @property
    def texte(self):
        return "".join(r[0] for r in self.runs)

    @property
    def taille(self):
        c = Counter()
        for t, s, _ in self.runs:
            c[s[1]] += len(t.strip())
        return c.most_common(1)[0][0]

    @property
    def gras(self):
        return all(s[3] for t, s, _ in self.runs if t.strip())


@dataclass
class Image:
    x: float
    y: float
    x2: float
    y2: float
    chemin: str


@dataclass
class Page:
    w: float
    h: float
    segs: list
    images: list


@dataclass
class Para:
    segs: list
    lignes: list            # un Seg fusionné par ligne
    page: Page
    saut: bool = False


@dataclass
class Tableau:
    rangs: list             # rangs[i][colonne] = liste de Seg
    largeurs: list
    page: Page
    saut: bool = False


def _attrs(s):
    return {k: html.unescape(v) for k, v in re.findall(r'([\w-]+)="([^"]*)"', s)}


def _propre(s):
    # caractères interdits en XML
    return re.sub("[\x00-\x08\x0b\x0c\x0e-\x1f\ud800-\udfff￾￿]", "", s)


def _famille(nom):
    nom = re.sub(r"^[A-Z]{6}\+", "", nom)
    base = re.split(r"[-,]", nom)[0]
    base = re.sub(r"(PSMT|PS|MT)$", "", base)
    if not base.startswith("DejaVu"):
        base = re.sub(r"(?<=[a-z])(?=[A-Z])", " ", base)
    else:
        base = re.sub(r"^DejaVu(?=\w)", "DejaVu ", base)
    return base or "Liberation Sans"


def _runs(brut, police):
    """« un <b>mot</b> » -> runs ; les balises de pdftohtml sont parfois mal imbriquées"""
    runs, gras, ital, lien = [], 0, 0, None
    for m in re.finditer(r"<(/?)(\w+)([^>]*)>|([^<]+)", brut):
        fin, bal, att, txt = m.groups()
        if txt is None:
            d = -1 if fin else 1
            if bal == "b":
                gras = max(0, gras + d)
            elif bal == "i":
                ital = max(0, ital + d)
            elif bal == "a":
                lien = None if fin else _lien(_attrs(att).get("href", ""))
            continue
        t = re.sub(" {2,}", " ", _propre(html.unescape(txt)))  # texte justifié : espaces doublés
        if t:
            fam, taille, coul, g, i = police
            runs.append((t, (fam, taille, coul, g or gras > 0, i or ital > 0), lien))
    return runs


def _lien(u):
    try:
        return u if urlsplit(u).scheme in ("http", "https", "mailto") else None
    except ValueError:
        return None


def lire_pdf(chemin, dossier):
    base = os.path.join(dossier, "p")
    r = subprocess.run(["pdftohtml", "-xml", "-q", "-zoom", str(ZOOM), "-noroundcoord", "-enc", "UTF-8",
                        os.path.abspath(chemin), base], cwd=dossier, capture_output=True, text=True,
                       errors="replace", timeout=900)
    try:
        with open(base + ".xml", encoding="utf-8", errors="replace") as f:
            xml = f.read()
    except FileNotFoundError:
        xml = ""
    if "<page" not in xml:
        if "password" in r.stderr.lower():
            raise Erreur("Ce PDF est protégé par un mot de passe.")
        raise Erreur("Ce PDF est illisible ou abîmé.")

    polices, pages = {}, []
    racine = os.path.realpath(dossier)
    for m in re.finditer(r"<(page|fontspec|image)\b([^>]*)>|<text\b([^>]*)>(.*?)</text>", xml, re.S):
        bal, att, att_t, brut = m.groups()
        a = _attrs(att if bal else att_t)
        n = lambda k: float(a.get(k, 0)) / ZOOM
        if bal == "page":
            pages.append(Page(n("width"), n("height"), [], []))
        elif bal == "fontspec":
            nom = a.get("family", "")
            bas = nom.lower()
            coul = a.get("color", "#000000").lower()[:7]
            # blanc sur fond coloré : le fond n'est pas repris, le texte serait invisible
            if re.fullmatch(r"#[0-9a-f]{6}", coul) is None or min(int(coul[i:i + 2], 16) for i in (1, 3, 5)) > 225:
                coul = "#000000"
            polices[a.get("id")] = (_famille(nom), max(4.0, round(n("size") * 2) / 2), coul,
                                    "bold" in bas or "black" in bas, "italic" in bas or "oblique" in bas)
        elif not pages:
            continue
        elif bal == "image":
            src = os.path.realpath(os.path.join(racine, a.get("src", "")))
            x, y, w, h = n("left"), n("top"), abs(n("width")), abs(n("height"))
            if src.startswith(racine + os.sep) and os.path.isfile(src) and w >= 8 and h >= 8:
                pages[-1].images.append(Image(x, y, x + w, y + h, src))
        else:
            runs = _runs(brut, polices.get(a.get("font"), ("Liberation Sans", 11.0, "#000000", False, False)))
            x, y, w, h = n("left"), n("top"), n("width"), n("height")
            if w > 0 and h > 0 and any(t.strip() for t, _, _ in runs):
                pages[-1].segs.append(Seg(x, y, x + w, y + h, runs))
    return pages


# ------------------------------------------------------------------ mise en page

def _ajoute(a, b, espace):
    """colle b au bout du segment a"""
    if espace and not a.texte.endswith((" ", " ")) and not b.texte.startswith((" ", " ")):
        t, s, l = a.runs[-1]
        a.runs[-1] = (t + " ", s, l)
    a.runs = a.runs + b.runs
    a.x, a.y = min(a.x, b.x), min(a.y, b.y)
    a.x2, a.y2 = max(a.x2, b.x2), max(a.y2, b.y2)


def _copie(s):
    return Seg(s.x, s.y, s.x2, s.y2, list(s.runs))


def rangees(segs):
    """regroupe en rangées (même hauteur), chaque rangée étant une liste de segments de gauche à droite"""
    rangs = []
    for s in sorted(segs, key=lambda s: ((s.y + s.y2) / 2, s.x)):
        for r in rangs[-3:]:
            ref = max(r, key=lambda t: t.y2 - t.y)
            rec = min(s.y2, ref.y2) - max(s.y, ref.y)
            if rec > 0.5 * min(s.y2 - s.y, ref.y2 - ref.y):
                r.append(s)
                break
        else:
            rangs.append([s])
    sortie = []
    for r in rangs:
        r.sort(key=lambda s: s.x)
        fus = [_copie(r[0])]
        for s in r[1:]:
            d, ecart = fus[-1], s.x - fus[-1].x2
            h = max(d.taille, s.taille)
            # une puce reste avec son texte
            if ecart < 0.9 * h or (PUCE_SEULE.fullmatch(d.texte.strip()) and ecart < 4 * h):
                _ajoute(d, _copie(s), ecart > 0.12 * h)
            else:
                fus.append(_copie(s))
        sortie.append(fus)
    return sortie


PUCE_SEULE = re.compile(r"[•◦▪‣●○■–—*-]|\(?\w{1,3}[.)]")
PUCE = re.compile(r"\s*(?:[•◦▪‣●○■]|[–—*-]\s|\(?(?:\d{1,3}|[a-zA-Z])[.)]\s)")


def _gouttiere(rangs):
    """x d'une séparation de colonnes valable pour toutes ces rangées, ou None"""
    segs = [s for r in rangs for s in r]
    if len(rangs) < 4:
        return None
    fin, meilleur = None, None
    for s in sorted(segs, key=lambda s: s.x):
        if fin is not None and s.x - fin >= 10:
            c = (fin + s.x) / 2
            g = [t for t in segs if t.x2 <= c]
            d = [t for t in segs if t.x >= c]
            # du vrai texte des deux côtés (sinon c'est un tableau ou un sommaire)
            if all(len(k) >= 4 and sum(len(t.texte) for t in k) / len(k) >= 22 for k in (g, d)):
                if meilleur is None or s.x - fin > meilleur[0]:
                    meilleur = (s.x - fin, c)
        fin = s.x2 if fin is None else max(fin, s.x2)
    return meilleur and meilleur[1]


def ordre(rangs):
    """ordre de lecture : liste de blocs, chaque bloc étant une liste de rangées"""
    n = len(rangs)
    if any(len(r) > 1 for r in rangs):
        for i in range(n - 3):
            for j in range(n, i + 3, -1):
                c = _gouttiere(rangs[i:j])
                if c is None:
                    continue
                segs = [s for r in rangs[i:j] for s in r]
                blocs = ordre(rangs[:i]) if i else []
                blocs += ordre(rangees([s for s in segs if s.x2 <= c]))
                blocs += ordre(rangees([s for s in segs if s.x >= c]))
                return blocs + (ordre(rangs[j:]) if j < n else [])
    return [rangs] if rangs else []


def _tableau(rangs, page):
    """rangées à plusieurs morceaux alignés -> Tableau, ou None"""
    if len(rangs) < 2:
        return None
    cols = []
    for s in sorted((s for r in rangs for s in r), key=lambda s: s.x):
        if cols and s.x < cols[-1][1] - 1:
            cols[-1][1] = max(cols[-1][1], s.x2)
        else:
            cols.append([s.x, s.x2])
    if not 2 <= len(cols) <= 20:
        return None
    lignes = []
    for r in rangs:
        li = [[] for _ in cols]
        for s in r:
            k = max(i for i, c in enumerate(cols) if s.x >= c[0] - 0.01)
            if li[k]:
                return None
            li[k].append(s)
        lignes.append(li)
    bords = [cols[0][0]] + [(cols[i][1] + cols[i + 1][0]) / 2 for i in range(len(cols) - 1)] + [cols[-1][1] + 4]
    return Tableau(lignes, [bords[i + 1] - bords[i] for i in range(len(cols))], page)


def _suite(p, s, marge_d):
    """la ligne s continue-t-elle le paragraphe p ?"""
    av = p.lignes[-1]
    t = max(av.taille, s.taille)
    if abs(av.taille - s.taille) > 1 or av.gras != s.gras or PUCE.match(s.texte):
        return False
    if not 0 < s.y - av.y <= 1.75 * t:
        return False
    if len(p.lignes) > 1 and s.y - av.y > 1.2 * (av.y - p.lignes[-2].y):
        return False
    centre = abs((av.x + av.x2) - (s.x + s.x2)) < 6
    if centre and av.x > p.page.w * 0.15:
        return True
    if abs(s.x - av.x) > 3 and not (len(p.lignes) == 1 and abs(s.x - av.x) < 4 * t):
        return False
    # ligne d'avant trop courte : le premier mot de la suite y aurait tenu, donc paragraphe fini
    mot = s.texte.split()[0] if s.texte.split() else ""
    return av.x2 + (len(mot) + 1) * 0.5 * t >= marge_d - 0.02 * p.page.w


def blocs_page(page):
    """paragraphes, tableaux et images d'une page, dans l'ordre de lecture"""
    sortie = []
    for bloc in ordre(rangees(page.segs)):
        seuls = [s for r in bloc for s in r]
        marge_d = max(s.x2 for s in seuls)
        i, p = 0, None
        while i < len(bloc):
            j = i
            while j < len(bloc) and len(bloc[j]) > 1 and (j == i or bloc[j][0].y - bloc[j - 1][0].y < 4 * bloc[j][0].taille):
                j += 1
            tab = None
            while j - i >= 2 and (tab := _tableau(bloc[i:j], page)) is None:
                j -= 1
            if tab:
                sortie.append(tab)
                p, i = None, j
                continue
            r = bloc[i]
            s = _copie(r[0])
            for autre in r[1:]:
                t, st, l = s.runs[-1]
                s.runs[-1] = (t.rstrip() + "\t", st, l)
                _ajoute(s, autre, False)
            if p and len(r) == 1 and _suite(p, s, marge_d):
                p.segs.append(s)
                p.lignes.append(s)
            else:
                p = Para([s], [s], page)
                sortie.append(p)
                if len(r) > 1:
                    p = None
            i += 1
    # images : placées juste avant le premier bloc qui commence plus bas (dans leur colonne)
    a_texte = bool(page.segs)
    for im in sorted(page.images, key=lambda m: (m.y, m.x)):
        if a_texte and (im.x2 - im.x) * (im.y2 - im.y) > 0.85 * page.w * page.h:
            continue  # fond de page (scan avec texte reconnu)
        k = len(sortie)
        for n, b in enumerate(sortie):
            haut, gauche, droite = _boite(b)
            if haut >= im.y and gauche < im.x2 and droite > im.x:
                k = n
                break
        sortie.insert(k, im)
    return sortie


def _boite(b):
    if isinstance(b, Image):
        return b.y, b.x, b.x2
    segs = b.lignes if isinstance(b, Para) else [s for r in b.rangs for c in r for s in c]
    return min(s.y for s in segs), min(s.x for s in segs), max(s.x2 for s in segs)


def entetes_pieds(pages):
    """retire les textes répétés en haut / bas de page ; renvoie (en-tête, pied) : [(texte, n° de page)]"""
    res = {"haut": [], "bas": []}
    if len(pages) < 3:
        return res["haut"], res["bas"]
    vus = Counter()
    for n, p in enumerate(pages, 1):
        vus.update({_cle(p, s) for s in p.segs} - {None})
    garde = {c for c, k in vus.items() if k >= max(3, 0.6 * len(pages))}
    faits = set()
    for n, p in enumerate(pages, 1):
        reste = []
        for s in p.segs:
            c = _cle(p, s)
            if c not in garde:
                reste.append(s)
            elif c not in faits:
                faits.add(c)
                res[c[0]].append((s.texte.strip(), n))
        p.segs = reste
    return res["haut"], res["bas"]


def _cle(p, s):
    zone = "haut" if s.y2 < 0.09 * p.h else "bas" if s.y > 0.91 * p.h else None
    return zone and (zone, round(s.y / 4), re.sub(r"\d+", "#", s.texte.strip()))


# ------------------------------------------------------------------ écriture de l'ODT

NS = ('xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0" '
      'xmlns:style="urn:oasis:names:tc:opendocument:xmlns:style:1.0" '
      'xmlns:text="urn:oasis:names:tc:opendocument:xmlns:text:1.0" '
      'xmlns:table="urn:oasis:names:tc:opendocument:xmlns:table:1.0" '
      'xmlns:draw="urn:oasis:names:tc:opendocument:xmlns:drawing:1.0" '
      'xmlns:fo="urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0" '
      'xmlns:svg="urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0" '
      'xmlns:xlink="http://www.w3.org/1999/xlink" office:version="1.2"')
XML = '<?xml version="1.0" encoding="UTF-8"?>\n'
MIME = "application/vnd.oasis.opendocument.text"


def _txt(s):
    """texte -> XML ODT (tabulations, espaces multiples)"""
    out = []
    for bout in re.split(r"(\t| {2,}|\n)", s):
        if bout == "\t":
            out.append("<text:tab/>")
        elif bout == "\n":
            out.append("<text:line-break/>")
        elif bout[:2] == "  ":
            out.append(f' <text:s text:c="{len(bout) - 1}"/>')
        else:
            out.append(escape(bout))
    return "".join(out)


class Odt:
    def __init__(self, pages):
        self.entete, self.pied = entetes_pieds(pages)
        self.pages = pages
        self.styles = {}        # contenu XML d'un style -> son nom
        self.images = {}        # chemin -> nom dans l'archive
        self.ntab = self.nimg = 0
        tailles = Counter()
        for p in pages:
            for s in p.segs:
                for t, st, _ in s.runs:
                    tailles[st[:2]] += len(t)
        self.fam, self.corps = tailles.most_common(1)[0][0] if tailles else ("Liberation Sans", 11.0)
        grands = sorted({t for (_, t) in tailles if t >= 1.18 * self.corps}, reverse=True)
        self.niveaux = {t: min(i + 1, 3) for i, t in enumerate(grands)}
        self._page()

    def _page(self):
        p = self.pages[0]
        self.w, self.h = p.w, p.h
        segs = [s for q in self.pages for s in q.segs if abs(q.w - p.w) < 2]
        borne = lambda v: min(max(v, 28.0), 85.0)
        self.mg = borne(min((s.x for s in segs), default=40))
        self.md = borne(self.w - max((s.x2 for s in segs), default=self.w - 40))
        self.mh = borne(min((s.y for s in segs), default=40))
        self.mb = borne(self.h - max((s.y2 for s in segs), default=self.h - 40))
        self.utile = self.w - self.mg - self.md

    def style(self, famille, props, attrs=""):
        cle = (famille, attrs, props)
        if cle not in self.styles:
            self.styles[cle] = f"{famille[0].upper()}{len(self.styles) + 1}"
        return self.styles[cle]

    def _span(self, runs, titre=False):
        fus = []
        for t, st, l in runs:
            if fus and (fus[-1][1], fus[-1][2]) == (st, l):
                fus[-1][0] += t
            else:
                fus.append([t, st, l])
        out = []
        for t, (fam, taille, coul, gras, ital), l in fus:
            pr = f'fo:font-size="{taille:g}pt"'
            if fam != self.fam:
                pr += f" style:font-name={quoteattr(fam)} fo:font-family={quoteattr(fam)}"
            if coul != "#000000":
                pr += f' fo:color="{coul}"'
            if titre or gras:
                pr += f' fo:font-weight="{"bold" if gras else "normal"}"'
            if ital:
                pr += ' fo:font-style="italic"'
            x = _txt(t)
            if taille != self.corps or pr.count("=") > 1:
                x = f'<text:span text:style-name="{self.style("text", f"<style:text-properties {pr}/>")}">{x}</text:span>'
            if l:
                x = f'<text:a xlink:type="simple" xlink:href={quoteattr(l)}>{x}</text:a>'
            out.append(x)
        return "".join(out)

    @staticmethod
    def _joint(segs):
        """lignes d'un paragraphe -> runs, en recollant les mots coupés"""
        runs = []
        for s in segs:
            if runs:
                t, st, l = runs[-1]
                suite = s.texte.lstrip()[:1]
                t = t.rstrip(" ")
                if t.endswith("­") or (re.search(r"[^\W\d_]-$", t) and suite.islower()):
                    t = t[:-1]
                else:
                    t += " "
                runs[-1] = (t, st, l)
            runs += s.runs
        return runs

    def _alignement(self, p):
        l = p.lignes
        g, d = self.mg, self.w - self.md
        if all(abs((s.x - g) - (d - s.x2)) < 0.03 * self.w and s.x > g + 25 for s in l):
            return "center"
        if all(abs(s.x2 - d) < 4 and s.x > g + 0.45 * self.utile for s in l):
            return "end"
        if len(l) >= 3 and max(s.x2 for s in l[:-1]) - min(s.x2 for s in l[:-1]) < 3:
            return "justify"
        return "start"

    def para(self, p):
        ali = self._alignement(p)
        runs = self._joint(p.segs)
        texte = "".join(r[0] for r in runs).strip()
        niv = self.niveaux.get(p.lignes[0].taille) if len(texte) < 160 else None
        pr = f'fo:text-align="{ali}"'
        if p.saut:
            pr += ' fo:break-before="page"'
        # retrait (listes, citations), hors colonnes
        ret = p.lignes[0].x - self.mg
        if ali == "start" and PUCE.match(texte) and 8 < ret < 0.35 * self.w:
            pr += f' fo:margin-left="{ret:.1f}pt"'
        parent = f"Heading_20_{niv}" if niv else "Standard"
        nom = self.style("paragraph", f"<style:paragraph-properties {pr}/>", f'style:parent-style-name="{parent}"')
        x = self._span(runs, bool(niv))
        if niv:
            return f'<text:h text:style-name="{nom}" text:outline-level="{niv}">{x}</text:h>'
        return f'<text:p text:style-name="{nom}">{x}</text:p>'

    def tableau(self, t):
        self.ntab += 1
        tot = sum(t.largeurs)
        k = min(1.0, self.utile / tot)
        saut = ' fo:break-before="page"' if t.saut else ""
        st = self.style("table", f'<style:table-properties style:width="{tot * k:.1f}pt" table:align="left"{saut}/>')
        cel = self.style("table-cell", '<style:table-cell-properties fo:border="0.5pt solid #b0b0b0" fo:padding="2pt"/>')
        x = [f'<table:table table:name="Tableau{self.ntab}" table:style-name="{st}">']
        for w in t.largeurs:
            c = self.style("table-column", f'<style:table-column-properties style:column-width="{w * k:.1f}pt"/>')
            x.append(f'<table:table-column table:style-name="{c}"/>')
        for rang in t.rangs:
            x.append("<table:table-row>")
            for c in rang:
                x.append(f'<table:table-cell table:style-name="{cel}" office:value-type="string"><text:p text:style-name="Standard">'
                         + (self._span(self._joint(c)) if c else "") + "</text:p></table:table-cell>")
            x.append("</table:table-row>")
        return "".join(x) + '</table:table><text:p text:style-name="Standard"/>'

    def image(self, im, saut):
        if im.chemin not in self.images:
            ext = os.path.splitext(im.chemin)[1].lower() or ".png"
            self.images[im.chemin] = f"Pictures/image{len(self.images) + 1}{ext}"
        self.nimg += 1
        w, h = im.x2 - im.x, im.y2 - im.y
        k = min(1, self.utile / w, (self.h - self.mh - self.mb - 30) / h)
        fr = self.style("graphic", '<style:graphic-properties style:vertical-pos="top" style:vertical-rel="baseline"/>')
        centre = abs((im.x + im.x2) / 2 - self.w / 2) < 0.05 * self.w
        pr = f'fo:text-align="{"center" if centre else "start"}"' + (' fo:break-before="page"' if saut else "")
        st = self.style("paragraph", f"<style:paragraph-properties {pr}/>", 'style:parent-style-name="Standard"')
        return (f'<text:p text:style-name="{st}"><draw:frame draw:name="Image{self.nimg}" draw:style-name="{fr}" '
                f'text:anchor-type="as-char" svg:width="{w * k:.1f}pt" svg:height="{h * k:.1f}pt">'
                f'<draw:image xlink:href="{self.images[im.chemin]}" xlink:type="simple" xlink:show="embed" '
                f'xlink:actuate="onLoad"/></draw:frame></text:p>')

    def blocs(self):
        tous, bas = [], None
        for p in self.pages:
            b = blocs_page(p)
            if not b:
                continue
            # page d'avant finie tôt : c'était un vrai saut de page ; sinon le texte continue
            saut = bas is not None and bas < 0.75
            dern = tous[-1][0] if tous else None
            prem = b[0]
            if (not saut and isinstance(dern, Para) and isinstance(prem, Para)
                    and abs(dern.lignes[-1].taille - prem.lignes[0].taille) < 1
                    and not re.search(r"[.!?:;»”)]\s*$", dern.lignes[-1].texte)
                    and prem.lignes[0].texte.lstrip()[:1].islower()):
                dern.segs += prem.segs
                b = b[1:]
            tous += [(x, saut and n == 0) for n, x in enumerate(b)]
            fins = [s.y2 for s in p.segs] + [m.y2 for m in p.images]
            bas = max(fins) / p.h
        return tous

    def _repete(self, morceaux):
        x = []
        for texte, n in morceaux:
            # le numéro de la page devient un champ automatique
            bouts = re.split(rf"(?<!\d){n}(?!\d)", texte)
            champ = '<text:page-number text:select-page="current"/>'
            if re.fullmatch(r"\d+", texte):
                x.append(champ)
            elif len(bouts) > 1:
                x.append(_txt(bouts[0]) + champ + _txt(str(n).join(bouts[1:])))
            else:
                x.append(_txt(texte))
        return '<text:p text:style-name="Repete">' + "<text:tab/>".join(x) + "</text:p>"

    def ecrire(self, sortie):
        corps = []
        for b, saut in self.blocs():
            if isinstance(b, Image):
                corps.append(self.image(b, saut))
            else:
                b.saut = saut
                corps.append(self.para(b) if isinstance(b, Para) else self.tableau(b))
        autos = "".join(f'<style:style style:name="{nom}" style:family="{f}" {a}>{p}</style:style>'
                        for (f, a, p), nom in self.styles.items())
        contenu = (f"{XML}<office:document-content {NS}><office:automatic-styles>{autos}</office:automatic-styles>"
                   f"<office:body><office:text>{''.join(corps)}</office:text></office:body></office:document-content>")
        fam = quoteattr(self.fam)
        titres = "".join(
            f'<style:style style:name="Heading_20_{n}" style:display-name="Heading {n}" style:family="paragraph" '
            f'style:parent-style-name="Standard" style:next-style-name="Standard" style:default-outline-level="{n}">'
            f'<style:paragraph-properties fo:margin-top="10pt" fo:margin-bottom="5pt" fo:keep-with-next="always"/>'
            f'<style:text-properties fo:font-weight="bold"/></style:style>' for n in (1, 2, 3))
        ori = "landscape" if self.w > self.h else "portrait"
        zone = '<style:{0}-style><style:header-footer-properties fo:min-height="14pt"/></style:{0}-style>'
        maitre = ""
        for morceaux, bal in ((self.entete, "header"), (self.pied, "footer")):
            if morceaux:
                maitre += f"<style:{bal}>{self._repete(morceaux)}</style:{bal}>"
        styles = (f"{XML}<office:document-styles {NS}><office:styles>"
                  f'<style:default-style style:family="paragraph"><style:text-properties fo:font-family={fam} '
                  f'fo:font-size="{self.corps:g}pt" fo:language="fr" fo:country="FR"/></style:default-style>'
                  f'<style:style style:name="Standard" style:family="paragraph" style:class="text">'
                  f'<style:paragraph-properties fo:margin-top="0pt" fo:margin-bottom="{self.corps * .45:.1f}pt"/></style:style>'
                  f'<style:style style:name="Repete" style:family="paragraph" style:parent-style-name="Standard">'
                  f'<style:paragraph-properties fo:text-align="center"/><style:text-properties fo:font-size="9pt"/></style:style>'
                  f"{titres}</office:styles><office:automatic-styles>"
                  f'<style:page-layout style:name="pl"><style:page-layout-properties fo:page-width="{self.w:.1f}pt" '
                  f'fo:page-height="{self.h:.1f}pt" style:print-orientation="{ori}" fo:margin-top="{self.mh:.1f}pt" '
                  f'fo:margin-bottom="{self.mb:.1f}pt" fo:margin-left="{self.mg:.1f}pt" fo:margin-right="{self.md:.1f}pt"/>'
                  f'{zone.format("header")}{zone.format("footer")}</style:page-layout></office:automatic-styles>'
                  f'<office:master-styles><style:master-page style:name="Standard" style:page-layout-name="pl">{maitre}'
                  f"</style:master-page></office:master-styles></office:document-styles>")
        types = {".png": "image/png", ".jpg": "image/jpeg", ".jpeg": "image/jpeg"}
        fichiers = [("/", MIME), ("content.xml", "text/xml"), ("styles.xml", "text/xml")]
        fichiers += [(n, types.get(os.path.splitext(n)[1], "")) for n in self.images.values()]
        manifeste = (f'{XML}<manifest:manifest xmlns:manifest="urn:oasis:names:tc:opendocument:xmlns:manifest:1.0" '
                     'manifest:version="1.2">'
                     + "".join(f'<manifest:file-entry manifest:full-path="{n}" manifest:media-type="{t}"/>' for n, t in fichiers)
                     + "</manifest:manifest>")
        with zipfile.ZipFile(sortie, "w", zipfile.ZIP_DEFLATED) as z:
            z.writestr("mimetype", MIME, zipfile.ZIP_STORED)  # toujours en premier, non compressé
            z.writestr("content.xml", contenu)
            z.writestr("styles.xml", styles)
            for chemin, nom in self.images.items():
                z.write(chemin, nom)
            z.writestr("META-INF/manifest.xml", manifeste)


def convertir(entree, sortie):
    """renvoie un avertissement à montrer, ou None"""
    with tempfile.TemporaryDirectory(prefix="plume-convert-") as d:
        pages = lire_pdf(entree, d)
        texte = any(p.segs for p in pages)
        if not texte and not any(p.images for p in pages):
            raise Erreur("Rien à reprendre dans ce PDF : il ne contient que des dessins.")
        Odt(pages).ecrire(sortie)
    return None if texte else "PDF scanné : pas de texte à reprendre, seulement les images des pages."
