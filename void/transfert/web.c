/*
 * Page web de plume-transfert (HTTP simple, port 47822) : n'importe quel appareil du réseau (un
 * Mac, le téléphone d'un ami…) y envoie des fichiers ou des dossiers depuis son navigateur, sans
 * rien installer, et télécharge ceux du dossier « À partager ».
 *
 * Même page (page-web.html) et mêmes routes que l'appli Flutter (plume_core/lib/src/web.dart) :
 *   POST /api/login {code}                → {token}  (puis en-tête x-plume-session)
 *   POST /api/upload/start {path, size}   → {id, offset} ou {id, done: true}
 *   PUT  /api/upload/<id>?offset=N        corps : un morceau (16 Mo au plus), en-tête x-plume-xxh32
 *        → {offset}, 409 {offset} (mauvais point de reprise), 422 (morceau abîmé)
 *   POST /api/upload/<id>/finish          → {path}
 *   GET  /api/shared                      → {files: [{path, size}], folder}
 *   GET  /api/shared/file?path=…&t=<jeton> téléchargement (Range accepté)
 *
 * Accès protégé par un code à 6 chiffres affiché dans la fenêtre (5 essais ratés par minute et par
 * adresse au plus). Pas de TLS : un certificat auto-signé ferait râler le navigateur ; à réserver
 * au réseau de la maison (le pare-feu de Plume n'ouvre ce port qu'aux réseaux locaux).
 *
 * Fichiers partiels : C.recus/.plume-partiel/web-<id>.{part,json,termine}, <id> = XXH64 de
 * « web|chemin|taille » : renvoyer le même dossier reprend là où ça s'était arrêté.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/sendfile.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <openssl/rand.h>

#include "transfert.h"

#define WEB_MAX_MORCEAU (16LL * 1024 * 1024)
#define MAX_SESSIONS 64
#define MAX_ECHECS 32
#define MAX_OCCUPES 16
#define MAX_PARTAGES 2000

/* la page, incluse telle quelle dans l'exécutable */
__asm__(".section .rodata\n"
	".global pt_page_web\n"
	"pt_page_web:\n"
	".incbin \"page-web.html\"\n"
	".global pt_page_web_fin\n"
	"pt_page_web_fin:\n"
	".byte 0\n"
	".previous\n");
extern const char pt_page_web[], pt_page_web_fin[];

/* tout l'état ci-dessous est protégé par C.m */
static char sessions[MAX_SESSIONS][49];
static int prochaine_session;
static struct { uint32_t ip; double t[5]; int n; } echecs[MAX_ECHECS];
static char occupes[MAX_OCCUPES][17]; /* envois en cours d'écriture (un seul à la fois par envoi) */

/* ----------------------------------------------------------------- code, sessions */

/* verrou pris */
static void code_tirer(void)
{
	unsigned char b[4];
	RAND_bytes(b, sizeof b);
	uint32_t v = (uint32_t)b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3];
	snprintf(C.web_code, sizeof C.web_code, "%06u", v % 1000000);
	memset(sessions, 0, sizeof sessions);
}

void web_nouveau_code(void)
{
	pthread_mutex_lock(&C.m);
	code_tirer();
	pthread_mutex_unlock(&C.m);
	coeur_reveiller();
}

void web_dossier_partage(char *out, size_t cap)
{
	snprintf(out, cap, "%s/À partager", C.recus);
}

static bool egal(const char *a, const char *b)
{
	size_t la = strlen(a), lb = strlen(b);
	unsigned d = la != lb;
	for (size_t i = 0; i < la && i < lb; i++)
		d |= (unsigned char)a[i] ^ (unsigned char)b[i];
	return !d;
}

static bool autorise(const struct entetes *h)
{
	char t[64] = "";
	const char *e = http_entete(h, "x-plume-session");
	if (e)
		snprintf(t, sizeof t, "%s", e);
	else
		requete_param(h->requete, "t", t, sizeof t);
	if (strlen(t) != 48)
		return false;
	bool ok = false;
	pthread_mutex_lock(&C.m);
	for (int i = 0; i < MAX_SESSIONS && !ok; i++)
		ok = sessions[i][0] && egal(sessions[i], t);
	pthread_mutex_unlock(&C.m);
	return ok;
}

/* ---------------------------------------------------------------------- réponses */

static void erreur(struct cnx *c, int statut, const char *msg)
{
	struct tampon t = { 0 };
	tp_ajout(&t, "{\"error\":");
	tp_chaine(&t, msg);
	tp_ajout(&t, "}");
	http_repondre(c, statut, t.d);
	tp_liberer(&t);
}

static void offset(struct cnx *c, int statut, long long o)
{
	char j[64];
	snprintf(j, sizeof j, "{\"offset\":%lld}", o);
	http_repondre(c, statut, j);
}

/* lit (et jette) le reste du corps, pour que le navigateur reçoive bien la réponse */
static void vider(struct corps *b)
{
	char poubelle[16384];
	long long lu = 0;
	ssize_t r;
	while (lu < WEB_MAX_MORCEAU + 65536 && (r = corps_lire(b, poubelle, sizeof poubelle)) > 0)
		lu += r;
}

static struct json *corps_json(struct corps *b)
{
	char *d = corps_tout(b, 64 * 1024);
	if (!d)
		return NULL;
	struct json *j = json_lire(d);
	free(d);
	if (j && j->type != J_OBJ) {
		json_liberer(j);
		return NULL;
	}
	return j;
}

/* ------------------------------------------------------------------ fichiers */

static void partiel_web(char *out, size_t cap, const char *id, const char *ext)
{
	snprintf(out, cap, "%s/.plume-partiel/web-%s.%s", C.recus, id, ext);
}

static void ecrire_petit(const char *ch, const char *d)
{
	FILE *f = fopen(ch, "w");
	if (f) {
		fputs(d, f);
		fclose(f);
	}
}

static struct json *lire_json_fichier(const char *ch)
{
	FILE *f = fopen(ch, "r");
	if (!f)
		return NULL;
	char d[8192];
	size_t n = fread(d, 1, sizeof d - 1, f);
	fclose(f);
	d[n] = '\0';
	return json_lire(d);
}

/* méta d'un envoi : chemin relatif et taille ; false si inconnu */
static bool lire_meta(const char *id, char *chemin, size_t cap, long long *taille)
{
	char m[1200];
	partiel_web(m, sizeof m, id, "json");
	struct json *j = lire_json_fichier(m);
	const char *p = json_texte(j, "path");
	bool ok = p && json_entier(j, "size", taille) && *taille >= 0;
	if (ok)
		snprintf(chemin, cap, "%s", p);
	json_liberer(j);
	return ok;
}

/* le même fichier a déjà été reçu en entier (et il est toujours là) */
static bool deja_recu(const char *id, long long taille)
{
	char m[1200];
	partiel_web(m, sizeof m, id, "termine");
	struct json *j = lire_json_fichier(m);
	const char *p = json_texte(j, "path");
	bool ok = p && longueur(p) == taille;
	json_liberer(j);
	return ok;
}

static long long longueur_part(const char *id)
{
	char p[1200];
	partiel_web(p, sizeof p, id, "part");
	long long l = longueur(p);
	return l < 0 ? 0 : l;
}

/* met à jour la ligne de la liste « Reçus » de la fenêtre */
static void suivre(const char *id, const char *chemin, long long taille, const char *de, long long recu,
		   const char *dest)
{
	pthread_mutex_lock(&C.m);
	struct reception *r = rec_pour(id, chemin, taille, de);
	r->recu = recu;
	r->erreur[0] = '\0';
	r->maj = coeur_horloge();
	if (dest) { /* reçu en entier et rangé */
		r->fini = true;
		snprintf(r->chemin, sizeof r->chemin, "%s", dest);
	}
	pthread_mutex_unlock(&C.m);
	coeur_reveiller();
}

/* un seul morceau ou une seule fin à la fois par envoi (deux onglets, ou un nouvel essai) */
static int prendre(const char *id)
{
	pthread_mutex_lock(&C.m);
	int k = -1;
	for (int essai = 0; essai < 300 && k < 0; essai++) { /* 30 s au plus */
		bool pris = false;
		for (int i = 0; i < MAX_OCCUPES; i++)
			pris |= !strcmp(occupes[i], id);
		for (int i = 0; i < MAX_OCCUPES && !pris && k < 0; i++)
			if (!occupes[i][0])
				k = i;
		if (k >= 0) {
			snprintf(occupes[k], sizeof occupes[k], "%s", id);
			break;
		}
		struct timespec ts;
		clock_gettime(CLOCK_REALTIME, &ts);
		ts.tv_nsec += 100 * 1000000;
		if (ts.tv_nsec >= 1000000000)
			ts.tv_sec++, ts.tv_nsec -= 1000000000;
		pthread_cond_timedwait(&C.cond, &C.m, &ts);
	}
	pthread_mutex_unlock(&C.m);
	return k;
}

static void rendre(int k)
{
	if (k < 0)
		return;
	pthread_mutex_lock(&C.m);
	occupes[k][0] = '\0';
	pthread_cond_broadcast(&C.cond);
	pthread_mutex_unlock(&C.m);
}

/* ------------------------------------------------------------------- routes */

static void login(struct cnx *c, struct corps *b, uint32_t ip)
{
	double now = coeur_horloge();
	pthread_mutex_lock(&C.m);
	int k = -1, vieux = 0;
	for (int i = 0; i < MAX_ECHECS; i++) {
		if (echecs[i].ip == ip && echecs[i].n) {
			k = i;
			break;
		}
		if (echecs[i].t[0] < echecs[vieux].t[0] || !echecs[i].n)
			vieux = i;
	}
	int recents = 0;
	if (k >= 0)
		for (int i = 0; i < echecs[k].n; i++)
			recents += now - echecs[k].t[i] < 60;
	pthread_mutex_unlock(&C.m);
	if (recents >= 5) {
		vider(b);
		erreur(c, 429, "Trop d'essais, attends une minute.");
		return;
	}
	struct json *j = corps_json(b);
	const char *code = json_texte(j, "code");
	if (!code) {
		json_liberer(j);
		erreur(c, 400, "requête invalide");
		return;
	}
	char donne[16];
	size_t n = 0;
	for (const char *p = code; *p && n < sizeof donne - 1; p++)
		if (*p != ' ' && *p != '\t' && *p != '\n' && *p != '\r')
			donne[n++] = *p;
	donne[n] = '\0';
	json_liberer(j);

	pthread_mutex_lock(&C.m);
	if (!egal(donne, C.web_code)) {
		if (k < 0) {
			k = vieux;
			memset(&echecs[k], 0, sizeof echecs[k]);
			echecs[k].ip = ip;
		}
		if (echecs[k].n < 5) {
			echecs[k].t[echecs[k].n++] = now;
		} else { /* on garde les 5 plus récents */
			memmove(&echecs[k].t[0], &echecs[k].t[1], 4 * sizeof(double));
			echecs[k].t[4] = now;
		}
		pthread_mutex_unlock(&C.m);
		erreur(c, 403, "Code incorrect");
		return;
	}
	char jeton[49];
	hasard_hex(24, jeton);
	snprintf(sessions[prochaine_session], sizeof sessions[0], "%s", jeton);
	prochaine_session = (prochaine_session + 1) % MAX_SESSIONS;
	pthread_mutex_unlock(&C.m);
	char r[80];
	snprintf(r, sizeof r, "{\"token\":\"%s\"}", jeton);
	http_repondre(c, 200, r);
}

static void web_id(const char *chemin, long long taille, char out[17])
{
	struct xxh64 h;
	xxh64_init(&h);
	char t[1200];
	int n = snprintf(t, sizeof t, "web|%s|%lld", chemin, taille);
	xxh64_add(&h, t, n < (int)sizeof t ? (size_t)n : sizeof t - 1);
	xxh64_hex(&h, out);
}

static void demarrer_envoi(struct cnx *c, struct corps *b, const char *de)
{
	struct json *j = corps_json(b);
	const char *brut = json_texte(j, "path");
	long long taille = -1;
	if (!brut || !json_entier(j, "size", &taille) || taille < 0) {
		json_liberer(j);
		erreur(c, 400, "requête invalide");
		return;
	}
	char chemin[1024];
	nettoyer_nom(brut, chemin, sizeof chemin);
	json_liberer(j);

	char id[17], part[1200], meta[1200];
	web_id(chemin, taille, id);
	partiel_web(part, sizeof part, id, "part");
	partiel_web(meta, sizeof meta, id, "json");
	if (longueur(part) < 0 && deja_recu(id, taille)) {
		char r[64];
		snprintf(r, sizeof r, "{\"id\":\"%s\",\"done\":true}", id);
		http_repondre(c, 200, r);
		return;
	}
	struct tampon t = { 0 };
	tp_ajout(&t, "{\"path\":");
	tp_chaine(&t, chemin);
	tp_ajout(&t, ",\"size\":%lld}", taille);
	ecrire_petit(meta, t.d);
	tp_liberer(&t);

	long long o = longueur_part(id);
	suivre(id, chemin, taille, de, o, NULL);
	char r[96];
	snprintf(r, sizeof r, "{\"id\":\"%s\",\"offset\":%lld}", id, o);
	http_repondre(c, 200, r);
}

static void morceau(struct cnx *c, const struct entetes *h, struct corps *b, const char *id, const char *de)
{
	char chemin[1024], o_txt[32] = "", attendu[16] = "";
	long long taille = -1;
	bool meta = lire_meta(id, chemin, sizeof chemin, &taille);
	requete_param(h->requete, "offset", o_txt, sizeof o_txt);
	char *finp;
	long long o = strtoll(o_txt, &finp, 10);
	const char *x = http_entete(h, "x-plume-xxh32");
	if (x)
		snprintf(attendu, sizeof attendu, "%s", x);
	long long len = h->longueur;
	if (!meta || !o_txt[0] || *finp || o < 0 || !attendu[0] || h->morceaux || len < 0 || len > WEB_MAX_MORCEAU ||
	    o + len > taille) {
		vider(b);
		erreur(c, 400, "requête invalide");
		return;
	}
	long long actuel = longueur_part(id);
	if (actuel != o) {
		vider(b);
		offset(c, 409, actuel);
		return;
	}
	/* le morceau est gardé en mémoire (16 Mo au plus), vérifié, puis écrit */
	unsigned char *d = malloc(len ? len : 1);
	if (!d) {
		vider(b);
		erreur(c, 500, "mémoire");
		return;
	}
	long long lu = 0;
	while (lu < len) {
		ssize_t r = corps_lire(b, d + lu, len - lu);
		if (r <= 0)
			break;
		lu += r;
	}
	char calc[16];
	snprintf(calc, sizeof calc, "%08x", xxh32(d, lu));
	if (lu != len || strcasecmp(calc, attendu)) {
		free(d);
		struct tampon t = { 0 };
		tp_ajout(&t, "{\"error\":\"morceau abîmé\",\"offset\":%lld}", actuel);
		http_repondre(c, 422, t.d);
		tp_liberer(&t);
		return;
	}
	char part[1200];
	partiel_web(part, sizeof part, id, "part");
	int fd = open(part, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
	bool ok = fd >= 0;
	for (long long e = 0; ok && e < len;) {
		ssize_t w = write(fd, d + e, len - e);
		if (w < 0 && errno == EINTR)
			continue;
		ok = w > 0;
		e += ok ? w : 0;
	}
	if (fd >= 0)
		close(fd);
	free(d);
	if (!ok) {
		/* écriture à moitié : on revient au début du morceau */
		if (truncate(part, actuel) != 0) {}
		erreur(c, 500, "écriture impossible (disque plein ?)");
		return;
	}
	suivre(id, chemin, taille, de, actuel + len, NULL);
	offset(c, 200, actuel + len);
}

static void finir(struct cnx *c, struct corps *b, const char *id, const char *de)
{
	vider(b);
	char chemin[1024], part[1200], meta[1200];
	long long taille = -1;
	if (!lire_meta(id, chemin, sizeof chemin, &taille)) {
		erreur(c, 400, "envoi inconnu");
		return;
	}
	partiel_web(part, sizeof part, id, "part");
	partiel_web(meta, sizeof meta, id, "json");
	if (longueur(part) < 0) { /* fichier vide */
		int fd = open(part, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
		if (fd >= 0)
			close(fd);
	}
	long long l = longueur_part(id);
	if (l != taille) {
		offset(c, 409, l);
		return;
	}
	char dest[1400];
	cible(chemin, dest, sizeof dest);
	if (rename(part, dest) != 0) {
		erreur(c, 500, "rangement impossible");
		return;
	}
	unlink(meta);
	char fin[1200];
	partiel_web(fin, sizeof fin, id, "termine");
	struct tampon t = { 0 };
	tp_ajout(&t, "{\"path\":");
	tp_chaine(&t, dest);
	tp_ajout(&t, ",\"size\":%lld}", taille);
	ecrire_petit(fin, t.d);
	tp_liberer(&t);

	suivre(id, chemin, taille, de, taille, dest);
	char msg[700];
	const char *base = strrchr(chemin, '/');
	snprintf(msg, sizeof msg, "%s (%s)", base ? base + 1 : chemin, de);
	notifier("Fichier reçu", msg);

	tp_ajout(&t, "{\"path\":");
	tp_chaine(&t, dest);
	tp_ajout(&t, "}");
	http_repondre(c, 200, t.d);
	tp_liberer(&t);
}

/* ------------------------------------------------------ dossier « À partager » */

struct partage { char *chemin; long long taille; };

static void parcourir(const char *racine, const char *rel, struct partage *l, int *n, int profondeur)
{
	char d[2048];
	snprintf(d, sizeof d, "%s%s%s", racine, rel[0] ? "/" : "", rel);
	DIR *r = opendir(d);
	if (!r)
		return;
	struct dirent *e;
	while ((e = readdir(r)) && *n < MAX_PARTAGES) {
		if (e->d_name[0] == '.') /* cachés, « . » et « .. » */
			continue;
		char sous[2048], f[4096];
		snprintf(sous, sizeof sous, "%s%s%s", rel, rel[0] ? "/" : "", e->d_name);
		snprintf(f, sizeof f, "%s/%s", racine, sous);
		struct stat sb;
		if (lstat(f, &sb) != 0)
			continue;
		if (S_ISDIR(sb.st_mode) && profondeur < 16) {
			parcourir(racine, sous, l, n, profondeur + 1);
		} else if (S_ISREG(sb.st_mode)) {
			l[*n].chemin = strdup(sous);
			l[*n].taille = sb.st_size;
			*n += l[*n].chemin != NULL;
		}
	}
	closedir(r);
}

static int par_chemin(const void *a, const void *b)
{
	return strcmp(((const struct partage *)a)->chemin, ((const struct partage *)b)->chemin);
}

static void liste_partages(struct cnx *c)
{
	char racine[1100];
	web_dossier_partage(racine, sizeof racine);
	creer_dossiers(racine);
	struct partage *l = calloc(MAX_PARTAGES, sizeof *l);
	int n = 0;
	if (l)
		parcourir(racine, "", l, &n, 0);
	qsort(l, n, sizeof *l, par_chemin);
	struct tampon t = { 0 };
	tp_ajout(&t, "{\"files\":[");
	for (int i = 0; i < n; i++) {
		tp_ajout(&t, "%s{\"path\":", i ? "," : "");
		tp_chaine(&t, l[i].chemin);
		tp_ajout(&t, ",\"size\":%lld}", l[i].taille);
		free(l[i].chemin);
	}
	tp_ajout(&t, "],\"folder\":");
	tp_chaine(&t, racine);
	tp_ajout(&t, "}");
	free(l);
	http_repondre(c, 200, t.d);
	tp_liberer(&t);
}

static void telecharger(struct cnx *c, const struct entetes *h)
{
	char rel[1024] = "", propre[1024], racine[1100], f[2200];
	requete_param(h->requete, "path", rel, sizeof rel);
	nettoyer_nom(rel, propre, sizeof propre);
	web_dossier_partage(racine, sizeof racine);
	snprintf(f, sizeof f, "%s/%s", racine, propre);
	/* le chemin demandé doit être exactement un fichier du dossier : ni « .. », ni fichier caché */
	bool cache = propre[0] == '.' || strstr(propre, "/.");
	struct stat sb;
	int fd = strcmp(propre, rel) || cache ? -1 : open(f, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0 || fstat(fd, &sb) != 0 || !S_ISREG(sb.st_mode)) {
		if (fd >= 0)
			close(fd);
		erreur(c, 404, "introuvable");
		return;
	}
	long long total = sb.st_size, debut = 0;
	const char *range = http_entete(h, "range");
	if (range && !strncmp(range, "bytes=", 6)) {
		char *e;
		long long v = strtoll(range + 6, &e, 10);
		if (e != range + 6 && *e == '-' && !e[1])
			debut = v < 0 ? 0 : v > total ? total : v;
	}
	const char *nom = strrchr(propre, '/');
	nom = nom ? nom + 1 : propre;
	char code[1600];
	url_coder(nom, code, sizeof code);
	struct tampon t = { 0 };
	tp_ajout(&t, "HTTP/1.1 %s\r\ncontent-type: application/octet-stream\r\ncontent-length: %lld\r\n"
		     "accept-ranges: bytes\r\ncontent-disposition: attachment; filename*=UTF-8''%s\r\n",
		 debut > 0 ? "206 Partial Content" : "200 OK", total - debut, code);
	if (debut > 0)
		tp_ajout(&t, "content-range: bytes %lld-%lld/%lld\r\n", debut, total - 1, total);
	tp_ajout(&t, "cache-control: no-store\r\nconnection: close\r\n\r\n");
	bool ok = cnx_ecrire(c, t.d, t.n) == 0;
	tp_liberer(&t);
	cnx_delai(c, 120); /* gros fichier : le navigateur peut ralentir un moment */
	off_t pos = debut;
	while (ok && pos < total) {
		ssize_t s = sendfile(c->fd, fd, &pos, total - pos > (1 << 30) ? 1 << 30 : total - pos);
		if (s < 0 && errno == EINTR)
			continue;
		ok = s > 0;
	}
	close(fd);
}

static void page(struct cnx *c)
{
	size_t n = pt_page_web_fin - pt_page_web;
	char t[256];
	int k = snprintf(t, sizeof t,
			 "HTTP/1.1 200 OK\r\ncontent-type: text/html; charset=utf-8\r\ncontent-length: %zu\r\n"
			 "cache-control: no-store\r\nconnection: close\r\n\r\n", n);
	if (cnx_ecrire(c, t, k) == 0)
		cnx_ecrire(c, pt_page_web, n);
}

/* --------------------------------------------------------------- serveur */

struct client { struct cnx c; uint32_t ip; char adresse[INET_ADDRSTRLEN]; };

static bool est_id(const char *s)
{
	return s && strlen(s) == 16 && strspn(s, "0123456789abcdef") == 16;
}

static void *connexion(void *arg)
{
	struct client *cl = arg;
	struct cnx *c = &cl->c;
	cnx_delai(c, 30);
	struct entetes h;
	if (http_lire_requete(c, &h) < 0)
		goto fin;
	struct corps b;
	corps_ouvrir(&b, c, &h, false);

	char de[64];
	snprintf(de, sizeof de, "Navigateur (%s)", cl->adresse);
	const char *m = h.methode;
	char ch[1024], *seg[5] = { 0 };
	int ns = 0;
	snprintf(ch, sizeof ch, "%s", h.chemin);
	for (char *s = strtok(ch, "/"); s && ns < 5; s = strtok(NULL, "/"))
		seg[ns++] = s;

	if (!strcmp(m, "GET") && (!strcmp(h.chemin, "/") || !strcmp(h.chemin, "/index.html"))) {
		page(c);
	} else if (!strcmp(m, "POST") && !strcmp(h.chemin, "/api/login")) {
		login(c, &b, cl->ip);
	} else if (ns < 1 || strcmp(seg[0], "api")) {
		vider(&b);
		erreur(c, 404, "introuvable");
	} else if (!autorise(&h)) {
		vider(&b);
		erreur(c, 401, "Code requis");
	} else if (!strcmp(m, "POST") && ns == 3 && !strcmp(seg[1], "upload") && !strcmp(seg[2], "start")) {
		demarrer_envoi(c, &b, de);
	} else if (ns >= 3 && !strcmp(seg[1], "upload") && est_id(seg[2]) &&
		   ((!strcmp(m, "PUT") && ns == 3) || (!strcmp(m, "POST") && ns == 4 && !strcmp(seg[3], "finish")))) {
		int k = prendre(seg[2]);
		if (k < 0) {
			vider(&b);
			erreur(c, 503, "occupé, nouvel essai");
		} else if (ns == 3) {
			morceau(c, &h, &b, seg[2], de);
		} else {
			finir(c, &b, seg[2], de);
		}
		rendre(k);
	} else if (!strcmp(m, "GET") && ns == 2 && !strcmp(seg[1], "shared")) {
		liste_partages(c);
	} else if (!strcmp(m, "GET") && ns == 3 && !strcmp(seg[1], "shared") && !strcmp(seg[2], "file")) {
		telecharger(c, &h);
	} else {
		vider(&b);
		erreur(c, 404, "introuvable");
	}
fin:
	cnx_fermer(c);
	free(cl);
	return NULL;
}

static void *serveur(void *arg)
{
	int s = (int)(intptr_t)arg;
	for (;;) {
		struct sockaddr_in a;
		socklen_t la = sizeof a;
		int fd = accept4(s, (struct sockaddr *)&a, &la, SOCK_CLOEXEC);
		if (fd < 0) {
			if (errno == EINTR || errno == ECONNABORTED || errno == EMFILE)
				continue;
			break;
		}
		struct client *cl = calloc(1, sizeof *cl);
		if (!cl) {
			close(fd);
			continue;
		}
		cl->c.fd = fd;
		cl->ip = a.sin_addr.s_addr;
		inet_ntop(AF_INET, &a.sin_addr, cl->adresse, sizeof cl->adresse);
		pthread_t t;
		pthread_attr_t at;
		pthread_attr_init(&at);
		pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
		if (pthread_create(&t, &at, connexion, cl)) {
			close(fd);
			free(cl);
		}
		pthread_attr_destroy(&at);
	}
	return NULL;
}

void web_demarrer(void)
{
	pthread_mutex_lock(&C.m);
	code_tirer();
	pthread_mutex_unlock(&C.m);
	char d[1100];
	web_dossier_partage(d, sizeof d);
	creer_dossiers(d);

	int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	int un = 1;
	if (s >= 0)
		setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &un, sizeof un);
	struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(PT_PORT_WEB), .sin_addr.s_addr = INADDR_ANY };
	pthread_t t;
	if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof a) < 0 || listen(s, 32) < 0 ||
	    pthread_create(&t, NULL, serveur, (void *)(intptr_t)s) != 0) {
		snprintf(C.web_erreur, sizeof C.web_erreur, "Page web indisponible : le port %d est déjà pris.",
			 PT_PORT_WEB);
		if (s >= 0)
			close(s);
		return;
	}
	C.web_ok = true;
}
