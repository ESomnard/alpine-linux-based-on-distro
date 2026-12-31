# Plume — avant l'arrêt, une installation ou une mise à jour en cours va jusqu'au bout (10 minutes au plus) :
# coupée au milieu, elle laisserait des paquets à moitié installés, voire un noyau incomplet.
# (lu par /etc/runit/3, avant l'arrêt des services et des applications)
if [ -e /var/db/xbps/lock ] && ! flock -n /var/db/xbps/lock true; then
	msg "Installation en cours : arrêt dès qu'elle sera finie..."
	flock -w 600 /var/db/xbps/lock true || msg_warn "toujours en cours après 10 minutes : arrêt quand même"
fi
