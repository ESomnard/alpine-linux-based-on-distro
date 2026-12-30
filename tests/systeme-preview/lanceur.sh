mkdir -p /home/esomnard/Documents/Factures /home/esomnard/.cache/cachette
printf x > "/home/esomnard/Documents/Factures/Facture électricité mars.pdf"; printf x > /home/esomnard/.cache/cachette/facture-cachee.pdf
printf '#!/bin/sh\necho "$1" > /tmp/ouvert.txt\n' > /usr/local/bin/xdg-open; chmod 755 /usr/local/bin/xdg-open
chown -R esomnard /home/esomnard
vivant() { pgrep -x plume-lanceur; }
mort() { ! vivant; }
ouvrir() { run "PATH=/usr/local/bin:\$PATH plume-lanceur >> /tmp/lanceur.log 2>&1 &"; att 8 vivant; sleep 1.5; }
ouvrir; photo grille
run "wtype -s 300 '12,5*4'"; sleep 1; photo calcul
run "wtype -s 300 -k Return"; att 5 mort && [ "$(run 'wl-paste -n')" = 50 ] && ok "calcul : Entrée copie le résultat (50)" || ko "calcul"
ouvrir; run "wtype -s 300 'electricite'"; sleep 1.2; photo fichier
run "wtype -s 300 -k Return"; att 5 mort; att 3 grep -q "Facture électricité mars.pdf" /tmp/ouvert.txt && ok "fichier trouvé sans accents, puis ouvert" || { ko "fichier"; cat /tmp/ouvert.txt; }
ouvrir; run "wtype -s 300 'reglages du sys'"; sleep 1; photo reglage
run "wtype -s 300 -k Return"; att 10 a_fenetre plume-systeme && ok "réglage caché de la grille, trouvé par la recherche" || ko "réglage"
run "swaymsg -q '[app_id=\"plume-systeme\"] kill'"
ouvrir; run "wtype -s 300 'cachee'"; sleep 1; photo cache; run "wtype -s 300 -k Escape"; run "wtype -s 300 -k Escape"; att 5 mort || pkill plume-lanceur || true
