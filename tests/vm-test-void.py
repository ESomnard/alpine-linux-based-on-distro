#!/usr/bin/env python3
"""Test de Plume Void dans QEMU, piloté par la console série.
1. démarre l'ISO live (noyau + initrd extraits, console=ttyS0), connexion root
2. installation automatique (install.sh --auto) sur le disque virtuel
3. redémarre sur le disque (BIOS), vérifie services, paquets Plume, sécurité, écran HUD
4. ouvre une vraie session (greetd), tape les mots de passe au clavier de la VM
5. retour en arrière, puis démarrage du même disque en UEFI
"""
import base64
import os
import re
import sys

import pexpect

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from vm_void import BOUCLES, CHIFFRE, CONNEXION, ELOGIND, PHRASE, PW, RESULTATS, UEFI, VM, die, live, step, uefi_neuf  # noqa: E402

DISK = f"{RESULTATS}/disk.qcow2"
# PLUME_TEST_PHASE2=1 : disque déjà installé, on ne refait que les vérifications
PHASE2 = os.environ.get("PLUME_TEST_PHASE2") == "1"

# ============================ live + installation ============================
if not PHASE2:
    step("Phase 1 : ISO live")
    vm = live(f"-drive file={DISK},if=virtio,cache=unsafe")
    step("Live OK")
    vm.check("utilisateur live plume (groupes du bureau)", "id plume", r"_seatd")
    ok = vm.check("clé d'essai : la session s'ouvre toute seule",
                  "for i in $(seq 60); do pgrep -u plume -x plume-shell >/dev/null && break; sleep 1; done; pgrep -u plume -x sway && pgrep -u plume -x plume-shell && echo session-ouverte", r"session-ouverte", 90)
    ok &= vm.check("clé d'essai : ni verrou ni veille pendant l'installation", "for i in $(seq 20); do pgrep -u plume -f '^swayidle -w' >/dev/null && break; sleep 1; done; pgrep -u plume -a swayidle",
                   r"swayidle -w before-sleep")
    ok &= vm.check("clé d'essai : les consoles texte disent le mot de passe", "cat /etc/issue", r"Plume Linux[\s\S]*plume[\s\S]*voidlinux")
    vm.run("sleep 12; S=$(ls -d /run/user/$(id -u plume)/wayland-1 /tmp/$(id -u plume)-runtime-dir/wayland-1 2>/dev/null | head -1); "
           "su plume -s /bin/sh -c \"XDG_RUNTIME_DIR=${S%/*} WAYLAND_DISPLAY=wayland-1 grim /tmp/l.png\"; echo ===B64START live===; base64 /tmp/l.png; echo ===B64END===", 120)
    ok &= vm.check("clé d'essai : ses propres images ne passent pas pour des disques en panne",
                   "for l in $(losetup -nlO NAME,BACK-FILE | awk '/LiveOS/ { print $1 }'); do udisksctl info -b $l | grep HintIgnore; done", r"(HintIgnore: +true\s+){2}")
    vm.run("modprobe test_power")   # fausse batterie du noyau : l'installateur se croit sur un portable
    vm.check("paquets Plume dans le live", "xbps-query plume-bureau", r"pkgver: plume-bureau")
    conf = (f'DISQUE=/dev/vda\nUTILISATEUR=Test.Plume\nNOM_COMPLET="Élève Test"\nMOT_DE_PASSE={PW}\nREDEMARRER=non\nNOYAU_EXTRA="console=ttyS0,115200"\n')
    if CHIFFRE:
        conf += f"CHIFFREMENT=oui\nPHRASE_CHIFFREMENT={PHRASE}\n"
    vm.run(f"printf '{conf}' > /tmp/auto.conf")
    step("Installation automatique")
    code, out = vm.run("sh /etc/plume/install.sh --auto /tmp/auto.conf 2>&1 | tail -15", 5400)
    if "Installation termin" not in out:
        step("Diagnostic de l'échec")
        vm.run("mount /dev/vda3 /mnt && mount /dev/vda2 /mnt/boot/efi && mount -t proc proc /mnt/proc "
               "&& mount --rbind /sys /mnt/sys && mount --rbind /dev /mnt/dev; ls /mnt/boot /mnt/boot/efi", 120)
        vm.run("chroot /mnt grub-install --target=i386-pc /dev/vda 2>&1 | tail -5", 600)
        vm.run("chroot /mnt grub-install --target=x86_64-efi --efi-directory=/boot/efi --bootloader-id=Plume --removable 2>&1 | tail -5", 600)
        vm.run("chroot /mnt grub-mkconfig -o /boot/grub/grub.cfg 2>&1 | tail -5; grep -c initramfs /mnt/boot/grub/grub.cfg", 600)
        die("installation : " + out[-600:])
    step("Installation terminée")
    vm.fin()

# ============================== système installé =============================
step("Phase 2 : démarrage sur le disque (BIOS)")
vm = VM(f"-no-reboot -drive file={DISK},if=virtio,cache=unsafe -nic user,model=virtio-net-pci "
        "-device qemu-xhci -drive if=none,id=cle,format=raw,file=/tmp/usb.img -device usb-storage,drive=cle,removable=on "
        "-drive if=none,id=nv,driver=null-co,size=64M,read-zeroes=on -device nvme,id=essai-nvme,serial=plume,drive=nv "   # sait dire sa santé
        "-drive file=/tmp/essai.img,format=raw,if=virtio,readonly=on")
vm.phrase()
vm.login("Test.Plume", PW)
step("Connexion de l'utilisateur OK")
ok = PHASE2 or ok
ok &= vm.check("rien du live sur le PC installé : session, compte, accueil des consoles",
               "cat /etc/issue; grep -c initial_session /etc/greetd/config.toml; getent passwd plume || echo compte-absent; [ -e /etc/default/live.conf ] || echo live-absent",
               r"^(?![\s\S]*voidlinux)[\s\S]*Plume Linux[\s\S]*\n0\s[\s\S]*compte-absent\s+live-absent")
ok &= vm.check("glibc", "ldd --version | head -1", r"GNU libc|GLIBC")
ok &= vm.check("partage d'écran : le portail livré par Plume (ou plus récent)",
               "xbps-uhelper cmpver \"$(xbps-query -p pkgver xdg-desktop-portal-wlr)\" xdg-desktop-portal-wlr-0.9.0_1; echo \"portail:$?\"; plume-visio --etat",
               r"portail:[01]\b[\s\S]*Écran : Il n'est pas partagé")
ok &= vm.check("composants Plume installés (14 ou plus)", "xbps-query -l | grep -c ' plume-'", r"\b(1[4-9]|2[0-9])\b")
for s in ("dbus", "seatd", "greetd", "nftables", "iwd", "bluetoothd", "zramen", "cupsd", "avahi-daemon", "power-profiles-daemon",
          "socklog-unix", "nanoklogd", "earlyoom", "plume-entretien", "plume-temps"):
    ok &= vm.check(f"service {s}", f"sudo -n true 2>/dev/null; echo {PW} | sudo -S sv status {s}", rf"run: {s}: \(pid")
ok &= vm.check("elogind : un seul, lancé par la première connexion", ELOGIND, r"instances:1 dossiers:prets service:aucun")
ok &= vm.check("aucun service ne redémarre en boucle", f"echo {PW} | sudo -S true; {BOUCLES}", r"services-stables", 60)
ok &= vm.check("écran de connexion plume-hud (greetd + cage)", "pgrep -af 'plume-hud --greeter'", r"plume-hud")
ok &= vm.check("pare-feu actif", f"echo {PW} | sudo -S nft list chain inet filter input", r"policy drop")
ok &= vm.check("AppArmor actif", "cat /sys/module/apparmor/parameters/enabled", r"Y")
ok &= vm.check("sysctl Plume", "sysctl -n kernel.kptr_restrict", r"[12]")
ok &= vm.check("plume-maj --verifier (sudo sans mot de passe)",
               "sudo -n /usr/bin/plume-maj --verifier && cat /var/lib/plume/maj-dispo", r"\d")
ok &= vm.check("apt traduit vers xbps", "apt search micro | head -3", r"micro")
ok &= vm.check("plume-parefeu", f"echo {PW} | sudo -S plume-parefeu", r"Pare-feu : ACTIF")
ok &= vm.check("Logithèque installée", "command -v plume-logitheque", r"plume-logitheque")
ok &= vm.check("police JetBrains Mono", "fc-list | grep -c JetBrains", r"[1-9]")
# (« xbps-install -S » répond 0 même quand il n'a rien pu lire ; xbps-patient, non)
ok &= vm.check("Internet : dépôts lus", f"echo {PW} | sudo -S /usr/lib/plume/xbps-patient -S && echo net-ok", r"net-ok", 300, internet=True)
if CHIFFRE:
    ok &= vm.check("racine chiffrée", "lsblk -o TYPE,MOUNTPOINT | grep crypt", r"crypt")
# AppArmor : profils Plume chargés et vraiment appliqués
ok &= vm.check("profils AppArmor Plume chargés (enforce)",
               f"echo {PW} | sudo -S cat /sys/kernel/security/apparmor/profiles | grep -c '^plume-.*(enforce)'", r"\b4\b")
vm.run("mkdir -p ~/.ssh && echo secret > ~/.ssh/id_test && echo doc > ~/doc.txt && cp /usr/bin/true ~/prog")
ok &= vm.check("AppArmor : Firefox lit tes documents mais pas tes clés SSH",
               "aa-exec -p plume-firefox -- cat ~/doc.txt && ! aa-exec -p plume-firefox -- cat ~/.ssh/id_test && echo aa-ok", r"aa-ok")
ok &= vm.check("AppArmor : pas d'exécution d'un fichier téléchargé",
               "~/prog && ! aa-exec -p plume-firefox -- sh -c ~/prog && echo exec-bloque", r"exec-bloque")
ok &= vm.check("AppArmor : pas de démarrage automatique (.bashrc)",
               "! aa-exec -p plume-mpv -- sh -c 'echo x >> ~/.bashrc' && echo persist-bloque", r"persist-bloque")
ok &= vm.check("AppArmor : Zathura (PDF) sans Internet",
               "wget -q -O /dev/null http://repo-default.voidlinux.org/ && ! aa-exec -p plume-zathura -- wget -q -O /dev/null http://repo-default.voidlinux.org/ && echo net-bloque",
               r"net-bloque", 120, internet=True)
ok &= vm.check("Firefox démarre confiné (plume-firefox)",
               "(firefox --headless --no-remote about:blank >/dev/null 2>&1 &) ; sleep 60 ; "
               "cat /proc/$(pgrep -o -f /usr/lib/firefox/firefox)/attr/apparmor/current ; pkill -f /usr/lib/firefox/firefox",
               r"plume-firefox \(enforce\)", 240)
ok &= vm.check("AppArmor : mpv ne lit pas le profil Firefox (cookies, mots de passe)",
               "P=$(ls -d ~/.config/mozilla/firefox ~/.mozilla/firefox 2>/dev/null | head -1); ls \"$P\" >/dev/null && "
               "! aa-exec -p plume-mpv -- ls \"$P\" 2>/dev/null && echo cookies-proteges", r"cookies-proteges")
ok &= vm.check("polkit : clé USB permise, disque interne et formatage refusés sans mot de passe",
               "pkcheck --action-id org.freedesktop.udisks2.filesystem-mount --process $$ && "
               "! pkcheck --action-id org.freedesktop.udisks2.filesystem-mount-system --process $$ && "
               "! pkcheck --action-id org.freedesktop.udisks2.modify-device --process $$ && echo polkit-ok", r"polkit-ok", 120)
# session sway sans écran (headless) : portails, plume-ecrans
SESSION = """
export XDG_RUNTIME_DIR=/tmp/rt-$(id -u); mkdir -p -m700 "$XDG_RUNTIME_DIR"
export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1
dbus-run-session sh -c '
  pipewire >/tmp/pipewire.log 2>&1 &
  printf "set \\$mod Mod4\ninclude /etc/sway/config.d/50-plume-void.conf\n" > /tmp/sway-test.conf
  sway -c /tmp/sway-test.conf >/tmp/sway.log 2>&1 &
  sleep 30
  export SWAYSOCK=$(ls $XDG_RUNTIME_DIR/sway-ipc.*.sock | head -1)
  export WAYLAND_DISPLAY=$(ls $XDG_RUNTIME_DIR | grep -m1 "^wayland-[0-9]*$")
  echo "bureau=$XDG_CURRENT_DESKTOP"
  P="--session --dest org.freedesktop.portal.Desktop --object-path /org/freedesktop/portal/desktop --method org.freedesktop.DBus.Properties.Get"
  gdbus call $P org.freedesktop.portal.ScreenCast version && echo portail-ecran-ok
  gdbus call $P org.freedesktop.portal.FileChooser version && echo portail-fichiers-ok
  plume-ecrans --enregistrer && swaymsg reload && grep -q "^output" ~/.config/sway/ecrans.conf && echo ecrans-ok
  plume-ecrans --liste
  plume-accessibilite loupe 2 >/dev/null; [ "$(swaymsg -t get_outputs -r | jq ".[0].scale == 2")" = true ] && echo loupe-ok
  plume-accessibilite loupe 1 >/dev/null
  plume-ecrans --hdr on | grep -q Vulkan && [ -f ~/.config/plume/rendu-vulkan ] && plume-ecrans --hdr off >/dev/null && [ ! -f ~/.config/plume/rendu-vulkan ] && echo hdr-ok
  sway -C -c /tmp/sway-test.conf >/tmp/sway-check.log 2>&1 && echo config-sway-ok
  plume-raccourcis &
  # GTK (yad) démarre lentement dans une VM émulée : on attend la fenêtre (60 s au plus)
  for i in $(seq 60); do
    swaymsg -t get_tree -r | jq -e "[.. | objects | select(.name? == \\"Raccourcis Plume\\" and .type == \\"floating_con\\")] | length > 0" >/dev/null && { echo panneau-ouvert-ok; break; }
    sleep 1
  done
  plume-raccourcis; sleep 3
  swaymsg -t get_tree -r | jq -e "[.. | objects | select(.name? == \\"Raccourcis Plume\\")] | length == 0" >/dev/null && echo panneau-ferme-ok
  plume-raccourcis --faire b2; sleep 1
  [ "$(swaymsg -t get_workspaces -r | jq -r ".[] | select(.focused) | .name")" = 2 ] && echo bouton-raccourci-ok
  swaymsg exit
'
"""
b64 = base64.b64encode(SESSION.encode()).decode()
code, out = vm.run(f"echo {b64} | base64 -d > /tmp/session.sh; sh /tmp/session.sh 2>&1 | grep -v 'I/O error' | tail -25", 400)
step("OK : portail partage d'écran (wlr)" if "portail-ecran-ok" in out else "ECHEC : portail partage d'écran (wlr)")
step("OK : portail fichiers (gtk)" if "portail-fichiers-ok" in out else "ECHEC : portail fichiers (gtk)")
step("OK : plume-ecrans enregistre et sway relit les réglages" if "ecrans-ok" in out else "ECHEC : plume-ecrans")
step("OK : loupe (zoom ×2 puis ×1)" if "loupe-ok" in out else "ECHEC : loupe")
step("OK : HDR (passage au rendu Vulkan, puis retour)" if "hdr-ok" in out else "ECHEC : HDR")
step("OK : configuration sway valide (raccourcis Alt+F4, Super+Ctrl+flèches, Super+F1)" if "config-sway-ok" in out else "ECHEC : configuration sway")
step("OK : panneau Raccourcis ouvert (fenêtre libre)" if "panneau-ouvert-ok" in out else "ECHEC : panneau Raccourcis ouvert")
step("OK : panneau Raccourcis refermé (même raccourci)" if "panneau-ferme-ok" in out else "ECHEC : panneau Raccourcis refermé")
step("OK : bouton du panneau (aller au bureau 2)" if "bouton-raccourci-ok" in out else "ECHEC : bouton du panneau Raccourcis")
ok &= all(m in out for m in ("portail-ecran-ok", "portail-fichiers-ok", "ecrans-ok", "loupe-ok", "hdr-ok",
                             "config-sway-ok", "panneau-ouvert-ok", "panneau-ferme-ok", "bouton-raccourci-ok"))
if "config-sway-ok" not in out:
    vm.run("tail -8 /tmp/sway-check.log")
ok &= vm.check("logos Plume et icônes du bureau installés",
               "ls /usr/share/icons/hicolor/scalable/apps/plume-wifi.svg && command -v plume-icones-bureau && "
               "grep -q '^Icon=plume-wifi$' /usr/share/applications/plume-wifi.desktop && echo logos-ok", r"logos-ok")
ok &= vm.check("dock : plus de bouton fermer ni raccourcis ; plume-linux help montre les raccourcis",
               "! grep -q 'swaymsg kill\\|plume-raccourcis' /etc/plume/dock.conf && "
               "plume-linux help | grep -q 'Alt+F4' && plume-linux help | grep -q 'Aller au bureau 1 à 10' && echo dock-ok", r"dock-ok")
if "portail-ecran-ok" not in out:
    vm.run("tail -5 /tmp/pipewire.log; ls /usr/share/xdg-desktop-portal/portals/ /etc/xdg/xdg-desktop-portal/")
# imprimantes, scanners, énergie, firmwares, VPN, wifi public
ok &= vm.check("imprimantes : CUPS prêt, compte dans lpadmin",
               "lpstat -r && id -nG | tr ' ' '\\n' | grep -x lpadmin", r"lpadmin")
ok &= vm.check("scanners : SANE + réseau (airscan)", "scanimage --version && grep -qx airscan /etc/sane.d/dll.d/* /etc/sane.d/dll.conf && echo airscan-ok", r"airscan-ok")
ok &= vm.check("énergie : mode économie sans mot de passe (polkit)",
               "plume-batterie economie && powerprofilesctl get && plume-batterie equilibre", r"power-saver")
# fwupd : en VM émulée, son démarrage dépasse le délai de dbus (25 s) ; on le lance d'abord
vm.run(f"echo {PW} | sudo -S sh -c 'setsid -f /usr/libexec/fwupd/fwupd </dev/null >/dev/null 2>&1'; "
       "for i in $(seq 30); do sudo fwupdmgr get-devices --json >/dev/null 2>&1 && break; sleep 10; done", 400)
ok &= vm.check("firmwares du PC : fwupd répond", f"echo {PW} | sudo -S fwupdmgr get-devices --json 2>/dev/null | head -c 300", r"Devices", 200)
ok &= vm.check("pilotes : pas de carte NVIDIA détectée (VM)", "plume-pilotes", r"Pas de carte NVIDIA")
vm.run("umask 077; printf '[Interface]\\nPrivateKey = %s\\nAddress = 10.99.0.2/24\\n[Peer]\\nPublicKey = %s\\n"
       "Endpoint = 192.0.2.1:51820\\nAllowedIPs = 10.99.0.0/24\\n' $(wg genkey) $(wg genkey | wg pubkey) > /tmp/essai.conf")
ok &= vm.check("VPN WireGuard : ajout, connexion, déconnexion (plume-vpn)",
               f"echo {PW} | sudo -S plume-vpn ajouter /tmp/essai.conf && sudo plume-vpn connecter essai && "
               "ip -br link show essai && plume-vpn etat && sudo plume-vpn deconnecter && ! ip link show essai 2>/dev/null && echo vpn-ok",
               r"vpn-ok", 120)
ok &= vm.check("wifi public : détection du portail (réseau normal = ok)", "plume-portail", r"Réseau : ok", 60, internet=True)
ok &= vm.check("pare-feu : découverte des imprimantes (mDNS) ouverte",
               f"echo {PW} | sudo -S nft list chain inet filter input | grep -c 5353", r"\b2\b")
ok &= vm.check("VS Code natif dans la Logithèque",
               "grep -c '| vscode |' /usr/share/plume/logitheque.txt && xbps-query -R vscode | grep -m1 pkgver", r"pkgver: vscode")
ok &= vm.check("Écrans dans la grille des applications", "grep -c '^Name=Écrans' /usr/share/applications/plume-ecrans.desktop", r"1")
# réglages du système, accessoires, formats, entretien
ok &= vm.check("journal du système (socklog)", "logger -t plume-essai bonjour-journal; sleep 2; "
               f"echo {PW} | sudo -S sh -c 'grep -rhs bonjour-journal /var/log/socklog/ | tail -1'", r"bonjour-journal")
ok &= vm.check("entretien : SSD et paquets téléchargés", f"echo {PW} | sudo -S plume-entretien && [ -e /var/lib/plume/entretien ] && echo entretien-ok", r"entretien-ok", 120)
ok &= vm.check("santé des disques : un bon disque", "cat /var/lib/plume/disques", r"nvme0n1\|[^|\n]+\|ok\|")
vm.moniteur("qom-set /machine/peripheral/essai-nvme smart_critical_warning 4")
ok &= vm.check("santé des disques : panne annoncée par le disque", f"echo {PW} | sudo -S plume-entretien >/dev/null 2>&1; cat /var/lib/plume/disques", r"nvme0n1\|[^|\n]+\|danger\|", 120)
ok &= vm.check("chaque commande lancée par les raccourcis, le démarrage et les applis Plume existe",
               "{ grep -rhoE 'exec(_always)? +[a-zA-Z][a-zA-Z0-9_-]+' /etc/sway/config.d ~/.config/sway | sed 's/.* //'; "
               "sed -nE 's/^Exec=(env +([A-Z_]+=[^ ]* +)*)?([^ ]+).*/\\3/p' /usr/share/applications/plume-*.desktop; } | sort -u > /tmp/cmd.txt; "
               "while read -r c; do command -v \"$c\" >/dev/null || echo \"absente:$c\"; done < /tmp/cmd.txt; echo $(wc -l < /tmp/cmd.txt) commandes, fin-liste",
               r"^(?![\s\S]*absente:)[\s\S]*[3-9]\d commandes, fin-liste")
ok &= vm.check("texte d'une image : Tesseract et le français", "tesseract-ocr --list-langs", r"(?m)^fra\s*$")
ok &= vm.check("lecteur d'empreintes : service lancé à la demande (pas de lecteur ici)", "fprintd-list $(id -un) 2>&1 | tail -2", r"No devices available")
ok &= vm.check("plume-parefeu sans sudo", "plume-parefeu", r"Pare-feu : ACTIF")
ok &= vm.check("veille prolongée activée d'office sur un portable", "plume-veille-prolongee; grep -o 'resume=UUID=[^ ]* resume_offset=[0-9]*' /proc/cmdline", r"ACTIVE \(\d+ Go[\s\S]*resume_offset=[1-9]")
ok &= vm.check("pays du wifi : celui du fuseau", "grep Country /etc/iwd/main.conf; ls /usr/lib/firmware/regulatory.db", r"Country=FR[\s\S]*regulatory\.db")
ok &= vm.check("applications par défaut", "for t in text/plain image/png video/mp4 application/pdf application/zip application/vnd.microsoft.portable-executable inode/directory x-scheme-handler/https; do "
               "XDG_CURRENT_DESKTOP=sway xdg-mime query default $t | tr '\\n' ' '; done", r"plume-notes\S* imv\S* mpv\S* org.pwmt.zathura\S* xarchiver\S* plume-ouvrir\S* pcmanfm\S* firefox")
ok &= vm.check("chaque application par défaut est installée",
               "sed -n 's/.*=//p' /etc/xdg/mimeapps.list | sort -u | while read a; do [ -e /usr/share/applications/$a ] || echo absente:$a; done; echo fin-liste", r"^(?![\s\S]*absente:)[\s\S]*fin-liste")
ok &= vm.check("calculatrice", "plume-calc '200+10%'", r"220")
ok &= vm.check("émojis en français", "grep -c . /usr/share/plume/emojis.txt && grep -m1 'cœur rouge' /usr/share/plume/emojis.txt", r"cœur rouge")
A = "/usr/lib/plume/systeme-admin"
ok &= vm.check("compte standard : créé, peut éteindre, pas administrateur",
               f"echo {PW} | sudo -S true; echo azerty12 | sudo {A} compte-ajouter lea 'Léa Essai' standard && "
               "sudo -l -U lea | grep -q poweroff && ! id -nG lea | grep -qw wheel && ! sudo -u lea sudo -n id 2>/dev/null && echo lea-ok", r"lea-ok")
# contrôle parental : une vraie session de Léa, comptée, prévenue, fermée ; puis refusée (greetd et console)
vm.fichier("/tmp/connexion.py", CONNEXION)
OUVRIR = f"echo {PW} | sudo -S python3 -I /tmp/connexion.py lea azerty12 2>&1 | tail -4"
ok &= vm.check("contrôle parental : limites posées", f"sudo {A} temps lea 1 00:00 24:00 1 00:00 24:00 oui && plume-temps lea", r"Encore 1 min \(0 min")
ok &= vm.check("contrôle parental : Léa peut encore se connecter, elle est prévenue",
               OUVRIR + "; for i in $(seq 55); do sudo test -s /run/plume-temps/lea && break; sleep 1; done; pgrep -u lea -x sway && echo \"prevenue : $(sudo cat /run/plume-temps/lea) min\"",
               r"success[\s\S]*prevenue : 1 min", 90)
ok &= vm.check("clé USB ouverte toute seule dans la session de Léa",
               "for i in $(seq 40); do findmnt -rno TARGET | grep /run/media/lea/ && break; sleep 0.5; done", r"/run/media/lea/PLUMEUSB")
ok &= vm.check("contrôle parental : session fermée à la fin du temps",
               "for i in $(seq 110); do pgrep -u lea -x sway >/dev/null || break; sleep 1; done; ! pgrep -u lea -x sway && plume-temps lea; "
               "for i in $(seq 20); do pgrep -f 'plume-hud --greeter' >/dev/null && break; sleep 1; done; pgrep -af 'plume-hud --greeter'",
               r"Temps d'écran fini pour aujourd'hui[\s\S]*plume-hud", 150)
ok &= vm.check("clé USB refermée avec la session de Léa (elle resterait à son nom, invisible pour les autres)",
               "for i in $(seq 20); do findmnt -rno TARGET | grep -q /run/media/lea/ || break; sleep 0.5; done; findmnt -rno TARGET | grep /run/media/lea/ || echo cle-rendue; "
               "grep -c 'close_session /usr/lib/plume/fin-session$' /etc/pam.d/system-login", r"cle-rendue\s+1\s")
ok &= vm.check("contrôle parental : connexion refusée, avec la raison", OUVRIR + "; cat /var/lib/plume/temps/lea.refus", r"error[\s\S]*Temps d'écran fini", 60)
ok &= vm.check("contrôle parental : encore 15 minutes", "sudo plume-temps ajouter lea 15 && ! grep -q lea /var/lib/plume/temps/refuses && echo accordees", r"Encore 15 min[\s\S]*accordees")
ok &= vm.check("contrôle parental : sites pour adultes bloqués pour Léa seulement",
               "a=$(getent ahostsv4 pornhub.com | head -1) b=$(sudo -u lea getent ahostsv4 pornhub.com | head -1) c=$(sudo -u lea getent ahostsv4 example.com | head -1); "
               "echo \"$a / $b / $c\"; [ -n \"$a\" ] && [ \"$a\" != \"$b\" ] && [ -n \"$c\" ] && echo filtre-ok", r"filtre-ok", 90, internet=True)
ok &= vm.check("compte supprimé", f"sudo {A} compte-supprimer lea effacer && ! id lea 2>/dev/null && [ ! -e /home/lea ] && echo parti", r"parti")
# capture de l'écran de connexion (cage accepte grim)
vm.run(f"echo {PW} | sudo -S sh -c '"
       "XDG_RUNTIME_DIR=/var/lib/_greeter/runtime WAYLAND_DISPLAY=$(ls /var/lib/_greeter/runtime | grep -m1 ^wayland-[0-9]$) "
       "grim /tmp/g.png' ; echo ===B64START greeter=== ; base64 /tmp/g.png ; echo ===B64END===", 300)
ok &= vm.session()
ok &= vm.check("elogind : session active sur l'écran", "loginctl show-session $XDG_SESSION_ID -p Active -p Type -p Seat | tr '\\n' ' '", r"(?=.*Active=yes)(?=.*Seat=seat0)")
ok &= vm.check("session : agent polkit, alarmes, presse-papiers lancés",
               "pgrep -u $(id -u) -f polkit-mate-auth && pgrep -u $(id -u) -f plume-alarmes && pgrep -u $(id -u) -f 'wl-paste --watch' && echo lances", r"lances")
ok &= vm.check("trousseau ouvert avec le mot de passe de la session",
               "printf secret-essai | timeout 20 secret-tool store --label=essai service plume-essai && timeout 20 secret-tool lookup service plume-essai", r"secret-essai", 60)
# changer son mot de passe (comme Paramètres > Comptes) : le trousseau suit, il s'ouvre avec le nouveau
AUTRE = "autre-essai-456"
CHANGER = "printf '%s\\n' {0} {1} {1} | LC_ALL=C passwd >/dev/null"
# comme à une nouvelle connexion : un trousseau neuf, à qui PAM donne le mot de passe
ROUVRIR = ("printf {} | setsid gnome-keyring-daemon --replace --unlock --daemonize --components=secrets >/dev/null 2>&1; sleep 2; echo \"ferme : $(gdbus call --session "
           "-d org.freedesktop.secrets -o /org/freedesktop/secrets/collection/login -m org.freedesktop.DBus.Properties.Get org.freedesktop.Secret.Collection Locked)\"; ")
ok &= vm.check("mot de passe changé : le trousseau ne s'ouvre plus avec l'ancien, mais avec le nouveau",
               CHANGER.format(PW, AUTRE) + "; " + ROUVRIR.format(PW) + ROUVRIR.format(AUTRE) + "timeout 10 secret-tool lookup service plume-essai; echo; "
               + CHANGER.format(AUTRE, PW) + " && echo remis; " + ROUVRIR.format(PW) + "true",
               r"ferme : \(<true>,\)\s+ferme : \(<false>,\)\s+secret-essai[\s\S]*remis\s+ferme : \(<false>,\)", 90)
vm.run("grim -g '0,0 64x64' /tmp/petite.png; wl-copy -t image/png < /tmp/petite.png; sleep 1; printf copie-de-texte | wl-copy; sleep 1")
ok &= vm.check("historique du presse-papiers : textes et images", "cliphist -db-path $XDG_RUNTIME_DIR/plume-presse-papiers.db list", r"copie-de-texte[\s\S]*binary data[^\n]*png")
# touches spéciales (vraies touches du clavier virtuel), clé USB (branchée depuis le démarrage, rendue par la session de Léa)
vm.run("wpctl set-volume @DEFAULT_AUDIO_SINK@ 0.50")
for touche, attendu in (("volumeup", "Volume  55 %"), ("audiomute", "Son coupé"), ("audioplay", "Aucune musique")):
    vm.moniteur(f"sendkey {touche}")
    ok &= vm.check(f"touche {touche} : repère à l'écran", f"for i in $(seq 60); do makoctl list | grep -F '{attendu}' && break; sleep 0.1; done", re.escape(attendu))
# devant l'écran seulement (udisks2 2.12 le vérifie) : la console série, elle, devrait donner le mot de passe
ok &= vm.check("clé USB ouverte toute seule dans la session, sans mot de passe",
               "for i in $(seq 20); do mountpoint -q /run/media/$(id -un)/PLUMEUSB && break; sleep 1; done; cat /run/media/$(id -un)/PLUMEUSB/bonjour.txt", r"cle-usb-lue", 60)
ok &= vm.check("sauvegarde des fichiers sur un disque externe (plume-sauvegarde)",
               "plume-sauvegarde --disque /run/media/$(id -un)/PLUMEUSB && plume-sauvegarde maintenant && "
               "ls /run/media/$(id -un)/PLUMEUSB/Plume-sauvegardes/$(id -un)/*/doc.txt", r"doc\.txt", 300)
ok &= vm.check("clé USB éjectée, le message est en français", "udiskie-umount /run/media/$(id -un)/PLUMEUSB && sleep 1 && makoctl list", r"Tu peux le débrancher")
ok &= vm.check("mpv répond aux touches de lecture, 2e écran possible",
               "[ -e /etc/mpv/scripts/mpris.so ] && command -v playerctl wl-mirror && pgrep -u $(id -u) -f 'plume-ecrans --garde' && plume-ecrans --projeter && sleep 1 && makoctl list", r"Aucun autre écran")
# faux wifi d'hôtel : tout ce qui part vers le port 80 est renvoyé vers une page de connexion
vm.reseau()
vm.fichier("/tmp/hotel.py", "import http.server\nclass Page(http.server.BaseHTTPRequestHandler):\n    def do_GET(self):\n        self.send_response(302)\n"
           "        self.send_header('Location', 'http://hotel.essai/connexion')\n        self.end_headers()\nhttp.server.HTTPServer(('127.0.0.1', 8099), Page).serve_forever()\n")
vm.run("sudo nft 'add table ip hotel; add chain ip hotel sortie { type nat hook output priority -100; }; add rule ip hotel sortie tcp dport 80 redirect to :8099'; "
       "setsid python3 -I /tmp/hotel.py >/dev/null 2>&1 & sleep 1")
FENETRE = "swaymsg -t get_tree | jq -e '[.. | objects | select(.app_id? | strings | test(\"firefox\"; \"i\"))] | length > 0' >/dev/null"
ok &= vm.check("wifi d'hôtel : détecté, la page de connexion s'ouvre dans Firefox ; ensuite, réseau normal",
               # (plusieurs essais : la connexion du PC qui teste peut couper à cet instant)
               "etat() { for i in $(seq 8); do e=$(plume-portail); [ \"$e\" = \"Réseau : $1\" ] && break; sleep 4; done; echo \"$e\"; }; "
               f"etat portail; for i in $(seq 60); do {FENETRE} && echo page-ouverte && break; sleep 0.5; done; pgrep -af canonical.html | head -1; "
               "sudo nft delete table ip hotel; pkill -f /tmp/hotel.py; pkill -f /usr/lib/firefox/firefox; etat ok; pkill -f /usr/lib/firefox/firefox",
               r"Réseau : portail[\s\S]*page-ouverte[\s\S]*canonical\.html[\s\S]*Réseau : ok", 200)
# gestes, avec un pavé tactile simulé (uinput) lu par le vrai sway
vm.fichier("/tmp/pave.py", open("/tests/pave-tactile.py").read())
vm.run("sudo modprobe uinput; swaymsg -q 'workspace 1; exec plume-calc'; sleep 5; swaymsg -q 'workspace 2; exec plume-notes'; sleep 5; swaymsg -q workspace 1")
BUREAU = "bureau() { echo \"$1 : bureau $(swaymsg -t get_workspaces -r | jq -r '.[] | select(.focused) | .name')\"; }; "
ok &= vm.check("pavé tactile : trois doigts vers la gauche, bureau suivant ; vers la droite, bureau d'avant",
               BUREAU + "sudo python3 -I /tmp/pave.py gauche; bureau gauche; sudo python3 -I /tmp/pave.py droite; bureau droite", r"gauche : bureau 2\s+droite : bureau 1\s", 60)
ok &= vm.check("pavé tactile : trois doigts vers le haut, vue d'ensemble",
               "timeout 9 swaymsg -t subscribe -m '[\"tick\"]' > /tmp/tick.json & sleep 1; sudo python3 -I /tmp/pave.py haut; cat /tmp/tick.json; "
               "wtype -k Escape; swaymsg -q '[app_id=plume-calc] kill'; swaymsg -q '[app_id=plume-notes] kill'", r"plume-vue", 60)
# fenêtre glissée contre un bord, avec une souris simulée (uinput) ; plume-aimant voit le bouton, et dort quand rien ne bouge
vm.fichier("/tmp/souris.py", open("/tests/souris.py").read())
# (place mesurée dans le bureau : l'écran moins la barre, le dock et les marges de 16 px)
CALC = ("place() { swaymsg -t get_tree | jq -r 'first(.. | objects | select(.type? == \"workspace\" and .name == \"1\")).rect as $b | "
        "first(.. | objects | select(.app_id? == \"plume-calc\")).rect | \"'$1' : \\(.x - $b.x) \\(.width * 2 - $b.width)\"'; }; ")
vm.run("swaymsg -q 'workspace 1; exec plume-calc'; sleep 4; swaymsg -q 'input type:pointer accel_profile flat; input type:pointer pointer_accel 0; [app_id=plume-calc] move absolute position 500 200'; sleep 1")
ok &= vm.check("fenêtre glissée à la souris contre le bord gauche : moitié de l'écran",
               CALC + "place avant; set -- $(swaymsg -t get_tree | jq -r 'first(.. | objects | select(.app_id? == \"plume-calc\")).rect | \"\\(.x + .width / 2 | floor) \\(.y + 14)\"'); "
               "swaymsg -q \"seat seat0 cursor set $1 $2\"; sudo python3 -I /tmp/souris.py -$1 0; place apres", r"avant : 484 [\s\S]*apres : 0 0\b", 60)
ok &= vm.check("plume-aimant dort quand rien ne bouge",
               "sleep 3; f=/proc/$(pgrep -u $(id -u) -f 'python3 .*plume-aimant')/status; a=$(awk '/^voluntary/ { print $2 }' $f); sleep 10; echo \"reveils : $(($(awk '/^voluntary/ { print $2 }' $f) - a))\"",
               r"reveils : \d{1,2}\s", 60)
vm.run("swaymsg -q '[app_id=plume-calc] kill'")
# style Windows : la barre passe en bas, les vraies touches Win + flèche rangent la fenêtre ; puis retour au style Plume
PLACE = ("place() { swaymsg -t get_tree | jq -r 'first(.nodes[] | select(.name != \"__i3\")).rect as $e | first(.. | objects | select(.type? == \"workspace\" and .name == \"1\")).rect as $b | "
         "first(.. | objects | select(.app_id? == \"plume-calc\")).rect as $f | \"'$1' : haut \\($b.y) bas \\($e.height - $b.height - $b.y) fenetre \\($f.x - $b.x) \\($f.width * 2 - $b.width)\"'; }; ")
vm.run("swaymsg -q 'workspace 1; exec plume-calc'; sleep 5; plume-style windows; sleep 3")
vm.moniteur("sendkey meta_l-left")
ok &= vm.check("style Windows : barre des tâches en bas, Win + ← range la fenêtre à gauche",
               PLACE + "sleep 1.5; plume-style; place windows", r"windows\s+windows : haut 16 bas 64 fenetre 0 0\b")
vm.run("grim /tmp/w.png; echo ===B64START windows===; base64 /tmp/w.png; echo ===B64END===", 120)
ok &= vm.check("retour au style Plume : barre en haut, dock en bas",
               PLACE + "plume-style plume; sleep 3; plume-style; place plume; swaymsg -q '[app_id=plume-calc] kill'", r"plume\s+plume : haut 48 bas 108 fenetre", 60)
ok &= vm.check("pas de deuxième verrou de veille : elogind laisse le capot et le bouton à Plume",
               "busctl --system get-property org.freedesktop.login1 /org/freedesktop/login1 org.freedesktop.login1.Manager HandleLidSwitch 2>/dev/null || "
               "gdbus call --system -d org.freedesktop.login1 -o /org/freedesktop/login1 -m org.freedesktop.DBus.Properties.Get org.freedesktop.login1.Manager HandleLidSwitch", r"ignore")
ok &= vm.check("formater demande toujours le mot de passe, même devant l'écran",
               "! pkcheck --action-id org.freedesktop.udisks2.modify-device --process $(pgrep -u $(id -u) -x sway | head -1) && echo formatage-protege", r"formatage-protege")
# mots de passe tapés avec de vraies touches (sendkey), Entrée comprise
ATTENDRE = "for i in $(seq 40); do swaymsg -t get_tree | jq -e '[.. | objects | select(.app_id? | strings | test(\"{}\"))] | length > 0' >/dev/null && break; sleep 0.5; done; sleep 2"
# lancés par sway (« swaymsg exec ») : polkit cherche l'agent de la session d'où vient la demande, et la
# console série en est une autre
vm.run("swaymsg -q 'exec plume-admin id -un > /tmp/admin.txt 2>&1'; " + ATTENDRE.format("^plume-admin$"), 60)
vm.taper(PW + "\n")
ok &= vm.check("mot de passe administrateur des outils Plume (plume-admin)", "sleep 3; cat /tmp/admin.txt", r"(?m)\broot\s*$")
vm.run("swaymsg -q 'exec pkexec id -un > /tmp/pkexec.txt 2>&1'; " + ATTENDRE.format("polkit"), 60)
vm.taper(PW + "\n")
ok &= vm.check("mot de passe administrateur des autres applis (polkit)", "sleep 4; cat /tmp/pkexec.txt", r"(?m)\broot\s*$")
# empreinte digitale : fprintd avec un lecteur virtuel (tests/lecteur-virtuel.sh), et les vraies règles polkit et PAM
vm.fichier("/tmp/poser.py", "import socket, sys, time\n"
           "for _ in range(60):\n    try:\n        s = socket.socket(socket.AF_UNIX); s.connect('/tmp/doigt.sock'); s.sendall(b'SCAN ' + sys.argv[1].encode()); break\n"
           "    except OSError:\n        time.sleep(0.2)\nelse:\n    sys.exit('le lecteur n attend pas de doigt')\n")
vm.run(f"echo {PW} | sudo -S sh -c 'mkdir -p /mnt/essai && mount -o ro LABEL=ESSAI /mnt/essai && install -m755 /mnt/essai/libfprint-2.so.2 /tmp/; umount /mnt/essai; pkill -x fprintd; sleep 1; "
       "FP_VIRTUAL_DEVICE=/tmp/doigt.sock LD_LIBRARY_PATH=/tmp setsid -f /usr/libexec/fprintd -t </dev/null >/tmp/fprintd.txt 2>&1'; sleep 2")
vm.run("swaymsg -q 'exec fprintd-enroll -f right-index-finger > /tmp/doigt.txt 2>&1'; " + ATTENDRE.format("polkit"), 60)
vm.taper(PW + "\n")
ok &= vm.check("empreinte : un doigt enregistré, avec son mot de passe",
               "sleep 3; for i in 1 2 3 4 5; do sudo python3 -I /tmp/poser.py index || break; sleep 0.5; done; sleep 1; cat /tmp/doigt.txt", r"enroll-completed", 60)
VERROUILLE = "pgrep -u $(id -u) -x plume-hud >/dev/null"
ok &= vm.check("empreinte : mauvais doigt refusé, le bon déverrouille l'écran",
               f"swaymsg -q 'exec plume-hud -f'; sleep 4; {VERROUILLE} && sudo python3 -I /tmp/poser.py majeur && sleep 2 && {VERROUILLE} && "
               f"sudo python3 -I /tmp/poser.py index && sleep 3 && ! {VERROUILLE} && echo ouvert-au-doigt", r"ouvert-au-doigt", 60)
vm.run("sudo pkill -x fprintd; sudo rm -rf /var/lib/fprint/$(id -un)")
vm.run("swaymsg -q exec plume-systeme; sleep 5; swaymsg -q exec plume-centre; sleep 5; grim /tmp/s.png; echo ===B64START session===; base64 /tmp/s.png; echo ===B64END===", 120)
# lumière du soir : sur un écran virtuel du noyau (vkms) ajouté à la session, on relit la courbe de couleurs qu'il reçoit
vm.fichier("/tmp/courbe.py", open("/tests/courbe-ecran.py").read())
vm.run("sudo modprobe vkms; sleep 4; C=/dev/dri/$(for c in /sys/class/drm/card?; do readlink -f $c/device | grep -q vkms && echo ${c##*/}; done); "
       "courbe() { echo \"courbe $1 : $(sudo python3 -I /tmp/courbe.py $C | head -1)\"; }; "
       "mkdir -p ~/.config/plume; printf 'COUCHER=00:02\\nLEVER=00:01\\n' > ~/.config/plume/nuit.conf")   # la nuit, à toute heure
ok &= vm.check("lumière du soir : l'écran devient vraiment plus chaud, puis redevient normal",
               "courbe avant; plume-nuit on; sleep 3; plume-nuit on; sleep 3; courbe le-soir; plume-nuit off; sleep 2; courbe apres; rm ~/.config/plume/nuit.conf",
               r"avant : aucune courbe[\s\S]*le-soir : 65535 50\d{3} 32\d{3}\s[\s\S]*apres : aucune courbe", 60)
# réglages sway d'une ancienne version : la veille y est demandée en même temps que par Plume ; choix fait avant la veille sur batterie
ok &= vm.check("veille automatique : une seule, même demandée deux fois d'un coup",
               "mkdir -p ~/.config/plume; echo 'VERROU=0 ECRAN=0' > ~/.config/plume/veille.conf; sh -c 'for i in 1 2 3 4 5; do pkill -x swayidle; sleep 0.5; "
               "plume-veille --demarrage & plume-veille --demarrage; wait; sleep 0.5; pgrep -u $(id -u) -xc swayidle; done' | tr '\\n' ' '", r"1 1 1 1 1", 60)
ok &= vm.check("veille : « Jamais », choisi avant la veille sur batterie, reste jamais",
               "pgrep -u $(id -u) -a swayidle; rm ~/.config/plume/veille.conf", r"swayidle -w before-sleep")
vm.run("swaymsg exit; sleep 6")
ok &= vm.check("déconnexion : retour à l'écran de connexion", "pgrep -af 'plume-hud --greeter'", r"plume-hud", 60)

vm.run("df -h / | tail -1; free -m | sed -n 2p")
# slim-firmware (en dernier : allège le disque de test)
ok &= vm.check("slim-firmware : firmwares allégés, mises à jour xbps toujours possibles",
               "a=$(du -sm /usr/lib/firmware | cut -f1); "
               f"echo {PW} | sudo -S sh /etc/plume/slim-firmware.sh --oui >/tmp/slim.log 2>&1; "
               "b=$(du -sm /usr/lib/firmware | cut -f1); echo \"firmwares : $a Mo -> $b Mo\"; "
               f"{{ [ $b -lt $a ] || [ $b -le 2 ]; }} && [ -f /etc/xbps.d/90-plume-firmware.conf ] && sudo /usr/lib/plume/xbps-patient -S >/dev/null && sudo xbps-install -un >/dev/null && echo slim-ok",
               r"slim-ok", 900, internet=True)
vm.run("tail -4 /tmp/slim.log")
ok &= vm.check("accessibilité : Orca, voix française, clavier à l'écran",
               "command -v orca wvkbd-mobintl && grep -q '^DefaultLanguage \"fr\"' /etc/speech-dispatcher/speechd.conf && echo a11y-ok", r"a11y-ok")
# retour en arrière : instantané, on casse le système (logiciel retiré, fichier ajouté), on restaure
ok &= vm.check("système sur btrfs (sous-volume @)", "findmnt -no FSTYPE,FSROOT /", r"btrfs\s+/@")
code, out = vm.run(f"echo {PW} | sudo -S plume-retour creer 'test du retour'", 120)
m = re.search(r"Instantané (\d+) créé", out)
ok &= m is not None
step("OK : instantané créé" if m else "ECHEC : instantané")
if m:
    vm.run(f"echo {PW} | sudo -S xbps-remove -y micro >/dev/null; sudo touch /etc/plume-marqueur; echo apres > ~/apres.txt; command -v micro || echo micro-retire", 300)
    ok &= vm.check("retour en arrière (restauration)", f"echo {PW} | sudo -S plume-retour restaurer {m.group(1)} --oui", r"Système remis", 300)
    vm.fin("reboot")
    # ============================ après le retour en arrière ============================
    step("Phase 3 : redémarrage après le retour en arrière")
    vm = VM(f"-no-reboot -drive file={DISK},if=virtio,cache=unsafe -nic user,model=virtio-net-pci")
    vm.phrase()
    vm.login("Test.Plume", PW)
    ok &= vm.check("après retour : logiciel retiré revenu, fichier système ajouté disparu",
                   "command -v micro && [ ! -e /etc/plume-marqueur ] && echo systeme-revenu", r"systeme-revenu")
    ok &= vm.check("après retour : fichiers personnels intacts (/home)", "cat ~/doc.txt ~/apres.txt", r"doc[\s\S]*apres")
    ok &= vm.check("après retour : ancien système nettoyé au prochain instantané",
                   f"echo {PW} | sudo -S plume-retour creer suivant >/dev/null && [ \"$(sudo plume-retour | grep -c ancien)\" = 0 ] && echo ancien-nettoye", r"ancien-nettoye")
# un paquet dont l'installation dure 25 s : on éteint au milieu
INSTALLER = ("rm -rf /tmp/lent; mkdir -p /tmp/lent/f/usr/share/lent && cd /tmp/lent && echo {0} > f/usr/share/lent/{0} && "
             "printf '#!/bin/sh -e\\n[ \"$1\" = post ] || exit 0\\necho debut >> /var/log/{0}\\nsleep 25\\necho fin >> /var/log/{0}\\n' > f/INSTALL && chmod 755 f/INSTALL && "
             "xbps-create -q -A noarch -n {0}-1.0_1 -s essai f && xbps-rindex -a {0}-1.0_1.noarch.xbps >/dev/null; cd; "
             f"echo {PW} | sudo -S true; sudo setsid -f /usr/lib/plume/xbps-patient -i -R /tmp/lent -y {{0}} >/tmp/lent.log 2>&1; "
             "for i in $(seq 40); do [ \"$(xbps-query -p state {0})\" = unpacked ] && break; sleep 0.3; done; xbps-query -p state {0}")
ok &= vm.check("installation lente commencée, puis arrêt", INSTALLER.format("arret"), r"unpacked", 60)
vm.fin()

# ============================== démarrage UEFI ===============================
step("Phase 4 : le même disque démarré en UEFI (OVMF)")
uefi_neuf()
vm = VM(f"-no-reboot {UEFI} -drive file={DISK},if=virtio,cache=unsafe -nic user,model=virtio-net-pci")
vm.phrase()
vm.login("Test.Plume", PW)
ok &= vm.check("démarrage UEFI", "[ -d /sys/firmware/efi/efivars ] && echo uefi-ok", r"uefi-ok")
ok &= vm.check("UEFI : écran de connexion", "for i in $(seq 30); do pgrep -f 'plume-hud --greeter' >/dev/null && break; sleep 1; done; pgrep -af 'plume-hud --greeter'", r"plume-hud", 60)
ok &= vm.check("arrêt pendant une installation : il a attendu qu'elle finisse", "xbps-query -p state arret; tr '\\n' ' ' < /var/log/arret", r"installed\s+debut fin\s")
# (sync : comme une coupure plus tard dans l'installation ; dans les 30 premières secondes, btrfs reviendrait simplement à avant)
ok &= vm.check("installation lente commencée, puis courant coupé", INSTALLER.format("coupure") + "; sync", r"unpacked", 60)
vm.moniteur("quit")
vm.p.expect(pexpect.EOF, timeout=30)
vm = VM(f"-no-reboot {UEFI} -drive file={DISK},if=virtio,cache=unsafe -nic user,model=virtio-net-pci")
vm.phrase()
vm.login("Test.Plume", PW)
ok &= vm.check("courant coupé pendant une installation : Plume la finit au démarrage",
               "for i in $(seq 150); do [ \"$(xbps-query -p state coupure)\" = installed ] && break; sleep 1; done; xbps-query -p state coupure; tr '\\n' ' ' < /var/log/coupure",
               r"installed\s+debut debut fin\s", 200)
step("SUCCES : tous les tests sont passés" if ok else "ECHEC : au moins un test a échoué")
vm.fin()
sys.exit(0 if ok else 1)
