#!/bin/sh
# (voir systeme-preview.sh) — une partie par conteneur
set -eu
PARTIE=$1
install -Dm755 /src/void/xbps-patient /usr/lib/plume/xbps-patient
[ "$PARTIE" = maj ] || { install -m755 /src/void/xbps-patient /usr/local/bin/xbps-install; export PLUME_ESSAIS=20; }   # insiste quand le réseau coupe
if ! command -v sway >/dev/null || ! command -v cliphist >/dev/null; then
	xbps-install -Syu xbps >/dev/null 2>&1
	xbps-install -Sy gcc make pkg-config wayland-devel wayland-protocols cairo-devel pango-devel libxkbcommon-devel librsvg-devel \
		sway grim wtype jq foot dbus dejavu-fonts-ttf noto-fonts-emoji procps-ng python3-gobject gtk+3 gtk-layer-shell gtksourceview4 \
		yad fuzzel mako libnotify cliphist wl-clipboard cldr-emoji-annotation unicode-emoji sudo xdg-utils shared-mime-info \
		pcmanfm imv mpv zathura pciutils papirus-icon-theme pam-devel fprintd polkit nftables upower umockdev >/dev/null 2>&1
fi
setcap -r /usr/bin/sway 2>/dev/null || true
S=/src/void
rm -f /tmp/*.log
if ! locale -a | grep -qi "fr_FR.utf"; then
	sed -i "s/^#\s*\(fr_FR.UTF-8\)/\1/" /etc/default/libc-locales && xbps-reconfigure -f glibc-locales >/dev/null 2>&1
fi
CF="-DPLUME_PASTILLES -DPLUME_VOID"
cp -r $S /v
make -s -C /v/systeme install PREFIX=/usr
make -s -C /v/accessoires install PREFIX=/usr
make -s -C /v/centre install PREFIX=/usr
for s in plume-presse-papiers plume-emojis plume-ouvrir plume-notifications plume-touches plume-ecrans; do install -m755 $S/rootfs/etc/plume/conf/$s /usr/bin/$s; done
for s in plume-batterie plume-veille plume-temps; do install -m755 $S/rootfs/etc/plume/conf/$s /usr/bin/$s; done
install -m755 /src/rootfs/etc/plume/conf/plume-parefeu /usr/bin/plume-parefeu
install -Dm644 -t /usr/share/icons/hicolor/scalable/apps $S/icones/*.svg
install -m644 $S/plume-presse-papiers.desktop $S/plume-emojis.desktop $S/plume-ouvrir.desktop $S/plume-notifications.desktop /usr/share/applications/
install -Dm644 $S/rootfs/etc/xdg/mimeapps.list /etc/xdg/mimeapps.list
[ "$PARTIE" != centre ] || python3 $S/accessoires/emojis.py /usr/share/plume/emojis.txt >/dev/null
update-desktop-database -q 2>/dev/null || true
WLR=/out/wlr-virtual-pointer-unstable-v1.xml
mkdir -p /vp && cd /vp && wayland-scanner client-header "$WLR" wlr-virtual-pointer-unstable-v1-client-protocol.h &&
	wayland-scanner private-code "$WLR" vp-protocol.c &&
	gcc -O2 -I. -o /usr/local/bin/vpointer /src/tests/vpointer.c vp-protocol.c $(pkg-config --cflags --libs wayland-client) && cd /
[ "$PARTIE" != lanceur ] || { cp -r /src/lanceur /bl && make -s -C /bl clean >/dev/null; make -s -C /bl WLR_PROTOCOLS=$S/protocoles CPPFLAGS="$CF" >/dev/null 2>&1 && make -s -C /bl install PREFIX=/usr >/dev/null; }
case "$PARTIE" in energie | maj) make -s -C /v/alimentation WLR_PROTOCOLS=$S/protocoles 2>&1 | grep -E "warning|error" || true; make -s -C /v/alimentation install PREFIX=/usr >/dev/null ;; esac
[ "$PARTIE" != maj ] || { cp -r /src/logitheque /bg && make -s -C /bg clean >/dev/null; make -s -C /bg CPPFLAGS="$CF" 2>&1 | grep -E "warning|error" || true; make -s -C /bg install PREFIX=/usr >/dev/null; install -m644 $S/catalogue.txt /usr/share/plume/logitheque.txt; }
[ "$PARTIE" != parametres ] || { make -s -C /v/parametres WLR_PROTOCOLS=$S/protocoles CPPFLAGS="$CF" 2>&1 | grep -E "main.c.*(warning|error)" || true; make -s -C /v/parametres install PREFIX=/usr >/dev/null; }
case "$PARTIE" in vue | alertes | style | visio) cp -r /src/shell /bs; make -s -C /bs clean >/dev/null; make -s -C /bs WLR_PROTOCOLS=$S/protocoles CPPFLAGS="$CF" 2>&1 | grep -E "warning|error" || true; make -s -C /bs install PREFIX=/usr >/dev/null ;; esac
[ "$PARTIE" != empreinte ] || { cp -r /src/hud /bh && make -s -C /bh clean; make -s -C /bh 2>&1 | grep -E "warning|error" || true; make -s -C /bh install PREFIX=/usr >/dev/null
	sed -n 's/^printf \(.*\) > "$D\(\/etc\/pam.d\/plume-hud[a-z-]*\)"$/printf \1 > \2/p' /src/void/depot-inside.sh | sh; }   # les règles PAM livrées
getent group _seatd >/dev/null || groupadd _seatd
useradd -m -G wheel esomnard
echo 'esomnard:motdepasse' | chpasswd -c SHA512
echo '%wheel ALL=(ALL:ALL) ALL' > /etc/sudoers.d/essai && chmod 440 /etc/sudoers.d/essai
export XDG_RUNTIME_DIR=/tmp/rt && mkdir -pm700 $XDG_RUNTIME_DIR && chown esomnard $XDG_RUNTIME_DIR
install -m440 $S/rootfs/etc/sudoers.d/plume-seance /etc/sudoers.d/plume-seance
# fuzzel se ferme quand le clavier change, et chaque wtype est un nouveau clavier
mkdir -p /home/esomnard/.config && cp -r /src/rootfs/etc/skel/.config/fuzzel /src/rootfs/etc/skel/.config/mako /home/esomnard/.config/ &&
	sed -i 's/^\[main\]/&\nexit-on-keyboard-focus-loss=no/' /home/esomnard/.config/fuzzel/fuzzel.ini && chown -R esomnard /home/esomnard/.config
cat > /tmp/sway.conf <<'C'
output HEADLESS-1 resolution 1280x800
output * bg #02060b solid_color
default_border none
set $mod Mod4
include ~/.config/sway/entrees.conf
C
grep -E '^(bindsym --no-warn \$mod\+Tab |bindgesture |bindsym --no-warn \$mod\+(c|v|semicolon|period) |exec plume-(presse-papiers|alarmes)|for_window .app_id="\^plume-\(sonnerie)' $S/rootfs/etc/sway/config.d/50-plume-void.conf >> /tmp/sway.conf
ECRANS=1; case "$PARTIE" in touches | ecrans) [ "$PARTIE" = touches ] || ECRANS=2; grep -E 'exec plume-(touches|ecrans)|playerctld' $S/rootfs/etc/sway/config.d/50-plume-void.conf >> /tmp/sway.conf ;; esac
if [ "$PARTIE" = style ]; then   # les vrais raccourcis, et la barre relancée par sway comme dans une session
	ECRANS=2
	install -m755 -t /usr/bin $S/rootfs/etc/plume/conf/plume-aimant $S/rootfs/etc/plume/conf/plume-style $S/rootfs/etc/plume/conf/plume-raccourcis
	{ echo 'output HEADLESS-1 position 0 0'; echo 'output HEADLESS-2 resolution 1280x800 position 1280 0'; echo 'set $menu plume-menu'; echo 'set $lock touch /tmp/verrou'
		grep -E '^bindsym \$mod\+(Shift\+)?(Left|Right|Up|Down|d|a|r) ' /src/rootfs/etc/skel/.config/sway/config
		grep -E 'plume-(aimant|style|parametres|taches|nuit)$|plume-aimant-|plume-style |^for_window \[all\]|^bindsym .*\$mod\+l ' $S/rootfs/etc/sway/config.d/50-plume-void.conf
		printf 'mode "resize" {\n bindsym Escape mode "default"\n}\nbar {\n swaybar_command plume-shell\n}\n'; } >> /tmp/sway.conf
fi
[ "$PARTIE" != visio ] || grep '^for_window \[all\]' $S/rootfs/etc/sway/config.d/50-plume-void.conf >> /tmp/sway.conf   # fenêtres libres, comme dans Plume
U="export HOME=/home/esomnard XDG_RUNTIME_DIR=$XDG_RUNTIME_DIR LANG=fr_FR.UTF-8 XDG_CURRENT_DESKTOP=sway GTK_USE_PORTAL=0; cd"
su esomnard -s /bin/sh -c "$U; WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=$ECRANS WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1 dbus-run-session sh -c 'echo \$DBUS_SESSION_BUS_ADDRESS > /tmp/bus; exec sway -c /tmp/sway.conf' > /tmp/sway.log 2>&1 &"
FAIL=0
W="$U; export WAYLAND_DISPLAY=wayland-1 DBUS_SESSION_BUS_ADDRESS=\$(cat /tmp/bus) SWAYSOCK=\$(ls $XDG_RUNTIME_DIR/sway-ipc.*.sock)"
run() { su esomnard -s /bin/sh -c "$W; $*"; }
ok() { echo "OK  $*"; }
ko() { echo "ÉCHEC  $*"; FAIL=1; }
att() { # att SECONDES commande… : attend que ce soit vrai
	n=$(($1 * 5)); shift
	while [ $n -gt 0 ]; do "$@" >/dev/null 2>&1 && return 0; sleep 0.2; n=$((n - 1)); done
	return 1
}
arbre() { run "swaymsg -t get_tree"; }
a_fenetre() { arbre | jq -e --arg i "$1" '[.. | objects | select(.app_id? == $i)] | length > 0'; }
sans_fenetre() { ! a_fenetre "$1"; }
reduite() { arbre | jq -e --arg i "$1" '[.. | objects | select(.name? == "__i3_scratch") | .. | objects | select(.app_id? == $i)] | length > 0'; }
plein() { arbre | jq -e --arg i "$1" '[.. | objects | select(.app_id? == $i and .fullscreen_mode == 1)] | length > 0'; }
pas_plein() { ! plein "$1"; }
titre() { arbre | jq -e --arg i "$1" --arg t "$2" '[.. | objects | select(.app_id? == $i and .name == $t)] | length > 0'; }
centre_ouvert() { pgrep -f "python3 /usr/bin/plume-centre"; }   # sway ne liste pas les panneaux (layer-shell)
centre_pret() { # processus là, puis panneau dessiné : l'image de l'écran a changé
	centre_ouvert && run "grim -g '1000,0 200x300' /tmp/a.png" && [ "$(cksum < /tmp/a.png)" != "$(cksum < /tmp/fond.png)" ]
}
centre_ferme() { ! centre_ouvert; }
photo() { sleep 0.6; run "grim /out/$PARTIE-$1.png"; }
clic() { run "vpointer 1280 800 click $1 $2 ${3:-left}"; }
rect() { arbre | jq -r --arg i "$1" 'first(.. | objects | select(.app_id? == $i)) | .rect | "\(.x) \(.y) \(.width) \(.height)"'; }
clic_dans() { set -- "$2" "$3" $(rect "$1"); clic $(($3 + $1)) $(($4 + $2)); }              # depuis le coin en haut à gauche
clic_coin() { set -- "$2" "$3" $(rect "$1"); clic $(($3 + $5 - $1)) $(($4 + $6 - $2)); }    # depuis le coin en bas à droite
att 15 test -s /tmp/bus && att 15 run "swaymsg -t get_version" || { ko "sway ne démarre pas"; cat /tmp/sway.log; exit 1; }

# les trois pastilles : jaune = réduire, verte = plein écran, rouge = fermer (la fenêtre occupe tout l'écran)
PASTILLES="18 39 60 23"   # rouge, jaune, verte, hauteur (fenêtres GTK ; dans les applis en C : 34 54 74 32)
pastilles() { # pastilles APP_ID COMMANDE…
	read -r rouge jaune verte haut <<-P
		$PASTILLES
	P
	i=$1; shift
	run "$* > /tmp/$i.log 2>&1 &"
	att 15 a_fenetre "$i" || { ko "$i : pas de fenêtre"; cat "/tmp/$i.log"; return; }
	sleep 1.5
	photo "$i"
	clic_dans "$i" $verte $haut; att 5 plein "$i" && ok "$i : pastille verte = plein écran" || ko "$i : la verte ne met pas en plein écran"
	clic_dans "$i" $verte $haut; att 5 pas_plein "$i" && ok "$i : pastille verte, encore = retour" || ko "$i : reste en plein écran"
	clic_dans "$i" $jaune $haut; att 5 reduite "$i" && ok "$i : pastille jaune = réduire" || ko "$i : la jaune ne réduit pas"
	run "swaymsg -q '[app_id=\"$i\"] scratchpad show, floating disable'" || true; sleep 1
	clic_dans "$i" $rouge $haut; att 5 sans_fenetre "$i" && ok "$i : pastille rouge = fermer" || ko "$i : la rouge ne ferme pas"
}
. "/src/tests/systeme-preview/$PARTIE.sh"
grep -hE "Traceback|Error:|CRITICAL" /tmp/*.log | grep -vE "playerctl-WARNING|Document portal fuse" | sort | uniq -c > /tmp/erreurs || true
[ ! -s /tmp/erreurs ] || { ko "erreurs dans les journaux :"; cat /tmp/erreurs; grep -h -A12 Traceback /tmp/*.log | head -60 || true; }
[ $FAIL = 0 ] && echo "SUCCÈS ($PARTIE)" || exit 1
