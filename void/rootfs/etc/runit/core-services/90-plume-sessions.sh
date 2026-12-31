# Plume (Void) — elogind (sessions) est lancé par D-Bus à la première connexion, celle de l'écran de connexion.
# Pas de service runit en plus : les deux partaient en même temps, et le perdant montait un /run/user vide
# par-dessus le dossier de la session à peine ouverte (le bureau se refermait), puis réessayait chaque seconde.
# Ici, avant toute connexion, ce que ce service préparait (/usr/libexec/elogind/elogind.wrapper).
for _d in /run/systemd /run/user; do
	mkdir -p "$_d"
	mountpoint -q "$_d" || mount -t tmpfs -o nosuid,nodev,noexec,mode=0755 none "$_d"
done
if [ -d /sys/fs/cgroup ]; then
	mkdir -p /sys/fs/cgroup/elogind
	mountpoint -q /sys/fs/cgroup/elogind || mount -t cgroup -o none,name=elogind cgroup /sys/fs/cgroup/elogind
fi
unset _d
