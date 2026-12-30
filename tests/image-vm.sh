#!/bin/sh
# Image Docker des tests en VM : QEMU et ses outils, gardés d'un test à l'autre (rien à retélécharger).
# Écrit son nom ; la fabrique la première fois, et quand la liste des outils change.
#   docker rmi plume-vm:local    pour la refaire avec des outils à jour
set -eu
IMAGE=plume-vm:local
OUTILS="qemu-system-x86_64 qemu-img python3 py3-pexpect xorriso dosfstools mtools ovmf netpbm sgdisk ntfs-3g-progs grub grub-efi coreutils"
EMPREINTE=$(echo "$OUTILS" | cksum | cut -d' ' -f1)
if [ "$(docker image inspect -f '{{index .Config.Labels "plume.outils"}}' $IMAGE 2>/dev/null)" != "$EMPREINTE" ]; then
	echo "==> Outils des tests en VM ($IMAGE), une seule fois" >&2
	# un réseau qui coupe sans prévenir ne doit pas tout bloquer : on recommence, les paquets déjà reçus sont gardés
	docker build -q --platform linux/amd64 --label plume.outils="$EMPREINTE" -t $IMAGE - >&2 <<-D
		# syntax=docker/dockerfile:1
		FROM alpine:latest
		RUN --mount=type=cache,target=/etc/apk/cache for i in 1 2 3 4 5 6; do timeout 300 apk add -q -U $OUTILS && exit 0; done; exit 1
	D
fi
echo $IMAGE
