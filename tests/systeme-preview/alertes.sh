# alertes urgentes (batterie, temps d'écran, disque) : par-dessus une vidéo en plein écran, pas par-dessus un jeu
cat > /tmp/bordure.py <<'P'
# code 0 si une bordure de cette couleur (rouge : alerte ; bleue : notification ordinaire) est à l'écran
import sys
r, g, b = (int(sys.argv[1][i:i + 2], 16) for i in (0, 2, 4))
px = open("/tmp/c.ppm", "rb").read().split(b"\n", 3)[3]
sys.exit(sum(abs(px[i] - r) < 12 and abs(px[i + 1] - g) < 12 and abs(px[i + 2] - b) < 12 for i in range(0, len(px) - 2, 3)) < 200)
P
bordure() { run "grim -g '860,0 420x260' -t ppm /tmp/c.ppm"; python3 /tmp/bordure.py "$1"; }
alerte() { bordure ff5470; }
cachee() { ! alerte; }
ferme() { run "swaymsg -q '[app_id=\"$1\"] kill'"; att 5 sans_fenetre "$1"; }
run "mako > /tmp/mako.log 2>&1 &"; sleep 1
run "plume-notifications --preparer"
run "plume-shell > /tmp/shell.log 2>&1 &"; sleep 2

run "mpv --really-quiet --vo=wlshm --idle --force-window --fs > /tmp/mpv.log 2>&1 &"
att 15 plein mpv || { ko "mpv n'est pas en plein écran"; cat /tmp/mpv.log; }
run "notify-send -a Plume 'Ordinaire' 'Une notification normale.'"; sleep 1
bordure 4fb8e0 && ko "une notification ordinaire couvre la vidéo" || ok "vidéo en plein écran : pas de notification ordinaire"
run "notify-send -u critical -a Plume 'Batterie faible : 10 %' 'Branche le PC maintenant.'"
att 5 alerte && ok "vidéo en plein écran : l'alerte se voit par-dessus" || ko "alerte cachée par la vidéo"
photo video
ferme mpv

jeu() { # jeu APP_ID QUOI [VARIABLE=valeur] : l'alerte déjà là se cache, puis revient quand on quitte le plein écran
	run "${3:+env $3} foot -a '$1' -F sleep 999 > /tmp/jeu.log 2>&1 &"
	att 10 plein "$1" || ko "$2 : pas en plein écran"
	sleep 2.5; cachee && ok "$2 en plein écran : l'alerte ne le couvre pas" || ko "$2 : l'alerte couvre le jeu"
	photo "jeu-$(echo "$1" | tr -c 'a-zA-Z0-9\n' -)"
	run "swaymsg -q '[app_id=\"$1\"] fullscreen disable'"
	att 6 alerte && ok "$2 : l'alerte attendait la fin du plein écran" || ko "$2 : alerte perdue"
	ferme "$1"
}
printf '[Desktop Entry]\nType=Application\nName=Essai\nExec=true\nCategories=Game;ArcadeGame;\n' > /usr/share/applications/essai-arcade.desktop
jeu steam_app_570 "jeu Steam (Proton)"
jeu essai-natif "jeu lancé par Steam" SteamAppId=440
jeu essai-arcade "jeu de la logithèque"
jeu Partie.exe "jeu Windows (Wine)"

# un jeu sur le bureau 1, l'utilisateur va sur le bureau 2 ; puis une appli ordinaire en plein écran
run "foot -a steam_app_570 -F sleep 999 > /tmp/jeu.log 2>&1 &"; att 10 plein steam_app_570; sleep 2.5
cachee || ko "alerte visible sur le jeu du bureau 1"
run "swaymsg -q 'workspace number 2'"; att 6 alerte && ok "jeu laissé sur un autre bureau : l'alerte se voit" || ko "alerte cachée sur le bureau 2"
run "foot -a essai-texte -F sleep 999 > /tmp/texte.log 2>&1 &"; att 10 plein essai-texte; sleep 2.5
alerte && ok "appli ordinaire en plein écran : l'alerte se voit" || ko "alerte cachée par une appli ordinaire"
