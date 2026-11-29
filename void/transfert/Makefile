# plume-transfert — envoi de (très gros) fichiers entre appareils, version native de Plume Linux
# (compatible avec l'appli Plume Transfert du téléphone)
PREFIX  ?= /usr/local
PKGS     = wayland-client wayland-cursor xkbcommon cairo pangocairo openssl libqrencode
CFLAGS  ?= -O2
CFLAGS  += -std=c11 -pthread -Wall -Wextra -Wno-unused-parameter -Wno-format-truncation $(shell pkg-config --cflags $(PKGS))
LDLIBS  += $(shell pkg-config --libs $(PKGS)) -lm -pthread

WL_PROTOCOLS := $(shell pkg-config --variable=pkgdatadir wayland-protocols)
SCANNER      := $(shell pkg-config --variable=wayland_scanner wayland-scanner 2>/dev/null || echo wayland-scanner)
XDG_XML       = $(WL_PROTOCOLS)/stable/xdg-shell/xdg-shell.xml

OBJ = main.o coeur.o web.o tls.o json.o xxh64.o xdg-shell-protocol.o

all: plume-transfert

plume-transfert: $(OBJ)
	$(CC) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

$(OBJ): xdg-shell-client-protocol.h fenetre.h transfert.h
web.o: page-web.html

xdg-shell-client-protocol.h:
	$(SCANNER) client-header $(XDG_XML) $@
xdg-shell-protocol.c:
	$(SCANNER) private-code $(XDG_XML) $@

install: all
	install -Dm755 plume-transfert $(DESTDIR)$(PREFIX)/bin/plume-transfert
	install -Dm644 plume-transfert.desktop $(DESTDIR)$(PREFIX)/share/applications/plume-transfert.desktop
	# pare-feu de Plume : réception (47820/tcp), découverte (47821/udp) et page web (47822/tcp), réseau local seulement
	install -Dm644 50-plume-transfert.nft $(DESTDIR)/etc/nftables.d/50-plume-transfert.nft

clean:
	rm -f plume-transfert *.o *-protocol.c *-client-protocol.h

.PHONY: all install clean
