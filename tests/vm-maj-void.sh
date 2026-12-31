#!/bin/sh
# Mise à jour d'un PC déjà installé : une ancienne ISO de Plume Void, installée dans une VM, puis plume-maj avec
# les paquets de out/depot-void (servis à la VM). C'est ce que vivent les PC de tous les jours.
#   ./tests/vm-maj-void.sh ANCIENNE.iso      Résultats : out/test-maj/vm.log et *.png
# PLUME_TEST_PHASE2=1 : ancien système déjà installé par un premier passage, on ne refait que la mise à jour
set -eu
cd "$(dirname "$0")/.."
ISO=${1:?"une ancienne ISO de Plume Void (ex. : out/avant-plume-void-1.0.0-x86_64.iso)"}
[ -f "$ISO" ] || { echo "ISO introuvable : $ISO" >&2; exit 1; }
ls out/depot-void/x86_64/*.xbps >/dev/null 2>&1 || { echo "Pas de paquets : lance d'abord « make depot-void »." >&2; exit 1; }
if [ "${PLUME_TEST_PHASE2:-}" = 1 ]; then
	[ -f out/test-maj/ancien.qcow2 ] || { echo "Pas d'ancien système : lance d'abord sans PLUME_TEST_PHASE2." >&2; exit 1; }
else
	rm -rf out/test-maj && mkdir -p out/test-maj
fi
IMAGE=$(./tests/image-vm.sh)
KVM=""
[ -w /dev/kvm ] && KVM="--device /dev/kvm"
CODE=0
docker run --rm $KVM --platform linux/amd64 --name plume-maj-test -e PLUME_TEST_RAM -e PLUME_TEST_PHASE2 -e PLUME_TEST_DOSSIER=/o/test-maj \
	-v "$PWD/out":/o -v "$(realpath "$ISO")":/ancienne.iso:ro -v "$PWD/tests":/tests:ro \
	"$IMAGE" sh -c "
		set -e
		cd /tmp && xorriso -osirrox on -indev /ancienne.iso -extract /boot /tmp/isoboot >/dev/null 2>&1
		[ \"\${PLUME_TEST_PHASE2:-}\" = 1 ] || qemu-img create -q -f qcow2 /o/test-maj/ancien.qcow2 32G
		truncate -s 512M /tmp/usb.img && mkfs.vfat -n PLUMEUSB /tmp/usb.img >/dev/null
		echo cle-usb-lue > /tmp/bonjour.txt && mcopy -i /tmp/usb.img /tmp/bonjour.txt ::/bonjour.txt
		(cd /o/depot-void/x86_64 && exec python3 -I -m http.server 8000 >/dev/null 2>&1) &
		python3 -u -I /tests/vm-maj-void.py /ancienne.iso
	" || CODE=$?
grep -a '^### ' out/test-maj/vm.log | tr -d '\r' || true
exit $CODE
