#!/bin/sh
# Régénère logo/plume-god.png (1024 px), logo/plume-god.svg et logo/jarvis.png (l'ancien orbe) à partir de l'emblème du poste de
# pilotage (term/hud.c), pour que le logo reste identique à l'orbe. Il faut cairo et pango.
#   ./logo/generer.sh
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
a=$(grep -n '^/\* 3D : rotation' term/hud.c | cut -d: -f1)
b=$(grep -n '^/\* PLUME_AVATAR :' term/hud.c | cut -d: -f1)
sed -n "${a},$((b - 1))p" term/hud.c > "$tmp/part.c"
cc -std=gnu11 -O2 -DPART="\"$tmp/part.c\"" -o "$tmp/export" logo/emblem-export.c \
	$(pkg-config --cflags --libs cairo cairo-svg pangocairo) -lm
FC_DEBUG=0 "$tmp/export" logo 2>/dev/null
ls -l logo/plume-god.png logo/plume-god.svg logo/jarvis.png
