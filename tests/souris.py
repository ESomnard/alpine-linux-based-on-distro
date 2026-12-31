"""Souris simulée (uinput), lancée en administrateur dans la VM par vm-test-void.py : elle glisse, bouton gauche tenu.
   souris.py DX DY"""
import fcntl, os, struct, sys, time
SYN, TOUCHE, DEPLACEMENT, GAUCHE = 0, 1, 2, 0x110
f = os.open("/dev/uinput", os.O_WRONLY)
for t in (SYN, TOUCHE, DEPLACEMENT):
    fcntl.ioctl(f, 0x40045564, t)                     # UI_SET_EVBIT
for t in (GAUCHE, GAUCHE + 1):
    fcntl.ioctl(f, 0x40045565, t)                     # UI_SET_KEYBIT : les deux boutons
for t in (0, 1, 8):
    fcntl.ioctl(f, 0x40045566, t)                     # UI_SET_RELBIT : X, Y, molette
fcntl.ioctl(f, 0x405C5503, struct.pack("4H80sI", 3, 1, 2, 1, b"souris d'essai", 0))   # UI_DEV_SETUP
fcntl.ioctl(f, 0x5501)                                # UI_DEV_CREATE
time.sleep(6)                                         # sway la découvre ; plume-aimant regarde toutes les 5 secondes


def envoyer(*evenements):
    os.write(f, b"".join(struct.pack("llHHi", 0, 0, *e) for e in (*evenements, (SYN, 0, 0))))


dx, dy = int(sys.argv[1]), int(sys.argv[2])
envoyer((TOUCHE, GAUCHE, 1))
time.sleep(0.2)
for i in range(50):                                   # une seconde
    pas = [(DEPLACEMENT, axe, d * (i + 1) // 50 - d * i // 50) for axe, d in ((0, dx), (1, dy))]
    envoyer(*(e for e in pas if e[2]))
    time.sleep(0.02)
time.sleep(0.3)
envoyer((TOUCHE, GAUCHE, 0))
time.sleep(1)
