#!/bin/sh
# Essai des outils « système » de Plume Void dans un sway virtuel : Réglages du système, Calculatrice,
# Horloge, Notes, centre de contrôle, presse-papiers, émojis, lanceur (fichiers, réglages, calcul),
# ouverture des .exe / .deb / AppImage, applications au démarrage, installateur graphique, touches du clavier
# (volume, lecture…), 2e écran, barre des tâches, rangement des fenêtres au clavier, partage d'écran.
#   ./tests/systeme-preview.sh [systeme | boites | controles | accessoires | horloge | partage | energie | centre | touches | ecrans | reglages | lanceur | ouvrir | vue | installeur | empreinte | parametres | temps | alertes | maj | style | visio]…   -> out/systeme/*.png
# Les vingt-deux parties sont indépendantes : trois à la fois, une par conteneur (plus, et les clics arrivent avant les fenêtres).
# PLUME_IMAGE=… : image Void où les paquets sont déjà installés (plus rapide).
set -eu
cd "$(dirname "$0")/.."
mkdir -p out/systeme
IMG=${PLUME_IMAGE:-ghcr.io/void-linux/void-glibc-full:latest}
VP=out/systeme/wlr-virtual-pointer-unstable-v1.xml   # souris virtuelle, pour cliquer
[ -s $VP ] || curl -fsSL -o $VP https://gitlab.freedesktop.org/wlroots/wlr-protocols/-/raw/master/unstable/wlr-virtual-pointer-unstable-v1.xml
[ $# -gt 0 ] || set -- systeme boites controles accessoires horloge partage energie centre touches ecrans reglages lanceur ouvrir vue installeur empreinte parametres temps alertes maj style visio
case " $* " in *" empreinte "*) ./tests/lecteur-virtuel.sh ;; esac
N=0
for x in "$@"; do
	(docker run --rm --cap-add SYS_NICE --cap-add SYS_PTRACE --cap-add NET_ADMIN --platform linux/amd64 --hostname plume-essai \
		-v "$PWD":/src:ro -v "$PWD/out/systeme":/out \
		"$IMG" sh /src/tests/systeme-preview-inside.sh "$x" > "out/systeme/$x.log" 2>&1 || echo "ÉCHEC : $x" >> "out/systeme/$x.log") &
	N=$((N + 1)); [ $((N % 3)) -ne 0 ] || wait
done
wait
for x in "$@"; do
	echo "=== $x"
	cat "out/systeme/$x.log"
done
for x in "$@"; do ! grep -q "^ÉCHEC : $x" "out/systeme/$x.log" || exit 1; done
