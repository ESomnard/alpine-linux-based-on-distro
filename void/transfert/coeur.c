/*
 * Cœur de plume-transfert : serveur de réception (HTTPS 47820), association, envois avec reprise,
 * découverte (UDP 47821). Un fil par connexion reçue, un fil pour les envois (l'un après
 * l'autre), un fil pour la découverte. Tout l'état partagé est dans C, protégé par C.m ; la
 * fenêtre est réveillée par coeur_reveiller().
 *
 * Mêmes routes, mêmes messages et mêmes fichiers partiels que plume_core (appli Flutter) :
 *   GET /ping · POST /pair/{start,reveal,confirm,cancel,qr} ·
 *   GET /transfers/<tid> · PUT /transfers/<tid>?offset=N · POST /transfers/<tid>/finish
 * La page web pour les navigateurs (HTTP 47822) est dans web.c.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <openssl/evp.h>

#include "transfert.h"

struct coeur C = { .m = PTHREAD_MUTEX_INITIALIZER, .cond = PTHREAD_COND_INITIALIZER, .reveil = { -1, -1 } };

double coeur_horloge(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

void coeur_reveiller(void)
{
	if (C.reveil[1] >= 0) {
		ssize_t w = write(C.reveil[1], "!", 1);
		(void)w;
	}
}

/* verrou pris */
void coeur_annoncer(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(C.annonce, sizeof C.annonce, fmt, ap);
	va_end(ap);
	C.annonce_t = coeur_horloge();
	coeur_reveiller();
}

void format_octets(double o, char *buf, int cap)
{
	const char *u[] = { "o", "Ko", "Mo", "Go", "To" };
	int i = 0;
	while (o >= 1024 && i < 4) {
		o /= 1024;
		i++;
	}
	snprintf(buf, cap, i == 0 ? "%.0f %s" : "%.1f %s", o, u[i]);
	char *p = strchr(buf, '.');
	if (p)
		*p = ',';
}

static void lancer(char *const argv[])
{
	pid_t p = fork();
	if (p == 0) {
		if (fork() == 0) {
			int nul = open("/dev/null", O_RDWR);
			if (nul >= 0)
				dup2(nul, 0), dup2(nul, 1), dup2(nul, 2);
			execvp(argv[0], argv);
			_exit(127);
		}
		_exit(0);
	}
	if (p > 0)
		waitpid(p, NULL, 0);
}

void notifier(const char *titre, const char *texte)
{
	char *argv[] = { "notify-send", "-a", "Plume Transfert", "-i", "plume-transfert", (char *)titre, (char *)texte, NULL };
	lancer(argv);
}

static void montrer_fenetre(void)
{
	char c[64];
	snprintf(c, sizeof c, "[pid=%d] focus", (int)getpid());
	char *argv[] = { "swaymsg", "-q", "--", c, NULL };
	lancer(argv);
}

/* ------------------------------------------------------- appareils associés */

static void chemin_pairs(char *out, size_t cap) { snprintf(out, cap, "%s/paired.json", C.moi.dossier); }

static void pairs_charger(void)
{
	char ch[700];
	chemin_pairs(ch, sizeof ch);
	FILE *f = fopen(ch, "r");
	if (!f)
		return;
	static char d[256 * 1024];
	size_t n = fread(d, 1, sizeof d - 1, f);
	fclose(f);
	d[n] = '\0';
	struct json *j = json_lire(d);
	C.npairs = 0;
	for (struct json *e = j && j->type == J_TAB ? j->fils : NULL; e && C.npairs < MAX_PAIRS; e = e->suivant) {
		const char *id = json_texte(e, "id"), *nom = json_texte(e, "name"), *fp = json_texte(e, "fingerprint"),
			   *cle = json_texte(e, "key"), *date = json_texte(e, "pairedAt");
		if (!id || !nom || !fp || !cle)
			continue;
		struct appareil *a = &C.pairs[C.npairs++];
		snprintf(a->id, sizeof a->id, "%s", id);
		snprintf(a->nom, sizeof a->nom, "%s", nom);
		snprintf(a->fp, sizeof a->fp, "%s", fp);
		snprintf(a->cle, sizeof a->cle, "%s", cle);
		snprintf(a->date, sizeof a->date, "%s", date ? date : "");
	}
	json_liberer(j);
}

/* verrou pris */
static void pairs_enregistrer(void)
{
	struct tampon t = { 0 };
	tp_ajout(&t, "[");
	for (int i = 0; i < C.npairs; i++) {
		struct appareil *a = &C.pairs[i];
		tp_ajout(&t, "%s{\"id\":", i ? "," : "");
		tp_chaine(&t, a->id);
		tp_ajout(&t, ",\"name\":");
		tp_chaine(&t, a->nom);
		tp_ajout(&t, ",\"fingerprint\":");
		tp_chaine(&t, a->fp);
		tp_ajout(&t, ",\"key\":");
		tp_chaine(&t, a->cle);
		tp_ajout(&t, ",\"pairedAt\":");
		tp_chaine(&t, a->date);
		tp_ajout(&t, "}");
	}
	tp_ajout(&t, "]");
	char ch[700], tmp[720];
	chemin_pairs(ch, sizeof ch);
	snprintf(tmp, sizeof tmp, "%s.tmp", ch);
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd >= 0) {
		ssize_t w = write(fd, t.d, t.n);
		close(fd);
		if (w == (ssize_t)t.n)
			rename(tmp, ch);
	}
	tp_liberer(&t);
}

static struct appareil *pair_par_id(const char *id)
{
	for (int i = 0; i < C.npairs; i++)
		if (!strcmp(C.pairs[i].id, id))
			return &C.pairs[i];
	return NULL;
}

bool coeur_associe(const char *id, const char *fp)
{
	struct appareil *a = pair_par_id(id);
	return a && (!fp || !fp[0] || !strcmp(a->fp, fp));
}

/* verrou pris */
static void pair_ajouter(const char *id, const char *nom, const char *fp, const char *cle)
{
	struct appareil *a = pair_par_id(id);
	if (!a) {
		if (C.npairs >= MAX_PAIRS)
			return;
		a = &C.pairs[C.npairs++];
	}
	snprintf(a->id, sizeof a->id, "%s", id);
	snprintf(a->nom, sizeof a->nom, "%s", nom);
	snprintf(a->fp, sizeof a->fp, "%s", fp);
	snprintf(a->cle, sizeof a->cle, "%s", cle);
	time_t t = time(NULL);
	struct tm tm;
	localtime_r(&t, &tm);
	strftime(a->date, sizeof a->date, "%Y-%m-%dT%H:%M:%S", &tm);
	pairs_enregistrer();
	coeur_reveiller();
}

void coeur_oublier(const char *id)
{
	pthread_mutex_lock(&C.m);
	for (int i = 0; i < C.npairs; i++)
		if (!strcmp(C.pairs[i].id, id)) {
			C.pairs[i] = C.pairs[--C.npairs];
			pairs_enregistrer();
			break;
		}
	pthread_mutex_unlock(&C.m);
	coeur_reveiller();
}

static bool egal_constant(const char *a, const char *b)
{
	size_t la = strlen(a), lb = strlen(b);
	if (la != lb)
		return false;
	unsigned d = 0;
	for (size_t i = 0; i < la; i++)
		d |= (unsigned char)a[i] ^ (unsigned char)b[i];
	return d == 0;
}

/* appareil associé à l'origine de la requête (copie), ou faux */
static bool appelant(const struct entetes *h, struct appareil *out)
{
	const char *id = http_entete(h, "x-plume-device"), *cle = http_entete(h, "x-plume-key");
	if (!id || !cle)
		return false;
	pthread_mutex_lock(&C.m);
	struct appareil *a = pair_par_id(id);
	bool ok = a && egal_constant(a->cle, cle);
	if (ok)
		*out = *a;
	pthread_mutex_unlock(&C.m);
	return ok;
}

/* ----------------------------------------------------------------- adresses */

void coeur_adresses(char *out, size_t cap)
{
	out[0] = '\0';
	struct ifaddrs *ifs, *i;
	if (getifaddrs(&ifs))
		return;
	/* le réseau de la maison d'abord (192.168…), les autres ensuite */
	for (int passe = 0; passe < 2; passe++)
		for (i = ifs; i; i = i->ifa_next) {
			if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || (i->ifa_flags & IFF_LOOPBACK))
				continue;
			char a[INET_ADDRSTRLEN];
			inet_ntop(AF_INET, &((struct sockaddr_in *)i->ifa_addr)->sin_addr, a, sizeof a);
			bool maison = !strncmp(a, "192.168.", 8);
			if (maison != (passe == 0) || !strncmp(a, "172.17.", 7)) /* Docker : inutile */
				continue;
			size_t n = strlen(out);
			snprintf(out + n, cap - n, "%s%s", n ? "," : "", a);
		}
	freeifaddrs(ifs);
}

/* ------------------------------------------------------- dossier de réception */

static void dossier_recus(void)
{
	char d[700] = "";
	FILE *p = popen("xdg-user-dir DOWNLOAD 2>/dev/null", "r");
	if (p) {
		if (fgets(d, sizeof d, p))
			d[strcspn(d, "\n")] = '\0';
		pclose(p);
	}
	const char *home = getenv("HOME");
	if (!d[0] || (home && !strcmp(d, home))) {
		snprintf(d, sizeof d, "%s/Téléchargements", home ? home : "/tmp");
		struct stat sb;
		if (stat(d, &sb) != 0)
			snprintf(d, sizeof d, "%s/Downloads", home ? home : "/tmp");
	}
	snprintf(C.recus, sizeof C.recus, "%s/PlumeTransfert", d);
}

int creer_dossiers(const char *chemin)
{
	char t[1100];
	snprintf(t, sizeof t, "%s", chemin);
	for (char *p = t + 1; *p; p++)
		if (*p == '/') {
			*p = '\0';
			mkdir(t, 0755);
			*p = '/';
		}
	return mkdir(t, 0755) == 0 || errno == EEXIST ? 0 : -1;
}

static void partiel(char *out, size_t cap, const char *tid, const char *ext)
{
	snprintf(out, cap, "%s/.plume-partiel/%s.%s", C.recus, tid, ext);
}

long long longueur(const char *chemin)
{
	struct stat sb;
	return stat(chemin, &sb) == 0 ? (long long)sb.st_size : -1;
}

/* les fichiers partiels jamais repris au bout de 7 jours sont effacés */
static void nettoyer_partiels(void)
{
	char d[1100];
	snprintf(d, sizeof d, "%s/.plume-partiel", C.recus);
	DIR *r = opendir(d);
	if (!r)
		return;
	time_t limite = time(NULL) - 7 * 86400;
	struct dirent *e;
	while ((e = readdir(r))) {
		if (e->d_name[0] == '.')
			continue;
		char f[1400];
		snprintf(f, sizeof f, "%s/%s", d, e->d_name);
		struct stat sb;
		if (stat(f, &sb) == 0 && S_ISREG(sb.st_mode) && sb.st_mtime < limite)
			unlink(f);
	}
	closedir(r);
}

/* chemin relatif sûr (« Photos/2024/a.jpg ») : « .. » ou un chemin absolu ne sortent pas du dossier */
void nettoyer_nom(const char *in, char *out, size_t cap)
{
	size_t k = 0;
	int parts = 0;
	const char *p = in;
	while (*p && parts < 64) {
		while (*p == '/' || *p == '\\')
			p++;
		const char *d = p;
		while (*p && *p != '/' && *p != '\\')
			p++;
		char morceau[300];
		size_t m = 0;
		for (const char *c = d; c < p && m < sizeof morceau - 1; c++)
			morceau[m++] = strchr("<>:\"|?*", *c) || (unsigned char)*c < 0x20 ? '_' : *c;
		morceau[m] = '\0';
		/* espaces au début et à la fin retirés */
		char *s = morceau;
		while (*s == ' ')
			s++;
		size_t l = strlen(s);
		while (l && s[l - 1] == ' ')
			s[--l] = '\0';
		if (!l || !strcmp(s, ".") || !strcmp(s, ".."))
			continue;
		if (!parts && !strncmp(s, ".plume-partiel", 14))
			s = "fichier";
		k += snprintf(out + k, k < cap ? cap - k : 0, "%s%s", parts ? "/" : "", s);
		parts++;
	}
	if (!parts)
		snprintf(out, cap, "fichier");
}

/* emplacement libre : « film.mkv » → « film (1).mkv » ; crée les dossiers */
void cible(const char *rel, char *out, size_t cap)
{
	char dir[1100];
	const char *nom = strrchr(rel, '/');
	if (nom) {
		snprintf(dir, sizeof dir, "%s/%.*s", C.recus, (int)(nom - rel), rel);
		nom++;
	} else {
		snprintf(dir, sizeof dir, "%s", C.recus);
		nom = rel;
	}
	creer_dossiers(dir);
	const char *pt = strrchr(nom, '.');
	int lb = pt && pt != nom ? (int)(pt - nom) : (int)strlen(nom);
	const char *ext = pt && pt != nom ? pt : "";
	snprintf(out, cap, "%s/%s", dir, nom);
	for (int i = 1; longueur(out) >= 0 || access(out, F_OK) == 0; i++)
		snprintf(out, cap, "%s/%.*s (%d)%s", dir, lb, nom, i, ext);
}

/* -------------------------------------------------------- empreintes en cours */

#define MAX_HACHES 32
static struct { char tid[17]; struct xxh64 h; bool pris; double t; } haches[MAX_HACHES];

/* verrou pris */
static void hache_garder(const char *tid, const struct xxh64 *h)
{
	int libre = -1, vieux = 0;
	for (int i = 0; i < MAX_HACHES; i++) {
		if (haches[i].pris && !strcmp(haches[i].tid, tid)) {
			libre = i;
			break;
		}
		if (!haches[i].pris && libre < 0)
			libre = i;
		if (haches[i].t < haches[vieux].t)
			vieux = i;
	}
	if (libre < 0)
		libre = vieux;
	snprintf(haches[libre].tid, sizeof haches[0].tid, "%s", tid);
	haches[libre].h = *h;
	haches[libre].pris = true;
	haches[libre].t = coeur_horloge();
}

static void hache_oublier(const char *tid)
{
	for (int i = 0; i < MAX_HACHES; i++)
		if (haches[i].pris && !strcmp(haches[i].tid, tid))
			haches[i].pris = false;
}

static struct reception *rec_trouver(const char *tid);

/* empreinte des n premiers octets du fichier partiel : en mémoire si possible, sinon relue */
static int hache_pour(const char *tid, long long n, struct xxh64 *out)
{
	pthread_mutex_lock(&C.m);
	for (int i = 0; i < MAX_HACHES; i++)
		if (haches[i].pris && !strcmp(haches[i].tid, tid) && (long long)haches[i].h.total == n) {
			*out = haches[i].h;
			pthread_mutex_unlock(&C.m);
			return 0;
		}
	struct reception *r = rec_trouver(tid);
	if (r)
		r->verif = true;
	pthread_mutex_unlock(&C.m);
	coeur_reveiller();
	xxh64_init(out);
	char ch[1200];
	partiel(ch, sizeof ch, tid, "part");
	int fd = open(ch, O_RDONLY | O_CLOEXEC);
	static __thread char buf[1 << 20];
	long long reste = n;
	while (fd >= 0 && reste > 0) {
		ssize_t k = read(fd, buf, reste < (long long)sizeof buf ? reste : (long long)sizeof buf);
		if (k <= 0)
			break;
		xxh64_add(out, buf, k);
		reste -= k;
	}
	if (fd >= 0)
		close(fd);
	pthread_mutex_lock(&C.m);
	if ((r = rec_trouver(tid)))
		r->verif = false;
	if (!reste)
		hache_garder(tid, out);
	pthread_mutex_unlock(&C.m);
	coeur_reveiller();
	return reste ? -1 : 0;
}

/* ------------------------------------------------------------- réceptions */

static struct reception *rec_trouver(const char *tid)
{
	for (int i = 0; i < C.nrec; i++)
		if (!strcmp(C.rec[i].tid, tid))
			return &C.rec[i];
	return NULL;
}

/* verrou pris : la réception de ce tid (créée, la plus récente en tête de liste) */
struct reception *rec_pour(const char *tid, const char *nom, long long total, const char *de)
{
	struct reception *r = rec_trouver(tid);
	if (r && r->total == total && !strcmp(r->nom, nom))
		return r;
	if (!r) {
		if (C.nrec == MAX_RECEPTIONS)
			C.nrec--;
		memmove(&C.rec[1], &C.rec[0], C.nrec * sizeof C.rec[0]);
		C.nrec++;
		r = &C.rec[0];
	}
	memset(r, 0, sizeof *r);
	snprintf(r->tid, sizeof r->tid, "%s", tid);
	snprintf(r->nom, sizeof r->nom, "%s", nom);
	snprintf(r->de, sizeof r->de, "%s", de);
	r->total = total;
	r->debut = coeur_horloge();
	return r;
}

/* un seul envoi à la fois par transfert : le nouveau remplace une connexion restée bloquée */
#define MAX_ACTIFS 32
static struct { char tid[17]; int fd; bool pris; } actifs[MAX_ACTIFS];

static void actif_remplacer(const char *tid)
{
	pthread_mutex_lock(&C.m);
	for (int i = 0; i < MAX_ACTIFS; i++)
		if (actifs[i].pris && !strcmp(actifs[i].tid, tid))
			shutdown(actifs[i].fd, SHUT_RDWR);
	/* on attend (5 s au plus) que l'ancienne connexion ait lâché le fichier */
	for (int essai = 0; essai < 50; essai++) {
		bool encore = false;
		for (int i = 0; i < MAX_ACTIFS; i++)
			encore |= actifs[i].pris && !strcmp(actifs[i].tid, tid);
		if (!encore)
			break;
		struct timespec ts;
		clock_gettime(CLOCK_REALTIME, &ts);
		ts.tv_nsec += 100 * 1000000;
		if (ts.tv_nsec >= 1000000000)
			ts.tv_sec++, ts.tv_nsec -= 1000000000;
		pthread_cond_timedwait(&C.cond, &C.m, &ts);
	}
	pthread_mutex_unlock(&C.m);
}

static int actif_prendre(const char *tid, int fd)
{
	pthread_mutex_lock(&C.m);
	int k = -1;
	for (int i = 0; i < MAX_ACTIFS && k < 0; i++)
		if (!actifs[i].pris)
			k = i;
	if (k >= 0) {
		snprintf(actifs[k].tid, sizeof actifs[k].tid, "%s", tid);
		actifs[k].fd = fd;
		actifs[k].pris = true;
	}
	pthread_mutex_unlock(&C.m);
	return k;
}

static void actif_rendre(int k)
{
	if (k < 0)
		return;
	pthread_mutex_lock(&C.m);
	actifs[k].pris = false;
	pthread_cond_broadcast(&C.cond);
	pthread_mutex_unlock(&C.m);
}

static void repondre(struct cnx *c, int statut, struct tampon *t)
{
	http_repondre(c, statut, t->d ? t->d : "{}");
	tp_liberer(t);
}

static void repondre_erreur(struct cnx *c, int statut, const char *msg)
{
	struct tampon t = { 0 };
	tp_ajout(&t, "{\"error\":");
	tp_chaine(&t, msg);
	tp_ajout(&t, "}");
	repondre(c, statut, &t);
}

static void repondre_offset(struct cnx *c, int statut, long long o)
{
	char j[64];
	snprintf(j, sizeof j, "{\"offset\":%lld}", o);
	http_repondre(c, statut, j);
}

static char *lire_petit_fichier(const char *ch)
{
	FILE *f = fopen(ch, "r");
	if (!f)
		return NULL;
	char *d = calloc(1, 8192);
	if (d)
		fread(d, 1, 8191, f);
	fclose(f);
	return d;
}

static void ecrire_petit_fichier(const char *ch, const char *d)
{
	FILE *f = fopen(ch, "w");
	if (f) {
		fputs(d, f);
		fclose(f);
	}
}

static void vider(struct corps *b)
{
	char poubelle[4096];
	for (int i = 0; i < 64 && corps_lire(b, poubelle, sizeof poubelle) > 0; i++)
		;
}

static void get_offset(struct cnx *c, const char *tid)
{
	actif_remplacer(tid);
	char part[1200];
	partiel(part, sizeof part, tid, "part");
	long long o = longueur(part);
	if (o < 0) {
		/* déjà reçu en entier (et toujours là) : l'expéditeur peut passer au suivant */
		char fin[1200];
		partiel(fin, sizeof fin, tid, "termine");
		char *d = lire_petit_fichier(fin);
		struct json *j = json_lire(d);
		const char *ch = json_texte(j, "path");
		long long taille;
		if (ch && json_entier(j, "size", &taille) && longueur(ch) == taille) {
			struct tampon t = { 0 };
			tp_ajout(&t, "{\"offset\":0,\"done\":true,\"path\":");
			tp_chaine(&t, ch);
			tp_ajout(&t, "}");
			json_liberer(j);
			free(d);
			repondre(c, 200, &t);
			return;
		}
		json_liberer(j);
		free(d);
		o = 0;
	}
	/* l'empreinte est préparée avant de répondre : l'expéditeur attend sans croire la connexion bloquée */
	struct xxh64 h;
	if (o > 0)
		hache_pour(tid, o, &h);
	repondre_offset(c, 200, o);
}

static void reinitialiser(const char *tid)
{
	char ch[1200];
	pthread_mutex_lock(&C.m);
	hache_oublier(tid);
	pthread_mutex_unlock(&C.m);
	partiel(ch, sizeof ch, tid, "part");
	unlink(ch);
	partiel(ch, sizeof ch, tid, "json");
	unlink(ch);
}

static void put_upload(struct cnx *c, struct entetes *h, struct corps *b, const char *tid, const struct appareil *de)
{
	const char *nom_brut = http_entete(h, "x-plume-name"), *taille_s = http_entete(h, "x-plume-size");
	char os[32];
	long long taille = taille_s ? strtoll(taille_s, NULL, 10) : -1, offset = -1;
	if (!requete_param(h->requete, "offset", os, sizeof os))
		offset = strtoll(os, NULL, 10);
	if (!nom_brut || taille < 0 || offset < 0 || offset > taille || h->morceaux || h->longueur != taille - offset) {
		repondre_erreur(c, 400, "requête invalide");
		return;
	}
	char brut[1024], nom[512];
	snprintf(brut, sizeof brut, "%s", nom_brut);
	url_decoder(brut);
	nettoyer_nom(brut, nom, sizeof nom);
	const char *to = http_entete(h, "x-plume-to");
	if (to && strcmp(to, C.moi.id)) {
		repondre_erreur(c, 400, "Destinataire inconnu.");
		return;
	}

	actif_remplacer(tid);
	int ka = actif_prendre(tid, c->fd);

	/* fichier différent sous le même identifiant : on repart de zéro */
	char meta[1200], part[1200];
	partiel(meta, sizeof meta, tid, "json");
	partiel(part, sizeof part, tid, "part");
	char *m = lire_petit_fichier(meta);
	if (m) {
		struct json *j = json_lire(m);
		long long ms;
		const char *mn = json_texte(j, "name"), *mf = json_texte(j, "from");
		if (!j || !json_entier(j, "size", &ms) || ms != taille || !mn || strcmp(mn, nom) || !mf ||
		    strcmp(mf, de->id) || json_texte(j, "to"))
			reinitialiser(tid);
		json_liberer(j);
		free(m);
	}
	if (longueur(meta) < 0) {
		struct tampon t = { 0 };
		tp_ajout(&t, "{\"name\":");
		tp_chaine(&t, nom);
		tp_ajout(&t, ",\"size\":%lld,\"from\":", taille);
		tp_chaine(&t, de->id);
		tp_ajout(&t, ",\"to\":null}");
		ecrire_petit_fichier(meta, t.d);
		tp_liberer(&t);
	}
	long long actuel = longueur(part);
	if (actuel < 0)
		actuel = 0;
	if (actuel != offset) {
		actif_rendre(ka);
		repondre_offset(c, 409, actuel);
		return;
	}

	pthread_mutex_lock(&C.m);
	struct reception *r = rec_pour(tid, nom, taille, de->nom);
	r->recu = actuel;
	r->erreur[0] = '\0';
	r->fini = false;
	pthread_mutex_unlock(&C.m);
	coeur_reveiller();

	struct xxh64 hh;
	hache_pour(tid, actuel, &hh);
	int fd = open(part, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
	if (fd < 0) {
		actif_rendre(ka);
		repondre_erreur(c, 500, "écriture impossible");
		return;
	}
	cnx_delai(c, 30); /* 30 s sans aucune donnée : abandon (l'expéditeur reprendra) */
	static __thread char buf[1 << 18];
	long long recu = actuel;
	double dernier = 0;
	bool ok = true;
	while (recu < taille) {
		ssize_t k = corps_lire(b, buf, sizeof buf);
		if (k <= 0 || write(fd, buf, k) != k) {
			ok = false;
			break;
		}
		xxh64_add(&hh, buf, k);
		recu += k;
		double t = coeur_horloge();
		if (t - dernier > 0.1) {
			dernier = t;
			pthread_mutex_lock(&C.m);
			if ((r = rec_trouver(tid)))
				r->recu = recu, r->maj = t;
			pthread_mutex_unlock(&C.m);
			coeur_reveiller();
		}
	}
	close(fd);
	pthread_mutex_lock(&C.m);
	if ((long long)hh.total == longueur(part))
		hache_garder(tid, &hh);
	if ((r = rec_trouver(tid))) {
		r->recu = recu;
		if (!ok)
			snprintf(r->erreur, sizeof r->erreur, "Interrompu, en attente de reprise…");
	}
	pthread_mutex_unlock(&C.m);
	actif_rendre(ka);
	coeur_reveiller();
	if (ok)
		repondre_offset(c, 200, recu);
	else
		repondre_erreur(c, 500, "interrompu");
}

static void post_finish(struct cnx *c, struct corps *b, const char *tid, const struct appareil *de)
{
	char *d = corps_tout(b, 64 * 1024);
	struct json *j = json_lire(d);
	free(d);
	char hache[32] = "";
	const char *hs = json_texte(j, "hash");
	if (hs)
		snprintf(hache, sizeof hache, "%s", hs);
	json_liberer(j);
	char meta[1200], part[1200];
	partiel(meta, sizeof meta, tid, "json");
	partiel(part, sizeof part, tid, "part");
	char *m = lire_petit_fichier(meta);
	if (!hache[0] || !m) {
		free(m);
		repondre_erreur(c, 400, "requête invalide");
		return;
	}
	j = json_lire(m);
	free(m);
	char nom[512] = "";
	long long taille = -1;
	const char *mn = json_texte(j, "name"), *mf = json_texte(j, "from");
	snprintf(nom, sizeof nom, "%s", mn ? mn : "fichier");
	json_entier(j, "size", &taille);
	bool sien = mf && !strcmp(mf, de->id);
	json_liberer(j);
	if (!sien) {
		repondre_erreur(c, 403, "transfert d'un autre appareil");
		return;
	}
	long long l = longueur(part);
	if (l < 0)
		l = 0;
	if (l != taille) {
		repondre_offset(c, 409, l);
		return;
	}
	pthread_mutex_lock(&C.m);
	struct reception *r = rec_pour(tid, nom, taille, de->nom);
	r->recu = l;
	pthread_mutex_unlock(&C.m);

	struct xxh64 hh;
	char calc[17] = "";
	if (hache_pour(tid, l, &hh) == 0)
		xxh64_hex(&hh, calc);
	if (strcmp(calc, hache)) {
		reinitialiser(tid);
		pthread_mutex_lock(&C.m);
		if ((r = rec_trouver(tid))) {
			r->recu = 0;
			snprintf(r->erreur, sizeof r->erreur, "Empreinte différente, le fichier va être renvoyé");
		}
		pthread_mutex_unlock(&C.m);
		coeur_reveiller();
		repondre_erreur(c, 422, "hash");
		return;
	}
	char dest[1400];
	cible(nom, dest, sizeof dest);
	if (rename(part, dest) != 0) {
		repondre_erreur(c, 500, "rangement impossible");
		return;
	}
	unlink(meta);
	char fin[1200];
	partiel(fin, sizeof fin, tid, "termine");
	struct tampon t = { 0 };
	tp_ajout(&t, "{\"path\":");
	tp_chaine(&t, dest);
	tp_ajout(&t, ",\"size\":%lld}", taille);
	ecrire_petit_fichier(fin, t.d);
	tp_liberer(&t);

	pthread_mutex_lock(&C.m);
	hache_oublier(tid);
	if ((r = rec_trouver(tid))) {
		r->fini = true;
		r->erreur[0] = '\0';
		snprintf(r->chemin, sizeof r->chemin, "%s", dest);
		r->maj = coeur_horloge();
	}
	pthread_mutex_unlock(&C.m);
	coeur_reveiller();
	char msg[700];
	const char *base = strrchr(nom, '/');
	snprintf(msg, sizeof msg, "%s (de %s)", base ? base + 1 : nom, de->nom);
	notifier("Fichier reçu", msg);

	tp_ajout(&t, "{\"path\":");
	tp_chaine(&t, dest);
	tp_ajout(&t, "}");
	repondre(c, 200, &t);
}

/* ---------------------------------------------------- association (serveur) */

static struct {
	bool actif;
	char sid[33], id[17], nom[64], fp[65], engagement[65], nonce[65];
	double debut;
	bool demande;      /* code montré à l'utilisateur */
	unsigned num_dlg;  /* la demande montrée à l'utilisateur pour cette session */
} S;

static void moi_json(struct tampon *t)
{
	tp_ajout(t, "\"id\":");
	tp_chaine(t, C.moi.id);
	tp_ajout(t, ",\"name\":");
	tp_chaine(t, C.moi.nom);
	tp_ajout(t, ",\"fp\":");
	tp_chaine(t, C.moi.fp);
}

/* identité annoncée : l'identifiant doit dériver de l'empreinte */
static bool pair_annonce(struct json *j, char id[17], char nom[64], char fp[65])
{
	const char *i = json_texte(j, "id"), *n = json_texte(j, "name"), *f = json_texte(j, "fp");
	if (!i || !n || !f || strlen(f) != 64 || strspn(f, "0123456789abcdef") != 64 || strncmp(f, i, 16) ||
	    strlen(i) != 16 || !strcmp(i, C.moi.id))
		return false;
	snprintf(id, 17, "%s", i);
	snprintf(fp, 65, "%s", f);
	while (*n == ' ')
		n++;
	snprintf(nom, 61, "%s", *n ? n : i);
	size_t l = strlen(nom);
	while (l && nom[l - 1] == ' ')
		nom[--l] = '\0';
	return true;
}

static void code_sas(const char *fpr, const char *fps, const char *ns, const char *nr, char out[8])
{
	char t[400];
	int n = snprintf(t, sizeof t, "plume-sas|%s|%s|%s|%s", fpr, fps, ns, nr);
	unsigned char h[32];
	unsigned l;
	EVP_Digest(t, n, h, &l, EVP_sha256(), NULL);
	unsigned v = (((unsigned)h[0] << 24) | (h[1] << 16) | (h[2] << 8) | h[3]) % 1000000;
	snprintf(out, 8, "%03u %03u", v / 1000, v % 1000);
}

static void engagement(const char *nonce, char out[65])
{
	char t[200];
	int n = snprintf(t, sizeof t, "plume-commit|%s", nonce);
	sha256_hex(t, n, out);
}

/* verrou pris : la demande montrée à l'utilisateur se ferme (refusée si pas de réponse) */
static void fermer_demande(void)
{
	if (C.dlg.type == D_DEMANDE) {
		if (C.dlg.reponse < 0)
			C.dlg.reponse = 0;
		C.dlg.type = D_AUCUNE;
		pthread_cond_broadcast(&C.cond);
		coeur_reveiller();
	}
}

static bool session_valide(struct json *j)
{
	const char *sid = json_texte(j, "sid");
	return S.actif && coeur_horloge() - S.debut < 180 && sid && !strcmp(sid, S.sid);
}

static void associer(struct cnx *c, const char *action, struct corps *b)
{
	char *d = corps_tout(b, 64 * 1024);
	struct json *j = json_lire(d);
	free(d);
	if (!j || j->type != J_OBJ) {
		json_liberer(j);
		repondre_erreur(c, 400, "requête invalide");
		return;
	}
	struct tampon t = { 0 };
	char id[17], nom[64], fp[65];
	pthread_mutex_lock(&C.m);
	if (!strcmp(action, "start")) {
		const char *eng = json_texte(j, "commit");
		if (!pair_annonce(j, id, nom, fp) || !eng) {
			pthread_mutex_unlock(&C.m);
			repondre_erreur(c, 400, "requête invalide");
			goto fin;
		}
		if (S.actif && coeur_horloge() - S.debut < 180 && strcmp(S.id, id)) {
			pthread_mutex_unlock(&C.m);
			repondre_erreur(c, 409, "Une autre association est déjà en cours.");
			goto fin;
		}
		fermer_demande();
		memset(&S, 0, sizeof S);
		S.actif = true;
		S.debut = coeur_horloge();
		hasard_hex(16, S.sid);
		hasard_hex(32, S.nonce);
		snprintf(S.id, sizeof S.id, "%s", id);
		snprintf(S.nom, sizeof S.nom, "%s", nom);
		snprintf(S.fp, sizeof S.fp, "%s", fp);
		snprintf(S.engagement, sizeof S.engagement, "%.64s", eng);
		tp_ajout(&t, "{\"sid\":\"%s\",\"nonce\":\"%s\",", S.sid, S.nonce);
		moi_json(&t);
		tp_ajout(&t, "}");
		pthread_mutex_unlock(&C.m);
		repondre(c, 200, &t);
	} else if (!strcmp(action, "reveal")) {
		const char *nonce = json_texte(j, "nonce");
		if (!session_valide(j) || !nonce || S.demande) {
			pthread_mutex_unlock(&C.m);
			repondre_erreur(c, 410, "Association expirée, recommence.");
			goto fin;
		}
		char e[65];
		engagement(nonce, e);
		if (strcmp(e, S.engagement)) {
			S.actif = false;
			pthread_mutex_unlock(&C.m);
			repondre_erreur(c, 400, "Engagement invalide.");
			goto fin;
		}
		S.demande = true;
		memset(&C.dlg, 0, sizeof C.dlg);
		C.dlg.type = D_DEMANDE;
		C.dlg.num++;
		S.num_dlg = C.dlg.num;
		C.dlg.reponse = -1;
		snprintf(C.dlg.nom, sizeof C.dlg.nom, "%s", S.nom);
		code_sas(C.moi.fp, S.fp, nonce, S.nonce, C.dlg.code);
		char msg[160];
		snprintf(msg, sizeof msg, "« %s » veut s'associer. Code : %s", S.nom, C.dlg.code);
		pthread_mutex_unlock(&C.m);
		coeur_reveiller();
		montrer_fenetre();
		notifier("Demande d'association", msg);
		http_repondre(c, 200, "{}");
	} else if (!strcmp(action, "confirm")) {
		/* l'utilisateur a peut-être déjà répondu (avant que l'autre appareil confirme) : la réponse
		 * est gardée dans C.dlg tant qu'aucune autre demande ne l'a remplacée */
		if (!session_valide(j) || !S.demande || C.dlg.num != S.num_dlg) {
			pthread_mutex_unlock(&C.m);
			repondre_erreur(c, 410, "Association expirée, recommence.");
			goto fin;
		}
		/* on attend la décision de l'utilisateur (2 min au plus, comme l'appli) */
		unsigned num = S.num_dlg;
		struct timespec ts;
		clock_gettime(CLOCK_REALTIME, &ts);
		ts.tv_sec += 120;
		while (C.dlg.num == num && C.dlg.reponse < 0)
			if (pthread_cond_timedwait(&C.cond, &C.m, &ts) == ETIMEDOUT)
				break;
		bool oui = C.dlg.num == num && C.dlg.reponse == 1;
		if (C.dlg.num == num)
			C.dlg.type = D_AUCUNE;
		char sid_id[17], sid_nom[64], sid_fp[65];
		snprintf(sid_id, sizeof sid_id, "%s", S.id);
		snprintf(sid_nom, sizeof sid_nom, "%s", S.nom);
		snprintf(sid_fp, sizeof sid_fp, "%s", S.fp);
		S.actif = false;
		if (!oui) {
			pthread_mutex_unlock(&C.m);
			coeur_reveiller();
			http_repondre(c, 200, "{\"accepted\":false}");
			goto fin;
		}
		char cle[65];
		hasard_hex(32, cle);
		pair_ajouter(sid_id, sid_nom, sid_fp, cle);
		coeur_annoncer("« %s » est associé ✓", sid_nom);
		pthread_mutex_unlock(&C.m);
		tp_ajout(&t, "{\"accepted\":true,\"key\":\"%s\"}", cle);
		repondre(c, 200, &t);
	} else if (!strcmp(action, "cancel")) {
		if (session_valide(j)) {
			fermer_demande();
			S.actif = false;
		}
		pthread_mutex_unlock(&C.m);
		http_repondre(c, 200, "{}");
	} else if (!strcmp(action, "qr")) {
		const char *jeton = json_texte(j, "token");
		bool valide = pair_annonce(j, id, nom, fp) && jeton && C.jeton_qr[0] && !strcmp(jeton, C.jeton_qr) &&
			      coeur_horloge() < C.jeton_fin;
		if (!valide) {
			pthread_mutex_unlock(&C.m);
			repondre_erreur(c, 403, "QR code ou invitation expiré, déjà utilisé ou invalide.");
			goto fin;
		}
		C.jeton_qr[0] = '\0'; /* usage unique */
		char cle[65];
		hasard_hex(32, cle);
		pair_ajouter(id, nom, fp, cle);
		coeur_annoncer("« %s » est associé ✓", nom);
		tp_ajout(&t, "{\"key\":\"%s\",", cle);
		moi_json(&t);
		tp_ajout(&t, "}");
		pthread_mutex_unlock(&C.m);
		repondre(c, 200, &t);
	} else {
		pthread_mutex_unlock(&C.m);
		repondre_erreur(c, 404, "introuvable");
	}
fin:
	json_liberer(j);
	tp_liberer(&t);
}

int coeur_lien_qr(char *out, size_t cap)
{
	char hotes[300], h[400], n[200];
	coeur_adresses(hotes, sizeof hotes);
	if (!hotes[0])
		return -1;
	pthread_mutex_lock(&C.m);
	hasard_hex(16, C.jeton_qr);
	C.jeton_fin = coeur_horloge() + 600;
	url_coder(hotes, h, sizeof h);
	url_coder(C.moi.nom, n, sizeof n);
	snprintf(out, cap, "plume://pair?h=%s&p=%d&fp=%s&t=%s&n=%s", h, PT_PORT, C.moi.fp, C.jeton_qr, n);
	pthread_mutex_unlock(&C.m);
	return 0;
}

/* ------------------------------------------------------------- le serveur */

static SSL_CTX *ctx_serveur;

static void *connexion(void *arg)
{
	struct cnx *c = arg;
	cnx_delai(c, 30);
	c->ssl = SSL_new(ctx_serveur);
	SSL_set_fd(c->ssl, c->fd);
	struct entetes h;
	if (SSL_accept(c->ssl) != 1 || http_lire_requete(c, &h) < 0)
		goto fin;
	struct corps b;
	corps_ouvrir(&b, c, &h, false);

	/* morceaux du chemin : « /transfers/abc/finish » → transfers, abc, finish */
	char ch[1024], *seg[4] = { 0 };
	int ns = 0;
	snprintf(ch, sizeof ch, "%s", h.chemin);
	for (char *s = strtok(ch, "/"); s && ns < 4; s = strtok(NULL, "/"))
		seg[ns++] = s;

	struct appareil de;
	if (!strcmp(h.methode, "GET") && ns == 1 && !strcmp(seg[0], "ping")) {
		struct tampon t = { 0 };
		bool connu = appelant(&h, &de);
		tp_ajout(&t, "{\"app\":\"%s\",\"v\":%d,", PT_APP, PT_VERSION);
		moi_json(&t);
		tp_ajout(&t, ",\"paired\":%s,\"role\":\"device\"}", connu ? "true" : "false");
		repondre(c, 200, &t);
	} else if (ns == 2 && !strcmp(seg[0], "pair")) {
		if (strcmp(h.methode, "POST"))
			repondre_erreur(c, 404, "introuvable");
		else
			associer(c, seg[1], &b);
	} else if (ns >= 2 && !strcmp(seg[0], "transfers") && strlen(seg[1]) == 16 &&
		   strspn(seg[1], "0123456789abcdef") == 16) {
		if (!appelant(&h, &de)) {
			vider(&b);
			repondre_erreur(c, 401, "Cet appareil n'est pas associé.");
		} else if (!strcmp(h.methode, "GET") && ns == 2) {
			get_offset(c, seg[1]);
		} else if (!strcmp(h.methode, "PUT") && ns == 2) {
			put_upload(c, &h, &b, seg[1], &de);
		} else if (!strcmp(h.methode, "POST") && ns == 3 && !strcmp(seg[2], "finish")) {
			post_finish(c, &b, seg[1], &de);
		} else {
			repondre_erreur(c, 404, "introuvable");
		}
	} else {
		repondre_erreur(c, 404, "introuvable");
	}
fin:
	cnx_fermer(c);
	free(c);
	return NULL;
}

static void *serveur(void *arg)
{
	int s = (int)(intptr_t)arg;
	for (;;) {
		int fd = accept4(s, NULL, NULL, SOCK_CLOEXEC);
		if (fd < 0) {
			if (errno == EINTR || errno == ECONNABORTED || errno == EMFILE)
				continue;
			break;
		}
		struct cnx *c = calloc(1, sizeof *c);
		if (!c) {
			close(fd);
			continue;
		}
		c->fd = fd;
		pthread_t t;
		pthread_attr_t at;
		pthread_attr_init(&at);
		pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
		if (pthread_create(&t, &at, connexion, c)) {
			close(fd);
			free(c);
		}
		pthread_attr_destroy(&at);
	}
	return NULL;
}

/* ---------------------------------------------------------------- découverte */

static int sudp = -1;

static void udp_envoyer(const char *msg)
{
	if (sudp < 0)
		return;
	char cibles[16][INET_ADDRSTRLEN];
	int n = 0;
	snprintf(cibles[n++], INET_ADDRSTRLEN, "%s", PT_GROUPE);
	snprintf(cibles[n++], INET_ADDRSTRLEN, "255.255.255.255");
	/* broadcast dirigé par interface (masque /24 supposé, comme l'appli) */
	struct ifaddrs *ifs;
	if (!getifaddrs(&ifs)) {
		for (struct ifaddrs *i = ifs; i && n < 16; i = i->ifa_next) {
			if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || (i->ifa_flags & IFF_LOOPBACK))
				continue;
			unsigned char *o = (unsigned char *)&((struct sockaddr_in *)i->ifa_addr)->sin_addr;
			snprintf(cibles[n++], INET_ADDRSTRLEN, "%u.%u.%u.255", o[0], o[1], o[2]);
		}
		freeifaddrs(ifs);
	}
	for (int i = 0; i < n; i++) {
		struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(PT_PORT_UDP) };
		inet_pton(AF_INET, cibles[i], &a.sin_addr);
		sendto(sudp, msg, strlen(msg), 0, (struct sockaddr *)&a, sizeof a);
	}
}

static void message_udp(struct tampon *t, const char *type)
{
	tp_ajout(t, "{\"app\":\"%s\",\"v\":%d,\"id\":\"%s\",\"type\":\"%s\"", PT_APP, PT_VERSION, C.moi.id, type);
	if (!strcmp(type, "announce")) {
		tp_ajout(t, ",\"name\":");
		tp_chaine(t, C.moi.nom);
		tp_ajout(t, ",\"fp\":\"%s\",\"port\":%d", C.moi.fp, PT_PORT);
	}
	tp_ajout(t, "}");
}

static void annoncer(const char *type)
{
	struct tampon t = { 0 };
	message_udp(&t, type);
	udp_envoyer(t.d);
	tp_liberer(&t);
}

void coeur_actualiser(void)
{
	annoncer("query");
}

/* verrou pris */
static void vu_ajouter(const char *id, const char *nom, const char *fp, const char *hote, int port, bool manuel)
{
	struct vu *v = NULL;
	for (int i = 0; i < C.nvus; i++)
		if (!strcmp(C.vus[i].id, id))
			v = &C.vus[i];
	if (!v) {
		if (C.nvus >= MAX_VUS)
			return;
		v = &C.vus[C.nvus++];
		memset(v, 0, sizeof *v);
	}
	bool change = strcmp(v->nom, nom) || strcmp(v->hote, hote) || v->port != port;
	snprintf(v->id, sizeof v->id, "%s", id);
	snprintf(v->nom, sizeof v->nom, "%s", nom);
	snprintf(v->fp, sizeof v->fp, "%s", fp);
	snprintf(v->hote, sizeof v->hote, "%s", hote);
	v->port = port;
	v->quand = coeur_horloge();
	v->manuel |= manuel;
	if (change)
		coeur_reveiller();
}

static void *decouverte(void *arg)
{
	(void)arg;
	double prochaine = 0;
	char buf[4096];
	for (;;) {
		double t = coeur_horloge();
		if (t >= prochaine) {
			annoncer("announce");
			/* oubliés après 10 s sans annonce (sauf ceux ajoutés par leur adresse) */
			pthread_mutex_lock(&C.m);
			int k = 0;
			for (int i = 0; i < C.nvus; i++)
				if (C.vus[i].manuel || t - C.vus[i].quand < 10)
					C.vus[k++] = C.vus[i];
			if (k != C.nvus) {
				C.nvus = k;
				coeur_reveiller();
			}
			pthread_mutex_unlock(&C.m);
			prochaine = t + 3;
		}
		struct pollfd p = { sudp, POLLIN, 0 };
		if (poll(&p, 1, 1000) <= 0)
			continue;
		struct sockaddr_in de;
		socklen_t l = sizeof de;
		ssize_t n = recvfrom(sudp, buf, sizeof buf - 1, 0, (struct sockaddr *)&de, &l);
		if (n <= 0)
			continue;
		buf[n] = '\0';
		struct json *j = json_lire(buf);
		const char *app = json_texte(j, "app"), *id = json_texte(j, "id"), *type = json_texte(j, "type");
		if (!app || strcmp(app, PT_APP) || !id || !strcmp(id, C.moi.id) || !type) {
			json_liberer(j);
			continue;
		}
		if (!strcmp(type, "query")) {
			annoncer("announce");
		} else if (!strcmp(type, "announce")) {
			const char *nom = json_texte(j, "name"), *fp = json_texte(j, "fp");
			long long port;
			if (nom && fp && strlen(fp) == 64 && !strncmp(fp, id, 16) && strlen(id) == 16 &&
			    json_entier(j, "port", &port) && port > 0 && port < 65536) {
				char hote[INET_ADDRSTRLEN];
				inet_ntop(AF_INET, &de.sin_addr, hote, sizeof hote);
				pthread_mutex_lock(&C.m);
				vu_ajouter(id, nom, fp, hote, (int)port, false);
				pthread_mutex_unlock(&C.m);
			}
		} else if (!strcmp(type, "bye")) {
			pthread_mutex_lock(&C.m);
			for (int i = 0; i < C.nvus; i++)
				if (!strcmp(C.vus[i].id, id) && !C.vus[i].manuel) {
					C.vus[i] = C.vus[--C.nvus];
					coeur_reveiller();
					break;
				}
			pthread_mutex_unlock(&C.m);
		}
		json_liberer(j);
	}
	return NULL;
}

static int ouvrir_udp(void)
{
	int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (s < 0)
		return -1;
	int un = 1;
	setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &un, sizeof un);
	setsockopt(s, SOL_SOCKET, SO_BROADCAST, &un, sizeof un);
	unsigned char boucle = 1;
	setsockopt(s, IPPROTO_IP, IP_MULTICAST_LOOP, &boucle, sizeof boucle);
	struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(PT_PORT_UDP), .sin_addr.s_addr = INADDR_ANY };
	if (bind(s, (struct sockaddr *)&a, sizeof a) < 0) {
		close(s);
		return -1;
	}
	struct ifaddrs *ifs;
	bool rejoint = false;
	if (!getifaddrs(&ifs)) {
		for (struct ifaddrs *i = ifs; i; i = i->ifa_next) {
			if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET)
				continue;
			struct ip_mreq m = { .imr_interface = ((struct sockaddr_in *)i->ifa_addr)->sin_addr };
			inet_pton(AF_INET, PT_GROUPE, &m.imr_multiaddr);
			rejoint |= setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, &m, sizeof m) == 0;
		}
		freeifaddrs(ifs);
	}
	if (!rejoint) {
		struct ip_mreq m = { .imr_interface.s_addr = INADDR_ANY };
		inet_pton(AF_INET, PT_GROUPE, &m.imr_multiaddr);
		setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, &m, sizeof m);
	}
	return s;
}

/* ajouté par son adresse IP : on lui demande qui il est (GET /ping) */
static void *sonder(void *arg)
{
	char *hote = arg;
	struct cnx c;
	char fp[65];
	char *rep = NULL;
	int r = client_connecter(&c, hote, PT_PORT, NULL, fp, 4);
	int st = r == 0 ? client_json(&c, "GET", "/ping", NULL, NULL, 5, &rep) : -1;
	if (r == 0)
		cnx_fermer(&c);
	struct json *j = st == 200 ? json_lire(rep) : NULL;
	const char *app = json_texte(j, "app"), *nom = json_texte(j, "name"), *jfp = json_texte(j, "fp");
	pthread_mutex_lock(&C.m);
	if (app && !strcmp(app, PT_APP) && jfp && !strcmp(jfp, fp) && strncmp(fp, C.moi.id, 16)) {
		char id[17];
		snprintf(id, sizeof id, "%.16s", fp);
		vu_ajouter(id, nom ? nom : hote, fp, hote, PT_PORT, true);
		coeur_annoncer("« %s » ajouté", nom ? nom : hote);
	} else {
		coeur_annoncer("Aucun appareil Plume Transfert ne répond à l'adresse %s", hote);
	}
	pthread_mutex_unlock(&C.m);
	json_liberer(j);
	free(rep);
	free(hote);
	return NULL;
}

void coeur_ajouter_adresse(const char *hote)
{
	while (*hote == ' ')
		hote++;
	if (!*hote)
		return;
	char *h = strdup(hote);
	h[strcspn(h, " :/")] = '\0';
	pthread_t t;
	if (pthread_create(&t, NULL, sonder, h) == 0)
		pthread_detach(t);
	else
		free(h);
}

/* ------------------------------------------------------------------- envois */

static int envoi_fd = -1; /* connexion en cours (pour l'annuler tout de suite) */

static struct envoi *envoi_num(int num)
{
	for (int i = 0; i < C.nenv; i++)
		if (C.env[i].num == num)
			return &C.env[i];
	return NULL;
}

static void phase(int num, const char *fmt, ...)
{
	pthread_mutex_lock(&C.m);
	struct envoi *e = envoi_num(num);
	if (e) {
		va_list ap;
		va_start(ap, fmt);
		vsnprintf(e->phase, sizeof e->phase, fmt, ap);
		va_end(ap);
	}
	pthread_mutex_unlock(&C.m);
	coeur_reveiller();
}

static bool annule(int num)
{
	pthread_mutex_lock(&C.m);
	struct envoi *e = envoi_num(num);
	bool a = !e || e->annuler;
	pthread_mutex_unlock(&C.m);
	return a;
}

void coeur_annuler(int num)
{
	pthread_mutex_lock(&C.m);
	struct envoi *e = envoi_num(num);
	if (e && (e->etat == E_ATTENTE || e->etat == E_COURS)) {
		e->annuler = true;
		if (e->etat == E_ATTENTE)
			e->etat = E_ANNULE;
		else if (envoi_fd >= 0)
			shutdown(envoi_fd, SHUT_RDWR);
		pthread_cond_broadcast(&C.cond);
	}
	pthread_mutex_unlock(&C.m);
	coeur_reveiller();
}

void coeur_vider_termines(void)
{
	pthread_mutex_lock(&C.m);
	int k = 0;
	for (int i = 0; i < C.nenv; i++)
		if (C.env[i].etat == E_ATTENTE || C.env[i].etat == E_COURS)
			C.env[k++] = C.env[i];
	C.nenv = k;
	pthread_mutex_unlock(&C.m);
	coeur_reveiller();
}

/* verrou pris */
static void ajouter_envoi(const char *chemin, const char *nom, long long taille, const struct vu *v)
{
	if (C.nenv >= MAX_ENVOIS) { /* on fait de la place : les envois terminés les plus anciens */
		int k = 0;
		for (int i = 0; i < C.nenv; i++)
			if (C.env[i].etat == E_ATTENTE || C.env[i].etat == E_COURS || k >= MAX_ENVOIS / 2)
				C.env[k++] = C.env[i];
		C.nenv = k;
		if (C.nenv >= MAX_ENVOIS)
			return;
	}
	struct envoi *e = &C.env[C.nenv++];
	memset(e, 0, sizeof *e);
	e->num = ++C.prochain_num;
	snprintf(e->chemin, sizeof e->chemin, "%s", chemin);
	snprintf(e->nom, sizeof e->nom, "%s", nom);
	e->taille = taille;
	snprintf(e->dest_id, sizeof e->dest_id, "%s", v->id);
	snprintf(e->dest_nom, sizeof e->dest_nom, "%s", v->nom);
	snprintf(e->hote, sizeof e->hote, "%s", v->hote);
	e->port = v->port;
	e->etat = E_ATTENTE;
	snprintf(e->phase, sizeof e->phase, "En attente");
}

static int parcourir(const char *chemin, const char *rel, const struct vu *v, int profondeur)
{
	struct stat sb;
	if (stat(chemin, &sb) != 0)
		return 0;
	if (S_ISREG(sb.st_mode)) {
		ajouter_envoi(chemin, rel, sb.st_size, v);
		return 1;
	}
	if (!S_ISDIR(sb.st_mode) || profondeur > 32)
		return 0;
	DIR *d = opendir(chemin);
	if (!d)
		return 0;
	int n = 0;
	struct dirent *e;
	while ((e = readdir(d))) {
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		char c[1100], r[600];
		snprintf(c, sizeof c, "%s/%s", chemin, e->d_name);
		snprintf(r, sizeof r, "%s/%s", rel, e->d_name);
		n += parcourir(c, r, v, profondeur + 1);
	}
	closedir(d);
	return n;
}

int coeur_envoyer(const char *chemin, const char *dest_id)
{
	pthread_mutex_lock(&C.m);
	struct vu v = { 0 };
	bool trouve = false;
	for (int i = 0; i < C.nvus; i++)
		if (!strcmp(C.vus[i].id, dest_id)) {
			v = C.vus[i];
			trouve = true;
		}
	int n = 0;
	if (trouve) {
		char tmp[1100];
		snprintf(tmp, sizeof tmp, "%s", chemin);
		size_t l = strlen(tmp);
		while (l > 1 && tmp[l - 1] == '/')
			tmp[--l] = '\0';
		const char *base = strrchr(tmp, '/');
		/* un dossier garde son nom : « Photos/2024/a.jpg » (sous-dossiers recréés à l'arrivée) */
		n = parcourir(tmp, base ? base + 1 : tmp, &v, 0);
		pthread_cond_broadcast(&C.cond);
	}
	pthread_mutex_unlock(&C.m);
	coeur_reveiller();
	return n;
}

/* l'utilisateur répond à la boîte de dialogue en cours (demande reçue ou code à comparer) */
void coeur_repondre(int oui)
{
	pthread_mutex_lock(&C.m);
	if (C.dlg.type == D_DEMANDE || C.dlg.type == D_CODE) {
		C.dlg.reponse = oui ? 1 : 0;
		C.dlg.type = D_AUCUNE;
		pthread_cond_broadcast(&C.cond);
	}
	pthread_mutex_unlock(&C.m);
	coeur_reveiller();
}

/* association par code, côté expéditeur : 0 = associé (appareil copié dans out) */
static int associer_par_code(const struct envoi *e, struct appareil *out, char *err, size_t cap)
{
	struct cnx c;
	char fp[65], *rep = NULL, nonce[65], eng[65];
	hasard_hex(32, nonce);
	engagement(nonce, eng);
	struct tampon t = { 0 };
	tp_ajout(&t, "{");
	pthread_mutex_lock(&C.m);
	moi_json(&t);
	pthread_mutex_unlock(&C.m);
	tp_ajout(&t, ",\"commit\":\"%s\"}", eng);
	int r = client_connecter(&c, e->hote, e->port, NULL, fp, 5);
	int st = r == 0 ? client_json(&c, "POST", "/pair/start", NULL, t.d, 10, &rep) : -1;
	tp_liberer(&t);
	if (r == 0)
		cnx_fermer(&c);
	struct json *j = st >= 0 ? json_lire(rep) : NULL;
	free(rep);
	if (st != 200) {
		snprintf(err, cap, "%s", st < 0 ? "Connexion impossible avec l'appareil."
					      : json_texte(j, "error") ? json_texte(j, "error") : "Association refusée.");
		json_liberer(j);
		return -1;
	}
	const char *sid_s = json_texte(j, "sid"), *nr_s = json_texte(j, "nonce"), *jfp = json_texte(j, "fp"),
		   *jnom = json_texte(j, "name");
	if (!sid_s || !nr_s || !jfp || strcmp(jfp, fp)) {
		snprintf(err, cap, "L'appareil ne présente pas le certificat qu'il annonce.");
		json_liberer(j);
		return -1;
	}
	char sid[64], nr[80], nom[64];
	snprintf(sid, sizeof sid, "%s", sid_s);
	snprintf(nr, sizeof nr, "%s", nr_s);
	snprintf(nom, sizeof nom, "%s", jnom ? jnom : e->dest_nom);
	json_liberer(j);

	char corps[256];
	snprintf(corps, sizeof corps, "{\"sid\":\"%s\",\"nonce\":\"%s\"}", sid, nonce);
	r = client_connecter(&c, e->hote, e->port, fp, NULL, 5);
	st = r == 0 ? client_json(&c, "POST", "/pair/reveal", NULL, corps, 10, NULL) : -1;
	if (r == 0)
		cnx_fermer(&c);
	if (st != 200) {
		snprintf(err, cap, "Association expirée, recommence.");
		return -1;
	}

	/* le même code doit s'afficher sur les deux écrans */
	pthread_mutex_lock(&C.m);
	memset(&C.dlg, 0, sizeof C.dlg);
	C.dlg.type = D_CODE;
	unsigned num = ++C.dlg.num;
	C.dlg.reponse = -1;
	snprintf(C.dlg.nom, sizeof C.dlg.nom, "%s", nom);
	code_sas(fp, C.moi.fp, nonce, nr, C.dlg.code);
	coeur_reveiller();
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	ts.tv_sec += 170;
	while (C.dlg.num == num && C.dlg.reponse < 0 && !envoi_num(e->num)->annuler)
		if (pthread_cond_timedwait(&C.cond, &C.m, &ts) == ETIMEDOUT)
			break;
	bool oui = C.dlg.num == num && C.dlg.reponse == 1;
	if (C.dlg.num == num && C.dlg.type == D_CODE)
		C.dlg.type = D_AUCUNE;
	if (oui) {
		C.dlg.type = D_ATTENTE; /* « en attente de l'autre appareil » */
		C.dlg.num++;
		snprintf(C.dlg.nom, sizeof C.dlg.nom, "%s", nom);
	}
	pthread_mutex_unlock(&C.m);
	coeur_reveiller();

	snprintf(corps, sizeof corps, "{\"sid\":\"%s\"}", sid);
	if (!oui) {
		if (client_connecter(&c, e->hote, e->port, fp, NULL, 5) == 0) {
			client_json(&c, "POST", "/pair/cancel", NULL, corps, 10, NULL);
			cnx_fermer(&c);
		}
		snprintf(err, cap, "Association annulée.");
		return -1;
	}
	rep = NULL;
	r = client_connecter(&c, e->hote, e->port, fp, NULL, 5);
	st = r == 0 ? client_json(&c, "POST", "/pair/confirm", NULL, corps, 190, &rep) : -1;
	if (r == 0)
		cnx_fermer(&c);
	pthread_mutex_lock(&C.m);
	if (C.dlg.type == D_ATTENTE)
		C.dlg.type = D_AUCUNE;
	pthread_mutex_unlock(&C.m);
	coeur_reveiller();
	j = st == 200 ? json_lire(rep) : NULL;
	free(rep);
	const char *cle = json_texte(j, "key");
	if (st != 200 || !json_vrai(j, "accepted") || !cle) {
		snprintf(err, cap, st == 200 ? "L'association a été refusée sur l'autre appareil."
					     : "L'autre appareil n'a pas répondu à temps.");
		json_liberer(j);
		return -1;
	}
	pthread_mutex_lock(&C.m);
	char id[17];
	snprintf(id, sizeof id, "%.16s", fp);
	pair_ajouter(id, nom, fp, cle);
	coeur_annoncer("« %s » est associé ✓", nom);
	*out = *pair_par_id(id);
	pthread_mutex_unlock(&C.m);
	json_liberer(j);
	return 0;
}

enum { TV_OK, TV_RESEAU, TV_DEFINITIF };

/* PUT /transfers/<tid>?offset=N : le fichier en flux continu à partir de N */
static int televerser(struct cnx *c, const struct envoi *e, const char *tid, const char *auth, long long offset,
		      struct xxh64 *h, int *statut, char *err, size_t cap)
{
	int fd = open(e->chemin, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		snprintf(err, cap, "Fichier illisible : %s", strerror(errno));
		return TV_DEFINITIF;
	}
	char nomc[1600];
	url_coder(e->nom, nomc, sizeof nomc);
	struct tampon t = { 0 };
	tp_ajout(&t, "PUT /transfers/%s?offset=%lld HTTP/1.1\r\nhost: plume\r\nconnection: close\r\n%s"
		     "x-plume-name: %s\r\nx-plume-size: %lld\r\ncontent-length: %lld\r\n\r\n",
		 tid, offset, auth, nomc, e->taille, e->taille - offset);
	int r = cnx_ecrire(c, t.d, t.n);
	tp_liberer(&t);
	if (r < 0) {
		close(fd);
		return TV_RESEAU;
	}
	cnx_delai(c, 20); /* 20 s sans progression : la connexion est relancée */
	if (lseek(fd, offset, SEEK_SET) < 0) {
		close(fd);
		return TV_DEFINITIF;
	}
	static char buf[1 << 18];
	long long envoye = offset;
	double dernier = 0;
	while (envoye < e->taille) {
		ssize_t k = read(fd, buf, sizeof buf);
		if (k <= 0) {
			close(fd);
			snprintf(err, cap, "Le fichier a changé pendant l'envoi.");
			return TV_DEFINITIF;
		}
		if (envoye + k > e->taille)
			k = e->taille - envoye;
		xxh64_add(h, buf, k);
		if (cnx_ecrire(c, buf, k) < 0) {
			close(fd);
			return TV_RESEAU;
		}
		envoye += k;
		double tt = coeur_horloge();
		if (tt - dernier > 0.1) {
			dernier = tt;
			pthread_mutex_lock(&C.m);
			struct envoi *x = envoi_num(e->num);
			if (x)
				x->envoye = envoye;
			bool a = !x || x->annuler;
			pthread_mutex_unlock(&C.m);
			coeur_reveiller();
			if (a) {
				close(fd);
				return TV_RESEAU;
			}
		}
	}
	close(fd);
	pthread_mutex_lock(&C.m);
	struct envoi *x = envoi_num(e->num);
	if (x)
		x->envoye = envoye;
	pthread_mutex_unlock(&C.m);
	cnx_delai(c, 60);
	struct entetes rh;
	if (http_lire_reponse(c, &rh) < 0)
		return TV_RESEAU;
	struct corps b;
	corps_ouvrir(&b, c, &rh, true);
	char *d = corps_tout(&b, 65536);
	*statut = rh.statut;
	struct json *j = json_lire(d);
	if (rh.statut != 200 && json_texte(j, "error"))
		snprintf(err, cap, "%s", json_texte(j, "error"));
	json_liberer(j);
	free(d);
	return TV_OK;
}

static void terminer(int num, int etat, const char *fmt, ...)
{
	pthread_mutex_lock(&C.m);
	struct envoi *e = envoi_num(num);
	if (e) {
		e->etat = etat;
		e->fin = coeur_horloge();
		va_list ap;
		va_start(ap, fmt);
		vsnprintf(e->resultat, sizeof e->resultat, fmt, ap);
		va_end(ap);
	}
	pthread_mutex_unlock(&C.m);
	coeur_reveiller();
}

static void attendre(int secondes, int num)
{
	for (int i = 0; i < secondes * 10 && !annule(num); i++)
		usleep(100000);
}

static void envoyer_un(struct envoi e)
{
	struct appareil p;
	char err[300] = "";
	pthread_mutex_lock(&C.m);
	struct appareil *pp = pair_par_id(e.dest_id);
	bool connu = pp != NULL;
	if (pp)
		p = *pp;
	pthread_mutex_unlock(&C.m);
	if (!connu) {
		phase(e.num, "Association avec « %s »…", e.dest_nom);
		if (associer_par_code(&e, &p, err, sizeof err) < 0) {
			terminer(e.num, annule(e.num) ? E_ANNULE : E_ERREUR, "%s", annule(e.num) ? "Annulé" : err);
			return;
		}
	}

	/* même expéditeur + même nom + même taille → même identifiant : renvoyer reprend */
	char tid[17], auth[300], cle_t[700];
	struct xxh64 h;
	xxh64_init(&h);
	snprintf(cle_t, sizeof cle_t, "%s|%s|%lld", C.moi.id, e.nom, e.taille);
	xxh64_add(&h, cle_t, strlen(cle_t));
	xxh64_hex(&h, tid);
	snprintf(auth, sizeof auth, "x-plume-device: %s\r\nx-plume-key: %s\r\n", C.moi.id, p.cle);
	xxh64_init(&h);
	int echecs = 0;
	bool recommence = false;
	char chemin_tid[40];
	snprintf(chemin_tid, sizeof chemin_tid, "/transfers/%s", tid);

	while (!annule(e.num)) {
		struct cnx c;
		phase(e.num, "Connexion…");
		int r = client_connecter(&c, e.hote, e.port, p.fp, NULL, 5);
		if (r == -2) {
			terminer(e.num, E_ERREUR, "Cet appareil n'a pas le certificat attendu : ce n'est peut-être pas le "
				 "bon appareil. Si l'appli y a été réinstallée, oublie-le dans « Appareils » et associe-le à nouveau.");
			return;
		}
		if (r < 0)
			goto reessayer;
		pthread_mutex_lock(&C.m);
		envoi_fd = c.fd;
		pthread_mutex_unlock(&C.m);

		char *rep = NULL;
		int st = client_json(&c, "GET", chemin_tid, auth, NULL, 1800, &rep);
		struct json *j = st == 200 ? json_lire(rep) : NULL;
		free(rep);
		cnx_fermer(&c);
		if (st == 401) {
			terminer(e.num, E_ERREUR, "L'autre appareil ne te reconnaît plus : oublie-le dans « Appareils » et "
				 "associe-les à nouveau.");
			json_liberer(j);
			return;
		}
		if (st != 200) {
			json_liberer(j);
			goto reessayer;
		}
		long long offset = 0;
		json_entier(j, "offset", &offset);
		if (json_vrai(j, "done")) {
			json_liberer(j);
			pthread_mutex_lock(&C.m);
			struct envoi *x = envoi_num(e.num);
			if (x)
				x->envoye = e.taille;
			pthread_mutex_unlock(&C.m);
			terminer(e.num, E_FINI, "Déjà reçu par « %s »", e.dest_nom);
			return;
		}
		json_liberer(j);
		if (offset > e.taille || offset < 0)
			offset = 0;
		pthread_mutex_lock(&C.m);
		struct envoi *x = envoi_num(e.num);
		if (x) {
			x->envoye = offset;
			if (!x->debut)
				x->debut = coeur_horloge(), x->depart = offset;
		}
		pthread_mutex_unlock(&C.m);

		if ((long long)h.total != offset) { /* empreinte de la partie déjà reçue par l'autre */
			phase(e.num, "Vérification de la partie déjà envoyée…");
			xxh64_init(&h);
			int fd = open(e.chemin, O_RDONLY | O_CLOEXEC);
			static char buf[1 << 20];
			long long reste = offset;
			while (fd >= 0 && reste > 0 && !annule(e.num)) {
				ssize_t k = read(fd, buf, reste < (long long)sizeof buf ? reste : (long long)sizeof buf);
				if (k <= 0)
					break;
				xxh64_add(&h, buf, k);
				reste -= k;
			}
			if (fd >= 0)
				close(fd);
			if (reste) {
				terminer(e.num, annule(e.num) ? E_ANNULE : E_ERREUR, "%s",
					 annule(e.num) ? "Annulé" : "Fichier illisible.");
				return;
			}
		}

		if (offset < e.taille || e.taille == 0) {
			if (client_connecter(&c, e.hote, e.port, p.fp, NULL, 5) < 0)
				goto reessayer;
			pthread_mutex_lock(&C.m);
			envoi_fd = c.fd;
			pthread_mutex_unlock(&C.m);
			phase(e.num, "Envoi en cours…");
			int statut = 0;
			long long avant = offset;
			struct xxh64 sauve = h;
			r = televerser(&c, &e, tid, auth, offset, &h, &statut, err, sizeof err);
			cnx_fermer(&c);
			pthread_mutex_lock(&C.m);
			envoi_fd = -1;
			x = envoi_num(e.num);
			if (x && x->envoye > avant)
				echecs = 0; /* des octets passent : compteur neuf */
			pthread_mutex_unlock(&C.m);
			if (r == TV_DEFINITIF) {
				terminer(e.num, E_ERREUR, "%s", err);
				return;
			}
			if (r == TV_RESEAU || statut != 200) {
				/* l'empreinte ne vaut plus : on la refera à partir du point de reprise */
				h = sauve;
				if (statut == 401) {
					terminer(e.num, E_ERREUR, "L'autre appareil ne te reconnaît plus.");
					return;
				}
				if (statut >= 400 && statut < 500 && statut != 409) {
					terminer(e.num, E_ERREUR, "Refusé par le destinataire : %s", err[0] ? err : "erreur");
					return;
				}
				goto reessayer;
			}
		}

		phase(e.num, "Vérification du fichier complet…");
		char hx[17], corps[64], ch_fin[64];
		xxh64_hex(&h, hx);
		snprintf(corps, sizeof corps, "{\"hash\":\"%s\"}", hx);
		snprintf(ch_fin, sizeof ch_fin, "%s/finish", chemin_tid);
		if (client_connecter(&c, e.hote, e.port, p.fp, NULL, 5) < 0)
			goto reessayer;
		rep = NULL;
		st = client_json(&c, "POST", ch_fin, auth, corps, 1800, &rep);
		cnx_fermer(&c);
		j = rep ? json_lire(rep) : NULL;
		free(rep);
		if (st == 200) {
			const char *ou = json_texte(j, "path");
			pthread_mutex_lock(&C.m);
			x = envoi_num(e.num);
			if (x)
				x->envoye = e.taille;
			pthread_mutex_unlock(&C.m);
			terminer(e.num, E_FINI, "Envoyé à « %s »%s%s", e.dest_nom, ou ? " : " : "", ou ? ou : "");
			json_liberer(j);
			return;
		}
		json_liberer(j);
		if (st == 422 && !recommence) { /* corrompu à l'arrivée : un renvoi complet */
			recommence = true;
			xxh64_init(&h);
			phase(e.num, "Fichier corrompu à l'arrivée, renvoi complet…");
			continue;
		}
		if (st == 422) {
			terminer(e.num, E_ERREUR, "Le fichier arrive corrompu même après un renvoi complet.");
			return;
		}
		if (st == 401) {
			terminer(e.num, E_ERREUR, "L'autre appareil ne te reconnaît plus.");
			return;
		}
		if (st >= 400 && st < 500 && st != 409) {
			terminer(e.num, E_ERREUR, "Refusé par le destinataire (%d)", st);
			return;
		}
	reessayer:
		pthread_mutex_lock(&C.m);
		envoi_fd = -1;
		pthread_mutex_unlock(&C.m);
		if (annule(e.num))
			break;
		if (++echecs > 20) {
			terminer(e.num, E_ERREUR, "L'autre appareil ne répond plus. Renvoie le fichier pour reprendre là "
				 "où il s'est arrêté.");
			return;
		}
		phase(e.num, "Connexion perdue, nouvelle tentative…");
		attendre(echecs < 5 ? echecs : 5, e.num);
	}
	if (annule(e.num))
		terminer(e.num, E_ANNULE, "Annulé");
}

/* le fil des envois : un fichier après l'autre */
static void *envois(void *arg)
{
	(void)arg;
	pthread_mutex_lock(&C.m);
	for (;;) {
		struct envoi *e = NULL;
		for (int i = 0; i < C.nenv && !e; i++)
			if (C.env[i].etat == E_ATTENTE)
				e = &C.env[i];
		if (!e) {
			pthread_cond_wait(&C.cond, &C.m);
			continue;
		}
		e->etat = E_COURS;
		struct envoi copie = *e;
		pthread_mutex_unlock(&C.m);
		coeur_reveiller();
		envoyer_un(copie);
		pthread_mutex_lock(&C.m);
	}
	return NULL;
}

/* ------------------------------------------------------------------ départ */

int coeur_demarrer(void)
{
	if (pipe2(C.reveil, O_CLOEXEC | O_NONBLOCK) < 0)
		return -1;
	if (identite_charger(&C.moi, C.erreur, sizeof C.erreur) < 0)
		return -1;
	ctx_serveur = C.moi.serveur;
	pairs_charger();
	dossier_recus();
	char d[1100];
	snprintf(d, sizeof d, "%s/.plume-partiel", C.recus);
	creer_dossiers(d);
	nettoyer_partiels();

	int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	int un = 1;
	setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &un, sizeof un);
	struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(PT_PORT), .sin_addr.s_addr = INADDR_ANY };
	pthread_t t;
	if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof a) < 0 || listen(s, 32) < 0) {
		snprintf(C.erreur, sizeof C.erreur, "Le port %d est déjà pris : Plume Transfert est-il déjà ouvert ? "
			 "Les autres appareils ne pourront pas t'envoyer de fichiers.", PT_PORT);
		if (s >= 0)
			close(s);
	} else {
		C.serveur_ok = pthread_create(&t, NULL, serveur, (void *)(intptr_t)s) == 0;
	}
	sudp = ouvrir_udp();
	if (sudp >= 0)
		C.decouverte_ok = pthread_create(&t, NULL, decouverte, NULL) == 0;
	pthread_create(&t, NULL, envois, NULL);
	web_demarrer();
	return 0;
}
