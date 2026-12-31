#!/bin/sh
# Vérifie que tout ce que Plume propose d'installer existe encore : le catalogue de la Logithèque et les packs
# émulation. Un seul nom disparu et Flatpak ou xbps refuse toute la liste. À relancer de temps en temps (Internet, Docker).
#   ./tests/catalogues.sh
set -u
cd "$(dirname "$0")/.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
FAIL=0
ko() { echo "ÉCHEC  $*"; FAIL=1; }
champ() { awk -F'|' -v n="$1" '!/^#/ && NF > 3 { gsub(/^ +| +$/, "", $n); n2 = split($n, l, " "); for (i = 1; i <= n2; i++) print l[i] }' "$2"; }
variable() { # NOM FICHIER : les mots de NOM="… …", sur une ou plusieurs lignes
	awk -v v="$1" 'sub("^" v "=\"", "") { dans = 1 } dans { fin = sub(/"$/, ""); print; if (fin) exit }' "$2" | tr ' ' '\n' | grep .
}

# Flathub
E_VOID=void/rootfs/etc/plume/conf/plume-emulation
{ champ 4 void/catalogue.txt; variable FLATHUB $E_VOID; } | sort -u > "$T/flathub"
: > "$T/reponses"
xargs -P 8 -I{} sh -c 'c=$(curl -s -m 20 --retry 6 --retry-all-errors -o /dev/null -w "%{http_code}" "https://flathub.org/api/v2/appstream/{}"); echo "$c {}"' < "$T/flathub" >> "$T/reponses"
while read -r c a; do
	case "$c" in 200) ;; 000 | 5??) ko "Flathub ne répond pas pour $a ($c) : à relancer" ;; *) ko "$a n'est plus sur Flathub ($c)" ;; esac
done < "$T/reponses"
echo "Flathub : $(grep -c '^200 ' "$T/reponses") applications sur $(wc -l < "$T/flathub")"

# paquets Void (ceux de Plume viennent de notre dépôt)
{ champ 3 void/catalogue.txt; variable VOID $E_VOID; } | sort -u > "$T/void"
docker run --rm --platform linux/amd64 -v "$PWD/void/xbps-patient":/xbps-patient:ro -v "$T":/t:ro "${PLUME_IMAGE:-ghcr.io/void-linux/void-glibc-full:latest}" sh -c '
	echo repository=https://repo-default.voidlinux.org/current/nonfree > /etc/xbps.d/90-nonfree.conf
	/xbps-patient -S > /dev/null 2>&1 || { echo "INJOIGNABLE"; exit; }
	while read -r p; do xbps-query -R -p pkgver "$p" > /dev/null 2>&1 || echo "$p"; done < /t/void' > "$T/void.absents"
while read -r p; do
	case "$p" in
	INJOIGNABLE) ko "dépôt de Void injoignable : à relancer" ;;
	*) grep -qE "(paquet|finir) $p " void/depot-inside.sh || ko "$p n'est plus dans les dépôts de Void" ;;
	esac
done < "$T/void.absents"
echo "Void : $(wc -l < "$T/void") paquets vérifiés"

[ $FAIL = 0 ] && echo "SUCCÈS : tout ce que Plume propose existe"
exit $FAIL
