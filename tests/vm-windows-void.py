#!/usr/bin/env python3
"""Plume Void installé à côté de Windows, dans QEMU en UEFI (voir vm-windows-void.sh).
1. ISO live : l'installateur propose l'espace libre ; installation automatique (ESPACE=libre)
2. les partitions et le chargeur de Windows n'ont pas changé d'un octet
3. Plume démarre depuis l'entrée UEFI qu'il a ajoutée ; Windows est dans son menu ; ses fichiers se lisent,
   sans pouvoir y écrire tant qu'il est arrêté par le « démarrage rapide »
4. Windows démarre depuis ce menu
5. noyau signé (Secure Boot) dans la petite partition de démarrage partagée ; Windows est toujours intact
6. Secure Boot activé pour de vrai : Plume démarre, GRUB (non signé) est refusé, Windows se choisit dans le menu signé
"""
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from vm_void import CHIFFRE, DEPOT, PHRASE, PW, RESULTATS, UEFI, VM, die, live, step, uefi_neuf  # noqa: E402

DISQUE = f"{RESULTATS}/disque.img"
# l'horloge du PC est à l'heure locale (de Paris, voir TZ dans le .sh), comme Windows la règle
LECTEUR = f"{UEFI} -rtc base=localtime -drive file={DISQUE},format=raw,if=virtio,discard=unmap,cache=unsafe"
HORLOGE = ("chronyc waitsync 60 0 0 1 >/dev/null; sleep 5; "
           "echo \"horloge du PC $(cut -c1-5 /sys/class/rtc/rtc0/time), heure de Paris $(TZ=Europe/Paris date +%H:%M)\"", r"du PC (\d\d):\d\d, heure de Paris \1:")


def empreintes():
    return subprocess.run(["sh", "/tests/vm-windows-disque.sh", "--empreintes", DISQUE], check=True, capture_output=True, text=True).stdout


avant = empreintes()
step("Phase 1 : ISO live en UEFI, sur un PC où Windows est installé")
uefi_neuf()
vm = live(LECTEUR)
ok = vm.check("live démarré en UEFI", "[ -d /sys/firmware/efi/efivars ] && echo uefi", r"uefi")
# l'entrée que Windows crée lui-même sur un vrai PC
vm.run("efibootmgr -q -c -d /dev/vda -p 1 -L 'Windows Boot Manager' -l '\\EFI\\Microsoft\\Boot\\bootmgfw.efi'")
ok &= vm.check("l'installateur propose de garder Windows",
               "sh /etc/plume/install.sh --disques", r"vda\|libre\|vda — à côté de Windows, dans les 3\d Go libres")
if not DEPOT:   # réglage du démarrage de la clé : il vient de l'ISO
    ok &= vm.check("la clé USB, une fois sur Internet, n'a pas changé l'horloge du PC", *HORLOGE)
conf = (f"DISQUE=/dev/vda\nESPACE=libre\nUTILISATEUR=Test.Plume\nMOT_DE_PASSE={PW}\nREDEMARRER=non\nNOYAU_EXTRA=console=ttyS0,115200\n"
        + (f"CHIFFREMENT=oui\nPHRASE_CHIFFREMENT={PHRASE}\n" if CHIFFRE else ""))
vm.run(f"printf '{conf}' > /tmp/auto.conf")
code, out = vm.run("sh /etc/plume/install.sh --auto /tmp/auto.conf 2>&1 | tail -30", 5400)
if "Installation termin" not in out:
    vm.run("sgdisk -p /dev/vda; lsblk -f; efibootmgr; mount | grep plume-cible", 60)
    die("installation : " + out[-900:])
ok &= vm.check("installation terminée, Windows reconnu", f"echo '{'garde' if 'Windows est gardé' in out else 'absent'}'", r"garde")
ok &= vm.check("entrées de démarrage UEFI : Plume et Windows", "efibootmgr", r"(?s)(?=.*\* Plume)(?=.*\* Windows Boot Manager)")
vm.fin()


def windows_intact(quand):
    apres = empreintes()
    if avant == apres:
        step(f"OK : partitions et chargeur de Windows intacts, au bit près ({quand})")
        return True
    step(f"ECHEC : Windows a été modifié ({quand})\n--- avant\n{avant}--- après\n{apres}")
    return False


ok &= windows_intact("après l'installation")

step("Phase 2 : démarrage de Plume (UEFI)")
vm = VM(f"-no-reboot {LECTEUR} -nic user,model=virtio-net-pci")
vm.phrase()
vm.login("Test.Plume", PW)
vm.sudo_durable()
ok &= vm.check("Plume a démarré par son entrée UEFI", f"echo {PW} | sudo -S efibootmgr -v | grep -A1 BootCurrent; findmnt -no FSTYPE /", r"btrfs")
ok &= vm.check("écran de connexion", "for i in $(seq 30); do pgrep -f 'plume-hud --greeter' >/dev/null && break; sleep 1; done; pgrep -af 'plume-hud --greeter'", r"plume-hud", 60)
# comme depuis « Fichiers », une fois le mot de passe donné (disque interne) : cette règle le remplace, le temps de l'essai
REGLE = "/etc/polkit-1/rules.d/00-essai.rules"
vm.run("echo 'polkit.addRule(function(a, s) { if (a.id == \"org.freedesktop.udisks2.filesystem-mount-system\") return polkit.Result.YES; });' "
       f"| sudo tee {REGLE}; sudo chmod 644 {REGLE}; sleep 3")
ok &= vm.check("fichiers de Windows lisibles, mais protégés tant qu'il est arrêté par le « démarrage rapide »",
               "udisksctl mount --no-user-interaction -b /dev/vda3; P=$(findmnt -no TARGET /dev/vda3); findmnt -no FSTYPE,OPTIONS /dev/vda3; cat \"$P/temoin.txt\"; "
               "! touch \"$P/ecrit\" && echo protege; udisksctl unmount --no-user-interaction -b /dev/vda3", r"fuseblk\s+ro[\s\S]*mes documents Windows[\s\S]*protege")
vm.run(f"sudo rm {REGLE}")
ok &= vm.check("horloge en heure locale, comme Windows", "grep HARDWARECLOCK /etc/rc.conf", r"localtime")
ok &= vm.check("l'horloge du PC reste à l'heure de Windows, une fois sur Internet", *HORLOGE)
ok &= vm.check("Windows dans le menu de démarrage", "sudo grep -i \"menuentry.*windows\" /boot/grub/grub.cfg", r"(?i)windows")
ok &= vm.internet()
# noyau signé dans la partition de démarrage de Windows (100 Mo) ; refait, comme à chaque mise à jour du noyau
SIGNE = "sudo sbverify --cert /var/lib/sbctl/keys/db/db.pem /boot/efi/EFI/Plume/plume.efi && sudo ls -s --block-size=M /boot/efi/EFI/Plume && df -h /boot/efi | tail -1"
ok &= vm.check("Secure Boot : noyau signé, dans la partition de démarrage de Windows", f"sudo plume-secureboot preparer && {SIGNE}", r"Signature verification OK", 900)
ok &= vm.check("Secure Boot : refait à chaque mise à jour du noyau, sans remplir cette partition",
               f"sudo /etc/kernel.d/post-install/90-plume-secureboot linux $(uname -r) && {SIGNE} && ! sudo ls /boot/efi/EFI/Plume/plume.nouveau 2>/dev/null", r"Signature verification OK", 600)
vm.run("sudo efibootmgr -n $(sudo efibootmgr | sed -n 's/^Boot\\([0-9A-F]*\\)[* ]* Plume\\t.*/\\1/p' | head -1); sudo efibootmgr")
# choisir Windows au prochain démarrage
vm.run("sudo grub-reboot \"$(sudo sed -n \"s/^menuentry '\\([^']*[Ww]indows[^']*\\)'.*/\\1/p\" /boot/grub/grub.cfg | head -1)\"; sudo grub-editenv list")
vm.fin("reboot")

step("Phase 3 : démarrage de Windows depuis le menu de Plume")
vm = VM(f"-no-reboot {LECTEUR} -nic none")
vm.expect("FAUX-WINDOWS-DEMARRE", 180, "Windows depuis le menu")
step("OK : Windows démarre depuis le menu de Plume")
vm.p.terminate(force=True)

step("Phase 4 : démarrage par le noyau signé")
vm = VM(f"-no-reboot {LECTEUR} -nic none")
vm.phrase()
vm.login("Test.Plume", PW)
vm.sudo_durable()
ok &= vm.check("Plume démarre sur son noyau signé (sans passer par GRUB)", f"echo {PW} | sudo -S efibootmgr; ! grep -q BOOT_IMAGE /proc/cmdline && echo noyau-signe", r"noyau-signe")
vm.fin()
ok &= windows_intact("à la fin")

step("Phase 5 : Secure Boot activé")
vm = VM(f"-no-reboot {LECTEUR} -nic none")
vm.phrase()
vm.login("Test.Plume", PW)
vm.sudo_durable()
# le vrai Windows est signé par Microsoft ; le faux, par la clé de Plume
CLE = "/var/lib/sbctl/keys/db/db"
ok &= vm.check("(faux Windows signé)", f"F=/boot/efi/EFI/Microsoft/Boot/bootmgfw.efi; sudo sbsign --key {CLE}.key --cert {CLE}.pem --output /tmp/w.efi $F && sudo cp /tmp/w.efi $F && echo signe", r"signe")
ok &= vm.check("clés inscrites dans le micrologiciel, sans Internet", "sudo plume-secureboot activer", r"Enrolled keys[\s\S]*Windows est dans le menu", 900)
vm.fin("reboot")
ACTIF = ("plume-secureboot; ! grep -q BOOT_IMAGE /proc/cmdline && sudo dmesg | grep -i 'secure boot enabled'", r"Secure Boot : ACTIF[\s\S]*nabled")
for essai in ("Plume démarre avec Secure Boot actif", "GRUB, non signé, est refusé : c'est le noyau signé qui démarre"):
    vm = VM(f"-no-reboot {LECTEUR} -nic none")
    vm.phrase()
    vm.login("Test.Plume", PW)
    vm.sudo_durable()
    ok &= vm.check(essai, *ACTIF)
    if essai.startswith("Plume"):
        vm.run("sudo efibootmgr -n $(sudo efibootmgr | sed -n 's/^Boot\\([0-9A-F]*\\)[* ]* Plume\\t.*/\\1/p' | head -1)")
        vm.fin("reboot")
ok &= vm.check("Plume et Windows dans le menu signé", "sudo bootctl list --no-pager | grep -E ' id:'", r"(?s)(?=.*plume\.conf)(?=.*auto-windows)")
ok &= vm.check("(Windows choisi)", "sudo bootctl set-oneshot auto-windows && echo choisi", r"choisi")
vm.fin("reboot")
vm = VM(f"-no-reboot {LECTEUR} -nic none")
vm.expect("FAUX-WINDOWS-DEMARRE", 180, "Windows depuis le menu signé")
step("OK : Windows démarre depuis le menu signé, Secure Boot actif")
vm.p.terminate(force=True)
step("SUCCES : tous les tests sont passés" if ok else "ECHEC : au moins un test a échoué")
sys.exit(0 if ok else 1)
