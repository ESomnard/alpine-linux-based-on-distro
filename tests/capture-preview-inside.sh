#!/bin/sh
# (voir capture-preview.sh) — une partie par conteneur : photo, delai, video, texte
set -eu
PARTIE=$1
command -v wf-recorder >/dev/null && command -v tesseract-ocr >/dev/null && command -v sway >/dev/null || { xbps-install -Syu xbps >/dev/null 2>&1
xbps-install -Sy gcc make pkg-config wayland-devel wayland-protocols cairo-devel pango-devel \
	libxkbcommon-devel sway grim wtype jq foot dbus dejavu-fonts-ttf procps-ng wf-recorder wl-clipboard \
	mako libnotify xdg-user-dirs ffmpeg file curl imv tesseract-ocr tesseract-ocr-fra >/dev/null 2>&1; }
setcap -r /usr/bin/sway 2>/dev/null || true
cp -r /void/capture /b && make -s -C /b clean >/dev/null; make -s -C /b WLR_PROTOCOLS=/void/protocoles 2>&1 | grep -iE 'warning|error' || true
make -s -C /b install PREFIX=/usr WLR_PROTOCOLS=/void/protocoles >/dev/null
WLR=/tmp/wlr-virtual-pointer-unstable-v1.xml
curl -fsSL -o $WLR https://gitlab.freedesktop.org/wlroots/wlr-protocols/-/raw/master/unstable/wlr-virtual-pointer-unstable-v1.xml
mkdir -p /vp && cd /vp && wayland-scanner client-header "$WLR" wlr-virtual-pointer-unstable-v1-client-protocol.h \
	&& wayland-scanner private-code "$WLR" vp-protocol.c \
	&& gcc -O2 -I. -o /usr/bin/vpointer /tests/vpointer.c vp-protocol.c $(pkg-config --cflags --libs wayland-client) && cd /
useradd -m esomnard
H=/home/esomnard
su esomnard -s /bin/sh -c "mkdir -p $H/Images $H/Vidéos && cd && LANG=fr_FR.UTF-8 xdg-user-dirs-update" || true
export XDG_RUNTIME_DIR=/tmp/rt && mkdir -pm700 $XDG_RUNTIME_DIR && chown esomnard $XDG_RUNTIME_DIR
# les raccourcis tels que livrés dans Plume Void (50-plume-void.conf)
{ printf 'set $mod Mod4\noutput HEADLESS-1 resolution 1280x800\noutput * bg #1d3b5a solid_color\ndefault_border pixel 2\nexec mako\n'
  grep 'plume-capture' /void/rootfs/etc/sway/config.d/50-plume-void.conf | grep '^bindsym'; } > /tmp/sway.conf
cat /tmp/sway.conf | tail -6
U="export HOME=$H XDG_RUNTIME_DIR=$XDG_RUNTIME_DIR LANG=fr_FR.UTF-8 PLUME_CAPTURE_DEBUG=1; cd"
su esomnard -s /bin/sh -c "$U; WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1 dbus-run-session sway -c /tmp/sway.conf > /tmp/sway.log 2>&1 &"
sleep 4
W="$U; export WAYLAND_DISPLAY=wayland-1 SWAYSOCK=\$(ls $XDG_RUNTIME_DIR/sway-ipc.*.sock)"
run() { su esomnard -s /bin/sh -c "$W; $*"; }
ok() { echo "OK  $*"; }
ko() { echo "ÉCHEC  $*"; FAIL=1; }
FAIL=0
shot() { run "grim /out/$1.png"; }
CAP="$(run 'xdg-user-dir PICTURES')/Captures d'écran"
VID="$(run 'xdg-user-dir VIDEOS')/Enregistrements d'écran"
echo "dossiers : $CAP · $VID"
nb() { ls "$1" 2>/dev/null | wc -l; }
dernier() { ls -t "$1"/* 2>/dev/null | head -n 1; }
taille() { file "$1" | grep -o '[0-9]* x [0-9]*'; }
# centre d'un bouton (dernière position dessinée, écrite dans le journal de sway)
bouton() { grep "^bouton $1 " /tmp/sway.log | tail -n 1 | cut -d' ' -f3-; }
enreg() { grep "^enreg $1 " /tmp/sway.log | tail -n 1 | cut -d' ' -f3-; }
vp() { run "vpointer 1280 800 $*"; }
ouvert() { pgrep -x plume-capture >/dev/null; }

# deux fenêtres côte à côte, du texte dedans
run "foot -a gauche sh -c 'ls -la /usr/bin | head -40; sleep 999' > /dev/null 2>&1 &"
run "foot -a droite sh -c 'echo Plume Linux; uname -a; sleep 999' > /dev/null 2>&1 &"
sleep 3

photo() {
echo "== 1. Impr écran : rectangle"
run "wtype -k Print"; sleep 2
ouvert && ok "Impr écran ouvre la barre de capture" || ko "pas de plume-capture"
shot 1-barre
vp "drag 200 250 760 560 left 2500" &
sleep 1.6; shot 2-selection; wait
sleep 2
f=$(dernier "$CAP")
[ -n "$f" ] && ok "capture enregistrée : $(basename "$f") ($(taille "$f"))" || ko "pas de fichier dans Captures d'écran"
run "wl-paste -l" | grep -q image/png && ok "capture copiée dans le presse-papiers (image/png)" || ko "presse-papiers vide"
ouvert && ko "plume-capture toujours ouvert" || ok "la barre se referme après la capture"
shot 3-notification
pgrep -x mako >/dev/null && ok "mako (notifications) tourne" || ko "mako absent"
run "swaymsg -q exec 'makoctl list > /tmp/mako-liste.txt 2>&1'" || true; sleep 1
if grep -q "Capture d'écran" /tmp/mako-liste.txt 2>/dev/null; then ok "notification affichée"; else
	ko "pas de notification"; cat /tmp/mako-liste.txt 2>/dev/null || true; pgrep -af notify || true
	grep -i "notif\|mako\|dbus" /tmp/sway.log | tail -5 || true; fi
sleep 5

echo "== 2. Fenêtre (bouton de la barre)"
run "wtype -k Print"; sleep 2
vp "click $(bouton 4)"; sleep 1
vp "move 1000 400"; sleep 1
shot 4-fenetre
n0=$(nb "$CAP")
vp "click 1000 400"; sleep 2
[ "$(nb "$CAP")" -gt "$n0" ] && ok "fenêtre capturée ($(taille "$(dernier "$CAP")"))" || ko "mode Fenêtre : rien"

echo "== 3. Forme libre (touche L)"
run "wtype -k Print"; sleep 2
run "wtype -s 300 l"; sleep 1
n0=$(nb "$CAP")
vp "trace 300 200 600 180 750 400 500 600 250 450 300 200"; sleep 2
f=$(dernier "$CAP")
[ "$(nb "$CAP")" -gt "$n0" ] && ok "forme libre capturée ($(taille "$f"))" || ko "forme libre : rien"
file "$f" | grep -q RGBA && ok "forme libre : fond transparent (RGBA)" || ko "forme libre sans transparence"
cp "$f" /out/forme-libre-resultat.png 2>/dev/null || true

echo "== 4. Plein écran (bouton) puis Win+Impr, Alt+Impr"
run "wtype -k Print"; sleep 2
n0=$(nb "$CAP")
vp "click $(bouton 5)"; sleep 2
[ "$(nb "$CAP")" -gt "$n0" ] && taille "$(dernier "$CAP")" | grep -q '1280 x 800' && ok "plein écran : 1280 × 800" || ko "plein écran"
sleep 1.1
n0=$(nb "$CAP")
run "wtype -M logo -k Print -m logo"; sleep 2
[ "$(nb "$CAP")" -gt "$n0" ] && ok "Win+Impr : tout l'écran ($(taille "$(dernier "$CAP")"))" || ko "Win+Impr"
sleep 1.1
n0=$(nb "$CAP")
run "wtype -M alt -k Print -m alt"; sleep 2
[ "$(nb "$CAP")" -gt "$n0" ] && ok "Alt+Impr : fenêtre active ($(taille "$(dernier "$CAP")"))" || ko "Alt+Impr"

}

delai() {
echo "== 5. Délai 3 s"
run "wtype -k Print"; sleep 2
vp "click $(bouton 7)"; sleep 0.5
shot 5-delai-choisi
sleep 2.5
shot 6-compte-a-rebours
sleep 3.5
ouvert && ok "après le délai, la barre revient" || ko "délai : plume-capture fermé"
shot 7-apres-delai
run "wtype -s 300 -k Escape"; sleep 1   # (la première touche se perdrait : ce clavier virtuel vient d'apparaître)
ouvert && ko "Échap ne ferme pas" || ok "Échap annule"

}

video() {
echo "== 6. Vidéo : Win+Maj+R, zone, bouton Arrêter"
run "wtype -M logo -M shift r -m shift -m logo"; sleep 2
shot 8-video-barre
vp "drag 320 260 960 620"; sleep 1
run "foot -a film sh -c 'for i in \$(seq 1 50); do echo ligne \$i; sleep 0.05; done; sleep 9' > /dev/null 2>&1 &"
sleep 3
shot 9-enregistrement
pgrep -x wf-recorder >/dev/null && ok "wf-recorder enregistre" || { ko "wf-recorder ne tourne pas"; cat $XDG_RUNTIME_DIR/plume-capture-wf.log || true; }
vp "click $(enreg 0)"; sleep 3
v=$(dernier "$VID")
if [ -n "$v" ] && [ -s "$v" ]; then
	ok "vidéo : $(basename "$v") — $(ffprobe -v error -select_streams v:0 -show_entries stream=width,height,duration -of csv=p=0 "$v")"
else ko "pas de vidéo"; cat $XDG_RUNTIME_DIR/plume-capture-wf.log || true; fi
shot 10-video-notification
sleep 5

echo "== 7. Vidéo plein écran, arrêt par Impr écran"
run "wtype -M logo -M shift r -m shift -m logo"; sleep 2
n0=$(nb "$VID")
vp "click $(bouton 5)"; sleep 1
vp "click 640 400"; sleep 3
pgrep -x wf-recorder >/dev/null && ok "enregistrement plein écran" || ko "pas d'enregistrement plein écran"
shot 11-enregistrement-ecran
run "wtype -k Print"; sleep 3
pgrep -x wf-recorder >/dev/null && ko "Impr écran n'arrête pas" || ok "Impr écran arrête l'enregistrement"
[ "$(nb "$VID")" -gt "$n0" ] && ok "vidéo plein écran : $(ffprobe -v error -select_streams v:0 -show_entries stream=width,height -of csv=p=0 "$(dernier "$VID")")" || ko "pas de 2e vidéo"

}

texte() {
echo "== 8. Texte d'une zone (Win+Maj+T, Tesseract)"
run "swaymsg -q '[app_id=.*] kill'"; sleep 1
cat > /tmp/lettre.txt <<'T'
Facture n° 2026-0457 du 12 décembre
Montant à régler : 1 284,50 € avant le 15 janvier
Merci d'écrire à l'adresse ci-dessous, même en été.
T
# trois fois le même texte : clair sur sombre (terminal), sombre sur clair, et en image comme un document numérisé
essai() { # essai NOM COMMANDE… : ouvre, choisit toute la zone, compare
	nom=$1; shift
	run "$* > /dev/null 2>&1 &"; sleep 2.5
	run "printf rien | wl-copy"
	n0=$(nb "$CAP")
	run "wtype -M logo -M shift t -m shift -m logo"; sleep 2
	shot "12-texte-$nom"
	vp "drag 20 120 1260 780"
	n=0; while ouvert && [ $n -lt 50 ]; do sleep 0.2; n=$((n + 1)); done; sleep 0.5
	run "wl-paste -n" > "/tmp/lu-$nom.txt"
	L=$(tr '\n' ' ' < "/tmp/lu-$nom.txt")
	case "$L" in
	*"2026-0457 du 12 décembre"*"régler"*"284,50"*"janvier"*"écrire à"*"même en été"*) ok "$nom : texte lu et copié, accents compris" ;;
	*) ko "$nom : mal lu"; cat "/tmp/lu-$nom.txt" ;;
	esac
	[ "$(nb "$CAP")" = "$n0" ] && [ ! -e $XDG_RUNTIME_DIR/plume-capture-texte.png ] && ok "$nom : aucun fichier laissé" || ko "$nom : un fichier est resté"
	run "swaymsg -q '[app_id=.*] kill'"; sleep 1
}
essai sombre "foot -a lettre -o main.pad=30x150 sh -c 'cat /tmp/lettre.txt; sleep 99'"
essai clair "foot -a lettre -o main.pad=30x150 -o colors.background=ffffff -o colors.foreground=202020 -o main.font=DejaVuSans:size=12 sh -c 'cat /tmp/lettre.txt; sleep 99'"
ffmpeg -v error -y -f lavfi -i color=white:s=1280x800 -vf "drawtext=fontfile=/usr/share/fonts/TTF/DejaVuSerif.ttf:textfile=/tmp/lettre.txt:fontsize=26:fontcolor=0x303030:x=90:y=260:line_spacing=14,rotate=0.008:fillcolor=white,noise=alls=12" -frames:v 1 /tmp/lettre.png && chmod 644 /tmp/lettre.png
essai image "imv -f /tmp/lettre.png"
run "foot -a vide sh -c 'sleep 99' > /dev/null 2>&1 &"; sleep 2
run "printf avant | wl-copy; wtype -M logo -M shift t -m shift -m logo"; sleep 2
vp "drag 700 500 900 600"; sleep 4
[ "$(run 'wl-paste -n')" = avant ] && ok "zone vide : le presse-papiers n'est pas touché" || ko "zone vide : [$(run 'wl-paste -n')]"
shot 13-texte-vide
}

$PARTIE
[ $FAIL = 0 ] && echo "SUCCES ($PARTIE)" || { echo "--- sway.log"; grep -v '^bouton\|^enreg' /tmp/sway.log | tail -30; exit 1; }
