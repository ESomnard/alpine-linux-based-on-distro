# vue d'ensemble (Super + Tab) : fenêtres et bureaux, au clavier et à la souris
actif() { arbre | jq -r 'first(.. | objects | select(.focused? == true)) | .app_id // .name'; }
sur() { arbre | jq -e --arg i "$1" --arg b "$2" '[.. | objects | select(.type? == "workspace" and .name == $b) | .. | objects | select(.app_id? == $i)] | length > 0'; }
bureau() { [ "$(run "swaymsg -t get_workspaces" | jq -r '.[] | select(.focused) | .name')" = "$1" ]; }
est_actif() { [ "$(actif)" = "$1" ]; }
# milieu de la zone d'une couleur, sous les bureaux : chaque fenêtre a la sienne
cat > /tmp/ou.py <<'P'
import sys
r, g, b = (int(sys.argv[1][i:i + 2], 16) for i in (0, 2, 4))
tol = int(sys.argv[2])
d = open("/tmp/c.ppm", "rb").read()
_, wh, _, px = d.split(b"\n", 3)
w, h = map(int, wh.split())
xs, ys = [], []
for y in range(165, h, 2):
    for x in range(0, w, 2):
        i = (y * w + x) * 3
        if abs(px[i] - r) <= tol and abs(px[i + 1] - g) <= tol and abs(px[i + 2] - b) <= tol:
            xs.append(x); ys.append(y)
if len(xs) > 8:
    xs.sort(); ys.sort()                         # médiane : quelques points isolés n'y changent rien
    print(xs[len(xs) // 2], ys[len(ys) // 2])
P
C_une=1a5a8a C_deux=2f7a45 C_trois=7a6018 C_quatre=702a2a
ou() { run "grim -t ppm /tmp/c.ppm"; eval "c=\${C_$1:-$1}"; python3 /tmp/ou.py "$c" "${2:-4}"; }
# la vue couvre tout l'écran : le bord gauche n'a plus la couleur de ce qui est dessous
sombre() { run "grim -g '2,300 4x4' -t ppm -" | tail -c 48 | od -An -tu1 -v | awk '{ for (i = 1; i <= NF; i++) if ($i > m) m = $i } END { exit !(m < 28) }'; }
fermee() { ! sombre; }
vue() { run "wtype -M logo -k Tab -m logo"; att 5 sombre || ko "la vue d'ensemble ne s'ouvre pas"; sleep 1; }
tuile() { echo $(((1280 - $2 * 160 - ($2 - 1) * 18) / 2 + ($1 - 1) * 178 + 80)) 70; } # tuile N TOTAL : le Ne bureau en haut
echap() { run "wtype -s 400 -k Escape"; att 5 fermee; }
glisse() { run "vpointer 1280 800 drag $1 $2 $3 $4"; } # glisse X1 Y1 X2 Y2
fen() {
	eval "c=\$C_$1"
	run "foot -a $1 -T 'Fenêtre $1' -o colors-dark.background=$c sh -c 'echo; echo \"  fenêtre $1\"; sleep 999' > /dev/null 2>&1 &"
	att 10 a_fenetre "$1" || ko "fenêtre $1"
	sleep 0.4
}
run "plume-shell > /tmp/shell.log 2>&1 &"; sleep 1.5
run "swaymsg -q 'workspace number 2'"; fen quatre
run "swaymsg -q 'workspace number 1'"; fen une; fen deux; fen trois
sleep 1; fermee || ko "écran sombre avant l'ouverture"

# --- clavier
vue; photo ouverte
echap && ok "Super + Tab ouvre, Échap ferme" || ko "Échap ne ferme pas"
vue; run "wtype -s 400 -k Right -s 200 -k Right -s 200 -k Return"; att 5 est_actif une && fermee && ok "flèches puis Entrée : va sur la fenêtre" || ko "Entrée : active = $(actif)"
vue; run "wtype -M logo -k Tab -m logo"; att 5 fermee && ok "Super + Tab, encore : ferme" || ko "la même touche ne ferme pas"
run "swaymsg -q -t send_tick plume-vue"; att 5 sombre && ok "geste du pavé tactile (message plume-vue) : ouvre" || ko "message plume-vue"
run "swaymsg -q -t send_tick plume-vue"; att 5 fermee || ko "message plume-vue, encore : reste ouverte"

# --- souris : aller sur une fenêtre, un bureau ; glisser une fenêtre sur un bureau
vue; clic $(ou quatre); att 5 est_actif quatre && bureau 2 && ok "clic sur une fenêtre d'un autre bureau : on y est" || ko "clic : active = $(actif)"
run "swaymsg -q 'workspace number 1'"; sleep 0.5
vue; glisse $(ou trois) $(tuile 2 3); att 5 sur trois 2 && ok "fenêtre glissée sur « Bureau 2 » : elle y va" || ko "glisser vers le bureau 2"
sombre && bureau 1 && ok "la vue reste ouverte, on reste sur le bureau 1" || ko "la vue s'est fermée, ou le bureau a changé"
sleep 0.6; photo apres-glisse
glisse $(ou deux) $(tuile 3 3); att 5 sur deux 3 && ok "fenêtre glissée sur « + » : nouveau bureau 3" || ko "glisser vers un nouveau bureau"
sleep 0.8; photo nouveau
sleep 1.5; photo nouveau-2
glisse $(ou une) 1100 760; sleep 0.5; sombre && sur une 1 > /dev/null && ok "glissée dans le vide : rien" || ko "glisser dans le vide"
clic 20 740; att 5 fermee && ok "clic à côté : ferme" || ko "clic à côté"
vue; clic $(tuile 2 4); att 5 bureau 2 && fermee && ok "clic sur un bureau : on y va" || ko "clic sur le bureau 2"
run "swaymsg -q 'workspace number 1'"; sleep 0.5

# --- fenêtre réduite (pastille jaune) : dans la liste, et elle revient sur le bureau où on la glisse
run "swaymsg -q '[app_id=quatre] move scratchpad'"; att 5 reduite quatre || ko "réduire quatre"
run "swaymsg -q 'workspace number 1'"; sleep 0.5
vue; photo reduite; glisse $(ou quatre) $(tuile 1 4); att 5 sur quatre 1 && ok "fenêtre réduite glissée sur « Bureau 1 » : elle revient" || ko "fenêtre réduite"
sleep 0.8; photo reduite-apres; echap
# --- barre et croix rouge
clic 117 16; att 5 sombre && ok "clic sur le bureau affiché dans la barre : ouvre" || ko "clic dans la barre"
sleep 1; run "vpointer 1280 800 move $(ou deux) 1800" & sleep 1.3; run "grim /out/vue-croix.png"; CX=$(ou 933f53 10); wait $!
[ -n "$CX" ] && clic $CX && att 6 sans_fenetre deux && ok "croix rouge : ferme la fenêtre" || ko "croix rouge (${CX:-introuvable})"
clic $(ou trois) middle; att 6 sans_fenetre trois && ok "clic du milieu : ferme la fenêtre" || ko "clic du milieu"
sombre && ok "la vue suit, sans se fermer" || ko "la vue s'est fermée"
# une fenêtre se ferme pendant qu'on en tire une autre : c'est bien celle qu'on tient qui part
(sleep 1.2; run "swaymsg -q '[app_id=quatre] kill'") & run "vpointer 1280 800 trace $(ou une) 640 420 $(tuile 2 2)"
att 5 sur une 2 && att 5 sans_fenetre quatre && ok "une fenêtre se ferme pendant le glisser : la bonne est déplacée" || ko "glisser pendant une fermeture"
run "wtype -s 400 -k Escape"; run "swaymsg -q '[app_id=une] kill'"; att 5 sans_fenetre une; sleep 0.5   # (bureau 1 vide : sombre même sans la vue)
run "swaymsg -q -t send_tick plume-vue"; sleep 1.5; photo vide; run "wtype -s 400 -k Escape"
pgrep -x plume-shell > /dev/null && ok "plume-shell tourne toujours" || { ko "plume-shell s'est arrêté"; cat /tmp/shell.log; }
