/* plume-lanceur — la recherche au-delà des applis : fichiers du dossier personnel et calculs. */
#include "lanceur.h"

#include <ctype.h>
#include <dirent.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <unistd.h>

/* ------------------- texte sans accents ni majuscules ----------------- */

void plier(const char *in, char *out, size_t cap)
{
	/* « É » et « é » : 2 octets en UTF-8 (C3 xx), les seules lettres accentuées du français avec œ */
	static const char t[] = "aaaaaaaceeeeiiiidnooooo/ouuuuypsaaaaaaaceeeeiiiidnooooo/ouuuuypy";
	size_t k = 0;
	const unsigned char *p = (const unsigned char *)in;
	while (*p && k + 1 < cap) {
		if (p[0] == 0xc3 && p[1] >= 0x80 && p[1] <= 0xbf) {
			out[k++] = t[p[1] - 0x80];
			p += 2;
		} else if (p[0] == 0xc5 && (p[1] == 0x92 || p[1] == 0x93) && k + 2 < cap) {
			out[k++] = 'o';
			out[k++] = 'e';
			p += 2;
		} else {
			out[k++] = (char)(*p < 0x80 ? tolower(*p) : *p);
			p++;
		}
	}
	out[k] = '\0';
}

/* ------------------------------ fichiers ------------------------------ */

#define MAX_FICHIERS 150000
#define PROFONDEUR   10

struct fichier {
	char *chemin;            /* chemin complet */
	unsigned short nom;      /* où commence le nom dans le chemin */
	unsigned char prof;
	bool dossier;
};
static struct fichier *F;
static int nf;                   /* écrit par le fil, lu quand « pret » */
static _Atomic bool pret;
static bool lance;

static void parcourir(const char *dir, int prof, dev_t dev)
{
	DIR *d = opendir(dir);
	if (!d)
		return;
	struct dirent *e;
	while (nf < MAX_FICHIERS && (e = readdir(d))) {
		/* cachés et dossiers de code générés : du bruit dans les résultats */
		if (e->d_name[0] == '.' || !strcmp(e->d_name, "node_modules") || !strcmp(e->d_name, "__pycache__"))
			continue;
		char p[4096];
		int n = snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
		if (n < 0 || n >= (int)sizeof p)
			continue;
		bool dossier = e->d_type == DT_DIR;
		struct stat st;
		if (e->d_type == DT_UNKNOWN)
			dossier = lstat(p, &st) == 0 && S_ISDIR(st.st_mode);
		char *c = strdup(p);
		if (!c)
			break;
		F[nf++] = (struct fichier){ c, (unsigned short)(n - strlen(e->d_name)), (unsigned char)prof, dossier };
		/* pas les autres disques (sauvegarde, réseau) : trop long */
		if (dossier && prof < PROFONDEUR && lstat(p, &st) == 0 && st.st_dev == dev)
			parcourir(p, prof + 1, dev);
	}
	closedir(d);
}

static void *fil(void *arg)
{
	(void)arg;
	const char *home = getenv("HOME");
	struct stat st;
	if (home && stat(home, &st) == 0)
		parcourir(home, 0, st.st_dev);
	pret = true;
	uint64_t un = 1;
	if (write(L.fichiers_fd, &un, sizeof un) < 0) { /* la fenêtre se ferme : rien à faire */ }
	return NULL;
}

/* à la première lettre tapée : la liste se prépare en arrière-plan (une fraction de seconde) */
void fichiers_indexer(void)
{
	if (lance)
		return;
	lance = true;
	F = malloc(MAX_FICHIERS * sizeof *F);
	pthread_t t;
	if (F && pthread_create(&t, NULL, fil, NULL) == 0)
		pthread_detach(t);
}

/* tous les mots cherchés sont dans le nom ? 0 = non */
static int note(const struct fichier *f, char mots[][64], int nm)
{
	char nom[512];
	plier(f->chemin + f->nom, nom, sizeof nom);
	int s = 0;
	for (int i = 0; i < nm; i++) {
		char *p = strstr(nom, mots[i]);
		if (!p)
			return 0;
		s += p == nom ? 100 : isalnum((unsigned char)p[-1]) ? 40 : 70;
	}
	size_t l = strlen(nom);
	return s / nm * 4 + 40 - f->prof * 6 - (int)(l > 60 ? 30 : l / 2) + (f->dossier ? 10 : 0) + 100;
}

/* remplit L.apps[MAX_APPS…] avec les meilleurs fichiers ; renvoie leur nombre */
int fichiers_chercher(const char *q, struct app_entry *out, int max)
{
	char plie[256], mots[8][64];
	int nm = 0;
	plier(q, plie, sizeof plie);
	for (char *m = strtok(plie, " "); m && nm < 8; m = strtok(NULL, " "))
		snprintf(mots[nm++], sizeof mots[0], "%.63s", m);
	if (!pret || !nm || strlen(q) < 2)
		return 0;
	int scores[MAX_EXTRA], idx[MAX_EXTRA], n = 0;
	if (max > MAX_EXTRA)
		max = MAX_EXTRA;
	for (int i = 0; i < nf; i++) {
		int s = note(&F[i], mots, nm);
		if (!s || (n == max && s <= scores[n - 1]))
			continue;
		int k = n < max ? n++ : n - 1; /* insertion dans les « max » meilleurs */
		while (k > 0 && scores[k - 1] < s) {
			scores[k] = scores[k - 1];
			idx[k] = idx[k - 1];
			k--;
		}
		scores[k] = s;
		idx[k] = i;
	}
	const char *home = getenv("HOME");
	size_t lh = home ? strlen(home) : 0;
	for (int i = 0; i < n; i++) {
		const struct fichier *f = &F[idx[i]];
		struct app_entry *a = &out[i];
		if (a->icon_surf)
			cairo_surface_destroy(a->icon_surf);
		memset(a, 0, sizeof *a);
		a->kind = f->dossier ? K_DOSSIER : K_FICHIER;
		snprintf(a->name, sizeof a->name, "%s", f->chemin + f->nom);
		/* nom coupé au milieu d'un caractère accentué : on retire le morceau */
		size_t ln = strlen(a->name);
		if (ln == sizeof a->name - 1)
			while (ln && (a->name[ln - 1] & 0x80) && (a->name[--ln] & 0xc0) == 0x80)
				a->name[ln] = '\0';
		snprintf(a->chemin, sizeof a->chemin, "%s", f->chemin);
		/* « Documents/Factures » : le dossier où il se trouve */
		int lp = (int)f->nom - 1 - (int)lh - 1;
		if (lp > 0)
			snprintf(a->comment, sizeof a->comment, "%.*s", lp, f->chemin + lh + 1);
		else
			snprintf(a->comment, sizeof a->comment, "Dossier personnel");
	}
	return n;
}

/* ------------------------------- calculs ------------------------------ */

static const char *c;
static bool faux;
static int ops, niveau;

static double somme(void);

static bool mange(const char *s)
{
	while (*c == ' ' || !strncmp(c, "\u00a0", 2) || !strncmp(c, "\u202f", 3))
		c += *c == ' ' ? 1 : *c == '\xc2' ? 2 : 3;
	size_t n = strlen(s);
	if (strncmp(c, s, n))
		return false;
	c += n;
	return true;
}

static double nombre(void)
{
	double v = 0, k = 1;
	int n = 0;
	mange("");
	for (;; c++) {
		if (*c >= '0' && *c <= '9')
			v = v * 10 + (*c - '0'), n++;
		else if (!(*c == ' ' && n && isdigit((unsigned char)c[1]) && isdigit((unsigned char)c[2]) &&
			   isdigit((unsigned char)c[3]) && !isdigit((unsigned char)c[4]))) /* « 1 200 » */
			break;
	}
	if (*c == ',' || *c == '.')
		for (c++; *c >= '0' && *c <= '9'; c++, n++)
			v += (*c - '0') * (k /= 10);
	if (!n)
		faux = true;
	return v;
}

static double atome(void)
{
	double v;
	if (++niveau > 60)
		faux = true;
	if (faux) {
		v = 0;
	} else if (mange("-") || mange("−")) {
		v = -atome();
	} else if (mange("+")) {
		v = atome();
	} else if (mange("√") || mange("racine") || mange("sqrt")) {
		ops++;
		v = sqrt(atome());
	} else {
		if (mange("(")) {
			v = somme();
			if (!mange(")") && *c)
				faux = true;
		} else if (mange("pi") || mange("π")) {
			v = M_PI;
		} else {
			v = nombre();
		}
		if (mange("²"))
			ops++, v *= v;
		if (mange("^") || mange("**"))
			ops++, v = pow(v, atome());
	}
	niveau--;
	return v;
}

/* *pct : le terme se termine par « % » seul (200 + 10 % = 220) */
static double produit(bool *pct)
{
	double v = atome();
	*pct = false;
	for (;;) {
		if (mange("%")) {
			ops++;
			v /= 100;
			*pct = true;
			continue;
		}
		if (mange("*") || mange("×") || mange("x"))
			v *= atome();
		else if (mange("/") || mange("÷") || mange(":"))
			v /= atome();
		else
			return v;
		ops++;
		*pct = false;
	}
}

static double somme(void)
{
	bool p;
	double v = produit(&p);
	while (!faux) {
		int s = mange("+") ? 1 : mange("-") || mange("−") ? -1 : 0;
		if (!s)
			break;
		ops++;
		double d = produit(&p);
		v += s * (p ? v * d : d);
	}
	return v;
}

/* « 12,5*3 » -> « 37,5 » ; faux si ce n'est pas un calcul (un simple nombre n'en est pas un) */
bool calcul(const char *q, char *out, size_t cap)
{
	c = q;
	faux = false;
	ops = niveau = 0;
	double v = somme();
	mange("=");
	mange("");
	if (faux || *c || !ops || !isfinite(v))
		return false;
	snprintf(out, cap, "%.12g", v == 0 ? 0 : v);
	for (char *p = out; *p; p++)
		if (*p == '.')
			*p = ',';
	return true;
}
