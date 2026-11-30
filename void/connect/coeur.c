/*
 * Cœur de plume-connect : serveur HTTPS (47830 : ping, association, messages), serveur de fichiers
 * (47832, le même que Plume Transfert), découverte (UDP 47831), présence des appareils associés,
 * batterie, notifications du téléphone et presse-papier.
 *
 * Un fil par connexion reçue, un fil pour la découverte, un pour la présence, un pour les envois
 * de fichiers (l'un après l'autre), un pour la batterie, un pour le presse-papier. Tout l'état
 * partagé est dans C, protégé par C.m ; la fenêtre est réveillée par coeur_reveiller().
 *
 * Mêmes routes, mêmes messages et mêmes fichiers que l'appli Flutter (lib/core/node.dart et
 * plume_core) : le téléphone ne voit pas la différence.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <math.h>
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

#include "connect.h"

struct coeur C; /* rempli par coeur_demarrer() (initialisé à part : il pèse plus d'un mégaoctet) */

static bool reglage_notifications = true; /* réglage du téléphone, gardé tel quel dans reglages.json */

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

static void notifier(const char *titre, const char *texte)
{
	char *argv[] = { "notify-send", "-a", "Plume Connect", "-i", "phone", (char *)titre, (char *)texte, NULL };
	lancer(argv);
}

static void lancer_fil(void *(*f)(void *), void *arg)
{
	pthread_t t;
	pthread_attr_t at;
	pthread_attr_init(&at);
	pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
	if (pthread_create(&t, &at, f, arg))
		free(arg);
	pthread_attr_destroy(&at);
}

static void attendre_cond(double secondes)
{
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	long long ns = ts.tv_nsec + (long long)(secondes * 1e9);
	ts.tv_sec += ns / 1000000000;
	ts.tv_nsec = ns % 1000000000;
	pthread_cond_timedwait(&C.cond, &C.m, &ts);
}

/* ------------------------------------------------------- petits fichiers */

static char *lire_petit_fichier(const char *ch)
{
	FILE *f = fopen(ch, "r");
	if (!f)
		return NULL;
	char *d = calloc(1, 256 * 1024);
	if (d)
		fread(d, 1, 256 * 1024 - 1, f);
	fclose(f);
	return d;
}

/* écrit d'un coup (fichier temporaire puis renommé), lisible par le seul propriétaire */
static void ecrire_fichier(const char *ch, const char *d, size_t n)
{
	char tmp[1200];
	snprintf(tmp, sizeof tmp, "%s.tmp", ch);
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0)
		return;
	ssize_t w = write(fd, d, n);
	close(fd);
	if (w == (ssize_t)n)
		rename(tmp, ch);
	else
		unlink(tmp);
}

static void ecrire_petit_fichier(const char *ch, const char *d)
{
	FILE *f = fopen(ch, "w");
	if (f) {
		fputs(d, f);
		fclose(f);
	}
}

/* ------------------------------------------------------- appareils associés */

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

static void etat_neuf(struct appareil *a)
{
	a->presence = PR_INCONNU;
	a->echecs = 0;
	a->prochain = 0;
	a->verif = false;
	a->batterie = -1;
	a->port_fichiers = 0;
}

static void pairs_charger(void)
{
	char ch[700];
	snprintf(ch, sizeof ch, "%s/paired.json", C.moi.dossier);
	char *d = lire_petit_fichier(ch);
	struct json *j = json_lire(d);
	free(d);
	C.npairs = 0;
	for (struct json *e = j && j->type == J_TAB ? j->fils : NULL; e && C.npairs < MAX_PAIRS; e = e->suivant) {
		const char *id = json_texte(e, "id"), *nom = json_texte(e, "name"), *fp = json_texte(e, "fingerprint"),
			   *cle = json_texte(e, "key"), *date = json_texte(e, "pairedAt");
		if (!id || !nom || !fp || !cle)
			continue;
		struct appareil *a = &C.pairs[C.npairs++];
		memset(a, 0, sizeof *a);
		snprintf(a->id, sizeof a->id, "%s", id);
		snprintf(a->nom, sizeof a->nom, "%s", nom);
		snprintf(a->fp, sizeof a->fp, "%s", fp);
		snprintf(a->cle, sizeof a->cle, "%s", cle);
		snprintf(a->date, sizeof a->date, "%s", date ? date : "");
		etat_neuf(a);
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
	char ch[700];
	snprintf(ch, sizeof ch, "%s/paired.json", C.moi.dossier);
	ecrire_fichier(ch, t.d, t.n);
	tp_liberer(&t);
}

/* verrou pris : dernières adresses connues ({"id":{"host","port"}}), pour retrouver un appareil
 * même quand le multicast ne passe pas */
static void adresses_enregistrer(void)
{
	struct tampon t = { 0 };
	tp_ajout(&t, "{");
	int n = 0;
	for (int i = 0; i < C.npairs; i++) {
		struct appareil *a = &C.pairs[i];
		if (!a->hote[0] || a->port <= 0)
			continue;
		tp_ajout(&t, "%s\"%s\":{\"host\":", n++ ? "," : "", a->id);
		tp_chaine(&t, a->hote);
		tp_ajout(&t, ",\"port\":%d}", a->port);
	}
	tp_ajout(&t, "}");
	char ch[700];
	snprintf(ch, sizeof ch, "%s/adresses.json", C.moi.dossier);
	ecrire_fichier(ch, t.d, t.n);
	tp_liberer(&t);
}

static void adresses_charger(void)
{
	char ch[700];
	snprintf(ch, sizeof ch, "%s/adresses.json", C.moi.dossier);
	char *d = lire_petit_fichier(ch);
	struct json *j = json_lire(d);
	free(d);
	for (struct json *e = j && j->type == J_OBJ ? j->fils : NULL; e; e = e->suivant) {
		struct appareil *a = e->cle ? pair_par_id(e->cle) : NULL;
		const char *h = json_texte(e, "host");
		long long p;
		if (a && h && json_entier(e, "port", &p) && p > 0 && p < 65536) {
			snprintf(a->hote, sizeof a->hote, "%s", h);
			a->port = (int)p;
		}
	}
	json_liberer(j);
}

static void reglages_charger(void)
{
	char ch[700];
	snprintf(ch, sizeof ch, "%s/reglages.json", C.moi.dossier);
	char *d = lire_petit_fichier(ch);
	struct json *j = json_lire(d);
	free(d);
	struct json *v;
	if ((v = json_champ(j, "clipboardAutoSend")) && v->type == J_BOOL)
		C.auto_presse_papier = v->b;
	if ((v = json_champ(j, "forwardNotifications")) && v->type == J_BOOL)
		reglage_notifications = v->b;
	json_liberer(j);
}

/* verrou pris */
static void reglages_enregistrer(void)
{
	char d[200], ch[700];
	snprintf(d, sizeof d, "{\"forwardNotifications\":%s,\"clipboardAutoSend\":%s}",
		 reglage_notifications ? "true" : "false", C.auto_presse_papier ? "true" : "false");
	snprintf(ch, sizeof ch, "%s/reglages.json", C.moi.dossier);
	ecrire_fichier(ch, d, strlen(d));
}

void coeur_regler_auto(bool oui)
{
	pthread_mutex_lock(&C.m);
	C.auto_presse_papier = oui;
	reglages_enregistrer();
	pthread_mutex_unlock(&C.m);
	coeur_reveiller();
}

/* verrou pris : ajoute (ou remplace, si ré-association) un appareil associé */
static struct appareil *pair_ajouter(const char *id, const char *nom, const char *fp, const char *cle)
{
	struct appareil *a = pair_par_id(id);
	char hote[64] = "";
	int port = 0;
	if (!a) {
		if (C.npairs >= MAX_PAIRS)
			return NULL;
		a = &C.pairs[C.npairs++];
	} else {
		snprintf(hote, sizeof hote, "%s", a->hote);
		port = a->port;
	}
	memset(a, 0, sizeof *a);
	snprintf(a->id, sizeof a->id, "%s", id);
	snprintf(a->nom, sizeof a->nom, "%s", nom);
	snprintf(a->fp, sizeof a->fp, "%s", fp);
	snprintf(a->cle, sizeof a->cle, "%s", cle);
	snprintf(a->hote, sizeof a->hote, "%s", hote);
	a->port = port;
	time_t t = time(NULL);
	struct tm tm;
	localtime_r(&t, &tm);
	strftime(a->date, sizeof a->date, "%Y-%m-%dT%H:%M:%S", &tm);
	etat_neuf(a);
	pairs_enregistrer();
	pthread_cond_broadcast(&C.cond);
	coeur_reveiller();
	return a;
}

/* verrou pris */
static void pair_retirer(const char *id)
{
	for (int i = 0; i < C.npairs; i++)
		if (!strcmp(C.pairs[i].id, id)) {
			C.pairs[i] = C.pairs[--C.npairs];
			pairs_enregistrer();
			adresses_enregistrer();
			break;
		}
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

static void auth(const struct appareil *a, char *out, size_t cap)
{
	snprintf(out, cap, "x-plume-device: %s\r\nx-plume-key: %s\r\n", C.moi.id, a->cle);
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
			unsigned o1 = 0, o2 = 0;
			sscanf(a, "%u.%u", &o1, &o2);
			/* adresses automatiques (169.254) et réseaux de Docker (172.16 à 172.31) : inutiles ici */
			if (maison != (passe == 0) || (o1 == 169 && o2 == 254) || (o1 == 172 && o2 >= 16 && o2 <= 31))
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
	snprintf(C.recus, sizeof C.recus, "%s/PlumeConnect", d);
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
static void nettoyer_nom(const char *in, char *out, size_t cap)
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
static void cible(const char *rel, char *out, size_t cap)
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
static struct reception *rec_pour(const char *tid, const char *nom, long long total, const char *de)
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
	for (int essai = 0; essai < 50; essai++) {
		bool encore = false;
		for (int i = 0; i < MAX_ACTIFS; i++)
			encore |= actifs[i].pris && !strcmp(actifs[i].tid, tid);
		if (!encore)
			break;
		attendre_cond(0.1);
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
	const char *base = strrchr(nom, '/');
	coeur_annoncer("Fichier reçu de « %s » : %s", de->nom, base ? base + 1 : nom);
	pthread_mutex_unlock(&C.m);
	char msg[700];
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
	bool demande;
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

static void associer(struct cnx *c, const char *action, struct corps *b, const char *hote_appelant)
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
		C.montrer = true;
		char msg[160];
		snprintf(msg, sizeof msg, "« %s » veut s'associer. Code : %s", S.nom, C.dlg.code);
		pthread_mutex_unlock(&C.m);
		coeur_reveiller();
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
		double limite = coeur_horloge() + 120;
		while (C.dlg.num == num && C.dlg.reponse < 0 && coeur_horloge() < limite)
			attendre_cond(1);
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
		struct appareil *a = pair_ajouter(sid_id, sid_nom, sid_fp, cle);
		/* on connaît déjà son adresse ; son port viendra de la découverte ou de son premier /ping */
		if (a && hote_appelant && !a->hote[0]) {
			snprintf(a->hote, sizeof a->hote, "%s", hote_appelant);
			a->port = PC_PORT;
		}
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
	} else {
		pthread_mutex_unlock(&C.m);
		repondre_erreur(c, 404, "introuvable");
	}
fin:
	json_liberer(j);
	tp_liberer(&t);
}

/* ---------------------------------------------------------------- présence */

/* un appareil associé vient de nous contacter : il est en ligne, et on apprend son adresse
 * (utile s'il a changé d'IP sans qu'on le voie) */
static void entendu(const struct appareil *de, const char *hote, const struct entetes *h)
{
	const char *ps = http_entete(h, "x-plume-port");
	int port = ps ? atoi(ps) : 0;
	pthread_mutex_lock(&C.m);
	struct appareil *a = pair_par_id(de->id);
	if (a) {
		if (hote && port > 0 && port < 65536 && (strcmp(a->hote, hote) || a->port != port)) {
			snprintf(a->hote, sizeof a->hote, "%s", hote);
			a->port = port;
			adresses_enregistrer();
		}
		if (a->presence != PR_EN_LIGNE) {
			/* on s'en assure dans l'autre sens (pare-feu à sens unique, par exemple) */
			a->echecs = 0;
			a->prochain = 0;
			pthread_cond_broadcast(&C.cond);
		}
	}
	pthread_mutex_unlock(&C.m);
}

/* ------------------------------------------------------------- presse-papier */

static char *dernier_pp;
static pid_t pid_pp;       /* wl-paste --watch (arrêté en quittant) */   /* dernier texte vu ou reçu (pour ne pas le renvoyer aussitôt) ; verrou C.m */

/* verrou pris */
static void retenir_pp(const char *texte)
{
	free(dernier_pp);
	dernier_pp = strdup(texte);
}

/* met le texte dans le presse-papier du PC (wl-copy, qui reste servir le texte en arrière-plan) */
static void copier_texte(const char *texte)
{
	int fds[2];
	if (pipe2(fds, O_CLOEXEC) < 0)
		return;
	pid_t p = fork();
	if (p == 0) {
		if (fork() == 0) {
			dup2(fds[0], 0);
			int nul = open("/dev/null", O_RDWR);
			if (nul >= 0)
				dup2(nul, 1), dup2(nul, 2);
			execlp("wl-copy", "wl-copy", "--type", "text/plain;charset=utf-8", (char *)NULL);
			_exit(127);
		}
		_exit(0);
	}
	close(fds[0]);
	size_t n = strlen(texte), k = 0;
	while (k < n) {
		ssize_t w = write(fds[1], texte + k, n - k);
		if (w <= 0)
			break;
		k += w;
	}
	close(fds[1]);
	if (p > 0)
		waitpid(p, NULL, 0);
}

/* ------------------------------------------------------------------ messages */

static void ajouter_notif(const struct appareil *de, struct json *j)
{
	const char *cle = json_texte(j, "key"), *app = json_texte(j, "app"), *titre = json_texte(j, "title"),
		   *texte = json_texte(j, "text");
	if (!cle)
		return;
	long long quand = 0;
	json_entier(j, "time", &quand);
	pthread_mutex_lock(&C.m);
	for (int i = 0; i < C.nnotifs; i++)
		if (!strcmp(C.notifs[i].cle, cle)) {
			memmove(&C.notifs[i], &C.notifs[i + 1], (C.nnotifs - i - 1) * sizeof C.notifs[0]);
			C.nnotifs--;
			break;
		}
	if (C.nnotifs == MAX_NOTIFS)
		C.nnotifs--;
	memmove(&C.notifs[1], &C.notifs[0], C.nnotifs * sizeof C.notifs[0]);
	C.nnotifs++;
	struct notif *n = &C.notifs[0];
	memset(n, 0, sizeof *n);
	snprintf(n->cle, sizeof n->cle, "%s", cle);
	snprintf(n->de, sizeof n->de, "%s", de->nom);
	snprintf(n->app, sizeof n->app, "%s", app ? app : "");
	snprintf(n->titre, sizeof n->titre, "%s", titre ? titre : "");
	snprintf(n->texte, sizeof n->texte, "%s", texte ? texte : "");
	n->quand = quand;
	C.notifs_nouvelles++;
	char t[300];
	if (n->app[0] && n->titre[0])
		snprintf(t, sizeof t, "%s · %s", n->app, n->titre);
	else
		snprintf(t, sizeof t, "%s", n->titre[0] ? n->titre : n->app[0] ? n->app : de->nom);
	char corps[800];
	snprintf(corps, sizeof corps, "%s", n->texte);
	pthread_mutex_unlock(&C.m);
	coeur_reveiller();
	notifier(t, corps);
}

static void message_recu(const struct appareil *de, struct json *j)
{
	const char *type = json_texte(j, "type");
	if (!strcmp(type, "state")) {
		const char *nom = json_texte(j, "name");
		struct json *v = json_champ(j, "value");
		if (!nom || strcmp(nom, "battery"))
			return;
		long long niveau = -1;
		pthread_mutex_lock(&C.m);
		struct appareil *a = pair_par_id(de->id);
		if (a) {
			if (v && v->type == J_OBJ && json_entier(v, "level", &niveau)) {
				a->batterie = niveau < 0 ? 0 : niveau > 100 ? 100 : (int)niveau;
				a->charge = json_vrai(v, "charging");
			} else {
				a->batterie = -1;
			}
		}
		pthread_mutex_unlock(&C.m);
		coeur_reveiller();
	} else if (!strcmp(type, "notification")) {
		ajouter_notif(de, j);
	} else if (!strcmp(type, "notification-removed")) {
		const char *cle = json_texte(j, "key");
		pthread_mutex_lock(&C.m);
		for (int i = 0; cle && i < C.nnotifs; i++)
			if (!strcmp(C.notifs[i].cle, cle)) {
				memmove(&C.notifs[i], &C.notifs[i + 1], (C.nnotifs - i - 1) * sizeof C.notifs[0]);
				C.nnotifs--;
				break;
			}
		pthread_mutex_unlock(&C.m);
		coeur_reveiller();
	} else if (!strcmp(type, "clipboard")) {
		const char *texte = json_texte(j, "text");
		if (!texte)
			return;
		pthread_mutex_lock(&C.m);
		retenir_pp(texte);
		coeur_annoncer("Presse-papier reçu de « %s »", de->nom);
		pthread_mutex_unlock(&C.m);
		copier_texte(texte);
	}
}

/* ------------------------------------------------------------- le serveur */

static SSL_CTX *ctx_serveur;

struct arrivee {
	struct cnx c;
	bool fichiers;       /* port 47832 : serveur de fichiers */
	char hote[INET_ADDRSTRLEN];
};

static void *connexion(void *arg)
{
	struct arrivee *ar = arg;
	struct cnx *c = &ar->c;
	cnx_delai(c, 30);
	c->ssl = SSL_new(ctx_serveur);
	SSL_set_fd(c->ssl, c->fd);
	struct entetes h;
	if (SSL_accept(c->ssl) != 1 || http_lire_requete(c, &h) < 0)
		goto fin;
	struct corps b;
	corps_ouvrir(&b, c, &h, false);

	char ch[1024], *seg[4] = { 0 };
	int ns = 0;
	snprintf(ch, sizeof ch, "%s", h.chemin);
	for (char *s = strtok(ch, "/"); s && ns < 4; s = strtok(NULL, "/"))
		seg[ns++] = s;

	struct appareil de;
	bool connu = appelant(&h, &de);
	if (connu && !ar->fichiers)
		entendu(&de, ar->hote, &h);

	if (!strcmp(h.methode, "GET") && ns == 1 && !strcmp(seg[0], "ping")) {
		struct tampon t = { 0 };
		tp_ajout(&t, "{\"app\":\"%s\",\"v\":%d,", ar->fichiers ? PC_APP_FICHIERS : PC_APP,
			 ar->fichiers ? PC_VERSION_UDP : PC_VERSION);
		moi_json(&t);
		tp_ajout(&t, ",\"paired\":%s", connu ? "true" : "false");
		if (ar->fichiers)
			tp_ajout(&t, ",\"role\":\"device\"}");
		else if (C.fichiers_ok)
			tp_ajout(&t, ",\"files\":%d}", PC_PORT_FICHIERS);
		else
			tp_ajout(&t, "}");
		repondre(c, 200, &t);
	} else if (ns == 2 && !strcmp(seg[0], "pair")) {
		if (strcmp(h.methode, "POST"))
			repondre_erreur(c, 404, "introuvable");
		else
			associer(c, seg[1], &b, ar->hote);
	} else if (!ar->fichiers && !strcmp(h.methode, "POST") && ns == 1 && !strcmp(seg[0], "unpair")) {
		if (!connu) {
			repondre_erreur(c, 401, "appareil non associé");
		} else {
			http_repondre(c, 200, "{}");
			pthread_mutex_lock(&C.m);
			coeur_annoncer("« %s » s'est dissocié de ce PC", de.nom);
			pair_retirer(de.id);
			pthread_mutex_unlock(&C.m);
		}
	} else if (!ar->fichiers && !strcmp(h.methode, "POST") && ns == 1 && !strcmp(seg[0], "message")) {
		if (!connu) {
			vider(&b);
			repondre_erreur(c, 401, "appareil non associé");
		} else {
			char *d = corps_tout(&b, 64 * 1024);
			struct json *j = json_lire(d);
			free(d);
			if (!j || j->type != J_OBJ)
				repondre_erreur(c, 400, "requête invalide");
			else if (!json_texte(j, "type"))
				repondre_erreur(c, 400, "type manquant");
			else {
				http_repondre(c, 200, "{}");
				message_recu(&de, j);
			}
			json_liberer(j);
		}
	} else if (ar->fichiers && ns >= 2 && !strcmp(seg[0], "transfers") && strlen(seg[1]) == 16 &&
		   strspn(seg[1], "0123456789abcdef") == 16) {
		if (!connu) {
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
	free(ar);
	return NULL;
}

struct ecoute {
	int s;
	bool fichiers;
};

static void *serveur(void *arg)
{
	struct ecoute e = *(struct ecoute *)arg;
	free(arg);
	for (;;) {
		struct sockaddr_in de;
		socklen_t l = sizeof de;
		int fd = accept4(e.s, (struct sockaddr *)&de, &l, SOCK_CLOEXEC);
		if (fd < 0) {
			if (errno == EINTR || errno == ECONNABORTED || errno == EMFILE)
				continue;
			break;
		}
		struct arrivee *ar = calloc(1, sizeof *ar);
		if (!ar) {
			close(fd);
			continue;
		}
		ar->c.fd = fd;
		ar->fichiers = e.fichiers;
		inet_ntop(AF_INET, &de.sin_addr, ar->hote, sizeof ar->hote);
		pthread_t t;
		pthread_attr_t at;
		pthread_attr_init(&at);
		pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
		if (pthread_create(&t, &at, connexion, ar)) {
			close(fd);
			free(ar);
		}
		pthread_attr_destroy(&at);
	}
	return NULL;
}

static bool ecouter(int port, bool fichiers)
{
	int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	int un = 1;
	setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &un, sizeof un);
	struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = INADDR_ANY };
	if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof a) < 0 || listen(s, 32) < 0) {
		if (s >= 0)
			close(s);
		return false;
	}
	struct ecoute *e = malloc(sizeof *e);
	e->s = s;
	e->fichiers = fichiers;
	pthread_t t;
	if (pthread_create(&t, NULL, serveur, e)) {
		free(e);
		close(s);
		return false;
	}
	pthread_detach(t);
	return true;
}

/* --------------------------------------------------------- client : messages */

/* POST /message à un appareil associé ; vrai s'il l'a reçu */
static bool envoyer_message(const char *id, const char *type, const char *champs)
{
	pthread_mutex_lock(&C.m);
	struct appareil *pa = pair_par_id(id);
	struct appareil a = pa ? *pa : (struct appareil){ 0 };
	pthread_mutex_unlock(&C.m);
	if (!pa || !a.hote[0] || a.port <= 0 || a.presence == PR_OUBLIE)
		return false;
	struct tampon t = { 0 };
	tp_ajout(&t, "{%s%s\"type\":\"%s\"}", champs ? champs : "", champs && *champs ? "," : "", type);
	char au[300];
	auth(&a, au, sizeof au);
	struct cnx c;
	int st = -1;
	if (client_connecter(&c, a.hote, a.port, a.fp, NULL, 3) == 0) {
		st = client_json(&c, "POST", "/message", au, t.d, 6, NULL);
		cnx_fermer(&c);
	}
	tp_liberer(&t);
	if (st != 200) {
		/* peut-être parti : on le revérifie tout de suite */
		pthread_mutex_lock(&C.m);
		if ((pa = pair_par_id(id))) {
			pa->prochain = 0;
			pthread_cond_broadcast(&C.cond);
		}
		pthread_mutex_unlock(&C.m);
	}
	return st == 200;
}

struct sortant {
	char id[17], type[32];
	char *champs;
	bool annoncer;   /* dire à l'utilisateur si ça a marché */
};

static void *fil_message(void *arg)
{
	struct sortant *s = arg;
	bool ok = envoyer_message(s->id, s->type, s->champs);
	if (s->annoncer) {
		pthread_mutex_lock(&C.m);
		struct appareil *a = pair_par_id(s->id);
		if (ok)
			coeur_annoncer("Presse-papier envoyé à « %s »", a ? a->nom : "l'appareil");
		else
			coeur_annoncer("« %s » n'est pas joignable", a ? a->nom : "L'appareil");
		pthread_mutex_unlock(&C.m);
	}
	free(s->champs);
	free(s);
	return NULL;
}

static void message_vers(const char *id, const char *type, const char *champs, bool annoncer)
{
	struct sortant *s = calloc(1, sizeof *s);
	if (!s)
		return;
	snprintf(s->id, sizeof s->id, "%s", id);
	snprintf(s->type, sizeof s->type, "%s", type);
	s->champs = strdup(champs ? champs : "");
	s->annoncer = annoncer;
	lancer_fil(fil_message, s);
}

/* verrou pris : à tous les appareils en ligne ; renvoie combien */
static int diffuser(const char *type, const char *champs, bool annoncer)
{
	int n = 0;
	for (int i = 0; i < C.npairs; i++)
		if (C.pairs[i].presence == PR_EN_LIGNE) {
			message_vers(C.pairs[i].id, type, champs, annoncer);
			n++;
		}
	return n;
}

/* verrou pris : l'état « battery » de ce PC, en champs JSON (vide si pas de batterie) */
static void champs_batterie(char *out, size_t cap)
{
	if (C.batterie < 0)
		out[0] = '\0';
	else
		snprintf(out, cap, "\"name\":\"battery\",\"value\":{\"level\":%d,\"charging\":%s}", C.batterie,
			 C.charge ? "true" : "false");
}

/* ------------------------------------------------------------- présence */

/* GET /ping authentifié : PR_EN_LIGNE / PR_OUBLIE, ou -1 (injoignable, ou pas le bon appareil) */
static int ping(const struct appareil *a, const char *hote, int port, int *port_fichiers)
{
	char en[400];
	auth(a, en, sizeof en);
	size_t n = strlen(en);
	snprintf(en + n, sizeof en - n, "x-plume-port: %d\r\n", PC_PORT);
	struct cnx c;
	if (client_connecter(&c, hote, port, a->fp, NULL, 3) != 0)
		return -1;
	char *rep = NULL;
	int st = client_json(&c, "GET", "/ping", en, NULL, 5, &rep);
	cnx_fermer(&c);
	struct json *j = st == 200 ? json_lire(rep) : NULL;
	free(rep);
	const char *app = json_texte(j, "app");
	int r = -1;
	if (app && !strcmp(app, PC_APP)) {
		long long f;
		*port_fichiers = json_entier(j, "files", &f) && f > 0 && f < 65536 ? (int)f : 0;
		r = json_vrai(j, "paired") ? PR_EN_LIGNE : PR_OUBLIE;
	}
	json_liberer(j);
	return r;
}

static void *verifier(void *arg)
{
	char id[17];
	snprintf(id, sizeof id, "%s", (char *)arg);
	free(arg);

	/* adresses à essayer : celles annoncées sur le réseau, puis la dernière connue */
	char hotes[4][64];
	int ports[4], n = 0;
	pthread_mutex_lock(&C.m);
	struct appareil *pa = pair_par_id(id);
	if (!pa) {
		pthread_mutex_unlock(&C.m);
		return NULL;
	}
	struct appareil a = *pa;
	for (int i = 0; i < C.nvus && n < 3; i++)
		if (!strcmp(C.vus[i].id, a.id) && !strcmp(C.vus[i].fp, a.fp)) {
			snprintf(hotes[n], 64, "%s", C.vus[i].hote);
			ports[n++] = C.vus[i].port;
		}
	bool deja = false;
	for (int i = 0; i < n; i++)
		deja |= !strcmp(hotes[i], a.hote) && ports[i] == a.port;
	if (a.hote[0] && a.port > 0 && !deja) {
		snprintf(hotes[n], 64, "%s", a.hote);
		ports[n++] = a.port;
	}
	pthread_mutex_unlock(&C.m);

	int res = PR_HORS_LIGNE, pf = 0, k = -1;
	for (int i = 0; i < n; i++) {
		int r = ping(&a, hotes[i], ports[i], &pf);
		if (r >= 0) {
			res = r;
			k = i;
			break;
		}
	}

	char etat[200] = "";
	pthread_mutex_lock(&C.m);
	pa = pair_par_id(id);
	if (pa && !strcmp(pa->fp, a.fp)) {
		bool avant = pa->presence == PR_EN_LIGNE;
		if (k >= 0 && (strcmp(pa->hote, hotes[k]) || pa->port != ports[k])) {
			snprintf(pa->hote, sizeof pa->hote, "%s", hotes[k]);
			pa->port = ports[k];
			adresses_enregistrer();
		}
		bool change = pa->presence != res;
		pa->presence = res;
		double t = coeur_horloge();
		if (res == PR_EN_LIGNE) {
			pa->echecs = 0;
			pa->vu = t;
			pa->port_fichiers = pf;
			pa->prochain = t + 10;
			if (!avant) /* il revient : on lui redonne nos états (batterie) */
				champs_batterie(etat, sizeof etat);
		} else {
			pa->echecs++;
			int e = pa->echecs < 16 ? pa->echecs : 16;
			pa->prochain = t + fmin(60, pow(2, e));
			if (res == PR_OUBLIE)
				pa->batterie = -1;
		}
		pa->verif = false;
		if (change)
			coeur_reveiller();
	}
	pthread_mutex_unlock(&C.m);
	if (etat[0])
		message_vers(id, "state", etat, false);
	return NULL;
}

/* le fil de la présence : vérifie chaque appareil associé quand c'est son tour */
static void *presence(void *arg)
{
	(void)arg;
	pthread_mutex_lock(&C.m);
	for (;;) {
		double t = coeur_horloge(), suivant = t + 2;
		for (int i = 0; i < C.npairs; i++) {
			struct appareil *a = &C.pairs[i];
			if (a->verif)
				continue;
			if (t >= a->prochain) {
				a->verif = true;
				lancer_fil(verifier, strdup(a->id));
			} else if (a->prochain < suivant) {
				suivant = a->prochain;
			}
		}
		attendre_cond(fmax(0.05, suivant - t));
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
	snprintf(cibles[n++], INET_ADDRSTRLEN, "%s", PC_GROUPE);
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
	/* les appareils associés connus par leur adresse (multicast bloqué, VPN…) */
	pthread_mutex_lock(&C.m);
	for (int i = 0; i < C.npairs && n < 16; i++)
		if (C.pairs[i].hote[0] && strchr(C.pairs[i].hote, '.'))
			snprintf(cibles[n++], INET_ADDRSTRLEN, "%s", C.pairs[i].hote);
	pthread_mutex_unlock(&C.m);
	for (int i = 0; i < n; i++) {
		struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(PC_PORT_UDP) };
		if (inet_pton(AF_INET, cibles[i], &a.sin_addr) == 1)
			sendto(sudp, msg, strlen(msg), 0, (struct sockaddr *)&a, sizeof a);
	}
}

static void annoncer(const char *type)
{
	struct tampon t = { 0 };
	tp_ajout(&t, "{\"app\":\"%s\",\"v\":%d,\"id\":\"%s\",\"type\":\"%s\"", PC_APP, PC_VERSION_UDP, C.moi.id, type);
	if (!strcmp(type, "announce")) {
		tp_ajout(&t, ",\"name\":");
		tp_chaine(&t, C.moi.nom);
		tp_ajout(&t, ",\"fp\":\"%s\",\"port\":%d", C.moi.fp, PC_PORT);
	}
	tp_ajout(&t, "}");
	udp_envoyer(t.d);
	tp_liberer(&t);
}

void coeur_actualiser(void)
{
	annoncer("query");
	pthread_mutex_lock(&C.m);
	for (int i = 0; i < C.npairs; i++)
		C.pairs[i].prochain = 0;
	pthread_cond_broadcast(&C.cond);
	pthread_mutex_unlock(&C.m);
}

void coeur_quitter(void)
{
	annoncer("bye");
	if (pid_pp > 0)
		kill(pid_pp, SIGTERM);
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
	/* un appareil associé qu'on croyait parti réapparaît (ou a changé d'adresse) : on le vérifie
	 * sans attendre la fin du délai */
	struct appareil *a = pair_par_id(id);
	if (a && !strcmp(a->fp, fp) && (strcmp(a->hote, hote) || a->port != port || a->presence != PR_EN_LIGNE)) {
		bool bouge = strcmp(a->hote, hote) || a->port != port;
		snprintf(a->hote, sizeof a->hote, "%s", hote);
		a->port = port;
		a->echecs = 0;
		a->prochain = 0;
		if (bouge)
			adresses_enregistrer();
		pthread_cond_broadcast(&C.cond);
	}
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
		if (!app || strcmp(app, PC_APP) || !id || !strcmp(id, C.moi.id) || !type) {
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
			struct appareil *a = pair_par_id(id);
			if (a) { /* il s'en va : on le revérifie tout de suite (il sera vu hors ligne) */
				a->prochain = 0;
				pthread_cond_broadcast(&C.cond);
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
	struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(PC_PORT_UDP), .sin_addr.s_addr = INADDR_ANY };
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
			inet_pton(AF_INET, PC_GROUPE, &m.imr_multiaddr);
			rejoint |= setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, &m, sizeof m) == 0;
		}
		freeifaddrs(ifs);
	}
	if (!rejoint) {
		struct ip_mreq m = { .imr_interface.s_addr = INADDR_ANY };
		inet_pton(AF_INET, PC_GROUPE, &m.imr_multiaddr);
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
	int r = client_connecter(&c, hote, PC_PORT, NULL, fp, 4);
	int st = r == 0 ? client_json(&c, "GET", "/ping", NULL, NULL, 5, &rep) : -1;
	if (r == 0)
		cnx_fermer(&c);
	struct json *j = st == 200 ? json_lire(rep) : NULL;
	const char *app = json_texte(j, "app"), *nom = json_texte(j, "name"), *jfp = json_texte(j, "fp");
	pthread_mutex_lock(&C.m);
	if (app && !strcmp(app, PC_APP) && jfp && !strcmp(jfp, fp) && strncmp(fp, C.moi.id, 16)) {
		char id[17];
		snprintf(id, sizeof id, "%.16s", fp);
		vu_ajouter(id, nom ? nom : hote, fp, hote, PC_PORT, true);
		coeur_annoncer("« %s » ajouté", nom ? nom : hote);
	} else {
		coeur_annoncer("Aucun appareil Plume Connect ne répond à l'adresse %s", hote);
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
	lancer_fil(sonder, h);
}

/* --------------------------------------------------- association (client) */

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

/* association par code avec un appareil à proximité : 0 = associé */
static int associer_par_code(const char *hote, int port, const char *nom_vu, char *err, size_t cap)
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
	int r = client_connecter(&c, hote, port, NULL, fp, 5);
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
	snprintf(nom, sizeof nom, "%s", jnom ? jnom : nom_vu);
	json_liberer(j);

	char corps[256];
	snprintf(corps, sizeof corps, "{\"sid\":\"%s\",\"nonce\":\"%s\"}", sid, nonce);
	r = client_connecter(&c, hote, port, fp, NULL, 5);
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
	double limite = coeur_horloge() + 170;
	while (C.dlg.num == num && C.dlg.reponse < 0 && coeur_horloge() < limite)
		attendre_cond(1);
	bool oui = C.dlg.num == num && C.dlg.reponse == 1;
	if (C.dlg.num == num && C.dlg.type == D_CODE)
		C.dlg.type = D_AUCUNE;
	if (oui) {
		C.dlg.type = D_ATTENTE;
		C.dlg.num++;
		snprintf(C.dlg.nom, sizeof C.dlg.nom, "%s", nom);
	}
	pthread_mutex_unlock(&C.m);
	coeur_reveiller();

	snprintf(corps, sizeof corps, "{\"sid\":\"%s\"}", sid);
	if (!oui) {
		if (client_connecter(&c, hote, port, fp, NULL, 5) == 0) {
			client_json(&c, "POST", "/pair/cancel", NULL, corps, 10, NULL);
			cnx_fermer(&c);
		}
		snprintf(err, cap, "Association annulée.");
		return -1;
	}
	rep = NULL;
	r = client_connecter(&c, hote, port, fp, NULL, 5);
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
	struct appareil *a = pair_ajouter(id, nom, fp, cle);
	if (a) {
		snprintf(a->hote, sizeof a->hote, "%s", hote);
		a->port = port;
		adresses_enregistrer();
	}
	coeur_annoncer("« %s » est associé ✓", nom);
	pthread_mutex_unlock(&C.m);
	json_liberer(j);
	return 0;
}

struct cible_vu {
	char hote[64], nom[64];
	int port;
};

static bool association_en_cours;

static void *fil_associer(void *arg)
{
	struct cible_vu *v = arg;
	char err[300] = "";
	if (associer_par_code(v->hote, v->port, v->nom, err, sizeof err) < 0) {
		pthread_mutex_lock(&C.m);
		coeur_annoncer("%s", err);
		pthread_mutex_unlock(&C.m);
	}
	pthread_mutex_lock(&C.m);
	association_en_cours = false;
	pthread_mutex_unlock(&C.m);
	coeur_reveiller();
	free(v);
	return NULL;
}

void coeur_associer(const char *id_vu)
{
	pthread_mutex_lock(&C.m);
	struct cible_vu *c = NULL;
	for (int i = 0; i < C.nvus && !association_en_cours; i++)
		if (!strcmp(C.vus[i].id, id_vu) && (c = calloc(1, sizeof *c))) {
			snprintf(c->hote, sizeof c->hote, "%s", C.vus[i].hote);
			snprintf(c->nom, sizeof c->nom, "%s", C.vus[i].nom);
			c->port = C.vus[i].port;
			association_en_cours = true;
			coeur_annoncer("Association avec « %s »…", c->nom);
		}
	pthread_mutex_unlock(&C.m);
	if (c)
		lancer_fil(fil_associer, c);
}

/* oublier : l'autre appareil est prévenu s'il est joignable (il nous oublie aussi) */
static void *fil_dissocier(void *arg)
{
	struct appareil *a = arg;
	if (a->hote[0] && a->port > 0) {
		char au[300];
		auth(a, au, sizeof au);
		struct cnx c;
		if (client_connecter(&c, a->hote, a->port, a->fp, NULL, 3) == 0) {
			client_json(&c, "POST", "/unpair", au, "{}", 4, NULL);
			cnx_fermer(&c);
		}
	}
	free(a);
	return NULL;
}

void coeur_oublier(const char *id)
{
	pthread_mutex_lock(&C.m);
	struct appareil *a = pair_par_id(id);
	struct appareil *copie = a ? malloc(sizeof *copie) : NULL;
	if (copie) {
		*copie = *a;
		pair_retirer(id);
	}
	pthread_mutex_unlock(&C.m);
	if (copie)
		lancer_fil(fil_dissocier, copie);
}

/* ----------------------------------------------------- notifications (fenêtre) */

void coeur_effacer_notif(int i)
{
	pthread_mutex_lock(&C.m);
	if (i >= 0 && i < C.nnotifs) {
		memmove(&C.notifs[i], &C.notifs[i + 1], (C.nnotifs - i - 1) * sizeof C.notifs[0]);
		C.nnotifs--;
	}
	pthread_mutex_unlock(&C.m);
	coeur_reveiller();
}

void coeur_vider_notifs(void)
{
	pthread_mutex_lock(&C.m);
	C.nnotifs = 0;
	pthread_mutex_unlock(&C.m);
	coeur_reveiller();
}

/* ------------------------------------------------------------- presse-papier */

/* verrou pris : envoie le texte (à un appareil, ou à tous ceux en ligne) */
static int envoyer_pp(const char *texte, const char *dest, bool annoncer)
{
	if (strlen(texte) > PC_MAX_MESSAGE) {
		if (annoncer)
			coeur_annoncer("Presse-papier trop gros (60 Ko au plus) : envoie-le plutôt comme fichier.");
		return 0;
	}
	struct tampon t = { 0 };
	tp_ajout(&t, "\"text\":");
	tp_chaine(&t, texte);
	int n = 0;
	if (dest) {
		message_vers(dest, "clipboard", t.d, annoncer);
		n = 1;
	} else {
		n = diffuser("clipboard", t.d, false);
	}
	tp_liberer(&t);
	return n;
}

static char *lire_presse_papier(void)
{
	FILE *p = popen("wl-paste --no-newline --type text 2>/dev/null", "r");
	if (!p)
		return NULL;
	size_t n = 0, cap = 4096;
	char *d = malloc(cap);
	for (;;) {
		if (n + 4096 > cap) {
			if (cap > PC_MAX_MESSAGE * 4)
				break;
			cap *= 2;
			char *e = realloc(d, cap);
			if (!e)
				break;
			d = e;
		}
		size_t k = fread(d + n, 1, cap - n - 1, p);
		if (!k)
			break;
		n += k;
	}
	pclose(p);
	d[n] = '\0';
	return d;
}

void coeur_presse_papier(const char *dest_id)
{
	char *texte = lire_presse_papier();
	pthread_mutex_lock(&C.m);
	if (!texte || !texte[0])
		coeur_annoncer("Le presse-papier est vide.");
	else {
		retenir_pp(texte);
		int n = envoyer_pp(texte, dest_id, true);
		if (!dest_id)
			coeur_annoncer(n ? "Presse-papier envoyé." : "Aucun appareil joignable.");
	}
	pthread_mutex_unlock(&C.m);
	free(texte);
}

static int b64_val(int c)
{
	if (c >= 'A' && c <= 'Z')
		return c - 'A';
	if (c >= 'a' && c <= 'z')
		return c - 'a' + 26;
	if (c >= '0' && c <= '9')
		return c - '0' + 52;
	if (c == '+')
		return 62;
	if (c == '/')
		return 63;
	return -1;
}

/* décode du base64 sur place ; renvoie la longueur */
static size_t b64_decoder(char *s)
{
	size_t k = 0;
	unsigned acc = 0;
	int bits = 0;
	for (char *p = s; *p; p++) {
		int v = b64_val((unsigned char)*p);
		if (v < 0)
			continue;
		acc = (acc << 6) | v;
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			s[k++] = (char)((acc >> bits) & 0xff);
		}
	}
	s[k] = '\0';
	return k;
}

/* le fil du presse-papier : wl-paste --watch donne chaque nouveau texte copié (une ligne en
 * base64 par changement) ; envoyé tout seul aux appareils en ligne si le réglage le permet */
static void *presse_papier(void *arg)
{
	(void)arg;
	for (int essai = 0;; essai++) {
		int fds[2];
		if (pipe2(fds, O_CLOEXEC) < 0)
			return NULL;
		pid_t p = fork();
		if (p == 0) {
			dup2(fds[1], 1);
			int nul = open("/dev/null", O_RDWR);
			if (nul >= 0)
				dup2(nul, 0), dup2(nul, 2);
			execlp("wl-paste", "wl-paste", "--no-newline", "--type", "text", "--watch", "sh", "-c",
			       "base64 -w0; echo", (char *)NULL);
			_exit(127);
		}
		close(fds[1]);
		pid_pp = p;
		FILE *f = fdopen(fds[0], "r");
		bool premier = true;
		char *ligne = NULL;
		size_t cap = 0;
		pthread_mutex_lock(&C.m);
		C.presse_papier_ok = p > 0;
		pthread_mutex_unlock(&C.m);
		while (f && getline(&ligne, &cap, f) > 0) {
			b64_decoder(ligne);
			pthread_mutex_lock(&C.m);
			bool nouveau = ligne[0] && (!dernier_pp || strcmp(dernier_pp, ligne));
			if (nouveau)
				retenir_pp(ligne);
			/* le premier texte est celui déjà là au démarrage : on ne l'envoie pas */
			if (nouveau && !premier && C.auto_presse_papier)
				envoyer_pp(ligne, NULL, false);
			pthread_mutex_unlock(&C.m);
			premier = false;
		}
		free(ligne);
		if (f)
			fclose(f);
		else
			close(fds[0]);
		if (p > 0)
			waitpid(p, NULL, 0);
		pthread_mutex_lock(&C.m);
		C.presse_papier_ok = false;
		pthread_mutex_unlock(&C.m);
		coeur_reveiller();
		/* wl-paste absent ou compositeur sans « data control » : on réessaie de temps en temps */
		sleep(essai < 3 ? 5 : 60);
	}
	return NULL;
}

/* ----------------------------------------------------------------- batterie */

static bool lire_batterie(int *niveau, bool *charge)
{
	DIR *d = opendir("/sys/class/power_supply");
	if (!d)
		return false;
	struct dirent *e;
	bool ok = false;
	while (!ok && (e = readdir(d))) {
		if (strncmp(e->d_name, "BAT", 3))
			continue;
		char ch[600], v[64] = "";
		snprintf(ch, sizeof ch, "/sys/class/power_supply/%s/capacity", e->d_name);
		FILE *f = fopen(ch, "r");
		if (!f)
			continue;
		ok = fgets(v, sizeof v, f) != NULL;
		fclose(f);
		*niveau = atoi(v);
		snprintf(ch, sizeof ch, "/sys/class/power_supply/%s/status", e->d_name);
		v[0] = '\0';
		if ((f = fopen(ch, "r"))) {
			if (!fgets(v, sizeof v, f))
				v[0] = '\0';
			fclose(f);
		}
		*charge = !strncmp(v, "Charging", 8) || !strncmp(v, "Full", 4);
	}
	closedir(d);
	return ok;
}

static void *batterie(void *arg)
{
	(void)arg;
	for (;;) {
		int n;
		bool ch;
		if (lire_batterie(&n, &ch)) {
			pthread_mutex_lock(&C.m);
			if (n != C.batterie || ch != C.charge) {
				C.batterie = n;
				C.charge = ch;
				char e[200];
				champs_batterie(e, sizeof e);
				diffuser("state", e, false);
			}
			pthread_mutex_unlock(&C.m);
		}
		sleep(60);
	}
	return NULL;
}

/* ------------------------------------------------------------------- envois */

static int envoi_fd = -1;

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
	int r = 0;
	for (int i = 0; i < C.nrec; i++)
		if (!C.rec[i].fini)
			C.rec[r++] = C.rec[i];
	C.nrec = r;
	pthread_mutex_unlock(&C.m);
	coeur_reveiller();
}

/* verrou pris */
static void ajouter_envoi(const char *chemin, const char *nom, long long taille, const struct appareil *a)
{
	if (C.nenv >= MAX_ENVOIS) {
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
	snprintf(e->dest_id, sizeof e->dest_id, "%s", a->id);
	snprintf(e->dest_nom, sizeof e->dest_nom, "%s", a->nom);
	e->etat = E_ATTENTE;
	snprintf(e->phase, sizeof e->phase, "En attente");
}

static int parcourir(const char *chemin, const char *rel, const struct appareil *a, int profondeur)
{
	struct stat sb;
	if (stat(chemin, &sb) != 0)
		return 0;
	if (S_ISREG(sb.st_mode)) {
		ajouter_envoi(chemin, rel, sb.st_size, a);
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
		n += parcourir(c, r, a, profondeur + 1);
	}
	closedir(d);
	return n;
}

int coeur_envoyer(const char *chemin, const char *dest_id)
{
	pthread_mutex_lock(&C.m);
	struct appareil *a = pair_par_id(dest_id);
	int n = 0;
	if (a) {
		char tmp[1100];
		snprintf(tmp, sizeof tmp, "%s", chemin);
		size_t l = strlen(tmp);
		while (l > 1 && tmp[l - 1] == '/')
			tmp[--l] = '\0';
		const char *base = strrchr(tmp, '/');
		/* un dossier garde son nom : « Photos/2024/a.jpg » (sous-dossiers recréés à l'arrivée) */
		n = parcourir(tmp, base ? base + 1 : tmp, a, 0);
		pthread_cond_broadcast(&C.cond);
	}
	pthread_mutex_unlock(&C.m);
	coeur_reveiller();
	return n;
}

enum { TV_OK, TV_RESEAU, TV_DEFINITIF };

/* PUT /transfers/<tid>?offset=N : le fichier en flux continu à partir de N */
static int televerser(struct cnx *c, const struct envoi *e, const char *tid, const char *au, long long offset,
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
		 tid, offset, au, nomc, e->taille, e->taille - offset);
	int r = cnx_ecrire(c, t.d, t.n);
	tp_liberer(&t);
	if (r < 0) {
		close(fd);
		return TV_RESEAU;
	}
	cnx_delai(c, 20);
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

/* adresse du serveur de fichiers de l'appareil (vérifie sa présence si besoin) : 0 = trouvée */
static int adresse_fichiers(const char *id, struct appareil *out)
{
	for (int essai = 0; essai < 2; essai++) {
		pthread_mutex_lock(&C.m);
		struct appareil *a = pair_par_id(id);
		if (!a) {
			pthread_mutex_unlock(&C.m);
			return -1;
		}
		*out = *a;
		bool ok = a->presence == PR_EN_LIGNE && a->hote[0] && a->port_fichiers > 0;
		if (!ok && !essai) { /* on le revérifie tout de suite, et on attend (6 s au plus) */
			a->prochain = 0;
			pthread_cond_broadcast(&C.cond);
			double limite = coeur_horloge() + 6;
			while (coeur_horloge() < limite) {
				attendre_cond(0.3);
				a = pair_par_id(id);
				if (!a || (!a->verif && a->prochain > coeur_horloge()))
					break;
			}
		}
		pthread_mutex_unlock(&C.m);
		if (ok)
			return 0;
	}
	return -1;
}

static void envoyer_un(struct envoi e)
{
	struct appareil p;
	char err[300] = "";
	phase(e.num, "Connexion…");
	if (adresse_fichiers(e.dest_id, &p) < 0) {
		pthread_mutex_lock(&C.m);
		bool connu = pair_par_id(e.dest_id) != NULL;
		pthread_mutex_unlock(&C.m);
		terminer(e.num, E_ERREUR, connu ? "« %s » n'est pas joignable (ou n'accepte pas de fichiers). Renvoie-le "
			 "quand il est en ligne : l'envoi reprendra là où il s'est arrêté." : "« %s » n'est plus associé.",
			 e.dest_nom);
		return;
	}
	snprintf(e.hote, sizeof e.hote, "%s", p.hote);
	e.port = p.port_fichiers;

	/* même expéditeur + même nom + même taille → même identifiant : renvoyer reprend */
	char tid[17], au[300], cle_t[700];
	struct xxh64 h;
	xxh64_init(&h);
	snprintf(cle_t, sizeof cle_t, "%s|%s|%lld", C.moi.id, e.nom, e.taille);
	xxh64_add(&h, cle_t, strlen(cle_t));
	xxh64_hex(&h, tid);
	auth(&p, au, sizeof au);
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
				 "bon appareil. Si l'appli y a été réinstallée, oublie-le et associe-le à nouveau.");
			return;
		}
		if (r < 0)
			goto reessayer;
		pthread_mutex_lock(&C.m);
		envoi_fd = c.fd;
		pthread_mutex_unlock(&C.m);

		char *rep = NULL;
		int st = client_json(&c, "GET", chemin_tid, au, NULL, 1800, &rep);
		struct json *j = st == 200 ? json_lire(rep) : NULL;
		free(rep);
		cnx_fermer(&c);
		if (st == 401) {
			terminer(e.num, E_ERREUR, "L'autre appareil ne te reconnaît plus : oublie-le et associe-les à nouveau.");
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

		if ((long long)h.total != offset) {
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
			r = televerser(&c, &e, tid, au, offset, &h, &statut, err, sizeof err);
			cnx_fermer(&c);
			pthread_mutex_lock(&C.m);
			envoi_fd = -1;
			x = envoi_num(e.num);
			if (x && x->envoye > avant)
				echecs = 0;
			pthread_mutex_unlock(&C.m);
			if (r == TV_DEFINITIF) {
				terminer(e.num, E_ERREUR, "%s", err);
				return;
			}
			if (r == TV_RESEAU || statut != 200) {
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
		st = client_json(&c, "POST", ch_fin, au, corps, 1800, &rep);
		cnx_fermer(&c);
		j = rep ? json_lire(rep) : NULL;
		free(rep);
		if (st == 200) {
			pthread_mutex_lock(&C.m);
			x = envoi_num(e.num);
			if (x)
				x->envoye = e.taille;
			pthread_mutex_unlock(&C.m);
			terminer(e.num, E_FINI, "Envoyé à « %s »", e.dest_nom);
			json_liberer(j);
			return;
		}
		json_liberer(j);
		if (st == 422 && !recommence) {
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
		/* il a peut-être changé d'adresse entre-temps */
		struct appareil q;
		if (adresse_fichiers(e.dest_id, &q) == 0) {
			snprintf(e.hote, sizeof e.hote, "%s", q.hote);
			e.port = q.port_fichiers;
		}
	}
	if (annule(e.num))
		terminer(e.num, E_ANNULE, "Annulé");
}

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
	pthread_mutex_init(&C.m, NULL);
	pthread_cond_init(&C.cond, NULL);
	C.batterie = -1;
	C.auto_presse_papier = true;
	C.reveil[0] = C.reveil[1] = -1;
	if (pipe2(C.reveil, O_CLOEXEC | O_NONBLOCK) < 0)
		return -1;
	if (identite_charger(&C.moi, C.erreur, sizeof C.erreur) < 0)
		return -1;
	ctx_serveur = C.moi.serveur;
	pairs_charger();
	adresses_charger();
	reglages_charger();
	dossier_recus();
	char d[1100];
	snprintf(d, sizeof d, "%s/.plume-partiel", C.recus);
	creer_dossiers(d);
	nettoyer_partiels();

	C.serveur_ok = ecouter(PC_PORT, false);
	if (!C.serveur_ok)
		snprintf(C.erreur, sizeof C.erreur, "Le port %d est déjà pris : Plume Connect tourne-t-il déjà (l'appli "
			 "Flutter, par exemple) ? Le téléphone ne pourra pas joindre ce PC.", PC_PORT);
	C.fichiers_ok = ecouter(PC_PORT_FICHIERS, true);
	pthread_t t;
	sudp = ouvrir_udp();
	if (sudp >= 0)
		C.decouverte_ok = pthread_create(&t, NULL, decouverte, NULL) == 0;
	int n;
	bool ch;
	if (lire_batterie(&n, &ch)) {
		C.batterie = n;
		C.charge = ch;
	}
	pthread_create(&t, NULL, presence, NULL);
	pthread_create(&t, NULL, envois, NULL);
	pthread_create(&t, NULL, batterie, NULL);
	pthread_create(&t, NULL, presse_papier, NULL);
	return 0;
}
