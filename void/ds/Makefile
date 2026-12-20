# plume-ds — jeux DS et 3DS : écran du haut sur le PC, écran du bas et boutons sur le téléphone (Bluetooth)
PREFIX   ?= /usr/local
PKGS      = sdl2 cairo librsvg-2.0 libturbojpeg gl
CXXFLAGS ?= -O2
CXXFLAGS += -std=c++20 -Wall -Wextra -Wno-unused-parameter $(shell pkg-config --cflags $(PKGS))
LDLIBS   += $(shell pkg-config --libs $(PKGS)) -ldl -pthread

all: pc/plume-ds-moteur

pc/plume-ds-moteur: pc/main.cpp pc/fenetre.h pc/vendor/libretro.h
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) $< -o $@ $(LDLIBS)

# le lanceur trouve le moteur à côté de lui (pc/), d'où /usr/lib/plume-ds
install: all
	install -Dm755 plume-ds $(DESTDIR)$(PREFIX)/lib/plume-ds/plume-ds
	install -Dm755 pc/plume-ds-moteur $(DESTDIR)$(PREFIX)/lib/plume-ds/pc/plume-ds-moteur
	install -d $(DESTDIR)$(PREFIX)/bin
	ln -sf ../lib/plume-ds/plume-ds $(DESTDIR)$(PREFIX)/bin/plume-ds
	install -Dm644 plume-ds.desktop $(DESTDIR)$(PREFIX)/share/applications/plume-ds.desktop
	# appli du téléphone, à copier sur l'Android
	install -Dm644 plume-ds.apk $(DESTDIR)$(PREFIX)/share/plume-ds/plume-ds.apk

clean:
	rm -f pc/plume-ds-moteur

.PHONY: all install clean
