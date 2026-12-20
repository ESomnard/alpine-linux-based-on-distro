"""
Plume Convert — présentations sans LibreOffice : PPTX ↔ ODP, ODP → PDF.

Modèle commun : pour chaque diapo, un fond (couleur ou image) et des éléments posés sur la page
(en points, rotation en degrés dans le sens horaire) :
  forme  : boite, geom (nom de forme PowerPoint : rect, ellipse, roundRect…), fond, trait, et du texte
  image  : boite, donnees (octets de l'image)
  ligne  : p1, p2, trait
  chemin : sous-chemins [(points, fermé)], fond, trait
Le texte est une liste de doc.Para (runs avec taille, couleur, police…).
Lecture du PPTX : pptx_pdf.lire_modele (les formes trop complexes y deviennent des images).
"""
import io
import math
import re
import zipfile
import xml.etree.ElementTree as ET
from xml.sax.saxutils import escape, quoteattr

import cairo
import gi

gi.require_version("Pango", "1.0")
gi.require_version("PangoCairo", "1.0")
gi.require_version("GdkPixbuf", "2.0")
from gi.repository import GdkPixbuf, GLib, Pango, PangoCairo

import doc
from doc import StylesODF, at, couleur_css, q, unite
from pdf_odt import Erreur

ODF_GEOM = {"rect": "rectangle", "ellipse": "ellipse", "roundRect": "round-rectangle", "triangle": "isosceles-triangle",
            "rtTriangle": "right-triangle", "diamond": "diamond", "parallelogram": "parallelogram", "trapezoid": "trapezoid",
            "hexagon": "hexagon", "octagon": "octagon", "pentagon": "pentagon", "homePlate": "pentagon-right",
            "chevron": "chevron", "rightArrow": "right-arrow", "leftArrow": "left-arrow", "upArrow": "up-arrow",
            "downArrow": "down-arrow", "plus": "cross", "star5": "star5", "flowChartProcess": "flowchart-process",
            "flowChartDecision": "flowchart-decision", "flowChartConnector": "flowchart-connector",
            "flowChartTerminator": "flowchart-terminator", "flowChartAlternateProcess": "flowchart-alternate-process"}
DEPUIS_ODF = {v: k for k, v in ODF_GEOM.items()}
DEPUIS_ODF.update({"circle": "ellipse", "round-quadrat": "roundRect", "quadrat": "rect", "frame": "rect", "mso-spt1": "rect"})


def hexa(c):
    return "%02X%02X%02X" % tuple(int(round(min(max(v, 0), 1) * 255)) for v in c[:3])


def rgba(h, a=1):
    if h and re.fullmatch(r"[0-9A-Fa-f]{6}", h):
        h = "#" + h
    h = couleur_css(h) if h else None
    return tuple(int(h[i:i + 2], 16) / 255 for i in (0, 2, 4)) + (a,) if h else None


def ext_image(donnees):
    if donnees[:8] == b"\x89PNG\r\n\x1a\n":
        return "png"
    if donnees[:3] == b"\xff\xd8\xff":
        return "jpeg"
    if donnees[:4] == b"GIF8":
        return "gif"
    return None


def en_png(donnees):
    """image dans un format que tout le monde lit (png ou jpeg) ; None si illisible"""
    if ext_image(donnees) in ("png", "jpeg", "gif"):
        return donnees, ext_image(donnees)
    try:
        ch = GdkPixbuf.PixbufLoader()
        ch.write(donnees)
        ch.close()
        ok, buf = ch.get_pixbuf().save_to_bufferv("png", [], [])
        return bytes(buf), "png"
    except (GLib.Error, AttributeError):
        return None


def coin(boite):
    """boîte (x, y, w, h, rot horaire) → coin haut-gauche après rotation autour du centre"""
    x, y, w, h, rot = boite
    a = math.radians(rot)
    cx, cy = x + w / 2, y + h / 2
    return cx + (-w / 2) * math.cos(a) - (-h / 2) * math.sin(a), cy + (-w / 2) * math.sin(a) + (-h / 2) * math.cos(a)


# ------------------------------------------------------------------ chemins SVG (svg:d)

def lire_chemin(d, vb, boite):
    """svg:d → [(points page, fermé)] ; vb = (x, y, w, h) de svg:viewBox"""
    x0, y0, w, h, _ = boite
    vx, vy, vw, vh = vb
    kx, ky = (w / vw if vw else 1), (h / vh if vh else 1)

    def page(px, py):
        return x0 + (px - vx) * kx, y0 + (py - vy) * ky

    jetons = re.findall(r"[MmLlHhVvCcSsQqTtZzAa]|-?(?:\d+\.?\d*|\.\d+)(?:[eE]-?\d+)?", d or "")
    res, pts, cmd, i = [], [], None, 0
    cx = cy = sx = sy = 0.0

    def nb(k):
        nonlocal i
        v = [float(t) for t in jetons[i:i + k]]
        i += k
        return v

    while i < len(jetons):
        t = jetons[i]
        if re.match(r"[A-Za-z]", t):
            cmd = t
            i += 1
            if cmd in "Zz":
                if pts:
                    res.append((pts, True))
                pts, cx, cy = [], sx, sy
                continue
        if cmd is None:
            break
        rel = cmd.islower()
        c = cmd.upper()
        try:
            if c == "M":
                x, y = nb(2)
                if rel:
                    x, y = cx + x, cy + y
                if pts:
                    res.append((pts, False))
                pts = [page(x, y)]
                cx, cy, sx, sy = x, y, x, y
                cmd = "l" if rel else "L"
            elif c == "L":
                x, y = nb(2)
                cx, cy = (cx + x, cy + y) if rel else (x, y)
                pts.append(page(cx, cy))
            elif c == "H":
                x, = nb(1)
                cx = cx + x if rel else x
                pts.append(page(cx, cy))
            elif c == "V":
                y, = nb(1)
                cy = cy + y if rel else y
                pts.append(page(cx, cy))
            elif c in ("C", "S", "Q", "T"):
                k = {"C": 6, "S": 4, "Q": 4, "T": 2}[c]
                v = nb(k)
                ex, ey = v[-2], v[-1]
                if rel:
                    ex, ey = cx + ex, cy + ey
                # courbe aplatie : quelques points suffisent pour l'affichage
                ctrl = [(v[j] + (cx if rel else 0), v[j + 1] + (cy if rel else 0)) for j in range(0, k - 2, 2)]
                p0 = (cx, cy)
                pc = [p0] + ctrl + [(ex, ey)]
                for s in range(1, 9):
                    tt = s / 8
                    q_ = pc[:]
                    while len(q_) > 1:
                        q_ = [((1 - tt) * a[0] + tt * b[0], (1 - tt) * a[1] + tt * b[1]) for a, b in zip(q_, q_[1:])]
                    pts.append(page(*q_[0]))
                cx, cy = ex, ey
            elif c == "A":
                v = nb(7)
                cx, cy = (cx + v[5], cy + v[6]) if rel else (v[5], v[6])
                pts.append(page(cx, cy))
            else:
                i += 1
        except ValueError:
            break
    if pts:
        res.append((pts, False))
    return res


# ------------------------------------------------------------------ lecture : ODP

def lire_odp(chemin):
    try:
        z = zipfile.ZipFile(chemin)
        contenu = ET.fromstring(z.read("content.xml"))
    except (zipfile.BadZipFile, KeyError, ET.ParseError, OSError):
        raise Erreur("Ce fichier ODP est illisible ou abîmé (ou protégé par un mot de passe).")
    try:
        sx = ET.fromstring(z.read("styles.xml"))
    except (KeyError, ET.ParseError):
        sx = None
    S = StylesODF(sx, contenu)
    defauts = {}
    for r in (sx, contenu):
        for e in (r.iter(q("style:default-style")) if r is not None else []):
            defauts[at(e, "style:family")] = e
    images_fond = {}
    for r in (sx, contenu):
        for e in (r.iter(q("draw:fill-image")) if r is not None else []):
            images_fond[at(e, "draw:name")] = at(e, "xlink:href")
    manques = set()

    def octets(href):
        try:
            return z.read((href or "").lstrip("./"))
        except KeyError:
            return None

    # taille de page et masques
    W, H = 720.0, 540.0
    masques, mises = {}, {}
    if sx is not None:
        for pl in sx.iter(q("style:page-layout")):
            p = pl.find(q("style:page-layout-properties"))
            mises[at(pl, "style:name")] = (unite(at(p, "fo:page-width") or ""), unite(at(p, "fo:page-height") or ""))
        for mp in sx.iter(q("style:master-page")):
            masques[at(mp, "style:name")] = mp
    if masques:
        m0 = next(iter(masques.values()))
        w, h = mises.get(at(m0, "style:page-layout-name"), (None, None))
        if w and h:
            W, H = w, h

    def proprietes(el, famille_noms):
        """propriétés graphiques : défaut, puis styles (parents d'abord)"""
        d = {}
        defaut = defauts.get("graphic")
        if defaut is not None and defaut.find(q("style:graphic-properties")) is not None:
            d.update(defaut.find(q("style:graphic-properties")).attrib)
        for famille, nomst in famille_noms:
            for s in reversed(S.chaine(famille, nomst)):
                gp = s.find(q("style:graphic-properties"))
                if gp is not None:
                    d.update(gp.attrib)
        return {k.rpartition("}")[2] if "}" in k else k: v for k, v in d.items()}

    def texte_defaut(famille_noms):
        d = dict(gras=False, ital=False, soul=False, barre=False, taille=18.0, couleur="000000", police=None, pos=0, lien=None)
        defaut = defauts.get("graphic")
        if defaut is not None:
            d = S.texte("__", None, d)
            tp = defaut.find(q("style:text-properties"))
            if tp is not None:
                t = unite(at(tp, "fo:font-size") or "")
                d["taille"] = t or d["taille"]
        for famille, nomst in famille_noms:
            d = S.texte(famille, nomst, d)
        return d

    def boite_de(e):
        w, h = unite(at(e, "svg:width") or "0pt") or 0, unite(at(e, "svg:height") or "0pt") or 0
        x, y = unite(at(e, "svg:x") or "0pt") or 0, unite(at(e, "svg:y") or "0pt") or 0
        tr = at(e, "draw:transform")
        if tr:
            a, tx, ty = 0.0, 0.0, 0.0
            for op, args in re.findall(r"(rotate|translate)\s*\(([^)]*)\)", tr):
                v = args.replace(",", " ").split()
                if op == "rotate" and v:
                    a = float(v[0])
                elif op == "translate" and len(v) >= 2:
                    tx, ty = unite(v[0]) or 0, unite(v[1]) or 0
            # rotation (sens trigo) autour du coin, puis déplacement
            cx = tx + (w / 2) * math.cos(-a) - (h / 2) * math.sin(-a)
            cy = ty + (w / 2) * math.sin(-a) + (h / 2) * math.cos(-a)
            return cx - w / 2, cy - h / 2, w, h, -math.degrees(a)
        return x, y, w, h, 0.0

    def remplissage(p):
        if p.get("fill") == "none":
            return None
        if p.get("fill") in ("solid", None) and p.get("fill-color"):
            op = p.get("opacity", "100%").rstrip("%")
            try:
                a = float(op) / 100
            except ValueError:
                a = 1
            return rgba(p.get("fill-color"), a) if p.get("fill", "solid") == "solid" else None
        if p.get("fill") == "gradient":
            nomg = p.get("fill-gradient-name")
            for r in (sx, contenu):
                for g in (r.iter(q("draw:gradient")) if r is not None else []):
                    if at(g, "draw:name") == nomg:
                        return rgba(at(g, "draw:start-color"))
        return None

    def trait(p):
        if p.get("stroke", "solid") == "none" or (p.get("stroke") is None and not p.get("stroke-color")):
            return None
        larg = unite(p.get("stroke-width", "0") or "0") or .75
        return (rgba(p.get("stroke-color", "#000000")) or (0, 0, 0, 1), max(larg, .5))

    def paragraphes(conteneur, base):
        paras = []

        def para(p, liste=None, niveau=0):
            sn = at(p, "text:style-name")
            al, _, _ = S.para(sn)
            st = S.texte("paragraph", sn, base)
            runs = []
            ajout(p, st, runs)
            pa = doc.Para(runs, 0, al, liste, niveau)
            if runs and not runs[0].image:
                runs[0].texte = runs[0].texte.lstrip(" ")
            paras.append(pa)

        def ajout(el, st, runs):
            if el.text:
                runs.append(doc.Run(re.sub(r"\s+", " ", el.text), **st))
            for c in el:
                if c.tag == q("text:span"):
                    ajout(c, S.texte("text", at(c, "text:style-name"), st), runs)
                elif c.tag == q("text:a"):
                    ajout(c, dict(st, lien=at(c, "xlink:href")), runs)
                elif c.tag == q("text:s"):
                    runs.append(doc.Run(" " * int(at(c, "text:c", "1") or 1), **st))
                elif c.tag == q("text:tab"):
                    runs.append(doc.Run("\t", **st))
                elif c.tag == q("text:line-break"):
                    runs.append(doc.Run("\n", **st))
                elif c.tag == q("text:page-number"):
                    runs.append(doc.Run(str(rang[0]), **st))
                else:
                    ajout(c, st, runs)
                if c.tail:
                    runs.append(doc.Run(re.sub(r"\s+", " ", c.tail), **st))

        def blocs(el, ls=None, niveau=-1):
            for c in el:
                if c.tag in (q("text:p"), q("text:h")):
                    para(c, S.listes.get(ls, {}).get(niveau + 1, "puce") if niveau >= 0 else None, max(niveau, 0))
                elif c.tag == q("text:list"):
                    l2 = at(c, "text:style-name") or ls
                    for it in c:
                        if it.tag in (q("text:list-item"), q("text:list-header")):
                            blocs(it, l2, niveau + 1)

        blocs(conteneur)
        return paras

    def texte_de(e, styles_txt, p):
        corps = e.find(q("draw:text-box")) if e.tag == q("draw:frame") else e
        if corps is None:
            return {}
        paras = paragraphes(corps, texte_defaut(styles_txt))
        if not any(x.texte.strip() for x in paras):
            return {}
        ancre = {"middle": "ctr", "bottom": "b"}.get(p.get("textarea-vertical-align"), "t" if e.tag == q("draw:frame") else "ctr")
        marges = tuple(unite(p.get(k, "") or "") or d for k, d in (("padding-left", 7.2), ("padding-top", 3.6),
                                                                   ("padding-right", 7.2), ("padding-bottom", 3.6)))
        return {"paras": paras, "ancre": ancre, "marges": marges, "coupe": p.get("wrap-option") != "no-wrap"}

    def elements(parent, sortie, masque):
        for e in parent:
            tag = e.tag
            cls = at(e, "presentation:class")
            if masque and (at(e, "presentation:placeholder") == "true" or cls in ("title", "outline", "subtitle", "notes",
                                                                                  "page-number", "date-time", "footer", "header")):
                continue
            noms = [("graphic", at(e, "draw:style-name")), ("presentation", at(e, "presentation:style-name"))]
            noms_txt = [("presentation", at(e, "presentation:style-name")), ("graphic", at(e, "draw:style-name"))]
            if tag == q("draw:g"):
                elements(e, sortie, masque)
                continue
            if tag not in (q("draw:frame"), q("draw:custom-shape"), q("draw:rect"), q("draw:ellipse"), q("draw:circle"),
                           q("draw:line"), q("draw:connector"), q("draw:polygon"), q("draw:polyline"), q("draw:path")):
                continue
            p = proprietes(e, noms)
            if tag in (q("draw:line"), q("draw:connector")):
                t = trait(p) or ((0, 0, 0, 1), .75)
                pts = [(unite(at(e, f"svg:{a}") or "0pt") or 0) for a in ("x1", "y1", "x2", "y2")]
                sortie.append({"type": "ligne", "p1": tuple(pts[:2]), "p2": tuple(pts[2:]), "trait": t})
                continue
            boite = boite_de(e)
            if tag == q("draw:frame"):
                ims = [i for i in e.iter(q("draw:image"))]
                tab = e.find(q("table:table"))
                if ims:
                    # plusieurs versions (SVG puis PNG…) : on garde la première qu'on sait lire
                    for im in ims:
                        d = octets(at(im, "xlink:href"))
                        conv = en_png(d) if d else None
                        if conv:
                            sortie.append({"type": "image", "boite": boite, "donnees": conv[0]})
                            break
                    else:
                        manques.add("certaines images")
                    continue
                if tab is not None:
                    tableau(tab, boite, sortie)
                    continue
                if e.find(q("draw:object")) is not None or e.find(q("draw:object-ole")) is not None:
                    manques.add("objets intégrés (graphiques…)")
                    continue
                t = texte_de(e, noms_txt, p)
                fond = remplissage(p) if p.get("fill") not in (None, "none") else None
                if t or fond:
                    sortie.append(dict(t, type="forme", boite=boite, geom="rect", fond=fond, trait=trait(p) if p.get("stroke") not in (None, "none") else None))
                continue
            fond, tr = remplissage(p), trait(p)
            if tag in (q("draw:polygon"), q("draw:polyline"), q("draw:path")):
                vb = [float(v) for v in (at(e, "svg:viewBox") or "0 0 1 1").split()] if at(e, "svg:viewBox") else [0, 0, boite[2] or 1, boite[3] or 1]
                if tag == q("draw:path"):
                    sous = lire_chemin(at(e, "svg:d"), vb, boite)
                else:
                    pts = [tuple(float(v) for v in c.split(",")) for c in (at(e, "draw:points") or "").split() if "," in c]
                    sous = lire_chemin("M" + " L".join(f"{a} {b}" for a, b in pts) + (" Z" if tag == q("draw:polygon") else ""), vb, boite) if pts else []
                if sous:
                    sortie.append({"type": "chemin", "sous": sous, "fond": fond if tag != q("draw:polyline") else None, "trait": tr})
                continue
            geom = "rect"
            if tag in (q("draw:ellipse"), q("draw:circle")):
                geom = "ellipse"
            elif tag == q("draw:custom-shape"):
                eg = e.find(q("draw:enhanced-geometry"))
                t = at(eg, "draw:type", "rectangle")
                geom = DEPUIS_ODF.get(t)
                if geom is None:
                    # forme inconnue : on suit son tracé s'il est simple
                    chem = at(eg, "draw:enhanced-path") or ""
                    vb = [float(v) for v in (at(eg, "svg:viewBox") or "0 0 21600 21600").split()]
                    if chem and "?" not in chem and "$" not in chem:
                        sous = lire_chemin(re.sub(r"\b[NF]\b", "", chem), vb, boite)
                        if sous:
                            sortie.append({"type": "chemin", "sous": sous, "fond": fond, "trait": tr})
                            t2 = texte_de(e, noms_txt, p)
                            if t2:
                                sortie.append(dict(t2, type="forme", boite=boite, geom="rect", fond=None, trait=None))
                            continue
                    geom = "rect"
            elif tag == q("draw:rect") and at(e, "draw:corner-radius"):
                geom = "roundRect"
            sortie.append(dict(texte_de(e, noms_txt, p), type="forme", boite=boite, geom=geom, fond=fond, trait=tr))

    def tableau(tab, boite, sortie):
        x, y, w, h, _ = boite
        lignes = [r for r in tab.iter(q("table:table-row"))]
        if not lignes:
            return
        n = max(sum(int(at(c, "table:number-columns-repeated", "1")) for c in r if c.tag in (q("table:table-cell"), q("table:covered-table-cell"))) for r in lignes)
        cw, ch = w / max(n, 1), h / len(lignes)
        for i, r in enumerate(lignes):
            j = 0
            for c in r:
                if c.tag not in (q("table:table-cell"), q("table:covered-table-cell")):
                    continue
                if c.tag == q("table:table-cell"):
                    paras = paragraphes(c, texte_defaut([]))
                    sortie.append({"type": "forme", "boite": (x + j * cw, y + i * ch, cw * int(at(c, "table:number-columns-spanned", "1")), ch, 0),
                                   "geom": "rect", "fond": None, "trait": ((.6, .6, .6, 1), .75), "paras": paras, "ancre": "t",
                                   "marges": (4, 2, 4, 2), "coupe": True})
                j += int(at(c, "table:number-columns-repeated", "1"))

    def fond_de(nomst):
        for s in reversed(S.chaine("drawing-page", nomst)):
            pp = s.find(q("style:drawing-page-properties"))
            if pp is None:
                continue
            f = at(pp, "draw:fill")
            if f == "bitmap":
                d = octets(images_fond.get(at(pp, "draw:fill-image-name")))
                conv = en_png(d) if d else None
                if conv:
                    return {"image": conv[0]}
            elif f == "solid" or (f is None and at(pp, "draw:fill-color")):
                return {"couleur": rgba(at(pp, "draw:fill-color"))}
            elif f == "gradient":
                g = next((g for r in (sx, contenu) if r is not None for g in r.iter(q("draw:gradient"))
                          if at(g, "draw:name") == at(pp, "draw:fill-gradient-name")), None)
                if g is not None:
                    return {"couleur": rgba(at(g, "draw:start-color"))}
            elif f == "none":
                return None
        return None

    diapos = []
    rang = [0]
    pres = next(contenu.iter(q("office:presentation")), None)
    for page in (pres if pres is not None else []):
        if page.tag != q("draw:page"):
            continue
        rang[0] += 1
        mp = masques.get(at(page, "draw:master-page-name"))
        fond = fond_de(at(page, "draw:style-name")) or (fond_de(at(mp, "draw:style-name")) if mp is not None else None)
        elems = []
        if mp is not None:
            elements(mp, elems, True)
        elements(page, elems, False)
        cache = any(at(s.find(q("style:drawing-page-properties")), "presentation:visibility") == "hidden"
                    for s in S.chaine("drawing-page", at(page, "draw:style-name")) if s.find(q("style:drawing-page-properties")) is not None)
        diapos.append({"fond": fond, "elems": elems, "masquee": cache})
    if not diapos:
        raise Erreur("Cette présentation n'a aucune diapo.")
    return {"W": W, "H": H, "diapos": diapos, "manques": manques}


# ------------------------------------------------------------------ écriture : PDF (et images)

def mise_en_page(cr, markup, largeur, align, coupe=True):
    lay = PangoCairo.create_layout(cr)
    PangoCairo.context_set_resolution(lay.get_context(), 72)
    lay.context_changed()
    fd = Pango.FontDescription.from_string("Liberation Sans, DejaVu Sans")
    fd.set_size(18 * Pango.SCALE)
    lay.set_font_description(fd)
    lay.set_markup(markup, -1)
    if coupe:
        lay.set_width(int(max(largeur, 1) * Pango.SCALE))
        lay.set_wrap(Pango.WrapMode.WORD_CHAR)
    lay.set_alignment({"c": Pango.Alignment.CENTER, "r": Pango.Alignment.RIGHT}.get(align, Pango.Alignment.LEFT))
    lay.set_justify(align == "j")
    return lay


def balisage(runs):
    from pptx_pdf import police
    res = []
    for r in runs:
        if not r.texte or r.image:
            continue
        a = []
        if r.police:
            a.append(f"font_family={quoteattr(police(r.police))}")
        t = r.taille or 18
        if r.pos:
            a.append(f'rise="{int(t * (350 if r.pos > 0 else -150))}"')
            t *= .7
        a.append(f'size="{max(1, int(t * 1024))}"')
        if r.gras:
            a.append('weight="bold"')
        if r.ital:
            a.append('style="italic"')
        if r.soul:
            a.append('underline="single"')
        if r.barre:
            a.append('strikethrough="true"')
        a.append(f'foreground="#{r.couleur or "000000"}"')
        res.append(f"<span {' '.join(a)}>{escape(r.texte).replace(chr(10), chr(0x2028))}</span>")
    return "".join(res)


def dessiner_texte(cr, e):
    x, y, w, h, rot = e["boite"]
    l, t, r, b = e.get("marges", (7.2, 3.6, 7.2, 3.6))
    cr.save()
    cr.translate(x + w / 2, y + h / 2)
    cr.rotate(math.radians(rot))
    cr.translate(-w / 2, -h / 2)
    larg = max(w - l - r, 1)
    blocs, nums = [], {}
    for p, pre in doc.avec_numeros(e["paras"]):
        decal = 22 * (p.niveau + (1 if pre else 0))
        lay = mise_en_page(cr, balisage(p.runs) or " ", larg - decal, p.align, e.get("coupe", True))
        taille = next((ru.taille for ru in p.runs if ru.taille), 18)
        fp = mise_en_page(cr, f'<span size="{int(taille * 1024)}" foreground="#{next((ru.couleur for ru in p.runs if ru.couleur), "000000")}">{escape(pre)}</span>', 40, "l") if pre else None
        blocs.append((lay, fp, decal, lay.get_extents()[1].height / Pango.SCALE))
    total = sum(b_[3] for b_ in blocs)
    dispo = h - t - b
    yy = t + {"ctr": (dispo - total) / 2, "b": dispo - total}.get(e.get("ancre", "t"), 0)
    for lay, fp, decal, hh in blocs:
        if fp is not None:
            cr.move_to(l + decal - 18, yy + (lay.get_baseline() - fp.get_baseline()) / Pango.SCALE)
            PangoCairo.show_layout(cr, fp)
        cr.move_to(l + decal, yy)
        PangoCairo.show_layout(cr, lay)
        yy += hh
    cr.restore()


def surface_image(donnees):
    try:
        ch = GdkPixbuf.PixbufLoader()
        ch.write(donnees)
        ch.close()
        pix = ch.get_pixbuf()
        if ext_image(donnees) == "jpeg" and not pix.get_has_alpha():
            s = cairo.ImageSurface(cairo.FORMAT_RGB24, pix.get_width(), pix.get_height())
            s.set_mime_data(cairo.MIME_TYPE_JPEG, donnees)
            return s
        ok, png = pix.save_to_bufferv("png", [], [])
        return cairo.ImageSurface.create_from_png(io.BytesIO(bytes(png)))
    except (GLib.Error, cairo.Error, AttributeError):
        return None


def dessiner_diapo(cr, m, d):
    from pptx_pdf import forme_prete
    W, H = m["W"], m["H"]
    cr.set_source_rgb(1, 1, 1)
    cr.paint()
    f = d.get("fond")
    if f and f.get("couleur"):
        cr.set_source_rgba(*f["couleur"])
        cr.paint()
    elif f and f.get("image"):
        s = surface_image(f["image"])
        if s:
            cr.save()
            cr.scale(W / s.get_width(), H / s.get_height())
            cr.set_source_surface(s, 0, 0)
            cr.paint()
            cr.restore()
    for e in d["elems"]:
        cr.save()
        try:
            if e["type"] == "ligne":
                c, larg = e["trait"]
                cr.move_to(*e["p1"])
                cr.line_to(*e["p2"])
                cr.set_source_rgba(*c)
                cr.set_line_width(larg)
                cr.stroke()
            elif e["type"] == "chemin":
                for pts, ferme in e["sous"]:
                    cr.move_to(*pts[0])
                    for p in pts[1:]:
                        cr.line_to(*p)
                    if ferme:
                        cr.close_path()
                if e.get("fond"):
                    cr.set_source_rgba(*e["fond"])
                    cr.fill_preserve()
                if e.get("trait"):
                    cr.set_source_rgba(*e["trait"][0])
                    cr.set_line_width(e["trait"][1])
                    cr.stroke()
                cr.new_path()
            else:
                x, y, w, h, rot = e["boite"]
                cr.translate(x + w / 2, y + h / 2)
                cr.rotate(math.radians(rot))
                cr.translate(-w / 2, -h / 2)
                if e["type"] == "image":
                    s = surface_image(e["donnees"])
                    if s and w > 0 and h > 0:
                        cr.scale(w / s.get_width(), h / s.get_height())
                        cr.set_source_surface(s, 0, 0)
                        cr.get_source().set_filter(cairo.FILTER_GOOD)
                        cr.paint()
                else:
                    forme_prete(cr, e.get("geom", "rect"), w, h, {})
                    if e.get("fond"):
                        cr.set_source_rgba(*e["fond"])
                        cr.fill_preserve()
                    if e.get("trait"):
                        cr.set_source_rgba(*e["trait"][0])
                        cr.set_line_width(e["trait"][1])
                        cr.stroke_preserve()
                    cr.new_path()
                    cr.identity_matrix()
                    if e.get("paras"):
                        cr.restore()
                        cr.save()
                        dessiner_texte(cr, e)
        except (cairo.Error, ValueError, ZeroDivisionError):
            pass
        finally:
            cr.restore()


def ecrire_pdf(m, sortie):
    surf = cairo.PDFSurface(sortie, m["W"], m["H"])
    n = 0
    for d in m["diapos"]:
        if d.get("masquee"):
            continue
        dessiner_diapo(cairo.Context(surf), m, d)
        surf.show_page()
        n += 1
    surf.finish()
    if not n:
        raise Erreur("Cette présentation n'a aucune diapo à imprimer.")


# ------------------------------------------------------------------ écriture : ODP

def cm(v):
    return f"{v / 28.3465:.3f}cm"


class EcrivainODP:
    def __init__(self, m):
        self.m, self.styles, self.cles, self.images, self.fonds = m, [], {}, [], []
        self.txt = doc.EcrivainODT()

    def style(self, famille, cle, corps):
        if (famille, cle) not in self.cles:
            n = {"graphic": "gr", "drawing-page": "dp", "paragraph": "pa"}[famille] + str(len(self.cles) + 1)
            self.cles[(famille, cle)] = n
            self.styles.append(f'<style:style style:name="{n}" style:family="{famille}">{corps}</style:style>')
        return self.cles[(famille, cle)]

    def image(self, donnees):
        conv = en_png(donnees)
        if not conv:
            return None
        self.images.append(conv)
        return f"Pictures/image{len(self.images)}.{conv[1]}"

    def graphique(self, e):
        a = []
        f = e.get("fond")
        if f:
            a.append(f'draw:fill="solid" draw:fill-color="#{hexa(f)}"')
            if f[3] < 1:
                a.append(f'draw:opacity="{round(f[3] * 100)}%"')
        else:
            a.append('draw:fill="none"')
        t = e.get("trait")
        if t:
            a.append(f'draw:stroke="solid" svg:stroke-color="#{hexa(t[0])}" svg:stroke-width="{t[1]:.2f}pt"')
            if t[0][3] < 1:
                a.append(f'svg:stroke-opacity="{round(t[0][3] * 100)}%"')
        else:
            a.append('draw:stroke="none"')
        if e.get("paras") is not None:
            l, tt, r, b = e.get("marges", (7.2, 3.6, 7.2, 3.6))
            a.append(f'draw:textarea-vertical-align="{ {"ctr": "middle", "b": "bottom"}.get(e.get("ancre"), "top")}" '
                     f'fo:padding-left="{l:.2f}pt" fo:padding-top="{tt:.2f}pt" fo:padding-right="{r:.2f}pt" fo:padding-bottom="{b:.2f}pt" '
                     f'draw:auto-grow-height="false" draw:auto-grow-width="false" fo:wrap-option="{"wrap" if e.get("coupe", True) else "no-wrap"}"')
        a.append('draw:shadow="hidden"')
        corps = f'<style:graphic-properties {" ".join(a)}/>'
        return self.style("graphic", corps, corps)

    def paras(self, paras):
        res = []
        for p in paras:
            al = {"c": "center", "r": "end", "j": "justify"}.get(p.align, "start")
            marge = f' fo:margin-left="{0.8 * (p.niveau + (1 if p.liste else 0)):.2f}cm" fo:text-indent="{-0.6 if p.liste else 0:.2f}cm"'
            sp = self.style("paragraph", (al, p.niveau, bool(p.liste)), f'<style:paragraph-properties fo:text-align="{al}"{marge}/>')
            corps = f'<text:p text:style-name="{sp}">{self.txt.runs(p.runs)}</text:p>'
            if p.liste:
                corps = (f'<text:list text:style-name="{"LN" if p.liste == "num" else "LB"}"{" text:continue-numbering=" + chr(34) + "true" + chr(34) if p.liste == "num" else ""}>'
                         f'<text:list-item>{corps}</text:list-item></text:list>')
            res.append(corps)
        return "".join(res)

    def position(self, boite):
        x, y, w, h, rot = boite
        if abs(rot) < .01:
            return f'svg:x="{cm(x)}" svg:y="{cm(y)}" svg:width="{cm(w)}" svg:height="{cm(h)}"'
        px, py = coin(boite)
        return f'svg:width="{cm(w)}" svg:height="{cm(h)}" draw:transform="rotate ({-math.radians(rot):.6f}) translate ({cm(px)} {cm(py)})"'

    def element(self, e):
        if e["type"] == "ligne":
            (x1, y1), (x2, y2) = e["p1"], e["p2"]
            return (f'<draw:line draw:style-name="{self.graphique(dict(e, fond=None))}" draw:layer="layout" svg:x1="{cm(x1)}" svg:y1="{cm(y1)}" '
                    f'svg:x2="{cm(x2)}" svg:y2="{cm(y2)}"><text:p/></draw:line>')
        if e["type"] == "chemin":
            pts = [p for s, _ in e["sous"] for p in s]
            x0, y0 = min(p[0] for p in pts), min(p[1] for p in pts)
            w, h = max(max(p[0] for p in pts) - x0, .01), max(max(p[1] for p in pts) - y0, .01)
            d = " ".join("M " + " L ".join(f"{round((px - x0) * 100)} {round((py - y0) * 100)}" for px, py in s) + (" Z" if f else "") for s, f in e["sous"])
            return (f'<draw:path draw:style-name="{self.graphique(e)}" draw:layer="layout" svg:x="{cm(x0)}" svg:y="{cm(y0)}" svg:width="{cm(w)}" '
                    f'svg:height="{cm(h)}" svg:viewBox="0 0 {round(w * 100)} {round(h * 100)}" svg:d="{d}"/>')
        if e["type"] == "image":
            href = self.image(e["donnees"])
            if not href:
                return ""
            return (f'<draw:frame draw:style-name="{self.graphique({})}" draw:layer="layout" {self.position(e["boite"])}>'
                    f'<draw:image xlink:href="{href}" xlink:type="simple" xlink:show="embed" xlink:actuate="onLoad"><text:p/></draw:image></draw:frame>')
        texte = self.paras(e.get("paras") or [])
        st = self.graphique(e)
        if e.get("geom", "rect") == "rect" and not e.get("fond") and not e.get("trait"):
            # zone de texte simple
            return (f'<draw:frame draw:style-name="{st}" draw:layer="layout" {self.position(e["boite"])}>'
                    f'<draw:text-box>{texte or "<text:p/>"}</draw:text-box></draw:frame>')
        t = ODF_GEOM.get(e.get("geom"), "rectangle")
        return (f'<draw:custom-shape draw:style-name="{st}" draw:layer="layout" {self.position(e["boite"])}>{texte}'
                f'<draw:enhanced-geometry svg:viewBox="0 0 21600 21600" draw:type="{t}"{chemin_odf(e.get("geom"))}/></draw:custom-shape>')

    def ecrire(self, sortie):
        m = self.m
        pages = []
        for i, d in enumerate(m["diapos"], 1):
            f = d.get("fond")
            props = ['presentation:background-visible="true" presentation:background-objects-visible="true"']
            if f and f.get("couleur"):
                props.append(f'draw:fill="solid" draw:fill-color="#{hexa(f["couleur"])}"')
            elif f and f.get("image"):
                href = self.image(f["image"])
                if href:
                    self.fonds.append((f"Fond{len(self.fonds) + 1}", href))
                    props.append(f'draw:fill="bitmap" draw:fill-image-name="{self.fonds[-1][0]}" style:repeat="stretch"')
            else:
                props.append('draw:fill="solid" draw:fill-color="#FFFFFF"')
            if d.get("masquee"):
                props.append('presentation:visibility="hidden"')
            corps = f'<style:drawing-page-properties {" ".join(props)}/>'
            dp = self.style("drawing-page", corps, corps)
            elems = "".join(self.element(e) for e in d["elems"])
            pages.append(f'<draw:page draw:name="page{i}" draw:style-name="{dp}" draw:master-page-name="Standard">{elems}</draw:page>')
        ns = ('xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0" xmlns:style="urn:oasis:names:tc:opendocument:xmlns:style:1.0" '
              'xmlns:text="urn:oasis:names:tc:opendocument:xmlns:text:1.0" xmlns:table="urn:oasis:names:tc:opendocument:xmlns:table:1.0" '
              'xmlns:draw="urn:oasis:names:tc:opendocument:xmlns:drawing:1.0" xmlns:fo="urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0" '
              'xmlns:xlink="http://www.w3.org/1999/xlink" xmlns:svg="urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0" '
              'xmlns:presentation="urn:oasis:names:tc:opendocument:xmlns:presentation:1.0" office:version="1.3"')
        niveaux = "".join(
            f'<text:list-level-style-bullet text:level="{i}" text:bullet-char="{"•–▪"[(i - 1) % 3]}"><style:list-level-properties '
            f'text:space-before="{0.8 * (i - 1):.2f}cm" text:min-label-width="0.6cm"/></text:list-level-style-bullet>' for i in range(1, 10))
        nums = "".join(
            f'<text:list-level-style-number text:level="{i}" style:num-suffix="." style:num-format="1"><style:list-level-properties '
            f'text:space-before="{0.8 * (i - 1):.2f}cm" text:min-label-width="0.6cm"/></text:list-level-style-number>' for i in range(1, 10))
        auto = (f'<text:list-style style:name="LB">{niveaux}</text:list-style><text:list-style style:name="LN">{nums}</text:list-style>'
                + "".join(self.styles) + "".join(self.txt.styles_auto))
        contenu = (f'<?xml version="1.0" encoding="UTF-8"?>\n<office:document-content {ns}><office:automatic-styles>{auto}</office:automatic-styles>'
                   f'<office:body><office:presentation>{"".join(pages)}</office:presentation></office:body></office:document-content>')
        styles = (f'<?xml version="1.0" encoding="UTF-8"?>\n<office:document-styles {ns}><office:styles>'
                  + "".join(f'<draw:fill-image draw:name="{n}" xlink:href="{h}" xlink:type="simple" xlink:show="embed" xlink:actuate="onLoad"/>' for n, h in self.fonds)
                  + '<style:default-style style:family="graphic"><style:graphic-properties draw:fill="none" draw:stroke="none"/>'
                  '<style:text-properties fo:font-size="18pt" fo:font-family="\'Liberation Sans\'"/></style:default-style></office:styles>'
                  f'<office:automatic-styles><style:page-layout style:name="PM1"><style:page-layout-properties fo:margin-top="0cm" fo:margin-bottom="0cm" '
                  f'fo:margin-left="0cm" fo:margin-right="0cm" fo:page-width="{cm(m["W"])}" fo:page-height="{cm(m["H"])}" style:print-orientation="landscape"/></style:page-layout>'
                  '<style:style style:name="Mdp1" style:family="drawing-page"><style:drawing-page-properties draw:fill="none"/></style:style></office:automatic-styles>'
                  '<office:master-styles><draw:layer-set><draw:layer draw:name="layout"/><draw:layer draw:name="background"/><draw:layer draw:name="backgroundobjects"/>'
                  '<draw:layer draw:name="controls"/><draw:layer draw:name="measurelines"/></draw:layer-set>'
                  '<style:master-page style:name="Standard" style:page-layout-name="PM1" draw:style-name="Mdp1"/></office:master-styles></office:document-styles>')
        manifeste = ['<?xml version="1.0" encoding="UTF-8"?>\n<manifest:manifest xmlns:manifest="urn:oasis:names:tc:opendocument:xmlns:manifest:1.0" manifest:version="1.3">',
                     '<manifest:file-entry manifest:full-path="/" manifest:media-type="application/vnd.oasis.opendocument.presentation"/>',
                     '<manifest:file-entry manifest:full-path="content.xml" manifest:media-type="text/xml"/>',
                     '<manifest:file-entry manifest:full-path="styles.xml" manifest:media-type="text/xml"/>']
        for i, (_, ext) in enumerate(self.images, 1):
            manifeste.append(f'<manifest:file-entry manifest:full-path="Pictures/image{i}.{ext}" manifest:media-type="image/{ext}"/>')
        manifeste.append("</manifest:manifest>")
        with zipfile.ZipFile(sortie, "w", zipfile.ZIP_DEFLATED) as z:
            z.writestr(zipfile.ZipInfo("mimetype"), "application/vnd.oasis.opendocument.presentation", zipfile.ZIP_STORED)
            z.writestr("META-INF/manifest.xml", "\n".join(manifeste))
            z.writestr("content.xml", contenu)
            z.writestr("styles.xml", styles)
            for i, (donnees, ext) in enumerate(self.images, 1):
                z.writestr(f"Pictures/image{i}.{ext}", donnees)


def chemin_odf(geom):
    """tracé explicite des formes simples, pour les logiciels qui ne connaissent pas draw:type"""
    chemins = {"rect": "M 0 0 L 21600 0 21600 21600 0 21600 Z N", "ellipse": "U 10800 10800 10800 10800 0 360 Z N",
               "diamond": "M 10800 0 L 21600 10800 10800 21600 0 10800 Z N", "triangle": "M 10800 0 L 21600 21600 0 21600 Z N",
               "rtTriangle": "M 0 0 L 21600 21600 0 21600 Z N"}
    c = chemins.get(geom)
    return f' draw:enhanced-path="{c}"' if c else ""


# ------------------------------------------------------------------ écriture : PPTX

class EcrivainPPTX:
    def __init__(self, m):
        self.m = m
        self.id = 1

    def nid(self):
        self.id += 1
        return self.id

    @staticmethod
    def emu(v):
        return int(round(v * 12700))

    def xfrm(self, boite, flip=""):
        x, y, w, h, rot = boite
        r = f' rot="{int(round(rot * 60000)) % 21600000}"' if abs(rot) > .01 else ""
        return (f'<a:xfrm{r}{flip}><a:off x="{self.emu(x)}" y="{self.emu(y)}"/><a:ext cx="{self.emu(max(w, 0))}" cy="{self.emu(max(h, 0))}"/></a:xfrm>')

    @staticmethod
    def remplir(c):
        if not c:
            return "<a:noFill/>"
        alpha = f'<a:alpha val="{int(c[3] * 100000)}"/>' if c[3] < 1 else ""
        return f'<a:solidFill><a:srgbClr val="{hexa(c)}">{alpha}</a:srgbClr></a:solidFill>'

    def trait(self, t):
        if not t:
            return "<a:ln><a:noFill/></a:ln>"
        return f'<a:ln w="{self.emu(t[1])}">{self.remplir(t[0])}</a:ln>'

    def texte(self, e):
        paras = e.get("paras") or []
        l, t, r, b = e.get("marges", (7.2, 3.6, 7.2, 3.6))
        corps = [f'<p:txBody><a:bodyPr wrap="{"square" if e.get("coupe", True) else "none"}" lIns="{self.emu(l)}" tIns="{self.emu(t)}" '
                 f'rIns="{self.emu(r)}" bIns="{self.emu(b)}" anchor="{e.get("ancre", "t")}" rtlCol="0"><a:noAutofit/></a:bodyPr><a:lstStyle/>']
        for p in paras or [doc.Para()]:
            al = {"c": "ctr", "r": "r", "j": "just"}.get(p.align, "l")
            ppr = f'<a:pPr algn="{al}"'
            if p.liste:
                ppr += f' marL="{342900 * (p.niveau + 1)}" lvl="{min(p.niveau, 8)}" indent="-285750">'
                ppr += '<a:buFont typeface="Arial"/><a:buChar char="•"/>' if p.liste == "puce" else '<a:buFont typeface="+mj-lt"/><a:buAutoNum type="arabicPeriod"/>'
                ppr += "</a:pPr>"
            else:
                ppr += f' marL="0" indent="0" lvl="{min(p.niveau, 8)}"><a:buNone/></a:pPr>'
            runs = []
            for ru in p.runs:
                if ru.image or not ru.texte:
                    continue
                a = ['lang="fr-FR"', 'dirty="0"']
                if ru.taille:
                    a.append(f'sz="{int(round(ru.taille * 100))}"')
                a.append(f'b="{int(ru.gras)}" i="{int(ru.ital)}"')
                if ru.soul:
                    a.append('u="sng"')
                if ru.barre:
                    a.append('strike="sngStrike"')
                if ru.pos:
                    a.append(f'baseline="{30000 if ru.pos > 0 else -25000}"')
                inner = self.remplir(doc_couleur(ru.couleur))
                if ru.police:
                    inner += f"<a:latin typeface={quoteattr(ru.police)}/><a:cs typeface={quoteattr(ru.police)}/>"
                for i, morceau in enumerate(ru.texte.split("\n")):
                    if i:
                        runs.append(f'<a:br><a:rPr {" ".join(a)}/></a:br>')
                    if morceau:
                        runs.append(f'<a:r><a:rPr {" ".join(a)}>{inner}</a:rPr><a:t>{escape(morceau)}</a:t></a:r>')
            taille = next((ru.taille for ru in p.runs if ru.taille), None)
            fin = f'<a:endParaRPr lang="fr-FR" dirty="0"{" sz=" + chr(34) + str(int(round(taille * 100))) + chr(34) if taille else ""}/>'
            corps.append(f"<a:p>{ppr}{''.join(runs)}{fin}</a:p>")
        corps.append("</p:txBody>")
        return "".join(corps)

    def element(self, e, rels, medias):
        i = self.nid()
        if e["type"] == "ligne":
            (x1, y1), (x2, y2) = e["p1"], e["p2"]
            flip = (' flipH="1"' if x2 < x1 else "") + (' flipV="1"' if y2 < y1 else "")
            boite = (min(x1, x2), min(y1, y2), abs(x2 - x1), abs(y2 - y1), 0)
            return (f'<p:cxnSp><p:nvCxnSpPr><p:cNvPr id="{i}" name="Connecteur {i}"/><p:cNvCxnSpPr/><p:nvPr/></p:nvCxnSpPr>'
                    f'<p:spPr>{self.xfrm(boite, flip)}<a:prstGeom prst="line"><a:avLst/></a:prstGeom>{self.trait(e["trait"])}</p:spPr></p:cxnSp>')
        if e["type"] == "image":
            conv = en_png(e["donnees"])
            if not conv:
                return ""
            medias.append(conv)
            rid = f"rId{len(rels) + 2}"
            rels.append((rid, "image", f"../media/image{self.media_n + len(medias)}.{conv[1]}"))
            return (f'<p:pic><p:nvPicPr><p:cNvPr id="{i}" name="Image {i}"/><p:cNvPicPr><a:picLocks noChangeAspect="1"/></p:cNvPicPr><p:nvPr/></p:nvPicPr>'
                    f'<p:blipFill><a:blip r:embed="{rid}"/><a:stretch><a:fillRect/></a:stretch></p:blipFill>'
                    f'<p:spPr>{self.xfrm(e["boite"])}<a:prstGeom prst="rect"><a:avLst/></a:prstGeom></p:spPr></p:pic>')
        if e["type"] == "chemin":
            pts = [p for s, _ in e["sous"] for p in s]
            x0, y0 = min(p[0] for p in pts), min(p[1] for p in pts)
            w, h = max(max(p[0] for p in pts) - x0, .01), max(max(p[1] for p in pts) - y0, .01)
            chemins = "".join(
                f'<a:path w="{self.emu(w)}" h="{self.emu(h)}"' + ('' if e.get("fond") else ' fill="none"') + ">"
                + f'<a:moveTo><a:pt x="{self.emu(s[0][0] - x0)}" y="{self.emu(s[0][1] - y0)}"/></a:moveTo>'
                + "".join(f'<a:lnTo><a:pt x="{self.emu(px - x0)}" y="{self.emu(py - y0)}"/></a:lnTo>' for px, py in s[1:])
                + ("<a:close/>" if f else "") + "</a:path>" for s, f in e["sous"])
            return (f'<p:sp><p:nvSpPr><p:cNvPr id="{i}" name="Forme {i}"/><p:cNvSpPr/><p:nvPr/></p:nvSpPr><p:spPr>{self.xfrm((x0, y0, w, h, 0))}'
                    f'<a:custGeom><a:avLst/><a:gdLst/><a:ahLst/><a:cxnLst/><a:rect l="0" t="0" r="r" b="b"/><a:pathLst>{chemins}</a:pathLst></a:custGeom>'
                    f'{self.remplir(e.get("fond"))}{self.trait(e.get("trait"))}</p:spPr></p:sp>')
        boite_texte = ' txBox="1"' if e.get("geom", "rect") == "rect" and not e.get("fond") and not e.get("trait") else ""
        return (f'<p:sp><p:nvSpPr><p:cNvPr id="{i}" name="Forme {i}"/><p:cNvSpPr{boite_texte}/><p:nvPr/></p:nvSpPr>'
                f'<p:spPr>{self.xfrm(e["boite"])}<a:prstGeom prst="{e.get("geom", "rect")}"><a:avLst/></a:prstGeom>'
                f'{self.remplir(e.get("fond"))}{self.trait(e.get("trait"))}</p:spPr>{self.texte(e)}</p:sp>')

    def ecrire(self, sortie):
        m = self.m
        P = 'xmlns:a="http://schemas.openxmlformats.org/drawingml/2006/main" xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships" xmlns:p="http://schemas.openxmlformats.org/presentationml/2006/main"'
        T = "http://schemas.openxmlformats.org/officeDocument/2006/relationships/"
        X = '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n'
        RELS = 'xmlns="http://schemas.openxmlformats.org/package/2006/relationships"'
        self.media_n = 0
        with zipfile.ZipFile(sortie, "w", zipfile.ZIP_DEFLATED) as z:
            for k, d in enumerate(m["diapos"], 1):
                self.id = 1
                rels, medias = [], []
                f = d.get("fond")
                bg = ""
                if f and f.get("couleur"):
                    bg = f'<p:bg><p:bgPr>{self.remplir(f["couleur"])}<a:effectLst/></p:bgPr></p:bg>'
                elif f and f.get("image"):
                    conv = en_png(f["image"])
                    if conv:
                        medias.append(conv)
                        rels.append(("rIdFond", "image", f"../media/image{self.media_n + len(medias)}.{conv[1]}"))
                        bg = '<p:bg><p:bgPr><a:blipFill dpi="0" rotWithShape="1"><a:blip r:embed="rIdFond"/><a:srcRect/><a:stretch><a:fillRect/></a:stretch></a:blipFill><a:effectLst/></p:bgPr></p:bg>'
                elems = "".join(self.element(e, rels, medias) for e in d["elems"])
                show = ' show="0"' if d.get("masquee") else ""
                z.writestr(f"ppt/slides/slide{k}.xml", f'{X}<p:sld {P}{show}><p:cSld>{bg}<p:spTree><p:nvGrpSpPr><p:cNvPr id="1" name=""/><p:cNvGrpSpPr/><p:nvPr/></p:nvGrpSpPr>'
                           '<p:grpSpPr><a:xfrm><a:off x="0" y="0"/><a:ext cx="0" cy="0"/><a:chOff x="0" y="0"/><a:chExt cx="0" cy="0"/></a:xfrm></p:grpSpPr>'
                           f'{elems}</p:spTree></p:cSld><p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr></p:sld>')
                z.writestr(f"ppt/slides/_rels/slide{k}.xml.rels", f'{X}<Relationships {RELS}><Relationship Id="rId1" Type="{T}slideLayout" Target="../slideLayouts/slideLayout1.xml"/>'
                           + "".join(f'<Relationship Id="{rid}" Type="{T}{t}" Target="{c}"/>' for rid, t, c in rels) + "</Relationships>")
                for donnees, ext in medias:
                    self.media_n += 1
                    z.writestr(f"ppt/media/image{self.media_n}.{ext}", donnees)
            n = len(m["diapos"])
            z.writestr("[Content_Types].xml", f'{X}<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">'
                       '<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Default Extension="xml" ContentType="application/xml"/>'
                       '<Default Extension="png" ContentType="image/png"/><Default Extension="jpeg" ContentType="image/jpeg"/><Default Extension="gif" ContentType="image/gif"/>'
                       '<Override PartName="/ppt/presentation.xml" ContentType="application/vnd.openxmlformats-officedocument.presentationml.presentation.main+xml"/>'
                       '<Override PartName="/ppt/slideMasters/slideMaster1.xml" ContentType="application/vnd.openxmlformats-officedocument.presentationml.slideMaster+xml"/>'
                       '<Override PartName="/ppt/slideLayouts/slideLayout1.xml" ContentType="application/vnd.openxmlformats-officedocument.presentationml.slideLayout+xml"/>'
                       '<Override PartName="/ppt/theme/theme1.xml" ContentType="application/vnd.openxmlformats-officedocument.theme+xml"/>'
                       + "".join(f'<Override PartName="/ppt/slides/slide{k}.xml" ContentType="application/vnd.openxmlformats-officedocument.presentationml.slide+xml"/>' for k in range(1, n + 1))
                       + "</Types>")
            z.writestr("_rels/.rels", f'{X}<Relationships {RELS}><Relationship Id="rId1" Type="{T}officeDocument" Target="ppt/presentation.xml"/></Relationships>')
            z.writestr("ppt/presentation.xml", f'{X}<p:presentation {P} saveSubsetFonts="1"><p:sldMasterIdLst><p:sldMasterId id="2147483648" r:id="rId1"/></p:sldMasterIdLst>'
                       '<p:sldIdLst>' + "".join(f'<p:sldId id="{255 + k}" r:id="rId{k + 10}"/>' for k in range(1, n + 1)) + '</p:sldIdLst>'
                       f'<p:sldSz cx="{self.emu(m["W"])}" cy="{self.emu(m["H"])}"/><p:notesSz cx="6858000" cy="9144000"/></p:presentation>')
            z.writestr("ppt/_rels/presentation.xml.rels", f'{X}<Relationships {RELS}><Relationship Id="rId1" Type="{T}slideMaster" Target="slideMasters/slideMaster1.xml"/>'
                       f'<Relationship Id="rId2" Type="{T}theme" Target="theme/theme1.xml"/>'
                       + "".join(f'<Relationship Id="rId{k + 10}" Type="{T}slide" Target="slides/slide{k}.xml"/>' for k in range(1, n + 1)) + "</Relationships>")
            arbre_vide = ('<p:cSld><p:spTree><p:nvGrpSpPr><p:cNvPr id="1" name=""/><p:cNvGrpSpPr/><p:nvPr/></p:nvGrpSpPr><p:grpSpPr><a:xfrm><a:off x="0" y="0"/>'
                          '<a:ext cx="0" cy="0"/><a:chOff x="0" y="0"/><a:chExt cx="0" cy="0"/></a:xfrm></p:grpSpPr></p:spTree></p:cSld>')
            z.writestr("ppt/slideMasters/slideMaster1.xml", f'{X}<p:sldMaster {P}>{arbre_vide.replace("<p:cSld>", "<p:cSld><p:bg><p:bgRef idx=" + chr(34) + "1001" + chr(34) + "><a:schemeClr val=" + chr(34) + "bg1" + chr(34) + "/></p:bgRef></p:bg>")}'
                       '<p:clrMap bg1="lt1" tx1="dk1" bg2="lt2" tx2="dk2" accent1="accent1" accent2="accent2" accent3="accent3" accent4="accent4" accent5="accent5" accent6="accent6" hlink="hlink" folHlink="folHlink"/>'
                       '<p:sldLayoutIdLst><p:sldLayoutId id="2147483649" r:id="rId1"/></p:sldLayoutIdLst>'
                       '<p:txStyles><p:titleStyle><a:lvl1pPr><a:defRPr sz="4400"><a:solidFill><a:schemeClr val="tx1"/></a:solidFill><a:latin typeface="+mj-lt"/></a:defRPr></a:lvl1pPr></p:titleStyle>'
                       '<p:bodyStyle><a:lvl1pPr><a:defRPr sz="2800"><a:solidFill><a:schemeClr val="tx1"/></a:solidFill><a:latin typeface="+mn-lt"/></a:defRPr></a:lvl1pPr></p:bodyStyle>'
                       '<p:otherStyle><a:lvl1pPr><a:defRPr sz="1800"><a:solidFill><a:schemeClr val="tx1"/></a:solidFill><a:latin typeface="+mn-lt"/></a:defRPr></a:lvl1pPr></p:otherStyle></p:txStyles></p:sldMaster>')
            z.writestr("ppt/slideMasters/_rels/slideMaster1.xml.rels", f'{X}<Relationships {RELS}><Relationship Id="rId1" Type="{T}slideLayout" Target="../slideLayouts/slideLayout1.xml"/>'
                       f'<Relationship Id="rId2" Type="{T}theme" Target="../theme/theme1.xml"/></Relationships>')
            z.writestr("ppt/slideLayouts/slideLayout1.xml", f'{X}<p:sldLayout {P} type="blank" preserve="1">{arbre_vide.replace("<p:cSld>", "<p:cSld name=" + chr(34) + "Vide" + chr(34) + ">")}'
                       '<p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr></p:sldLayout>')
            z.writestr("ppt/slideLayouts/_rels/slideLayout1.xml.rels", f'{X}<Relationships {RELS}><Relationship Id="rId1" Type="{T}slideMaster" Target="../slideMasters/slideMaster1.xml"/></Relationships>')
            z.writestr("ppt/theme/theme1.xml", THEME)


def doc_couleur(h):
    return rgba(h) if h else (0, 0, 0, 1)


THEME = ('<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n<a:theme xmlns:a="http://schemas.openxmlformats.org/drawingml/2006/main" name="Plume">'
         '<a:themeElements><a:clrScheme name="Plume"><a:dk1><a:srgbClr val="000000"/></a:dk1><a:lt1><a:srgbClr val="FFFFFF"/></a:lt1>'
         '<a:dk2><a:srgbClr val="44546A"/></a:dk2><a:lt2><a:srgbClr val="E7E6E6"/></a:lt2><a:accent1><a:srgbClr val="4472C4"/></a:accent1>'
         '<a:accent2><a:srgbClr val="ED7D31"/></a:accent2><a:accent3><a:srgbClr val="A5A5A5"/></a:accent3><a:accent4><a:srgbClr val="FFC000"/></a:accent4>'
         '<a:accent5><a:srgbClr val="5B9BD5"/></a:accent5><a:accent6><a:srgbClr val="70AD47"/></a:accent6><a:hlink><a:srgbClr val="0563C1"/></a:hlink>'
         '<a:folHlink><a:srgbClr val="954F72"/></a:folHlink></a:clrScheme><a:fontScheme name="Plume"><a:majorFont><a:latin typeface="Liberation Sans"/>'
         '<a:ea typeface=""/><a:cs typeface=""/></a:majorFont><a:minorFont><a:latin typeface="Liberation Sans"/><a:ea typeface=""/><a:cs typeface=""/></a:minorFont></a:fontScheme>'
         '<a:fmtScheme name="Plume"><a:fillStyleLst><a:solidFill><a:schemeClr val="phClr"/></a:solidFill><a:solidFill><a:schemeClr val="phClr"/></a:solidFill>'
         '<a:solidFill><a:schemeClr val="phClr"/></a:solidFill></a:fillStyleLst><a:lnStyleLst><a:ln w="9525"><a:solidFill><a:schemeClr val="phClr"/></a:solidFill></a:ln>'
         '<a:ln w="19050"><a:solidFill><a:schemeClr val="phClr"/></a:solidFill></a:ln><a:ln w="28575"><a:solidFill><a:schemeClr val="phClr"/></a:solidFill></a:ln></a:lnStyleLst>'
         '<a:effectStyleLst><a:effectStyle><a:effectLst/></a:effectStyle><a:effectStyle><a:effectLst/></a:effectStyle><a:effectStyle><a:effectLst/></a:effectStyle></a:effectStyleLst>'
         '<a:bgFillStyleLst><a:solidFill><a:schemeClr val="phClr"/></a:solidFill><a:solidFill><a:schemeClr val="phClr"/></a:solidFill><a:solidFill><a:schemeClr val="phClr"/></a:solidFill></a:bgFillStyleLst>'
         '</a:fmtScheme></a:themeElements></a:theme>')


# ------------------------------------------------------------------ aiguillage

def lire(entree, ext):
    if ext == "pptx":
        import pptx_pdf
        return pptx_pdf.lire_modele(entree)
    return lire_odp(entree)


def convertir(entree, ext, sortie, vers):
    """renvoie un avertissement ou None"""
    m = lire(entree, ext)
    if vers == "pdf":
        ecrire_pdf(m, sortie)
    elif vers == "odp":
        EcrivainODP(m).ecrire(sortie)
    elif vers == "pptx":
        EcrivainPPTX(m).ecrire(sortie)
    elif vers in ("txt", "html", "odt", "docx", "rtf"):
        blocs = []
        for i, d in enumerate(m["diapos"], 1):
            blocs.append(doc.Para([doc.Run(f"Diapo {i}")], titre=2))
            for e in d["elems"]:
                for p in e.get("paras") or []:
                    if p.texte.strip():
                        blocs.append(doc.Para([doc.Run(**dict(r.__dict__, taille=None, couleur=None, police=None)) for r in p.runs], liste=p.liste, niveau=p.niveau))
                if e["type"] == "image" and vers not in ("txt",):
                    im = doc.image(e["donnees"], maxi=300)
                    if im and im.largeur > 40:
                        blocs.append(doc.Para([doc.Run(image=im)]))
        doc.ecrire(blocs, sortie, vers, titre="Présentation")
    if m.get("manques"):
        return "Converti, mais sans : " + ", ".join(sorted(m["manques"])) + "."
    return None
