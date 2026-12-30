# plume-accessoires — calculatrice, horloge (alarmes, minuteur), notes ; Python + GTK 3
PREFIX ?= /usr

all: alarme.wav

alarme.wav: son.py
	python3 son.py $@

install: all
	for p in plume-calc plume-horloge plume-notes plume-alarmes; do install -Dm755 $$p $(DESTDIR)$(PREFIX)/bin/$$p || exit 1; done
	for p in plume-calc plume-horloge plume-notes; do install -Dm644 $$p.desktop $(DESTDIR)$(PREFIX)/share/applications/$$p.desktop || exit 1; done
	install -Dm644 alarme.wav $(DESTDIR)$(PREFIX)/share/plume/sons/alarme.wav

clean:
	rm -rf __pycache__ alarme.wav

.PHONY: all install clean
