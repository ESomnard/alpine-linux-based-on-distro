# plume-convert — convertir des fichiers (PDF vers ODT…) ; Python + GTK 3, rien à compiler
PREFIX ?= /usr

all:

install:
	install -Dm755 plume-convert $(DESTDIR)$(PREFIX)/bin/plume-convert
	install -Dm644 moteur.py $(DESTDIR)$(PREFIX)/lib/plume-convert/moteur.py
	install -Dm644 pdf_odt.py $(DESTDIR)$(PREFIX)/lib/plume-convert/pdf_odt.py
	install -Dm644 plume-convert.desktop $(DESTDIR)$(PREFIX)/share/applications/plume-convert.desktop

clean:
	rm -rf __pycache__

.PHONY: all install clean
