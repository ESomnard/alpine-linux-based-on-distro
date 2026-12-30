# les boîtes de plume-systeme, du clic jusqu'au résultat : compte (créer, mot de passe, supprimer), démarrage, clavier
# (wtype -s 300 : la première touche se perdrait, son clavier virtuel vient d'apparaître)
rect_titre() { arbre | jq -r --arg t "$1" 'first(.. | objects | select(.app_id? != null and .name? == $t)) | .rect | "\(.x) \(.y) \(.width) \(.height)"'; }
bouton_bas() { set -- "$2" $(rect_titre "$1"); clic $(($2 + $4 - $1)) $(($3 + $5 - 34)); }   # bouton_bas TITRE DISTANCE-DU-BORD-DROIT
administrateur() { # la fenêtre du mot de passe administrateur
	att 10 a_fenetre plume-admin && ok "$1 : mot de passe administrateur demandé" || { ko "$1 : mot de passe administrateur pas demandé"; return; }
	sleep 1; run "wtype -s 300 motdepasse"; sleep 0.5; clic_coin plume-admin 60 38
}
run "plume-systeme comptes > /tmp/plume-systeme.log 2>&1 &"
att 15 titre plume-systeme Comptes || ko "page Comptes pas affichée"
sleep 1.5; clic 344 199
att 5 titre plume-systeme "Nouveau compte" && ok "formulaire « Nouveau compte »" || ko "formulaire pas ouvert"
sleep 1; run "wtype -s 300 'Zoé Martin' -k Tab -k Tab essai-mdp -k Tab essai-md"; photo formulaire
bouton_bas "Nouveau compte" 60; sleep 1; photo erreur
titre plume-systeme "Nouveau compte" >/dev/null && ! a_fenetre plume-admin >/dev/null && ok "mots de passe différents : rien n'est créé" || ko "mots de passe différents acceptés"
clic 800 $(($(rect_titre "Nouveau compte" | cut -d' ' -f2) + 169)); sleep 0.5; run "wtype -s 300 -k End p"; sleep 0.5; bouton_bas "Nouveau compte" 60
administrateur "création"
att 15 id zoe && ok "compte « zoe » créé (identifiant tiré du nom)" || ko "compte zoe absent"
att 5 grep -q '^zoe:\$6\$' /etc/shadow && [ "$(getent passwd zoe | cut -d: -f5)" = "Zoé Martin" ] && ! id -nG zoe | grep -qw wheel && ok "nom complet, mot de passe, compte standard" || ko "compte mal rempli : $(getent passwd zoe)"
sleep 2; photo cree
avant=$(getent shadow zoe)
clic 830 213; att 5 titre plume-systeme "Mot de passe de zoe" || ko "boîte « Mot de passe »"
sleep 1; run "wtype -s 300 autre-mdp"; clic 700 380; sleep 0.5; run "wtype -s 300 autre-mdp"; photo mdp; bouton_bas "Mot de passe de zoe" 60
change() { [ "$(getent shadow zoe)" != "$avant" ]; }
att 10 change && ok "mot de passe changé" || ko "mot de passe pas changé"
sleep 2; clic 1011 213
admin_zoe() { id -nG zoe | grep -qw wheel; }
att 10 admin_zoe && ok "rendu administrateur" || ko "pas administrateur"
sleep 2; clic 1180 213; sleep 1.5; photo supprimer; clic 815 447
sans_zoe() { ! id zoe; }
att 10 sans_zoe && [ ! -d /home/zoe ] && ok "compte et fichiers supprimés" || ko "compte zoe encore là"
sleep 1.5; photo supprime

# mon mot de passe : l'actuel est demandé (« passwd », qui change aussi celui du trousseau)
mien() { # mien ACTUEL NOUVEAU
	clic 1168 137; att 5 titre plume-systeme "Mon mot de passe" || ko "boîte « Mon mot de passe »"
	sleep 1; run "wtype -s 300 $1 -k Tab $2 -k Tab $2"; photo "mien-$1"; bouton_bas "Mon mot de passe" 60; sleep 2.5
}
avant=$(getent shadow esomnard); moi_change() { [ "$(getent shadow esomnard)" != "$avant" ]; }
mien faux nouveau-mdp; photo mien-refuse
moi_change && ko "changé avec un mauvais mot de passe actuel" || ok "mon mot de passe : mauvais actuel refusé"
mien motdepasse nouveau-mdp
moi_change && ok "mon mot de passe changé, sans administrateur" || ko "mon mot de passe n'a pas changé"
echo 'esomnard:motdepasse' | chpasswd -c SHA512

# une application au démarrage, un clavier de plus
run "plume-systeme demarrage >> /tmp/plume-systeme.log 2>&1 &"; att 10 titre plume-systeme "Au démarrage"; sleep 1
clic 361 183; att 5 titre plume-systeme "Ouvrir au démarrage" || ko "boîte « Ouvrir au démarrage »"
sleep 1; clic 690 358; sleep 1; photo demarrage; clic 598 360; sleep 0.8; bouton_bas "Ouvrir au démarrage" 60
une_appli() { [ "$(ls /home/esomnard/.config/autostart/*.desktop 2>/dev/null | wc -l)" = 1 ]; }
att 5 une_appli && [ -f /home/esomnard/.config/autostart/plume-calc.desktop ] && ok "application ajoutée au démarrage" || ko "rien dans autostart"
run "plume-systeme clavier >> /tmp/plume-systeme.log 2>&1 &"; att 10 titre plume-systeme "Langue et clavier"; sleep 1
clic 341 305; att 5 titre plume-systeme "Ajouter un clavier" || ko "boîte « Ajouter un clavier »"
sleep 1; run "wtype -s 300 bépo"; sleep 1; photo clavier; bouton_bas "Ajouter un clavier" 60
att 5 grep -q bepo /home/esomnard/.config/sway/entrees.conf && ok "clavier bépo ajouté" || { ko "clavier pas ajouté"; cat /home/esomnard/.config/sway/entrees.conf; }
sleep 1; photo fin
