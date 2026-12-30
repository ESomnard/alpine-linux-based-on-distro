#!/bin/sh
# Plume Void installé à côté de Windows, dans une VM UEFI (QEMU dans Docker).
#   ./tests/vm-windows-void.sh                       (PLUME_TEST_CHIFFRE=1 : Plume chiffré)
#   PLUME_TEST_DEPOT=1 ./tests/vm-windows-void.sh    avec les scripts du dépôt, sans refaire l'ISO
# Le disque ressemble à celui d'un PC sous Windows 11 : partition EFI, réservée, C: (NTFS), de la
# place libre au milieu, récupération à la fin. Le « Windows » est un chargeur qui affiche un message.
# Résultats : out/test-windows/vm.log
set -eu
cd "$(dirname "$0")/.."
ISO="$(ls -t out/plume-void-*.iso 2>/dev/null | head -1)"
[ -n "$ISO" ] || { echo "Aucune ISO Void dans out/ — lance d'abord 'make iso-void'." >&2; exit 1; }
rm -rf out/test-windows && mkdir -p out/test-windows
KVM=""
[ -w /dev/kvm ] && KVM="--device /dev/kvm"
CODE=0
docker run --rm $KVM --platform linux/amd64 --name plume-windows-test -e PLUME_TEST_CHIFFRE -e PLUME_TEST_RAM -e PLUME_TEST_DEPOT \
	-e PLUME_TEST_DOSSIER=/o/test-windows -e TZ=CET-1CEST,M3.5.0,M10.5.0/3 -v "$PWD/out":/o -v "$PWD/tests":/tests:ro -v "$PWD/void/rootfs/etc":/depot:ro \
	alpine:latest sh -c "
		set -e
		apk add -q --no-cache qemu-system-x86_64 python3 py3-pexpect xorriso dosfstools mtools ovmf sgdisk ntfs-3g-progs grub grub-efi coreutils >/dev/null
		sh /tests/vm-windows-disque.sh /o/test-windows/disque.img
		truncate -s 64M /tmp/depot.img && mkfs.vfat -n DEPOT /tmp/depot.img >/dev/null
		mcopy -s -i /tmp/depot.img /depot/plume /depot/udisks2 ::/
		cd /tmp
		xorriso -osirrox on -indev /o/$(basename "$ISO") -extract /boot /tmp/isoboot >/dev/null 2>&1
		python3 -u -I /tests/vm-windows-void.py /o/$(basename "$ISO")
	" || CODE=$?
rm -f out/test-windows/disque.img   # plusieurs Go ; le journal suffit
grep -a '^### ' out/test-windows/vm.log | tr -d '\r' || true
exit $CODE
