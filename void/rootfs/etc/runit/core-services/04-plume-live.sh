# Plume (Void) — réglages du système LIVE (clé USB) uniquement.
# L'utilisateur live (« plume ») est créé au démarrage par l'initramfs de Void :
# on lui donne les groupes du bureau (écran, son, wifi, bluetooth), et sa session s'ouvre toute seule,
# comme sur les clés d'Ubuntu ou de Debian : rien à l'écran ne disait son mot de passe.
if [ -r /etc/default/live.conf ]; then
	. /etc/default/live.conf
	echo plume-live > /etc/hostname
	for g in _seatd input network bluetooth storage lpadmin scanner; do
		usermod -aG "$g" "${USERNAME:-plume}" 2>/dev/null || true
	done
	# une seule fois : si on la ferme, l'écran de connexion revient (il rappelle le mot de passe)
	grep -q '^\[initial_session\]' /etc/greetd/config.toml ||
		printf '\n[initial_session]\ncommand = "env PLUME_SESSION=1 XDG_SESSION_TYPE=wayland dbus-run-session sway"\nuser = "%s"\n' "${USERNAME:-plume}" >> /etc/greetd/config.toml
	# la clé USB ne règle pas l'horloge du PC : Windows aurait ensuite une ou deux heures de décalage
	sed '/^rtcsync/d' /etc/chrony.conf > /run/plume-chrony.conf
	echo 'OPTS="-f /run/plume-chrony.conf"' > /etc/sv/chronyd/conf
fi
