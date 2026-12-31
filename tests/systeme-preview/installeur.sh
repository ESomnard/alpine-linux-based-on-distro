# installateur graphique (session live) : choix « à côté de Windows » ou disque entier, réponses transmises à install.sh
mkdir -p /etc/plume
cat > /etc/plume/install.sh <<'F'
if [ "$1" = --disques ]; then
	[ -f /tmp/sans-place ] || echo "nvme0n1|libre|nvme0n1 — à côté de Windows, dans les 60 Go libres (rien n'est effacé)"
	echo "nvme0n1|tout|nvme0n1 — 512 Go Samsung SSD 980 (Windows) : TOUT effacer"
	echo "sda|tout|sda — 1 To Seagate : TOUT effacer"
else
	cp "$2" /tmp/reponses; chmod 644 /tmp/reponses; echo "Installation terminée."
fi
F
printf '#!/bin/sh\nexec "$@"\n' > /usr/local/bin/sudo
printf '#!/bin/sh\necho ntfs\n' > /usr/local/bin/lsblk
printf '#!/bin/sh\nwhile [ $# -gt 0 ]; do [ "$1" = -T ] && shift 2 && continue; break; done\nexec "$@" </dev/null > /tmp/terminal.log 2>&1\n' > /usr/local/bin/plume-terminal
printf '#!/bin/sh\necho redemarre > /tmp/redemarre\n' > /usr/local/bin/reboot
chmod 755 /usr/local/bin/*
fenetres() { arbre | jq '[.. | objects | select(.app_id? == "plume-installer")] | length'; }
yad_n() { [ "$(fenetres)" = "$1" ]; }
sans_yad() { yad_n 0; }
lance() { run "sh /src/void/rootfs/etc/plume/installer-graphique.sh > /tmp/installeur.log 2>&1 &"; att 15 yad_n 1 || { ko "pas de fenêtre"; cat /tmp/installeur.log; }; sleep 1.5; }
lance; photo choix
run "wtype -s 500 -k Tab 'Léa Essai' -k Tab lea -k Tab 'mot de passe 1' -k Tab 'mot de passe 1' -k Tab -k Tab -k Tab"; sleep 1; photo rempli
clic 1220 776; sleep 1.5; photo confirmation; clic 1220 776
att 8 test -s /tmp/reponses && ok "réponses transmises à l'installation" || { ko "pas de réponses"; cat /tmp/installeur.log /tmp/terminal.log; }
att 8 sans_yad || ko "fenêtre restée ouverte"
( . /tmp/reponses; [ "$DISQUE|$ESPACE|$NOM_COMPLET|$UTILISATEUR|$MOT_DE_PASSE|$FUSEAU|$CHIFFREMENT" = "/dev/nvme0n1|libre|Léa Essai|lea|mot de passe 1|Europe/Paris|non" ] ) &&
	ok "à côté de Windows : disque, espace libre, compte" || { ko "réponses"; sed 's/MOT_DE_PASSE=.*/MOT_DE_PASSE=…/' /tmp/reponses; }
[ "$(ls /tmp/plume-installer.* 2>/dev/null | wc -l)" = 0 ] && ok "fichier du mot de passe effacé" || ko "mot de passe resté dans /tmp"

# Windows présent, mais pas de place libre : l'aide, puis une erreur corrigée, puis tout le disque
rm -f /tmp/reponses; touch /tmp/sans-place
lance; photo sans-place
run "wtype -s 500 -k Tab L\'Été -k Tab lea -k Tab azerty -k Tab azertu"; clic 1220 776; sleep 1.5; photo erreur
clic 1220 776; att 5 yad_n 1; sleep 1.5
run "wtype -s 500 -k Tab -k Tab -k Tab azerty -k Tab azerty"; clic 1220 776; sleep 1.5; photo effacer; clic 1220 776
att 8 test -s /tmp/reponses && ( . /tmp/reponses; [ "$DISQUE|$ESPACE|$NOM_COMPLET|$UTILISATEUR|$MOT_DE_PASSE" = "/dev/nvme0n1|tout|L'Été|lea|azerty" ] ) &&
	ok "mots de passe différents : signalé, corrigé ; disque entier" || { ko "deuxième passage"; cat /tmp/reponses /tmp/installeur.log; }
