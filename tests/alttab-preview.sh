#!/bin/sh
# Essai de Alt + Tab (plume-shell) dans un sway virtuel sous Alpine : appui rapide (fenêtre
# d'avant), Alt tenu (liste, Tab avance, lâcher Alt y va), Échap (annule), Suppr (ferme).
#   ./tests/alttab-preview.sh     -> out/alttab/*.png
set -eu
cd "$(dirname "$0")/.."
mkdir -p out/alttab
docker run --rm --cap-add SYS_NICE --platform linux/amd64 \
	-v "$PWD/shell":/shell:ro -v "$PWD/rootfs":/rootfs:ro -v "$PWD/tests":/tests:ro -v "$PWD/out/alttab":/out \
	alpine:latest sh /tests/alttab-preview-inside.sh
ls -l out/alttab
