# partage d'écran par le vrai portail (choix d'un écran ou d'une fenêtre) ; repères micro, caméra et écran dans la barre
# (le portail wlr est celui de notre dépôt : ./void/depot.sh d'abord)
gst-inspect-1.0 pipewiresrc >/dev/null 2>&1 || xbps-install -Sy pipewire wireplumber xdg-desktop-portal xdg-desktop-portal-gtk gstreamer1-pipewire \
	gst-plugins-base1 gst-plugins-good1 >/dev/null 2>&1
yes | xbps-install -y -R /src/out/depot-void/x86_64 xdg-desktop-portal-wlr > /tmp/portail.txt 2>&1 || { ko "notre xdg-desktop-portal-wlr"; tail -5 /tmp/portail.txt; }
xbps-query -p pkgver xdg-desktop-portal-wlr
install -m755 -t /usr/bin $S/rootfs/etc/plume/conf/plume-visio $S/rootfs/etc/plume/conf/plume-style
(cd $S/rootfs && install -Dm644 -t /etc/xdg/xdg-desktop-portal etc/xdg/xdg-desktop-portal/sway-portals.conf &&
	install -Dm644 -t /etc/xdg/xdg-desktop-portal-wlr etc/xdg/xdg-desktop-portal-wlr/config)
run "dbus-update-activation-environment WAYLAND_DISPLAY XDG_CURRENT_DESKTOP SWAYSOCK"
run "pipewire > /tmp/pw.log 2>&1 &"; sleep 1; run "wireplumber > /tmp/wp.log 2>&1 &"
# un faux /proc et un faux /sys pour la barre : dans un conteneur, ni micro ni caméra
P=/tmp/faux/proc/asound/card0/pcm0c/sub0; mkdir -p $P /tmp/faux/sys/module/uvcvideo
echo closed > $P/status; echo 0 > /tmp/faux/sys/module/uvcvideo/refcnt
barre() { run "PLUME_SHELL_WIFI=-50 PLUME_SHELL_RACINE=/tmp/faux plume-shell > /tmp/shell.log 2>&1 &"; sleep 2; }
barre
for f in "une 1a5a8a" "deux 2f7a45"; do
	run "foot -a ${f% *} -T 'Fenêtre ${f% *}' -o colors-dark.background=${f#* } sh -c 'sleep 999' > /dev/null 2>&1 &"; att 10 a_fenetre "${f% *}" || ko "fenêtre $f"
done
run "swaymsg -q '[app_id=deux] move scratchpad'"
cat > /tmp/couleur.py <<'P'
# couleur.py IMAGE RRGGBB [NOMBRE] [ÉCART] : code 0 si au moins NOMBRE points (100) ont cette couleur, à ÉCART près (14)
import sys
import gi
gi.require_version("GdkPixbuf", "2.0")
from gi.repository import GdkPixbuf
pb = GdkPixbuf.Pixbuf.new_from_file(sys.argv[1])
c = tuple(int(sys.argv[2][i:i + 2], 16) for i in (0, 2, 4))
d, n, l = pb.get_pixels(), pb.get_n_channels(), pb.get_rowstride()
e = int(sys.argv[4]) if len(sys.argv) > 4 else 14
t = sum(all(abs(d[y * l + x * n + i] - c[i]) < e for i in range(3)) for y in range(pb.get_height()) for x in range(pb.get_width()))
sys.exit(t < int(sys.argv[3] if len(sys.argv) > 3 else 100))
P
couleur() { python3 /tmp/couleur.py "$@"; }
ZONE="700,0 84x32"   # à gauche du processeur (le wifi est vert aussi, plus loin)
repere() { run "grim -g '$ZONE' /tmp/b.png"; couleur /tmp/b.png "$1" 12 60; }   # repere COULEUR : allumé dans la barre
sans_repere() { ! repere "$1"; }
demander() { # demander SOURCES SECONDES [deux] : le choix s'ouvre
	rm -f /tmp/recu.png; run "/src/tests/visio-client.py $1 /tmp/recu.png $2 ${3:-} > /tmp/client.log 2>&1 &"
	att 20 a_fenetre plume-visio || { ko "le choix ne s'ouvre pas"; cat /tmp/client.log; }; sleep 1.5
}
dit() { grep -q "$1" /tmp/client.log; }
rouge=ff5470 vert=4fe0a4 orange=ffb454
sans_repere $rouge && ok "rien n'est partagé : pas de repère" || ko "repère rouge sans partage"

# une seule fenêtre, réduite en plus : les autres ne voient qu'elle
demander 3 9; photo choix
clic_dans plume-visio 140 430; sleep 0.4; photo choisie
clic_coin plume-visio 60 34; att 10 dit "partage 2" && ok "une fenêtre choisie : c'est elle qui est partagée" || { ko "fenêtre choisie"; cat /tmp/client.log; }
att 5 repere $rouge && ok "repère rouge dans la barre pendant le partage" || ko "pas de repère"
photo repere
att 20 dit "^image [0-9]" || true
couleur /tmp/recu.png 2f7a45 20000 && ! couleur /tmp/recu.png 1a5a8a && ok "les autres voient cette fenêtre, même réduite, et rien d'autre" || { ko "image reçue"; cat /tmp/client.log; }
cp /tmp/recu.png /out/visio-recu-fenetre.png 2>/dev/null || true
run "plume-visio --etat" > /tmp/etat.txt; grep -q "^Écran : Partagé, vu par : .*gst" /tmp/etat.txt && ok "$(grep Écran /tmp/etat.txt)" || { ko "état"; cat /tmp/etat.txt; }
att 20 dit "^fini"; att 5 sans_repere $rouge && ok "partage fini : le repère s'éteint" || ko "le repère reste allumé"

# Firefox garde une surface vide à 200 points de sa fenêtre, que sway compte dans l'image : la bande noire est enlevée
cat > /tmp/fantome.py <<'P'
import gi
gi.require_version("Gtk", "3.0")
gi.require_version("Gdk", "3.0")
from gi.repository import Gdk, GLib, Gtk
GLib.set_prgname("fantome")
css = Gtk.CssProvider()
css.load_from_data(b"window { background: #8a3a6a; }")
Gtk.StyleContext.add_provider_for_screen(Gdk.Screen.get_default(), css, 800)
f = Gtk.Window(title="Fenêtre fantôme", decorated=False)
f.set_default_size(700, 450)
f.show_all()


def vide():
    a = Gdk.WindowAttr()
    a.window_type, a.wclass = Gdk.WindowType.SUBSURFACE, Gdk.WindowWindowClass.INPUT_OUTPUT
    a.x = a.y = -100
    a.width = a.height = 1
    f.vide = Gdk.Window.new(f.get_window(), a, Gdk.WindowAttributesType.X | Gdk.WindowAttributesType.Y)
    f.vide.set_transient_for(f.get_window())
    f.vide.show()
    f.vide.move(-99, -99)


GLib.timeout_add(400, vide)
Gtk.main()
P
run "python3 /tmp/fantome.py > /tmp/fantome.log 2>&1 &"; att 10 a_fenetre fantome || ko "fenêtre fantôme"; sleep 1
demander 3 3; photo fantome
clic_dans plume-visio 140 430; clic_coin plume-visio 60 34; att 10 dit "partage 2" || { ko "fenêtre fantôme choisie"; cat /tmp/client.log; }
[ "$(cat $XDG_RUNTIME_DIR/plume-visio-cadre)" = "$(arbre | jq -r 'first(.. | objects | select(.app_id? == "fantome")) | .foreign_toplevel_identifier') 198" ] &&
	ok "bande vide mesurée" || { ko "bande vide"; cat $XDG_RUNTIME_DIR/plume-visio-cadre; }
att 20 dit "^image [0-9]" || true; grep -q GstVideoCropMeta /tmp/recu.png.txt && ok "et enlevée de ce que les autres reçoivent" || { ko "recadrage"; head -5 /tmp/recu.png.txt; }
att 20 dit "^fini"; run "swaymsg -q '[app_id=fantome] kill'" || true; att 5 sans_fenetre fantome

# Chrome partage deux fois, pour son aperçu puis pour l'appel : le choix n'est demandé qu'une fois
demander 2 3 deux; clic_dans plume-visio 140 210; clic_coin plume-visio 60 34
att 10 dit "repris 2" && ! a_fenetre plume-visio > /dev/null && ok "partage repris avec le jeton : pas de deuxième question" || { ko "jeton"; cat /tmp/client.log; run "swaymsg -q '[app_id=plume-visio] kill'" || true; }
att 20 dit "^image [0-9]" || true; [ -s /tmp/recu.png ] && ok "et l'image arrive, même si rien ne bouge" || { ko "image du 2e partage"; cat /tmp/client.log; }
att 20 dit "^fini"

# tout l'écran, d'un double-clic
demander 1 2; photo ecran-seul
set -- $(rect plume-visio); run "vpointer 1280 800 dblclick $(($1 + 140)) $(($2 + 200))"
att 10 dit "partage 1" && ok "double-clic sur l'écran : tout l'écran est partagé" || { ko "écran choisi"; cat /tmp/client.log; }
att 20 dit "^image [0-9]" || true
couleur /tmp/recu.png 1a5a8a 20000 && ok "les autres voient l'écran" || ko "image de l'écran"
att 20 dit "^fini"

# annuler ; une fenêtre en plein écran laisse voir le choix, puis y retourne
run "swaymsg -q '[app_id=une] fullscreen enable'"; att 5 plein une || ko "plein écran"
demander 3 2; pas_plein une && ok "le choix se voit, même avec une fenêtre en plein écran" || ko "le choix est caché par le plein écran"
run "wtype -k Escape"; att 10 dit "refusé" && ok "Échap : rien n'est partagé" || { ko "annuler"; cat /tmp/client.log; }
att 5 plein une && ok "elle est revenue en plein écran" || ko "plus de plein écran"
run "swaymsg -q '[app_id=une] fullscreen disable'"
sans_repere $rouge || ko "repère après un refus"

# la page « Micro, caméra et écran » : arrêter le partage, puis pouvoir en refaire un
demander 3 40; clic_dans plume-visio 140 210; clic_coin plume-visio 60 34; att 10 dit "partage" || ko "2e partage"
att 20 dit "^image"; att 5 sans_fenetre plume-visio || ko "le choix reste ouvert"
run "plume-visio > /tmp/visio.log 2>&1 &"; att 10 a_fenetre plume-visio || { ko "la page ne s'ouvre pas"; cat /tmp/visio.log; }
sleep 2.5; photo page
clic_dans plume-visio 445 286; att 10 dit "coupé" && ok "« Arrêter le partage » : l'appli voit la fin" || { ko "arrêter le partage"; cat /tmp/client.log; }
att 5 sans_repere $rouge && ok "repère éteint" || ko "repère encore allumé"
run "swaymsg -q '[app_id=plume-visio] kill'"; att 5 sans_fenetre plume-visio
demander 3 2; run "wtype -k Escape"; att 10 dit "refusé" && ok "le portail repart à la demande suivante" || { ko "portail arrêté"; cat /tmp/client.log; }
pastilles plume-visio plume-visio

# micro et caméra
echo "state: RUNNING" > $P/status; att 5 repere $orange && ok "micro écouté : repère orange" || ko "repère du micro"
echo 1 > /tmp/faux/sys/module/uvcvideo/refcnt; att 5 repere $vert && ok "caméra allumée : repère vert" || ko "repère de la caméra"
photo micro-camera
run "pw-cli create-node adapter '{ factory.name=support.null-audio-sink node.name=micro-essai node.description=Micro media.class=Audio/Source/Virtual object.linger=true audio.position=[ MONO ] }'" > /tmp/micro.log 2>&1
sleep 1; run "timeout 20 pw-record --target micro-essai /tmp/voix.wav > /tmp/voix.log 2>&1 &"
ecoute() { run "plume-visio --etat" | grep -q "Écouté par : pw-record"; }
att 10 ecoute && ok "plume-visio dit qui écoute" || { ko "qui écoute"; run "plume-visio --etat"; cat /tmp/micro.log /tmp/voix.log; }

# les mêmes repères dans la barre des tâches, et le clic
run "plume-style windows" >/dev/null 2>&1 || true; sleep 1.5; photo taches
ZONE="1030,740 75x60"
repere $orange && repere $vert && ok "barre des tâches : mêmes repères" || ko "barre des tâches : repères"
echo closed > $P/status; echo 0 > /tmp/faux/sys/module/uvcvideo/refcnt
att 5 sans_repere $orange && sans_repere $vert && ok "plus personne n'écoute ni ne regarde : repères éteints" || ko "repères encore allumés"
