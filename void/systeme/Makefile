# plume-systeme — réglages du système et socle commun des applis Python (plume_gtk) ; rien à compiler
PREFIX ?= /usr
LIBP = $(DESTDIR)$(PREFIX)/lib/plume

all:

install:
	install -Dm755 plume-systeme $(DESTDIR)$(PREFIX)/bin/plume-systeme
	install -Dm755 plume-admin $(DESTDIR)$(PREFIX)/bin/plume-admin
	install -Dm755 plume-demarrage $(DESTDIR)$(PREFIX)/bin/plume-demarrage
	install -Dm644 plume_gtk.py $(LIBP)/plume_gtk.py
	install -Dm755 demander-mdp $(LIBP)/demander-mdp
	install -Dm755 dialogue $(LIBP)/dialogue
	install -Dm755 systeme-admin $(LIBP)/systeme-admin
	install -Dm644 plume-systeme.desktop $(DESTDIR)$(PREFIX)/share/applications/plume-systeme.desktop

clean:
	rm -rf __pycache__

.PHONY: all install clean
