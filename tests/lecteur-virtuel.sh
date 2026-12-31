#!/bin/sh
# Lecteur d'empreintes virtuel, pour les essais : libfprint compilée avec son pilote de test (Void ne le livre pas),
# une fois, dans out/empreinte/. fprintd s'en sert avec LD_LIBRARY_PATH et FP_VIRTUAL_DEVICE=/chemin/socket ; poser un
# doigt = écrire « SCAN nom » dans ce socket (il n'existe que quand quelqu'un attend un doigt).
set -eu
cd "$(dirname "$0")/.."
V=1.94.9
[ ! -s out/empreinte/libfprint-2.so.2 ] || exit 0
mkdir -p out/empreinte out/cache-void
echo "Compilation du lecteur d'empreintes virtuel (une fois)…"
docker run --rm -v "$PWD/void/xbps-patient":/usr/local/bin/xbps-install:ro -v "$PWD/out/cache-void":/var/cache/xbps -v "$PWD/out/empreinte":/o "${PLUME_IMAGE:-ghcr.io/void-linux/void-glibc-full:latest}" sh -euc "
	xbps-install -Syu xbps >/dev/null 2>&1
	xbps-install -Sy gcc meson ninja pkg-config glib-devel libgusb-devel openssl-devel pixman-devel cairo-devel libgudev-devel curl >/dev/null 2>&1
	mkdir /l && cd /l && curl -fsSL https://gitlab.freedesktop.org/libfprint/libfprint/-/archive/v$V/libfprint-v$V.tar.gz | tar xz --strip 1
	meson setup b -Dintrospection=false -Ddoc=false -Dgtk-examples=false -Dudev_rules=disabled -Dudev_hwdb=disabled \
		-Dinstalled-tests=false -Ddrivers=virtual_device >/dev/null
	ninja -C b libfprint/libfprint-2.so.2.0.0 >/dev/null
	install -m755 -o $(id -u) -g $(id -g) b/libfprint/libfprint-2.so.2.0.0 /o/libfprint-2.so.2"
