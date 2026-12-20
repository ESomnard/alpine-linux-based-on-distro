"""Plume Convert — texte en audio (MP3 ou WAV) avec Piper, sans Internet.

Piper (piper-tts, GPL-3.0) n'est pas dans les paquets Void : la première fois, on l'installe
avec pip dans ~/.local/share/plume-convert/venv, et chaque voix est téléchargée une fois dans
~/.local/share/plume-convert/voix. Ensuite, tout marche hors ligne.
La synthèse tourne dans ce venv (parole_moteur.py) ; l'appli GTK reste sur le Python du système.

Voix choisies pour leur licence, qui permet aussi un usage commercial :
  - fr_FR-siwis-medium : CC-BY 4.0 (citer « SIWIS French Speech Synthesis Database »)
  - fr_FR-upmc-medium (pierre, jessica) : CC-BY-SA 4.0 (citer « UPMC, MaryTTS »)
  - fr_FR-gilles-low : CC0 (domaine public)
"""
import json
import os
import re
import shutil
import subprocess
import tempfile

import moteur
from pdf_odt import Erreur

ICI = os.path.dirname(os.path.abspath(__file__))
DONNEES = os.path.join(os.environ.get("XDG_DATA_HOME") or os.path.expanduser("~/.local/share"), "plume-convert")
VENV = os.path.join(DONNEES, "venv")
DOSSIER_VOIX = os.path.join(DONNEES, "voix")
PAQUETS = ["piper-tts", "lameenc"]

# (nom affiché, modèle, locuteur)
VOIX = [
    ("Pierre — homme", "fr_FR-upmc-medium", "pierre"),
    ("Siwis — femme", "fr_FR-siwis-medium", None),
    ("Jessica — femme", "fr_FR-upmc-medium", "jessica"),
    ("Gilles — homme (qualité réduite)", "fr_FR-gilles-low", None),
]
CREDITS = {
    "fr_FR-siwis-medium": "SIWIS French Speech Synthesis Database (CC-BY 4.0)",
    "fr_FR-upmc-medium": "UPMC Pierre et Jessica, MaryTTS (CC-BY-SA 4.0)",
    "fr_FR-gilles-low": "Gilles, French Single Speaker Speech Dataset (CC0)",
}
LISIBLES = ("txt", "md")  # lus tels quels ; les autres documents passent par moteur.convertir(…, "txt")
CYRILLIQUE = re.compile(r"[\u0400-\u04FF]")


def repliques(texte, sans_cyrillique=False):
    """une réplique par ligne non vide ; option : garder ce qui est avant la traduction en cyrillique"""
    res = []
    for l in texte.splitlines():
        if sans_cyrillique:
            l = CYRILLIQUE.split(l, maxsplit=1)[0]
        l = l.strip()
        if l:
            res.append(l)
    return res


def peut_lire(chemin):
    e = moteur.extension(chemin)
    return e in LISIBLES or "txt" in moteur.cibles(chemin)


def texte_de(chemin):
    """le texte d'un fichier : TXT directement, PDF / ODT / DOCX / RTF / HTML… via le moteur"""
    if moteur.extension(chemin) in LISIBLES:
        with open(chemin, encoding="utf-8", errors="replace") as f:
            return f.read()
    if not peut_lire(chemin):
        raise Erreur("On ne peut pas lire le texte de ce fichier.")
    with tempfile.TemporaryDirectory(prefix="plume-convert-") as d:
        crees, _ = moteur.convertir(chemin, "txt", d)
        with open(crees[0], encoding="utf-8", errors="replace") as f:
            return f.read()


def _python():
    return os.path.join(VENV, "bin", "python3")


def pret():
    """Piper est-il installé ?"""
    if not os.path.exists(_python()):
        return False
    r = subprocess.run([_python(), "-c", "import piper_tts, lameenc"], capture_output=True)
    return r.returncode == 0


def installer(progres=lambda t: None):
    """installe Piper (une seule fois, ~100 Mo avec onnxruntime)"""
    progres("Installation de Piper (une seule fois)…")
    os.makedirs(DONNEES, exist_ok=True)
    if not os.path.exists(_python()):
        r = subprocess.run(["python3", "-m", "venv", VENV], capture_output=True, text=True)
        if r.returncode:
            shutil.rmtree(VENV, ignore_errors=True)
            raise Erreur("Impossible de préparer Piper : " + (r.stderr.strip().splitlines() or ["python3 -m venv"])[-1])
    r = subprocess.run([_python(), "-m", "pip", "install", "-q", "--disable-pip-version-check", *PAQUETS],
                       capture_output=True, text=True)
    if r.returncode:
        raise Erreur("Impossible d'installer Piper (connexion Internet ?) : "
                     + (r.stderr.strip().splitlines() or ["pip"])[-1])


def creer(lignes, voix, sortie, vitesse=1.0, pause=0.6, progres=lambda t: None):
    """crée l'audio. voix : 1 ou 2 index de VOIX (2 = dialogue, une ligne sur deux).
    vitesse : 1 = normal, 1.2 = plus rapide. sortie : .mp3 ou .wav"""
    if not lignes:
        raise Erreur("Aucun texte à lire.")
    if not pret():
        installer(progres)
    demande = {
        "lignes": lignes,
        "voix": [[VOIX[i][1], VOIX[i][2]] for i in voix],
        "vitesse": vitesse,
        "pause": pause,
        "sortie": sortie,
        "dossier_voix": DOSSIER_VOIX,
    }
    p = subprocess.Popen([_python(), os.path.join(ICI, "parole_moteur.py")], stdin=subprocess.PIPE,
                         stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    p.stdin.write(json.dumps(demande))
    p.stdin.close()
    for l in p.stdout:
        m = l.split()
        if m[:1] == ["voix"]:
            progres(f"Téléchargement de la voix {m[1]} (une seule fois)…")
        elif m[:1] == ["ligne"]:
            progres(f"Ligne {m[1]} sur {m[2]}…")
    err = p.stderr.read()
    if p.wait():
        derniere = (err.strip().splitlines() or ["erreur inconnue"])[-1]
        raise Erreur("La synthèse a échoué : " + derniere)
    return sortie


def credits(voix):
    """mention à ajouter si on publie l'audio (licences CC-BY)"""
    return " · ".join(dict.fromkeys(CREDITS[VOIX[i][1]] for i in voix))
