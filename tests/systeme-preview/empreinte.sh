# empreinte digitale, avec un vrai fprintd et un lecteur virtuel (tests/lecteur-virtuel.sh) : enregistrer un doigt dans
# Paramètres, déverrouiller avec, refuser un autre doigt, mot de passe toujours possible, tout effacer
poser() { python3 -I -c 'import socket, sys; s = socket.socket(socket.AF_UNIX); s.connect("/tmp/doigt.sock"); s.sendall(("SCAN " + sys.argv[1]).encode())' "$1"; }
pose() { att 12 poser "$1" || ko "le lecteur n'attend pas de doigt ($1)"; }
enregistres() { fprintd-list esomnard 2>/dev/null | grep -c '#[0-9]'; }
verrou() { pgrep -u esomnard -x plume-hud >/dev/null; }
ouvert() { ! verrou; }
verrouiller() { run "plume-hud -f 2>> /tmp/hud.log"; att 5 verrou || ko "écran pas verrouillé"; }
rect_titre() { arbre | jq -r --arg t "$1" 'first(.. | objects | select(.app_id? != null and .name? == $t)) | .rect | "\(.x) \(.y) \(.width) \(.height)"'; }
bouton_bas() { set -- "$2" $(rect_titre "$1"); clic $(($2 + $4 - $1)) $(($3 + $5 - 34)); }

mkdir -p /run/dbus && dbus-uuidgen --ensure && dbus-daemon --system --fork
printf 'polkit.addRule(function(a) { if (a.id.indexOf("net.reactivated.fprint") == 0) return polkit.Result.YES; });\n' > /etc/polkit-1/rules.d/00-essai.rules
FP_VIRTUAL_DEVICE=/tmp/doigt.sock LD_LIBRARY_PATH=/src/out/empreinte /usr/libexec/fprintd -t > /tmp/fprintd.txt 2>&1 &
a_nom() { dbus-send --system --print-reply --dest=org.freedesktop.DBus / org.freedesktop.DBus.NameHasOwner string:net.reactivated.Fprint | grep -q true; }
att 10 a_nom   # (avant, un appel ferait lancer par D-Bus le fprintd du système, sans lecteur virtuel)
fprintd-list esomnard > /tmp/liste.txt 2>&1; grep -q "found 1 device" /tmp/liste.txt && ok "lecteur virtuel prêt" || { ko "fprintd"; cat /tmp/fprintd.txt; }

run "plume-systeme comptes > /tmp/plume-systeme.log 2>&1 &"
att 15 titre plume-systeme Comptes; sleep 2; photo comptes
clic 1159 270; att 5 titre plume-systeme "Ajouter un doigt" && ok "boîte « Ajouter un doigt »" || ko "boîte « Ajouter un doigt » pas ouverte"
sleep 1; bouton_bas "Ajouter un doigt" 60
pose index; sleep 1; photo pose
for i in 1 2 3 4; do pose index; sleep 0.4; done
un_doigt() { [ "$(enregistres)" = 1 ]; }
att 5 un_doigt && ok "doigt enregistré : $(fprintd-list esomnard | grep '#[0-9]' | tr -d ' -')" || { ko "doigt pas enregistré"; fprintd-list esomnard; }
sleep 1; photo enregistre
bouton_bas "Ajouter un doigt" 160; sleep 2; photo comptes-doigt

verrouiller; sleep 2; photo verrou
pose majeur; sleep 1.5; photo refuse
verrou && ok "autre doigt : refusé" || ko "déverrouillé par un autre doigt"
pose index; att 5 ouvert && ok "bon doigt : déverrouillé" || ko "bon doigt : toujours verrouillé"
verrouiller; sleep 1.5
run "wtype -s 500 motdepasse -k Return"; att 6 ouvert && ok "mot de passe : toujours possible" || ko "mot de passe refusé"
plus_rien() { ! pgrep -u esomnard -x plume-hud && ! poser index; }
att 10 plus_rien && ok "déverrouillé : le lecteur n'attend plus" || ko "le lecteur attend encore"
verrouiller; sleep 1
for i in 1 2 3 4 5; do pose autre; sleep 0.6; done
sleep 1; photo trop
poser index 2>/dev/null || true; sleep 2
verrou && ok "cinq doigts refusés : mot de passe obligatoire" || ko "déverrouillé au doigt après cinq refus"
run "wtype -s 500 motdepasse -k Return"; att 6 ouvert || ko "mot de passe refusé après les doigts"

run "plume-systeme comptes >> /tmp/plume-systeme.log 2>&1 &"; sleep 1.5
clic 1180 278
aucun() { [ "$(enregistres)" = 0 ]; }
att 8 aucun && ok "doigts effacés" || { ko "doigts pas effacés"; tail -3 /tmp/plume-systeme.log; }
sleep 1; photo efface
verrouiller; sleep 2; photo sans-doigt
run "wtype -s 500 motdepasse -k Return"; att 6 ouvert && ok "sans doigt enregistré : mot de passe" || ko "mot de passe refusé"
