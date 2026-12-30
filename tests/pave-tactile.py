"""Pavé tactile simulé (uinput), lancé en administrateur dans la VM par vm-test-void.py : trois doigts qui glissent.
   pave-tactile.py haut | bas | gauche | droite"""
import fcntl, os, struct, sys, time
SYN, TOUCHE, POSITION = 0, 1, 3
TOUCHER, TROIS_DOIGTS = 0x14A, 0x14E
X, Y, DOIGT, DOIGT_X, DOIGT_Y, NUMERO = 0, 1, 0x2F, 0x35, 0x36, 0x39
f = os.open("/dev/uinput", os.O_WRONLY)
for t in (SYN, TOUCHE, POSITION):
    fcntl.ioctl(f, 0x40045564, t)                     # UI_SET_EVBIT
for t in (0x110, 0x145, TOUCHER, 0x14D, TROIS_DOIGTS, 0x14F):
    fcntl.ioctl(f, 0x40045565, t)                     # UI_SET_KEYBIT : clic, un à quatre doigts
for t in (0, 2):
    fcntl.ioctl(f, 0x4004556E, t)                     # UI_SET_PROPBIT : pavé, cliquable
for code, maxi, par_mm in ((X, 4000, 40), (Y, 2400, 40), (DOIGT, 4, 0), (DOIGT_X, 4000, 40), (DOIGT_Y, 2400, 40), (NUMERO, 65535, 0)):
    fcntl.ioctl(f, 0x40045567, code)                  # UI_SET_ABSBIT, puis UI_ABS_SETUP : 100 mm sur 60
    fcntl.ioctl(f, 0x401C5504, struct.pack("Hxx6i", code, 0, 0, maxi, 0, 0, par_mm))
fcntl.ioctl(f, 0x405C5503, struct.pack("4H80sI", 3, 1, 1, 1, b"pave d'essai", 0))   # UI_DEV_SETUP
fcntl.ioctl(f, 0x5501)                                # UI_DEV_CREATE
time.sleep(2)                                         # sway découvre ce pavé


def envoyer(*evenements):
    os.write(f, b"".join(struct.pack("llHHi", 0, 0, *e) for e in (*evenements, (SYN, 0, 0))))


dx, dy = {"haut": (0, -1), "bas": (0, 1), "gauche": (-1, 0), "droite": (1, 0)}[sys.argv[1]]
for pas in range(0, 1000, 40):                        # 25 mm en un quart de seconde
    e = []
    for i in range(3):
        x, y = 1400 + 600 * i + dx * pas, 1200 + dy * pas
        e += [(POSITION, DOIGT, i)] + ([(POSITION, NUMERO, i + 1)] if pas == 0 else []) + [(POSITION, DOIGT_X, x), (POSITION, DOIGT_Y, y)]
        if i == 0:
            seul = [(POSITION, X, x), (POSITION, Y, y)]
    envoyer(*e, *([(TOUCHE, TOUCHER, 1), (TOUCHE, TROIS_DOIGTS, 1)] if pas == 0 else []), *seul)
    time.sleep(0.01)
envoyer(*[x for i in range(3) for x in ((POSITION, DOIGT, i), (POSITION, NUMERO, -1))], (TOUCHE, TOUCHER, 0), (TOUCHE, TROIS_DOIGTS, 0))
time.sleep(1)
