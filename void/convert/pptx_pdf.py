"""
Plume Convert — PPTX vers PDF, sans LibreOffice.

Un PPTX est un zip de XML qui décrit les diapos. On le lit et on redessine chaque diapo avec cairo
(formes, images, fonds) et Pango (textes) : thème, masques et dispositions, puces, tableaux, SmartArt.
Limites : les graphiques (charts), les effets (ombres, 3D) et les polices intégrées ne sont pas repris ;
une police absente est remplacée par une police proche.
"""
import colorsys
import io
import math
import posixpath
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
from pdf_odt import Erreur

EMU = 12700  # unités du PPTX par point
R = "{http://schemas.openxmlformats.org/officeDocument/2006/relationships}"
FILLS = ("noFill", "solidFill", "gradFill", "blipFill", "pattFill", "grpFill")
THEME_DEFAUT = {"dk1": "000000", "lt1": "FFFFFF", "dk2": "44546A", "lt2": "E7E6E6", "accent1": "4472C4",
                "accent2": "ED7D31", "accent3": "A5A5A5", "accent4": "FFC000", "accent5": "5B9BD5",
                "accent6": "70AD47", "hlink": "0563C1", "folHlink": "954F72"}
CARTE_DEFAUT = {"bg1": "lt1", "tx1": "dk1", "bg2": "lt2", "tx2": "dk2"}
PRESETS = {"black": "000000", "white": "FFFFFF", "red": "FF0000", "green": "008000", "blue": "0000FF",
           "yellow": "FFFF00", "gray": "808080", "grey": "808080", "orange": "FFA500", "darkGray": "A9A9A9",
           "lightGray": "D3D3D3", "darkBlue": "00008B", "darkRed": "8B0000", "purple": "800080"}
# polices Microsoft → équivalents libres aux mêmes dimensions
POLICES = {"Calibri": "Carlito", "Cambria": "Caladea", "Arial": "Liberation Sans", "Helvetica": "Liberation Sans",
           "Times New Roman": "Liberation Serif", "Courier New": "Liberation Mono", "Aptos": "Inter",
           "Segoe UI": "Inter", "Calibri Light": "Carlito"}
# caractères de puces dans les polices de symboles
SYMBOLES = {"§": "■", "Ø": "➢", "ü": "✓", "Ÿ": "•", "l": "●", "n": "■", "q": "❑", "v": "❖", "è": "➔",
            "à": "►", "o": "○", "ð": "➢", "Þ": "➔", "\uf0a7": "■", "\uf0b7": "•", "\uf0d8": "➢", "\uf0fc": "✓"}


# ------------------------------------------------------------------ outils XML

def nom(e):
    return e.tag.rpartition("}")[2] if isinstance(e.tag, str) else ""


def fils(e, n=None):
    return [c for c in e if n is None or nom(c) == n] if e is not None else []


def un(e, *chemin):
    for n in chemin:
        if e is None:
            return None
        e = next((c for c in e if nom(c) == n), None)
    return e


def entier(e, a, d=0):
    try:
        return int(e.get(a)) if e is not None and e.get(a) is not None else d
    except ValueError:
        return d


def pt(e, a, d=0):
    return entier(e, a, d) / EMU


def vrai(v):
    return v in ("1", "true", "on")


def remplissage(e):
    return next((c for c in e if nom(c) in FILLS), None) if e is not None else None


def hexa(v):
    try:
        return tuple(int(v[i:i + 2], 16) / 255 for i in (0, 2, 4))
    except (TypeError, ValueError):
        return None


def enfants_formes(arbre):
    """formes d'un arbre (spTree, grpSp), en ouvrant les mc:AlternateContent"""
    for c in fils(arbre):
        if nom(c) == "AlternateContent":
            choix = un(c, "Fallback") or un(c, "Choice")
            if choix is None:
                choix = un(c, "Choice")
            yield from enfants_formes(choix)
        else:
            yield c


def ph_de(el):
    nv = next((c for c in el if nom(c).startswith("nv")), None)
    return un(nv, "nvPr", "ph")


def type_ph(ph):
    t = ph.get("type", "obj")
    return {"ctrTitle": "title", "subTitle": "body", "obj": "body"}.get(t, t)


class Paquet:
    def __init__(self, chemin):
        try:
            self.z = zipfile.ZipFile(chemin)
        except (zipfile.BadZipFile, OSError):
            with open(chemin, "rb") as f:
                ole = f.read(8) == b"\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1"
            raise Erreur("Ce fichier est protégé par un mot de passe." if ole else "Ce fichier PPTX est illisible ou abîmé.")
        self.cache = {}

    def xml(self, part):
        if part is None:
            return None
        if part not in self.cache:
            try:
                self.cache[part] = ET.fromstring(self.z.read(part))
            except (KeyError, ET.ParseError):
                self.cache[part] = None
        return self.cache[part]

    def octets(self, part):
        try:
            return self.z.read(part)
        except KeyError:
            return None

    def liens(self, part):
        """{rId: (type, chemin dans le zip)}"""
        if part is None:
            return {}
        d, f = posixpath.split(part)
        rels = self.xml(posixpath.join(d, "_rels", f + ".rels"))
        res = {}
        for l in fils(rels):
            if l.get("TargetMode") == "External":
                continue
            t = l.get("Target", "")
            res[l.get("Id")] = (l.get("Type", "").rpartition("/")[2],
                                posixpath.normpath(t.lstrip("/") if t.startswith("/") else posixpath.join(d, t)))
        return res

    def lien(self, part, type_):
        return next((c for t, c in self.liens(part).values() if t == type_), None)


class Theme:
    def __init__(self, x):
        el = un(x, "themeElements")
        self.couleurs = {k: hexa(v) for k, v in THEME_DEFAUT.items()}
        for c in fils(un(el, "clrScheme")):
            v = next(iter(c), None)
            if v is not None:
                rgb = hexa(v.get("lastClr") if nom(v) == "sysClr" else v.get("val"))
                if rgb:
                    self.couleurs[nom(c)] = rgb
        polices = un(el, "fontScheme")
        self.majeure = (un(polices, "majorFont", "latin") if polices is not None else None)
        self.mineure = (un(polices, "minorFont", "latin") if polices is not None else None)
        self.majeure = self.majeure.get("typeface") if self.majeure is not None else "Sans"
        self.mineure = self.mineure.get("typeface") if self.mineure is not None else "Sans"
        fmt = un(el, "fmtScheme")
        self.fonds = fils(un(fmt, "fillStyleLst"))
        self.traits = fils(un(fmt, "lnStyleLst"))
        self.fonds_diapo = fils(un(fmt, "bgFillStyleLst"))


# ------------------------------------------------------------------ formes toutes faites

def polygone(cr, pts):
    cr.move_to(*pts[0])
    for p in pts[1:]:
        cr.line_to(*p)
    cr.close_path()


def ovale(cr, x, y, w, h):
    if w <= 0 or h <= 0:
        return
    cr.save()
    cr.translate(x + w / 2, y + h / 2)
    cr.scale(w / 2, h / 2)
    cr.new_sub_path()
    cr.arc(0, 0, 1, 0, 2 * math.pi)
    cr.restore()


def arrondi(cr, w, h, r, coins=(1, 1, 1, 1)):
    r = max(0, min(r, w / 2, h / 2))
    hg, hd, bd, bg = (r * c for c in coins)
    cr.new_sub_path()
    cr.move_to(hg, 0)
    cr.line_to(w - hd, 0)
    if hd:
        cr.arc(w - hd, hd, hd, -math.pi / 2, 0)
    cr.line_to(w, h - bd)
    if bd:
        cr.arc(w - bd, h - bd, bd, 0, math.pi / 2)
    cr.line_to(bg, h)
    if bg:
        cr.arc(bg, h - bg, bg, math.pi / 2, math.pi)
    cr.line_to(0, hg)
    if hg:
        cr.arc(hg, hg, hg, math.pi, 3 * math.pi / 2)
    cr.close_path()


def fleche_droite(cr, w, h, adj):
    a1, a2 = adj.get("adj1", 50000) / 100000, min(w, h) * adj.get("adj2", 50000) / 100000
    y1, y2, x1 = h / 2 - h * a1 / 2, h / 2 + h * a1 / 2, max(w - a2, 0)
    polygone(cr, [(0, y1), (x1, y1), (x1, 0), (w, h / 2), (x1, h), (x1, y2), (0, y2)])


LIGNES = ("line", "straightConnector1", "bentConnector2", "bentConnector3", "bentConnector4", "bentConnector5",
          "curvedConnector2", "curvedConnector3", "curvedConnector4", "curvedConnector5", "arc")


def forme_prete(cr, prst, w, h, adj):
    """trace la forme ; renvoie le point et la direction des deux bouts si c'est une ligne"""
    m = min(w, h)

    def a(n, d):
        return adj.get(n, d) / 100000

    if prst in LIGNES:
        if prst.startswith("bent"):
            x = w * a("adj1", 50000)
            cr.move_to(0, 0)
            cr.line_to(x, 0)
            cr.line_to(x, h)
            cr.line_to(w, h)
            return ((0, 0), (-1, 0)), ((w, h), (1, 0))
        if prst.startswith("curved"):
            cr.move_to(0, 0)
            cr.curve_to(w / 2, 0, w / 2, h, w, h)
            return ((0, 0), (-1, 0)), ((w, h), (1, 0))
        cr.move_to(0, 0)
        cr.line_to(w, h)
        n = math.hypot(w, h) or 1
        return ((0, 0), (-w / n, -h / n)), ((w, h), (w / n, h / n))
    if prst in ("ellipse", "flowChartConnector", "donut", "pie", "chord"):
        ovale(cr, 0, 0, w, h)
    elif prst in ("roundRect", "flowChartAlternateProcess"):
        arrondi(cr, w, h, m * a("adj", 16667))
    elif prst == "flowChartTerminator":
        arrondi(cr, w, h, m / 2)
    elif prst == "round2SameRect":
        arrondi(cr, w, h, m * a("adj1", 16667), (1, 1, 0, 0))
    elif prst == "round1Rect":
        arrondi(cr, w, h, m * a("adj", 16667), (0, 1, 0, 0))
    elif prst == "triangle":
        polygone(cr, [(w * a("adj", 50000), 0), (w, h), (0, h)])
    elif prst == "rtTriangle":
        polygone(cr, [(0, 0), (w, h), (0, h)])
    elif prst in ("diamond", "flowChartDecision"):
        polygone(cr, [(w / 2, 0), (w, h / 2), (w / 2, h), (0, h / 2)])
    elif prst in ("parallelogram", "flowChartInputOutput"):
        o = m * a("adj", 25000)
        polygone(cr, [(o, 0), (w, 0), (w - o, h), (0, h)])
    elif prst == "trapezoid":
        o = m * a("adj", 25000)
        polygone(cr, [(o, 0), (w - o, 0), (w, h), (0, h)])
    elif prst == "hexagon":
        o = m * a("adj", 25000)
        polygone(cr, [(o, 0), (w - o, 0), (w, h / 2), (w - o, h), (o, h), (0, h / 2)])
    elif prst == "octagon":
        o = m * a("adj", 29289)
        polygone(cr, [(o, 0), (w - o, 0), (w, o), (w, h - o), (w - o, h), (o, h), (0, h - o), (0, o)])
    elif prst == "homePlate":
        o = m * a("adj", 50000)
        polygone(cr, [(0, 0), (w - o, 0), (w, h / 2), (w - o, h), (0, h)])
    elif prst == "chevron":
        o = m * a("adj", 50000)
        polygone(cr, [(0, 0), (w - o, 0), (w, h / 2), (w - o, h), (0, h), (o, h / 2)])
    elif prst == "pentagon":
        polygone(cr, [(w / 2, 0), (w, h * .38), (w * .81, h), (w * .19, h), (0, h * .38)])
    elif prst in ("plus", "flowChartSummingJunction"):
        o = m * a("adj", 25000)
        polygone(cr, [(o, 0), (w - o, 0), (w - o, o), (w, o), (w, h - o), (w - o, h - o), (w - o, h), (o, h),
                      (o, h - o), (0, h - o), (0, o), (o, o)])
    elif prst in ("star5", "star4", "star6", "star8"):
        n = int(prst[4:])
        pts = []
        for i in range(2 * n):
            r = 1 if i % 2 == 0 else (.38 if n == 5 else .5)
            t = -math.pi / 2 + i * math.pi / n
            pts.append((w / 2 + r * w / 2 * math.cos(t), h / 2 + r * h / 2 * math.sin(t)))
        polygone(cr, pts)
    elif prst in ("rightArrow", "leftArrow", "upArrow", "downArrow"):
        cr.save()
        if prst == "leftArrow":
            cr.translate(w, 0)
            cr.scale(-1, 1)
            fleche_droite(cr, w, h, adj)
        elif prst == "downArrow":
            cr.translate(w, 0)
            cr.rotate(math.pi / 2)
            fleche_droite(cr, h, w, adj)
        elif prst == "upArrow":
            cr.translate(0, h)
            cr.rotate(-math.pi / 2)
            fleche_droite(cr, h, w, adj)
        else:
            fleche_droite(cr, w, h, adj)
        cr.restore()
    else:
        cr.rectangle(0, 0, w, h)
    return None


def forme_libre(cr, geom, w, h):
    """custGeom : chemins dessinés à la main ; renvoie False si on ne sait pas la lire"""
    chemins = fils(un(geom, "pathLst"), "path")
    if not chemins:
        return False
    for p in chemins:
        pw, ph = entier(p, "w", int(w * EMU)), entier(p, "h", int(h * EMU))
        sx, sy = (w / pw if pw else 0), (h / ph if ph else 0)
        noms = {"l": 0, "t": 0, "r": pw, "b": ph, "w": pw, "h": ph, "wd2": pw / 2, "hd2": ph / 2, "hc": pw / 2, "vc": ph / 2}

        def val(v):
            return noms[v] if v in noms else float(v)

        for c in p:
            n = nom(c)
            pts = [(val(q.get("x")) * sx, val(q.get("y")) * sy) for q in fils(c, "pt")]
            if n == "moveTo" and pts:
                cr.move_to(*pts[0])
            elif n == "lnTo" and pts:
                cr.line_to(*pts[0])
            elif n == "cubicBezTo" and len(pts) == 3:
                cr.curve_to(*pts[0], *pts[1], *pts[2])
            elif n == "quadBezTo" and len(pts) == 2:
                x0, y0 = cr.get_current_point() if cr.has_current_point() else pts[0]
                (x1, y1), (x2, y2) = pts
                cr.curve_to(x0 + 2 / 3 * (x1 - x0), y0 + 2 / 3 * (y1 - y0), x2 + 2 / 3 * (x1 - x2), y2 + 2 / 3 * (y1 - y2), x2, y2)
            elif n == "arcTo":
                wr, hr = val(c.get("wR", "0")) * sx, val(c.get("hR", "0")) * sy
                st, sw = math.radians(val(c.get("stAng", "0")) / 60000), math.radians(val(c.get("swAng", "0")) / 60000)
                if wr <= 0 or hr <= 0 or not cr.has_current_point():
                    continue
                x0, y0 = cr.get_current_point()
                cx, cy = x0 - wr * math.cos(st), y0 - hr * math.sin(st)
                cr.save()
                cr.translate(cx, cy)
                cr.scale(wr, hr)
                (cr.arc if sw >= 0 else cr.arc_negative)(0, 0, 1, st, st + sw)
                cr.restore()
            elif n == "close":
                cr.close_path()
    return True


def pointe(cr, bout, larg):
    (x, y), (dx, dy) = bout
    t = max(3 * larg, 4)
    px, py = -dy, dx
    cr.move_to(x + dx * t * .2, y + dy * t * .2)
    cr.line_to(x - dx * t + px * t / 2, y - dy * t + py * t / 2)
    cr.line_to(x - dx * t - px * t / 2, y - dy * t - py * t / 2)
    cr.close_path()
    cr.fill()


SIMPLES = ("rect", "roundRect", "ellipse", "triangle", "rtTriangle", "diamond", "parallelogram", "trapezoid", "hexagon",
           "octagon", "pentagon", "homePlate", "chevron", "rightArrow", "leftArrow", "upArrow", "downArrow", "plus", "star5",
           "flowChartProcess", "flowChartDecision", "flowChartConnector", "flowChartTerminator", "flowChartAlternateProcess")


def boite(M, w, h):
    """boîte (0, 0, w, h) dans le repère M → (x, y, largeur, hauteur, rotation en degrés) sur la page"""
    cx, cy = M.transform_point(w / 2, h / 2)
    kx, ky = math.hypot(M.xx, M.yx), math.hypot(M.xy, M.yy)
    ww, hh = w * kx, h * ky
    return cx - ww / 2, cy - hh / 2, ww, hh, math.degrees(math.atan2(M.yx, M.xx))


def hexrgb(c):
    return "%02X%02X%02X" % tuple(int(round(v * 255)) for v in c[:3]) if c else None


def numero(n, genre):
    if genre.startswith("alpha"):
        s = ""
        while n > 0:
            n, r = divmod(n - 1, 26)
            s = chr(97 + r) + s
        s = s or "a"
        return s.upper() if genre.startswith("alphaUc") else s
    if genre.startswith("roman"):
        s = ""
        for v, l in ((1000, "m"), (900, "cm"), (500, "d"), (400, "cd"), (100, "c"), (90, "xc"), (50, "l"), (40, "xl"),
                     (10, "x"), (9, "ix"), (5, "v"), (4, "iv"), (1, "i")):
            while n >= v:
                s, n = s + l, n - v
        return s.upper() if genre.startswith("romanUc") else s
    return str(n)


def puce_num(n, genre):
    t = numero(n, genre)
    if genre.endswith("ParenBoth"):
        return f"({t})"
    if genre.endswith("ParenR"):
        return t + ")"
    if genre.endswith("Plain"):
        return t
    return t + "."


ETROITES = ("Anton", "Oswald", "Bebas Neue", "League Gothic", "Fjalla One", "Teko", "Barlow Condensed", "Impact")


def police(nom_):
    """la police voulue, puis une remplaçante de même largeur si elle n'est pas installée"""
    v = POLICES.get(nom_)
    if not v and (nom_ in ETROITES or any(m in nom_ for m in ("Narrow", "Condensed", "Compressed"))):
        v = "Nimbus Sans Narrow,DejaVu Sans Condensed"
    return f"{nom_},{v}" if v else nom_


# ------------------------------------------------------------------ une diapo

class Diapo:
    def __init__(self, pq, part, sld, pres, manques, rang, images):
        self.pq, self.part, self.sld, self.manques, self.rang, self.images = pq, part, sld, manques, rang, images
        self.defaut = un(pres, "defaultTextStyle")
        self.W, self.H = pt(un(pres, "sldSz"), "cx", 9144000), pt(un(pres, "sldSz"), "cy", 6858000)
        self.layout_part = pq.lien(part, "slideLayout")
        self.layout = pq.xml(self.layout_part)
        self.master_part = pq.lien(self.layout_part, "slideMaster")
        self.master = pq.xml(self.master_part)
        self.theme = Theme(pq.xml(pq.lien(self.master_part, "theme")))
        cm = un(self.master, "clrMap")
        self.carte = dict(cm.attrib) if cm is not None else dict(CARTE_DEFAUT)
        for x in (self.layout, sld):
            o = un(x, "clrMapOvr", "overrideClrMapping")
            if o is not None:
                self.carte = dict(o.attrib)
        self.styles = un(self.master, "txStyles")
        self.tstyles = pq.xml(pq.lien("ppt/presentation.xml", "tableStyles"))
        self.phclr = None
        self.grp = [None]
        self._trait = None
        self.capture = None  # liste d'éléments si on lit la diapo au lieu de la dessiner (PPTX → ODP)
        self._forme = None

    # ---- couleurs

    def schema(self, val):
        if val == "phClr":
            return self.phclr[:3] if self.phclr else (0, 0, 0)
        return self.theme.couleurs.get(self.carte.get(val, CARTE_DEFAUT.get(val, val)))

    def coul(self, el):
        """élément qui contient une couleur (solidFill, buClr, gs…) → (r, g, b, a) ou None"""
        for c in fils(el):
            n = nom(c)
            if n == "srgbClr":
                rgb = hexa(c.get("val"))
            elif n == "schemeClr":
                rgb = self.schema(c.get("val"))
            elif n == "sysClr":
                rgb = hexa(c.get("lastClr", "000000"))
            elif n == "prstClr":
                rgb = hexa(PRESETS.get(c.get("val"), "000000"))
            elif n == "scrgbClr":
                rgb = tuple(min(max(entier(c, k) / 100000, 0), 1) ** (1 / 2.2) for k in "rgb")
            else:
                continue
            if rgb is None:
                return None
            r, g, b = rgb
            al = 1
            for m in c:
                n, v = nom(m), entier(m, "val") / 100000
                if n == "alpha":
                    al = v
                elif n in ("lumMod", "lumOff", "satMod"):
                    h, l, s = colorsys.rgb_to_hls(r, g, b)
                    if n == "lumMod":
                        l *= v
                    elif n == "lumOff":
                        l += v
                    else:
                        s *= v
                    r, g, b = colorsys.hls_to_rgb(h, min(max(l, 0), 1), min(max(s, 0), 1))
                elif n == "tint":
                    r, g, b = (x * v + 1 - v for x in (r, g, b))
                elif n == "shade":
                    r, g, b = (x * v for x in (r, g, b))
            return (min(max(r, 0), 1), min(max(g, 0), 1), min(max(b, 0), 1), al)
        return None

    def coul_remplissage(self, f):
        if f is None:
            return None
        if nom(f) == "solidFill":
            return self.coul(f)
        if nom(f) == "gradFill":
            gs = fils(un(f, "gsLst"), "gs")
            return self.coul(gs[0]) if gs else None
        if nom(f) == "pattFill":
            return self.coul(un(f, "fgClr"))
        return None

    # ---- images

    def image(self, part, r_id):
        cible = self.pq.liens(part).get(r_id)
        if not cible:
            return None
        chemin = cible[1]
        if chemin in self.images:
            return self.images[chemin]
        data, surf = self.pq.octets(chemin), None
        if data:
            try:
                ch = GdkPixbuf.PixbufLoader()
                ch.write(data)
                ch.close()
                pix = ch.get_pixbuf()
                w, h = pix.get_width(), pix.get_height()
                jpeg = data[:3] == b"\xff\xd8\xff"
                if max(w, h) > 3000 and not jpeg:
                    k = 3000 / max(w, h)
                    pix = pix.scale_simple(max(1, int(w * k)), max(1, int(h * k)), GdkPixbuf.InterpType.BILINEAR)
                if jpeg and not pix.get_has_alpha():
                    # le PDF garde le JPEG tel quel : fichier léger
                    surf = cairo.ImageSurface(cairo.FORMAT_RGB24, w, h)
                    surf.set_mime_data(cairo.MIME_TYPE_JPEG, data)
                else:
                    ok, png = pix.save_to_bufferv("png", [], [])
                    surf = cairo.ImageSurface.create_from_png(io.BytesIO(bytes(png)))
            except (GLib.Error, cairo.Error, MemoryError):
                surf = None
        if surf is None:
            self.manques.add("certaines images (" + posixpath.splitext(chemin)[1].lstrip(".").upper() + ")")
        self.images[chemin] = surf
        return surf

    def poser_image(self, cr, surf, w, h, blip_fill, opacite=1):
        """peint l'image dans le chemin courant (0, 0, w, h)"""
        src = un(blip_fill, "srcRect")
        l, t, r, b = (entier(src, k) / 100000 for k in ("l", "t", "r", "b"))
        iw, ih = surf.get_width(), surf.get_height()
        sw, sh = iw * (1 - l - r), ih * (1 - t - b)
        if sw <= 0 or sh <= 0 or w <= 0 or h <= 0:
            cr.new_path()
            return
        cr.save()
        cr.clip()
        cr.scale(w / sw, h / sh)
        cr.set_source_surface(surf, -iw * l, -ih * t)
        cr.get_source().set_filter(cairo.FILTER_GOOD)
        cr.paint_with_alpha(opacite)
        cr.restore()

    # ---- peinture

    def peindre(self, cr, f, part, w, h):
        """remplit le chemin courant (gardé) ; f = solidFill, gradFill…"""
        n = nom(f) if f is not None else "noFill"
        if n == "grpFill":
            f = self.grp[-1]
            n = nom(f) if f is not None else "noFill"
        if n in ("solidFill", "pattFill"):
            c = self.coul_remplissage(f)
            if c:
                cr.set_source_rgba(*c)
                cr.fill_preserve()
        elif n == "gradFill":
            gs = sorted(((entier(s, "pos") / 100000, self.coul(s)) for s in fils(un(f, "gsLst"), "gs")), key=lambda s: s[0])
            if un(f, "path") is not None:
                pat = cairo.RadialGradient(w / 2, h / 2, 0, w / 2, h / 2, max(math.hypot(w, h) / 2, 1))
            else:
                a = math.radians(entier(un(f, "lin"), "ang") / 60000)
                dx, dy = math.cos(a), math.sin(a)
                L = max((abs(w * dx) + abs(h * dy)) / 2, .5)
                pat = cairo.LinearGradient(w / 2 - dx * L, h / 2 - dy * L, w / 2 + dx * L, h / 2 + dy * L)
            for pos, c in gs:
                if c:
                    pat.add_color_stop_rgba(pos, *c)
            cr.set_source(pat)
            cr.fill_preserve()
        elif n == "blipFill":
            blip = un(f, "blip")
            surf = self.image(part, blip.get(R + "embed")) if blip is not None else None
            if surf:
                amt = un(blip, "alphaModFix")
                chemin = cr.copy_path()
                self.poser_image(cr, surf, w, h, f, entier(amt, "amt", 100000) / 100000)
                cr.append_path(chemin)

    def trait(self, cr, ln, ref):
        """contour du chemin courant ; ln = a:ln de la forme, ref = a:lnRef de son style"""
        defaut = None
        self._trait = None
        if ref is not None and entier(ref, "idx") > 0 and self.theme.traits:
            defaut = self.theme.traits[min(entier(ref, "idx"), len(self.theme.traits)) - 1]
            self.phclr = self.coul(ref)
        f = remplissage(ln)
        if f is None:
            f = remplissage(defaut)
        if f is None or nom(f) == "noFill":
            return 0
        c = self.coul_remplissage(f)
        if not c:
            return 0
        larg = pt(ln if ln is not None and ln.get("w") else defaut, "w", 9525) or .5
        self._trait = c
        cr.set_source_rgba(*c)
        cr.set_line_width(larg)
        tiret = un(ln, "prstDash")
        motif = {"dash": [4, 3], "sysDash": [3, 1], "dot": [1, 1], "sysDot": [1, 1], "lgDash": [8, 3],
                 "dashDot": [4, 3, 1, 3]}.get(tiret.get("val") if tiret is not None else "", [])
        cr.set_dash([m * larg for m in motif])
        cr.stroke_preserve()
        cr.set_dash([])
        return larg

    # ---- arbre de formes

    def chaine(self, el):
        """la forme, puis ses modèles dans la disposition et le masque (placeholders)"""
        ph = ph_de(el)
        res = [el]
        if ph is None:
            return res
        for arbre, par_idx in ((un(self.layout, "cSld", "spTree"), True), (un(self.master, "cSld", "spTree"), False)):
            cands = [(e, ph_de(e)) for e in enfants_formes(arbre)]
            cands = [(e, p) for e, p in cands if p is not None]
            trouve = None
            if par_idx and ph.get("idx") is not None:
                trouve = next((e for e, p in cands if p.get("idx") == ph.get("idx")), None)
            if trouve is None:
                trouve = next((e for e, p in cands if type_ph(p) == type_ph(ph)), None)
            if trouve is not None:
                res.append(trouve)
        return res

    def arbre(self, cr, part, arbre, modele):
        for el in enfants_formes(arbre):
            n = nom(el)
            if n not in ("sp", "cxnSp", "pic", "grpSp", "graphicFrame"):
                continue
            nv = next((c for c in el if nom(c).startswith("nv")), None)
            if vrai(un(nv, "cNvPr").get("hidden", "0") if un(nv, "cNvPr") is not None else "0"):
                continue
            if modele and ph_de(el) is not None:
                continue  # textes d'exemple des modèles : jamais imprimés
            cr.save()
            try:
                if n == "grpSp":
                    self.groupe(cr, part, el, modele)
                elif n == "graphicFrame":
                    self.cadre(cr, part, el)
                else:
                    self.forme(cr, part, el, modele)
            except (ValueError, TypeError, ZeroDivisionError, cairo.Error, GLib.Error):
                self.manques.add("certaines formes")
            finally:
                cr.restore()
                cr.new_path()

    def placer(self, cr, xfrm):
        """passe dans le repère de la forme ; renvoie (largeur, hauteur)"""
        off, ext = un(xfrm, "off"), un(xfrm, "ext")
        x, y, w, h = pt(off, "x"), pt(off, "y"), pt(ext, "cx"), pt(ext, "cy")
        cr.translate(x + w / 2, y + h / 2)
        cr.rotate(math.radians(entier(xfrm, "rot") / 60000))
        cr.scale(-1 if vrai(xfrm.get("flipH")) else 1, -1 if vrai(xfrm.get("flipV")) else 1)
        cr.translate(-w / 2, -h / 2)
        return w, h

    def groupe(self, cr, part, g, modele):
        gp = un(g, "grpSpPr")
        xfrm = un(gp, "xfrm")
        if xfrm is not None:
            w, h = self.placer(cr, xfrm)
            cho, che = un(xfrm, "chOff"), un(xfrm, "chExt")
            cw, ch = pt(che, "cx"), pt(che, "cy")
            if cw > 0 and ch > 0 and w > 0 and h > 0:
                cr.scale(w / cw, h / ch)
            cr.translate(-pt(cho, "x"), -pt(cho, "y"))
        f = remplissage(gp)
        self.grp.append(f if f is not None and nom(f) != "grpFill" else self.grp[-1])
        try:
            self.arbre(cr, part, g, modele)
        finally:
            self.grp.pop()

    def peinture(self, cr, part, el, sppr, style, w, h):
        """trace et peint la forme (sans son texte) dans le repère courant"""
        geom = next((g for s in sppr for g in fils(s) if nom(g) in ("prstGeom", "custGeom")), None)
        bouts = None
        if geom is not None and nom(geom) == "custGeom":
            try:
                ok = forme_libre(cr, geom, w, h)
            except (ValueError, KeyError):
                cr.new_path()
                ok = False
            if not ok:
                cr.rectangle(0, 0, w, h)
            prst = None
        else:
            prst = geom.get("prst", "rect") if geom is not None else "rect"
            adj = {g.get("name"): float(g.get("fmla", "val 0").split()[-1]) for g in fils(un(geom, "avLst"), "gd")
                   if g.get("fmla", "").startswith("val ")}
            bouts = forme_prete(cr, prst, w, h, adj)
        f = None
        if nom(el) == "pic":
            bf = un(el, "blipFill")
            blip = un(bf, "blip")
            surf = self.image(part, blip.get(R + "embed")) if blip is not None else None
            if surf:
                chemin = cr.copy_path()
                amt = un(blip, "alphaModFix")
                self.poser_image(cr, surf, w, h, bf, entier(amt, "amt", 100000) / 100000)
                cr.append_path(chemin)
        elif bouts is None:
            f = next((remplissage(s) for s in sppr if remplissage(s) is not None), None)
            ref = un(style, "fillRef")
            if f is None and ref is not None and entier(ref, "idx") > 0:
                i = entier(ref, "idx")
                liste = self.theme.fonds_diapo if i >= 1001 else self.theme.fonds
                i = i - 1000 if i >= 1001 else i
                if liste:
                    f = liste[min(i, len(liste)) - 1]
                    self.phclr = self.coul(ref)
            if f is not None:
                self.peindre(cr, f, part, w, h)
        ln = next((un(s, "ln") for s in sppr if un(s, "ln") is not None), None)
        larg = self.trait(cr, ln, un(style, "lnRef"))
        if bouts and larg:
            for bout, cote in ((bouts[0], "headEnd"), (bouts[1], "tailEnd")):
                e = un(ln, cote)
                if e is not None and e.get("type", "none") != "none":
                    pointe(cr, bout, larg)
        cr.new_path()
        return {"prst": prst, "bouts": bouts, "fond": f, "larg": larg, "trait": self._trait}

    def capturer(self, cr, m0, part, el, sppr, style, xfrm, w, h, info):
        """note la forme comme élément éditable, ou comme image si elle est trop complexe"""
        M = cr.get_matrix()
        x, y, ww, hh, rot = boite(M, w, h)
        k = math.hypot(M.xx, M.yx)
        trait = (info["trait"], info["larg"] * k) if info["larg"] and info["trait"] else None
        f, prst = info["fond"], info["prst"]
        if f is not None and nom(f) == "grpFill":
            f = self.grp[-1]
        if info["bouts"]:
            if trait:
                (a, _), (b, _) = info["bouts"]
                self.capture.append({"type": "ligne", "p1": M.transform_point(*a), "p2": M.transform_point(*b), "trait": trait})
            return
        bf = un(el, "blipFill")
        if nom(el) == "pic" and prst == "rect" and un(bf, "srcRect") is None and un(un(bf, "blip"), "alphaModFix") is None:
            blip = un(bf, "blip")
            cible = self.pq.liens(part).get(blip.get(R + "embed")) if blip is not None else None
            donnees = self.pq.octets(cible[1]) if cible else None
            if donnees and self.images.get(cible[1]) is not None:
                self.capture.append({"type": "image", "boite": (x, y, ww, hh, rot), "donnees": donnees})
            return
        simple = nom(el) != "pic" and prst in SIMPLES and (f is None or nom(f) in ("noFill", "solidFill", "pattFill"))
        if simple:
            fond = self.coul_remplissage(f) if f is not None and nom(f) != "noFill" else None
            if fond is None and trait is None and un(el, "txBody") is None:
                return
            self._forme = {"type": "forme", "boite": (x, y, ww, hh, rot), "geom": prst, "fond": fond, "trait": trait}
            self.capture.append(self._forme)
            return
        # trop complexe : on la dessine dans une image
        coins = [M.transform_point(px, py) for px, py in ((0, 0), (w, 0), (0, h), (w, h))]
        marge = (trait[1] if trait else 0) + 1
        bx, by = min(p[0] for p in coins) - marge, min(p[1] for p in coins) - marge
        bw, bh = max(p[0] for p in coins) + marge - bx, max(p[1] for p in coins) + marge - by
        if bw < 1 or bh < 1:
            return
        z = min(3, math.sqrt(4e6 / (bw * bh)))
        surf = cairo.ImageSurface(cairo.FORMAT_ARGB32, max(1, int(bw * z)), max(1, int(bh * z)))
        cr2 = cairo.Context(surf)
        cr2.set_matrix(m0.multiply(cairo.Matrix(z, 0, 0, z, -bx * z, -by * z)))
        self.placer(cr2, xfrm)
        capture, self.capture = self.capture, None
        try:
            self.peinture(cr2, part, el, sppr, style, w, h)
        finally:
            self.capture = capture
        png = io.BytesIO()
        surf.write_to_png(png)
        self.capture.append({"type": "image", "boite": (bx, by, bw, bh, 0), "donnees": png.getvalue()})

    def forme(self, cr, part, el, modele):
        chaine = self.chaine(el) if not modele else [el]
        sppr = [un(e, "spPr") for e in chaine]
        xfrm = next((un(s, "xfrm") for s in sppr if un(s, "xfrm") is not None), None)
        if xfrm is None:
            return
        m0 = cr.get_matrix()
        w, h = self.placer(cr, xfrm)
        style = un(el, "style")
        info = self.peinture(cr, part, el, sppr, style, w, h)
        self._forme = None
        if self.capture is not None:
            self.capturer(cr, m0, part, el, sppr, style, xfrm, w, h, info)

        corps = un(el, "txBody")
        if corps is None or nom(el) == "pic":
            return
        # le texte ne suit pas les miroirs de la forme
        if vrai(xfrm.get("flipH")) or vrai(xfrm.get("flipV")):
            cr.translate(w / 2, h / 2)
            cr.scale(-1 if vrai(xfrm.get("flipH")) else 1, -1 if vrai(xfrm.get("flipV")) else 1)
            cr.translate(-w / 2, -h / 2)
        txx = un(el, "txXfrm")  # SmartArt : le texte a son propre cadre
        if txx is not None:
            cr.set_matrix(m0)
            w, h = self.placer(cr, txx)
            self._forme = None
        corps_chaine = [un(e, "txBody") for e in chaine]
        ph = ph_de(el)
        if ph is not None:
            t = type_ph(ph)
            st = un(self.styles, "titleStyle" if t == "title" else "bodyStyle" if t == "body" else "otherStyle")
            communs = [st, self.defaut] if t in ("title", "body") else [self.defaut, st]
        else:
            communs = [self.defaut, un(self.styles, "otherStyle")]
        repli = {}
        fref = un(style, "fontRef")
        if fref is not None:
            c = self.coul(fref)
            if c:
                repli["couleur"] = c
            if fref.get("idx") in ("major", "minor"):
                repli["police"] = self.theme.majeure if fref.get("idx") == "major" else self.theme.mineure
        self.texte(cr, corps, [un(c, "bodyPr") for c in corps_chaine], [un(c, "lstStyle") for c in corps_chaine],
                   communs, repli, w, h)

    def cadre(self, cr, part, gf):
        xfrm = un(gf, "xfrm")
        gd = un(gf, "graphic", "graphicData")
        if xfrm is None or gd is None:
            return
        uri = gd.get("uri", "")
        if uri.endswith("/table"):
            w, h = self.placer(cr, xfrm)
            self.tableau(cr, un(gd, "tbl"), w, h)
        elif uri.endswith("/diagram"):
            self.smartart(cr, part, gd, xfrm)
        elif "chart" in uri:
            self.manques.add("graphiques")
        else:
            # objet OLE (Excel…) : on montre son aperçu s'il y en a un
            pic = next((e for e in gd.iter() if nom(e) == "pic"), None)
            if pic is None:
                self.manques.add("objets intégrés")
                return
            if un(pic, "spPr", "xfrm") is None:
                w, h = self.placer(cr, xfrm)
                bf = un(pic, "blipFill")
                surf = self.image(part, un(bf, "blip").get(R + "embed")) if un(bf, "blip") is not None else None
                if surf:
                    cr.rectangle(0, 0, w, h)
                    self.poser_image(cr, surf, w, h, bf)
            else:
                self.forme(cr, part, pic, True)

    def smartart(self, cr, part, gd, xfrm):
        ids = un(gd, "relIds")
        liens = self.pq.liens(part)
        dessin = None
        if ids is not None and ids.get(R + "dm") in liens:
            donnees = self.pq.xml(liens[ids.get(R + "dm")][1])
            ext = next((e for e in donnees.iter() if nom(e) == "dataModelExt"), None) if donnees is not None else None
            if ext is not None and ext.get("relId") in liens:
                dessin = liens[ext.get("relId")][1]
        if dessin is None:
            tous = [c for t, c in liens.values() if t == "diagramDrawing"]
            dessin = tous[0] if len(tous) == 1 else None
        racine = self.pq.xml(dessin)
        if racine is None:
            self.manques.add("certains SmartArt")
            return
        off = un(xfrm, "off")
        cr.translate(pt(off, "x"), pt(off, "y"))
        self.arbre(cr, dessin, un(racine, "spTree"), True)

    # ---- tableaux

    def tableau(self, cr, tbl, w, h):
        tp = un(tbl, "tblPr")
        sid = un(tp, "tableStyleId")
        style = None
        if sid is not None and self.tstyles is not None:
            style = next((s for s in fils(self.tstyles, "tblStyle") if s.get("styleId") == (sid.text or "").strip()), None)
        drap = {k: vrai(tp.get(k)) if tp is not None else False for k in ("firstRow", "firstCol", "lastRow", "lastCol", "bandRow", "bandCol")}
        cols = [pt(g, "w") for g in fils(un(tbl, "tblGrid"), "gridCol")]
        lignes = fils(tbl, "tr")
        if not cols or not lignes:
            return
        xs = [sum(cols[:i]) for i in range(len(cols) + 1)]
        nl, nc = len(lignes), len(cols)

        def parties(i, j):
            p = ["wholeTbl"]
            ib = i - 1 if drap["firstRow"] else i
            if drap["bandRow"] and not (drap["firstRow"] and i == 0) and not (drap["lastRow"] and i == nl - 1):
                p.append("band1H" if ib % 2 == 0 else "band2H")
            jb = j - 1 if drap["firstCol"] else j
            if drap["bandCol"]:
                p.append("band1V" if jb % 2 == 0 else "band2V")
            for k, ok in (("lastCol", j == nc - 1), ("firstCol", j == 0), ("lastRow", i == nl - 1), ("firstRow", i == 0)):
                if drap[k] and ok:
                    p.append(k)
            return [un(style, x) for x in p if un(style, x) is not None]

        def cellules():
            for i, tr in enumerate(lignes):
                j = 0
                for tc in fils(tr, "tc"):
                    if j >= nc:
                        break
                    yield i, j, tr, tc
                    j += 1

        def infos(i, j, tc):
            pp = parties(i, j)
            tcpr = un(tc, "tcPr")
            repli = {}
            for p in pp:
                tx = un(p, "tcTxStyle")
                if tx is None:
                    continue
                if tx.get("b"):
                    repli["b"] = "1" if tx.get("b") == "on" else "0"
                c = self.coul(tx) or self.coul(un(tx, "fontRef"))
                if c:
                    repli["couleur"] = c
            marges = (pt(tcpr, "marL", 91440), pt(tcpr, "marT", 45720), pt(tcpr, "marR", 91440), pt(tcpr, "marB", 45720))
            return pp, tcpr, repli, marges

        hs = [pt(tr, "h") for tr in lignes]
        for i, j, tr, tc in cellules():
            if vrai(tc.get("hMerge")) or vrai(tc.get("vMerge")) or entier(tc, "rowSpan", 1) > 1:
                continue
            pp, tcpr, repli, marges = infos(i, j, tc)
            larg = xs[min(j + entier(tc, "gridSpan", 1), nc)] - xs[j]
            if un(tc, "txBody") is not None:
                hs[i] = max(hs[i], self.texte(cr, un(tc, "txBody"), [], [], [self.defaut], repli, larg, hs[i],
                                              dessiner=False, marges=marges))
        ys = [sum(hs[:i]) for i in range(nl + 1)]

        for i, j, tr, tc in cellules():
            if vrai(tc.get("hMerge")) or vrai(tc.get("vMerge")):
                continue
            pp, tcpr, repli, marges = infos(i, j, tc)
            x0, x1 = xs[j], xs[min(j + entier(tc, "gridSpan", 1), nc)]
            y0, y1 = ys[i], ys[min(i + entier(tc, "rowSpan", 1), nl)]
            cw, ch = x1 - x0, y1 - y0
            cr.save()
            cr.translate(x0, y0)
            cr.rectangle(0, 0, cw, ch)
            f, cref = remplissage(tcpr), None
            if f is None:
                for p in reversed(pp):
                    ts = un(p, "tcStyle")
                    f = remplissage(un(ts, "fill"))
                    ref = un(ts, "fillRef")
                    if f is None and ref is not None:
                        cref = self.coul(ref)
                        if cref:
                            cr.set_source_rgba(*cref)
                            cr.fill_preserve()
                            break
                    if f is not None:
                        break
            if f is not None:
                self.peindre(cr, f, None, cw, ch)
            cr.new_path()
            self._forme = None
            if self.capture is not None:
                fond = self.coul_remplissage(f) if f is not None and nom(f) != "noFill" else cref
                self._forme = {"type": "forme", "boite": boite(cr.get_matrix(), cw, ch), "geom": "rect", "fond": fond,
                               "trait": ((.6, .6, .6, 1), .75 * math.hypot(cr.get_matrix().xx, cr.get_matrix().yx))}
                self.capture.append(self._forme)
            # bordures
            for cote, direct, (ax, ay, bx, by) in (("top" if i == 0 else "insideH", "lnT", (0, 0, cw, 0)),
                                                   ("bottom" if y1 >= ys[-1] else "insideH", "lnB", (0, ch, cw, ch)),
                                                   ("left" if j == 0 else "insideV", "lnL", (0, 0, 0, ch)),
                                                   ("right" if x1 >= xs[-1] else "insideV", "lnR", (cw, 0, cw, ch))):
                ln = un(tcpr, direct)
                if ln is None:
                    for p in reversed(pp):
                        b = un(p, "tcStyle", "tcBdr", cote)
                        if b is not None:
                            ln = un(b, "ln")
                            if ln is None and un(b, "lnRef") is not None:
                                c = self.coul(un(b, "lnRef"))
                                if c:
                                    cr.set_source_rgba(*c)
                                    cr.set_line_width(1)
                                    cr.move_to(ax, ay)
                                    cr.line_to(bx, by)
                                    cr.stroke()
                            break
                if ln is not None:
                    cr.move_to(ax, ay)
                    cr.line_to(bx, by)
                    self.trait(cr, ln, None)
                    cr.new_path()
            if un(tc, "txBody") is not None:
                self.texte(cr, un(tc, "txBody"), [], [], [self.defaut], repli, cw, ch, marges=marges,
                           ancre=tcpr.get("anchor", "t") if tcpr is not None else "t")
            self._forme = None
            cr.restore()

    # ---- textes

    def mise_en_page(self, cr):
        lay = PangoCairo.create_layout(cr)
        PangoCairo.context_set_resolution(lay.get_context(), 72)  # 1 point = 1 unité cairo
        lay.context_changed()
        return lay

    def texte(self, cr, corps, bodyprs, lsts, communs, repli, w, h, dessiner=True, marges=None, ancre=None):
        """dessine un txBody dans la boîte (0, 0, w, h) ; renvoie la hauteur utile (marges comprises)"""
        bodyprs = [b for b in [un(corps, "bodyPr")] + list(bodyprs) if b is not None]
        lsts = [x for x in [un(corps, "lstStyle")] + list(lsts) if x is not None]
        communs = [x for x in communs if x is not None]

        def b_attr(a, d):
            return next((b.get(a) for b in bodyprs if b.get(a) is not None), d)

        if marges is None:
            marges = tuple(int(b_attr(k, d)) / EMU for k, d in (("lIns", 91440), ("tIns", 45720), ("rIns", 91440), ("bIns", 45720)))
        l, t, r, b = marges
        ancre = ancre or b_attr("anchor", "t")
        coupe = b_attr("wrap", "square") != "none"
        vert = b_attr("vert", "horz")
        echelle, reduc = 1, 0
        for bp in bodyprs:
            na = un(bp, "normAutofit")
            if na is not None:
                echelle, reduc = entier(na, "fontScale", 100000) / 100000, entier(na, "lnSpcReduction") / 100000
                break
            if un(bp, "noAutofit") is not None or un(bp, "spAutoFit") is not None:
                break
        cr.save()
        if vert in ("vert", "eaVert", "wordArtVertRtl"):
            cr.translate(w, 0)
            cr.rotate(math.pi / 2)
            w, h = h, w
        elif vert == "vert270":
            cr.translate(0, h)
            cr.rotate(-math.pi / 2)
            w, h = h, w
        larg = max(w - l - r, 1)
        blocs, nums, premier = [], {}, True
        M = cr.get_matrix()
        kz = math.hypot(M.xx, M.yx)
        notes = [] if self.capture is not None and dessiner else None
        noir = self.schema("tx1") or (0, 0, 0)

        for p in fils(corps, "p"):
            ppr = un(p, "pPr")
            lvl = min(entier(ppr, "lvl"), 8)
            cle = f"lvl{lvl + 1}pPr"
            sf = [s for s in [ppr] + [un(x, cle) for x in lsts] if s is not None]
            sc = [s for s in [un(x, cle) for x in communs] if s is not None]
            src = sf + sc

            def pa(a, d=None):
                return next((s.get(a) for s in src if s.get(a) is not None), d)

            def pk(*noms):
                for s in src:
                    for c in s:
                        if nom(c) in noms:
                            return c
                return None

            rf = [s for s in (un(x, "defRPr") for x in sf) if s is not None]
            rc = [s for s in (un(x, "defRPr") for x in sc) if s is not None]

            def prop(rpr, a, d=None):
                for s in ([rpr] if rpr is not None else []) + rf:
                    if s.get(a) is not None:
                        return s.get(a)
                if a in repli:
                    return repli[a]
                return next((s.get(a) for s in rc if s.get(a) is not None), d)

            def couleur(rpr):
                for s in ([rpr] if rpr is not None else []) + rf:
                    f = remplissage(s)
                    if f is not None:
                        return None if nom(f) == "noFill" else self.coul_remplissage(f)
                if un(rpr, "hlinkClick") is not None:
                    return self.schema("hlink") + (1,)
                if "couleur" in repli:
                    return repli["couleur"]
                for s in rc:
                    f = remplissage(s)
                    if f is not None:
                        return None if nom(f) == "noFill" else self.coul_remplissage(f)
                return noir + (1,)

            def fonte(rpr):
                v = None
                for s in ([rpr] if rpr is not None else []) + rf:
                    lt = un(s, "latin")
                    if lt is not None and lt.get("typeface"):
                        v = lt.get("typeface")
                        break
                else:
                    v = repli.get("police") or next((un(s, "latin").get("typeface") for s in rc
                                                     if un(s, "latin") is not None and un(s, "latin").get("typeface")), None)
                if not v or v.startswith("+mn"):
                    return self.theme.mineure
                return self.theme.majeure if v.startswith("+mj") else v

            # les morceaux de texte
            morceaux = []
            for c in p:
                n = nom(c)
                if n == "r":
                    tx = un(c, "t")
                    morceaux.append(((tx.text or "") if tx is not None else "", un(c, "rPr")))
                elif n == "br":
                    morceaux.append(("\u2028", un(c, "rPr")))
                elif n == "fld":
                    tx = un(c, "t")
                    s = str(self.rang) if c.get("type") == "slidenum" else ((tx.text or "") if tx is not None else "")
                    morceaux.append((s, un(c, "rPr")))
            fin = un(p, "endParaRPr")
            taille_fin = int(prop(fin, "sz", 1800)) / 100 * echelle
            balises, premiere = [], None
            note = doc.Para(align={"ctr": "c", "r": "r", "just": "j", "dist": "j"}.get(pa("algn", "l"), "l"), niveau=lvl) if notes is not None else None
            for s, rpr in morceaux:
                sz = int(prop(rpr, "sz", 1800)) / 100 * echelle
                c = couleur(rpr)
                fam = fonte(rpr)
                if premiere is None and s.strip():
                    premiere = (sz, c, fam)
                cap = prop(rpr, "cap", "none")
                if cap in ("all", "small"):
                    s = s.upper()
                if not s:
                    continue
                at = [f"font_family={quoteattr(police(fam))}"]
                monte = int(prop(rpr, "baseline", 0))
                if monte:
                    at.append(f'rise="{int(sz * monte / 100000 * 1024)}"')
                    sz *= .7
                at.append(f'size="{max(1, int(sz * 1024))}"')
                if vrai(prop(rpr, "b", "0")):
                    at.append('weight="bold"')
                if vrai(prop(rpr, "i", "0")):
                    at.append('style="italic"')
                if prop(rpr, "u", "none") != "none" or un(rpr, "hlinkClick") is not None:
                    at.append('underline="single"')
                if prop(rpr, "strike", "noStrike") != "noStrike":
                    at.append('strikethrough="true"')
                if c:
                    at.append('foreground="#%02x%02x%02x"' % tuple(int(v * 255) for v in c[:3]))
                    if c[3] < 1:
                        at.append(f'fgalpha="{max(1, int(c[3] * 65535))}"')
                else:
                    at.append('fgalpha="1"')
                balises.append(f"<span {' '.join(at)}>{escape(s)}</span>")
                if note is not None:
                    note.runs.append(doc.Run(s.replace("\u2028", "\n"), gras=vrai(prop(rpr, "b", "0")), ital=vrai(prop(rpr, "i", "0")),
                                             soul=prop(rpr, "u", "none") != "none", barre=prop(rpr, "strike", "noStrike") != "noStrike",
                                             taille=round(sz * kz, 1), couleur=hexrgb(c), police=fam,
                                             pos=(1 if monte > 0 else -1) if monte else 0))
            taille = premiere[0] if premiere else taille_fin

            # puce
            bu = pk("buNone", "buChar", "buAutoNum", "buBlip")
            puce = None
            if bu is not None and nom(bu) == "buAutoNum" and premiere:
                genre = bu.get("type", "arabicPeriod")
                for k in [k for k in nums if k > lvl]:
                    del nums[k]
                if lvl in nums and nums[lvl][0] == genre:
                    nums[lvl] = (genre, nums[lvl][1] + 1)
                else:
                    nums[lvl] = (genre, entier(bu, "startAt", 1))
                puce = puce_num(nums[lvl][1], genre)
            else:
                if premiere:
                    nums.pop(lvl, None)
                if bu is not None and nom(bu) == "buChar" and premiere:
                    puce = bu.get("char", "•")
            if note is not None:
                if puce and premiere:
                    note.liste = "num" if bu is not None and nom(bu) == "buAutoNum" else "puce"
                notes.append(note)
            fpuce = None
            if puce:
                bf = pk("buFont", "buFontTx")
                fam = bf.get("typeface") if bf is not None and nom(bf) == "buFont" else premiere[2]
                if fam and ("Wingdings" in fam or fam == "Symbol"):
                    puce, fam = SYMBOLES.get(puce, "•"), "Sans"
                bc = pk("buClr", "buClrTx")
                cpuce = (self.coul(bc) if bc is not None and nom(bc) == "buClr" else None) or premiere[1] or (noir + (1,))
                bs = pk("buSzPct", "buSzPts", "buSzTx")
                tpuce = premiere[0]
                if bs is not None and nom(bs) == "buSzPct":
                    tpuce *= entier(bs, "val", 100000) / 100000
                elif bs is not None and nom(bs) == "buSzPts":
                    tpuce = entier(bs, "val", 1800) / 100 * echelle
                fpuce = self.mise_en_page(cr)
                fpuce.set_markup(f'<span font_family={quoteattr(police(fam or "Sans"))} size="{max(1, int(tpuce * 1024))}" '
                                 'foreground="#%02x%02x%02x">' % tuple(int(v * 255) for v in cpuce[:3]) + escape(puce) + "</span>", -1)

            marL, indent = entier_s(pa("marL", 0)) / EMU, entier_s(pa("indent", 0)) / EMU
            ecart = 0
            if fpuce:
                ecart = fpuce.get_extents()[1].width / Pango.SCALE
            if fpuce and indent < 0:
                xp, xt, ind = marL + indent, marL, 0
                if marL + indent + ecart > marL:  # retrait trop petit pour la puce
                    ind = ecart + taille * .25
            elif fpuce:
                xp, xt, ind = marL, marL, ecart + taille * .25
            elif indent < 0:
                xp, xt, ind = None, marL + indent, indent
            else:
                xp, xt, ind = None, marL, indent

            lay = self.mise_en_page(cr)
            fd = Pango.FontDescription.from_string(police(fonte(fin)))
            fd.set_size(max(1, int(taille_fin * Pango.SCALE)))
            lay.set_font_description(fd)
            lay.set_markup("".join(balises), -1)
            if coupe:
                lay.set_width(int(max(larg - xt, 1) * Pango.SCALE))
                lay.set_wrap(Pango.WrapMode.WORD_CHAR)
            lay.set_indent(int(ind * Pango.SCALE))
            algn = pa("algn", "l")
            lay.set_alignment({"ctr": Pango.Alignment.CENTER, "r": Pango.Alignment.RIGHT}.get(algn, Pango.Alignment.LEFT))
            if algn in ("just", "dist"):
                lay.set_justify(True)
            inter = pk("lnSpc")
            fac = 1
            if un(inter, "spcPct") is not None:
                fac = entier(un(inter, "spcPct"), "val", 100000) / 100000
            elif un(inter, "spcPts") is not None and taille:
                fac = entier(un(inter, "spcPts"), "val") / 100 / (taille * 1.2)
            fac = max(fac - reduc, .5)
            if fac != 1 and hasattr(lay, "set_line_spacing"):
                lay.set_line_spacing(fac)

            def espace(nomx):
                e = pk(nomx)
                if un(e, "spcPts") is not None:
                    return entier(un(e, "spcPts"), "val") / 100
                if un(e, "spcPct") is not None:
                    return entier(un(e, "spcPct"), "val") / 100000 * taille * 1.2
                return 0

            avant = 0 if premier else espace("spcBef") * echelle
            apres = espace("spcAft") * echelle
            premier = False
            logique = lay.get_extents()[1]
            dx = 0
            if not coupe:
                lw = logique.width / Pango.SCALE
                dx = {"ctr": (larg - xt - lw) / 2, "r": larg - xt - lw}.get(algn, 0)
            blocs.append((avant, lay, fpuce, xp, xt + dx, logique.height / Pango.SCALE, apres))

        total = sum(a + hh + ap for a, _, _, _, _, hh, ap in blocs)
        if notes and any(n.texte.strip() for n in notes):
            texte = {"paras": notes, "ancre": ancre, "marges": tuple(m * kz for m in (l, t, r, b)), "coupe": coupe}
            if self._forme is not None:
                self._forme.update(texte)
                self._forme = None
            else:
                x, y, ww, hh, rot = boite(M, w, h)
                self.capture.append(dict(texte, type="forme", boite=(x, y, ww, hh, rot), geom="rect", fond=None, trait=None))
        if dessiner:
            dispo = h - t - b
            y = t + {"ctr": (dispo - total) / 2, "b": dispo - total}.get(ancre, 0)
            for avant, lay, fpuce, xp, xt, hh, apres in blocs:
                y += avant
                cr.move_to(l + xt, y)
                PangoCairo.show_layout(cr, lay)
                if fpuce is not None:
                    cr.move_to(l + xp, y + (lay.get_baseline() - fpuce.get_baseline()) / Pango.SCALE)
                    PangoCairo.show_layout(cr, fpuce)
                y += hh + apres
        cr.restore()
        return total + t + b

    # ---- la diapo entière

    def fond(self, cr):
        for x, part in ((self.sld, self.part), (self.layout, self.layout_part), (self.master, self.master_part)):
            bg = un(x, "cSld", "bg")
            if bg is None:
                continue
            cr.rectangle(0, 0, self.W, self.H)
            pr, ref = un(bg, "bgPr"), un(bg, "bgRef")
            if pr is not None:
                self.peindre(cr, remplissage(pr), part, self.W, self.H)
            elif ref is not None:
                i = entier(ref, "idx")
                self.phclr = self.coul(ref)
                liste = self.theme.fonds_diapo if i >= 1001 else self.theme.fonds
                i = i - 1000 if i >= 1001 else i
                if i > 0 and liste:
                    self.peindre(cr, liste[min(i, len(liste)) - 1], self.master_part, self.W, self.H)
                elif self.phclr:
                    cr.set_source_rgba(*self.phclr)
                    cr.fill_preserve()
            cr.new_path()
            return

    def capturer_fond(self):
        """fond de la diapo pour PPTX → ODP : une couleur, ou une image s'il est plus riche"""
        for x in (self.sld, self.layout, self.master):
            bg = un(x, "cSld", "bg")
            if bg is None:
                continue
            f = remplissage(un(bg, "bgPr"))
            if f is not None and nom(f) == "solidFill":
                return {"couleur": self.coul(f)}
            surf = cairo.ImageSurface(cairo.FORMAT_RGB24, int(self.W * 1.5), int(self.H * 1.5))
            cr = cairo.Context(surf)
            cr.scale(1.5, 1.5)
            cr.set_source_rgb(1, 1, 1)
            cr.paint()
            self.fond(cr)
            png = io.BytesIO()
            surf.write_to_png(png)
            return {"image": png.getvalue()}
        return None

    def dessiner(self, cr):
        cr.set_source_rgb(1, 1, 1)
        cr.paint()
        if self.capture is not None:
            self.fond_capture = self.capturer_fond()
        self.fond(cr)
        cache = self.sld.get("showMasterSp", "1") == "0"
        if self.master is not None and not cache and (self.layout is None or self.layout.get("showMasterSp", "1") != "0"):
            self.arbre(cr, self.master_part, un(self.master, "cSld", "spTree"), True)
        if self.layout is not None and not cache:
            self.arbre(cr, self.layout_part, un(self.layout, "cSld", "spTree"), True)
        self.arbre(cr, self.part, un(self.sld, "cSld", "spTree"), False)


def entier_s(v):
    try:
        return int(v)
    except (TypeError, ValueError):
        return 0


def convertir(entree, sortie):
    """PPTX → PDF ; renvoie un avertissement ou None"""
    pq = Paquet(entree)
    pres_part = "ppt/presentation.xml"
    pres = pq.xml(pres_part)
    if pres is None:
        raise Erreur("Ce fichier PPTX est illisible ou abîmé.")
    liens = pq.liens(pres_part)
    diapos = [liens[s.get(R + "id")][1] for s in fils(un(pres, "sldIdLst"), "sldId") if s.get(R + "id") in liens]
    taille = un(pres, "sldSz")
    W, H = pt(taille, "cx", 9144000), pt(taille, "cy", 6858000)
    manques, images, n = set(), {}, 0
    surf = cairo.PDFSurface(sortie, W, H)
    try:
        for rang, part in enumerate(diapos, 1):
            sld = pq.xml(part)
            if sld is None or sld.get("show") == "0":  # diapo masquée : pas imprimée, comme PowerPoint
                continue
            cr = cairo.Context(surf)
            Diapo(pq, part, sld, pres, manques, rang, images).dessiner(cr)
            surf.show_page()
            n += 1
    finally:
        surf.finish()
    if not n:
        raise Erreur("Cette présentation n'a aucune diapo à imprimer.")
    if manques:
        return "PDF créé, mais sans : " + ", ".join(sorted(manques)) + "."
    return None


def lire_modele(entree):
    """PPTX → modèle éditable (diapos.py) : taille, puis pour chaque diapo son fond et ses éléments"""
    pq = Paquet(entree)
    pres = pq.xml("ppt/presentation.xml")
    if pres is None:
        raise Erreur("Ce fichier PPTX est illisible ou abîmé.")
    liens = pq.liens("ppt/presentation.xml")
    taille = un(pres, "sldSz")
    W, H = pt(taille, "cx", 9144000), pt(taille, "cy", 6858000)
    manques, images, diapos = set(), {}, []
    surf = cairo.ImageSurface(cairo.FORMAT_ARGB32, 4, 4)
    for rang, s in enumerate(fils(un(pres, "sldIdLst"), "sldId"), 1):
        if s.get(R + "id") not in liens:
            continue
        part = liens[s.get(R + "id")][1]
        sld = pq.xml(part)
        if sld is None:
            continue
        d = Diapo(pq, part, sld, pres, manques, rang, images)
        d.capture = []
        d.dessiner(cairo.Context(surf))
        diapos.append({"fond": d.fond_capture, "elems": d.capture, "masquee": sld.get("show") == "0"})
    if not diapos:
        raise Erreur("Cette présentation n'a aucune diapo.")
    return {"W": W, "H": H, "diapos": diapos, "manques": manques}
