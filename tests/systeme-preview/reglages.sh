# boutons et réglettes du centre de contrôle, avec de faux appareils (wifi, Bluetooth, son, écran, énergie)
mkdir -p /tmp/net/wlan0/wireless && echo 0x1003 > /tmp/net/wlan0/flags && chmod -R a+rwX /tmp/net
cat > /usr/local/bin/iwctl <<'F'
#!/bin/sh
case "$*" in *"Powered off") echo 0x1002 > /tmp/net/wlan0/flags ;; *"Powered on") echo 0x1003 > /tmp/net/wlan0/flags ;; esac
exec /src/tests/fake-iwctl "$@"
F
printf 'cur="Maison Fibre"\npow=on\n' > /tmp/wifi-etat; chmod a+rw /tmp/wifi-etat
printf '#!/bin/sh\nexec python3 /src/tests/fake-bluetoothctl "$@"\n' > /usr/local/bin/bluetoothctl
cat > /usr/local/bin/wpctl <<'F'
#!/bin/sh
echo "$*" >> /tmp/wpctl.log
V=/tmp/volume; [ -f $V ] || echo "0.40" > $V
case "$1" in get-volume) echo "Volume: $(cat $V)" ;; set-volume) echo "$3" > $V ;; set-mute) grep -q MUTED $V && echo 0.40 > $V || echo "0.40 [MUTED]" > $V ;; esac
F
cat > /usr/local/bin/brightnessctl <<'F'
#!/bin/sh
echo "$*" >> /tmp/lum.log
case "$*" in *-m*) echo "intel_backlight,backlight,750,50%,1500" ;; esac
F
cat > /usr/local/bin/powerprofilesctl <<'F'
#!/bin/sh
P=/tmp/profil; [ -f $P ] || echo balanced > $P
[ "$1" = set ] && echo "$2" > $P; [ "$1" = get ] && cat $P
F
printf '#!/bin/sh\nmkdir -p ~/.config/plume; echo "$1" > ~/.config/plume/nuit\n' > /usr/local/bin/plume-nuit
printf '#!/bin/sh\necho ouvert > /tmp/panneau-wifi\n' > /usr/local/bin/plume-wifi
chmod 755 /usr/local/bin/*
run "plume-notifications --preparer > /dev/null 2>&1" || true; run "mako > /tmp/mako.log 2>&1 &"; sleep 1
run "grim -g '1000,0 200x300' /tmp/fond.png"
ouvrir() { run "PLUME_SYS_NET=/tmp/net plume-centre >> /tmp/centre.log 2>&1 &"; att 15 centre_pret; sleep 2; }
ouvrir; photo tout
clic 982 51; att 6 grep -q "device wlan0 set-property Powered off" /tmp/iwctl.log && ok "wifi : coupé" || { ko "bouton wifi"; cat /tmp/iwctl.log; }
clic 1165 51; att 6 grep -q "power off" /tmp/btctl.log && ok "Bluetooth : coupé" || ko "bouton Bluetooth"
clic 982 112; att 6 sh -c "su esomnard -s /bin/sh -c 'export XDG_RUNTIME_DIR=$XDG_RUNTIME_DIR DBUS_SESSION_BUS_ADDRESS=$(cat /tmp/bus); makoctl mode' | grep -qx silence" && ok "ne pas déranger : activé" || ko "bouton ne pas déranger"
clic 1165 112; att 6 grep -qx on /home/esomnard/.config/plume/nuit && ok "lumière du soir : activée" || ko "bouton lumière du soir"
clic 982 173; att 6 grep -qx power-saver /tmp/profil && ok "économie d'énergie : activée" || ko "bouton économie d'énergie"
sleep 1; photo apres
# wifi et Bluetooth coupés : le mode avion est affiché actif ; un clic rallume les deux
clic 1165 173; att 8 sh -c "tail -3 /tmp/iwctl.log | grep -q 'Powered on' && tail -3 /tmp/btctl.log | grep -q 'power on'" && ok "mode avion : coupé, tout se rallume" || { ko "bouton mode avion"; tail -3 /tmp/iwctl.log /tmp/btctl.log; }
# réglettes : volume puis luminosité
clic 1150 225; att 6 grep -q "set-volume @DEFAULT_AUDIO_SINK@ 0\.[0-9]" /tmp/wpctl.log && ok "volume : $(grep set-volume /tmp/wpctl.log | tail -1)" || { ko "réglette du volume"; cat /tmp/wpctl.log | sort | uniq -c; }
clic 1150 262; att 6 grep -q "set [0-9]*%" /tmp/lum.log && ok "luminosité : $(grep "set " /tmp/lum.log | tail -1)" || { ko "réglette de la luminosité"; sort /tmp/lum.log | uniq -c; }
clic 940 225; att 6 grep -q "set-mute" /tmp/wpctl.log && ok "son : coupé d'un clic" || ko "bouton muet"
sleep 1; photo reglettes
clic 982 51 right; att 6 test -f /tmp/panneau-wifi && ok "clic droit : ouvre les réglages du wifi" || ko "clic droit"
att 5 centre_ferme && ok "le panneau se ferme derrière" || ko "panneau resté ouvert"
