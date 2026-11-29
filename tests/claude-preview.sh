#!/bin/sh
# Orbe CLAUDE du poste de pilotage dans un sway virtuel, avec un faux Claude Code qui
# appelle les vrais hooks (plume-claude-etat) : veille, prêt, écoute, analyse, outil,
# autorisation, réponse, fini.
#   ./tests/claude-preview.sh     -> out/claude/*.png
set -eu
cd "$(dirname "$0")/.."
mkdir -p out/claude
docker run --rm --cap-add SYS_NICE --platform linux/amd64 \
	-v "$PWD/term":/term:ro -v "$PWD/rootfs":/rootfs:ro -v "$PWD/tests":/tests:ro -v "$PWD/out/claude":/out \
	alpine:latest sh /tests/claude-preview-inside.sh
ls -l out/claude
