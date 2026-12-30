"""Plume — liste des émojis avec leurs noms français (Unicode CLDR) : python3 emojis.py emojis.txt
Paquets Void : cldr-emoji-annotation (noms), unicode-emoji (ordre)."""
import re
import sys
import xml.etree.ElementTree as ET

CLDR = "/usr/share/unicode/cldr/common/"
noms, mots = {}, {}
for d in ("annotationsDerived", "annotations"):
    for a in ET.parse(f"{CLDR}{d}/fr.xml").iter("annotation"):
        c = a.get("cp").replace("\ufe0f", "")
        (noms if a.get("type") == "tts" else mots)[c] = a.text.strip()
ordre = []
with open("/usr/share/unicode/emoji/emoji-test.txt", encoding="utf-8") as f:
    for ligne in f:
        m = re.match(r"([0-9A-F ]+?)\s*; fully-qualified", ligne)
        if m:
            e = "".join(chr(int(x, 16)) for x in m[1].split())
            if not re.search("[\U0001f3fb-\U0001f3ff]", e):   # sans les variantes de couleur de peau
                ordre.append(e)
with open(sys.argv[1], "w", encoding="utf-8") as f:
    n = 0
    for e in ordre:
        c = e.replace("\ufe0f", "")
        if c in noms:
            plus = [m for m in mots.get(c, "").split(" | ") if m and m not in noms[c]]
            f.write(f"{e} {noms[c]}" + (f"  ({', '.join(plus)})" if plus else "") + "\n")
            n += 1
if n < 1000:
    sys.exit(f"emojis.py : seulement {n} émojis trouvés")
print(n, "émojis")
