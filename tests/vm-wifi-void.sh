#!/bin/sh
# Partage de connexion de Plume Void, dans une VM avec deux cartes wifi virtuelles (mac80211_hwsim).
#   ./tests/vm-wifi-void.sh      après ./tests/vm-test-void.sh (reprend son disque installé, sans y toucher)
# La 1re carte est celle du PC ; la 2e joue le téléphone, dans un réseau à part.
# Void ne livre pas ce module : il est compilé une fois par version du noyau, dans out/hwsim/.
# Résultats : out/test-wifi/vm.log
set -eu
cd "$(dirname "$0")/.."
DISQUE=out/test-void/disk.qcow2
[ -f "$DISQUE" ] || { echo "Pas de disque installé : lance d'abord ./tests/vm-test-void.sh" >&2; exit 1; }
ISO="$(ls -t out/plume-void-*.iso 2>/dev/null | head -1)"
[ -n "$ISO" ] || { echo "Aucune ISO Void dans out/ — lance d'abord 'make iso-void'." >&2; exit 1; }
rm -rf out/test-wifi && mkdir -p out/test-wifi out/hwsim out/cache-void
KVM=""
[ -w /dev/kvm ] && KVM="--device /dev/kvm"

# version du noyau : écrite dans l'en-tête de vmlinuz
NOYAU=$(docker run --rm -v "$PWD/out":/o:ro alpine:latest sh -c "
	apk add -q --no-cache xorriso python3 >/dev/null
	xorriso -osirrox on -indev /o/$(basename "$ISO") -extract /boot/vmlinuz /tmp/v >/dev/null 2>&1
	python3 -I -c 'b = open(\"/tmp/v\", \"rb\").read(65536); o = int.from_bytes(b[0x20e:0x210], \"little\") + 0x200; print(b[o:b.index(0, o)].split()[0].decode())'")
if [ ! -s "out/hwsim/$NOYAU.ko" ]; then
	echo "==> Module de wifi virtuel pour $NOYAU"
	docker run --rm -v "$PWD/out/cache-void":/var/cache/xbps -v "$PWD/out/hwsim":/m ghcr.io/void-linux/void-glibc-full:latest sh -euc "
		{ xbps-install -Syu xbps; xbps-install -Sy linux${NOYAU%.*}-headers-$NOYAU gcc make elfutils-devel openssl-devel curl; } >/dev/null 2>&1
		mkdir /b && cd /b
		for f in mac80211_hwsim.c mac80211_hwsim.h; do
			curl -fsS -o \$f https://raw.githubusercontent.com/gregkh/linux/v${NOYAU%_*}/drivers/net/wireless/virtual/\$f
		done
		echo 'obj-m += mac80211_hwsim.o' > Makefile
		make -s -C /usr/src/kernel-headers-$NOYAU M=/b modules
		install -m644 -o $(id -u) -g $(id -g) mac80211_hwsim.ko /m/$NOYAU.ko"
fi
CODE=0
docker run --rm $KVM --platform linux/amd64 --name plume-wifi-test -e PLUME_TEST_CHIFFRE -e PLUME_TEST_RAM -e PLUME_TEST_DEPOT -e PLUME_TEST_DOSSIER=/o/test-wifi \
	-v "$PWD/out":/o -v "$PWD/tests":/tests:ro -v "$PWD/void/rootfs/etc/plume/conf":/depot:ro \
	alpine:latest sh -c "
		set -e
		apk add -q --no-cache qemu-system-x86_64 python3 py3-pexpect dosfstools mtools >/dev/null
		truncate -s 32M /tmp/wifi.img && mkfs.vfat -n WIFI /tmp/wifi.img >/dev/null
		mcopy -i /tmp/wifi.img /o/hwsim/$NOYAU.ko ::/hwsim.ko
		mcopy -i /tmp/wifi.img /depot/plume-partage ::/
		python3 -u -I /tests/vm-wifi-void.py -
	" || CODE=$?
grep -a '^### ' out/test-wifi/vm.log | tr -d '\r' || true
exit $CODE
