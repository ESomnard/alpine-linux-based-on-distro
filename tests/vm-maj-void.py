#!/usr/bin/env python3
"""Un Plume Void déjà installé reçoit la nouvelle version par plume-maj (voir vm-maj-void.sh).
1. installe l'ancienne ISO, avec un compte et des réglages d'utilisateur
2. plume-maj -y avec le nouveau dépôt, pendant qu'une session est ouverte ; redémarrage
3. services arrivés avec la nouvelle version, session, mots de passe, réglages gardés
"""
import os
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from vm_void import BOUCLES, ELOGIND, PW, RESULTATS, VM, die, live, step  # noqa: E402

ANCIEN = f"{RESULTATS}/ancien.qcow2"
RESEAU = "-nic user,model=virtio-net-pci"

if os.environ.get("PLUME_TEST_PHASE2") != "1":
    step("Phase 1 : installation de l'ancienne version")
    vm = live(f"-drive file={ANCIEN},if=virtio,cache=unsafe")
    vm.run(f"printf 'DISQUE=/dev/vda\\nUTILISATEUR=Test.Plume\\nMOT_DE_PASSE={PW}\\nREDEMARRER=non\\nNOYAU_EXTRA=\"console=ttyS0,115200\"\\n' > /tmp/auto.conf")
    # shadow 4.20 a renommé cette option de useradd : les ISO de décembre 2026 s'arrêtent à la création du compte.
    # Corrigée ici pour obtenir un ancien système installé (seule différence avec l'ISO telle quelle).
    vm.run("sed -i 's/useradd --badnames /useradd --badname /' /etc/plume/install.sh")
    code, out = vm.run("sh /etc/plume/install.sh --auto /tmp/auto.conf 2>&1 | tail -15", 5400)
    if "Installation termin" not in out:
        die("installation : " + out[-600:])
    vm.fin()

subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-b", ANCIEN, "-F", "qcow2", "/tmp/maj.qcow2"], check=True)
# paquets Void déjà téléchargés pour fabriquer l'ISO : la VM ne va chercher sur Internet que les plus récents
CACHE = "-virtfs local,path=/o/cache-void,mount_tag=paquets,security_model=none,readonly=on"
PRENDRE = """modprobe 9pnet_virtio && mount -t 9p -o trans=virtio,version=9p2000.L,ro,msize=262144 paquets /mnt || exit
mkdir -p /var/cache/xbps && cd /mnt && for f in *.xbps *.xbps.sig2; do
	case $f in plume-*) ;; *) [ -e /var/cache/xbps/$f ] || ln -s /mnt/$f /var/cache/xbps/ ;; esac
done
"""
MACHINE = f"-no-reboot -drive file=/tmp/maj.qcow2,if=virtio,cache=unsafe {RESEAU}"

step("Phase 2 : mise à jour par plume-maj")
vm = VM(f"{MACHINE} {CACHE}")
vm.login("Test.Plume", PW)
vm.sudo_durable()
vm.run("xbps-query -l | grep -E ' plume-(bureau|outils|reglages|shell)-' | awk '{print $2}'; ls /var/service/")
ok = vm.session()
vm.run("AVANT=$(pgrep -u $(id -u) -x sway | head -1)")
# des réglages d'utilisateur, à retrouver tels quels (dont la veille, que les premières versions lançaient d'ici)
vm.run("echo 'bindsym Mod4+F12 exec foot   # à moi' >> ~/.config/sway/config; echo 'exec plume-veille --demarrage' >> ~/.config/sway/config; mkdir -p ~/.config/plume; echo 'VERROU=15 ECRAN=20' > ~/.config/plume/veille.conf; cp ~/.config/sway/config /tmp/avant.conf; cp ~/.config/sway/config ~/avant.conf")
ok &= vm.internet()
vm.run("printf 'repository=http://10.0.2.2:8000\\n' | sudo tee /etc/xbps.d/05-essai.conf")
vm.fichier("/tmp/prendre.sh", PRENDRE)
vm.run("sudo sh /tmp/prendre.sh; ls /var/cache/xbps | wc -l")
code, out = vm.run("sudo xbps-install -S 2>&1 | tail -4; plume-maj -y 2>&1 | tail -40", 3600)
ok &= vm.check("mise à jour faite", "[ \"$(xbps-query -p pkgver plume-bureau)\" = \"$(xbps-query -R -p pkgver plume-bureau)\" ] && xbps-query -p pkgver plume-bureau && xbps-query plume-centre | grep -m1 pkgver", r"plume-centre")
if not ok:
    step("Fin de la mise à jour :\n" + out[-2500:])
ok &= vm.check("la session ouverte pendant la mise à jour continue", "sleep 5; [ -n \"$AVANT\" ] && [ \"$AVANT\" = \"$(pgrep -u $(id -u) -x sway | head -1)\" ] && swaymsg -t get_version && "
               "pgrep -u $(id -u) -x plume-shell && echo continue", r"continue")
vm.run("sudo find /var/cache/xbps -type l -delete; sudo umount /mnt")
ok &= vm.check("plus rien à mettre à jour", "R=$(sudo xbps-install -Sun 2>&1 | grep -vF '[*]'); echo \"reste:[$R]\"", r"reste:\[\]")
ok &= vm.check("paquets en ordre", "R=$(sudo xbps-pkgdb -a 2>&1 | grep -viE 'plume-void|sha256 mismatch|^$' | tail); echo \"soucis:[$R]\"", r"soucis:\[\]", 300)
vm.fin("reboot")

step("Phase 3 : après la mise à jour")
vm = VM(f"{MACHINE} -device qemu-xhci -drive if=none,id=cle,format=raw,file=/tmp/usb.img -device usb-storage,drive=cle,removable=on")
vm.login("Test.Plume", PW)
vm.sudo_durable()
for s in ("dbus", "seatd", "greetd", "nftables", "iwd", "socklog-unix", "nanoklogd", "earlyoom", "plume-entretien", "plume-temps"):
    ok &= vm.check(f"service {s}", f"sudo sv status {s}", rf"run: {s}: \(pid")
ok &= vm.check("elogind : un seul, lancé par la première connexion", ELOGIND, r"instances:1 dossiers:prets service:aucun")
ok &= vm.check("aucun service ne redémarre en boucle", BOUCLES, r"services-stables", 60)
ok &= vm.check("écran de connexion", "for i in $(seq 30); do pgrep -f 'plume-hud --greeter' >/dev/null && break; sleep 1; done; pgrep -af 'plume-hud --greeter'", r"plume-hud", 60)
ok &= vm.check("accueil des consoles : celui de Plume, plus celui de la clé de Void", "cat /etc/issue", r"^(?![\s\S]*voidlinux)[\s\S]*Plume Linux")
ok &= vm.check("pays du wifi réglé", "grep Country /etc/iwd/main.conf", r"Country=")
ok &= vm.check("pare-feu toujours actif", "plume-parefeu", r"\bACTIF")
ok &= vm.session()
ok &= vm.check("clé USB ouverte toute seule dans la session",
               "for i in $(seq 40); do mountpoint -q /run/media/$(id -un)/PLUMEUSB && break; sleep 0.5; done; cat /run/media/$(id -un)/PLUMEUSB/bonjour.txt", r"cle-usb-lue", 60)
ok &= vm.check("réglages de l'utilisateur gardés", "cmp ~/avant.conf ~/.config/sway/config && . ~/.config/plume/veille.conf && echo verrou=$VERROU", r"verrou=15")
ok &= vm.check("configuration sway acceptée, sans avertissement", "swaymsg reload; sleep 3; pgrep -x swaynag || echo sans-avertissement", r"sans-avertissement")
ok &= vm.check("nouveautés lancées dans la session (presse-papiers, alarmes, batterie, mots de passe)",
               "pgrep -u $(id -u) -f 'wl-paste --watch' && pgrep -u $(id -u) -f plume-alarmes && pgrep -u $(id -u) -f polkit-mate-auth && echo lances", r"lances")
ok &= vm.check("touches de lecture, 2e écran, clés USB en français",
               "command -v playerctl wl-mirror && [ -e /etc/mpv/scripts/mpris.so ] && pgrep -u $(id -u) -f 'plume-ecrans --garde' && grep -qF '[app-name=plume-touches]' ~/.config/mako/config && grep -qF '[mode=jeu' ~/.config/mako/config && "
               "tr '\\0' '\\n' < /proc/$(pgrep -u $(id -u) -f bin/udiskie | head -1)/cmdline | grep udiskie.yml", r"udiskie\.yml")
ok &= vm.check("partage d'écran : portail livré par Plume (ou plus récent), choix avec aperçus",
               "xbps-uhelper cmpver \"$(xbps-query -p pkgver xdg-desktop-portal-wlr)\" xdg-desktop-portal-wlr-0.9.0_1; echo \"portail:$?\"; "
               "grep ^chooser_cmd /etc/xdg/xdg-desktop-portal-wlr/config; command -v grim; plume-visio --etat",
               r"portail:[01]\b[\s\S]*chooser_cmd=plume-visio --choisir[\s\S]*bin/grim[\s\S]*Il n'est pas partagé")
ok &= vm.check("elogind : session active", "loginctl show-session $XDG_SESSION_ID -p Active", r"Active=yes")
ok &= vm.check("trousseau ouvert avec le mot de passe de la session",
               "printf secret-essai | timeout 20 secret-tool store --label=essai service plume-essai && timeout 20 secret-tool lookup service plume-essai", r"secret-essai", 60)
vm.run("printf ancien-texte | wl-copy; sleep 1; printf autre | wl-copy; sleep 1")
ok &= vm.check("historique du presse-papiers (Super + V)", "cliphist -db-path $XDG_RUNTIME_DIR/plume-presse-papiers.db list", r"ancien-texte")
ok &= vm.check("un seul swayidle, avec le délai choisi", "pgrep -u $(id -u) -xc swayidle; tr '\\0' ' ' < /proc/$(pgrep -u $(id -u) -x swayidle | head -1)/cmdline", r"(?m)^(?:\$ )?1\s*$[\s\S]*timeout 900")
ok &= vm.check("le capot et la veille verrouillent l'écran", "ls -l /etc/zzz.d/suspend/10-plume-verrou && swaymsg -t get_binding_modes >/dev/null && echo verrou-pose", r"verrou-pose")
vm.run("swaymsg -q exec plume-systeme; sleep 6; swaymsg -q exec plume-centre; sleep 4")
ok &= vm.check("nouveaux réglages et panneau rapide ouverts", "swaymsg -t get_tree | grep -o 'plume-systeme' | head -1; pgrep -u $(id -u) -f plume-centre && echo ouverts", r"plume-systeme[\s\S]*ouverts")
vm.moniteur("screendump /tmp/session.ppm")
time.sleep(1)
with open(f"{RESULTATS}/session.png", "wb") as f:
    subprocess.run(["pnmtopng", "/tmp/session.ppm"], stdout=f, stderr=subprocess.DEVNULL)
vm.run("swaymsg exit; sleep 6")
ok &= vm.check("déconnexion : retour à l'écran de connexion", "pgrep -af 'plume-hud --greeter'", r"plume-hud", 60)
ok &= vm.check("clé USB refermée à la déconnexion, pour le compte suivant", "findmnt -rno TARGET | grep /run/media/ || echo cle-rendue", r"cle-rendue")
step("SUCCES : tous les tests sont passés" if ok else "ECHEC : au moins un test a échoué")
vm.fin()
sys.exit(0 if ok else 1)
