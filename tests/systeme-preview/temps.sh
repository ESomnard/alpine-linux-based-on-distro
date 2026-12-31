# contrôle parental : limites réglées à la souris, puis plume-temps avec une horloge choisie et un vrai pare-feu
R=/etc/plume/temps/lea E=/var/lib/plume/temps
useradd -m -c "Léa" lea && echo 'lea:motdepasse' | chpasswd -c SHA512
echo '%wheel ALL=(ALL:ALL) NOPASSWD: ALL' > /etc/sudoers.d/zz-essai && chmod 440 /etc/sudoers.d/zz-essai   # le mot de passe est essayé ailleurs
printf '#!/bin/sh\ncat /tmp/etat-$2 2>/dev/null || echo offline\n' > /usr/local/bin/loginctl; chmod 755 /usr/local/bin/loginctl

# --- réglages
page() { run "plume-systeme comptes >> /tmp/plume-systeme.log 2>&1 &"; att 15 titre plume-systeme Comptes; sleep 1.5; }
rect_titre() { arbre | jq -r --arg t "$1" 'first(.. | objects | select(.app_id? != null and .name? == $t)) | .rect | "\(.x) \(.y) \(.width) \(.height)"'; }
page; photo comptes
clic 1191 368; att 5 titre plume-systeme "Limites de Léa" && ok "boîte « Limites de Léa »" || ko "boîte « Limites de Léa »"; sleep 1; photo boite
# au clavier : par jour (semaine) sans limite -> 30 min -> 1 h ; puis « pas avant », « pas après »
run "wtype -s 400 -k space -s 300 -k Down -s 100 -k Down -s 100 -k Return -s 300 -k Tab"; photo choix
set -- $(rect_titre "Limites de Léa"); clic $(($1 + $3 - 60)) $(($2 + $4 - 34))
att 6 grep -qx "semaine=60 00:00 24:00" $R && ok "limite écrite : $(head -1 $R)" || { ko "limites"; cat $R; }
sleep 1.5; photo apres
grep -q "^weekend=0 00:00 24:00$" $R && ! grep -q filtre $R && ok "le reste : sans limite" || ko "week-end ou filtre inattendu"
clic 1000 388; att 6 test -s $E/lea.jour && [ "$(cut -d' ' -f3 $E/lea.jour)" = 900 ] && ok "+ 15 min" || { ko "+ 15 min"; cat $E/lea.jour; }
sleep 1; photo bonus
A=/usr/lib/plume/systeme-admin
! $A temps esomnard 60 08:00 20:00 0 00:00 24:00 non 2> /tmp/r && grep -q administrateur /tmp/r && ok "administrateur : refusé, avec la raison" || ko "limites sur un administrateur"
! $A temps lea 60 20:00 08:00 0 00:00 24:00 non 2>/dev/null && ! $A temps lea '60;id' 08:00 20:00 0 00:00 24:00 non 2>/dev/null && ok "valeurs impossibles refusées" || ko "valeurs impossibles acceptées"

# --- le temps qui reste
t() { PLUME_TEMPS_MAINTENANT=$(date -d "$1" +%s); export PLUME_TEMPS_MAINTENANT; }
est() { r=$(plume-temps lea); [ "$r" = "$2" ] && ok "$1 : $r" || ko "$1 : « $r » au lieu de « $2 »"; }
refuse() { grep -qx lea $E/refuses; }
use() { echo "$(date -d "@$PLUME_TEMPS_MAINTENANT" +%F) $1 0 0" > $E/lea.jour; }
rm -f $E/lea.jour
$A temps lea 120 08:00 20:00 0 09:30 24:00 non > /dev/null
t "2026-12-30 17:00"; plume-temps --tour; est "mercredi 17 h" "Encore 2 h (0 min aujourd'hui)."
t "2026-12-30 19:30"; est "mercredi 19 h 30" "Encore 30 min (0 min aujourd'hui)."
use 6300; est "1 h 45 utilisées" "Encore 15 min (1 h 45 aujourd'hui)."
use 7200; plume-temps --tour; est "2 h utilisées" "Temps d'écran fini pour aujourd'hui (2 h aujourd'hui)."
refuse && [ "$(cat $E/lea.refus)" = "Temps d'écran fini pour aujourd'hui" ] && ok "connexion refusée" || ko "pas refusée"
[ "$(plume-temps ajouter lea 30)" = "Encore 30 min (2 h aujourd'hui)." ] && ! refuse && ok "encore 30 min : acceptée" || ko "ajouter 30 min"
t "2026-12-30 20:10"; est "20 h 10, prolongé jusqu'à 20 h 30" "Encore 20 min (2 h aujourd'hui)."
t "2026-12-30 20:31"; est "20 h 31" "Pas après 20 h (2 h aujourd'hui)."
t "2026-12-31 07:59"; est "jeudi 7 h 59" "Pas avant 8 h (0 min aujourd'hui)."
t "2027-01-02 09:29"; est "samedi 9 h 29" "Pas avant 9 h 30 (0 min aujourd'hui)."
t "2027-01-02 23:50"; plume-temps ajouter lea 30 > /dev/null; t "2027-01-03 00:10"; est "dimanche 0 h 10, prolongé" "Encore 20 min (0 min aujourd'hui)."
t "2027-01-04 09:00"; use 9000; [ "$(plume-temps ajouter lea 15)" = "Encore 15 min (2 h 30 aujourd'hui)." ] && ok "+ 15 min après un dépassement : 15 min" || ko "+ 15 min après un dépassement"

# --- prévenue, dans sa session à elle, par un service qui n'a ni langue ni écran (comme sous runit)
mkdir -pm700 /tmp/rt-lea && chown lea /tmp/rt-lea; printf 'exec mako\n' > /tmp/sway-lea.conf
su lea -s /bin/sh -c 'export XDG_RUNTIME_DIR=/tmp/rt-lea WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1; dbus-run-session sway -c /tmp/sway-lea.conf > /dev/null 2>&1 &'
att 10 pgrep -u lea -x mako; sleep 1; use 6960; echo active > /tmp/etat-lea
env -i PATH="$PATH" PLUME_TEMPS_MAINTENANT="$PLUME_TEMPS_MAINTENANT" plume-temps --tour
su lea -s /bin/sh -c "env $(tr '\0' '\n' < "/proc/$(pgrep -u lea -x sway)/environ" | grep ^DBUS_SESSION) makoctl list" > /tmp/r 2>&1
grep -q "Encore [1-5] min" /tmp/r && [ "$(cat /run/plume-temps/lea)" = 5 ] && ok "prévenue : $(grep -o 'Encore.*' /tmp/r)" || { ko "pas prévenue"; cat /tmp/r; }
pkill -KILL -u lea; rm -f /tmp/etat-lea

# --- ce qui compte : session ouverte et déverrouillée ; à la fin elle se ferme
use 0; echo active > /tmp/etat-lea; plume-temps --tour; sleep 3; plume-temps --tour; u=$(cut -d' ' -f2 $E/lea.jour)
[ "$u" -ge 2 ] && [ "$u" -le 8 ] && ok "session ouverte : $u s comptées" || ko "session ouverte : $u s comptées"
cp /bin/sleep /usr/bin/plume-hud; su lea -s /bin/sh -c '/usr/bin/plume-hud 60 &'; sleep 2; plume-temps --tour
[ "$(cut -d' ' -f2 $E/lea.jour)" = "$u" ] && ok "écran verrouillé : rien de compté" || ko "compté pendant le verrouillage"
pkill -x plume-hud; su lea -s /bin/sh -c 'cp /bin/sleep /tmp/plume-hud; /tmp/plume-hud 60 &'; sleep 2; plume-temps --tour
[ "$(cut -d' ' -f2 $E/lea.jour)" -gt "$u" ] && ok "faux verrou (programme renommé) : compté quand même" || ko "un programme nommé plume-hud arrête le compte"
pkill -x plume-hud; use 7199; sleep 2; su lea -s /bin/sh -c 'sleep 300 &'
plume-temps --tour; refuse && ! pgrep -u lea > /dev/null && ok "temps fini : session fermée" || ko "session toujours ouverte"
rm /tmp/etat-lea

# --- sites pour adultes (en vrai : DNS du réseau, puis DNS qui filtre)
dns() { # adresse d'un site, vue par ce compte (la connexion du PC qui teste peut couper : trois minutes au plus)
	for i in $(seq 30); do a=$(su "$1" -s /bin/sh -c "timeout 6 getent ahostsv4 $2" | awk 'NR == 1 { print $1 }'); [ -z "$a" ] || break; sleep 1; done
	echo "$a"
}
echo "nameserver 1.1.1.1" > /etc/resolv.conf; T=nft; F="list table inet plume-famille"
avant=$(dns lea pornhub.com); $A temps lea 120 08:00 20:00 0 09:30 24:00 oui > /dev/null
apres=$(dns lea pornhub.com) autre=$(dns esomnard pornhub.com) normal=$(dns lea example.com)
[ -n "$avant" ] && [ -n "$normal" ] && [ "$apres" != "$avant" ] && [ -n "$autre" ] && [ "$autre" != "$apres" ] && ok "filtre : bloqué pour Léa seulement, les autres sites s'ouvrent" ||
	ko "filtre : avant $avant, après $apres, autre compte $autre, example.com $normal"
grep -q '"Locked": true' /etc/firefox/policies/policies.json && ok "Firefox : DNS chiffré coupé" || ko "règle Firefox"
$T flush ruleset; plume-temps --tour; $T $F > /dev/null 2>&1 && ok "filtre remis après un rechargement du pare-feu" || ko "filtre pas remis"

# --- supprimer les limites, ou le compte : plus rien ne reste
$A temps lea 0 00:00 24:00 0 00:00 24:00 non > /dev/null; [ ! -e $R ] && ! $T $F > /dev/null 2>&1 && [ ! -e /etc/firefox/policies/policies.json ] && ok "limites et filtre retirés" || ko "limites encore là"
$A temps lea 1 08:00 08:01 0 00:00 24:00 non > /dev/null; $A compte-supprimer lea effacer > /dev/null; [ ! -e $R ] && ! refuse && ok "compte supprimé : ses limites aussi" || ko "limites d'un compte supprimé"
