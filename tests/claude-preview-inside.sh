#!/bin/sh
set -eu
sed -i 's|^#\(.*community\)|\1|' /etc/apk/repositories
apk add -q gcc musl-dev make pkgconf wayland-dev wayland-protocols cairo-dev pango-dev libxkbcommon-dev \
	libvterm-dev libvterm sway grim font-dejavu font-jetbrains-mono dbus wtype procps wlr-protocols >/dev/null 2>&1
cp -r /term /buildterm && make -s -C /buildterm clean >/dev/null; make -s -C /buildterm >/dev/null && make -s -C /buildterm install PREFIX=/usr/local >/dev/null
ls -l /usr/local/bin/plume-term /usr/local/bin/plume-claude /usr/local/bin/plume-claude-etat
WLR=$(pkg-config --variable=pkgdatadir wlr-protocols)/unstable/wlr-virtual-pointer-unstable-v1.xml
mkdir -p /vp && cd /vp && wayland-scanner client-header "$WLR" wlr-virtual-pointer-unstable-v1-client-protocol.h \
	&& wayland-scanner private-code "$WLR" vp-protocol.c \
	&& gcc -O2 -I. -o /usr/local/bin/vpointer /tests/vpointer.c vp-protocol.c $(pkg-config --cflags --libs wayland-client) && cd /

# faux Claude Code : s'appelle « claude » (reconnu par plume-term) et appelle les hooks comme le vrai
cat > /usr/local/bin/claude <<'FAUX'
#!/bin/sh
E=plume-claude-etat
case "$*" in *--settings*claude-hud.json*) ;; *) echo "ÉCHEC : plume-claude n'a pas passé --settings ($*)"; sleep 30 ;; esac
echo '{"hook_event_name":"SessionStart"}' | $E pret
printf '\033[1;35m✻ Claude Code\033[0m (faux, pour le test)  %s\n\n> ' "$*"
read -r demande
printf '{"hook_event_name":"UserPromptSubmit","prompt":"%s"}' "$demande" | $E analyse
i=0; while [ $i -lt 40 ]; do printf '\r· Réflexion… %d' $i; i=$((i+1)); sleep 0.1; done; echo
echo '{"tool_name":"Bash","tool_input":{"command":"du -sh ~/Documents ~/Images","description":"Taille"}}' | $E outil
echo "● Bash(du -sh ~/Documents ~/Images)"; sleep 4
echo '{"message":"Claude needs your permission to use Bash"}' | $E notif
echo "  Autoriser ? 1. Oui  2. Non"; sleep 4
echo '{"tool_name":"Bash"}' | $E analyse
i=0; while [ $i -lt 400 ]; do echo "Ligne $i de la réponse : Plume est une distro légère, bureau HUD natif en C, Wayland, sway."; i=$((i+1)); sleep 0.015; done
echo '{}' | $E pret
printf '\n> '
read -r x
FAUX
chmod +x /usr/local/bin/claude

adduser -D esomnard >/dev/null 2>&1 || true
H=/home/esomnard
mkdir -p $H/Documents $H/Images && chown -R esomnard $H
cat > /tmp/sway.conf <<'CONF'
output HEADLESS-1 resolution 1600x900
output * bg #02060b solid_color
default_border none
gaps inner 0
CONF
export XDG_RUNTIME_DIR=/tmp/rt && mkdir -pm700 $XDG_RUNTIME_DIR && chown esomnard $XDG_RUNTIME_DIR
U="export HOME=$H XDG_RUNTIME_DIR=$XDG_RUNTIME_DIR SHELL=/bin/ash LANG=fr_FR.UTF-8; cd"
su esomnard -s /bin/sh -c "$U; WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1 dbus-run-session sway -c /tmp/sway.conf > /tmp/sway.log 2>&1 &"
sleep 4
W="$U; export WAYLAND_DISPLAY=wayland-1 SWAYSOCK=\$(ls $XDG_RUNTIME_DIR/sway-ipc.*.sock)"
run() { su esomnard -s /bin/sh -c "$W; $*"; }
shot() { run "grim /out/$1.png"; echo "  $1"; }

run "plume-term --hud > /tmp/term.log 2>&1 &"
sleep 3
shot 1-veille
echo "== clic sur l'orbe : plume-claude dans un nouvel onglet"
run "vpointer 1600 900 click 1430 230 left"
sleep 3
shot 2-pret
ls $XDG_RUNTIME_DIR
# un seul clavier virtuel : la demande puis Entrée
run "wtype -d 90 'Combien de place prennent mes documents et mes images ?' -s 300 -k Return &"
sleep 1.6
shot 3-ecoute
sleep 4.6
sleep 2;   shot 4-analyse
sleep 4;   shot 5-outil
sleep 4;   shot 6-autorisation
sleep 2.5; shot 7-reponse
sleep 7;   shot 8-fini
echo "== CPU de plume-term sur 10 s, Claude prêt (l'orbe respire)"
pid=$(pgrep -x plume-term)
t0=$(awk '{print $14+$15}' /proc/$pid/stat); sleep 10; t1=$(awk '{print $14+$15}' /proc/$pid/stat)
echo "  $(( (t1 - t0) )) centièmes de s de CPU en 10 s ($(( (t1 - t0) / 10 )) % d'un cœur), RSS $(awk '/VmRSS/{print $2}' /proc/$pid/status) Ko"
echo "== sortie de Claude : l'orbe repasse en veille"
run "wtype -k Return"
sleep 3
shot 9-veille-apres
ls $XDG_RUNTIME_DIR
cat /tmp/term.log
