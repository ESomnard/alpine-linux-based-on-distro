H=/home/esomnard
mkdir -p $H/dl $H/.config/autostart && cd $H/dl
printf '#!/bin/sh\necho "appimage lancee $APPIMAGE_EXTRACT_AND_RUN" > /tmp/appimage.txt\n' > "Mon Appli-1.2-x86_64.AppImage"
printf 'MZ\220\0\3\0\0\0' > setup.exe; printf '!<arch>\ndebian-binary   ' > foot_1.0_amd64.deb; printf '\355\253\356\333\3\0' > vlc-3.0-1.x86_64.rpm
printf 'PK\3\4' > a.zip; printf '%%PDF-1.4\n' > a.pdf; echo bonjour > a.txt; printf '# titre\n' > a.md; printf '[Flatpak Ref]\nName=x\n' > a.flatpakref
cp /src/void/icones/plume-calc.svg a.svg; printf '\320\317\021\340\241\261\032\341' > a.msi
printf '[Desktop Entry]\nType=Application\nName=Un\nExec=sh -c "echo un > /tmp/auto-un"\n' > $H/.config/autostart/un.desktop
printf '[Desktop Entry]\nType=Application\nName=Deux\nExec=sh -c "echo deux > /tmp/auto-deux"\nHidden=true\n' > $H/.config/autostart/deux.desktop
printf '[Desktop Entry]\nType=Application\nName=Trois\nExec=sh -c "echo trois > /tmp/auto-trois"\nOnlyShowIn=GNOME;\n' > $H/.config/autostart/trois.desktop
chown -R esomnard $H; cd /
defaut() { # defaut FICHIER ATTENDU : par quelle appli le gestionnaire de fichiers l'ouvre
	t=$(run "gio info -a standard::content-type 'dl/$1'" | sed -n 's/.*content-type: //p')
	d=$(run "gio mime '$t'" | sed -n '1s/.*[:»] *//p')
	[ "$d" = "$2" ] && ok "$1 ($t) : $2" || ko "$1 ($t) : « $d » au lieu de $2"
}
defaut "Mon Appli-1.2-x86_64.AppImage" plume-ouvrir.desktop
for f in setup.exe a.msi foot_1.0_amd64.deb vlc-3.0-1.x86_64.rpm a.flatpakref; do defaut $f plume-ouvrir.desktop; done
for f in a.txt a.md; do defaut $f plume-notes.desktop; done
defaut a.zip xarchiver.desktop; defaut a.svg imv.desktop; defaut a.pdf org.pwmt.zathura.desktop

run "plume-demarrage --liste" > /tmp/liste; grep -qx un /tmp/liste && [ "$(wc -l < /tmp/liste)" = 1 ] && ok "au démarrage : seulement les applis actives" || { ko "liste au démarrage"; cat /tmp/liste; }
run "plume-demarrage"; att 5 test -f /tmp/auto-un && [ ! -e /tmp/auto-deux ] && [ ! -e /tmp/auto-trois ] && ok "au démarrage : lancée" || ko "plume-demarrage n'a rien lancé"

fenetre_de() { arbre | jq -e --arg t "$1" '[.. | objects | select(.name? == $t)] | length > 0'; }
run "plume-ouvrir 'dl/Mon Appli-1.2-x86_64.AppImage' > /tmp/ouvrir.log 2>&1 &"
att 15 fenetre_de "Ouvrir une application" && ok "AppImage pas encore exécutable : demande d'abord" || { ko "pas de question"; cat /tmp/ouvrir.log; }
sleep 1; photo appimage; [ ! -e /tmp/appimage.txt ] && ok "rien lancé sans accord" || ko "lancée sans demander"
run "pkill -f 'lib/plume/[d]ialogue'" || true; sleep 1; [ ! -x "$H/dl/Mon Appli-1.2-x86_64.AppImage" ] && ok "refus : le fichier ne change pas" || ko "rendue exécutable malgré le refus"
cp "$H/dl/Mon Appli-1.2-x86_64.AppImage" "$H/dl/L'outil 100% \$HOME-2.0.AppImage"; chown esomnard $H/dl/*
run "plume-ouvrir \"dl/L'outil 100% \\\$HOME-2.0.AppImage\" > /tmp/ouvrir.log 2>&1 &"; att 15 fenetre_de "Ouvrir une application"; sleep 1; clic 695 459
att 8 grep -q lancee /tmp/appimage.txt && [ -x "$H/Applications/L'outil 100% \$HOME-2.0.AppImage" ] && ok "AppImage rangée dans ~/Applications et lancée" || { ko "ajout aux applications"; ls -la $H/Applications; cat /tmp/ouvrir.log; }
rm -f /tmp/appimage.txt; D=$(ls $H/.local/share/applications/appimage-*.desktop); cat "$D"
run "gio launch '$D'" || true; att 8 grep -q lancee /tmp/appimage.txt && ok "relancée depuis la grille des applications (nom avec ', % et \$)" || ko "raccourci de l'AppImage"
rm -f /tmp/appimage.txt; chmod +x "$H/dl/Mon Appli-1.2-x86_64.AppImage"; run "plume-ouvrir 'dl/Mon Appli-1.2-x86_64.AppImage'"
grep -q "lancee" /tmp/appimage.txt && ok "AppImage acceptée : lancée" || ko "AppImage pas lancée"
run "plume-ouvrir dl/setup.exe > /tmp/ouvrir.log 2>&1 &"; att 10 fenetre_de "Programme Windows" && ok ".exe : explique quoi faire" || ko ".exe"
sleep 1; photo exe; run "pkill -f 'lib/plume/[d]ialogue'" || true
xbps-install -S >/dev/null 2>&1 || true
run "plume-ouvrir dl/foot_1.0_amd64.deb > /tmp/ouvrir.log 2>&1 &"; att 15 fenetre_de "Paquet Debian et Ubuntu" && ok ".deb : propose le paquet Void" || ko ".deb"
sleep 1; photo deb; run "pkill -f 'lib/plume/[d]ialogue'" || true
sleep 1; pastilles plume-dialogue plume-ouvrir dl/setup.exe
