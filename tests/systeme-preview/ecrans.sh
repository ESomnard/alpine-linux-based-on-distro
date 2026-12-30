# 2e écran ou vidéoprojecteur (Super + P) : dupliquer, étendre, un seul des deux ; puis l'autre écran débranché
command -v wl-mirror >/dev/null || xbps-install -Sy wl-mirror mesa-dri >/dev/null 2>&1 || ko "paquets"
run "plume-notifications --preparer > /tmp/prep.log 2>&1" || true; run "mako > /tmp/mako.log 2>&1 &"; sleep 1
lit() { run "makoctl list" | grep -qF "$1"; }
actifs() { [ "$(run "swaymsg -t get_outputs -r" | jq -r '[.[] | select(.active) | .name] | sort | join(" ")')" = "$1" ]; }
sans_miroir() { ! pgrep -x wl-mirror; }
menu() { run "wtype -s 300 -M logo -k p -m logo"; att 8 pgrep -x fuzzel || ko "Super + P : pas de menu"; sleep 1; }
choisir() { n=$1; while [ "$n" -gt 0 ]; do run "wtype -s 300 -k Down"; n=$((n - 1)); done; run "wtype -s 300 -k Return"; }
actifs "HEADLESS-1 HEADLESS-2" && ok "deux écrans branchés" || ko "écrans"
run "swaymsg -q focus output HEADLESS-1; foot -a repere-image sh -c 'printf \"\\033[41m\\033[2J\"; exec sleep 600' > /dev/null 2>&1 &"; att 10 a_fenetre repere-image; sleep 1
run "swaymsg -q '[app_id=repere-image] fullscreen enable'"; sleep 0.5
rouge() { run "grim -t ppm -s 0.05 -o HEADLESS-2 -" | python3 -c '
import sys
d = sys.stdin.buffer.read(); n = int(d.split(b"\n")[1].split()[0]) * int(d.split(b"\n")[1].split()[1]); p = d[-3 * n:]
sys.exit(0 if sum(1 for i in range(n) if p[3 * i] > 120 and p[3 * i + 1] < 90) > n * .2 else 1)'; }
! rouge && ok "au départ : le 2e écran montre autre chose" || ko "2e écran déjà rouge"
menu; photo menu; choisir 0
att 5 lit "la même image" && ok "le choix est affiché" || ko "repère du choix"
att 12 rouge && ok "Dupliquer : la même image sur le 2e écran" || { ko "dupliquer"; run "swaymsg -t get_tree" | jq -r '.. | objects | select(.app_id?) | "\(.app_id) plein=\(.fullscreen_mode)"'; }
photo double
run "swaymsg -t get_workspaces -r" | jq -e 'any(.[]; .focused and .output == "HEADLESS-1")' >/dev/null && ok "le clavier reste sur le premier écran" || ko "focus parti sur le 2e écran"
menu; choisir 1; att 5 sans_miroir && actifs "HEADLESS-1 HEADLESS-2" && ok "Étendre : bureau sur les deux" || ko "étendre"
run "swaymsg -q '[app_id=repere-image] fullscreen disable'"; run "plume-centre > /tmp/centre.log 2>&1 &"; att 15 centre_ouvert; sleep 2.5; photo tuile
run "vpointer 2560 800 click $((1280 + 980)) 112"; att 6 pgrep -x fuzzel && ok "centre de contrôle : tuile Projeter" || ko "tuile Projeter"; sleep 0.7
choisir 2; att 5 actifs "HEADLESS-1" && ok "Cet écran seulement" || ko "ici"
menu; choisir 3; att 5 actifs "HEADLESS-2" && ok "L'autre écran seulement" || ko "autre"
run "swaymsg -q output HEADLESS-2 unplug"; att 6 actifs "HEADLESS-1" && ok "dernier écran allumé débranché : celui du PC se rallume" || { ko "écran noir"; run "swaymsg -t get_outputs -r" | jq -c '.[] | [.name, .active]'; }
run "plume-ecrans --projeter"; att 4 lit "Aucun autre écran" && ok "un seul écran : c'est dit" || ko "un seul écran"
run "swaymsg -q create_output"; sleep 1; run "plume-ecrans --projeter dupliquer"; att 8 pgrep -x wl-mirror || ko "2e branchement"
n=$(run "swaymsg -t get_outputs -r" | jq -r 'first(.[].name | select(. != "HEADLESS-1"))'); run "swaymsg -q output $n unplug"; att 6 sans_miroir && ok "écran débranché pendant la copie : la copie s'arrête" || ko "copie restée à l'écran"
