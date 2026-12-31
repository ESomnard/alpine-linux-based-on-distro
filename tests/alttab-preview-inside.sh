#!/bin/sh
set -eu
sed -i 's|^#\(.*community\)|\1|' /etc/apk/repositories
apk add -q gcc musl-dev make pkgconf wayland-dev wayland-protocols wlr-protocols cairo-dev pango-dev \
	libxkbcommon-dev sway grim foot font-dejavu font-jetbrains-mono dbus wtype jq >/dev/null 2>&1
cp -r /shell /b && make -s -C /b clean >/dev/null; make -s -C /b 2>&1 | grep -iE 'warning|error' || true
make -s -C /b install PREFIX=/usr/local >/dev/null
install -m755 /rootfs/etc/plume/conf/plume-bar /usr/local/bin/plume-bar
adduser -D esomnard >/dev/null 2>&1 || true
H=/home/esomnard
mkdir -p $H/.config/sway
# la config sway livrée, sans ce qui ne sert pas ici (son, veille, fond)
grep -vE '^exec |^exec_always|^output|^    timeout|^    before-sleep|^include' /rootfs/etc/skel/.config/sway/config \
	> $H/.config/sway/config
printf 'output HEADLESS-1 resolution 1280x800\noutput * bg #1d3b5a solid_color\n' >> $H/.config/sway/config
chown -R esomnard $H
export XDG_RUNTIME_DIR=/tmp/rt && mkdir -pm700 $XDG_RUNTIME_DIR && chown esomnard $XDG_RUNTIME_DIR
U="export HOME=$H XDG_RUNTIME_DIR=$XDG_RUNTIME_DIR; cd"
su esomnard -s /bin/sh -c "$U; WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1 dbus-run-session sway > /tmp/sway.log 2>&1 &"
sleep 4
W="$U; export WAYLAND_DISPLAY=wayland-1 SWAYSOCK=\$(ls $XDG_RUNTIME_DIR/sway-ipc.*.sock)"
run() { su esomnard -s /bin/sh -c "$W; $*"; }
FAIL=0
ok() { echo "OK  $*"; }
ko() { echo "ÉCHEC  $*"; FAIL=1; }
actif() { run "swaymsg -t get_tree" | jq -r '.. | objects | select(.focused == true) | .app_id // .name'; }
shot() { run "grim /out/$1.png"; }
pgrep -x plume-shell >/dev/null && ok "plume-shell tourne" || ko "plume-shell absent"

# une fenêtre sur le bureau 2, puis trois sur le bureau 1 : une, deux, trois (trois est active)
run "swaymsg 'workspace 2'" >/dev/null
run "foot -a quatre -T 'Sur le bureau 2' sh -c 'sleep 999' >/dev/null 2>&1 &"; sleep 1.5
run "swaymsg 'workspace 1'" >/dev/null
for n in une deux trois; do
	run "foot -a $n -T 'Fenêtre $n' sh -c 'echo fenêtre $n; sleep 999' >/dev/null 2>&1 &"
	sleep 1.5
done
echo "active : $(actif)"

echo "== 1. Alt + Tab rapide : la fenêtre d'avant"
run "wtype -M alt -k Tab -m alt"; sleep 0.05; shot 1-rapide; sleep 0.8
a=$(actif); [ "$a" = deux ] && ok "rapide : trois -> $a" || ko "rapide : attendu deux, obtenu $a"
run "wtype -M alt -k Tab -m alt"; sleep 0.8
a=$(actif); [ "$a" = trois ] && ok "encore : deux -> $a (aller-retour)" || ko "aller-retour : attendu trois, obtenu $a"

echo "== 2. Alt tenu, Tab trois fois : la liste, puis la 4e fenêtre (la plus ancienne)"
run "wtype -M alt -k Tab -s 400 -k Tab -s 300 -k Tab -s 1500 -m alt" &
sleep 1.4; shot 2-liste; wait
sleep 0.6
a=$(actif); [ "$a" = quatre ] && ok "Alt tenu + 3 Tab : $a (sur le bureau 2)" || ko "Alt tenu : attendu quatre, obtenu $a"
ws=$(run "swaymsg -t get_workspaces" | jq -r '.[] | select(.focused) | .name')
[ "$ws" = 2 ] && ok "on est passé au bureau 2" || ko "bureau $ws"

echo "== 3. Alt tenu, flèche droite puis Échap : rien ne change"
run "wtype -M alt -k Tab -s 400 -k Right -s 400 -k Escape -s 300 -m alt" &
sleep 0.9; shot 3-fleche; wait; sleep 0.6
a=$(actif); [ "$a" = quatre ] && ok "Échap : on reste sur $a" || ko "Échap : attendu quatre, obtenu $a"

echo "== 4. Alt tenu, Suppr : ferme la fenêtre choisie"
run "wtype -M alt -k Tab -s 400 -k Delete -s 900 -k Escape -m alt" &
sleep 1.1; shot 4-suppr; wait; sleep 0.8
n=$(run "swaymsg -t get_tree" | jq '[.. | objects | select(.pid?)] | length')
[ "$n" = 3 ] && ok "Suppr a fermé une fenêtre (il en reste $n)" || ko "fenêtres : $n (attendu 3)"
pgrep -x plume-shell >/dev/null && ok "plume-shell tourne toujours" || ko "plume-shell s'est arrêté"
grep -iE 'plume-shell|segfault' /tmp/sway.log | head -5 || true
[ "$FAIL" = 0 ] && echo "== TOUT EST OK" || { echo "== DES ÉCHECS"; exit 1; }
