# plume-taches — gestionnaire des tâches (Plume Void), Ctrl + Maj + Échap comme sous Windows
PREFIX  ?= /usr/local
PKGS     = wayland-client wayland-cursor xkbcommon cairo pangocairo
CFLAGS  ?= -O2
CFLAGS  += -std=c11 -Wall -Wextra -Wno-unused-parameter -Wno-format-truncation $(shell pkg-config --cflags $(PKGS))
LDLIBS  += $(shell pkg-config --libs $(PKGS)) -lm

WL_PROTOCOLS := $(shell pkg-config --variable=pkgdatadir wayland-protocols)
SCANNER      := $(shell pkg-config --variable=wayland_scanner wayland-scanner 2>/dev/null || echo wayland-scanner)
XDG_XML       = $(WL_PROTOCOLS)/stable/xdg-shell/xdg-shell.xml

OBJ = main.o systeme.o xdg-shell-protocol.o

all: plume-taches

plume-taches: $(OBJ)
	$(CC) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

$(OBJ): xdg-shell-client-protocol.h fenetre.h taches.h

xdg-shell-client-protocol.h:
	$(SCANNER) client-header $(XDG_XML) $@
xdg-shell-protocol.c:
	$(SCANNER) private-code $(XDG_XML) $@

install: all
	install -Dm755 plume-taches $(DESTDIR)$(PREFIX)/bin/plume-taches
	install -Dm644 plume-taches.desktop $(DESTDIR)$(PREFIX)/share/applications/plume-taches.desktop

clean:
	rm -f plume-taches *.o *-protocol.c *-client-protocol.h

.PHONY: all install clean
