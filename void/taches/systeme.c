/*
 * plume-taches — lecture du système dans /proc et /sys, une fois par seconde.
 *   processus : /proc/PID/{stat,statm,cmdline,io}     processeur : /proc/stat, /proc/cpuinfo
 *   mémoire : /proc/meminfo     disques : /proc/diskstats + /sys/block     réseau : /proc/net/dev
 *   fenêtres (applications) : swaymsg -t get_tree | jq
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <ifaddrs.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "taches.h"

static double maintenant(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

/* lit un petit fichier entier ; renvoie le nombre d'octets lus (0 si illisible) */
static size_t lire(const char *chemin, char *buf, size_t cap)
{
	FILE *f = fopen(chemin, "r");
	if (!f) {
		buf[0] = '\0';
		return 0;
	}
	size_t n = fread(buf, 1, cap - 1, f);
	fclose(f);
	buf[n] = '\0';
	return n;
}

static void sans_fin_de_ligne(char *s)
{
	size_t n = strlen(s);
	while (n && (s[n - 1] == '\n' || s[n - 1] == ' '))
		s[--n] = '\0';
}

/* ------------------------------------------------------------------ fenêtres */

#define MAX_FEN 512
static struct { pid_t pid; char app[64]; } fen[MAX_FEN];
static int nfen;

/* nom lisible d'une application : Name[fr]= ou Name= de son fichier .desktop */
static void nom_application(const char *app_id, char *out, size_t cap)
{
	static struct { char id[64], nom[64]; } cache[128];
	static int ncache;
	for (int i = 0; i < ncache; i++)
		if (!strcmp(cache[i].id, app_id)) {
			snprintf(out, cap, "%s", cache[i].nom);
			return;
		}
	const char *home = getenv("HOME");
	char dirs[5][256];
	snprintf(dirs[0], 256, "/usr/share/applications");
	snprintf(dirs[1], 256, "/usr/local/share/applications");
	snprintf(dirs[2], 256, "%s/.local/share/applications", home ? home : "/");
	snprintf(dirs[3], 256, "/var/lib/flatpak/exports/share/applications");
	snprintf(dirs[4], 256, "%s/.local/share/flatpak/exports/share/applications", home ? home : "/");
	char nom[64] = "", nom_fr[64] = "";
	for (int d = 0; d < 5 && !nom[0]; d++) {
		for (int essai = 0; essai < 2 && !nom[0]; essai++) {
			char id[64], chemin[400];
			snprintf(id, sizeof id, "%s", app_id);
			if (essai)
				for (char *c = id; *c; c++)
					*c = tolower((unsigned char)*c);
			snprintf(chemin, sizeof chemin, "%s/%s.desktop", dirs[d], id);
			FILE *f = fopen(chemin, "r");
			if (!f)
				continue;
			char l[512];
			bool entree = false;
			while (fgets(l, sizeof l, f)) {
				sans_fin_de_ligne(l);
				if (l[0] == '[') {
					if (entree)
						break; /* seulement [Desktop Entry] */
					entree = !strcmp(l, "[Desktop Entry]");
				} else if (entree && !strncmp(l, "Name=", 5) && !nom[0]) {
					snprintf(nom, sizeof nom, "%s", l + 5);
				} else if (entree && !strncmp(l, "Name[fr]=", 9) && !nom_fr[0]) {
					snprintf(nom_fr, sizeof nom_fr, "%s", l + 9);
				}
			}
			fclose(f);
		}
	}
	if (nom_fr[0])
		snprintf(nom, sizeof nom, "%s", nom_fr);
	if (!nom[0]) { /* pas de .desktop : l'identifiant, avec une majuscule */
		snprintf(nom, sizeof nom, "%s", app_id);
		nom[0] = toupper((unsigned char)nom[0]);
	}
	if (ncache < 128) {
		snprintf(cache[ncache].id, sizeof cache[ncache].id, "%s", app_id);
		snprintf(cache[ncache].nom, sizeof cache[ncache].nom, "%s", nom);
		ncache++;
	}
	snprintf(out, cap, "%s", nom);
}

void sys_fenetres(struct systeme *s)
{
	(void)s;
	FILE *f = popen("swaymsg -t get_tree 2>/dev/null | jq -r '.. | objects | select((.pid? // 0) > 0)"
			" | \"\\(.pid) \\(.app_id // .window_properties.class // \"\")\"' 2>/dev/null", "r");
	if (!f)
		return;
	int n = 0;
	char l[256];
	while (n < MAX_FEN && fgets(l, sizeof l, f)) {
		sans_fin_de_ligne(l);
		char *sp = strchr(l, ' ');
		fen[n].pid = atoi(l);
		if (fen[n].pid <= 0)
			continue;
		const char *id = sp ? sp + 1 : "";
		if (id[0])
			nom_application(id, fen[n].app, sizeof fen[n].app);
		else
			fen[n].app[0] = '\0';
		n++;
	}
	pclose(f);
	nfen = n;
}

static const char *fenetre_de(pid_t pid)
{
	for (int i = 0; i < nfen; i++)
		if (fen[i].pid == pid)
			return fen[i].app;
	return NULL;
}

/* ---------------------------------------------------------------- processus */

static struct proc prec[MAX_PROC];
static int nprec;

/* index pid → position dans s->p (adressage ouvert) */
#define HT 16384
static int ht[HT];
static void ht_vider(void) { memset(ht, -1, sizeof ht); }
static void ht_mettre(pid_t pid, int i)
{
	unsigned h = (unsigned)pid * 2654435761u % HT;
	while (ht[h] >= 0)
		h = (h + 1) % HT;
	ht[h] = i;
}
static int ht_trouver(struct systeme *s, pid_t pid)
{
	unsigned h = (unsigned)pid * 2654435761u % HT;
	for (int k = 0; k < HT && ht[h] >= 0; k++, h = (h + 1) % HT)
		if (s->p[ht[h]].pid == pid)
			return ht[h];
	return -1;
}

struct proc *sys_proc(struct systeme *s, pid_t pid)
{
	int i = ht_trouver(s, pid);
	return i >= 0 ? &s->p[i] : NULL;
}

static const char *utilisateur(uid_t uid)
{
	static struct { uid_t uid; char nom[32]; } cache[64];
	static int n;
	for (int i = 0; i < n; i++)
		if (cache[i].uid == uid)
			return cache[i].nom;
	struct passwd *pw = getpwuid(uid);
	char nom[32];
	if (pw)
		snprintf(nom, sizeof nom, "%s", pw->pw_name);
	else
		snprintf(nom, sizeof nom, "%u", (unsigned)uid);
	if (n < 64) {
		cache[n].uid = uid;
		snprintf(cache[n].nom, sizeof cache[n].nom, "%s", nom);
		return cache[n++].nom;
	}
	static char tmp[32];
	snprintf(tmp, sizeof tmp, "%s", nom);
	return tmp;
}

static bool lire_proc(pid_t pid, struct proc *p, long page_kio)
{
	char chemin[64], buf[4096];
	snprintf(chemin, sizeof chemin, "/proc/%d/stat", pid);
	if (!lire(chemin, buf, sizeof buf))
		return false;
	char *ouv = strchr(buf, '('), *ferm = strrchr(buf, ')');
	if (!ouv || !ferm || ferm < ouv)
		return false;
	char comm[64];
	size_t lc = (size_t)(ferm - ouv - 1);
	if (lc >= sizeof comm)
		lc = sizeof comm - 1;
	memcpy(comm, ouv + 1, lc);
	comm[lc] = '\0';
	char etat;
	int ppid;
	unsigned long long ut, st;
	long nth;
	/* après « ) » : état(3) ppid(4) … utime(14) stime(15) … num_threads(20) */
	if (sscanf(ferm + 2, "%c %d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu %*d %*d %*d %*d %ld",
		   &etat, &ppid, &ut, &st, &nth) != 5)
		return false;
	/* fils du thread noyau kthreadd (pid 2) : threads du noyau, cachés comme sous Windows */
	if (pid == 2 || ppid == 2)
		return false;
	memset(p, 0, sizeof *p);
	p->pid = pid;
	p->ppid = ppid;
	p->etat = etat;
	p->ticks = ut + st;
	p->threads = (int)nth;

	snprintf(chemin, sizeof chemin, "/proc/%d/statm", pid);
	unsigned long taille, res, part;
	if (lire(chemin, buf, sizeof buf) && sscanf(buf, "%lu %lu %lu", &taille, &res, &part) == 3)
		p->mem = (res > part ? res - part : 0) * page_kio;

	snprintf(chemin, sizeof chemin, "/proc/%d/cmdline", pid);
	size_t n = lire(chemin, buf, sizeof buf);
	const char *nom = comm;
	char argv0[256] = "";
	if (n) {
		snprintf(argv0, sizeof argv0, "%s", buf);
		const char *base = strrchr(argv0, '/');
		base = base ? base + 1 : argv0;
		/* comm est tronqué à 15 caractères : on prend alors le nom du programme */
		if (strlen(comm) >= 15 && base[0])
			nom = base;
		for (size_t i = 0; i + 1 < n; i++)
			if (!buf[i])
				buf[i] = ' ';
		snprintf(p->cmd, sizeof p->cmd, "%s", buf);
		sans_fin_de_ligne(p->cmd);
	} else {
		snprintf(p->cmd, sizeof p->cmd, "[%s]", comm);
	}
	snprintf(p->nom, sizeof p->nom, "%s", nom);

	struct stat sb;
	snprintf(chemin, sizeof chemin, "/proc/%d", pid);
	if (stat(chemin, &sb) == 0)
		p->uid = sb.st_uid;
	snprintf(p->user, sizeof p->user, "%s", utilisateur(p->uid));

	/* octets réellement lus / écrits sur disque (lisible pour ses propres processus) */
	snprintf(chemin, sizeof chemin, "/proc/%d/io", pid);
	if (lire(chemin, buf, sizeof buf)) {
		unsigned long long rb = 0, wb = 0;
		char *l = strstr(buf, "read_bytes:");
		if (l)
			rb = strtoull(l + 11, NULL, 10);
		l = strstr(buf, "\nwrite_bytes:");
		if (l)
			wb = strtoull(l + 13, NULL, 10);
		p->io = rb + wb;
		p->io_ok = true;
	}
	return true;
}

static void mesurer_processus(struct systeme *s, unsigned long long dtotal)
{
	memcpy(prec, s->p, sizeof(struct proc) * s->np);
	nprec = s->np;
	long page_kio = sysconf(_SC_PAGESIZE) / 1024;
	DIR *d = opendir("/proc");
	if (!d)
		return;
	int n = 0, threads = 0;
	struct dirent *e;
	while ((e = readdir(d)) && n < MAX_PROC) {
		if (!isdigit((unsigned char)e->d_name[0]))
			continue;
		if (lire_proc(atoi(e->d_name), &s->p[n], page_kio)) {
			threads += s->p[n].threads;
			n++;
		}
	}
	closedir(d);
	s->np = n;
	s->threads = threads;
	s->nproc = n;

	/* consommation sur la dernière seconde, par différence avec la mesure précédente */
	ht_vider();
	for (int i = 0; i < nprec; i++)
		ht_mettre(prec[i].pid, i);
	for (int i = 0; i < n; i++) {
		struct proc *p = &s->p[i];
		unsigned h = (unsigned)p->pid * 2654435761u % HT;
		int j = -1;
		for (int k = 0; k < HT && ht[h] >= 0; k++, h = (h + 1) % HT)
			if (prec[ht[h]].pid == p->pid) {
				j = ht[h];
				break;
			}
		if (j >= 0 && dtotal) {
			unsigned long long dt = p->ticks >= prec[j].ticks ? p->ticks - prec[j].ticks : 0;
			p->cpu = 100.0 * dt / dtotal;
			if (p->cpu > 100)
				p->cpu = 100;
			if (p->io_ok && prec[j].io_ok && s->dt > 0 && p->io >= prec[j].io)
				p->disque = (p->io - prec[j].io) / s->dt;
		}
	}

	/* applications : le processus qui a une fenêtre, et tous ses descendants */
	ht_vider();
	for (int i = 0; i < n; i++)
		ht_mettre(s->p[i].pid, i);
	for (int i = 0; i < n; i++) {
		struct proc *p = &s->p[i];
		const char *app = fenetre_de(p->pid);
		if (app) {
			p->fenetre = true;
			p->chef = p->pid;
			snprintf(p->app, sizeof p->app, "%s", app[0] ? app : p->nom);
			continue;
		}
		pid_t q = p->ppid;
		for (int prof = 0; prof < 64 && q > 1; prof++) {
			if (fenetre_de(q)) {
				p->chef = q;
				break;
			}
			int k = ht_trouver(s, q);
			if (k < 0)
				break;
			q = s->p[k].ppid;
		}
	}
}

/* ---------------------------------------------------------------- processeur */

static void pousser(double *h, double v)
{
	memmove(h, h + 1, sizeof(double) * (HIST - 1));
	h[HIST - 1] = v;
}

static unsigned long long mesurer_cpu(struct systeme *s)
{
	char buf[65536];
	if (!lire("/proc/stat", buf, sizeof buf))
		return 0;
	unsigned long long dtotal = 0;
	int ncpu = 0;
	for (char *l = buf; l && *l; l = strchr(l, '\n'), l = l ? l + 1 : NULL) {
		if (strncmp(l, "cpu", 3))
			break;
		unsigned long long v[8] = { 0 };
		int idx = -1;
		const char *apres = l + 3;
		if (isdigit((unsigned char)*apres))
			idx = (int)strtol(apres, (char **)&apres, 10);
		sscanf(apres, "%llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6],
		       &v[7]);
		unsigned long long total = 0, idle = v[3] + v[4];
		for (int i = 0; i < 8; i++)
			total += v[i];
		if (idx < 0) {
			dtotal = total - s->cpu_total;
			unsigned long long didle = idle - s->cpu_idle;
			s->cpu = s->cpu_total && dtotal ? 100.0 * (dtotal - didle) / dtotal : 0;
			s->cpu_total = total;
			s->cpu_idle = idle;
		} else if (idx < MAX_CPU) {
			unsigned long long dt = total - s->c_total[idx], di = idle - s->c_idle[idx];
			s->coeur[idx] = s->c_total[idx] && dt ? 100.0 * (dt - di) / dt : 0;
			s->c_total[idx] = total;
			s->c_idle[idx] = idle;
			if (idx + 1 > ncpu)
				ncpu = idx + 1;
		}
	}
	s->ncpu = ncpu;
	pousser(s->hist_cpu, s->cpu);

	/* fréquence moyenne actuelle */
	if (lire("/proc/cpuinfo", buf, sizeof buf)) {
		double somme = 0;
		int n = 0;
		for (char *l = strstr(buf, "cpu MHz"); l; l = strstr(l + 1, "cpu MHz")) {
			char *dp = strchr(l, ':');
			if (dp) {
				somme += atof(dp + 1);
				n++;
			}
		}
		s->ghz = n ? somme / n / 1000 : 0;
	}
	char up[64];
	if (lire("/proc/uptime", up, sizeof up))
		s->uptime = atof(up);
	return dtotal;
}

static void decrire_cpu(struct systeme *s)
{
	static char buf[1 << 20];
	if (!lire("/proc/cpuinfo", buf, sizeof buf))
		return;
	char *l = strstr(buf, "model name");
	if (l && (l = strchr(l, ':'))) {
		l++;
		while (*l == ' ' || *l == '\t')
			l++;
		size_t n = strcspn(l, "\n");
		if (n >= sizeof s->modele_cpu)
			n = sizeof s->modele_cpu - 1;
		memcpy(s->modele_cpu, l, n);
		s->modele_cpu[n] = '\0';
	}
	/* cœurs physiques : « cpu cores » × nombre de « physical id » différents */
	int coeurs = 0, ids[64], nid = 0;
	for (char *c = strstr(buf, "cpu cores"); c; c = strstr(c + 1, "cpu cores")) {
		char *dp = strchr(c, ':');
		if (dp) {
			coeurs = atoi(dp + 1);
			break;
		}
	}
	for (char *c = strstr(buf, "physical id"); c; c = strstr(c + 1, "physical id")) {
		char *dp = strchr(c, ':');
		if (!dp)
			continue;
		int id = atoi(dp + 1), deja = 0;
		for (int i = 0; i < nid; i++)
			deja |= ids[i] == id;
		if (!deja && nid < 64)
			ids[nid++] = id;
	}
	s->coeurs = coeurs ? coeurs * (nid ? nid : 1) : 0;
}

/* ------------------------------------------------------------------ mémoire */

static void mesurer_memoire(struct systeme *s)
{
	char buf[8192];
	if (!lire("/proc/meminfo", buf, sizeof buf))
		return;
	unsigned long cached = 0, buffers = 0, sreclaim = 0;
	struct { const char *cle; unsigned long *v; } champs[] = {
		{ "MemTotal:", &s->mem_total }, { "MemAvailable:", &s->mem_dispo }, { "Cached:", &cached },
		{ "Buffers:", &buffers },       { "SReclaimable:", &sreclaim },      { "SwapTotal:", &s->swap_total },
		{ "SwapFree:", &s->swap_libre },
	};
	for (size_t i = 0; i < sizeof champs / sizeof champs[0]; i++) {
		char motif[32];
		snprintf(motif, sizeof motif, "\n%s", champs[i].cle);
		char *l = strstr(buf, motif);
		if (!l && !strncmp(buf, champs[i].cle, strlen(champs[i].cle)))
			l = buf - 1;
		if (l)
			*champs[i].v = strtoul(l + 1 + strlen(champs[i].cle), NULL, 10);
	}
	s->mem_cache = cached + buffers + sreclaim;
	double util = s->mem_total ? 100.0 * (s->mem_total - s->mem_dispo) / s->mem_total : 0;
	pousser(s->hist_mem, util);
}

/* ------------------------------------------------------------------ disques */

static struct disque *disque_nomme(struct systeme *s, const char *nom, bool creer)
{
	for (int i = 0; i < s->nd; i++)
		if (!strcmp(s->d[i].nom, nom))
			return &s->d[i];
	if (!creer || s->nd >= MAX_DISQUE)
		return NULL;
	struct disque *d = &s->d[s->nd++];
	memset(d, 0, sizeof *d);
	snprintf(d->nom, sizeof d->nom, "%s", nom);
	char chemin[128], buf[128];
	snprintf(chemin, sizeof chemin, "/sys/block/%s/device/model", nom);
	lire(chemin, buf, sizeof buf);
	sans_fin_de_ligne(buf);
	snprintf(d->modele, sizeof d->modele, "%s", buf);
	snprintf(chemin, sizeof chemin, "/sys/block/%s/size", nom);
	if (lire(chemin, buf, sizeof buf))
		d->capacite = atof(buf) * 512;
	return d;
}

static void mesurer_disques(struct systeme *s)
{
	char buf[32768];
	if (!lire("/proc/diskstats", buf, sizeof buf))
		return;
	for (int i = 0; i < s->nd; i++)
		s->d[i].vu = false;
	for (char *l = buf; l && *l; l = strchr(l, '\n'), l = l ? l + 1 : NULL) {
		char nom[32];
		unsigned long long lus, ecrits, actif;
		if (sscanf(l, "%*u %*u %31s %*u %*u %llu %*u %*u %*u %llu %*u %*u %llu", nom, &lus, &ecrits, &actif) != 4)
			continue;
		/* vrais disques seulement : un dossier dans /sys/block avec un appareil derrière
		 * (pas les partitions, ni loop, zram, ram, dm-…) */
		char chemin[128];
		struct stat sb;
		snprintf(chemin, sizeof chemin, "/sys/block/%s/device", nom);
		if (stat(chemin, &sb) != 0)
			continue;
		bool nouveau = !disque_nomme(s, nom, false);
		struct disque *d = disque_nomme(s, nom, true);
		if (!d)
			continue;
		d->vu = true;
		if (!nouveau && s->dt > 0) {
			d->lecture = (lus - d->lus) * 512.0 / s->dt;
			d->ecriture = (ecrits - d->ecrits) * 512.0 / s->dt;
			d->activite = (actif - d->actif_ms) / (s->dt * 10.0);
			if (d->activite > 100)
				d->activite = 100;
		}
		d->lus = lus;
		d->ecrits = ecrits;
		d->actif_ms = actif;
		pousser(d->hist, d->activite);
	}
	int k = 0;
	for (int i = 0; i < s->nd; i++)
		if (s->d[i].vu)
			s->d[k++] = s->d[i];
	s->nd = k;
}

/* ------------------------------------------------------------------- réseau */

static bool interface_visible(const char *nom)
{
	static const char *virtuelles[] = { "lo", "veth", "br-", "docker", "virbr", "vnet", NULL };
	for (int i = 0; virtuelles[i]; i++)
		if (!strncmp(nom, virtuelles[i], strlen(virtuelles[i])))
			return false;
	char chemin[128], etat[32];
	snprintf(chemin, sizeof chemin, "/sys/class/net/%s/operstate", nom);
	lire(chemin, etat, sizeof etat);
	sans_fin_de_ligne(etat);
	return strcmp(etat, "down") != 0; /* « up », ou « unknown » pour les VPN */
}

static void mesurer_reseau(struct systeme *s)
{
	char buf[16384];
	if (!lire("/proc/net/dev", buf, sizeof buf))
		return;
	for (int i = 0; i < s->nr; i++)
		s->r[i].vu = false;
	struct ifaddrs *ifa = NULL;
	getifaddrs(&ifa);
	for (char *l = buf; l && *l; l = strchr(l, '\n'), l = l ? l + 1 : NULL) {
		char *dp = strchr(l, ':');
		char *nl = strchr(l, '\n');
		if (!dp || (nl && dp > nl))
			continue;
		char nom[32];
		const char *debut = l;
		while (*debut == ' ')
			debut++;
		size_t n = (size_t)(dp - debut);
		if (n == 0 || n >= sizeof nom)
			continue;
		memcpy(nom, debut, n);
		nom[n] = '\0';
		unsigned long long rx, tx;
		if (sscanf(dp + 1, "%llu %*u %*u %*u %*u %*u %*u %*u %llu", &rx, &tx) != 2 || !interface_visible(nom))
			continue;
		struct reseau *r = NULL;
		for (int i = 0; i < s->nr; i++)
			if (!strcmp(s->r[i].nom, nom))
				r = &s->r[i];
		bool nouveau = !r;
		if (!r) {
			if (s->nr >= MAX_RESEAU)
				continue;
			r = &s->r[s->nr++];
			memset(r, 0, sizeof *r);
			snprintf(r->nom, sizeof r->nom, "%s", nom);
			char chemin[128];
			struct stat sb;
			snprintf(chemin, sizeof chemin, "/sys/class/net/%s/wireless", nom);
			r->wifi = stat(chemin, &sb) == 0;
		}
		r->vu = true;
		if (!nouveau && s->dt > 0) {
			r->reception = (rx - r->recus) / s->dt;
			r->envoi = (tx - r->envoyes) / s->dt;
		}
		r->recus = rx;
		r->envoyes = tx;
		pousser(r->hist_r, r->reception);
		pousser(r->hist_e, r->envoi);
		r->ipv4[0] = '\0';
		for (struct ifaddrs *a = ifa; a; a = a->ifa_next)
			if (a->ifa_addr && a->ifa_addr->sa_family == AF_INET && !strcmp(a->ifa_name, nom))
				inet_ntop(AF_INET, &((struct sockaddr_in *)a->ifa_addr)->sin_addr, r->ipv4, sizeof r->ipv4);
	}
	if (ifa)
		freeifaddrs(ifa);
	int k = 0;
	for (int i = 0; i < s->nr; i++)
		if (s->r[i].vu)
			s->r[k++] = s->r[i];
	s->nr = k;
}

/* ------------------------------------------------------------------- public */

void sys_init(struct systeme *s)
{
	memset(s, 0, sizeof *s);
	decrire_cpu(s);
	sys_fenetres(s);
	sys_mesurer(s); /* première mesure : sert de point de départ aux différences */
}

void sys_mesurer(struct systeme *s)
{
	double t = maintenant();
	s->dt = s->t_prec > 0 ? t - s->t_prec : 0;
	s->t_prec = t;
	unsigned long long dtotal = mesurer_cpu(s);
	mesurer_processus(s, dtotal);
	mesurer_memoire(s);
	mesurer_disques(s);
	mesurer_reseau(s);
	s->tour++;
}

/* nombres à la française : virgule, unités Ko Mo Go (base 1024, comme Windows) */
static void unites(double v, const char *const *u, int nu, char *buf, int cap)
{
	int i = 0;
	while (v >= 1024 && i < nu - 1) {
		v /= 1024;
		i++;
	}
	if (i == 0 || v >= 100)
		snprintf(buf, cap, "%.0f %s", v, u[i]);
	else
		snprintf(buf, cap, "%.1f %s", v, u[i]);
	char *p = strchr(buf, '.');
	if (p)
		*p = ',';
}

void format_octets(double o, char *buf, int cap)
{
	static const char *const u[] = { "o", "Ko", "Mo", "Go", "To" };
	unites(o, u, 5, buf, cap);
}

void format_debit(double o, char *buf, int cap)
{
	static const char *const u[] = { "o/s", "Ko/s", "Mo/s", "Go/s" };
	unites(o, u, 4, buf, cap);
}

void format_duree(double sec, char *buf, int cap)
{
	long s = (long)sec;
	snprintf(buf, cap, "%ld:%02ld:%02ld:%02ld", s / 86400, s / 3600 % 24, s / 60 % 60, s % 60);
}
