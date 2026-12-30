#!/usr/bin/env python3
"""Messages des clés USB et des disques (udiskie) en français : udiskie n'a pas cette langue.
    udiskie-fr.py DOSSIER     écrit DOSSIER/fr/LC_MESSAGES/udiskie.mo, lu par /usr/lib/plume/cles-usb
Rangé à part, et pas dans /usr/share/locale : si udiskie apprend le français un jour, les deux paquets
ne se disputeront pas le même fichier.
"""
import os
import struct
import sys

FR = {
    "Device mounted": "Disque prêt",
    "{0.ui_label} mounted on {0.mount_paths[0]}": "Ouvert dans {0.mount_paths[0]}",
    "Browse directory": "Ouvrir",
    "Open terminal": "Terminal",
    "Device unmounted": "Tu peux le débrancher",
    "{0.ui_label} unmounted": "{0.ui_label} est éjecté.",
    "Device locked": "Disque verrouillé",
    "{0.device_presentation} locked": "{0.device_presentation} est verrouillé.",
    "Device unlocked": "Disque déverrouillé",
    "{0.device_presentation} unlocked": "{0.device_presentation} est déverrouillé.",
    "Device added": "Disque branché",
    "device appeared on {0.device_presentation}": "Détecté : {0.device_presentation}",
    "Device removed": "Disque débranché",
    "device disappeared on {0.device_presentation}": "Retiré : {0.device_presentation}",
    "Job failed": "Problème avec un disque",
    "failed to {0} {1}:\n{2}": "{1} ({0}) :\n{2}",
    "failed to {0} device {1}.": "{1} ({0})",
    "Retry": "Réessayer",
    # disque chiffré
    "Enter password for {0.ui_label_dialog}: ": "Mot de passe de {0.ui_label_dialog} : ",
    "Show password": "Montrer le mot de passe",
    "Cache password": "Le retenir jusqu'à la fin de la session",
    "Store password in memory until udiskie is closed.": "Gardé en mémoire seulement, jamais enregistré.",
    "Open keyfile…": "Fichier de clé…",
    "Open a keyfile to unlock the LUKS device": "Choisir le fichier de clé du disque",
}


def ecrire(chemin, table):
    """un fichier .mo (gettext) : deux tables « longueur, place », puis les textes finis par un zéro"""
    paires = sorted((a.encode(), b.encode()) for a, b in {"": "Content-Type: text/plain; charset=UTF-8\n", **table}.items())
    n, place = len(paires), 28 + 16 * len(paires)
    tables, textes = [], b""
    for colonne in (0, 1):
        for p in paires:
            tables.append(struct.pack("<II", len(p[colonne]), place + len(textes)))
            textes += p[colonne] + b"\0"
    os.makedirs(os.path.dirname(chemin), exist_ok=True)
    with open(chemin, "wb") as f:
        f.write(struct.pack("<7I", 0x950412de, 0, n, 28, 28 + 8 * n, 0, place) + b"".join(tables) + textes)


ecrire(os.path.join(sys.argv[1], "fr/LC_MESSAGES/udiskie.mo"), FR)
ecrire(os.path.join(sys.argv[1], "en_US/LC_MESSAGES/udiskie.mo"), {})   # udiskie cherche celui-ci pour accepter le dossier
