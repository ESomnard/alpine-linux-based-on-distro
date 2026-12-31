# style du bureau (plume-style : barre et dock, ou barre des tâches) et rangement des fenêtres au clavier (plume-aimant),
# sur deux écrans, avec les raccourcis livrés
CF=/home/esomnard/.config/plume; mkdir -p $CF /usr/local/bin
cat > $CF/dock.conf <<'D'
A | Appli une | foot -a une -T "Fenêtre une" sleep 999 | une
B | Appli deux | touch /tmp/deux | deux
⣿ | Toutes les applications | plume-menu | plume-lanceur
---
@power | Éteindre | plume-alimentation |
D
chown -R esomnard /home/esomnard/.config
printf '[main]\nresize-by-cells=no\n' > /etc/xdg/foot/foot.ini 2>/dev/null || { mkdir -p /etc/xdg/foot; printf '[main]\nresize-by-cells=no\n' > /etc/xdg/foot/foot.ini; }
for c in plume-menu plume-wifi plume-son plume-alimentation plume-parametres plume-taches wpctl; do   # ce que lance chaque élément de la barre
	printf '#!/bin/sh\necho "$*" >> /tmp/lance.%s\n' $c > /usr/local/bin/$c; chmod 755 /usr/local/bin/$c
done
echo 'case "$1" in get-volume) echo "Volume: 0.40" ;; esac' >> /usr/local/bin/wpctl
run "swaymsg -q reload"; sleep 2   # la barre relit la liste des applications
lance() { [ -s "/tmp/lance.$1" ] || [ -e "/tmp/lance.$1" ]; }
oublie() { rm -f /tmp/lance.*; }
aire() { set -- $(run "swaymsg -t get_workspaces -r" | jq -r --arg o "${1:-HEADLESS-1}" '.[] | select(.visible and .output == $o) | .rect | "\(.x) \(.y) \(.width) \(.height)"'); X=$1 Y=$2 L=$3 H=$4; }
cadre() { arbre | jq -r --arg i "$1" 'first(.. | objects | select(.app_id? == $i)) | "\(.rect.x) \(.rect.y - .deco_rect.height) \(.rect.width) \(.rect.height + .deco_rect.height)"'; }
est() { # est APPLI ÉTAT [ÉCRAN] : g d (moitiés) hg hd bg bd (quarts) max
	aire "${3:-HEADLESS-1}"; x=$X y=$Y l=$L h=$H
	case "$2" in *g | *d) l=$((L / 2)); case "$2" in *d) x=$((X + L / 2)) ;; esac ;; esac
	case "$2" in h?) h=$((H / 2)) ;; b?) h=$((H / 2)) y=$((Y + H / 2)) ;; esac
	[ "$(cadre "$1")" = "$x $y $l $h" ]
}
la() { [ "$(cadre "$1")" = "$2" ]; }
range() { att 4 est "$@"; }
touche() { run "wtype -M logo $* -m logo"; sleep 0.25; }
ranger() { run "wtype -M logo -M ctrl -k $1 -m ctrl -m logo"; sleep 0.25; }
souris() { run "vpointer 2560 800 $*"; }
photo2() { sleep 0.8; run "grim -o HEADLESS-1 /out/style-$1.png"; }
actif() { arbre | jq -r 'first(.. | objects | select(.focused? == true)) | .app_id // "bureau"'; }
barre_en_bas() { aire; [ "$Y $H" = "0 752" ]; }
barre_en_haut() { aire; [ "$Y" -gt 20 ] && [ "$H" -lt 720 ]; }

att 10 barre_en_haut && ok "au départ : barre en haut, dock en bas" || { ko "barre et dock"; aire; echo "$X $Y $L $H"; cat /tmp/sway.log | tail -20; }
[ "$(run plume-style)" = plume ] && ok "plume-style dit « plume »" || ko "plume-style"
run "swaymsg -q focus output HEADLESS-1; foot -a une -T 'Fenêtre une' sleep 999 > /dev/null 2>&1 &"; att 10 a_fenetre une || ko "fenêtre une"; sleep 1.2
run "swaymsg -q '[app_id=une] resize set 700 460, move absolute position 200 120'"; sleep 1; AVANT=$(cadre une)

# --- au clavier : Win + Ctrl + flèches (style Plume)
ranger Left; range une g && ok "Win+Ctrl+← : moitié gauche" || ko "moitié gauche : $(cadre une)"
ranger Up; range une hg && ok "puis ↑ : quart en haut à gauche" || ko "quart : $(cadre une)"
ranger Right; range une hd && ok "puis → : quart en haut à droite" || ko "quart droit : $(cadre une)"
ranger Down; range une d && ok "puis ↓ : moitié droite" || ko "moitié droite : $(cadre une)"
ranger Down; range une bd && ok "puis ↓ : quart en bas à droite" || ko "quart bas droit : $(cadre une)"
ranger Up; ranger Left; att 4 la une "$AVANT" && ok "puis ↑ et ← : place et taille d'avant ($AVANT)" || ko "place d'avant : $(cadre une) au lieu de $AVANT"
ranger Up; range une max && ok "↑ : tout l'écran, barre visible" || ko "tout l'écran : $(cadre une)"; photo2 plume-max
ranger Down; att 4 la une "$AVANT" && ok "↓ : taille d'avant" || ko "taille d'avant : $(cadre une)"
ranger Down; att 4 reduite une && ok "↓ encore : réduite" || ko "réduire"
run "swaymsg -q '[app_id=une] focus'"; sleep 0.6; ranger Right; ranger Right; range une g HEADLESS-2 && ok "→ deux fois : moitié gauche de l'écran d'à côté" || ko "écran d'à côté : $(cadre une)"
run "wtype -M logo -M shift -k Left -m shift -m logo"; range une g && ok "Win+Maj+← : même moitié sur l'écran de gauche" || ko "écran de gauche : $(cadre une)"
ranger Right; att 4 la une "$AVANT" || true
run "foot -a deux -T 'Fenêtre deux' sleep 999 > /dev/null 2>&1 &"; att 10 a_fenetre deux || ko "fenêtre deux"; sleep 1; ranger Right; range deux d || ko "deux à droite : $(cadre deux)"
run "swaymsg -q '[app_id=une] focus'"; ranger Left; range une g || ko "une à gauche"
touche -k Right; [ "$(actif)" = deux ] && ok "Win+→ : va sur la fenêtre de droite" || ko "focus : $(actif)"
touche m; att 4 reduite une && att 4 reduite deux && ok "Win+M : toutes les fenêtres réduites" || ko "Win+M"
touche m; range une g && range deux d && [ "$(actif)" = deux ] && ok "Win+M encore : elles reviennent, la même devant" || ko "retour : $(cadre une) / $(cadre deux) / $(actif)"
# --- la petite fenêtre « … partage votre écran » de Chrome : sans nom d'appli, en bas au lieu du milieu
en_bas() { aire; set -- $(cadre "") 0 0 0 0; [ "$1" = $((X + (L - $3) / 2)) ] && [ $(($2 + $4)) = $((Y + H)) ]; }
cat > /tmp/banniere.py <<'P'
import gi
gi.require_version("Gtk", "3.0")
from gi.repository import GLib, Gtk
GLib.set_prgname("")
f = Gtk.Window(title="exemple.fr partage une fenêtre.", decorated=False)
f.set_default_size(640, 60)
f.show_all()
Gtk.main()
P
run "swaymsg -q focus output HEADLESS-1; python3 /tmp/banniere.py > /tmp/banniere.log 2>&1 &"
att 6 en_bas && ok "bannière de Chrome : rangée en bas de l'écran" || { ko "bannière : $(cadre "")"; cat /tmp/banniere.log; }
photo2 banniere; run "swaymsg -q '[title=partage] kill'" || true
# --- en grille (Super + Maj + Espace) : sway garde la main
run "swaymsg -q '[app_id=deux] floating enable; [app_id=une] floating disable; [app_id=une] focus'"; sleep 0.6; ranger Left; sleep 0.5; arbre | jq -e 'first(.. | objects | select(.app_id? == "une")) | .type == "con"' > /dev/null && ok "fenêtre en grille : elle y reste" || ko "grille"
run "swaymsg -q '[app_id=une] floating enable, resize set 700 460, move absolute position 200 120'"; sleep 1.2; ranger Left; range une g || ko "une à gauche, encore"

# --- glissée contre un bord, à la souris (Win tenu : déplacer depuis n'importe où dans la fenêtre)
run "swaymsg -q 'floating_modifier Mod4 normal'"
glisser() { run "wtype -M logo -s 3500 -m logo" & w=$!; sleep 0.4; run "vpointer 2560 800 drag $*"; wait $w; }
ranger Right; att 4 la une "$AVANT" || ko "avant de glisser : $(cadre une)"
glisser 500 300 2 300; range une g && ok "glissée contre le bord gauche : moitié gauche" || ko "glissée à gauche : $(cadre une)"
glisser 300 300 760 340; att 4 test "$(cadre une | cut -d' ' -f3-)" = "700 460" && ok "éloignée du bord : taille d'avant" || ko "éloignée : $(cadre une)"
glisser 700 300 700 2; range une max && ok "glissée contre le haut : tout l'écran" || ko "glissée en haut : $(cadre une)"
glisser 600 300 1 1; range une hg && ok "glissée dans le coin : un quart" || ko "glissée dans le coin : $(cadre une)"
ranger Down; range une g || ko "une à gauche, après les glissements : $(cadre une)"

# --- style Windows
run "plume-style windows"; att 6 barre_en_bas && ok "plume-style windows : une seule barre, en bas" || { ko "barre des tâches"; aire; echo "$X $Y $L $H"; }
[ "$(run plume-style)" = windows ] || ko "plume-style ne dit pas windows"
range une g && range deux d && ok "les fenêtres rangées suivent la nouvelle place" || ko "rangées : $(cadre une) / $(cadre deux)"; photo2 windows
touche -k Up; range une hg || range deux hd && ok "Win+↑ : quart, comme sous Windows" || ko "Win+↑ : $(cadre une) / $(cadre deux)"
touche -k Down
touche d; att 4 reduite une && att 4 reduite deux && ok "Win+D : le bureau" || ko "Win+D"; photo2 windows-bureau
touche d; range une g && range deux d && ok "Win+D encore : les fenêtres reviennent" || ko "retour : $(cadre une) / $(cadre deux)"
oublie; touche s; att 4 lance plume-menu && ok "Win+S : recherche" || ko "Win+S"
oublie; touche l; att 4 test -e /tmp/verrou && ok "Win+L : verrouiller" || ko "Win+L"
touche i; att 4 lance plume-parametres && ok "Win+I : Paramètres" || ko "Win+I"

# --- la barre des tâches à la souris (cases : menu 0-54, vue 54-96, puis 46 pixels par appli)
B=776; oublie
# (1re ligne de la liste des fenêtres : le haut du menu, juste au-dessus de la barre)
cat > /tmp/liste.py <<'P'
import sys, gi
gi.require_version("GdkPixbuf", "2.0")
from gi.repository import GdkPixbuf
im = GdkPixbuf.Pixbuf.new_from_file(sys.argv[1])
d, pas, n = im.get_pixels(), im.get_rowstride(), im.get_n_channels()
fond = [d[y * pas + 150 * n:y * pas + 150 * n + 3] for y in range(752)]
haut = next((y for y in range(300, 752) if fond[y] != fond[300]), 740)   # 1er changement en descendant : le bord du menu
print(haut + 22)
P
oublie; souris click 27 $B; att 5 lance plume-menu && ok "clic sur ◆ : toutes les applications" || ko "menu"
run "swaymsg -q '[app_id=deux] focus'"; sleep 0.4; souris click 125 $B; sleep 0.6; [ "$(actif)" = une ] && ok "clic sur une appli : sa fenêtre passe devant" || ko "clic appli : $(actif)"
souris click 125 $B; att 5 reduite une && ok "clic encore : elle se réduit" || ko "réduire par la barre"
souris click 125 $B; range une g && ok "clic encore : elle revient à sa place" || ko "retour par la barre : $(cadre une)"
# deux fenêtres de la même appli : leur liste, et un clic dans la liste (la souris virtuelle reste là le temps de l'essai)
run "foot -a une -T 'Fenêtre une, 2e' sleep 999 > /dev/null 2>&1 &"; sleep 1.5
run "vpointer 2560 800 click 125 $B left 4000" & sleep 1.8; run "grim -o HEADLESS-1 /out/style-windows-liste.png"; [ "$(arbre | jq -r 'first(.. | objects | select(.focused? == true)) | .name')" = "Fenêtre une, 2e" ] || ko "la 2e fenêtre n'est pas devant"
souris click 150 $(python3 /tmp/liste.py /out/style-windows-liste.png); wait $!; att 3 test "$(arbre | jq -r 'first(.. | objects | select(.focused? == true)) | .name')" = "Fenêtre une" && ok "deux fenêtres : leur liste, et celle choisie passe devant" || { ko "liste des fenêtres"; arbre | jq -c '.. | objects | select(.app_id?) | [.name, .focused]'; }
run "swaymsg -q '[title=\"Fenêtre une, 2e\"] kill'"; sleep 0.6
run "vpointer 2560 800 click 171 $B right 3000" & sleep 1.8; run "grim -o HEADLESS-1 /out/style-windows-clic-droit.png"; wait $!; souris click 640 300; sleep 0.4
souris move 171 $B 1500 & sleep 1.2; run "grim -o HEADLESS-1 /out/style-windows-survol.png"; wait $!
souris click 1277 $B; att 5 reduite une && att 5 reduite deux && ok "clic au bout de la barre : le bureau" || ko "bout de la barre"
souris click 1277 $B; range une g && ok "clic encore : les fenêtres reviennent" || ko "bout de la barre, retour : $(cadre une)"
oublie; souris click 1250 $B; att 5 lance plume-alimentation && ok "clic sur ⏻" || ko "⏻"
oublie; for x in 1160 1130 1100 1070 1040; do souris wheel $x $B -1; done; [ "$(grep -c '5%+' /tmp/lance.wpctl)" -ge 1 ] && ok "molette sur le haut-parleur : volume" || { ko "molette du volume"; cat /tmp/lance.* 2>/dev/null; }
run "swaymsg -q -t send_tick plume-vue"; sleep 1.2; photo2 windows-vue; run "wtype -s 200 -k Escape"; sleep 0.5
souris click 1195 $B; att 15 centre_ouvert; sleep 2.5; photo2 windows-centre; run "wtype -s 300 -k Escape"; att 5 centre_ferme || ko "centre de contrôle resté ouvert"

# --- sway relit sa configuration (session suivante) : même style, mêmes touches
run "swaymsg -q reload"; sleep 2; att 6 barre_en_bas && ok "configuration relue : toujours la barre des tâches" || ko "style perdu"
run "swaymsg -q '[app_id=une] focus'"; touche -k Up; range une hg || range une max && ok "configuration relue : Win+↑ range toujours" || ko "raccourcis perdus : $(cadre une)"
run "plume-raccourcis --texte" | grep -q "Win+←  *Moitié gauche" && ok "liste des raccourcis : celle du style" || { ko "plume-raccourcis"; run "plume-raccourcis --texte" | sed -n 1,20p; }
run "swaymsg -q '[app_id=\"une|deux\"] kill'"; sleep 0.6

# --- Paramètres > Style du bureau
run "plume-systeme bureau > /tmp/plume-systeme.log 2>&1 &"; att 15 a_fenetre plume-systeme || ko "réglage"; sleep 2; photo2 reglage
set -- $(cadre plume-systeme); souris click $(($1 + 400)) $(($2 + 200)); att 6 barre_en_haut && ok "réglage : clic sur « Barre et dock », tout revient" || { ko "réglage"; cat /tmp/plume-systeme.log; }
[ "$(run plume-style)" = plume ] || ko "style non gardé"; sleep 2; photo2 reglage-plume
run "swaymsg -q '[app_id=plume-systeme] kill'"; sleep 0.5
run "foot -a une sleep 999 > /dev/null 2>&1 &"; att 10 a_fenetre une; sleep 1; run "foot -a deux sleep 999 > /dev/null 2>&1 &"; att 10 a_fenetre deux; sleep 1; ranger Right; range deux d || ko "après retour, Win+Ctrl+→ : $(cadre deux)"
run "swaymsg -q '[app_id=une] focus'"; ranger Left; range une g || ko "après retour, Win+Ctrl+←"; touche -k Right; [ "$(actif)" = deux ] && range une g && ok "raccourcis de Plume revenus" || ko "raccourcis : $(actif)"
run "plume-style basculer"; att 6 barre_en_bas && run "plume-style basculer" && att 6 barre_en_haut && ok "plume-style basculer : aller et retour" || ko "basculer"
# --- au repos, la barre dort (elle se réveillait 30 fois par seconde, et lançait wpctl toutes les 2 s) ; un réglage la prévient
run "swaymsg -q '[app_id=\"une|deux\"] kill'"; sleep 4; p=$(pgrep -x plume-shell | head -1)
reveils() { awk '/^voluntary/ { print $2 }' /proc/$p/status; }
oublie; n=$(reveils); sleep 10; n=$(($(reveils) - n)); v=$(grep -c get-volume /tmp/lance.wpctl 2>/dev/null) || true
[ "$n" -lt 100 ] && [ "${v:-0}" -le 2 ] && ok "au repos, la barre dort : $n réveils en 10 s, volume relu ${v:-0} fois" || ko "barre au repos : $n réveils en 10 s, volume relu ${v:-0} fois"
oublie; run "swaymsg -q -t send_tick plume-etat"; att 1 grep -q get-volume /tmp/lance.wpctl && ok "volume réglé ailleurs : relu tout de suite" || ko "plume-etat"
# --- la configuration livrée, entière
mkdir -p /etc/sway/config.d /tmp/v/.config/sway /usr/share/plume; touch /usr/share/plume/wallpaper.png
cp $S/rootfs/etc/sway/config.d/*.conf /etc/sway/config.d/; cp /src/rootfs/etc/skel/.config/sway/config /tmp/v/
su esomnard -s /bin/sh -c "$U /tmp; WLR_BACKENDS=headless WLR_RENDERER=pixman sway -C -c /tmp/v/config" > /tmp/valide 2>&1 && ! grep -iE "error|overwrit" /tmp/valide && ok "configuration de sway livrée : aucune erreur" || { ko "configuration de sway"; cat /tmp/valide; }
un_aimant() { [ "$(pgrep -fc 'python3 /usr/bin/plume-aimant')" = 1 ]; }
pgrep -x plume-shell > /dev/null && att 6 un_aimant && ok "plume-shell et plume-aimant tournent toujours" || { ko "arrêtés"; pgrep -af plume; tail -20 /tmp/sway.log; }
