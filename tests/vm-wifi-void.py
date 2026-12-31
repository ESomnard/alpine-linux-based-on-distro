#!/usr/bin/env python3
"""Partage de connexion (plume-partage) dans QEMU : la carte wifi du PC émet, un « téléphone » s'y connecte.
Le téléphone est la 2e carte virtuelle, isolée dans un espace réseau : WPA2 par wpa_supplicant, adresse par
udhcpc, puis Internet à travers le PC.
PLUME_TEST_DEPOT=1 : avec le plume-partage et le plume-touches du dépôt, sans refaire l'ISO.
"""
import base64
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from vm_void import PW, VM, step  # noqa: E402

NOM, MDP = "Plume d'essai", r"essai \ wifi 42"   # apostrophe, espaces et barre oblique : à bien transmettre
T = "sudo ip netns exec tel"

vm = VM("-no-reboot -drive file=/o/test-void/disk.qcow2,if=virtio,snapshot=on -nic user,model=virtio-net-pci "
        "-device qemu-xhci -drive if=none,id=cle,format=raw,file=/tmp/wifi.img -device usb-storage,drive=cle")
vm.phrase()
vm.login("Test.Plume", PW)
vm.sudo_durable()
step("Connexion de l'utilisateur OK")


def fichier(chemin, texte):
    vm.run(f"echo {base64.b64encode(texte.encode()).decode()} | base64 -d > {chemin}")


# comme sur un vrai PC : les cartes sont là avant iwd. Deux cartes qui apparaissent ensemble pendant qu'il tourne : il en
# perd une, une fois sur deux (il supprime wlan0 pour la recréer, et la 2e carte prend ce nom entre-temps)
ok = vm.check("deux cartes wifi virtuelles",
              f"echo {PW} | sudo -S mount -o ro /dev/disk/by-label/WIFI /mnt && sudo sv stop iwd && sudo modprobe mac80211 && sudo insmod /mnt/hwsim.ko radios=2 && sudo sv start iwd && "
              "for i in $(seq 20); do iwctl device list | grep -c 'wlan[01]' | grep -qx 2 && break; sleep 1; done; iwctl device list && echo cartes-ok", r"(?s)(?=.*wlan0)(?=.*wlan1).*cartes-ok", 60)
if os.environ.get("PLUME_TEST_DEPOT") == "1":
    vm.run("sudo install -m755 /mnt/plume-partage /mnt/plume-touches /usr/bin/")
ok &= vm.internet()
ok &= vm.check("outils du téléphone", "sudo PLUME_ESSAIS=20 /usr/lib/plume/xbps-patient -Sy iw wpa_supplicant busybox >/tmp/xbps.log 2>&1 || tail -4 /tmp/xbps.log; command -v iw wpa_supplicant busybox", r"/busybox", 900)

# ---- le téléphone : sa carte passe dans un espace réseau à part (fichiers là où AppArmor les permet à wpa_supplicant)
fichier("/tmp/tel.conf", f'ctrl_interface=/run/wpa_supplicant\nnetwork={{\n  ssid="{NOM}"\n  psk="{MDP}"\n  key_mgmt=WPA-PSK\n}}\n')
fichier("/tmp/adresse.sh", '#!/bin/sh\n[ "$1" = bound ] || exit 0\nip addr add "$ip/$mask" dev "$interface"\nip route add default via "$router"\n'
        'mkdir -p /etc/netns/tel\necho "nameserver $dns" > /etc/netns/tel/resolv.conf\necho "adresse $ip par $router, noms par $dns"\n')
fichier("/tmp/mdp", MDP + "\n")
ok &= vm.check("la 2e carte devient un téléphone",
               "chmod 755 /tmp/adresse.sh; sudo install -Dm600 /tmp/tel.conf /etc/wpa_supplicant/tel.conf; sudo mkdir -p /run/wpa_supplicant; P=phy$(cat /sys/class/net/wlan1/phy80211/index); sudo ip netns add tel; sudo iw phy $P set netns name tel; sleep 1; "
               f"for i in $({T} iw dev | sed -n 's/.*Interface //p'); do {T} iw dev $i del; done; "
               f"{T} iw phy $P interface add tel0 type managed && {T} ip link set tel0 up && {T} iw dev", r"Interface tel0")

# ---- refus clairs
ok &= vm.check("mot de passe trop court refusé", "echo court | sudo plume-partage demarrer X; echo code=$?", r"8 à 63[\s\S]*code=1")
ok &= vm.check("nom avec « / » refusé", "sudo plume-partage demarrer ../x < /tmp/mdp; echo code=$?", r"sans « / »[\s\S]*code=1")
vm.run("R=$(ip -4 route show default | head -1); sudo ip route del $R")
ok &= vm.check("sans Internet : refusé, et expliqué", f'sudo plume-partage demarrer "{NOM}" < /tmp/mdp; echo code=$?', r"par le câble[\s\S]*code=1")
vm.run("sudo ip route add $R")

# ---- partage
RELAIS = "cat /proc/sys/net/ipv4/ip_forward"
_, avant = vm.run(RELAIS)
ok &= vm.check("partage démarré", f'sudo plume-partage demarrer "{NOM}" < /tmp/mdp', r"Partage actif", 90)
ok &= vm.check("le téléphone trouve le réseau et s'y connecte (WPA2)",
               f"{T} wpa_supplicant -B -i tel0 -c /etc/wpa_supplicant/tel.conf -f /run/wpa_supplicant/tel.log; "
               f"for i in $(seq 30); do {T} wpa_cli -p /run/wpa_supplicant -i tel0 status | grep -q COMPLETED && break; sleep 1; done; {T} wpa_cli -p /run/wpa_supplicant -i tel0 status",
               r"wpa_state=COMPLETED", 60)
ok &= vm.check("le téléphone reçoit une adresse",
               f"{T} busybox udhcpc -i tel0 -n -q -t 10 -x hostname:telephone -s /tmp/adresse.sh 2>&1", r"adresse 192\.168\.73\.\d+ par 192\.168\.73\.1, noms par 192\.168\.73\.1", 60)
ok &= vm.check("le téléphone va sur Internet (nom traduit, page lue)",
               f"{T} wget -q -T 20 -t 2 -O - http://repo-default.voidlinux.org/ | wc -c | sed 's/^/octets lus : /'", r"lus : [1-9]\d+", 90)
ok &= vm.check("le téléphone n'entre pas dans le PC (pare-feu)",
               "(cd /usr/share/plume && exec python3 -m http.server 8000 >/dev/null 2>&1) & "
               "for i in $(seq 30); do wget -q -T 2 -t 1 -O /dev/null http://127.0.0.1:8000/ && echo serveur-pret && break; sleep 1; done; "
               f"! {T} wget -q -T 5 -t 1 -O /dev/null http://192.168.73.1:8000/ && echo pc-protege; kill %1", r"serveur-pret[\s\S]*pc-protege", 90)
ok &= vm.check("appareil visible, sans sudo", "plume-partage", r"ACTIF[\s\S]*192\.168\.73\.\d+  telephone")
ok &= vm.check("réglages lisibles par les administrateurs seulement",
               "stat -c '%a %G' /etc/plume/partage.json; [ -z \"$(sudo ls -A /var/lib/iwd/ap)\" ] && echo profil-efface", r"640 wheel[\s\S]*profil-efface")
if not ok:
    vm.run("sudo nft list ruleset | tail -60; ip -br addr; iwctl ap list; sudo tail -20 /run/wpa_supplicant/tel.log; sudo grep -rhs iwd /var/log/socklog/ | tail -20")

# ---- arrêt : tout redevient comme avant
ok &= vm.check("partage arrêté", "sudo plume-partage arreter && plume-partage", r"Partage arrêté[\s\S]*INACTIF", 60)
ok &= vm.check("rien ne reste : règles, relais, adresse, serveur d'adresses",
               "! sudo nft list ruleset | grep -q plume.partage && ! ip -4 addr show wlan0 | grep -q 192.168.73 && ! pgrep -x dnsmasq && echo propre", r"propre")
_, apres = vm.run(RELAIS)
ok &= avant.split()[:1] == apres.split()[:1]
step("OK : relais réseau remis comme avant" if avant.split()[:1] == apres.split()[:1] else f"ECHEC : relais réseau {avant} puis {apres}")
ok &= vm.check("la carte wifi cherche de nouveau les réseaux", "for i in $(seq 10); do iwctl station wlan0 show 2>/dev/null | grep -q State && break; sleep 1; done; iwctl station wlan0 show", r"State")
ok &= vm.check("deuxième partage, avec les réglages gardés", "sudo plume-partage demarrer && sudo plume-partage arreter", r"Partage actif[\s\S]*arrêté", 90)

# ---- touche « mode avion » d'un portable (KEY_RFKILL, clavier virtuel uinput) : le noyau coupe les radios,
# Plume le montre, et la session remet le wifi sans mot de passe (bouton du centre de contrôle)
fichier("/tmp/avion.py", """import fcntl, os, struct, time
f = os.open("/dev/uinput", os.O_WRONLY)
fcntl.ioctl(f, 0x40045564, 1)     # UI_SET_EVBIT : des touches
fcntl.ioctl(f, 0x40045565, 247)   # UI_SET_KEYBIT : KEY_RFKILL
os.write(f, struct.pack("80sHHHHi256i", b"portable d'essai", 3, 1, 1, 1, 0, *[0] * 256))
fcntl.ioctl(f, 0x5501)            # UI_DEV_CREATE
while not os.path.exists("/tmp/bureau-pret"):
    time.sleep(.1)
for v in (1, 0):
    os.write(f, struct.pack("llHHi", 0, 0, 1, 247, v) + struct.pack("llHHi", 0, 0, 0, 0, 0))
    time.sleep(.1)
time.sleep(1.2)
""")
ok &= vm.session()
WIFI = "cat $(grep -l wlan /sys/class/rfkill/*/type | sed 's/type$/soft/') | sort -u | tr -d '\\n'"
ok &= vm.check("touche « mode avion » : wifi coupé, et Plume le dit",
               "sudo modprobe uinput; sudo python3 -I /tmp/avion.py & "
               # la session vient de s'ouvrir : sway doit avoir vu ce clavier, et les notifications être prêtes
               "for i in $(seq 40); do swaymsg -t get_inputs | grep -q portable && makoctl mode >/dev/null 2>&1 && break; sleep 0.5; done; sleep 1; touch /tmp/bureau-pret; "
               "for i in $(seq 100); do makoctl list | grep -i avion && break; sleep 0.1; done; wait; "
               f"echo coupe=$({WIFI})", r"Mode avion activé[\s\S]*coupe=1\s", 60)   # le message ne reste que 1,5 s : on le guette
ok &= vm.check("wifi remis depuis la session, sans mot de passe",
               f"rfkill unblock wlan && sleep 2 && echo coupe=$({WIFI}) && iwctl device wlan0 set-property Powered on; for i in $(seq 10); do iwctl station wlan0 show 2>/dev/null | grep -q State && break; sleep 1; done; iwctl station wlan0 show",
               r"coupe=0\s[\s\S]*State", 60)
step("SUCCES : tous les tests sont passés" if ok else "ECHEC : au moins un test a échoué")
vm.fin()
sys.exit(0 if ok else 1)
