pastilles plume-calc plume-calc
pastilles plume-notes plume-notes
[ "$(run "plume-calc '1 200,5 × 3'")" = "3 601,5" ] || [ "$(run "plume-calc '1 200,5 × 3'" | tr -dc '0-9,')" = "3601,5" ] && ok "calcul au terminal" || ko "calcul au terminal"
run "plume-calc >> /tmp/plume-calc.log 2>&1 &"; att 10 a_fenetre plume-calc; sleep 1
run "wtype -s 300 '12,5*4'"; clic 1112 724; photo calc-resultat

# notes : enregistrées seules, retrouvées
run "plume-notes >> /tmp/plume-notes.log 2>&1 &"; att 10 a_fenetre plume-notes; sleep 1.5
run "wtype -s 300 -M ctrl -k n -m ctrl"; sleep 0.7
run "wtype -s 300 'Liste de courses'"; run "wtype -s 300 -k Return"; run "wtype -s 300 'du pain'"; photo notes-ecrites
att 8 grep -rqs "du pain" /home/esomnard/Documents/Notes && ok "la note est enregistrée toute seule" || { ko "note pas enregistrée"; ls -R /home/esomnard/Documents; }
printf 'bonjour\n' > /home/esomnard/essai.txt; chown esomnard /home/esomnard/essai.txt
run "plume-notes /home/esomnard/essai.txt >> /tmp/plume-notes.log 2>&1 &"; sleep 2
run "wtype -s 300 'AJOUT '"; run "wtype -s 300 -M ctrl -k s -m ctrl"; photo notes-fichier
att 5 grep -q AJOUT /home/esomnard/essai.txt && ok "un fichier texte s'ouvre et s'enregistre (Ctrl+S)" || { ko "fichier texte"; cat /home/esomnard/essai.txt; }
# corbeille, recherche
run "swaymsg -q '[app_id=\"plume-notes\"] kill'"; run "swaymsg -q '[app_id=\"plume-calc\"] kill'"; att 5 sans_fenetre plume-notes; att 5 sans_fenetre plume-calc
N=/home/esomnard/Documents/Notes; echo "à jeter" > $N/Vieille.txt; chown esomnard $N/Vieille.txt; touch -d "1 minute" $N/Vieille.txt
run "plume-notes >> /tmp/plume-notes.log 2>&1 &"; att 10 a_fenetre plume-notes; sleep 1.5; clic 1226 24; sleep 1; clic 730 447
att 5 test -e /home/esomnard/.local/share/Trash/files/Vieille.txt && [ ! -e $N/Vieille.txt ] && ok "note mise à la corbeille" || { ko "corbeille"; ls -R $N; cat /tmp/plume-notes.log; }
sleep 0.5; run "wtype -s 300 -M ctrl -k f -m ctrl"; sleep 0.5; run "wtype -s 300 pain -s 2500 &"; sleep 1.5; photo notes-recherche
