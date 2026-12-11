# plume-ecrire — traitement de texte ODT ; Python + GTK 3 + WebKit, rien à compiler
PREFIX ?= /usr

all:

install:
	install -Dm755 plume-ecrire $(DESTDIR)$(PREFIX)/bin/plume-ecrire
	install -Dm644 odt.py $(DESTDIR)$(PREFIX)/lib/plume-ecrire/odt.py
	install -Dm644 page.html $(DESTDIR)$(PREFIX)/lib/plume-ecrire/page.html
	install -Dm644 plume-ecrire.desktop $(DESTDIR)$(PREFIX)/share/applications/plume-ecrire.desktop

clean:
	rm -rf __pycache__

.PHONY: all install clean
