#!/bin/sh
# Essai du gestionnaire des tâches (plume-taches) dans un sway virtuel sous Void : Ctrl+Maj+Échap,
# applications reconnues, recherche, fin de tâche, nouvelle tâche, onglet Performances.
#   ./tests/taches-preview.sh     -> out/taches/*.png
set -eu
cd "$(dirname "$0")/.."
mkdir -p out/taches
docker run --rm --cap-add SYS_NICE --platform linux/amd64 \
	-v "$PWD/void/xbps-patient":/usr/local/bin/xbps-install:ro -v "$PWD/void":/void:ro -v "$PWD/tests":/tests:ro -v "$PWD/out/taches":/out \
	ghcr.io/void-linux/void-glibc-full:latest sh /tests/taches-preview-inside.sh
ls -l out/taches
