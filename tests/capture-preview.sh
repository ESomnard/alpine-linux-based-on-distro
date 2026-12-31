#!/bin/sh
# Essai de l'Outil Capture d'écran (plume-capture) dans un sway virtuel sous Void : Impr écran,
# rectangle, fenêtre, forme libre, plein écran, délai, vidéo (Win+Maj+R), arrêt par Impr écran,
# Win+Impr, Alt+Impr, texte d'une zone (Win+Maj+T).
#   ./tests/capture-preview.sh [photo | delai | video | texte]…    -> out/capture/*.png
# Les quatre parties sont indépendantes : ensemble, une par conteneur.
# PLUME_IMAGE=… : image Void où les paquets sont déjà installés (plus rapide).
set -eu
cd "$(dirname "$0")/.."
mkdir -p out/capture
[ $# -gt 0 ] || set -- photo delai video texte
for x in "$@"; do
	(docker run --rm --cap-add SYS_NICE --cap-add SETFCAP --platform linux/amd64 \
		-v "$PWD/void/xbps-patient":/usr/local/bin/xbps-install:ro -v "$PWD/void":/void:ro -v "$PWD/tests":/tests:ro -v "$PWD/out/capture":/out \
		"${PLUME_IMAGE:-ghcr.io/void-linux/void-glibc-full:latest}" sh /tests/capture-preview-inside.sh "$x" > "out/capture/$x.log" 2>&1 || echo "ÉCHEC : $x" >> "out/capture/$x.log") &
done
wait
for x in "$@"; do cat "out/capture/$x.log"; done
for x in "$@"; do ! grep -q "^ÉCHEC : $x" "out/capture/$x.log" || exit 1; done
