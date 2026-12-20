"""
Plume Convert — tableurs sans LibreOffice : XLSX, ODS, CSV (et HTML, PDF, ODT, DOCX en sortie).

On lit les valeurs des cellules (nombres, textes, dates, booléens ; pour les formules, le dernier
résultat calculé) et le gras, puis on les réécrit. Les formules, graphiques, couleurs et fusions
de cellules ne sont pas reprises.
"""
import csv
import datetime
import io
import re
import zipfile
import xml.etree.ElementTree as ET
from dataclasses import dataclass, field
from xml.sax.saxutils import escape, quoteattr

import doc
from doc import StylesODF, at, decoder, nom, q
from pdf_odt import Erreur

EPOQUE = datetime.datetime(1899, 12, 30)


@dataclass
class Case:
    valeur: object  # float, str, bool ou datetime
    texte: str  # tel qu'affiché
    gras: bool = False


@dataclass
class Feuille:
    nom: str
    cases: dict = field(default_factory=dict)  # (ligne, colonne) → Case

    def taille(self):
        if not self.cases:
            return 0, 0
        return max(l for l, c in self.cases) + 1, max(c for l, c in self.cases) + 1


def nombre_texte(v):
    """nombre → texte à la française"""
    if isinstance(v, bool):
        return "VRAI" if v else "FAUX"
    if isinstance(v, float) and v.is_integer() and abs(v) < 1e15:
        v = int(v)
    t = f"{v:.10g}" if isinstance(v, float) else str(v)
    return t.replace(".", ",")


def date_texte(d):
    if d.hour or d.minute or d.second:
        return d.strftime("%d/%m/%Y %H:%M")
    return d.strftime("%d/%m/%Y")


def colonne(n):
    s = ""
    n += 1
    while n:
        n, r = divmod(n - 1, 26)
        s = chr(65 + r) + s
    return s


def ref(r):
    """« B12 » → (11, 1)"""
    m = re.match(r"([A-Z]+)(\d+)", r or "")
    if not m:
        return None
    c = 0
    for ch in m.group(1):
        c = c * 26 + ord(ch) - 64
    return int(m.group(2)) - 1, c - 1


# ------------------------------------------------------------------ lecture

def lire_csv(chemin):
    with open(chemin, "rb") as f:
        t = decoder(f.read())
    echantillon = t[:20000]
    try:
        sep = csv.Sniffer().sniff(echantillon, delimiters=",;\t|").delimiter
    except csv.Error:
        sep = max(",;\t|", key=echantillon.count)
    f = Feuille("Feuille1")
    for i, ligne in enumerate(csv.reader(io.StringIO(t), delimiter=sep)):
        for j, v in enumerate(ligne):
            if v == "":
                continue
            s = v.strip()
            num = None
            if re.fullmatch(r"-?\d+(\.\d+)?", s) or (sep != "," and re.fullmatch(r"-?\d+(,\d+)?", s)):
                if not (len(s) > 1 and s.lstrip("-").startswith("0") and not s.lstrip("-").startswith(("0.", "0,"))):  # garde « 0612… »
                    num = float(s.replace(",", "."))
            f.cases[(i, j)] = Case(num, v) if num is not None else Case(v, v)
    return [f]


def lire_xlsx(chemin):
    try:
        z = zipfile.ZipFile(chemin)
        wb = ET.fromstring(z.read("xl/workbook.xml"))
    except (zipfile.BadZipFile, KeyError, ET.ParseError, OSError):
        raise Erreur("Ce fichier XLSX est illisible ou abîmé (ou protégé par un mot de passe).")
    rels = doc.lire_rels(z, "xl/workbook.xml")

    def xml(p):
        try:
            return ET.fromstring(z.read(p))
        except (KeyError, ET.ParseError):
            return None

    partages = []
    sst = xml("xl/sharedStrings.xml")
    for si in (sst if sst is not None else []):
        # texte simple (t) ou riche (r/t) ; les indications phonétiques (rPh) sont ignorées
        partages.append("".join((e.text or "") if nom(e) == "t" else "".join(t.text or "" for t in e if nom(t) == "t")
                                for e in si if nom(e) in ("t", "r")))
    # formats : dates et gras
    dates, gras, pourcent = set(), set(), set()
    st = xml("xl/styles.xml")
    if st is not None:
        perso = {}
        for nf in (e for e in st.iter() if nom(e) == "numFmt"):
            perso[nf.get("numFmtId")] = nf.get("formatCode", "")
        polices = [any(nom(c) == "b" and c.get("val", "1") not in ("0", "false") for c in f)
                   for f in next((e for e in st.iter() if nom(e) == "fonts"), [])]
        xfs = next((e for e in st.iter() if nom(e) == "cellXfs"), [])
        for i, xf in enumerate(xfs):
            fid = xf.get("numFmtId", "0")
            code = re.sub(r'"[^"]*"|\[[^\]]*\]|\\.', "", perso.get(fid, "")).lower()
            if fid.isdigit() and (14 <= int(fid) <= 22 or 45 <= int(fid) <= 47) or (code and re.search(r"[dmyh]", code) and not re.search(r"[#0]", code)):
                dates.add(i)
            if fid in ("9", "10") or "%" in code:
                pourcent.add(i)
            fo = int(xf.get("fontId", "0") or 0)
            if fo < len(polices) and polices[fo]:
                gras.add(i)
    feuilles = []
    for s in (e for e in wb.iter() if nom(e) == "sheet"):
        rid = s.get("{%s}id" % doc.R)
        if rid not in rels:
            continue
        x = xml(rels[rid][0])
        if x is None:
            continue
        f = Feuille(s.get("name", f"Feuille{len(feuilles) + 1}"))
        for c in x.iter():
            if nom(c) != "c":
                continue
            pos = ref(c.get("r"))
            if pos is None:
                continue
            t, si = c.get("t", "n"), int(c.get("s", "0") or 0)
            v = next((e.text for e in c if nom(e) == "v"), None)
            if t == "inlineStr":
                txt = "".join(e.text or "" for e in c.iter() if nom(e) == "t")
                f.cases[pos] = Case(txt, txt, si in gras)
                continue
            if v is None:
                continue
            if t == "s":
                txt = partages[int(v)] if v.isdigit() and int(v) < len(partages) else ""
                case = Case(txt, txt)
            elif t in ("str", "e"):
                case = Case(v, v)
            elif t == "b":
                case = Case(v == "1", "VRAI" if v == "1" else "FAUX")
            else:
                try:
                    n = float(v)
                except ValueError:
                    continue
                if si in dates and 0 <= n < 2958466:
                    d = EPOQUE + datetime.timedelta(days=n)
                    case = Case(d, date_texte(d))
                elif si in pourcent:
                    case = Case(n, nombre_texte(round(n * 100, 8)) + " %")
                else:
                    case = Case(n, nombre_texte(n))
            case.gras = si in gras
            f.cases[pos] = case
        feuilles.append(f)
    return feuilles


def lire_ods(chemin):
    try:
        z = zipfile.ZipFile(chemin)
        contenu = ET.fromstring(z.read("content.xml"))
    except (zipfile.BadZipFile, KeyError, ET.ParseError, OSError):
        raise Erreur("Ce fichier ODS est illisible ou abîmé (ou protégé par un mot de passe).")
    try:
        sx = ET.fromstring(z.read("styles.xml"))
    except (KeyError, ET.ParseError):
        sx = None
    S = StylesODF(sx, contenu)
    feuilles = []
    for t in contenu.iter(q("table:table")):
        f = Feuille(at(t, "table:name", f"Feuille{len(feuilles) + 1}"))
        styles_col = []
        i = 0

        def lignes(e):
            for c in e:
                if c.tag == q("table:table-row"):
                    yield c
                elif c.tag in (q("table:table-header-rows"), q("table:table-rows"), q("table:table-row-group")):
                    yield from lignes(c)

        for c in t.iter(q("table:table-column")):
            styles_col += [at(c, "table:default-cell-style-name")] * min(int(at(c, "table:number-columns-repeated", "1")), 1024)
        for tr in lignes(t):
            rep_l = int(at(tr, "table:number-rows-repeated", "1") or 1)
            vals, j = [], 0
            for tc in tr:
                if tc.tag not in (q("table:table-cell"), q("table:covered-table-cell")):
                    continue
                rep = int(at(tc, "table:number-columns-repeated", "1") or 1)
                typ = at(tc, "office:value-type")
                txt = "\n".join("".join(p.itertext()) for p in tc if p.tag == q("text:p"))
                if typ is None and not txt:
                    j += rep
                    continue
                if typ in ("float", "percentage", "currency"):
                    try:
                        val = float(at(tc, "office:value", "0"))
                    except ValueError:
                        val = txt
                elif typ == "date":
                    try:
                        val = datetime.datetime.fromisoformat(at(tc, "office:date-value", "")[:19])
                    except ValueError:
                        val = txt
                elif typ == "boolean":
                    val = at(tc, "office:boolean-value") == "true"
                else:
                    val = txt
                style = at(tc, "table:style-name") or (styles_col[j] if j < len(styles_col) else None)
                g = S.texte("table-cell", style, {}).get("gras", False) if style else False
                for k in range(min(rep, 1024)):
                    vals.append((j + k, Case(val, txt or (nombre_texte(val) if isinstance(val, (int, float)) else str(val)), g)))
                j += rep
            if vals:
                for r in range(min(rep_l, 1024)):
                    for jj, case in vals:
                        f.cases[(i + r, jj)] = case
            i += rep_l
        feuilles.append(f)
    return feuilles


LECTEURS = {"csv": lire_csv, "xlsx": lire_xlsx, "ods": lire_ods}


# ------------------------------------------------------------------ écriture

def ecrire_csv(feuilles, sortie):
    f = feuilles[0] if feuilles else Feuille("Feuille1")
    nl, nc = f.taille()
    with open(sortie, "w", encoding="utf-8", newline="") as fic:
        w = csv.writer(fic)
        for i in range(nl):
            ligne = []
            for j in range(nc):
                c = f.cases.get((i, j))
                if c is None:
                    ligne.append("")
                elif isinstance(c.valeur, float) and not isinstance(c.valeur, bool):
                    ligne.append(f"{int(c.valeur)}" if c.valeur.is_integer() else f"{c.valeur:.15g}")
                else:
                    ligne.append(c.texte)
            w.writerow(ligne)
    return "Seule la première feuille est reprise (le CSV n'a qu'une feuille)." if len(feuilles) > 1 else None


def largeurs(f):
    nl, nc = f.taille()
    res = [8] * nc
    for (i, j), c in f.cases.items():
        res[j] = max(res[j], min(len(max(c.texte.split("\n") or [""], key=len)) + 2, 60))
    return res


def ecrire_xlsx(feuilles, sortie):
    feuilles = feuilles or [Feuille("Feuille1")]
    noms = []
    with zipfile.ZipFile(sortie, "w", zipfile.ZIP_DEFLATED) as z:
        for k, f in enumerate(feuilles, 1):
            nl, nc = f.taille()
            lignes = []
            par_ligne = {}
            for (i, j), c in f.cases.items():
                par_ligne.setdefault(i, []).append((j, c))
            for i in sorted(par_ligne):
                cases = []
                for j, c in sorted(par_ligne[i]):
                    r = f"{colonne(j)}{i + 1}"
                    v = c.valeur
                    if isinstance(v, bool):
                        cases.append(f'<c r="{r}" t="b"{" s=" + chr(34) + "1" + chr(34) if c.gras else ""}><v>{int(v)}</v></c>')
                    elif isinstance(v, (int, float)):
                        cases.append(f'<c r="{r}"{" s=" + chr(34) + "1" + chr(34) if c.gras else ""}><v>{v!r}</v></c>')
                    elif isinstance(v, datetime.datetime):
                        serie = (v - EPOQUE).total_seconds() / 86400
                        cases.append(f'<c r="{r}" s="{3 if c.gras else 2}"><v>{serie!r}</v></c>')
                    else:
                        t = escape(re.sub(r"[\x00-\x08\x0b\x0c\x0e-\x1f]", "", str(c.texte)))
                        cases.append(f'<c r="{r}" t="inlineStr"{" s=" + chr(34) + "1" + chr(34) if c.gras else ""}><is><t xml:space="preserve">{t}</t></is></c>')
                lignes.append(f'<row r="{i + 1}">{"".join(cases)}</row>')
            cols = "".join(f'<col min="{j + 1}" max="{j + 1}" width="{w}" customWidth="1"/>' for j, w in enumerate(largeurs(f)))
            z.writestr(f"xl/worksheets/sheet{k}.xml",
                       '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n<worksheet xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main">'
                       f'{"<cols>" + cols + "</cols>" if cols else ""}<sheetData>{"".join(lignes)}</sheetData></worksheet>')
            n = re.sub(r"[\[\]:*?/\\]", "_", f.nom)[:31] or f"Feuille{k}"
            while n in noms:
                n = n[:28] + f"_{k}"
            noms.append(n)
        T = "http://schemas.openxmlformats.org/officeDocument/2006/relationships/"
        z.writestr("[Content_Types].xml",
                   '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">'
                   '<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Default Extension="xml" ContentType="application/xml"/>'
                   '<Override PartName="/xl/workbook.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml"/>'
                   '<Override PartName="/xl/styles.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.styles+xml"/>'
                   + "".join(f'<Override PartName="/xl/worksheets/sheet{k}.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml"/>'
                             for k in range(1, len(feuilles) + 1)) + "</Types>")
        z.writestr("_rels/.rels", '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
                   f'<Relationship Id="rId1" Type="{T}officeDocument" Target="xl/workbook.xml"/></Relationships>')
        z.writestr("xl/workbook.xml", '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n<workbook xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main" '
                   'xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships"><sheets>'
                   + "".join(f'<sheet name={quoteattr(n)} sheetId="{k}" r:id="rId{k}"/>' for k, n in enumerate(noms, 1)) + "</sheets></workbook>")
        z.writestr("xl/_rels/workbook.xml.rels", '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
                   + "".join(f'<Relationship Id="rId{k}" Type="{T}worksheet" Target="worksheets/sheet{k}.xml"/>' for k in range(1, len(feuilles) + 1))
                   + f'<Relationship Id="rId{len(feuilles) + 1}" Type="{T}styles" Target="styles.xml"/></Relationships>')
        z.writestr("xl/styles.xml", '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n<styleSheet xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main">'
                   '<fonts count="2"><font><sz val="11"/><name val="Calibri"/></font><font><b/><sz val="11"/><name val="Calibri"/></font></fonts>'
                   '<fills count="2"><fill><patternFill patternType="none"/></fill><fill><patternFill patternType="gray125"/></fill></fills>'
                   '<borders count="1"><border><left/><right/><top/><bottom/><diagonal/></border></borders>'
                   '<cellStyleXfs count="1"><xf numFmtId="0" fontId="0" fillId="0" borderId="0"/></cellStyleXfs>'
                   '<cellXfs count="4"><xf numFmtId="0" fontId="0" fillId="0" borderId="0" xfId="0"/>'
                   '<xf numFmtId="0" fontId="1" fillId="0" borderId="0" xfId="0" applyFont="1"/>'
                   '<xf numFmtId="14" fontId="0" fillId="0" borderId="0" xfId="0" applyNumberFormat="1"/>'
                   '<xf numFmtId="14" fontId="1" fillId="0" borderId="0" xfId="0" applyNumberFormat="1" applyFont="1"/></cellXfs>'
                   '<cellStyles count="1"><cellStyle name="Normal" xfId="0" builtinId="0"/></cellStyles></styleSheet>')


def ecrire_ods(feuilles, sortie):
    feuilles = feuilles or [Feuille("Feuille1")]
    tables, styles_col = [], []
    for f in feuilles:
        nl, nc = f.taille()
        cols = []
        for j, w in enumerate(largeurs(f)):
            nomc = f"co{len(styles_col) + 1}"
            styles_col.append(f'<style:style style:name="{nomc}" style:family="table-column"><style:table-column-properties style:column-width="{w * 0.19:.2f}cm"/></style:style>')
            cols.append(f'<table:table-column table:style-name="{nomc}"/>')
        lignes = []
        vide = 0
        for i in range(nl):
            cases = []
            for j in range(nc):
                c = f.cases.get((i, j))
                if c is None:
                    cases.append("<table:table-cell/>")
                    continue
                st = ' table:style-name="ceg"' if c.gras else ""
                v = c.valeur
                texte = "".join(f"<text:p>{escape(l)}</text:p>" for l in str(c.texte).split("\n"))
                if isinstance(v, bool):
                    cases.append(f'<table:table-cell{st} office:value-type="boolean" office:boolean-value="{str(v).lower()}">{texte}</table:table-cell>')
                elif isinstance(v, (int, float)):
                    cases.append(f'<table:table-cell{st} office:value-type="float" office:value="{v!r}">{texte}</table:table-cell>')
                elif isinstance(v, datetime.datetime):
                    cases.append(f'<table:table-cell table:style-name="{"cedg" if c.gras else "ced"}" office:value-type="date" office:date-value="{v.isoformat()}">{texte}</table:table-cell>')
                else:
                    cases.append(f'<table:table-cell{st} office:value-type="string">{texte}</table:table-cell>')
            lignes.append(f"<table:table-row>{''.join(cases)}</table:table-row>")
        tables.append(f'<table:table table:name={quoteattr(f.nom)}>{"".join(cols)}{"".join(lignes) or "<table:table-row><table:table-cell/></table:table-row>"}</table:table>')
    ns = ('xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0" xmlns:style="urn:oasis:names:tc:opendocument:xmlns:style:1.0" '
          'xmlns:text="urn:oasis:names:tc:opendocument:xmlns:text:1.0" xmlns:table="urn:oasis:names:tc:opendocument:xmlns:table:1.0" '
          'xmlns:number="urn:oasis:names:tc:opendocument:xmlns:datastyle:1.0" '
          'xmlns:fo="urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0" office:version="1.3"')
    contenu = (f'<?xml version="1.0" encoding="UTF-8"?>\n<office:document-content {ns}><office:automatic-styles>'
               '<number:date-style style:name="N1"><number:day number:style="long"/><number:text>/</number:text><number:month number:style="long"/>'
               '<number:text>/</number:text><number:year number:style="long"/></number:date-style>'
               '<style:style style:name="ceg" style:family="table-cell"><style:text-properties fo:font-weight="bold"/></style:style>'
               '<style:style style:name="ced" style:family="table-cell" style:data-style-name="N1"/>'
               '<style:style style:name="cedg" style:family="table-cell" style:data-style-name="N1"><style:text-properties fo:font-weight="bold"/></style:style>'
               f'{"".join(styles_col)}</office:automatic-styles><office:body><office:spreadsheet>{"".join(tables)}</office:spreadsheet></office:body></office:document-content>')
    with zipfile.ZipFile(sortie, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr(zipfile.ZipInfo("mimetype"), "application/vnd.oasis.opendocument.spreadsheet", zipfile.ZIP_STORED)
        z.writestr("META-INF/manifest.xml", '<?xml version="1.0" encoding="UTF-8"?>\n<manifest:manifest xmlns:manifest="urn:oasis:names:tc:opendocument:xmlns:manifest:1.0" manifest:version="1.3">'
                   '<manifest:file-entry manifest:full-path="/" manifest:media-type="application/vnd.oasis.opendocument.spreadsheet"/>'
                   '<manifest:file-entry manifest:full-path="content.xml" manifest:media-type="text/xml"/></manifest:manifest>')
        z.writestr("content.xml", contenu)


def en_document(feuilles):
    """feuilles → blocs de document : un titre et un tableau par feuille"""
    blocs = []
    for k, f in enumerate(feuilles):
        nl, nc = f.taille()
        if len(feuilles) > 1:
            blocs.append(doc.Para([doc.Run(f.nom)], titre=2, saut=k > 0))
        t = doc.Tableau()
        for i in range(nl):
            ligne = []
            for j in range(nc):
                c = f.cases.get((i, j))
                if c is None:
                    ligne.append(doc.Cellule([]))
                else:
                    al = "r" if isinstance(c.valeur, (int, float, datetime.datetime)) and not isinstance(c.valeur, bool) else "l"
                    ligne.append(doc.Cellule([doc.Para([doc.Run(c.texte, gras=c.gras)], align=al)]))
            t.lignes.append(ligne)
        if t.lignes:
            blocs.append(t)
    return blocs


ECRIVAINS = {"csv": ecrire_csv, "xlsx": ecrire_xlsx, "ods": ecrire_ods}


def convertir(entree, ext, sortie, vers, titre="Tableur"):
    """renvoie un avertissement ou None"""
    feuilles = LECTEURS[ext](entree)
    if vers in ECRIVAINS:
        return ECRIVAINS[vers](feuilles, sortie)
    blocs = en_document(feuilles)
    paysage = any(f.taille()[1] > 6 for f in feuilles)
    if vers == "pdf":
        doc.ecrire_pdf(blocs, sortie, paysage, taille=9)
    else:
        doc.ecrire(blocs, sortie, vers, titre=titre, paysage=paysage)
    return None
