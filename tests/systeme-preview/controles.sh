# chaque commande des réglages, jusqu'à son effet (la partie « boites » essaie déjà les boîtes de dialogue)
M=/home/esomnard C=$M/.config
echo '%wheel ALL=(ALL:ALL) NOPASSWD: ALL' > /etc/sudoers.d/zz-essai && chmod 440 /etc/sudoers.d/zz-essai   # le mot de passe est essayé ailleurs
install -m755 $S/rootfs/etc/plume/conf/plume-heure /usr/bin/plume-heure
# (le vrai pare-feu demande un noyau à lui : essayé en VM)
printf '#!/bin/sh\n[ $# = 0 ] && { cat /tmp/parefeu.etat; exit; }\necho "$*" >> /tmp/parefeu.txt\n' > /usr/bin/plume-parefeu
printf 'Pare-feu : ACTIF\n  22/tcp\n' > /tmp/parefeu.etat
printf 'LANG=fr_FR.UTF-8\n' > /etc/locale.conf; ln -sf /usr/share/zoneinfo/Europe/Paris /etc/localtime
mkdir -p /etc/greetd && printf '[terminal]\nvt = 7\n\n[default_session]\ncommand = "x"\nuser = "_greeter"\n' > /etc/greetd/config.toml
page() { run "plume-systeme $1 >> /tmp/plume-systeme.log 2>&1 &"; att 15 titre plume-systeme "$2" || ko "page $2 pas affichée"; sleep 1.2; }
molette() { run "vpointer 1280 800 wheel $1 $2 $3"; }
dans() { grep -qE -- "$1" "$2" 2>/dev/null; }
absent() { ! dans "$@"; }
sans() { [ ! -e "$1" ]; }
mesure_finie() { sleep 1; ! pgrep -x du && sleep 1.5 && ! pgrep -x du; }
essai() { t=$1; shift; att 8 "$@" && ok "$t" || { ko "$t"; photo "echec-$(echo "$t" | tr -dc a-z | cut -c1-20)"; }; }
JSON=$C/plume/entrees.json SW=$C/sway/entrees.conf

page clavier "Langue et clavier"
molette 1100 410 3; molette 1141 594 3; molette 1091 670 3; sleep 0.6
sans $JSON && dans "fr_FR" /etc/locale.conf && ok "molette sur une réglette ou une liste : rien ne change" || ko "la molette a changé un réglage"
clic 1160 410; essai "répétition des touches" absent "repeat_delay 400" $SW
clic 1066 243; essai "clavier mis en premier" dans "xkb_layout us,fr" $SW
clic 586 305; essai "claviers de l'écran de connexion" dans "XKB_DEFAULT_LAYOUT=us,fr" /etc/plume/clavier
sleep 1; clic 1200 167; essai "clavier retiré" dans "xkb_layout fr$" $SW
page clavier "Langue et clavier"; clic 1141 518; sleep 1; photo langues; clic 1093 640
att 45 dans "^LANG=en_US.UTF-8" /etc/locale.conf && ok "langue du système" || ko "langue du système"   # (la langue se compile : plusieurs secondes)
paris() { [ "$(readlink /etc/localtime)" = /usr/share/zoneinfo/Europe/Paris ]; }
ailleurs() { ! paris; }
sleep 1.5; clic 1091 594; sleep 1.5; photo fuseaux; clic 1091 654; essai "fuseau horaire : $(readlink /etc/localtime)" ailleurs

page souris "Souris et pavé tactile"
clic 1216 251; essai "souris : sans accélération" dans "accel_profile flat" $SW
clic 1216 411; essai "souris : défilement naturel" dans "pointer natural_scroll enabled" $SW
clic 1180 180; essai "souris : vitesse" absent "pointer pointer_accel 0.00" $SW
clic 1216 761; essai "pavé tactile : toucher pour cliquer" dans "touchpad tap disabled" $SW

page defaut "Applications par défaut"
clic 1194 166; sleep 1; photo defaut-liste; clic 1177 168; essai "application par défaut" dans "^x-scheme-handler/http=" $C/mimeapps.list

page parefeu "Pare-feu"; photo parefeu
clic 1200 261; essai "pare-feu : port fermé" dans "^fermer 22/tcp" /tmp/parefeu.txt
sleep 1; clic 330 323; run "wtype -s 300 8080"; clic 578 323; essai "pare-feu : port ouvert" dans "^ouvrir 8080/tcp" /tmp/parefeu.txt
sleep 1; clic 1216 146; essai "pare-feu : coupé" dans "^desactiver" /tmp/parefeu.txt

run "mkdir -p $C/autostart $M/.cache/essai && cp /usr/share/applications/plume-calc.desktop $C/autostart/ && head -c 3000000 /dev/urandom > $M/.cache/essai/x"
page demarrage "Au démarrage"; photo demarrage
clic 1125 162; essai "démarrage : application coupée" dans "^Hidden=true" $C/autostart/plume-calc.desktop
clic 1200 162; essai "démarrage : application retirée" sans $C/autostart/plume-calc.desktop

mkdir -p /var/cache/xbps && head -c 5000000 /dev/urandom > /var/cache/xbps/essai-1.0_1.x86_64.xbps
page stockage Stockage; att 60 mesure_finie; sleep 1; photo stockage
clic 1194 307; essai "stockage : paquets téléchargés supprimés" sans /var/cache/xbps/essai-1.0_1.x86_64.xbps
att 60 mesure_finie; sleep 1; clic 1194 307; sleep 1.5; photo stockage-question; clic 703 447
essai "stockage : fichiers temporaires supprimés" sans $M/.cache/essai
sed -i 's|"/etc/hostname"|"/tmp/nom"|; s|"/etc/hosts"|"/tmp/hotes"|' /usr/lib/plume/systeme-admin   # Docker tient les vrais
page apropos "À propos"
clic 1029 137; run "wtype -s 300 -M ctrl a -m ctrl pc-du-salon"; clic 1185 137; essai "PC renommé" dans "^pc-du-salon$" /tmp/nom
sleep 1; clic 290 489; sleep 0.5; run "timeout 3 wl-paste" > /tmp/colle.txt 2>/dev/null; essai "à propos : copié" dans "^Noyau : " /tmp/colle.txt

page comptes Comptes
clic 1216 270; essai "connexion automatique" dans 'user = "esomnard"' /etc/greetd/config.toml
sleep 1; clic 1216 270; essai "connexion automatique coupée" absent 'user = "esomnard"' /etc/greetd/config.toml
