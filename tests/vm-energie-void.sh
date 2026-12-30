#!/bin/sh
# Veille, réveil, batterie vide et veille prolongée de Plume Void, dans une VM (QEMU dans Docker).
#   ./tests/vm-energie-void.sh      après ./tests/vm-test-void.sh (reprend son disque installé, sans y toucher)
# (PLUME_TEST_CHIFFRE=1 si ce disque est chiffré)     Résultats : out/test-energie/vm.log et *.png
set -eu
cd "$(dirname "$0")/.."
[ -f out/test-void/disk.qcow2 ] || { echo "Pas de disque installé : lance d'abord ./tests/vm-test-void.sh" >&2; exit 1; }
rm -rf out/test-energie && mkdir -p out/test-energie
KVM=""
[ -w /dev/kvm ] && KVM="--device /dev/kvm"
CODE=0
docker run --rm $KVM --platform linux/amd64 --name plume-energie-test -e PLUME_TEST_CHIFFRE -e PLUME_TEST_RAM -e PLUME_TEST_DEPOT -e PLUME_TEST_DOSSIER=/o/test-energie \
	-v "$PWD/out":/o -v "$PWD/tests":/tests:ro -v "$PWD/void/rootfs/etc/plume/conf":/depot:ro \
	alpine:latest sh -c "
		set -e
		apk add -q --no-cache qemu-system-x86_64 qemu-img python3 py3-pexpect dosfstools mtools netpbm >/dev/null
		qemu-img create -q -f qcow2 -b /o/test-void/disk.qcow2 -F qcow2 /tmp/disque.qcow2   # ce qui change va ici
		truncate -s 32M /tmp/depot.img && mkfs.vfat -n DEPOT /tmp/depot.img >/dev/null
		mcopy -i /tmp/depot.img /depot/plume-veille /depot/plume-veille-prolongee /depot/plume-batterie ::/
		python3 -u -I /tests/vm-energie-void.py -
	" || CODE=$?
grep -a '^### ' out/test-energie/vm.log | tr -d '\r' || true
exit $CODE
