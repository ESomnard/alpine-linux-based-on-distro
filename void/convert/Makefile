# plume-convert — convertir des fichiers (PDF vers ODT…) et des textes en audio (Piper) ; Python + GTK 3, rien à compiler
PREFIX ?= /usr

all:

install:
	install -Dm755 plume-convert $(DESTDIR)$(PREFIX)/bin/plume-convert
	install -Dm644 moteur.py $(DESTDIR)$(PREFIX)/lib/plume-convert/moteur.py
	install -Dm644 pdf_odt.py $(DESTDIR)$(PREFIX)/lib/plume-convert/pdf_odt.py
	install -Dm644 pptx_pdf.py $(DESTDIR)$(PREFIX)/lib/plume-convert/pptx_pdf.py
	install -Dm644 doc.py $(DESTDIR)$(PREFIX)/lib/plume-convert/doc.py
	install -Dm644 tableur.py $(DESTDIR)$(PREFIX)/lib/plume-convert/tableur.py
	install -Dm644 diapos.py $(DESTDIR)$(PREFIX)/lib/plume-convert/diapos.py
	install -Dm644 parole.py $(DESTDIR)$(PREFIX)/lib/plume-convert/parole.py
	install -Dm644 parole_moteur.py $(DESTDIR)$(PREFIX)/lib/plume-convert/parole_moteur.py
	install -Dm644 plume-convert.desktop $(DESTDIR)$(PREFIX)/share/applications/plume-convert.desktop

clean:
	rm -rf __pycache__

.PHONY: all install clean
