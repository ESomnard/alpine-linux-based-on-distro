#!/bin/sh
set -eu
xbps-install -Syu xbps >/dev/null 2>&1
xbps-install -Sy gcc make pkg-config wayland-devel wayland-protocols cairo-devel pango-devel libxkbcommon-devel \
	sway grim wtype jq foot dbus dejavu-fonts-ttf procps-ng >/dev/null 2>&1
cp -r /void/taches /b && make -s -C /b clean >/dev/null; make -s -C /b CPPFLAGS="-DPLUME_PASTILLES -DPLUME_VOID" >/dev/null
make -s -C /b install PREFIX=/usr >/dev/null
useradd -m esomnard
export XDG_RUNTIME_DIR=/tmp/rt && mkdir -pm700 $XDG_RUNTIME_DIR && chown esomnard $XDG_RUNTIME_DIR
# le raccourci tel que livré dans Plume Void (50-plume-void.conf)
{ printf 'output HEADLESS-1 resolution 1280x800\noutput * bg #02060b solid_color\ndefault_border none\n'
  grep -E '^bindsym Ctrl\+Shift\+Escape' /void/rootfs/etc/sway/config.d/50-plume-void.conf; } > /tmp/sway.conf
U="export HOME=/home/esomnard XDG_RUNTIME_DIR=$XDG_RUNTIME_DIR LANG=fr_FR.UTF-8; cd"
su esomnard -s /bin/sh -c "$U; WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1 dbus-run-session sway -c /tmp/sway.conf > /tmp/sway.log 2>&1 &"
sleep 4
W="$U; export WAYLAND_DISPLAY=wayland-1 SWAYSOCK=\$(ls $XDG_RUNTIME_DIR/sway-ipc.*.sock)"
run() { su esomnard -s /bin/sh -c "$W; $*"; }
ok() { echo "OK  $*"; }
ko() { echo "ÉCHEC  $*"; FAIL=1; }
FAIL=0
fenetres() { run "swaymsg -t get_tree" | jq '[.. | objects | select(.app_id? == "plume-taches")] | length'; }

# un clavier toujours branché : sinon chaque wtype branche et débranche le sien, et une touche se perd parfois
run "wtype -k Shift_L -s 7000000 -k Shift_L > /dev/null 2>&1 &"; sleep 1
# une appli avec fenêtre (foot) et un processus en arrière-plan à fermer
run "foot -a terminal-test > /dev/null 2>&1 &"
cp /usr/bin/sleep /tmp/tache-test && chmod 755 /tmp/tache-test
run "/tmp/tache-test 1000 > /dev/null 2>&1 &"
sleep 2

# 1. Ctrl + Maj + Échap ouvre le gestionnaire
run "wtype -M ctrl -M shift -k Escape -m shift -m ctrl"; sleep 4
[ "$(fenetres)" = 1 ] && ok "Ctrl+Maj+Échap ouvre le gestionnaire des tâches" || ko "pas de fenêtre plume-taches"
run "swaymsg -q '[app_id=\"plume-taches\"] fullscreen enable'"; sleep 2
run "grim /out/1-processus.png"
# 2. une 2e fois : pas de deuxième fenêtre
run "wtype -M ctrl -M shift -k Escape -m shift -m ctrl"; sleep 3
[ "$(fenetres)" = 1 ] && ok "un 2e Ctrl+Maj+Échap ne l'ouvre pas en double" || ko "deux fenêtres"
# 3. l'appli avec fenêtre est reconnue comme application
run "plume-taches --liste" > /tmp/liste.txt
awk '$3 == "foot" && $1 == $2' /tmp/liste.txt | grep -qi 'terminal-test' && ok "foot reconnu comme application" \
	|| { ko "foot pas reconnu comme application"; grep foot /tmp/liste.txt || true; }
# 4. recherche, choix, Suppr = fin de tâche
run "swaymsg -q '[app_id=\"plume-taches\"] focus'"
run "wtype -s 150 tache-test"; sleep 2
run "grim /out/2-recherche.png"
run "wtype -k Down"; sleep 1
run "grim /out/3-choisi.png"
run "wtype -k Delete"; sleep 4
pgrep -x tache-test >/dev/null && ko "tache-test toujours là après Fin de tâche" || ok "Fin de tâche (Suppr) a fermé tache-test"
run "grim /out/4-fin-de-tache.png"
run "wtype -k Escape"; sleep 1   # efface la recherche
# 5. Ctrl+N : créer une tâche
run "wtype -M ctrl -k n -m ctrl"; sleep 1
run "wtype -s 60 'touch /tmp/nouvelle-tache-ok'"; sleep 1
run "grim /out/5-nouvelle-tache.png"
run "wtype -k Return"; sleep 2
[ -f /tmp/nouvelle-tache-ok ] && ok "Créer une tâche (Ctrl+N) lance la commande" || ko "Créer une tâche n'a rien lancé"
# 6. Performances (Tab), et chaque ressource
run "wtype -k Tab"; sleep 3
run "grim /out/6-performances-processeur.png"
run "wtype -k Down"; sleep 2
run "grim /out/7-performances-memoire.png"
run "wtype -k Down"; sleep 2
run "grim /out/8-performances-disque.png"
# 7. Échap ferme l'appli
run "wtype -k Tab"; sleep 1
run "wtype -k Escape"; sleep 2
[ "$(fenetres)" = 0 ] && ok "Échap ferme le gestionnaire" || ko "Échap ne ferme pas"
[ $FAIL = 0 ] && echo "SUCCES" || { echo "--- sway.log"; tail -20 /tmp/sway.log; exit 1; }
