#!/usr/bin/env python3
"""Énergie de Plume Void dans QEMU (voir vm-energie-void.sh), avec la fausse batterie du noyau (test_power).
1. veille depuis le menu : le PC dort, se réveille, l'écran est verrouillé
2. batterie à 4 % : alerte, puis session écrite sur le disque et PC éteint ; au démarrage, tout revient
3. veille qui dure : le PC se réveille seul ; branché il reste là, sur batterie il passe en veille prolongée
4. image périmée jetée au démarrage ; désactivation : place rendue
PLUME_TEST_DEPOT=1 : avec les scripts du dépôt, sans refaire l'ISO.
"""
import os
import subprocess
import sys
import time

import pexpect

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import vm_void  # noqa: E402
from vm_void import PW, RESULTATS, VM, die, step  # noqa: E402

MACHINE = ("-no-reboot -drive file=/tmp/disque.qcow2,if=virtio,cache=unsafe -drive file=/tmp/depot.img,format=raw,if=virtio,readonly=on "
           "-nic user,model=virtio-net-pci")
B = "/sys/module/test_power/parameters"


def photo(nom):
    vm.moniteur(f"screendump /tmp/{nom}.ppm")
    time.sleep(1)
    with open(f"{RESULTATS}/{nom}.png", "wb") as f:
        subprocess.run(["pnmtopng", f"/tmp/{nom}.ppm"], stdout=f, stderr=subprocess.DEVNULL)


def attendre_sommeil(delai=60):
    for _ in range(delai):
        if "suspended" in vm.moniteur("info status"):
            return True
        time.sleep(1)
    return False


def dit(bien, quoi):
    step(f"{'OK' if bien else 'ECHEC'} : {quoi}")
    return bien


def reprise(quoi):
    """la VM s'éteint (image écrite sur le disque), on la rallume : la console reprend là où elle en était"""
    global vm
    n = vm_void.counter
    try:
        vm.p.expect(pexpect.EOF, timeout=240)
    except pexpect.TIMEOUT:
        die(f"le PC ne s'est pas éteint ({quoi})")
    step(f"OK : {quoi} : session écrite sur le disque, PC éteint")
    vm = VM(MACHINE)
    vm.phrase()
    vm.expect(rf"@@FIN-{n}-0@@", 300, "reprise de la session")
    return vm.check("au démarrage suivant, tout est revenu (mémoire, programmes, fenêtres)",
                    "cat /run/temoin /tmp/temoin; ps -o args= -p $(cat /tmp/pid); swaymsg -t get_tree | grep -o plume-notes | head -1",
                    r"en-memoire[\s\S]*en-memoire[\s\S]*sleep 98765[\s\S]*plume-notes")


VERROU = "pgrep -u $(id -u) -x plume-hud >/dev/null && echo verrouille"

vm = VM(MACHINE)
vm.phrase()
vm.login("Test.Plume", PW)
vm.sudo_durable()
step("Connexion de l'utilisateur OK")
vm.run(f"echo {PW} | sudo -S modprobe test_power battery_capacity=80 battery_status=discharging ac_online=off usb_online=off")
if os.environ.get("PLUME_TEST_DEPOT") == "1":
    vm.run("sudo mount -o ro /dev/disk/by-label/DEPOT /mnt && sudo install -m755 /mnt/plume-* /usr/bin/; sudo umount /mnt")
ok = vm.session()
ok &= vm.check("veille prolongée active", "plume-veille-prolongee", r"ACTIVE \(")
vm.run("echo en-memoire | sudo tee /run/temoin > /tmp/temoin; sleep 98765 & echo $! > /tmp/pid; swaymsg -q exec plume-notes; sleep 6")
# pour savoir quand la session est revenue
vm.fichier("/tmp/99-essai", "#!/bin/sh\ntouch /run/repris\n")
vm.run("sudo install -Dm755 /tmp/99-essai /etc/zzz.d/resume/99-essai")

step("Partie 1 : veille et réveil")
vm.run("swaymsg -q 'exec plume-veille maintenant'")
ok &= dit(attendre_sommeil(), "le PC s'endort sans mot de passe")
vm.moniteur("system_wakeup")
time.sleep(4)
ok &= vm.check("au réveil, l'écran est verrouillé", VERROU, r"verrouille", 60)
photo("verrou")
vm.taper(PW + "\n")
ok &= vm.check("le mot de passe déverrouille", "sleep 4; pgrep -u $(id -u) -x plume-hud || echo ouvert", r"ouvert")

step("Partie 2 : batterie vide")
ok &= vm.check("niveau de la batterie lu", "plume-batterie --etat", r"80 ?%, sur batterie")
# la fausse batterie du noyau sait se limiter depuis Linux 6.18 : la demande va jusqu'à elle, par UPower. Depuis la session
# (Paramètres › Énergie) : polkit la refuse à cette console série
vm.fichier("/tmp/menager.sh", "T=/sys/class/power_supply/test_battery/charge_types\nplume-batterie --menager\nplume-batterie --menager oui; cat $T\n"
           "plume-batterie --menager non; cat $T\necho fini\n")
ok &= vm.check("ménager la batterie : la limite de charge arrive au noyau, puis est retirée",
               "swaymsg -q 'exec sh /tmp/menager.sh > /tmp/menager.txt 2>&1'; for i in $(seq 20); do grep -q fini /tmp/menager.txt && break; sleep 0.5; done; cat /tmp/menager.txt",
               r"non\s+oui\s+Standard \[Long_Life\]\s+non\s+\[Standard\] Long_Life\s+fini")
vm.run(f"sudo rm -f /run/repris; echo 4 | sudo tee {B}/battery_capacity; pgrep -af 'plume-batterie --surveiller'")
# rien à lancer : la surveillance de la session s'en charge (une minute au plus, puis 30 s de sursis)
vm_void.counter += 1
vm.p.send(f'while [ ! -e /run/repris ]; do sleep 1; done; sleep 3; echo "@@F""IN-{vm_void.counter}-0@@"\r')
try:   # l'alerte, puis l'extinction : les cinq dernières photos
    for i in range(30):
        time.sleep(4)
        photo(f"batterie-{i % 5}")
except OSError:
    pass
ok &= reprise("batterie à 4 %")
ok &= vm.check("et l'écran est verrouillé", VERROU, r"verrouille", 60)
ok &= vm.check("mémoire d'échange : seulement en RAM de nouveau", "sleep 5; swapon --show=NAME --noheadings; findmnt /run/plume-veille || echo rendu", r"^(?![\s\S]*plume-veille/image)[\s\S]*zram[\s\S]*rendu")
vm.taper(PW + "\n")
ok &= vm.check("partition de démarrage rouverte", "sleep 2; findmnt -no FSTYPE /boot/efi", r"vfat")

step("Partie 3 : veille qui dure")
vm.run(f"echo 60 | sudo tee {B}/battery_capacity; echo charging | sudo tee {B}/battery_status; echo on | sudo tee {B}/ac_online; sleep 2")
vm_void.counter += 1
vm.p.send(f'sudo plume-veille-prolongee veille 15; echo "@@F""IN-{vm_void.counter}-0@@"\r')
ok &= dit(attendre_sommeil(), "branché : le PC s'endort")
vm.expect(r"yawn\.\s*Zzzz", 90, "réveil par l'horloge")   # trop court pour être vu par le moniteur : lu sur la console
ok &= dit(attendre_sommeil(20), "toujours branché : l'horloge le réveille, il se rendort")
vm.moniteur("system_wakeup")
vm.expect(rf"@@FIN-{vm_void.counter}-0@@", 60, "réveil par quelqu'un")
step("OK : réveillé par quelqu'un : il reste allumé")
vm.run(f"echo discharging | sudo tee {B}/battery_status; echo off | sudo tee {B}/ac_online; sleep 2")
# un disque Windows ouvert : s'il l'était encore à la reprise, alors que Windows a tourné entre-temps, il serait abîmé
vm.run("truncate -s 64M /tmp/c.img; sudo mkntfs -F -Q -q /tmp/c.img; sudo mkdir -p '/mnt/Disque C'; sudo mount -t ntfs -o loop /tmp/c.img '/mnt/Disque C'; "
       "echo note | sudo tee '/mnt/Disque C/note.txt'; cd '/mnt/Disque C'")
ok &= vm.check("fichier de Windows en cours d'utilisation : pas de veille prolongée", "sudo plume-veille-prolongee maintenant; echo code=$?; findmnt -no FSTYPE /boot/efi", r"disque Windows est ouvert[\s\S]*code=1[\s\S]*vfat")
vm_void.counter += 1
vm.p.send(f'cd; sudo plume-veille-prolongee veille 15; echo "@@F""IN-{vm_void.counter}-0@@"\r')
ok &= reprise("toujours en veille sur batterie")
ok &= vm.check("disque Windows refermé avant, son contenu écrit", "! findmnt '/mnt/Disque C' && sudo mount -t ntfs -o loop /tmp/c.img '/mnt/Disque C' && cat '/mnt/Disque C/note.txt'; sudo umount '/mnt/Disque C'", r"note")

step("Partie 4 : image périmée, désactivation")
SIGNATURE = "sudo dd if=/mnt/image bs=1 skip=4086 count=10 2>/dev/null; echo"
vm.run("sudo mount -o subvol=@veille $(findmnt -no SOURCE / | sed 's/\\[.*//') /mnt; printf S1SUSPEND | sudo dd of=/mnt/image bs=1 seek=4086 conv=notrunc 2>/dev/null; sync")
ok &= vm.check("image non reprise : jetée au démarrage", f"sudo plume-veille-prolongee perimer; {SIGNATURE}", r"jetée[\s\S]*SWAPSPACE2")
vm.run("sudo umount /mnt")
ok &= vm.check("désactivée : place rendue, démarrage nettoyé",
               "sudo plume-veille-prolongee desactiver && ! sudo grep -q resume= /boot/grub/grub.cfg && ! sudo btrfs subvolume list / | grep -q @veille && plume-veille-prolongee",
               r"INACTIVE", 180)
ok &= vm.check("réactivée depuis le système installé", "sudo plume-veille-prolongee activer && sudo grep -c 'resume=UUID=.* resume_offset=' /boot/grub/grub.cfg && plume-veille-prolongee",
               r"ACTIVE \(", 300)
step("SUCCES : tous les tests sont passés" if ok else "ECHEC : au moins un test a échoué")
vm.fin()
sys.exit(0 if ok else 1)
