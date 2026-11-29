#!/bin/sh
# Essai de l'Outil Capture d'écran (plume-capture) dans un sway virtuel sous Void : Impr écran,
# rectangle, fenêtre, forme libre, plein écran, délai, vidéo (Win+Maj+R), arrêt par Impr écran,
# Win+Impr, Alt+Impr.
#   ./tests/capture-preview.sh     -> out/capture/*.png
set -eu
cd "$(dirname "$0")/.."
mkdir -p out/capture
docker run --rm -e RAPIDE --cap-add SYS_NICE --platform linux/amd64 \
	-v "$PWD/void":/void:ro -v "$PWD/tests":/tests:ro -v "$PWD/out/capture":/out \
	ghcr.io/void-linux/void-glibc-full:latest sh /tests/capture-preview-inside.sh
ls -l out/capture
