#!/bin/sh
# Plume (Void) — installateur graphique (session live) : questions à la souris,
# puis l'installation (install.sh --auto) se déroule dans le terminal Plume.
set -u
command -v yad >/dev/null || exec plume-terminal sh -c 'sudo sh /etc/plume/install.sh; exec bash'

TITRE="Installer Plume Linux"
erreur() { yad --name plume-installer --title "$TITRE" --image dialog-error --text "$1" --button "Corriger:0" --center --width 420 >/dev/null 2>&1; }

# choix possibles : un disque entier, ou seulement son espace libre (à côté de Windows) ;
# ni la clé USB du live, ni les CD, ni la mémoire compressée
CHOIX=$(sudo sh /etc/plume/install.sh --disques)
[ -n "$CHOIX" ] || { yad --name plume-installer --title "$TITRE" --image dialog-error --text "Aucun disque trouvé pour installer Plume." --button OK:0 --center; exit 1; }
DISQUES=$(printf '%s\n' "$CHOIX" | cut -d'|' -f3 | paste -sd'!' -)

# Windows est là, mais on ne peut pas (encore) s'installer à côté : dire comment faire
AIDE=""
if lsblk -rno FSTYPE | grep -qiE '^(ntfs|bitlocker)$' && ! printf '%s\n' "$CHOIX" | grep -q '|libre|'; then
	if [ -d /sys/firmware/efi ]; then
		AIDE="\n\n<b>Pour garder Windows</b>, il faut lui prendre au moins 20 Go : dans Windows, clic droit sur Démarrer › Gestion des disques › clic droit sur C: › Réduire le volume. Puis relance cet installateur."
	else
		AIDE="\n\n<b>Pour garder Windows</b>, démarre cette clé en mode UEFI (menu de démarrage du PC : choisis la ligne « UEFI » de la clé)."
	fi
fi

N="" U="" M="plume" F="Europe/Paris" C="FALSE" A="TRUE" K="fr"
while :; do
	R=$(yad --name plume-installer --title "$TITRE" --window-icon system-software-install --center --width 640 \
		--form --separator='\n' --item-separator='!' \
		--text "<big><b>Installer Plume Linux sur ce PC</b></big>\n\nDurée : 5 à 15 minutes, sans Internet.$AIDE" \
		--field "Où installer:CB" "$DISQUES" \
		--field "Ton nom (affiché, accents et espaces permis)" "$N" \
		--field "Ton identifiant pour te connecter (majuscules permises, sans espace)" "$U" \
		--field "Mot de passe:H" "" \
		--field "Mot de passe (encore une fois):H" "" \
		--field "Nom de l'ordinateur" "$M" \
		--field "Clavier:CB" "^$K!fr!us!be!ch!ca!de!es!it" \
		--field "Fuseau horaire" "$F" \
		--field "Chiffrer le disque (protège tes fichiers si le PC est volé):CHK" "$C" \
		--field "Phrase secrète du chiffrement (8 caractères min., demandée à chaque démarrage):H" "" \
		--field "Garder les applications (Firefox, lecteur vidéo…):CHK" "$A" \
		--button "Annuler:1" --button "Continuer:0") || exit 0
	{ read -r D; read -r N; read -r U; read -r P1; read -r P2; read -r M; read -r K; read -r F; read -r C; read -r PH; read -r A; } <<EOF
$R
EOF
	LIGNE=$(printf '%s\n' "$CHOIX" | awk -F'|' -v d="$D" '$3 == d { print $1 "|" $2; exit }')
	[ -n "$LIGNE" ] || { erreur "Choisis où installer Plume."; continue; }
	DISQUE=/dev/${LIGNE%|*} ESPACE=${LIGNE#*|}
	# le disque choisi passe en premier si une réponse est à corriger
	DISQUES="$D$(printf '%s\n' "$CHOIX" | cut -d'|' -f3 | grep -vxF "$D" | sed 's/^/!/' | tr -d '\n')"
	echo "$U" | grep -Eq '^[A-Za-z_][A-Za-z0-9._-]{0,31}$' || { erreur "Identifiant invalide : lettres, chiffres, . - ou _, sans espace ni accent (ex. : Marie)."; continue; }
	[ -n "$P1" ] || { erreur "Choisis un mot de passe."; continue; }
	[ "$P1" = "$P2" ] || { erreur "Les deux mots de passe sont différents."; continue; }
	echo "$M" | grep -Eq '^[a-zA-Z0-9-]+$' || M=plume
	[ -f "/usr/share/zoneinfo/$F" ] || { erreur "Fuseau horaire inconnu : $F (ex. : Europe/Paris, America/Montreal)."; continue; }
	if [ "$C" = TRUE ] && [ ${#PH} -lt 8 ]; then erreur "Phrase secrète trop courte (8 caractères minimum)."; continue; fi
	break
done

if [ "$ESPACE" = libre ]; then
	QUOI="Plume s'installe dans l'espace libre : <b>$D</b>." OUI="Installer:0"
else
	QUOI="Tout le contenu du disque va être <b>effacé</b> : <b>$D</b>." OUI="Effacer et installer:0"
fi
yad --name plume-installer --title "$TITRE" --image dialog-warning --center --width 460 \
	--text "<b>Dernière vérification</b>\n\n$QUOI\nCompte : <b>$U</b> — clavier $K — chiffrement : $([ "$C" = TRUE ] && echo oui || echo non)" \
	--button "Annuler:1" --button "$OUI" || exit 0

# réglages pour install.sh --auto (lisibles par toi seul, effacés à la fin)
q() { printf "'%s'" "$(printf '%s' "$1" | sed "s/'/'\\\\''/g")"; }
umask 077
CONF=$(mktemp /tmp/plume-installer.XXXXXX)
{
	echo "DISQUE=$(q "$DISQUE")"
	echo "ESPACE=$(q "$ESPACE")"
	echo "NOM_COMPLET=$(q "$N")"
	echo "UTILISATEUR=$(q "$U")"
	echo "MOT_DE_PASSE=$(q "$P1")"
	echo "CLAVIER=$(q "$K")"
	echo "FUSEAU=$(q "$F")"
	echo "MACHINE=$(q "$M")"
	echo "APPLIS=$([ "$A" = TRUE ] && echo oui || echo non)"
	echo "CHIFFREMENT=$([ "$C" = TRUE ] && echo oui || echo non)"
	echo "PHRASE_CHIFFREMENT=$(q "$PH")"
	echo "REDEMARRER=non"
} > "$CONF"

exec plume-terminal -T "Installation de Plume" sh -c "
	sudo sh /etc/plume/install.sh --auto '$CONF'; r=\$?
	rm -f '$CONF'
	echo
	if [ \$r -eq 0 ]; then
		printf 'Plume est installé ! Retire la clé USB, puis Entrée pour redémarrer (n + Entrée pour rester) : '
		read a; case \"\$a\" in n*|N*) exec bash ;; esac
		sudo reboot
	else
		echo 'L installation a échoué (voir ci-dessus). Rien n a été changé si le partitionnement n a pas commencé.'
		exec bash
	fi"
