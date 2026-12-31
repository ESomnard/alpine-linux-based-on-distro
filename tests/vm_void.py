"""Socle des tests de Plume Void en VM : QEMU piloté par la console série et le moniteur."""
import base64
import os
import re
import shutil
import socket
import sys
import time

import pexpect

ISO = sys.argv[1]
PW = "plume-test-123"
CHIFFRE = os.environ.get("PLUME_TEST_CHIFFRE") == "1"
PHRASE = "phrase-test-456"
KVM = os.access("/dev/kvm", os.W_OK)
MONITEUR = "/tmp/moniteur.sock"
MEMOIRE = os.environ.get("PLUME_TEST_RAM") or "3072"   # Mo ; 2048 si le PC est chargé
QEMU = (f"qemu-system-x86_64 -accel {'kvm' if KVM else 'tcg,thread=multi'} -cpu max -m {MEMOIRE} -smp 4 -nographic "
        f"-monitor unix:{MONITEUR},server,nowait")
# Secure Boot : depuis edk2 202611, Alpine le met dans un micrologiciel à part, qui demande « smm=on »
SB = ".secboot" if os.path.exists("/usr/share/OVMF/OVMF_CODE.secboot.fd") else ""
UEFI = (f"-machine q35{',smm=on -global driver=cfi.pflash01,property=secure,value=on' if SB else ''} "
        f"-drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE{SB}.fd -drive if=pflash,format=raw,file=/tmp/vars.fd")
# PLUME_TEST_DEPOT=1 : scripts du dépôt (/tmp/depot.img) à la place de ceux de l'ISO, pour corriger sans la refaire
DEPOT = os.environ.get("PLUME_TEST_DEPOT") == "1"
RESULTATS = os.environ.get("PLUME_TEST_DOSSIER", "/o/test-void")
# elogind et polkit ne sont pas des services : D-Bus les lance (void/rootfs/etc/runit/core-services/90-plume-sessions.sh)
ELOGIND = ("echo \"instances:$(pgrep -xc elogind-daemon) dossiers:$(mountpoint -q /run/user && mountpoint -q /run/systemd && echo prets) "
           "service:$([ -e /var/service/elogind ] || [ -e /var/service/polkitd ] && echo actif || echo aucun)\"")
# un service qui échoue est relancé chaque seconde par runit : son numéro change, ou manque
BOUCLES = ("P() { for s in /var/service/*; do [ -e $s/down ] || echo \"${s##*/} $(sudo cat $s/supervise/pid)\"; done; }; "
           "for i in 1 2 3 4 5 6; do P > /tmp/s1; sleep 5; P > /tmp/s2; awk 'NF < 2 { exit 1 }' /tmp/s2 && diff /tmp/s1 /tmp/s2 && echo services-stables && break; done; awk 'NF < 2' /tmp/s2")
# vraie connexion, comme à l'écran : greetd, PAM, elogind, polkit, trousseau
CONNEXION = r"""
import glob, json, os, socket, struct, subprocess, sys, time
s = socket.socket(socket.AF_UNIX); s.connect(glob.glob("/run/greetd*.sock")[0])
def dire(m):
    b = json.dumps(m).encode(); s.sendall(struct.pack("=I", len(b)) + b)
    n = struct.unpack("=I", s.recv(4))[0]; r = json.loads(s.recv(n)); print(r, flush=True); return r
r = dire({"type": "create_session", "username": sys.argv[1]})
while r["type"] == "auth_message":
    r = dire({"type": "post_auth_message_response", "response": sys.argv[2] if r["auth_message_type"] == "secret" else None})
if r["type"] != "success":
    dire({"type": "cancel_session"}); sys.exit(1)   # comme l'écran de connexion : greetd garderait la demande
dire({"type": "start_session", "cmd": ["env", "PLUME_SESSION=1", "XDG_SESSION_TYPE=wayland", "WLR_RENDERER=pixman", "dbus-run-session", "sway"], "env": []})
subprocess.run(["pkill", "-x", "cage"])   # greetd ouvre la session quand l'écran de connexion se ferme
"""
log = open(f"{RESULTATS}/vm.log", "w", encoding="utf-8", errors="replace", buffering=1)
counter = 0


def uefi_neuf():
    """mémoire UEFI vierge (les entrées de démarrage y sont gardées d'une VM à l'autre)"""
    shutil.copyfile(f"/usr/share/OVMF/OVMF_VARS{SB}.fd", "/tmp/vars.fd")


def live(args):
    """l'ISO, avec la console série (noyau et initrd extraits par le .sh)"""
    cfg = open("/tmp/isoboot/isolinux/isolinux.cfg").read()
    kargs = re.sub(r"\s+", " ", re.search(r"APPEND initrd=\S+\s+(.*)", cfg).group(1)).strip()
    vm = VM(f"-no-reboot -cdrom {ISO} -kernel /tmp/isoboot/vmlinuz -initrd /tmp/isoboot/initrd "
            f"-append '{kargs} console=ttyS0,115200' -nic user,model=virtio-net-pci {args}"
            + (" -drive file=/tmp/depot.img,format=raw,if=virtio,readonly=on" if DEPOT else ""))
    vm.login("root", "voidlinux")
    if DEPOT:
        vm.run("mkdir -p /tmp/depot && mount -o ro LABEL=DEPOT /tmp/depot && cp /tmp/depot/plume/*.sh /etc/plume/ && cp -r /tmp/depot/udisks2 /etc/; "
               "install -Dm755 /tmp/depot/xbps-patient /usr/lib/plume/xbps-patient; mkdir -p /etc/runit/shutdown.d; install -m644 /tmp/depot/shutdown.d/* /etc/runit/shutdown.d/; "
               "for f in /tmp/depot/plume/conf/plume-*; do [ -e /usr/bin/${f##*/} ] && install -m755 $f /usr/bin/; done; umount /tmp/depot")
        step("Scripts du dépôt à la place de ceux de l'ISO")
    return vm


def step(msg):
    print(f"\n### {msg}", flush=True)
    log.write(f"\n### {msg}\n")


def die(msg):
    step(f"ECHEC : {msg}")
    sys.exit(1)


class VM:
    def __init__(self, args):
        self.p = pexpect.spawn(f"{QEMU} {args}", encoding="utf-8", codec_errors="replace", timeout=300)
        self.p.logfile_read = log

    def expect(self, pats, timeout, what):
        try:
            return self.p.expect(pats, timeout=timeout)
        except pexpect.TIMEOUT:
            die(f"délai dépassé ({what})")
        except pexpect.EOF:
            die(f"la VM s'est arrêtée ({what})")

    def run(self, cmd, timeout=300):
        """Lance une commande ; renvoie (code de sortie, sortie)."""
        global counter
        counter += 1
        self.p.send(f'{cmd} ; echo "@@F""IN-{counter}-$?@@"\r')
        self.expect(rf"@@FIN-{counter}-(\d+)@@", timeout, cmd[:60])
        code = int(self.p.match.group(1))
        out = re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", self.p.before)  # sans les couleurs
        return code, out

    def reseau(self):
        """attend qu'Internet réponde : la connexion du PC qui teste peut couper (8 minutes au plus)"""
        self.run("for i in $(seq 50); do wget -q -T 5 -t 1 -O /dev/null http://repo-default.voidlinux.org/ && break; sleep 5; done", 700)

    def check(self, what, cmd, pattern=None, timeout=300, internet=False):
        """internet : la commande en a besoin ; trois essais au plus, chacun quand la connexion répond"""
        for _ in range(3 if internet else 1):
            if internet:
                self.reseau()
            code, out = self.run(cmd, timeout)
            ok = code == 0 and (pattern is None or re.search(pattern, out) is not None)
            if ok:
                break
        step(f"{'OK' if ok else 'ECHEC'} : {what}")
        return ok

    @staticmethod
    def moniteur(cmd):
        """une commande au moniteur de QEMU (touches du clavier, photo de l'écran)"""
        with socket.socket(socket.AF_UNIX) as c:
            c.connect(MONITEUR)
            time.sleep(0.1)
            c.sendall(cmd.encode() + b"\n")
            time.sleep(0.15)
            return c.recv(65536).decode(errors="replace")

    def session(self):
        """ouvre la session graphique par greetd, et la relie à cette console (swaymsg, wtype, grim…)"""
        self.fichier("/tmp/connexion.py", CONNEXION)
        ok = self.check("connexion par greetd (mot de passe, PAM)", f"echo {PW} | sudo -S python3 -I /tmp/connexion.py $(id -un) {PW}; "
                        "for i in $(seq 60); do pgrep -u $(id -u) -x sway >/dev/null && break; sleep 1; done; sleep 12; "
                        "pgrep -u $(id -u) -x sway >/dev/null && echo session-ouverte", r"session-ouverte", 180)
        # par sudo : sway a une capacité (cap_sys_nice), même son utilisateur ne peut pas lire son environnement
        self.run(f"export $(echo {PW} | sudo -S cat /proc/$(pgrep -u $(id -u) -x sway | head -1)/environ | tr '\\0' '\\n' | grep -E '^(DBUS_SESSION_BUS_ADDRESS|XDG_RUNTIME_DIR|XDG_SESSION_ID)='); "
                 "export SWAYSOCK=$(ls $XDG_RUNTIME_DIR/sway-ipc.*.sock | head -1) WAYLAND_DISPLAY=$(ls $XDG_RUNTIME_DIR | grep -m1 '^wayland-[0-9]*$')")
        return ok

    def fichier(self, chemin, texte):
        self.run(f"echo {base64.b64encode(texte.encode()).decode()} | base64 -d > {chemin}")

    def taper(self, texte):
        """au clavier de la VM (disposition française) : pas un clavier virtuel, de vraies touches"""
        fr = {"a": "q", "q": "a", "z": "w", "w": "z", "m": "semicolon", "-": "6", "\n": "ret", " ": "spc",
              **{str(i): f"shift-{i}" for i in range(10)}}
        for c in texte:
            self.moniteur("sendkey " + fr.get(c, c))

    def login(self, user, pw):
        self.expect(r"login: ?$", 1800, "invite de connexion")
        self.p.send(f"{user}\r")
        self.expect("assword:", 120, "mot de passe")
        self.p.send(f"{pw}\r")
        self.expect([r"\$ ?$", r"# ?$"], 180, "invite du shell")
        self.run("export PS1='$ ' TERM=dumb; stty -echo cols 200", 60)

    def sudo_durable(self):
        """sudo ne redemande pas le mot de passe pendant les longues étapes (veille, noyau à refaire)"""
        self.run(f"echo {PW} | sudo -S sh -c 'echo Defaults timestamp_timeout=-1 > /etc/sudoers.d/zz-essai; chmod 440 /etc/sudoers.d/zz-essai'; sudo -v")

    def internet(self):
        """juste après le démarrage, le réseau met quelques secondes à arriver"""
        return self.check("Internet dans la VM", "for i in $(seq 40); do getent hosts repo-default.voidlinux.org && break; sleep 1; done", r"voidlinux", 90)

    def phrase(self):
        """disque chiffré : la phrase secrète, au démarrage"""
        if CHIFFRE:
            self.expect(r"[Pp]assword|[Pp]assphrase", 900, "demande de la phrase secrète")
            self.p.send(f"{PHRASE}\r")
            step("Phrase secrète acceptée")

    def fin(self, cmd="poweroff"):
        """éteint (ou redémarre, avec -no-reboot) et attend la fin de QEMU"""
        self.p.send(f"echo {PW} | sudo -S {cmd}\r")
        try:
            self.p.expect(pexpect.EOF, timeout=300)
        except pexpect.TIMEOUT:
            self.p.terminate(force=True)
