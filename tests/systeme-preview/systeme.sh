pastilles plume-systeme plume-systeme comptes
for x in "defaut:Applications par défaut" "demarrage:Au démarrage" "stockage:Stockage" "clavier:Langue et clavier" \
	"souris:Souris et pavé tactile" "parefeu:Pare-feu" "apropos:À propos"; do
	run "plume-systeme ${x%%:*} >> /tmp/plume-systeme.log 2>&1 &"
	att 10 titre plume-systeme "${x#*:}" && ok "page ${x#*:}" || ko "page ${x#*:} : pas affichée"
	photo "${x%%:*}"
done
# santé des disques, comme plume-entretien l'écrit : un bon, un mauvais
mkdir -p /var/lib/plume && printf 'nvme0n1|Samsung SSD 980|ok|3 %% d’usure\nsda|WDC WD10EZEX|danger|240 secteurs défectueux\n' > /var/lib/plume/disques
run "plume-systeme stockage >> /tmp/plume-systeme.log 2>&1 &"; att 10 titre plume-systeme Stockage; sleep 1
mesure_finie() { sleep 1; ! pgrep -x du && sleep 1.5 && ! pgrep -x du; }   # (deux fois : il y a un trou entre deux dossiers)
att 60 mesure_finie && ok "stockage : mesure terminée" || ko "stockage : mesure trop longue"
photo stockage-mesure
[ "$(arbre | jq '[.. | objects | select(.app_id? == "plume-systeme")] | length')" = 1 ] && ok "une seule fenêtre de réglages" || ko "plusieurs fenêtres de réglages"
run "swaymsg -q '[app_id=\"plume-systeme\"] kill'"; att 5 sans_fenetre plume-systeme || true

# clavier et souris : fichier accepté par sway
run "plume-systeme --appliquer" && [ -s /home/esomnard/.config/sway/entrees.conf ] && ok "réglages clavier et souris écrits" || ko "entrees.conf absent"
grep -q "xkb_layout fr,us" /home/esomnard/.config/sway/entrees.conf && ok "claviers fr puis us" || ko "claviers inattendus"
run "swaymsg reload" >/dev/null; sleep 1
grep -iE "error|invalid|unknown" /tmp/sway.log | grep -vi "libinput\|xwayland" > /tmp/err-sway || true
[ ! -s /tmp/err-sway ] && ok "sway accepte entrees.conf" || { ko "sway refuse :"; head -5 /tmp/err-sway; }

# actions d'administrateur (en root, comme par sudo)
A=/usr/lib/plume/systeme-admin
echo "azerty12" | $A compte-ajouter lea "Léa Essai" standard && id lea | grep -q "audio" && ! id -nG lea | grep -qw wheel && ok "compte standard créé" || ko "création de compte"
[ "$(stat -c %a /home/lea)" = 700 ] && ok "dossier de lea privé" || ko "dossier de lea lisible par les autres"
grep -q '^lea:\$6\$' /etc/shadow && ok "mot de passe enregistré (SHA512)" || ko "mot de passe de lea"
echo "x" | $A compte-mdp lea 2>/dev/null && ko "mot de passe trop court accepté" || ok "mot de passe trop court refusé"
$A compte-admin lea on >/dev/null && id -nG lea | grep -qw wheel && $A compte-admin lea off >/dev/null && ! id -nG lea | grep -qw wheel && ok "administrateur : donné puis retiré" || ko "compte-admin"
$A compte-admin esomnard off 2>/dev/null && ko "le dernier administrateur a été retiré" || ok "le dernier administrateur est gardé"
$A compte-mdp root 2>/dev/null < /dev/null && ko "root modifiable" || ok "root refusé"
echo "azerty12" | $A compte-ajouter "../x" X standard 2>/dev/null && ko "identifiant dangereux accepté" || ok "identifiant dangereux refusé"
mkdir -p /etc/greetd && printf '[terminal]\nvt = 7\n\n[default_session]\ncommand = "x"\nuser = "_greeter"\n' > /etc/greetd/config.toml && cp /etc/greetd/config.toml /tmp/greetd.avant
$A connexion-auto lea >/dev/null; $A connexion-auto lea >/dev/null
python3 - <<'P' && ok "connexion automatique écrite une seule fois" || ko "connexion automatique"
import tomllib
c = tomllib.load(open("/etc/greetd/config.toml", "rb"))
assert c["initial_session"]["user"] == "lea" and "sway" in c["initial_session"]["command"] and c["terminal"]["vt"] == 7 and c["default_session"]["user"] == "_greeter"
P
$A connexion-auto non >/dev/null && cmp -s /etc/greetd/config.toml /tmp/greetd.avant && ok "connexion automatique retirée" || { ko "config.toml pas remis comme avant"; cat /etc/greetd/config.toml; }
$A clavier-connexion ch,us fr, >/dev/null && grep -q "XKB_DEFAULT_VARIANT=fr," /etc/plume/clavier && ok "clavier de l'écran de connexion" || ko "clavier-connexion"
$A clavier-connexion 'fr;reboot' '' 2>/dev/null && ko "clavier dangereux accepté" || ok "clavier dangereux refusé"
$A compte-supprimer lea effacer >/dev/null && ! id lea 2>/dev/null && [ ! -d /home/lea ] && ok "compte supprimé" || ko "suppression de compte"

# la fenêtre du mot de passe administrateur, de bout en bout
pastilles plume-admin plume-admin id -un
run "plume-admin id -un > /tmp/admin.txt 2>&1 &"
att 10 a_fenetre plume-admin && ok "mot de passe administrateur demandé" || ko "pas de fenêtre de mot de passe"
sleep 1; photo mot-de-passe
run "wtype -s 300 motdepasse"; sleep 0.5; clic_coin plume-admin 60 38   # (GTK n'active pas sur l'Entrée de wtype : on clique)
att 8 grep -qx root /tmp/admin.txt && ok "plume-admin a exécuté la commande en root" || { ko "plume-admin"; cat /tmp/admin.txt; }
useradd -m invite 2>/dev/null; su invite -s /bin/sh -c "plume-admin id" 2>&1 | grep -q "pas administrateur" && ok "compte standard : refusé avec une explication" || ko "compte standard"
