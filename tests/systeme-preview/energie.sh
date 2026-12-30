# batterie, veille, capot, bouton marche, menu ⏻ et page « Énergie », avec une fausse batterie (la vraie veille : vm-energie-void.sh)
B=/tmp/bat; mkdir -p $B/AC $B/BAT0 $B/souris; echo Mains > $B/AC/type; echo 0 > $B/AC/online
echo Battery | tee $B/BAT0/type > $B/souris/type; echo Device > $B/souris/scope; echo 3 > $B/souris/capacity; echo Discharging > $B/souris/status
pile() { echo "$1" > $B/BAT0/capacity; echo "$2" > $B/BAT0/status; }
cat > /usr/local/bin/powerprofilesctl <<'F'
#!/bin/sh
P=/tmp/profil; [ -f $P ] || echo balanced > $P
case "$1" in set) echo "$2" > $P ;; get) cat $P ;; list) printf '* balanced:\n\n  power-saver:\n\n  performance:\n' ;; esac
F
printf '#!/bin/sh\necho "$*" >> /tmp/notes.log\n' > /usr/local/bin/notify-send
cat > /usr/local/bin/upower <<'F'
#!/bin/sh
printf '    state:               discharging\n    time to empty:       3,2 hours\n    percentage:          57%%\n'
F
printf '#!/bin/sh\n[ "$1" = -n ] && shift\nexec "$@"\n' > /usr/local/bin/sudo
cat > /usr/bin/plume-veille-prolongee <<'F'
#!/bin/sh
case "${1:-}" in "") [ -f /etc/plume/veille-prolongee ] && echo "Veille prolongée : ACTIVE (16 Go sur le disque)" || echo "Veille prolongée : INACTIVE" ;; *) echo "$*" >> /tmp/dodo.log ;; esac
F
cat > /usr/local/bin/plume-admin <<'F'
#!/bin/sh
echo "$*" >> /tmp/admin.log; [ "$2" = activer ] && touch /etc/plume/veille-prolongee; echo "Veille prolongée activée (16 Go réservés sur le disque)."
F
chmod 755 /usr/local/bin/* /usr/bin/plume-veille-prolongee; mkdir -p /etc/plume; chmod 777 /etc/plume; touch /tmp/dodo.log /tmp/notes.log; chmod 666 /tmp/dodo.log /tmp/notes.log
dodo() { [ "$(tail -1 /tmp/dodo.log)" = "$1" ]; }
note() { tail -1 /tmp/notes.log | grep -q "$1"; }

# ---- alertes : 20, 10 et 5 %, puis branché
pile 50 Discharging
run "PLUME_BATTERIES=$B plume-batterie --etat" | grep -qx 'Batterie : 50 %, sur batterie (3,2 heures)' && ok "état : niveau, temps restant" || { ko "état"; run "PLUME_BATTERIES=$B plume-batterie --etat"; }
run "PLUME_BATTERIES=$B plume-batterie --debranche" && ok "sur batterie (celle de la souris ne compte pas)" || ko "--debranche"
run "PLUME_BATTERIES=$B PLUME_PAUSE=0.5 PLUME_SURSIS=1.5 plume-batterie --surveiller > /tmp/batterie.log 2>&1 &"
sleep 1.5; [ ! -s /tmp/notes.log ] && ok "50 % : rien à dire" || ko "alerte à 50 %"
pile 19 Discharging; att 5 note "19 %" && [ "$(cat /tmp/profil)" = power-saver ] && ok "19 % : prévient, mode économie" || { ko "alerte à 19 %"; cat /tmp/notes.log /tmp/batterie.log; }
pile 9 Discharging; att 5 note "faible : 9 %" && ok "9 % : prévient" || ko "alerte à 9 %"
pile 4 Discharging; att 5 note "presque vide : 4 %" && att 6 dodo veille && ok "4 % : prévient, puis met en veille" || { ko "4 %"; cat /tmp/notes.log /tmp/dodo.log; }
sleep 1.5; [ "$(wc -l < /tmp/dodo.log)" = 1 ] && ok "une seule mise en veille" || ko "$(wc -l < /tmp/dodo.log) mises en veille"
pile 30 Charging; att 5 note "branché" && [ "$(cat /tmp/profil)" = balanced ] && ok "branché : le dit, mode d'avant remis" || ko "branché"
[ "$(wc -l < /tmp/notes.log)" = 4 ] && ok "chaque alerte dite une seule fois" || { ko "alertes répétées"; cat /tmp/notes.log; }

# batterie usée : illisible, ou « en décharge » à 0 % alors que le PC est branché
echo 1 > $B/AC/online; pile 0 Discharging; sleep 1.5; rm $B/BAT0/capacity; sleep 1.5; echo 0 > $B/AC/online; sleep 1.5
[ "$(wc -l < /tmp/notes.log)" = 4 ] && [ "$(wc -l < /tmp/dodo.log)" = 1 ] && pgrep -f "plume-batterie --surveiller" >/dev/null && ok "batterie usée : pas de fausse alerte" || { ko "batterie usée"; cat /tmp/notes.log; }
pile 30 Charging

# ---- personne devant le PC
: > /tmp/dodo.log
run "PLUME_BATTERIES=$B timeout 2 plume-veille --inactif" || true; [ ! -s /tmp/dodo.log ] && ok "inactif mais branché : pas de veille" || ko "veille alors que branché"
pile 60 Discharging; run "PLUME_BATTERIES=$B timeout 5 plume-veille --inactif" && dodo veille && ok "inactif sur batterie : veille" || ko "inactif"

# ---- capot
CAPOT="PLUME_ECRAN_INTERNE='^HEADLESS-1\$' PLUME_CAPOT=/tmp/capot plume-veille capot"
allume() { run "swaymsg -t get_outputs -r" | jq -e --arg n "$1" 'any(.[]; .name == $n and .active)'; }
eteint() { ! allume "$1"; }
capot() { echo "state:      $1" > /tmp/capot; }
: > /tmp/dodo.log; capot closed
run "$CAPOT"; dodo veille && ok "capot fermé : veille" || ko "capot fermé"
: > /tmp/dodo.log; run "swaymsg -q create_output"; att 5 allume HEADLESS-2
run "$CAPOT > /tmp/capot.log 2>&1 &"
att 5 eteint HEADLESS-1 && [ ! -s /tmp/dodo.log ] && ok "capot fermé avec un écran externe : on continue dessus" || { ko "écran externe"; cat /tmp/capot.log; }
run "timeout 3 sh -c \"$CAPOT\""; [ ! -s /tmp/dodo.log ] && ok "deuxième signal du capot : ignoré" || ko "deuxième signal"
capot open; att 6 allume HEADLESS-1 && [ ! -s /tmp/dodo.log ] && ok "capot rouvert : l'écran du portable revient" || ko "capot rouvert"
capot closed; run "$CAPOT > /tmp/capot.log 2>&1 &"; att 5 eteint HEADLESS-1
run "swaymsg -q output HEADLESS-2 unplug"; att 8 dodo veille && att 5 allume HEADLESS-1 && ok "écran débranché, capot fermé : veille" || { ko "écran débranché"; cat /tmp/capot.log; }

# ---- bouton marche et menu
ferme() { ! pgrep -x plume-alimentat; }
run "plume-veille bouton > /tmp/menu.log 2>&1 &"; sleep 1.5; photo menu; pgrep -x plume-alimentat >/dev/null && ok "bouton marche : menu ouvert" || { ko "bouton marche"; cat /tmp/menu.log; }
run "wtype -s 300 -k Escape"; att 4 ferme || ko "Échap ne ferme pas le menu"
mkdir -p /tmp/fixe; run "PLUME_BATTERIES=/tmp/fixe plume-batterie --portable" && ko "portable sans batterie" || ok "PC fixe reconnu"
touch /etc/plume/veille-prolongee; : > /tmp/dodo.log
run "plume-alimentation > /tmp/menu.log 2>&1 &"; sleep 1.5; photo menu-prolongee
clic 566 410; att 5 dodo maintenant && ok "menu : veille prolongée" || { ko "menu : veille prolongée"; cat /tmp/dodo.log /tmp/menu.log; }
rm -f /etc/plume/veille-prolongee
printf '#!/bin/sh\necho "$(id -un) $WAYLAND_DISPLAY $XDG_RUNTIME_DIR $*" > /tmp/verrou.log\n' > /usr/bin/plume-hud
chmod 755 /usr/bin/plume-hud; rm -f /usr/local/bin/sudo
sh /src/rootfs/etc/plume/conf/plume-verrou-veille; grep -qx "esomnard wayland-1 $XDG_RUNTIME_DIR -f" /tmp/verrou.log && ok "avant toute veille : écran verrouillé dans la session" || { ko "verrou d'avant veille"; cat /tmp/verrou.log; }

# ---- ménager la batterie : le vrai UPower, avec une batterie simulée (umockdev)
run "plume-batterie --menager" 2>/tmp/r && ko "limite de charge sur un PC qui ne sait pas" || { grep -q "ne sait pas" /tmp/r && ok "PC qui ne sait pas limiter la charge : c'est dit"; }
mkdir -p /run/dbus && dbus-uuidgen --ensure && dbus-daemon --system --fork
printf 'polkit.addRule(function(a) { if (a.id == "org.freedesktop.UPower.enable-charging-limit") return polkit.Result.YES; });\n' > /etc/polkit-1/rules.d/00-essai.rules
cat > /tmp/bat.umockdev <<'F'
P: /devices/platform/BAT0
E: SUBSYSTEM=power_supply
E: POWER_SUPPLY_TYPE=Battery
E: CHARGE_LIMIT=75,80
A: type=Battery\n
A: present=1\n
A: status=Charging\n
A: energy_full=60000000\n
A: energy_full_design=80000000\n
A: energy_now=48000000\n
A: voltage_now=12000000\n
A: charge_control_start_threshold=0\n
A: charge_control_end_threshold=100\n
F
umockdev-run -d /tmp/bat.umockdev -- sh -c 'echo $UMOCKDEV_DIR/sys/devices/platform/BAT0 > /tmp/faux; exec /usr/libexec/upowerd' > /tmp/upowerd.txt 2>&1 &
printf '#!/bin/sh\n[ "$1" != -e ] || exec /usr/bin/upower -e\necho "    state:               pending-charge"\n' > /usr/local/bin/upower
connue() { /usr/bin/upower -e | grep -q battery_BAT0; }
arret() { [ "$(cat "$(cat /tmp/faux)/charge_control_end_threshold")" = "$1" ]; }
att 10 connue; [ "$(run "plume-batterie --menager")" = non ] && ok "limite de charge possible, pas encore mise" || { ko "--menager"; tail -5 /tmp/upowerd.txt; }
[ "$(run "plume-batterie --menager oui")" = oui ] && arret 80 && ok "ménager la batterie : charge arrêtée à 80 %" || ko "ménager la batterie"
echo 100 > "$(cat /tmp/faux)/charge_control_end_threshold"; echo 1 > $B/AC/online; att 6 arret 80 && ok "limite oubliée par le PC : redonnée au branchement" || ko "limite pas redonnée"
run "PLUME_BATTERIES=$B plume-batterie --etat" | grep -q "branchée, arrêtée à la limite choisie" && ok "état : arrêtée à la limite" || { ko "état à la limite"; run "PLUME_BATTERIES=$B plume-batterie --etat"; }
echo 0 > $B/AC/online

# ---- page de réglages
run "PLUME_BATTERIES=$B plume-systeme energie > /tmp/page.log 2>&1 &"; att 15 titre plume-systeme "Énergie" && ok "page Énergie" || { ko "page Énergie"; cat /tmp/page.log; }
sleep 2; photo page
C=/home/esomnard/.config/plume/veille.conf
clic 1216 217; att 6 arret 100 && ok "page : ménager la batterie coupé" || ko "page : ménager la batterie"
sleep 0.5; clic 1170 307; sleep 0.8; clic 1160 337; att 5 grep -q performance /tmp/profil && ok "page : mode d'énergie choisi" || ko "page : mode d'énergie ($(cat /tmp/profil))"
sleep 0.5; clic 1175 383; sleep 0.8; clic 1165 413; att 5 grep -q "VERROU=10" $C && ok "page : délai du verrou" || { ko "page : délai du verrou"; cat $C; }
sleep 0.5; clic 1175 459; sleep 0.8; clic 1165 489; att 5 grep -q "DODO=30" $C && ok "page : délai de veille" || { ko "page : délai de veille"; cat $C; }
sleep 0.5; clic 1216 544; att 8 grep -q "plume-veille-prolongee activer" /tmp/admin.log && sleep 1.5 && photo page-apres && ok "page : veille prolongée activée" || { ko "page : veille prolongée"; cat /tmp/admin.log; }
run "plume-veille --batterie 45" 2>/dev/null; grep -q "DODO=45" /home/esomnard/.config/plume/veille.conf && ok "délai sur batterie gardé" || ko "veille.conf"
run "swaymsg -q exit" || true
finie() { ! pgrep -f "plume-batterie --surveiller"; }
att 6 finie && ok "fin de session : la surveillance s'arrête" || ko "plume-batterie tourne encore après la session"
