"""Dernière valeur (rouge, vert, bleu) de la courbe de couleurs envoyée à un écran : lancé dans la VM par vm-test-void.py,
avec la carte (/dev/dri/cardN). « 65535 50112 32558 » : écran chaud (lumière du soir) ; « aucune courbe » : couleurs normales."""
import ctypes, os, struct, sys
d = ctypes.CDLL("libdrm.so.2")
u32, u64, p = ctypes.c_uint32, ctypes.c_uint64, ctypes.POINTER
def forme(*champs):
    return type("F", (ctypes.Structure,), {"_fields_": [(f"c{i}", t) for i, t in enumerate(champs)]})
for nom, t in (("Resources", forme(ctypes.c_int, p(u32), ctypes.c_int, p(u32))), ("Property", forme(u32, u32, ctypes.c_char * 32)),
               ("PropertyBlob", forme(u32, u32, ctypes.c_void_p))):
    getattr(d, "drmModeGet" + nom).restype = p(t)
d.drmModeObjectGetProperties.restype = p(forme(u32, p(u32), p(u64)))
f = os.open(sys.argv[1], os.O_RDWR)
r = d.drmModeGetResources(f)[0]
for c in r.c3[:r.c2]:
    o = d.drmModeObjectGetProperties(f, u32(c), u32(0xCCCCCCCC))[0]
    for i in range(o.c0):
        if d.drmModeGetProperty(f, u32(o.c1[i]))[0].c2 == b"GAMMA_LUT":
            b = o.c2[i] and d.drmModeGetPropertyBlob(f, u32(o.c2[i]))[0]
            print(*struct.unpack("HHHH", ctypes.string_at(b.c2 + b.c1 - 8, 8))[:3]) if b else print("aucune courbe")
