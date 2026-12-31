# touches spéciales : volume, micro, luminosité, clavier éclairé, lecture (vrai PipeWire, vrai mpv) ; puis 2e écran
P="pipewire wireplumber playerctl mpv-mpris wl-mirror swaylock mesa-dri ffmpeg"
command -v wl-mirror >/dev/null || xbps-install -Sy $P >/dev/null 2>&1 || ko "paquets : $P"
mkdir -p /etc/mpv/scripts && ln -sf /usr/lib/mpv-mpris/mpris.so /etc/mpv/scripts/
# luminosité : faux écran de portable (0 à 1000) et faux clavier éclairé (0 à 3)
mkdir -p /tmp/leds/asus::kbd_backlight && echo 500 > /tmp/ecran && echo 1 > /tmp/leds.v && chmod 666 /tmp/ecran /tmp/leds.v
cat > /usr/local/bin/brightnessctl <<'S'
#!/bin/sh
f=/tmp/ecran max=1000 min=0 m=
while :; do case "$1" in -q) ;; -c) shift ;; -d) shift; f=/tmp/leds.v max=3 ;; -n*) min=${1#-n} ;; -m) m=1 ;; *) break ;; esac; shift; done
v=$(cat $f)
case "${1:-}" in
m) echo $max ;; g) echo "$v" ;;
set) case "$2" in *%+) v=$((v + ${2%\%+} * max / 100)) ;; *%-) v=$((v - ${2%\%-} * max / 100)) ;; *) v=$2 ;; esac
	[ $v -le $max ] || v=$max; [ $v -ge $min ] || v=$min; echo $v > $f ;;
*) [ -z "$m" ] || echo "faux,backlight,$v,$((v * 100 / max))%,$max" ;;
esac
S
chmod 755 /usr/local/bin/brightnessctl
mkdir -p /tmp/radios/rfkill0 /tmp/radios/rfkill1 && for r in 0 1; do echo 1 > /tmp/radios/rfkill$r/soft; echo 0 > /tmp/radios/rfkill$r/hard; done; echo wlan > /tmp/radios/rfkill0/type; echo bluetooth > /tmp/radios/rfkill1/type
for i in 1 2; do ffmpeg -loglevel error -y -f lavfi -i "sine=440:duration=90" -metadata title="Chanson $i" -metadata artist="Groupe de l’essai" /tmp/$i.flac; done; chmod 644 /tmp/*.flac

run "plume-notifications --preparer > /tmp/prep.log 2>&1" || true; run "mako > /tmp/mako.log 2>&1 &"
run "pipewire > /tmp/son1 2>&1 &"; sleep 0.7; run "wireplumber > /tmp/son2 2>&1 &"; sleep 1.5
run "pw-cli create-node adapter '{ factory.name=support.null-audio-sink node.name=hp media.class=Audio/Sink object.linger=true audio.position=[FL FR] }'; pw-cli create-node adapter '{ factory.name=support.null-audio-sink node.name=mic media.class=Audio/Source/Virtual object.linger=true audio.position=[MONO] }'" >/dev/null
sleep 1; run "wpctl set-volume @DEFAULT_AUDIO_SINK@ 0.50 2>/dev/null"
touche() { run "wtype -s 300 $*"; }
lit() { run "makoctl list" | grep -qF "$1"; }
repere() { att 4 lit "$1" && ok "$2" || { ko "$2 (attendu : $1)"; run "makoctl list"; }; }
vol() { run "wpctl get-volume @DEFAULT_AUDIO_SINK@ 2>/dev/null" | grep -qx "Volume: $1"; }

touche -k XF86AudioRaiseVolume; repere "Volume  55 %" "volume + : repère affiché"; vol 0.55 && ok "volume + : son réglé" || ko "volume"
photo volume
touche -k XF86AudioLowerVolume; touche -k XF86AudioLowerVolume; repere "Volume  45 %" "volume − deux fois : un seul repère, à jour"
[ "$(run "makoctl list" | grep -c "^Notification")" = 1 ] && ok "les repères se remplacent" || ko "repères empilés"
touche -k XF86AudioMute; repere "Son coupé" "muet"; touche -k XF86AudioRaiseVolume; repere "Volume  50 %" "volume + remet le son"
touche -k XF86AudioMicMute; repere "Micro coupé" "micro coupé"; touche -k XF86AudioMicMute; repere "Micro activé" "micro remis"
touche -k XF86MonBrightnessUp; repere "Luminosité  55 %" "luminosité +"
echo 20 > /tmp/ecran; touche -k XF86MonBrightnessDown; repere "Luminosité  1 %" "luminosité − : jamais tout noir"
run "PLUME_LEDS=/tmp/leds plume-touches clavier +"; repere "Clavier éclairé  66 %" "clavier éclairé +"
run "PLUME_LEDS=/tmp/leds plume-touches clavier bascule"; repere "Clavier éclairé  0 %" "clavier éclairé : éteint"
run "PLUME_RADIOS=/tmp/radios plume-touches radio"; repere "Mode avion activé" "mode avion"; echo 0 > /tmp/radios/rfkill0/soft
run "PLUME_RADIOS=/tmp/radios plume-touches radio"; repere "Mode avion désactivé" "mode avion, fin"
run "PLUME_RADIOS=/tmp/radios plume-touches radio bluetooth"; repere "Bluetooth coupé" "touche Bluetooth"
rm -r /tmp/radios/rfkill1; ln -s /nulle-part /tmp/radios/rfkill1   # carte prêtée à un conteneur : illisible
run "PLUME_RADIOS=/tmp/radios plume-touches radio bluetooth"; repere "Pas de Bluetooth sur ce PC" "touche Bluetooth, sans Bluetooth"
run "PLUME_RADIOS=/tmp/radios plume-touches radio wlan"; repere "Wifi activé" "touche wifi, à côté d'une carte illisible"
touche -k XF86TouchpadToggle; repere "Aucun pavé tactile" "pavé tactile absent : dit"
touche -k XF86AudioPlay; repere "Aucune musique ni vidéo ouverte" "lecture sans lecteur : dit"
run "plume-notifications --silence on"; touche -k XF86AudioRaiseVolume; sleep 0.6; photo silence; run "makoctl list" | grep -qF "Volume  55" && ok "« ne pas déranger » : le repère reste" || ko "repère en mode silence"
run "plume-notifications --silence off"; sleep 2; run "makoctl history" | grep -q "Volume" && ko "repères dans l'historique" || ok "les repères n'encombrent pas les notifications"

# musique : touches, puis carte du centre de contrôle
statut() { run "playerctl status" | grep -qx "$1"; }
run "playerctld daemon > /dev/null 2>&1" || true
run "mpv --no-video --ao=null /tmp/1.flac /tmp/2.flac > /tmp/mpv.txt 2>&1 &"; att 10 statut Playing && ok "mpv répond (MPRIS)" || { ko "mpv sans MPRIS"; cat /tmp/mpv.txt; }
touche -k XF86AudioPlay; att 4 statut Paused && ok "touche lecture : pause" || ko "pause"; repere "❚❚  Chanson 1 — Groupe de l’essai" "le titre en pause"
touche -k XF86AudioPlay; att 4 statut Playing && ok "touche lecture : reprend" || ko "reprise"
touche -k XF86AudioNext; repere "▶  Chanson 2 — Groupe de l’essai" "touche suivant"; photo musique
run "swaylock -c 000000 > /tmp/lock.txt 2>&1 &"; sleep 1.5; touche -k XF86AudioPlay; att 4 statut Paused && ok "écran verrouillé : la touche marche" || ko "touche sur écran verrouillé"
v1=$(run "wpctl get-volume @DEFAULT_AUDIO_SINK@ 2>/dev/null"); touche -k XF86AudioLowerVolume; sleep 0.5; [ "$v1" != "$(run "wpctl get-volume @DEFAULT_AUDIO_SINK@ 2>/dev/null")" ] && ok "écran verrouillé : le volume aussi" || ko "volume sur écran verrouillé"
pkill -USR1 swaylock; sleep 0.7; touche -k XF86AudioPlay; att 4 statut Playing || ko "reprise après verrouillage"
run "makoctl dismiss -a"; run "plume-centre > /tmp/centre.log 2>&1 &"; att 15 centre_ouvert; sleep 3; photo centre
clic 1151 207; att 4 statut Paused && ok "centre de contrôle : bouton pause" || ko "bouton pause du centre"
clic 1209 207; sleep 1; clic 1093 207; att 4 statut Playing || true; sleep 3; photo centre-apres
