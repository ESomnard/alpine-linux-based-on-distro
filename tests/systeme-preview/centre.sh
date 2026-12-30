# mako avec les réglages de Plume
mkdir -p /home/esomnard/.config/mako && cp /src/rootfs/etc/skel/.config/mako/config /home/esomnard/.config/mako/config 2>/dev/null || true
chown -R esomnard /home/esomnard/.config
run "plume-notifications --preparer > /tmp/prep.log 2>&1" || true
run "mako > /tmp/mako.log 2>&1 &"; sleep 1.5
grep -q 'mode=silence' /home/esomnard/.config/mako/config && ok "mode « ne pas déranger » ajouté à mako" || { ko "pas de mode silence"; cat /tmp/prep.log; }
run "notify-send -a Essai -t 800 'Bonjour' 'Un <b>message</b> de test'"; sleep 2
run "plume-notifications --silence on"; run "makoctl mode" | grep -qx silence && ok "ne pas déranger : activé" || ko "silence on"
run "notify-send -a Essai -t 60000 'Caché' 'pas affiché'"; sleep 0.7; photo silence
run "plume-notifications --silence off"; run "makoctl mode" | grep -qx silence && ko "silence off" || ok "ne pas déranger : coupé"
run "makoctl dismiss -a"; sleep 0.5
run "grim -g '1000,0 200x300' /tmp/fond.png"
run "wtype -s 300 -M logo -k c -m logo"
att 15 centre_pret && ok "Win+C ouvre le centre de contrôle" || { ko "centre pas ouvert"; cat /tmp/*.log | tail -30; }
sleep 2.5; photo ouvert
run "wtype -s 300 -k Escape"; att 5 centre_ferme && ok "Échap ferme" || ko "Échap ne ferme pas"
run "plume-notifications > /tmp/centre.log 2>&1 &"; att 15 centre_pret && ok "clic sur l'heure (plume-notifications) : ouvre le centre" || { ko "plume-notifications"; cat /tmp/centre.log; }
sleep 0.7; run "plume-notifications" & att 8 centre_ferme && ok "relancer ferme" || ko "relancer ne ferme pas"
run "plume-centre >> /tmp/centre.log 2>&1 &"; att 15 centre_pret; sleep 0.7
clic 300 600; att 5 centre_ferme && ok "clic dehors ferme" || ko "clic dehors ne ferme pas"
# clic droit sur une tuile : ses réglages (3e tuile : « Économie d'énergie »)
printf '#!/bin/sh\n[ "$1" != get ] || echo balanced\n' > /usr/local/bin/powerprofilesctl; chmod 755 /usr/local/bin/powerprofilesctl
run "plume-centre >> /tmp/centre.log 2>&1 &"; att 15 centre_pret; sleep 1; photo tuiles; clic 980 112 right
page_energie() { arbre | jq -e '[.. | objects | select(.app_id? == "plume-systeme" and .name == "Énergie")] | length == 1' >/dev/null; }
att 15 page_energie && ok "clic droit sur « Économie d'énergie » : la page Énergie s'ouvre" || { ko "clic droit"; arbre | jq -r '.. | objects | select(.app_id?) | "\(.app_id) \(.name)"'; tail -5 /tmp/centre.log; }
run "swaymsg -q '[app_id=plume-systeme] kill'"

# presse-papiers
run "printf 'premier texte' | wl-copy"; sleep 0.7; run "printf 'deuxième texte' | wl-copy"; sleep 0.7
run "foot -a foot-saisie sh -c 'cat > /tmp/colle.txt' > /dev/null 2>&1 &"; att 10 a_fenetre foot-saisie; sleep 1
run "wtype -s 300 -M logo -k v -m logo"; att 10 pgrep -x fuzzel; sleep 1.5; photo presse-papiers
run "wtype -s 300 -k Down"; run "wtype -s 300 -k Return"; sleep 1.2; run "wtype -s 300 -k Return"; sleep 0.5
grep -q "premier texte" /tmp/colle.txt && ok "Win+V : l'ancien texte est collé" || { ko "presse-papiers"; cat /tmp/colle.txt; run "wl-paste" || true; }
# une image, copiée avant un texte, revient telle quelle
run "grim -g '0,0 300x200' /tmp/image.png && wl-copy -t image/png < /tmp/image.png"; sleep 0.8; run "printf 'après l’image' | wl-copy"; sleep 0.8
run "wtype -s 300 -M logo -k v -m logo"; att 10 pgrep -x fuzzel; sleep 1.5; photo presse-papiers-image
run "wtype -s 300 -k Down"; run "wtype -s 300 -k Return"; sleep 1.5
run "wl-paste -t image/png" > /tmp/revenue.png 2>/dev/null || true; cmp -s /tmp/revenue.png /tmp/image.png && ok "Win+V : l'image revient telle quelle" || { ko "image du presse-papiers"; run "wl-paste -l" || true; }
# émojis
run "wtype -s 300 -M logo -k semicolon -m logo"; att 10 pgrep -x fuzzel; sleep 1.5; run "wtype -s 300 'cœur rouge'"; sleep 0.8; photo emojis
run "wtype -s 300 -k Return"; sleep 1.5; run "wtype -s 300 -k Return"; sleep 0.5
grep -q "❤" /tmp/colle.txt && ok "Win+; : l'émoji est écrit" || { ko "émojis"; cat /tmp/colle.txt; tail -3 /tmp/sway.log; }
run "plume-presse-papiers --vider"; [ ! -e /tmp/rt/plume-presse-papiers.db ] && ok "presse-papiers vidé" || ko "vider"
