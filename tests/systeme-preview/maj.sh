# installer et mettre à jour quand la connexion coupe, quand la fenêtre est fermée au milieu, quand xbps est trop vieux :
# un dépôt signé, servi sur place par un serveur lent que l'on fige ou que l'on arrête
P=/usr/lib/plume/xbps-patient D=/tmp/depot
install -m755 /src/void/rootfs/etc/plume/conf/plume-maj /usr/bin/plume-maj
cat > /tmp/serveur.py <<'S'
import http.server, os, threading, time
V = threading.Lock(); ensemble = 0
class H(http.server.SimpleHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(s, *a): pass
    def do_GET(s):
        f = "/tmp/depot" + s.path
        if not os.path.isfile(f): return s.send_error(404)
        t = os.path.getsize(f); r = s.headers.get("Range"); n = int(r.split("=")[1].split("-")[0]) if r else 0
        if n >= t: n = 0; r = None
        s.send_response(206 if r else 200)
        if r: s.send_header("Content-Range", f"bytes {n}-{t - 1}/{t}")
        s.send_header("Content-Length", str(t - n)); s.send_header("Last-Modified", s.date_time_string(os.path.getmtime(f))); s.end_headers()
        def compter(de):
            global ensemble
            with V: ensemble += de if f.endswith(".xbps") else 0; open("/tmp/ensemble", "a").write(f"{ensemble}\n")
        compter(1)
        try:
            with open(f, "rb") as h:
                h.seek(n)
                while b := h.read(65536): s.wfile.write(b); time.sleep(float(open("/tmp/lenteur").read()))
        finally: compter(-1)
http.server.ThreadingHTTPServer(("127.0.0.1", 8000), H).serve_forever()
S
serveur() { python3 -I /tmp/serveur.py > /tmp/serveur.txt 2>&1 & SRV=$!; sleep 1; }
lenteur() { echo "$1" > /tmp/lenteur; }
openssl genrsa -out /tmp/cle.pem 2048 2>/dev/null
paquet() { # paquet NOM-VERSION [Mo] : son installation dure 4 s, puis laisse une trace
	mkdir -p /tmp/f/usr/share/essai $D; rm -rf /tmp/f/usr/share/essai/*
	dd if=/dev/urandom of=/tmp/f/usr/share/essai/${1%-*} bs=1M count="${2:-0}" 2>/dev/null; echo "$1" >> /tmp/f/usr/share/essai/${1%-*}
	printf '#!/bin/sh -e\n[ "$1" = post ] || exit 0\necho configuration\nsleep %s\necho "%s" >> /tmp/finis\necho termine\n' "${LENT:-0}" "$1" > /tmp/f/INSTALL; chmod 755 /tmp/f/INSTALL
	(cd $D && xbps-create -q -A noarch -n "$1" -s essai /tmp/f)
}
depot() { (cd $D && xbps-rindex -a ./*.xbps && xbps-rindex --privkey /tmp/cle.pem --sign --signedby Essai . && xbps-rindex --privkey /tmp/cle.pem --sign-pkg ./*.xbps) > /dev/null 2>&1; }
ici() { xbps-query -p pkgver "$1" 2>/dev/null || true; }
fini() { grep -qx "$1" /tmp/finis; }
export PLUME_SILENCE=4 TERM=dumb
mkdir -p /etc/xbps.d; for f in /usr/share/xbps.d/*repository*.conf; do ln -sf /dev/null /etc/xbps.d/"$(basename "$f")"; done
echo repository=http://127.0.0.1:8000 > /etc/xbps.d/90-essai.conf
paquet petit-1.0_1; paquet gros-1.0_1 3; LENT=4 paquet lent-1.0_1; depot; lenteur 0; serveur
c=0; $P -S < /dev/null > /tmp/r 2>&1 || c=$?; [ $c != 0 ] && ! $P -y petit < /dev/null >> /tmp/r 2>&1 && [ -z "$(ici petit)" ] && ok "dépôt à la clé inconnue : refusé (code $c), rien d'installé" || ko "clé inconnue acceptée"
yes | xbps-install -S > /dev/null 2>&1

# --- la connexion coupe
$P -Sy petit > /tmp/r 2>&1 && [ "$(ici petit)" = petit-1.0_1 ] && ok "installation simple" || { ko "installation simple"; cat /tmp/r; }
lenteur 0.15; $P -Sy gros > /tmp/r 2>&1 & p=$!
att 10 sh -c 'ls -l /var/cache/xbps/gros-1.0_1.noarch.xbps.part'; sleep 1.5; kill -STOP $SRV; sleep 9; kill -CONT $SRV
wait $p && grep -q "nouvel essai (1)" /tmp/r && [ "$(ici gros)" = gros-1.0_1 ] && ok "serveur muet en plein téléchargement : relancé, puis installé" || { ko "serveur muet"; cat /tmp/r; }
lot=""; for i in 1 2 3 4 5 6 7; do paquet lot$i-1.0_1 1; lot="$lot lot$i"; done; depot; lenteur 0.1; : > /tmp/ensemble
$P -Sy $lot > /tmp/r 2>&1 & p=$!
att 10 sh -c 'ls -l /var/cache/xbps/lot*.part'; sleep 1.2; max=$(sort -n /tmp/ensemble | tail -1); kill -STOP $SRV; sleep 8; kill -CONT $SRV; lenteur 0.02
wait $p && [ "$max" = 5 ] && grep -q "nouvel essai (1)" /tmp/r && [ "$(xbps-query -l | grep -c "^ii lot")" = 7 ] && ok "sept paquets : cinq à la fois, coupure comprise" ||
	{ ko "plusieurs à la fois ($max)"; cat /tmp/r; }
grep -q "^Téléchargement : [1-6] Mo sur 7 ([0-9]* %)$" /tmp/r && ok "avancement : $(grep "^Téléchargement" /tmp/r | tail -1)" || { ko "avancement"; cat /tmp/r; }
xbps-remove -y $lot > /dev/null 2>&1
kill $SRV; t=$(date +%s); PLUME_ESSAIS=2 $P -S > /tmp/r 2>&1 && c=0 || c=$?
[ $c = 1 ] && grep -q "Dépôt injoignable : http://127.0.0.1:8000" /tmp/r && tail -1 /tmp/r | grep -q "^Connexion internet absente" && ok "sans connexion : dit clairement, en $(($(date +%s) - t)) s" || { ko "sans connexion (code $c)"; cat /tmp/r; }
PLUME_ESSAIS=2 plume-maj -y > /tmp/r 2>&1 || true; ! grep -q "Tout est à jour" /tmp/r && grep -q "n'a pas pu être relue en entier" /tmp/r && ok "plume-maj sans connexion : pas de faux « Tout est à jour »" || { ko "plume-maj sans connexion"; cat /tmp/r; }
lenteur 0; serveur; plume-maj -y > /tmp/r 2>&1 || true; grep -q "Tout est à jour" /tmp/r && ok "plume-maj, connexion revenue : tout est à jour" || { ko "plume-maj avec connexion"; cat /tmp/r; }
echo repository=http://127.0.0.1:8001 > /etc/xbps.d/91-mort.conf; $P -S > /tmp/r 2>&1 && c=0 || c=$?
[ $c = 3 ] && grep -q "injoignable : http://127.0.0.1:8001" /tmp/r && ! grep -q "nouvel essai" /tmp/r && ok "un dépôt mort sur deux : signalé, sans attendre" || { ko "un dépôt sur deux (code $c)"; cat /tmp/r; }
rm /etc/xbps.d/91-mort.conf
c=0; $P -y inconnu > /tmp/r 2>&1 || c=$?; [ $c = 2 ] && grep -q "not found in repository pool" /tmp/r && ok "paquet inconnu : message et code de xbps" || { ko "paquet inconnu"; cat /tmp/r; }
# un téléchargement abîmé est repris une fois
rm -f /var/cache/xbps/lent*; xbps-remove -y petit > /dev/null 2>&1; head -c 700 /dev/urandom > /var/cache/xbps/petit-1.0_1.noarch.xbps
$P -y petit > /tmp/r 2>&1 && [ "$(ici petit)" = petit-1.0_1 ] && ok "paquet abîmé dans la réserve : redemandé" || { ko "paquet abîmé"; cat /tmp/r; }

# --- la fenêtre est fermée au milieu : sortie coupée (Logithèque), puis terminal fermé (Mises à jour), avec sudo
rm -f /tmp/finis; $P -y lent 2>&1 | grep -m1 -q "^configuration"; fini lent-1.0_1 && [ "$(xbps-query -p state lent)" = installed ] &&
	ok "sortie coupée au milieu : l'installation va au bout" || { ko "sortie coupée : $(xbps-query -p state lent)"; tail -5 /var/log/plume-paquets.log; }
grep -q "^termine" /var/log/plume-paquets.log && ok "journal des installations" || ko "journal des installations"
LENT=4 paquet lent-2.0_1; paquet petit-2.0_1; depot; rm -f /tmp/finis
echo 'esomnard ALL=(ALL:ALL) NOPASSWD: ALL' > /etc/sudoers.d/zz-essai; chmod 440 /etc/sudoers.d/zz-essai
cat > /tmp/fenetre.py <<'S'
import os, pty, signal, sys, time
pid, fd = pty.fork()
if pid == 0: os.execvp(sys.argv[1], sys.argv[1:])
vu = b""
while b"\nconfiguration" not in vu.replace(b"\r", b""): vu += os.read(fd, 4096)
sys.stdout.buffer.write(vu); time.sleep(0.5)
os.close(fd)   # la fenêtre du terminal est fermée
S
run "python3 -I /tmp/fenetre.py plume-maj -y" > /tmp/r 2>&1 || true; ! fini lent-2.0_1 && att 10 fini lent-2.0_1 && sleep 2 && [ "$(ici lent) $(xbps-query -p state lent) $(ici petit)" = "lent-2.0_1 installed petit-2.0_1" ] &&
	ok "« Mises à jour » fermée au milieu : tout est installé" || { ko "terminal fermé : $(ici lent) $(xbps-query -p state lent) $(ici petit)"; cat /tmp/r; tail -5 /var/log/plume-paquets.log; }

# le courant est coupé au milieu : fini tout seul au démarrage suivant (service plume-entretien)
LENT=3 paquet coupure-1.0_1; depot; xbps-install -Sy coupure > /tmp/r 2>&1 & att 10 grep -q "^configuration" /tmp/r; pkill -9 -x xbps-install; pkill -9 -f "sleep 3"; sleep 0.5
[ "$(xbps-query -p state coupure)" = unpacked ] && /src/void/rootfs/etc/plume/conf/plume-entretien --reprendre > /tmp/r 2>&1 && [ "$(xbps-query -p state coupure)" = installed ] && fini coupure-1.0_1 &&
	ok "courant coupé au milieu : fini au démarrage suivant" || { ko "installation coupée net : $(xbps-query -p state coupure)"; cat /tmp/r; }
[ -z "$(/src/void/rootfs/etc/plume/conf/plume-entretien --reprendre)" ] && ok "rien d'interrompu : ne fait rien" || ko "reprise pour rien"

# --- xbps trop vieux : il refuse tout ; il est mis à jour d'abord
rm -rf /tmp/x && mkdir /tmp/x && xbps-query -f xbps | sed 's/ -> .*//' | tar -cPf - -T - 2>/dev/null | tar -xf - -C /tmp/x --strip-components=0 2>/dev/null
(cd $D && xbps-create -q -A x86_64 -n xbps-99.0_1 -s "xbps d'essai" /tmp/x); paquet petit-3.0_1; paquet autre-1.0_1; depot
xbps-install -S > /dev/null 2>&1; c=0; xbps-install -y autre > /tmp/r 2>&1 || c=$?; [ $c = 16 ] && ok "xbps seul : refuse (code 16)" || { ko "xbps seul"; cat /tmp/r; }
$P -Sy autre > /tmp/r 2>&1 || true; [ "$(ici autre) $(ici xbps) $(ici petit)" = "autre-1.0_1 xbps-99.0_1 petit-2.0_1" ] && ok "xbps mis à jour d'abord, puis le paquet demandé, rien d'autre" || { ko "xbps trop vieux : $(ici autre) $(ici xbps) $(ici petit)"; cat /tmp/r; }
plume-maj -y > /tmp/r 2>&1 || true; [ "$(ici petit)" = petit-3.0_1 ] && grep -q "Mises à jour terminées" /tmp/r && ok "plume-maj : le reste" || { ko "plume-maj : le reste"; cat /tmp/r; }

# --- la Logithèque : fermée au milieu, elle se cache, finit, prévient et quitte
printf '#!/bin/sh\necho "$*" >> /tmp/notes.txt\n' > /usr/local/bin/notify-send; chmod 755 /usr/local/bin/notify-send; : > /tmp/notes.txt; chmod 666 /tmp/notes.txt
LENT=6 paquet lent-3.0_1; LENT=6 paquet autre-2.0_1; depot; xbps-remove -y lent > /dev/null 2>&1; rm -f /tmp/finis; : > /var/log/plume-paquets.log
en_cours() { grep -q "^configuration" /var/log/plume-paquets.log; }
parti() { ! pgrep -x plume-logithequ > /dev/null; }   # (nom coupé à 15 lettres par le noyau)
run "plume-logitheque lent > /tmp/logitheque.log 2>&1 &"; att 15 a_fenetre plume-logitheque; sleep 2; photo logitheque
clic 1183 147; sleep 1; photo mot-de-passe; run "wtype -s 300 motdepasse -k Return"
att 20 en_cours && ok "Logithèque : installation lancée" || { ko "Logithèque : rien ne s'installe"; cat /var/log/plume-paquets.log /tmp/logitheque.log; }
photo installation; clic 32 32
att 4 reduite plume-logitheque && ! fini lent-3.0_1 && ok "fermée au milieu : cachée, l'installation continue" || ko "Logithèque fermée au milieu"
att 4 grep -q "« Installation de lent » continue" /tmp/notes.txt && ok "elle le dit : $(tail -1 /tmp/notes.txt | cut -d' ' -f6-)" || { ko "pas prévenu"; cat /tmp/notes.txt; }
att 12 fini lent-3.0_1 && att 5 parti && sleep 0.5 && [ "$(xbps-query -p state lent)" = installed ] && grep -q "lent installé" /tmp/notes.txt && ok "à la fin : installé, annoncé, Logithèque quittée" ||
	{ ko "fin en arrière-plan : $(xbps-query -p state lent)"; cat /tmp/notes.txt; tail -4 /var/log/plume-paquets.log; }
# rouverte pendant l'installation : la même fenêtre revient, et reste
xbps-remove -y lent > /dev/null 2>&1; : > /var/log/plume-paquets.log; rm -f /tmp/finis
run "plume-logitheque lent > /tmp/logitheque.log 2>&1 &"; att 15 a_fenetre plume-logitheque; sleep 2; clic 1183 147; sleep 1; run "wtype -s 300 motdepasse -k Return"
att 20 en_cours; sleep 0.5; clic 32 32; att 4 reduite plume-logitheque || ko "pas cachée"
run "timeout 5 plume-logitheque"; visible() { ! reduite plume-logitheque; }
att 4 visible && ! fini lent-3.0_1 && ok "relancée : la même fenêtre revient" || ko "relancée"
att 12 fini lent-3.0_1; sleep 2; a_fenetre plume-logitheque && photo rouverte && ok "à la fin, elle reste ouverte" || ko "elle s'est fermée"
! parti && clic_dans plume-logitheque 32 32 && att 4 parti && ok "plus rien en cours : la rouge ferme" || ko "la rouge ne ferme plus"

# --- éteindre pendant une installation
printf '#!/bin/sh\n[ "$2" != /sbin/poweroff ] || { date +%%s > /tmp/eteint; exit; }\nexec /usr/bin/sudo "$@"\n' > /usr/local/bin/sudo; chmod 755 /usr/local/bin/sudo
flock /var/db/xbps/lock sleep 6 & sleep 0.3
run "plume-alimentation > /tmp/menu.log 2>&1 &"; sleep 1.5; run "wtype -s 300 -k Left -s 200 -k Return"; sleep 1; photo attente
pgrep -x plume-alimentat > /dev/null && [ ! -e /tmp/eteint ] && ok "Éteindre pendant une installation : il attend" || ko "éteint au milieu d'une installation"
att 8 test -s /tmp/eteint && ok "éteint dès qu'elle est finie" || { ko "pas éteint à la fin"; cat /tmp/menu.log; }
arret() { t=$(date +%s); sh -c 'msg() { echo "$*"; }; msg_warn() { echo "$*"; }; . /src/void/rootfs/etc/runit/shutdown.d/05-plume-paquets.sh' > /tmp/r; t=$(($(date +%s) - t)); }
flock /var/db/xbps/lock sleep 4 & sleep 0.3; arret; [ $t -ge 3 ] && grep -q "Installation en cours" /tmp/r && ok "arrêt du système : attend aussi la fin ($t s)" || ko "arrêt du système ($t s)"
arret; [ $t -le 1 ] && [ ! -s /tmp/r ] && ok "rien en cours : arrêt tout de suite" || ko "arrêt retardé pour rien"
