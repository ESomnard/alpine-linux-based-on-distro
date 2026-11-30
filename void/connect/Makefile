# plume-connect — relie le téléphone Android au PC (notifications, batterie, presse-papier, fichiers),
# version native de Plume Linux (compatible avec l'appli Plume Connect du téléphone)
PREFIX  ?= /usr/local
PKGS     = wayland-client wayland-cursor xkbcommon cairo pangocairo openssl
CFLAGS  ?= -O2
CFLAGS  += -std=c11 -pthread -Wall -Wextra -Wno-unused-parameter -Wno-format-truncation $(shell pkg-config --cflags $(PKGS))
LDLIBS  += $(shell pkg-config --libs $(PKGS)) -lm -pthread

WL_PROTOCOLS := $(shell pkg-config --variable=pkgdatadir wayland-protocols)
SCANNER      := $(shell pkg-config --variable=wayland_scanner wayland-scanner 2>/dev/null || echo wayland-scanner)
XDG_XML       = $(WL_PROTOCOLS)/stable/xdg-shell/xdg-shell.xml

OBJ = main.o coeur.o tls.o json.o xxh64.o xdg-shell-protocol.o

all: plume-connect

plume-connect: $(OBJ)
	$(CC) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

$(OBJ): xdg-shell-client-protocol.h fenetre.h theme.h connect.h

xdg-shell-client-protocol.h:
	$(SCANNER) client-header $(XDG_XML) $@
xdg-shell-protocol.c:
	$(SCANNER) private-code $(XDG_XML) $@

install: all
	install -Dm755 plume-connect $(DESTDIR)$(PREFIX)/bin/plume-connect
	install -Dm644 plume-connect.desktop $(DESTDIR)$(PREFIX)/share/applications/plume-connect.desktop
	install -Dm644 60-plume-connect.conf $(DESTDIR)/etc/sway/config.d/60-plume-connect.conf
	# pare-feu de Plume : appli (47830/tcp), découverte (47831/udp) et fichiers (47832/tcp), réseau local seulement
	install -Dm644 50-plume-connect.nft $(DESTDIR)/etc/nftables.d/50-plume-connect.nft

clean:
	rm -f plume-connect *.o *-protocol.c *-client-protocol.h

.PHONY: all install clean
