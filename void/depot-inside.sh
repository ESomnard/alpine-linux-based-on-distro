#!/bin/sh
# Dans le conteneur Void : compile chaque composant Plume, en fait un paquet .xbps,
# signe le tout et crée l'index -> /work/out/depot-void/x86_64/
# Variables : VERSION (paquets/VERSION), REL (révision)
set -eu
W=/work
OUT=$W/out/depot-void/x86_64
ARCH=x86_64
: "${VERSION:=$(cat $W/paquets/VERSION)}"
: "${REL:=1}"

echo "==> Outils de compilation"
install -m755 "$W/void/xbps-patient" /usr/local/bin/xbps-install   # passe avant /usr/bin : réessaie quand le réseau coupe
export PLUME_ESSAIS=60
xbps-install -Syu xbps >/dev/null 2>&1 || true
xbps-install -Sy gcc make pkg-config wayland-devel wayland-protocols cairo-devel pango-devel \
	libxkbcommon-devel gtk+3-devel pam-devel libvterm-devel librsvg-devel gdk-pixbuf-devel dejavu-fonts-ttf \
	openssl openssl-devel qrencode-devel curl unzip SDL2-devel libjpeg-turbo-devel libglvnd-devel \
	python3 cldr-emoji-annotation unicode-emoji >/dev/null

# clé de signature Void (créée une seule fois, gardée dans cles/, jamais publiée)
KEY=$W/cles/plume-void.pem
if [ ! -f "$KEY" ]; then
	echo "==> Nouvelle clé de signature Plume (Void)"
	openssl genrsa -out "$KEY" 4096 2>/dev/null
	chmod 600 "$KEY"
fi

rm -rf "$OUT" && mkdir -p "$OUT"
D=/tmp/plume-dest
WLR=$W/void/protocoles
RT="wayland>=0 cairo>=0 pango>=0 libxkbcommon>=0"

# paquet NOM DOSSIER "description" "dépendances" [arch]
paquet() {
	nom=$1 dir=$2 desc=$3 dep=$4 arch=${5:-$ARCH}
	rm -rf "$D" /tmp/b && cp -r "$W/$dir" /tmp/b
	make -s -C /tmp/b clean >/dev/null 2>&1 || true
	# PLUME_PASTILLES : pastilles fermer / réduire / plein écran dans les fenêtres (fenetre.h) ;
	# PLUME_VOID : corrections propres à Plume Void (ex. flèche de la souris dans le lanceur)
	make -s -C /tmp/b WLR_PROTOCOLS="$WLR" CPPFLAGS="-DPLUME_PASTILLES -DPLUME_VOID" >/dev/null || { echo "ÉCHEC compilation : $nom" >&2; exit 1; }
	make -s -C /tmp/b install DESTDIR="$D" PREFIX=/usr WLR_PROTOCOLS="$WLR" CPPFLAGS="-DPLUME_PASTILLES -DPLUME_VOID" >/dev/null
	[ -z "${EXTRA:-}" ] || eval "$EXTRA"
	EXTRA=""
	finir "$nom" "$desc" "$dep" "$arch"
}
# ouverts depuis l'appli Paramètres (et la barre), cachés de la grille des applis
REGLAGES="plume-wifi plume-son plume-bluetooth plume-fonds plume-ecrans plume-nuit plume-veille plume-batterie plume-vpn plume-accessibilite plume-raccourcis plume-notifications plume-sauvegarde plume-retour"  # (plume-systeme, plume-centre : NoDisplay dans leur .desktop)
finir() {
	nom=$1 desc=$2 dep=$3 arch=$4
	# logos Plume (void/icones, paquet plume-icones) à la place des icônes génériques
	for f in "$D"/usr/share/applications/plume-*.desktop; do
		[ -f "$f" ] || continue
		n=$(basename "$f" .desktop)
		[ -f "$W/void/icones/$n.svg" ] && sed -i "s/^Icon=.*/Icon=$n/" "$f"
		# réglages : regroupés dans l'appli Paramètres, plus en double dans « Toutes les applications »
		case " $REGLAGES " in *" $n "*) grep -q '^NoDisplay=' "$f" || echo "NoDisplay=true" >> "$f" ;; esac
	done
	(cd "$OUT" && xbps-create -q -A "$arch" -n "$nom-${VERSION}_$REL" -s "$desc" \
		-l GPL-3.0-or-later -H "https://github.com/ESomnard/alpine-linux-based-on-distro" \
		-m "Plume <plume@localhost>" ${dep:+-D "$dep"} "$D") || { echo "ÉCHEC paquet : $nom" >&2; exit 1; }
	echo "    $nom-${VERSION}_$REL"
}

echo "==> Paquets Plume $VERSION (révision $REL)"
# plume-hud : + fond d'écran par défaut, PAM à la façon de Void
rm -rf "$D" /tmp/b && cp -r "$W/hud" /tmp/b
# texte du fond d'écran : Void au lieu d'Alpine (sur la copie : les sources de hud/ ne changent pas)
sed -i 's/ALPINE LINUX  ·  HUD/VOID LINUX  ·  HUD/' /tmp/b/wall.c
grep -q 'VOID LINUX' /tmp/b/wall.c || { echo "ÉCHEC : texte du fond introuvable dans hud/wall.c" >&2; exit 1; }
make -s -C /tmp/b clean >/dev/null 2>&1 || true
make -s -C /tmp/b >/dev/null && make -s -C /tmp/b install DESTDIR="$D" PREFIX=/usr >/dev/null
printf '# PAM de l écran de verrouillage plume-hud (comme swaylock)\nauth include system-auth\n' > "$D/etc/pam.d/plume-hud"
printf '# déverrouiller d un doigt (enregistré dans Paramètres > Comptes), en même temps que le mot de passe\nauth required pam_fprintd.so max-tries=1 timeout=30\n' > "$D/etc/pam.d/plume-hud-empreinte"
mkdir -p "$D/usr/share/plume" && "$D/usr/bin/plume-wall" "$D/usr/share/plume/wallpaper.png" 2560 1440
finir plume-hud "Écran de connexion et de verrouillage HUD" "$RT pam>=0 greetd>=0 cage>=0 fprintd>=0" $ARCH

paquet plume-shell shell "Barre et dock HUD (sway)" "$RT librsvg>=0"
paquet plume-parametres void/parametres "Paramètres : tous les réglages de Plume au même endroit" "$RT librsvg>=0"
paquet plume-capture void/capture "Outil Capture d'écran : zone, fenêtre, écran, forme libre, vidéo, texte d'une image (Impr écran)" "$RT grim>=0 wf-recorder>=0 wl-clipboard>=0 jq>=0 libnotify>=0 sway>=0 tesseract-ocr>=0 tesseract-ocr-fra>=0"
EXTRA='install -m755 /tmp/b/INSTALL "$D/INSTALL"'
paquet plume-transfert void/transfert "Plume Transfert : envoyer de très gros fichiers entre le PC et le téléphone (reprise, chiffré)" "$RT libssl3>=0 libqrencode>=0 xdg-user-dirs>=0"
EXTRA='install -m755 /tmp/b/INSTALL "$D/INSTALL"'
paquet plume-connect void/connect "Plume Connect : le téléphone Android relié au PC (notifications, batterie, presse-papier, fichiers)" "$RT libssl3>=0 xdg-user-dirs>=0 wl-clipboard>=0 libnotify>=0"
paquet plume-convert void/convert "Plume Convert : convertir des fichiers (documents, tableurs, présentations, PDF, images, sons, vidéos) et des textes en audio" "python3>=0 python3-gobject>=0 python3-cairo>=0 gtk+3>=0 pango>=0 gdk-pixbuf>=0 poppler>=0 ffmpeg>=0 xdg-utils>=0" noarch
paquet plume-ecrire void/ecrire "Plume Écrire : traitement de texte (documents ODT)" "python3>=0 python3-gobject>=0 gtk+3>=0 libwebkit2gtk41>=0 hunspell-fr_FR>=0 plume-convert>=0" noarch
# Plume DS : pas dans plume-bureau, s'installe depuis la Logithèque (cœurs d'émulation téléchargés au premier lancement)
paquet plume-ds void/ds "Plume DS : jeux DS et 3DS, l'écran du bas et les boutons sur le téléphone Android (Bluetooth)" "SDL2>=0 libjpeg-turbo>=0 librsvg>=0 cairo>=0 libglvnd>=0 python3-dbus>=0 python3-gobject>=0 zenity>=0 bluez>=0"
paquet plume-taches void/taches "Gestionnaire des tâches : applications, processus, performances (Ctrl+Maj+Échap)" "$RT jq>=0 sway>=0"
# réglages du système + tout ce que les autres systèmes ont d'office (sessions, mots de passe des applis,
# archives, miniatures, disques Windows, téléphones…) : en dépendances, pour que les PC déjà installés
# les reçoivent aussi avec plume-maj
paquet plume-systeme void/systeme "Réglages du système : comptes, applis par défaut, démarrage, stockage, clavier, souris, pare-feu, à propos" "python3>=0 python3-gobject>=0 gtk+3>=0 sudo>=0 pciutils>=0 elogind>=0 mate-polkit>=0 gnome-keyring>=0 libsecret>=0 socklog-void>=0 earlyoom>=0 noto-fonts-emoji>=0 libheif-pixbuf-loader>=0 webp-pixbuf-loader>=0 ffmpegthumbnailer>=0 ntfs-3g>=0 exfatprogs>=0 gvfs-smb>=0 gvfs-mtp>=0 gvfs-afc>=0 gnome-disk-utility>=0 xarchiver>=0 7zip>=0 unzip>=0 zip>=0 fuse>=0" noarch
paquet plume-accessoires void/accessoires "Calculatrice, Horloge (alarmes, minuteur, chronomètre) et Notes" "python3>=0 python3-gobject>=0 gtk+3>=0 gtksourceview4>=0 pipewire>=0 plume-systeme>=0" noarch
paquet plume-centre void/centre "Centre de contrôle : réglages rapides, volume, calendrier, notifications" "python3>=0 python3-gobject>=0 gtk+3>=0 gtk-layer-shell>=0 mako>=0 brightnessctl>=0 plume-systeme>=0" noarch
paquet plume-alimentation void/alimentation "Écran Éteindre, Redémarrer, Veille, Déconnexion, Verrouiller" "$RT"
paquet plume-icones-bureau void/bureau "Fichiers du Bureau sur le bureau (ouvrir, renommer, corbeille…)" "$RT librsvg>=0 gdk-pixbuf>=0 xdg-utils>=0 wl-clipboard>=0"
paquet plume-term term "Terminal HUD et poste de pilotage" "$RT libvterm>=0"
paquet plume-lanceur lanceur "Toutes les applications, en grille" "$RT librsvg>=0 wl-clipboard>=0 xdg-utils>=0"
paquet plume-fonds fonds "Apparence : fond d'écran et couleur du thème" "$RT gdk-pixbuf>=0 dejavu-fonts-ttf>=0"
paquet plume-wifi wifi "Panneau wifi HUD (iwd)" "$RT iwd>=0 wireless-regdb>=0"
paquet plume-son son "Panneau son HUD (PipeWire)" "$RT wireplumber>=0"
paquet plume-bluetooth bluetooth "Panneau Bluetooth HUD (bluez)" "$RT bluez>=0"
# catalogue de la Logithèque : noms des paquets Void
EXTRA='install -Dm644 "$W/void/catalogue.txt" "$D/usr/share/plume/logitheque.txt"'
paquet plume-logitheque logitheque "Logithèque : installer des applications" "$RT sudo>=0"
# pastilles rouge / jaune / verte dans le gestionnaire de fichiers (module GTK 3)
paquet plume-pastilles-gtk void/pastilles-gtk "Pastilles de fenêtre Plume dans PCManFM (module GTK 3)" "gtk+3>=0"

# scripts Plume : communs, remplacés par leur version Void quand elle existe
rm -rf "$D" && mkdir -p "$D/usr/bin"
for f in plume-maj plume-parefeu plume-theme plume-emulation plume-jeux plume-manette plume-ecrans plume-pilotes plume-vpn plume-batterie plume-nuit plume-veille plume-portail plume-retour plume-sauvegarde plume-accessibilite plume-raccourcis plume-notifications plume-presse-papiers plume-emojis plume-ouvrir plume-touches plume-partage plume-veille-prolongee plume-entretien plume-temps plume-corbeille plume-aimant plume-style plume-heure plume-bienvenue plume-rapport plume-dev plume-linux plume-menu plume-bar plume-terminal plume-greeter plume-secureboot plume-visio; do
	src=$W/rootfs/etc/plume/conf/$f
	[ -f "$W/void/rootfs/etc/plume/conf/$f" ] && src=$W/void/rootfs/etc/plume/conf/$f
	install -m755 "$src" "$D/usr/bin/$f"
done
for d in plume-ecrans plume-vpn plume-batterie plume-nuit plume-veille plume-sauvegarde plume-accessibilite plume-retour plume-raccourcis plume-term plume-pilotage plume-notifications plume-bienvenue plume-rapport plume-dev plume-presse-papiers plume-emojis plume-ouvrir; do
	install -Dm644 "$W/void/$d.desktop" "$D/usr/share/applications/$d.desktop"
done
# verrouille l'écran avant toute mise en veille
install -Dm755 "$W/rootfs/etc/plume/conf/plume-verrou-veille" "$D/etc/zzz.d/suspend/10-plume-verrou"
# xbps-install qui supporte une connexion qui coupe : plume-maj, la Logithèque, apt et les autres passent par lui
install -Dm755 "$W/void/xbps-patient" "$D/usr/lib/plume/xbps-patient"
mkdir -p "$D/usr/share/plume" && python3 "$W/void/accessoires/emojis.py" "$D/usr/share/plume/emojis.txt" || { echo "ÉCHEC : liste des émojis" >&2; exit 1; }
# mpv répond aux touches lecture / pause (greffon MPRIS, à charger soi-même sous Void)
mkdir -p "$D/etc/mpv/scripts" && ln -s /usr/lib/mpv-mpris/mpris.so "$D/etc/mpv/scripts/mpris.so"
finir plume-outils "Scripts Plume : mises à jour, pare-feu, thème, écrans, jeux, manettes, émulation, lanceurs" "nftables>=0 sudo>=0 jq>=0 python3-gobject>=0 gtk-layer-shell>=0 grim>=0 xdg-desktop-portal-wlr>=0 cliphist>=0 wl-clipboard>=0 wtype>=0 fuzzel>=0 dnsmasq>=0 qrencode>=0 brightnessctl>=0 libnotify>=0 playerctl>=0 mpv-mpris>=0 wl-mirror>=0 smartmontools>=0 plume-systeme>=0" noarch

# police JetBrains Mono (terminal, barre, HUD) : absente des dépôts Void
rm -rf "$D" && mkdir -p "$D/usr/share/fonts/TTF" /tmp/jb
JB=2.304 JB_SHA=6f6376c6ed2960ea8a963cd7387ec9d76e3f629125bc33d1fdcd7eb7012f7bbf
JBZ=/var/cache/xbps/JetBrainsMono-$JB.zip   # gardée avec les paquets téléchargés (out/cache-void)
mkdir -p /var/cache/xbps
bonne() { echo "$JB_SHA  $JBZ" | sha256sum -c --status 2>/dev/null; }
bonne || curl -fsSL --retry 5 --retry-all-errors --speed-time 30 --speed-limit 100 -o "$JBZ" \
	"https://github.com/JetBrains/JetBrainsMono/releases/download/v$JB/JetBrainsMono-$JB.zip"
bonne || { echo "ÉCHEC : la police JetBrains Mono n'est pas celle attendue" >&2; exit 1; }
unzip -qo "$JBZ" 'fonts/ttf/*' -d /tmp/jb
cp /tmp/jb/fonts/ttf/*.ttf "$D/usr/share/fonts/TTF/"
(cd "$OUT" && xbps-create -q -A noarch -n "font-jetbrains-mono-${JB}_1" -s "Police JetBrains Mono (OFL-1.1)" \
	-l OFL-1.1 -H https://www.jetbrains.com/lp/mono/ -m "Plume <plume@localhost>" "$D")
echo "    font-jetbrains-mono-${JB}_1"

# partage d'écran : dans la version livrée par Void (0.8.5), un écran ou une fenêtre qui ne bouge pas reste noir chez les
# autres. On livre la suivante, où ses auteurs l'ont corrigé, avec cinq compléments (void/portail/partage.patch) ;
# quand Void en aura une plus récente, la sienne prendra le relais (XDPW_REV : +1 à chaque changement du correctif)
XDPW=0.9.0 XDPW_REV=1 XDPW_SHA=b1ffd69748e565a2628ac2a6837f9e46697d6e44a0f11d2719b46d99572f1c13
DEVOID=$(xbps-query -R -p pkgver xdg-desktop-portal-wlr || true); PLUSRECENT=0
xbps-uhelper cmpver "${DEVOID:-xdg-desktop-portal-wlr-0_1}" "xdg-desktop-portal-wlr-${XDPW}_$XDPW_REV" || PLUSRECENT=$?   # 1 : celle de Void
if [ $PLUSRECENT = 1 ]; then
	echo "    xdg-desktop-portal-wlr : celle de Void ($DEVOID) est plus récente, la nôtre ne sert plus"
else
	xbps-install -y meson ninja patch scdoc elogind-devel pipewire-devel inih-devel libgbm-devel libdrm-devel >/dev/null
	XZ=/var/cache/xbps/xdg-desktop-portal-wlr-$XDPW.tar.gz
	bonne() { echo "$XDPW_SHA  $XZ" | sha256sum -c --status 2>/dev/null; }
	bonne || curl -fsSL --retry 5 --retry-all-errors --speed-time 30 --speed-limit 100 -o "$XZ" \
		"https://github.com/emersion/xdg-desktop-portal-wlr/archive/v$XDPW.tar.gz"
	bonne || { echo "ÉCHEC : xdg-desktop-portal-wlr $XDPW n'est pas celui attendu" >&2; exit 1; }
	rm -rf "$D" /tmp/b && mkdir -p /tmp/b && tar -xzf "$XZ" -C /tmp/b --strip-components=1
	(cd /tmp/b && patch -s -p1 < "$W/void/portail/partage.patch" &&
		meson setup o --prefix=/usr --libexecdir=libexec --buildtype=release -Dwerror=false -Dsd-bus-provider=libelogind -Dsystemd=disabled >/tmp/xdpw.log 2>&1 &&
		ninja -C o >>/tmp/xdpw.log 2>&1 && DESTDIR="$D" meson install -C o >>/tmp/xdpw.log 2>&1) || { cat /tmp/xdpw.log; echo "ÉCHEC : xdg-desktop-portal-wlr" >&2; exit 1; }
	install -Dm644 /tmp/b/LICENSE "$D/usr/share/licenses/xdg-desktop-portal-wlr/LICENSE"
	(cd "$OUT" && xbps-create -q -A $ARCH -n "xdg-desktop-portal-wlr-${XDPW}_$XDPW_REV" -s "Backend of xdg-desktop-portal for wlroots" \
		-l MIT -H https://github.com/emersion/xdg-desktop-portal-wlr -m "Plume <plume@localhost>" \
		-D "xdg-desktop-portal>=0 libdrm>=0 libelogind>=0 libgbm>=0 inih>=0 libpipewire>=0 wayland>=0" "$D")
	echo "    xdg-desktop-portal-wlr-${XDPW}_$XDPW_REV"
fi

# logos des applis Plume (void/icones) : grille des applis, dock, menus
rm -rf "$D" && mkdir -p "$D/usr/share/icons/hicolor/scalable/apps"
install -m644 "$W"/void/icones/plume-*.svg "$D/usr/share/icons/hicolor/scalable/apps/"
finir plume-icones "Logos des applications Plume" "" noarch

# réglages de Plume dans /etc (dock, sway, NVIDIA, AppArmor…) : livrés en paquet pour suivre les
# mises à jour (plume-maj), au lieu d'être seulement copiés depuis l'ISO à l'installation
rm -rf "$D" && mkdir -p "$D"
R=$W/void/rootfs
cd "$R"
for f in etc/plume/dock.conf etc/sway/config.d/*.conf etc/modprobe.d/plume-*.conf etc/dracut.conf.d/plume-*.conf \
	etc/profile.d/plume-void.sh etc/xbps.d/*.conf etc/apparmor.d/plume-* etc/apparmor.d/abstractions/plume-* \
	etc/xdg/xdg-desktop-portal-wlr/config etc/xdg/xdg-desktop-portal/sway-portals.conf usr/lib/plume/* usr/share/plume/udiskie.yml etc/plume/bin/apt etc/plume/projets.conf \
	etc/xdg/mimeapps.list etc/udisks2/mount_options.conf etc/elogind/logind.conf.d/plume.conf etc/polkit-1/rules.d/50-plume-*.rules etc/udev/rules.d/90-plume-*.rules etc/sudoers.d/plume-seance etc/sv/plume-*/run etc/runit/core-services/90-plume-*.sh etc/runit/shutdown.d/05-plume-*.sh; do
	[ -f "$R/$f" ] || continue
	install -Dm644 "$R/$f" "$D/$f"
done
cd /
chmod 755 "$D"/usr/lib/plume/* "$D"/etc/plume/bin/apt "$D"/etc/sv/plume-*/run
chmod 440 "$D/etc/sudoers.d/plume-seance"
for s in plume-entretien plume-temps; do ln -s "/run/runit/supervise.$s" "$D/etc/sv/$s/supervise"; done
python3 "$W/void/reglages/udiskie-fr.py" "$D/usr/share/plume/locale" || { echo "ÉCHEC : messages des clés USB" >&2; exit 1; }
install -m755 "$W/void/reglages/INSTALL" "$D/INSTALL"
finir plume-reglages "Réglages de Plume (dock, sway, portables NVIDIA, AppArmor), mis à jour avec le système" "" noarch

rm -rf "$D" && mkdir -p "$D"
install -m755 "$W/void/bureau-INSTALL" "$D/INSTALL"
# Liberation, Carlito, Caladea : mêmes largeurs qu'Arial, Times, Courier, Calibri et Cambria, pour que
# les documents Word et Excel gardent leur mise en page
finir plume-bureau "Bureau Plume complet (composants HUD)" \
	"plume-hud>=0 plume-parametres>=0 plume-systeme>=0 plume-accessoires>=0 plume-centre>=0 plume-taches>=0 plume-capture>=0 plume-convert>=0 plume-ecrire>=0 plume-transfert>=0 plume-connect>=0 plume-reglages>=0 plume-alimentation>=0 plume-icones>=0 plume-icones-bureau>=0 plume-shell>=0 plume-term>=0 plume-lanceur>=0 plume-fonds>=0 plume-wifi>=0 plume-son>=0 plume-bluetooth>=0 plume-logitheque>=0 plume-pastilles-gtk>=0 plume-outils>=0 font-jetbrains-mono>=0 liberation-fonts-ttf>=0 font-crosextra-carlito-ttf>=0 font-crosextra-caladea-ttf>=0" noarch

echo "==> Index et signature"
cd "$OUT"
xbps-rindex -a ./*.xbps >/dev/null
xbps-rindex --privkey "$KEY" --sign --signedby "Plume Linux" . >/dev/null 2>&1
xbps-rindex --privkey "$KEY" --sign-pkg ./*.xbps >/dev/null 2>&1
ls "$OUT"
