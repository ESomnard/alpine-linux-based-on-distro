# Paramètres : fenêtre, recherche, et chaque réglage ouvre une commande que Plume livre vraiment
cat > /tmp/commandes.py <<'P'
import re, sys
lire = lambda f: open("/src/" + f).read()
table = lire("void/parametres/main.c").split("static const struct entry E[] = {")[1].split("\n};")[0]
depot = lire("void/depot-inside.sh")
connues = set(re.findall(r"^paquet (plume-[\w-]+)", depot, re.M)) | set(re.search(r"^for f in (plume-maj .*); do$", depot, re.M)[1].split())
connues |= {x for l in lire("void/paquets.list").splitlines() for x in l.split("#")[0].split()}
n = 0
for e in re.findall(r'\{\s*((?:"(?:[^"\\]|\\.)*",?\s*){6})\}', table):
    nom, icone, cmd = [re.findall(r'"((?:[^"\\]|\\.)*)"', e)[i] for i in (1, 3, 4)]
    mots = [m for m in re.sub(r"^(\w+=\S* )*(exec )?", "", cmd).split()]
    for m in {mots[0], *re.findall(r"plume-[a-z]+(?:-[a-z]+)*", cmd)}:
        if m not in connues:
            print(f"{nom} : commande inconnue : {m}")
    try:
        open(f"/src/void/icones/{icone}.svg")
    except OSError:
        print(f"{nom} : pas d'icône {icone}")
    n += 1
print(n, "réglages")
P
R=$(python3 -I /tmp/commandes.py); echo "$R" | grep -qx "[2-9][0-9] réglages" && [ "$(echo "$R" | wc -l)" = 1 ] && ok "Paramètres : $R, commandes et icônes livrées" || ko "Paramètres : $R"
PASTILLES="34 54 74 32"; pastilles plume-parametres plume-parametres
printf '#!/bin/sh\necho "$*" > /tmp/imprimantes\n' > /usr/local/bin/system-config-printer; chmod 755 /usr/local/bin/system-config-printer
run "plume-parametres >> /tmp/plume-parametres.log 2>&1 &"; att 10 a_fenetre plume-parametres || ko "Paramètres ne s'ouvre pas"; sleep 1
run "wtype -s 500 impression"; photo recherche
run "wtype -s 500 -k Return"; att 5 test -f /tmp/imprimantes && ok "recherche « impression », Entrée : les imprimantes" || ko "les imprimantes ne s'ouvrent pas"
