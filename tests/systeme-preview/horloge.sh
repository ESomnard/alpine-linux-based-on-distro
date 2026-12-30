# minuteur : sonne tout seul
run "plume-horloge minuteur 0.05 Pâtes" || ko "minuteur"
att 15 a_fenetre plume-sonnerie && ok "le minuteur sonne" || { ko "le minuteur ne sonne pas"; cat /tmp/rt/plume-minuteurs 2>/dev/null; pgrep -af plume-alarmes || true; }
photo sonnerie
run "wtype -s 300 -k Escape"; att 5 sans_fenetre plume-sonnerie || run "swaymsg -q '[app_id=\"plume-sonnerie\"] kill'"
# alarme à la minute qui vient
mkdir -p /home/esomnard/.config/plume
printf '1|%s||Réveil\n' "$(date -d '+1 minute' +%H:%M)" > /home/esomnard/.config/plume/alarmes; chown -R esomnard /home/esomnard/.config
att 75 a_fenetre plume-sonnerie && ok "l'alarme sonne à l'heure" || { ko "l'alarme ne sonne pas"; cat /home/esomnard/.config/plume/alarmes; }
run "swaymsg -q '[app_id=\"plume-sonnerie\"] kill'"
pastilles plume-horloge plume-horloge
pastilles plume-sonnerie plume-horloge --sonner Essai

# à la souris : alarme de la semaine, minuteur, chronomètre, ville
A=/home/esomnard/.config/plume/alarmes; rm -f $A
run "plume-horloge >> /tmp/plume-horloge.log 2>&1 &"; att 10 a_fenetre plume-horloge; sleep 1.2
clic 385 127; run "wtype -s 300 Sport"; clic 60 172; clic 210 172; clic 1201 172
att 5 grep -qE '^1\|[0-9:]{5}\|14\|Sport$' $A && ok "alarme du lundi et du jeudi ajoutée" || { ko "alarme"; cat $A; }
sleep 0.5; photo alarme
clic 1220 98; att 5 test ! -s $A && ok "alarme supprimée" || { ko "suppression de l'alarme"; cat $A; }
M=/tmp/rt/plume-minuteurs; V=/home/esomnard/.config/plume/villes
clic 570 23; sleep 0.8; clic 463 85; att 5 grep -q "|Minuteur 3 min" $M && ok "minuteur de 3 minutes" || { ko "minuteur de 3 minutes"; cat $M; }
clic 740 133; run "wtype -s 300 Riz"; clic 625 133; clic 625 133; clic 870 133; att 5 grep -q "|Riz" $M && ok "minuteur libre" || { ko "minuteur libre"; cat $M; }
sleep 0.5; photo minuteur; att 6 a_fenetre plume-sonnerie && ok "le minuteur libre sonne" || ko "le minuteur libre ne sonne pas"
run "swaymsg -q '[app_id=\"plume-sonnerie\"] kill'"; att 5 sans_fenetre plume-sonnerie; sleep 0.8; photo minuteur-reste
clic 1195 193; vide() { ! grep -q . $M; }; att 5 vide && ok "minuteur annulé" || { ko "minuteur annulé"; cat $M; }
clic 704 23; sleep 0.8; clic 527 161; sleep 1.2; clic 615 161; sleep 0.8; clic 615 161; clic 527 161; sleep 0.5; photo chrono
clic 836 23; sleep 0.8; clic 150 305; run "wtype -s 300 paris"; sleep 1; photo monde-liste; clic 383 305
att 5 grep -qx Europe/Paris $V && ok "ville ajoutée en écrivant son nom" || { ko "ville"; cat $V; }
sleep 0.5; clic 1220 174; deux() { [ "$(tr '\n' ' ' < $V)" = "America/New_York Europe/Paris " ]; }; att 5 deux && ok "ville retirée" || { ko "ville retirée"; cat $V; }
sleep 0.5; photo monde
