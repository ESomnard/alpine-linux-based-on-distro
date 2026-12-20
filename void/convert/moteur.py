"""Plume Convert — quel outil pour quelle conversion, et la conversion elle-même.

Tout est fait ici, sans LibreOffice : documents (doc.py), tableurs (tableur.py), présentations
(diapos.py, pptx_pdf.py), PDF vers ODT (pdf_odt.py), images (GdkPixbuf). Seuls les sons et vidéos
passent par ffmpeg, et les PDF par poppler. Les très vieux formats Office (.doc, .xls, .ppt)
demandent LibreOffice s'il est installé.
"""
import os
import shutil
import subprocess
import tempfile

import pdf_odt
from pdf_odt import Erreur

TEXTE = ("odt", "docx", "doc", "rtf", "txt", "html", "htm")
TABLEUR = ("ods", "xlsx", "xls", "csv")
DIAPOS = ("odp", "pptx", "ppt")
IMAGE = ("png", "jpg", "jpeg", "bmp", "tif", "tiff", "gif", "webp", "avif", "svg", "ico")
AUDIO = ("mp3", "ogg", "opus", "flac", "wav", "m4a", "aac", "wma")
VIDEO = ("mp4", "mkv", "webm", "avi", "mov", "wmv", "flv", "mpg", "mpeg")

ANCIENS = ("doc", "xls", "ppt")  # formats binaires d'avant 2007 : LibreOffice seulement

# formats proposés, les plus utiles d'abord
CIBLES = [
    (("pdf",), ("odt", "docx", "rtf", "txt", "html", "png", "jpg")),
    (TEXTE, ("pdf", "odt", "docx", "rtf", "txt", "html", "png", "jpg")),
    (TABLEUR, ("pdf", "ods", "xlsx", "csv", "html", "odt", "docx", "png")),
    (DIAPOS, ("pdf", "pptx", "odp", "png", "jpg", "odt", "docx", "txt", "html")),
    (IMAGE, ("pdf", "png", "jpg", "tiff", "bmp", "odt", "docx")),
    (AUDIO, ("mp3", "ogg", "flac", "wav", "m4a")),
    (VIDEO, ("mp4", "mkv", "webm", "mp3")),
]
SYNONYMES = {"jpeg": "jpg", "tif": "tiff", "htm": "html"}


def extension(chemin):
    e = os.path.splitext(chemin)[1][1:].lower()
    return SYNONYMES.get(e, e)


def cibles(chemin):
    """formats possibles pour ce fichier ([] = fichier non pris en charge)"""
    e = extension(chemin)
    for sources, vers in CIBLES:
        if e in sources:
            return [c for c in vers if c != e]
    return []


def _lancer(cmd, quoi):
    try:
        return subprocess.run(cmd, stdin=subprocess.DEVNULL, capture_output=True, text=True, errors="replace", timeout=6 * 3600)
    except FileNotFoundError:
        raise Erreur(f"Il manque {quoi}.")
    except subprocess.TimeoutExpired:
        raise Erreur("La conversion est trop longue : abandon.")


def _outil(cmd, quoi, sortie):
    r = _lancer(cmd, quoi)
    if r.returncode or not os.path.exists(sortie):
        err = r.stderr.strip()
        if "password" in err.lower():
            raise Erreur("Ce fichier est protégé par un mot de passe.")
        raise Erreur("Échec : " + (err.splitlines()[-1] if err else os.path.basename(cmd[0])))


def _office(entree, sortie, vers, d):
    office = shutil.which("soffice") or shutil.which("libreoffice")
    if not office:
        moderne = {"doc": "DOCX", "xls": "XLSX", "ppt": "PPTX"}.get(extension(entree), "un format récent")
        raise Erreur(f"Ancien format Office : enregistre-le d'abord en {moderne} (ou installe LibreOffice avec la Logithèque).")
    filtre = {"txt": "txt:Text (encoded):UTF8", "csv": "csv:Text - txt - csv (StarCalc):44,34,76,1",
              "html": "html:XHTML Writer File:UTF8" if extension(entree) not in TABLEUR else "html",
              "docx": "docx:MS Word 2007 XML"}.get(vers, vers)
    lire = {"txt": ["--infilter=Text (encoded):UTF8"], "html": ["--infilter=HTML (StarWriter)"],
            "csv": ["--infilter=Text - txt - csv (StarCalc):44,34,76,1"]}.get(extension(entree), [])
    r_dir = os.path.join(d, "office")
    produit = os.path.join(r_dir, os.path.splitext(os.path.basename(entree))[0] + "." + vers)
    # profil à part : marche même si LibreOffice est déjà ouvert
    _outil([office, f"-env:UserInstallation=file://{d}/profil", "--headless", *lire, "--convert-to", filtre,
            "--outdir", r_dir, entree], "LibreOffice", produit)
    shutil.move(produit, sortie)


def _image(entree, sortie, vers):
    import gi
    gi.require_version("GdkPixbuf", "2.0")
    from gi.repository import GdkPixbuf, GLib
    try:
        pix = GdkPixbuf.Pixbuf.new_from_file(entree).apply_embedded_orientation()
        w, h = pix.get_width(), pix.get_height()
        if vers in ("jpg", "bmp", "pdf") and pix.get_has_alpha():
            # pas de transparence : fond blanc
            pix = pix.composite_color_simple(w, h, GdkPixbuf.InterpType.NEAREST, 255, 16, 0xFFFFFF, 0xFFFFFF)
        if vers == "pdf":
            import cairo
            ok, jpeg = pix.save_to_bufferv("jpeg", ["quality"], ["93"])
            if w > h:
                pw, ph = 841.89, 595.28
            else:
                pw, ph = 595.28, 841.89
            k = min((pw - 40) / w, (ph - 40) / h, 0.75)  # A4, au plus la taille réelle (96 points/pouce)
            with cairo.PDFSurface(sortie, pw, ph) as surf:
                cr = cairo.Context(surf)
                im = cairo.ImageSurface(cairo.FORMAT_RGB24, w, h)
                im.set_mime_data(cairo.MIME_TYPE_JPEG, bytes(jpeg))
                cr.translate((pw - w * k) / 2, (ph - h * k) / 2)
                cr.scale(k, k)
                cr.set_source_surface(im)
                cr.paint()
            return
        pix.savev(sortie, "jpeg" if vers == "jpg" else vers, *((["quality"], ["93"]) if vers == "jpg" else ([], [])))
    except GLib.Error as e:
        raise Erreur(f"Image illisible : {e.message}")


def _media(entree, sortie, vers):
    if not shutil.which("ffmpeg"):
        raise Erreur("Cette conversion a besoin de ffmpeg : installe-le avec la Logithèque.")
    opts = {"mp3": ["-vn", "-q:a", "2"], "ogg": ["-vn", "-c:a", "libvorbis", "-q:a", "6"], "flac": ["-vn"],
            "wav": ["-vn"], "m4a": ["-vn", "-c:a", "aac", "-b:a", "192k"],
            "mp4": ["-c:v", "libx264", "-crf", "21", "-pix_fmt", "yuv420p", "-c:a", "aac", "-movflags", "+faststart"],
            "mkv": ["-c:v", "libx264", "-crf", "21", "-c:a", "aac"],
            "webm": ["-c:v", "libvpx-vp9", "-crf", "32", "-b:v", "0", "-c:a", "libopus"]}[vers]
    _outil(["ffmpeg", "-nostdin", "-v", "error", "-y", "-i", "file:" + entree, *opts, "file:" + sortie], "ffmpeg", sortie)


def _pdf(entree, sortie, vers, d):
    if vers == "odt":
        return pdf_odt.convertir(entree, sortie)
    if vers in ("docx", "rtf"):
        import doc
        odt = os.path.join(d, "doc.odt")
        av = pdf_odt.convertir(entree, odt)
        doc.ecrire(doc.lire_odt(odt), sortie, vers)
        return av
    if vers == "txt":
        _outil(["pdftotext", "-enc", "UTF-8", entree, sortie], "poppler", sortie)
        with open(sortie, encoding="utf-8", errors="replace") as f:
            return None if f.read().strip() else "PDF scanné : il n'y a pas de texte à reprendre."
    if vers == "html":
        _outil(["pdftohtml", "-s", "-noframes", "-dataurls", "-q", entree, sortie], "poppler", sortie)
    return None


def _maison(entree, e, sortie, vers):
    """documents, tableurs et présentations, avec nos propres modules"""
    titre = os.path.splitext(os.path.basename(entree))[0]
    if e in TEXTE:
        import doc
        doc.ecrire(doc.lire(entree, e), sortie, vers, titre=titre)
        return None
    if e in TABLEUR:
        import tableur
        return tableur.convertir(entree, e, sortie, vers, titre)
    if e == "pptx" and vers == "pdf":
        import pptx_pdf  # rendu direct, le plus fidèle
        return pptx_pdf.convertir(entree, sortie)
    import diapos
    return diapos.convertir(entree, e, sortie, vers)


def _image_doc(entree, sortie, vers):
    import doc
    with open(entree, "rb") as f:
        im = doc.image(f.read())
    if im is None:
        raise Erreur("Image illisible.")
    doc.ecrire([doc.Para([doc.Run(image=im)], align="c")], sortie, vers)


def _pdf_images(entree, vers, d):
    """une image par page ; renvoie leurs chemins"""
    r = _lancer(["pdftoppm", "-r", "150", "-png" if vers == "png" else "-jpeg", entree, os.path.join(d, "page")], "poppler")
    pages = sorted(os.path.join(d, f) for f in os.listdir(d) if f.startswith("page-"))
    if r.returncode or not pages:
        raise Erreur("Ce fichier est protégé par un mot de passe." if "password" in r.stderr.lower()
                     else "Ce PDF est illisible ou abîmé.")
    return pages


def _libre(dossier, nom, ext):
    """réserve « nom.ext » ou « nom (1).ext »… : n'écrase jamais rien"""
    n = 0
    while True:
        c = os.path.join(dossier, f"{nom} ({n}).{ext}" if n else f"{nom}.{ext}")
        try:
            os.close(os.open(c, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o644))
            return c
        except FileExistsError:
            n += 1
        except OSError as e:
            raise Erreur(f"Impossible d'écrire dans {dossier} : {e.strerror}")


def convertir(entree, vers, dossier=None):
    """convertit et renvoie (liste des fichiers créés, avertissement ou None)"""
    entree = os.path.abspath(entree)
    vers = SYNONYMES.get(vers.lower().lstrip("."), vers.lower().lstrip("."))
    if not os.path.isfile(entree):
        raise Erreur(f"Fichier introuvable : {entree}")
    if vers not in cibles(entree):
        raise Erreur(f"Conversion impossible : {extension(entree) or 'sans extension'} vers {vers}.")
    dossier = os.path.abspath(dossier or os.path.dirname(entree))
    nom = os.path.splitext(os.path.basename(entree))[0]
    with tempfile.TemporaryDirectory(prefix="plume-convert-") as d:
        sortie, e, av = os.path.join(d, "sortie." + vers), extension(entree), None
        produits = [sortie]
        if e == "pdf" and vers in ("png", "jpg"):
            produits = _pdf_images(entree, vers, d)
        elif e == "pdf":
            av = _pdf(entree, sortie, vers, d)
        elif e in IMAGE and vers in ("odt", "docx"):
            _image_doc(entree, sortie, vers)
        elif e in IMAGE:
            _image(entree, sortie, vers)
        elif e in AUDIO + VIDEO:
            _media(entree, sortie, vers)
        elif e in ANCIENS:
            if vers in ("png", "jpg"):
                pdf = os.path.join(d, "inter.pdf")
                _office(entree, pdf, "pdf", d)
                produits = _pdf_images(pdf, vers, d)
            else:
                _office(entree, sortie, vers, d)
        elif vers in ("png", "jpg"):
            # une image par page : on passe par un PDF
            pdf = os.path.join(d, "inter.pdf")
            av = _maison(entree, e, pdf, "pdf")
            produits = _pdf_images(pdf, vers, d)
        else:
            try:
                av = _maison(entree, e, sortie, vers)
            except (KeyError, IndexError, ValueError, AttributeError, TypeError, UnicodeError) as err:
                raise Erreur(f"Fichier illisible ou d'un genre inattendu ({type(err).__name__}).")
        crees = []
        for i, p in enumerate(produits, 1):
            c = _libre(dossier, f"{nom} - page {i:0{len(str(len(produits)))}d}" if len(produits) > 1 else nom, vers)
            try:
                shutil.copyfile(p, c)
            except OSError as err:
                os.unlink(c)
                raise Erreur(f"Écriture impossible : {err.strerror}")
            crees.append(c)
    return crees, av
