#!/bin/sh
# Construit l'ISO Plume Void (glibc) dans out/ (via Docker) : dépôt .xbps puis ISO.
#   PLUME_COMPRESSION=lz4 ./void/build-iso.sh    pour un essai : bien plus rapide, ISO plus grosse
#   PLUME_DEPOT=garder …                         reprend les paquets Plume déjà construits (make depot-void)
set -eu
cd "$(dirname "$0")/.."
command -v docker >/dev/null || { echo "Docker est requis." >&2; exit 1; }
[ "${PLUME_DEPOT:-}" = garder ] || ./void/depot.sh
# paquets Void déjà téléchargés : gardés dans out/cache-void/ (xbps vérifie leur empreinte à chaque fois)
mkdir -p out/cache-void
exec docker run --rm --privileged --platform linux/amd64 --name plume-void-iso \
	-v "$PWD":/work -v "$PWD/out/cache-void":/var/cache/xbps -e HOST_UID="$(id -u)" -e HOST_GID="$(id -g)" -e PLUME_CMDLINE="${PLUME_CMDLINE:-}" -e PLUME_COMPRESSION="${PLUME_COMPRESSION:-xz}" \
	"${VOID_IMAGE:-ghcr.io/void-linux/void-glibc-full:latest}" sh /work/void/inside-container.sh
