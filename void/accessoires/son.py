"""Plume — génère la sonnerie des alarmes (deux notes douces). python3 son.py alarme.wav"""
import math
import struct
import sys
import wave

HZ = 44100
notes = [(880.0, 0.0), (1174.7, 0.18), (880.0, 0.36), (1174.7, 0.54)]
n = int(HZ * 1.4)
s = [0.0] * n
for f, debut in notes:
    for i in range(int(debut * HZ), n):
        t = i / HZ - debut
        s[i] += math.exp(-6 * t) * min(1, t * 200) * (math.sin(2 * math.pi * f * t) + 0.3 * math.sin(4 * math.pi * f * t))
m = max(abs(x) for x in s)
with wave.open(sys.argv[1], "wb") as w:
    w.setnchannels(1)
    w.setsampwidth(2)
    w.setframerate(HZ)
    w.writeframes(b"".join(struct.pack("<h", int(x / m * 22000)) for x in s))
