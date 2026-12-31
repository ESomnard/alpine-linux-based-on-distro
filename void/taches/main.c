/*
 * plume-taches — gestionnaire des tâches de Plume Void (Ctrl + Maj + Échap, comme sous Windows).
 *
 * Processus : « Applications » (les programmes qui ont une fenêtre, dépliables : ▸ montre leurs
 *   sous-processus) et « Processus en arrière-plan », avec Processeur, Mémoire, Disque, PID,
 *   Utilisateur ; total de la machine en haut de chaque colonne ; tri d'un clic sur la colonne.
 *   Fin de tâche (bouton ou Suppr) : fermeture propre (SIGTERM), puis forcée (SIGKILL) après 3 s.
 *   Exécuter une nouvelle tâche (bouton ou Ctrl+N). Double-clic sur une application : sa fenêtre.
 * Performances : Processeur (et chaque cœur), Mémoire, chaque Disque, chaque carte Réseau,
 *   avec leur graphique sur 60 secondes, comme sous Windows.
 *
 * Clavier : taper = rechercher · ↑ ↓ = choisir · → ← = déplier / replier · Suppr = fin de tâche ·
 *   Entrée = aller à la fenêtre · Tab = changer d'onglet · Ctrl+N = nouvelle tâche · Échap = fermer
 */
#define _GNU_SOURCE
#include <cairo.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <locale.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-cursor.h>
#include <xkbcommon/xkbcommon.h>

#include "xdg-shell-client-protocol.h"
#include "fenetre.h"
#include "taches.h"

#define FONT "Inter, DejaVu Sans"
#define HEADER_H 64.0
#define NAV_W 196.0
#define TB_H 58.0
#define CH_H 48.0
#define ROW_H 30.0
#define RES_W 262.0
#define RES_H 76.0

#define C_FOND 0x050a10
#define C_ENTETE 0x08131d
#define C_ACCENT 0x4fb8e0
#define C_TEXTE 0xffffff
#define C_DOUX 0x9fc3d6
#define C_TERNE 0x6f8fa2
#define C_CPU 0x4fb8e0
#define C_MEM 0xb66dff
#define C_DISQUE 0x5fd38d
#define C_RESEAU 0xf0a040
#define C_ERREUR 0xff6b6b

enum { T_PROC, T_PERF };
enum { K_NOM, K_CPU, K_MEM, K_DISQUE, K_PID, K_USER, NK };
enum { L_SECTION, L_APP, L_ENFANT, L_FOND };

struct ligne {
	int type;
	pid_t pid;          /* processus (ou chef de l'application) */
	char titre[96];
	double cpu, disque;
	unsigned long mem;
	int membres;
	bool deplie;
	double y;           /* position à l'écran (pour les clics) */
};

struct buffer { struct wl_buffer *wl; void *data; size_t size; cairo_surface_t *cs; int w, h; bool busy; };
struct rect { double x, y, w, h; };

static struct systeme S;

#define MAX_LIGNES (MAX_PROC + 8)
static struct ligne L[MAX_LIGNES];
static int NL;

#define MAX_ATTENTE 64
static struct { pid_t pid; double limite; char nom[64]; } attente[MAX_ATTENTE];
static int nattente;

static struct {
	struct wl_display *display;
	struct wl_compositor *compositor;
	struct wl_shm *shm;
	struct wl_seat *seat;
	struct wl_pointer *pointer;
	struct wl_keyboard *keyboard;
	struct xdg_wm_base *wm_base;
	struct wl_surface *surface;
	struct xdg_surface *xdg_surface;
	struct xdg_toplevel *toplevel;
	struct wl_callback *frame_cb;
	struct buffer buffers[2];
	int width, height;
	bool configured, dirty, running;
	struct xkb_context *xkb;
	struct xkb_keymap *keymap;
	struct xkb_state *xkb_state;
	double px, py;
	double scroll[2], content_h[2];
	char query[64];
	int onglet;
	int tri;            /* colonne */
	bool tri_desc;
	pid_t sel;          /* ligne choisie (pid) */
	int sel_type;
	pid_t deplies[64];
	int ndeplies;
	int ressource;      /* onglet Performances : 0 processeur, 1 mémoire, puis disques, puis réseau */
	char statut[200];
	bool statut_erreur;
	double statut_t;
	pid_t confirmer;    /* processus essentiel : 2e appui sur Fin de tâche pour confirmer */
	bool dialogue;      /* « Créer une tâche » */
	char saisie[256];
	double clic_t;      /* double-clic */
	pid_t clic_pid;
	struct rect b_nouvelle, b_fin, b_ok, b_annuler, nav[2], col[NK], res[2 + MAX_DISQUE + MAX_RESEAU];
} A = { .tri = K_NOM, .sel = -1, .sel_type = -1 };

static double horloge(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

/* ------------------------------------------------------------ dessin de base */

static void rgba(cairo_t *cr, uint32_t c, double a)
{
	cairo_set_source_rgba(cr, ((c >> 16) & 255) / 255.0, ((c >> 8) & 255) / 255.0, (c & 255) / 255.0, a);
}

static void rrect(cairo_t *cr, double x, double y, double w, double h, double r)
{
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
	cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
	cairo_arc(cr, x + r, y + r, r, M_PI, 1.5 * M_PI);
	cairo_close_path(cr);
}

/* texte centré verticalement sur y ; droite = aligné à droite sur x ; renvoie la largeur */
static double texte(cairo_t *cr, const char *s, double px, int poids, double x, double y, uint32_t col, double a,
		    double maxw, bool droite)
{
	PangoLayout *l = pango_cairo_create_layout(cr);
	PangoFontDescription *fd = pango_font_description_from_string(FONT);
	pango_font_description_set_absolute_size(fd, px * PANGO_SCALE);
	pango_font_description_set_weight(fd, poids);
	pango_layout_set_font_description(l, fd);
	pango_font_description_free(fd);
	if (maxw > 0) {
		pango_layout_set_width(l, (int)(maxw * PANGO_SCALE));
		pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
	}
	pango_layout_set_text(l, s, -1);
	int w, h;
	pango_layout_get_pixel_size(l, &w, &h);
	cairo_move_to(cr, droite ? x - w : x, y - h / 2.0);
	rgba(cr, col, a);
	pango_cairo_show_layout(cr, l);
	cairo_new_path(cr);
	g_object_unref(l);
	return w;
}

static bool dans(struct rect r, double x, double y)
{
	return r.w > 0 && x >= r.x && x <= r.x + r.w && y >= r.y && y <= r.y + r.h;
}

static struct rect bouton(cairo_t *cr, const char *s, double xdroite, double cy, bool actif, bool principal)
{
	PangoLayout *l = pango_cairo_create_layout(cr);
	PangoFontDescription *fd = pango_font_description_from_string(FONT);
	pango_font_description_set_absolute_size(fd, 13 * PANGO_SCALE);
	pango_layout_set_font_description(l, fd);
	pango_font_description_free(fd);
	pango_layout_set_text(l, s, -1);
	int w, h;
	pango_layout_get_pixel_size(l, &w, &h);
	g_object_unref(l);
	struct rect r = { xdroite - w - 28, cy - 16, w + 28, 32 };
	bool survol = actif && dans(r, A.px, A.py);
	rrect(cr, r.x, r.y, r.w, r.h, 8);
	if (principal && actif)
		rgba(cr, C_ACCENT, survol ? 0.45 : 0.28);
	else
		cairo_set_source_rgba(cr, 1, 1, 1, !actif ? 0.03 : survol ? 0.14 : 0.07);
	cairo_fill_preserve(cr);
	rgba(cr, C_ACCENT, actif ? (survol ? 0.9 : 0.4) : 0.12);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	texte(cr, s, 13, PANGO_WEIGHT_MEDIUM, r.x + 14, cy, C_TEXTE, actif ? 1 : 0.35, 0, false);
	return actif ? r : (struct rect){ 0 };
}

static void pourcent(double v, char *buf, int cap)
{
	snprintf(buf, cap, v < 10 && v > 0 ? "%.1f %%" : "%.0f %%", v);
	char *p = strchr(buf, '.');
	if (p)
		*p = ',';
}

/* -------------------------------------------------------------- statut, lancer */

static void dire(bool erreur, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(A.statut, sizeof A.statut, fmt, ap);
	va_end(ap);
	A.statut_erreur = erreur;
	A.statut_t = horloge();
	A.dirty = true;
}

static void lancer(const char *cmd)
{
	pid_t p = fork();
	if (p == 0) {
		setsid();
		if (fork() == 0) {
			int nul = open("/dev/null", O_RDWR);
			if (nul >= 0) {
				dup2(nul, 0);
				dup2(nul, 1);
				dup2(nul, 2);
			}
			execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
			_exit(127);
		}
		_exit(0);
	}
	if (p > 0)
		waitpid(p, NULL, 0);
}

/* « Créer une tâche » : un programme, ou un fichier / dossier / adresse ouvert avec l'appli qui va */
static void nouvelle_tache(const char *saisie)
{
	while (*saisie == ' ')
		saisie++;
	if (!*saisie)
		return;
	char chemin[512], cmd[1024];
	if (saisie[0] == '~') {
		const char *h = getenv("HOME");
		snprintf(chemin, sizeof chemin, "%s%s", h ? h : "", saisie + 1);
	} else {
		snprintf(chemin, sizeof chemin, "%s", saisie);
	}
	struct stat sb;
	bool fichier = strchr(chemin, '/') && stat(chemin, &sb) == 0 && !(sb.st_mode & S_IXUSR && S_ISREG(sb.st_mode));
	if (strstr(saisie, "://") || fichier) {
		char q[700];
		size_t k = 0;
		q[k++] = '\'';
		for (const char *c = fichier ? chemin : saisie; *c && k < sizeof q - 6; c++) {
			if (*c == '\'') {
				memcpy(q + k, "'\\''", 4);
				k += 4;
			} else {
				q[k++] = *c;
			}
		}
		q[k++] = '\'';
		q[k] = '\0';
		snprintf(cmd, sizeof cmd, "exec xdg-open %s", q);
	} else {
		snprintf(cmd, sizeof cmd, "%s", saisie);
	}
	lancer(cmd);
	dire(false, "Lancé : %s", saisie);
}

static void aller_a_la_fenetre(pid_t pid)
{
	char c[96];
	snprintf(c, sizeof c, "swaymsg -q -- '[pid=%d] focus'", (int)pid);
	lancer(c);
}

/* --------------------------------------------------------------- fin de tâche */

static bool essentiel(const struct proc *p)
{
	static const char *noms[] = { "runit", "runsvdir", "runsv", "sway", "greetd", "seatd", "dbus-daemon",
				      "elogind", "elogind-daemon", "udevd", "plume-shell", "Xwayland", NULL };
	if (p->pid == 1)
		return true;
	for (int i = 0; noms[i]; i++)
		if (!strcmp(p->nom, noms[i]))
			return true;
	return false;
}

static void signaler(pid_t pid, const char *nom)
{
	if (kill(pid, SIGTERM) == 0) {
		if (nattente < MAX_ATTENTE) {
			attente[nattente].pid = pid;
			attente[nattente].limite = horloge() + 3;
			snprintf(attente[nattente].nom, sizeof attente[nattente].nom, "%s", nom);
			nattente++;
		}
	}
}

static void fin_de_tache(void)
{
	if (A.sel <= 0)
		return;
	struct proc *p = sys_proc(&S, A.sel);
	if (!p) {
		dire(false, "Ce processus est déjà terminé.");
		return;
	}
	const char *nom = A.sel_type == L_APP && p->app[0] ? p->app : p->nom;
	if (essentiel(p) && A.confirmer != p->pid) {
		A.confirmer = p->pid;
		dire(true, "« %s » est essentiel au système : appuie encore sur Fin de tâche pour confirmer "
			   "(ta session pourrait se fermer).", nom);
		return;
	}
	A.confirmer = 0;
	if (kill(p->pid, 0) != 0 && errno == EPERM) {
		dire(true, "Accès refusé : « %s » appartient à %s. Il faut les droits d'administrateur "
			   "(sudo kill %d dans un terminal).", nom, p->user, (int)p->pid);
		return;
	}
	signaler(p->pid, nom);
	if (A.sel_type == L_APP) /* l'application entière : ses sous-processus aussi */
		for (int i = 0; i < S.np; i++)
			if (S.p[i].chef == p->pid && S.p[i].pid != p->pid)
				signaler(S.p[i].pid, S.p[i].nom);
	dire(false, "Fermeture de « %s »…", nom);
}

/* après 3 s, ce qui n'a pas voulu se fermer est arrêté de force */
static void surveiller_fins(void)
{
	double t = horloge();
	int k = 0;
	for (int i = 0; i < nattente; i++) {
		if (kill(attente[i].pid, 0) != 0)
			continue; /* fermé */
		if (t >= attente[i].limite) {
			kill(attente[i].pid, SIGKILL);
			dire(false, "« %s » ne répondait pas : arrêté de force.", attente[i].nom);
			continue;
		}
		attente[k++] = attente[i];
	}
	if (nattente && !k && !A.statut_erreur && strstr(A.statut, "Fermeture"))
		dire(false, "Tâche terminée.");
	nattente = k;
}

/* ------------------------------------------------------------- liste des lignes */

static void plier(char *out, const char *in, size_t cap)
{
	size_t k = 0;
	for (; *in && k + 1 < cap; in++)
		out[k++] = (*in >= 'A' && *in <= 'Z') ? *in + 32 : *in;
	out[k] = '\0';
}

static bool correspond(const struct proc *p)
{
	if (!A.query[0])
		return true;
	char q[64], h[700];
	plier(q, A.query, sizeof q);
	char brut[700];
	snprintf(brut, sizeof brut, "%s %s %s %d %s", p->nom, p->app, p->cmd, (int)p->pid, p->user);
	plier(h, brut, sizeof h);
	return strstr(h, q) != NULL;
}

static bool deplie(pid_t pid)
{
	for (int i = 0; i < A.ndeplies; i++)
		if (A.deplies[i] == pid)
			return true;
	return false;
}

static void basculer_deplie(pid_t pid)
{
	for (int i = 0; i < A.ndeplies; i++)
		if (A.deplies[i] == pid) {
			A.deplies[i] = A.deplies[--A.ndeplies];
			return;
		}
	if (A.ndeplies < 64)
		A.deplies[A.ndeplies++] = pid;
}

static int comparer(const struct ligne *a, const struct ligne *b)
{
	int r = 0;
	switch (A.tri) {
	case K_CPU: r = a->cpu < b->cpu ? -1 : a->cpu > b->cpu; break;
	case K_MEM: r = a->mem < b->mem ? -1 : a->mem > b->mem; break;
	case K_DISQUE: r = a->disque < b->disque ? -1 : a->disque > b->disque; break;
	case K_PID: r = a->pid < b->pid ? -1 : a->pid > b->pid; break;
	case K_USER: {
		struct proc *pa = sys_proc(&S, a->pid), *pb = sys_proc(&S, b->pid);
		r = strcasecmp(pa ? pa->user : "", pb ? pb->user : "");
		break;
	}
	default: r = strcasecmp(a->titre, b->titre); break;
	}
	if (!r)
		r = a->pid < b->pid ? -1 : a->pid > b->pid;
	return A.tri_desc ? -r : r;
}
static int qcmp(const void *x, const void *y) { return comparer(x, y); }

static void construire_lignes(void)
{
	static struct ligne apps[MAX_PROC], fond[MAX_PROC], enf[MAX_PROC];
	int na = 0, nf = 0;
	for (int i = 0; i < S.np; i++) {
		struct proc *p = &S.p[i];
		if (p->fenetre) {
			/* l'application : elle et tous ses descendants */
			struct ligne l = { .type = L_APP, .pid = p->pid };
			bool trouve = correspond(p);
			for (int j = 0; j < S.np; j++)
				if (S.p[j].chef == p->pid) {
					l.cpu += S.p[j].cpu;
					l.mem += S.p[j].mem;
					l.disque += S.p[j].disque;
					l.membres++;
					trouve |= correspond(&S.p[j]);
				}
			if (!trouve)
				continue;
			if (l.membres > 1)
				snprintf(l.titre, sizeof l.titre, "%s (%d)", p->app, l.membres);
			else
				snprintf(l.titre, sizeof l.titre, "%s", p->app);
			l.deplie = deplie(p->pid);
			apps[na++] = l;
		} else if (!p->chef && correspond(p)) {
			struct ligne l = { .type = L_FOND, .pid = p->pid, .cpu = p->cpu, .mem = p->mem, .disque = p->disque };
			snprintf(l.titre, sizeof l.titre, "%s", p->nom);
			fond[nf++] = l;
		}
	}
	qsort(apps, na, sizeof apps[0], qcmp);
	qsort(fond, nf, sizeof fond[0], qcmp);
	NL = 0;
	L[NL++] = (struct ligne){ .type = L_SECTION };
	snprintf(L[NL - 1].titre, sizeof L[0].titre, "Applications (%d)", na);
	for (int i = 0; i < na && NL < MAX_LIGNES - 2; i++) {
		L[NL++] = apps[i];
		if (!apps[i].deplie)
			continue;
		int ne = 0;
		for (int j = 0; j < S.np; j++)
			if (S.p[j].chef == apps[i].pid) {
				struct proc *p = &S.p[j];
				struct ligne l = { .type = L_ENFANT, .pid = p->pid, .cpu = p->cpu, .mem = p->mem,
						   .disque = p->disque };
				snprintf(l.titre, sizeof l.titre, "%s", p->nom);
				enf[ne++] = l;
			}
		qsort(enf, ne, sizeof enf[0], qcmp);
		for (int j = 0; j < ne && NL < MAX_LIGNES - 2; j++)
			L[NL++] = enf[j];
	}
	L[NL++] = (struct ligne){ .type = L_SECTION };
	snprintf(L[NL - 1].titre, sizeof L[0].titre, "Processus en arrière-plan (%d)", nf);
	for (int i = 0; i < nf && NL < MAX_LIGNES; i++)
		L[NL++] = fond[i];
	/* la ligne choisie a disparu (processus terminé) : plus de sélection */
	if (A.sel > 0) {
		bool la = false;
		for (int i = 0; i < NL; i++)
			la |= L[i].pid == A.sel && L[i].type == A.sel_type;
		if (!la)
			A.sel = -1;
	}
}

/* ------------------------------------------------------------------ graphique */

static void grille(cairo_t *cr, double x, double y, double w, double h, uint32_t col)
{
	rgba(cr, col, 0.05);
	cairo_rectangle(cr, x, y, w, h);
	cairo_fill(cr);
	rgba(cr, col, 0.12);
	cairo_set_line_width(cr, 1);
	for (int i = 1; i < 10; i++) {
		cairo_move_to(cr, x, floor(y + h * i / 10) + 0.5);
		cairo_line_to(cr, x + w, floor(y + h * i / 10) + 0.5);
	}
	for (int i = 1; i < 20; i++) {
		cairo_move_to(cr, floor(x + w * i / 20) + 0.5, y);
		cairo_line_to(cr, floor(x + w * i / 20) + 0.5, y + h);
	}
	cairo_stroke(cr);
	rgba(cr, col, 0.55);
	cairo_rectangle(cr, x + 0.5, y + 0.5, w - 1, h - 1);
	cairo_stroke(cr);
}

static void courbe(cairo_t *cr, double x, double y, double w, double h, const double *v, double max, uint32_t col,
		   bool pointilles)
{
	if (max <= 0)
		max = 1;
	cairo_save(cr);
	cairo_rectangle(cr, x, y, w, h);
	cairo_clip(cr);
	cairo_new_path(cr);
	for (int i = 0; i < HIST; i++) {
		double px = x + w * i / (HIST - 1), py = y + h - h * fmin(v[i], max) / max;
		if (i)
			cairo_line_to(cr, px, py);
		else
			cairo_move_to(cr, px, py);
	}
	if (!pointilles) {
		cairo_path_t *chemin = cairo_copy_path(cr);
		cairo_line_to(cr, x + w, y + h);
		cairo_line_to(cr, x, y + h);
		cairo_close_path(cr);
		rgba(cr, col, 0.16);
		cairo_fill(cr);
		cairo_append_path(cr, chemin);
		cairo_path_destroy(chemin);
	} else {
		double tirets[] = { 5, 4 };
		cairo_set_dash(cr, tirets, 2, 0);
	}
	rgba(cr, col, 1);
	cairo_set_line_width(cr, 1.6);
	cairo_stroke(cr);
	cairo_restore(cr);
}

static double max_hist(const double *a, const double *b)
{
	double m = 0;
	for (int i = 0; i < HIST; i++) {
		m = fmax(m, a[i]);
		if (b)
			m = fmax(m, b[i]);
	}
	/* échelle ronde (en bits/s pour le réseau, comme Windows) */
	double e = 1024;
	while (e < m)
		e *= 2;
	return e;
}

static void bits(double octets_s, char *buf, int cap)
{
	double b = octets_s * 8;
	const char *u[] = { "b/s", "Kb/s", "Mb/s", "Gb/s" };
	int i = 0;
	while (b >= 1000 && i < 3) {
		b /= 1000;
		i++;
	}
	snprintf(buf, cap, i == 0 || b >= 100 ? "%.0f %s" : "%.1f %s", b, u[i]);
	char *p = strchr(buf, '.');
	if (p)
		*p = ',';
}

/* ------------------------------------------------------------ onglet Processus */

static const char *const COL_NOM[NK] = { "Nom", "Processeur", "Mémoire", "Disque", "PID", "Utilisateur" };

static void colonnes(double W, double *x, double *w)
{
	/* de droite à gauche : Utilisateur, PID, Disque, Mémoire, Processeur ; Nom prend le reste */
	double larg[NK] = { 0, 96, 104, 104, 76, 120 };
	double xr = W - 20;
	for (int k = NK - 1; k >= 1; k--) {
		x[k] = xr - larg[k];
		w[k] = larg[k];
		xr = x[k];
	}
	x[K_NOM] = NAV_W + 16;
	w[K_NOM] = xr - x[K_NOM];
}

static double chaleur(int k, const struct ligne *l)
{
	switch (k) {
	case K_CPU: return fmin(1, l->cpu / 50);
	case K_MEM: return S.mem_total ? fmin(1, l->mem * 8.0 / S.mem_total) : 0;
	case K_DISQUE: return fmin(1, l->disque / (20.0 * 1024 * 1024));
	default: return 0;
	}
}

static void dessiner_processus(cairo_t *cr, double W, double H)
{
	construire_lignes();
	double x0 = NAV_W;
	/* barre d'outils */
	double ty = HEADER_H + TB_H / 2;
	texte(cr, "Processus", 18, PANGO_WEIGHT_BOLD, x0 + 18, ty, C_TEXTE, 1, 0, false);
	struct proc *ps = A.sel > 0 ? sys_proc(&S, A.sel) : NULL;
	A.b_fin = bouton(cr, "✕  Fin de tâche", W - 20, ty, ps != NULL, true);
	A.b_nouvelle = bouton(cr, "+  Exécuter une nouvelle tâche", W - 20 - (ps ? A.b_fin.w : 128) - 10, ty, true, false);
	if (A.statut[0] && horloge() - A.statut_t < 8) {
		double xs = x0 + 140, ws = A.b_nouvelle.x - xs - 14;
		texte(cr, A.statut, 12.5, PANGO_WEIGHT_NORMAL, xs, ty, A.statut_erreur ? C_ERREUR : C_DOUX, 1, ws, false);
	}

	/* en-têtes de colonnes : total de la machine, puis le nom */
	double cx[NK], cw[NK];
	colonnes(W, cx, cw);
	double hy = HEADER_H + TB_H;
	rgba(cr, C_ENTETE, 1);
	cairo_rectangle(cr, x0, hy, W - x0, CH_H);
	cairo_fill(cr);
	rgba(cr, C_ACCENT, 0.25);
	cairo_rectangle(cr, x0, hy + CH_H - 1, W - x0, 1);
	cairo_fill(cr);
	double dmax = 0;
	for (int i = 0; i < S.nd; i++)
		dmax = fmax(dmax, S.d[i].activite);
	double totaux[NK] = { 0, S.cpu, S.mem_total ? 100.0 * (S.mem_total - S.mem_dispo) / S.mem_total : 0, dmax, 0, 0 };
	for (int k = 0; k < NK; k++) {
		A.col[k] = (struct rect){ cx[k], hy, cw[k], CH_H };
		bool num = k != K_NOM && k != K_USER;
		bool survol = dans(A.col[k], A.px, A.py);
		if (survol) {
			cairo_set_source_rgba(cr, 1, 1, 1, 0.05);
			cairo_rectangle(cr, cx[k], hy, cw[k], CH_H - 1);
			cairo_fill(cr);
		}
		double xt = num ? cx[k] + cw[k] - 10 : cx[k] + 10;
		char buf[64] = "";
		if (k == K_CPU || k == K_MEM || k == K_DISQUE) {
			pourcent(totaux[k], buf, sizeof buf);
			texte(cr, buf, 15, PANGO_WEIGHT_BOLD, xt, hy + 15, C_TEXTE, 1, 0, num);
		}
		char nom[64];
		snprintf(nom, sizeof nom, "%s%s", COL_NOM[k], A.tri == k ? (A.tri_desc ? "  ▾" : "  ▴") : "");
		texte(cr, nom, 12, A.tri == k ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_NORMAL, xt, hy + (buf[0] ? 34 : 24),
		      A.tri == k ? C_ACCENT : C_DOUX, 1, cw[k] - 16, num);
		if (k)
			rgba(cr, C_ACCENT, 0.12), cairo_rectangle(cr, cx[k], hy + 6, 1, CH_H - 12), cairo_fill(cr);
	}

	/* lignes, qui défilent */
	double top = hy + CH_H;
	cairo_save(cr);
	cairo_rectangle(cr, x0, top, W - x0, H - top);
	cairo_clip(cr);
	double y = top - A.scroll[T_PROC];
	for (int i = 0; i < NL; i++, y += ROW_H) {
		struct ligne *l = &L[i];
		l->y = y;
		if (y + ROW_H < top || y > H)
			continue;
		double cy = y + ROW_H / 2;
		if (l->type == L_SECTION) {
			texte(cr, l->titre, 13, PANGO_WEIGHT_BOLD, cx[K_NOM] + 10, cy + 3, C_ACCENT, 1, 0, false);
			continue;
		}
		bool choisi = l->pid == A.sel && l->type == A.sel_type;
		bool survol = A.px >= x0 && A.py >= y && A.py < y + ROW_H && A.py >= top && !A.dialogue;
		if (choisi || survol) {
			rgba(cr, C_ACCENT, choisi ? 0.24 : 0.08);
			cairo_rectangle(cr, x0, y, W - x0, ROW_H);
			cairo_fill(cr);
		}
		for (int k = K_CPU; k <= K_DISQUE; k++) {
			double c = chaleur(k, l);
			if (c > 0.01) {
				rgba(cr, 0xf3b23a, 0.06 + 0.4 * c);
				cairo_rectangle(cr, cx[k] + 1, y + 1, cw[k] - 2, ROW_H - 2);
				cairo_fill(cr);
			}
		}
		struct proc *p = sys_proc(&S, l->pid);
		double xn = cx[K_NOM] + 10 + (l->type == L_ENFANT ? 30 : 0);
		if (l->type == L_APP) {
			texte(cr, l->deplie ? "▾" : "▸", 13, PANGO_WEIGHT_NORMAL, xn, cy, C_DOUX, 1, 0, false);
			xn += 20;
		}
		uint32_t cnom = p && p->etat == 'Z' ? C_TERNE : C_TEXTE;
		texte(cr, l->titre, 13, l->type == L_APP ? PANGO_WEIGHT_MEDIUM : PANGO_WEIGHT_NORMAL, xn, cy, cnom, 1,
		      cx[K_NOM] + cw[K_NOM] - xn - 8, false);
		char buf[64];
		pourcent(l->cpu, buf, sizeof buf);
		texte(cr, buf, 12.5, PANGO_WEIGHT_NORMAL, cx[K_CPU] + cw[K_CPU] - 10, cy, C_TEXTE, 1, 0, true);
		format_octets(l->mem * 1024.0, buf, sizeof buf);
		texte(cr, buf, 12.5, PANGO_WEIGHT_NORMAL, cx[K_MEM] + cw[K_MEM] - 10, cy, C_TEXTE, 1, 0, true);
		if (l->type == L_APP || (p && p->io_ok)) {
			format_debit(l->disque, buf, sizeof buf);
			texte(cr, buf, 12.5, PANGO_WEIGHT_NORMAL, cx[K_DISQUE] + cw[K_DISQUE] - 10, cy, C_TEXTE, 1, 0, true);
		} else {
			texte(cr, "—", 12.5, PANGO_WEIGHT_NORMAL, cx[K_DISQUE] + cw[K_DISQUE] - 10, cy, C_TERNE, 1, 0, true);
		}
		snprintf(buf, sizeof buf, "%d", (int)l->pid);
		texte(cr, buf, 12.5, PANGO_WEIGHT_NORMAL, cx[K_PID] + cw[K_PID] - 10, cy, C_DOUX, 1, 0, true);
		texte(cr, p ? p->user : "", 12.5, PANGO_WEIGHT_NORMAL, cx[K_USER] + 10, cy, C_DOUX, 1, cw[K_USER] - 16,
		      false);
	}
	A.content_h[T_PROC] = NL * ROW_H + 10;
	if (NL <= 2 && A.query[0])
		texte(cr, "Aucun processus ne correspond à ta recherche.", 14, PANGO_WEIGHT_NORMAL, cx[K_NOM] + 10,
		      top + 3 * ROW_H, C_DOUX, 1, 0, false);
	cairo_restore(cr);
}

/* --------------------------------------------------------- onglet Performances */

static int nb_ressources(void) { return 2 + S.nd + S.nr; }

static void resume_ressource(int i, char *titre, int ct, char *sous, int cs, const double **h1, const double **h2,
			     double *max, uint32_t *col)
{
	char a[48], b[48];
	*h2 = NULL;
	if (i == 0) {
		snprintf(titre, ct, "Processeur");
		pourcent(S.cpu, a, sizeof a);
		if (S.ghz > 0)
			snprintf(sous, cs, "%s  %.2f GHz", a, S.ghz);
		else
			snprintf(sous, cs, "%s", a);
		*h1 = S.hist_cpu;
		*max = 100;
		*col = C_CPU;
	} else if (i == 1) {
		snprintf(titre, ct, "Mémoire");
		format_octets((S.mem_total - S.mem_dispo) * 1024.0, a, sizeof a);
		format_octets(S.mem_total * 1024.0, b, sizeof b);
		snprintf(sous, cs, "%s / %s (%.0f %%)", a, b, S.hist_mem[HIST - 1]);
		*h1 = S.hist_mem;
		*max = 100;
		*col = C_MEM;
	} else if (i < 2 + S.nd) {
		struct disque *d = &S.d[i - 2];
		snprintf(titre, ct, "Disque %d (%s)", i - 2, d->nom);
		pourcent(d->activite, a, sizeof a);
		snprintf(sous, cs, "%s", a);
		*h1 = d->hist;
		*max = 100;
		*col = C_DISQUE;
	} else {
		struct reseau *r = &S.r[i - 2 - S.nd];
		snprintf(titre, ct, "%s (%s)", r->wifi ? "Wi-Fi" : !strncmp(r->nom, "tailscale", 9) || !strncmp(r->nom, "wg", 2) || !strncmp(r->nom, "tun", 3) ? "VPN" : "Ethernet", r->nom);
		bits(r->envoi, a, sizeof a);
		bits(r->reception, b, sizeof b);
		snprintf(sous, cs, "E : %s  R : %s", a, b);
		*h1 = r->hist_r;
		*h2 = r->hist_e;
		*max = max_hist(r->hist_r, r->hist_e);
		*col = C_RESEAU;
	}
	for (char *p = sous; (p = strchr(p, '.')) && p[1] >= '0' && p[1] <= '9'; p++)
		*p = ',';
}

static void stat_case(cairo_t *cr, double x, double y, const char *nom, const char *val, bool gros)
{
	texte(cr, nom, 12, PANGO_WEIGHT_NORMAL, x, y, C_DOUX, 1, 0, false);
	texte(cr, val, gros ? 20 : 14, gros ? PANGO_WEIGHT_SEMIBOLD : PANGO_WEIGHT_NORMAL, x, y + (gros ? 24 : 20),
	      C_TEXTE, 1, 0, false);
}

static void dessiner_performances(cairo_t *cr, double W, double H)
{
	int n = nb_ressources();
	if (A.ressource >= n)
		A.ressource = 0;
	/* colonne de gauche : chaque ressource avec son petit graphique */
	double x0 = NAV_W, y0 = HEADER_H + 10;
	cairo_save(cr);
	cairo_rectangle(cr, x0, HEADER_H, RES_W, H - HEADER_H);
	cairo_clip(cr);
	for (int i = 0; i < n; i++) {
		char t[96], s[96];
		const double *h1, *h2;
		double max;
		uint32_t col;
		resume_ressource(i, t, sizeof t, s, sizeof s, &h1, &h2, &max, &col);
		struct rect r = { x0 + 8, y0 + i * (RES_H + 6) - A.scroll[T_PERF], RES_W - 16, RES_H };
		A.res[i] = r;
		bool choisi = i == A.ressource, survol = dans(r, A.px, A.py);
		if (choisi || survol) {
			rrect(cr, r.x, r.y, r.w, r.h, 10);
			rgba(cr, C_ACCENT, choisi ? 0.18 : 0.07);
			cairo_fill(cr);
		}
		grille(cr, r.x + 10, r.y + 12, 72, r.h - 24, col);
		courbe(cr, r.x + 10, r.y + 12, 72, r.h - 24, h1, max, col, false);
		texte(cr, t, 14, PANGO_WEIGHT_SEMIBOLD, r.x + 94, r.y + r.h / 2 - 10, C_TEXTE, 1, r.w - 100, false);
		texte(cr, s, 12, PANGO_WEIGHT_NORMAL, r.x + 94, r.y + r.h / 2 + 11, C_DOUX, 1, r.w - 100, false);
	}
	A.content_h[T_PERF] = n * (RES_H + 6) + 20;
	cairo_restore(cr);
	rgba(cr, C_ACCENT, 0.18);
	cairo_rectangle(cr, x0 + RES_W, HEADER_H, 1, H - HEADER_H);
	cairo_fill(cr);

	/* détail de la ressource choisie */
	int i = A.ressource;
	char t[96], s[96];
	const double *h1, *h2;
	double max;
	uint32_t col;
	resume_ressource(i, t, sizeof t, s, sizeof s, &h1, &h2, &max, &col);
	double dx = x0 + RES_W + 28, dw = W - dx - 28;
	double y = HEADER_H + 34;
	if (i < 2) /* « Processeur », « Mémoire » ; disque et réseau : « Disque 0 (sda) » tel quel */
		texte(cr, t, 26, PANGO_WEIGHT_BOLD, dx, y, C_TEXTE, 1, dw * 0.45, false);
	else
		texte(cr, t, 26, PANGO_WEIGHT_BOLD, dx, y, C_TEXTE, 1, dw * 0.55, false);
	char droite[160] = "";
	if (i == 0)
		snprintf(droite, sizeof droite, "%s", S.modele_cpu);
	else if (i == 1)
		format_octets(S.mem_total * 1024.0, droite, sizeof droite);
	else if (i < 2 + S.nd)
		snprintf(droite, sizeof droite, "%s", S.d[i - 2].modele);
	else
		snprintf(droite, sizeof droite, "%s", S.r[i - 2 - S.nd].nom);
	texte(cr, droite, 14, PANGO_WEIGHT_NORMAL, dx + dw, y, C_DOUX, 1, dw * 0.45, true);

	y += 34;
	const char *legende = i == 0 ? "% d'utilisation" : i == 1 ? "Utilisation de la mémoire"
			    : i < 2 + S.nd ? "Temps d'activité" : "Débit";
	char haut[48];
	if (i >= 2 + S.nd)
		bits(max, haut, sizeof haut);
	else
		snprintf(haut, sizeof haut, "100 %%");
	texte(cr, legende, 12, PANGO_WEIGHT_NORMAL, dx, y, C_DOUX, 1, 0, false);
	texte(cr, haut, 12, PANGO_WEIGHT_NORMAL, dx + dw, y, C_DOUX, 1, 0, true);
	y += 12;
	double gh = fmax(120, fmin(H * 0.42, H - y - 210));
	double cores_h = 0;
	if (i == 0 && S.ncpu > 1 && S.ncpu <= 64)
		cores_h = 0; /* les cœurs sont dessinés sous les chiffres */
	grille(cr, dx, y, dw, gh - cores_h, col);
	courbe(cr, dx, y, dw, gh - cores_h, h1, max, col, false);
	if (h2)
		courbe(cr, dx, y, dw, gh - cores_h, h2, max, col, true);
	texte(cr, "60 secondes", 12, PANGO_WEIGHT_NORMAL, dx, y + gh + 12, C_DOUX, 1, 0, false);
	texte(cr, "0", 12, PANGO_WEIGHT_NORMAL, dx + dw, y + gh + 12, C_DOUX, 1, 0, true);
	y += gh + 44;

	/* chiffres, en colonnes, comme Windows */
	char v1[64], v2[64], v3[64], v4[64];
	double c1 = dx, c2 = dx + fmin(dw / 3, 210), c3 = dx + 2 * fmin(dw / 3, 210);
	if (i == 0) {
		pourcent(S.cpu, v1, sizeof v1);
		stat_case(cr, c1, y, "Utilisation", v1, true);
		if (S.ghz > 0) {
			snprintf(v2, sizeof v2, "%.2f GHz", S.ghz);
			*strchr(v2, '.') = ',';
		} else {
			snprintf(v2, sizeof v2, "—");
		}
		stat_case(cr, c2, y, "Vitesse", v2, true);
		snprintf(v3, sizeof v3, "%d", S.nproc);
		stat_case(cr, c3, y, "Processus", v3, true);
		y += 58;
		snprintf(v1, sizeof v1, "%d", S.threads);
		stat_case(cr, c1, y, "Threads", v1, true);
		format_duree(S.uptime, v2, sizeof v2);
		stat_case(cr, c2, y, "Durée de fonctionnement", v2, true);
		snprintf(v3, sizeof v3, "%d cœurs · %d logiques", S.coeurs ? S.coeurs : S.ncpu, S.ncpu);
		stat_case(cr, c3, y, "Processeurs", v3, false);
		y += 62;
		/* chaque processeur logique : une petite barre */
		if (S.ncpu > 1 && y + 40 < H) {
			int par_ligne = (int)fmax(1, (dw + 6) / 46);
			double bw = (dw - (par_ligne - 1) * 6) / par_ligne;
			for (int c = 0; c < S.ncpu && c < MAX_CPU; c++) {
				double bx = dx + (c % par_ligne) * (bw + 6), by = y + (c / par_ligne) * 34;
				if (by + 26 > H - 8)
					break;
				rrect(cr, bx, by, bw, 26, 5);
				rgba(cr, col, 0.08);
				cairo_fill_preserve(cr);
				rgba(cr, col, 0.35);
				cairo_set_line_width(cr, 1);
				cairo_stroke(cr);
				double fh = 26 * fmin(1, S.coeur[c] / 100);
				cairo_rectangle(cr, bx + 1, by + 26 - fh, bw - 2, fh);
				rgba(cr, col, 0.45);
				cairo_fill(cr);
				snprintf(v1, sizeof v1, "%d", c);
				texte(cr, v1, 10, PANGO_WEIGHT_NORMAL, bx + bw / 2 - 3, by + 13, C_TEXTE, 0.8, 0, false);
			}
		}
	} else if (i == 1) {
		format_octets((S.mem_total - S.mem_dispo) * 1024.0, v1, sizeof v1);
		stat_case(cr, c1, y, "En cours d'utilisation", v1, true);
		format_octets(S.mem_dispo * 1024.0, v2, sizeof v2);
		stat_case(cr, c2, y, "Disponible", v2, true);
		format_octets(S.mem_cache * 1024.0, v3, sizeof v3);
		stat_case(cr, c3, y, "En cache", v3, true);
		y += 58;
		if (S.swap_total) {
			format_octets((S.swap_total - S.swap_libre) * 1024.0, v1, sizeof v1);
			format_octets(S.swap_total * 1024.0, v2, sizeof v2);
			snprintf(v4, sizeof v4, "%s / %s", v1, v2);
		} else {
			snprintf(v4, sizeof v4, "aucune");
		}
		stat_case(cr, c1, y, "Mémoire d'échange (zram)", v4, true);
		format_octets(S.mem_total * 1024.0, v2, sizeof v2);
		stat_case(cr, c2, y, "Total", v2, true);
	} else if (i < 2 + S.nd) {
		struct disque *d = &S.d[i - 2];
		pourcent(d->activite, v1, sizeof v1);
		stat_case(cr, c1, y, "Temps d'activité", v1, true);
		format_debit(d->lecture, v2, sizeof v2);
		stat_case(cr, c2, y, "Vitesse de lecture", v2, true);
		format_debit(d->ecriture, v3, sizeof v3);
		stat_case(cr, c3, y, "Vitesse d'écriture", v3, true);
		y += 58;
		format_octets(d->capacite, v1, sizeof v1);
		stat_case(cr, c1, y, "Capacité", v1, true);
		stat_case(cr, c2, y, "Appareil", d->nom, true);
	} else {
		struct reseau *r = &S.r[i - 2 - S.nd];
		bits(r->envoi, v1, sizeof v1);
		stat_case(cr, c1, y, "Envoi  (pointillés)", v1, true);
		bits(r->reception, v2, sizeof v2);
		stat_case(cr, c2, y, "Réception", v2, true);
		stat_case(cr, c3, y, "Adresse IPv4", r->ipv4[0] ? r->ipv4 : "—", true);
		y += 58;
		format_octets(r->envoyes, v1, sizeof v1);
		stat_case(cr, c1, y, "Envoyé depuis le démarrage", v1, false);
		format_octets(r->recus, v2, sizeof v2);
		stat_case(cr, c2, y, "Reçu depuis le démarrage", v2, false);
	}
}

/* --------------------------------------------------------- fenêtre « nouvelle » */

static void dessiner_dialogue(cairo_t *cr, double W, double H)
{
	cairo_set_source_rgba(cr, 0, 0, 0, 0.55);
	cairo_paint(cr);
	double w = fmin(520, W - 40), h = 210, x = (W - w) / 2, y = (H - h) / 2;
	rrect(cr, x, y, w, h, 14);
	rgba(cr, 0x0b1824, 1);
	cairo_fill_preserve(cr);
	rgba(cr, C_ACCENT, 0.6);
	cairo_set_line_width(cr, 1.2);
	cairo_stroke(cr);
	texte(cr, "Créer une tâche", 18, PANGO_WEIGHT_BOLD, x + 22, y + 32, C_TEXTE, 1, 0, false);
	texte(cr, "Programme, fichier, dossier ou adresse internet : Plume l'ouvrira.",
	      12.5, PANGO_WEIGHT_NORMAL, x + 22, y + 62, C_DOUX, 1, w - 44, false);
	rrect(cr, x + 22, y + 84, w - 44, 38, 8);
	cairo_set_source_rgba(cr, 1, 1, 1, 0.07);
	cairo_fill_preserve(cr);
	rgba(cr, C_ACCENT, 0.9);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	char buf[300];
	snprintf(buf, sizeof buf, "%s▏", A.saisie);
	texte(cr, A.saisie[0] ? buf : "▏", 14, PANGO_WEIGHT_NORMAL, x + 34, y + 103, C_TEXTE, 1, w - 70, false);
	A.b_ok = bouton(cr, "OK", x + w - 22, y + h - 36, A.saisie[0] != 0, true);
	A.b_annuler = bouton(cr, "Annuler", (A.b_ok.w ? A.b_ok.x : x + w - 70) - 10, y + h - 36, true, false);
}

/* ------------------------------------------------------------------ l'écran */

static void icone_nav(cairo_t *cr, int i, double x, double cy, uint32_t col)
{
	rgba(cr, col, 1);
	cairo_set_line_width(cr, 1.8);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	if (i == T_PROC) { /* liste */
		for (int k = -1; k <= 1; k++) {
			cairo_move_to(cr, x + 5, cy + k * 5);
			cairo_line_to(cr, x + 16, cy + k * 5);
			cairo_arc(cr, x + 1.5, cy + k * 5, 1, 0, 2 * M_PI);
		}
	} else {           /* courbe */
		cairo_move_to(cr, x, cy + 6);
		cairo_line_to(cr, x + 4, cy);
		cairo_line_to(cr, x + 8, cy + 3);
		cairo_line_to(cr, x + 12, cy - 6);
		cairo_line_to(cr, x + 16, cy - 2);
	}
	cairo_stroke(cr);
}

static void dessiner(cairo_t *cr, double W, double H)
{
	rgba(cr, C_FOND, 1);
	cairo_paint(cr);

	/* navigation à gauche */
	rgba(cr, 0x07101a, 1);
	cairo_rectangle(cr, 0, HEADER_H, NAV_W, H - HEADER_H);
	cairo_fill(cr);
	rgba(cr, C_ACCENT, 0.18);
	cairo_rectangle(cr, NAV_W - 1, HEADER_H, 1, H - HEADER_H);
	cairo_fill(cr);
	static const char *noms[2] = { "Processus", "Performances" };
	for (int i = 0; i < 2; i++) {
		struct rect r = { 10, HEADER_H + 14 + i * 46, NAV_W - 20, 40 };
		A.nav[i] = r;
		bool choisi = A.onglet == i, survol = dans(r, A.px, A.py) && !A.dialogue;
		if (choisi || survol) {
			rrect(cr, r.x, r.y, r.w, r.h, 9);
			rgba(cr, C_ACCENT, choisi ? 0.2 : 0.07);
			cairo_fill(cr);
		}
		if (choisi) {
			rrect(cr, r.x, r.y + 10, 3, r.h - 20, 1.5);
			rgba(cr, C_ACCENT, 1);
			cairo_fill(cr);
		}
		icone_nav(cr, i, r.x + 16, r.y + r.h / 2, choisi ? C_ACCENT : C_DOUX);
		texte(cr, noms[i], 14, choisi ? PANGO_WEIGHT_SEMIBOLD : PANGO_WEIGHT_NORMAL, r.x + 46, r.y + r.h / 2,
		      C_TEXTE, choisi ? 1 : 0.85, 0, false);
	}
	texte(cr, "Ctrl + Maj + Échap", 11, PANGO_WEIGHT_NORMAL, 20, H - 22, C_TERNE, 1, NAV_W - 30, false);

	if (A.onglet == T_PROC)
		dessiner_processus(cr, W, H);
	else
		dessiner_performances(cr, W, H);

	/* en-tête : pastilles, titre, recherche */
	cairo_rectangle(cr, 0, 0, W, HEADER_H);
	rgba(cr, C_ENTETE, 1);
	cairo_fill(cr);
	cairo_rectangle(cr, 0, HEADER_H - 1, W, 1);
	rgba(cr, C_ACCENT, 0.35);
	cairo_fill(cr);
	pf_draw(cr, 24, HEADER_H / 2, A.px, A.py);
	texte(cr, "Gestionnaire des tâches", 19, PANGO_WEIGHT_BOLD, 24 + PF_LARGEUR, HEADER_H / 2, C_TEXTE, 1, 0, false);
	if (A.onglet == T_PROC) {
		double sw = fmin(340, W * 0.34), sx = W - 24 - sw, sy = HEADER_H / 2 - 17;
		rrect(cr, sx, sy, sw, 34, 17);
		cairo_set_source_rgba(cr, 1, 1, 1, 0.07);
		cairo_fill_preserve(cr);
		rgba(cr, C_ACCENT, A.query[0] ? 0.9 : 0.3);
		cairo_set_line_width(cr, 1);
		cairo_stroke(cr);
		char buf[96];
		if (A.query[0])
			snprintf(buf, sizeof buf, "⌕  %s▏", A.query);
		texte(cr, A.query[0] ? buf : "⌕  Rechercher un nom, un PID… (tape directement)", 13,
		      PANGO_WEIGHT_NORMAL, sx + 14, HEADER_H / 2, A.query[0] ? C_TEXTE : 0x7f9fb2, 1, sw - 24, false);
	}
	if (A.dialogue)
		dessiner_dialogue(cr, W, H);
}

/* ------------------------------------------------------------------ tampons */

static void buffer_release(void *data, struct wl_buffer *b)
{
	(void)b;
	((struct buffer *)data)->busy = false;
}
static const struct wl_buffer_listener buffer_listener = { .release = buffer_release };

static struct buffer *get_buffer(int w, int h)
{
	for (int i = 0; i < 2; i++) {
		struct buffer *b = &A.buffers[i];
		if (b->busy)
			continue;
		if (b->wl && (b->w != w || b->h != h)) {
			cairo_surface_destroy(b->cs);
			wl_buffer_destroy(b->wl);
			munmap(b->data, b->size);
			memset(b, 0, sizeof *b);
		}
		if (!b->wl) {
			int stride = cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, w);
			size_t size = (size_t)stride * h;
			int fd = memfd_create("plume-taches", MFD_CLOEXEC);
			if (fd < 0 || ftruncate(fd, size) < 0) {
				if (fd >= 0)
					close(fd);
				return NULL;
			}
			void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
			if (data == MAP_FAILED) {
				close(fd);
				return NULL;
			}
			struct wl_shm_pool *pool = wl_shm_create_pool(A.shm, fd, size);
			b->wl = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
			wl_shm_pool_destroy(pool);
			close(fd);
			b->data = data;
			b->size = size;
			b->w = w;
			b->h = h;
			b->cs = cairo_image_surface_create_for_data(data, CAIRO_FORMAT_ARGB32, w, h, stride);
			wl_buffer_add_listener(b->wl, &buffer_listener, b);
		}
		return b;
	}
	return NULL;
}

static void frame_done(void *d, struct wl_callback *cb, uint32_t t)
{
	(void)d; (void)t;
	wl_callback_destroy(cb);
	A.frame_cb = NULL;
}
static const struct wl_callback_listener frame_listener = { .done = frame_done };

static void render(void)
{
	if (!A.configured || A.width <= 0 || A.height <= 0)
		return;
	struct buffer *b = get_buffer(A.width, A.height);
	if (!b)
		return;
	cairo_t *cr = cairo_create(b->cs);
	dessiner(cr, A.width, A.height);
	cairo_destroy(cr);
	cairo_surface_flush(b->cs);
	wl_surface_attach(A.surface, b->wl, 0, 0);
	wl_surface_damage_buffer(A.surface, 0, 0, b->w, b->h);
	A.frame_cb = wl_surface_frame(A.surface);
	wl_callback_add_listener(A.frame_cb, &frame_listener, NULL);
	wl_surface_commit(A.surface);
	b->busy = true;
	A.dirty = false;
}

/* ---------------------------------------------------------------------- xdg */

static void wm_ping(void *d, struct xdg_wm_base *b, uint32_t s) { (void)d; xdg_wm_base_pong(b, s); }
static const struct xdg_wm_base_listener wm_listener = { .ping = wm_ping };

static void xs_configure(void *d, struct xdg_surface *x, uint32_t serial)
{
	(void)d;
	xdg_surface_ack_configure(x, serial);
	if (A.width <= 0 || A.height <= 0) {
		A.width = 1120;
		A.height = 720;
	}
	A.configured = true;
	A.dirty = true;
}
static const struct xdg_surface_listener xs_listener = { .configure = xs_configure };

static void tl_configure(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *st)
{
	(void)d; (void)t; (void)st;
	if (w > 0 && h > 0) {
		A.width = w;
		A.height = h;
	}
	A.dirty = true;
}
static void tl_close(void *d, struct xdg_toplevel *t) { (void)d; (void)t; A.running = false; }
static const struct xdg_toplevel_listener tl_listener = { .configure = tl_configure, .close = tl_close };

/* ------------------------------------------------------------------- entrées */

static void borner_defilement(void)
{
	for (int t = 0; t < 2; t++) {
		double visible = A.height - HEADER_H - (t == T_PROC ? TB_H + CH_H : 0);
		double max = A.content_h[t] - visible;
		if (A.scroll[t] > max)
			A.scroll[t] = max;
		if (A.scroll[t] < 0)
			A.scroll[t] = 0;
	}
}

/* garde la ligne choisie visible */
static void montrer_selection(void)
{
	for (int i = 0; i < NL; i++)
		if (L[i].pid == A.sel && L[i].type == A.sel_type) {
			double top = i * ROW_H, bas = top + ROW_H;
			double visible = A.height - HEADER_H - TB_H - CH_H;
			if (top < A.scroll[T_PROC])
				A.scroll[T_PROC] = top;
			else if (bas > A.scroll[T_PROC] + visible)
				A.scroll[T_PROC] = bas - visible;
			return;
		}
}

static void choisir_ligne(int i)
{
	if (i < 0 || i >= NL || L[i].type == L_SECTION)
		return;
	A.sel = L[i].pid;
	A.sel_type = L[i].type;
	A.confirmer = 0;
	montrer_selection();
}

static int ligne_choisie(void)
{
	for (int i = 0; i < NL; i++)
		if (L[i].pid == A.sel && L[i].type == A.sel_type)
			return i;
	return -1;
}

static int ligne_sous(double y)
{
	if (A.onglet != T_PROC || y < HEADER_H + TB_H + CH_H)
		return -1;
	for (int i = 0; i < NL; i++)
		if (y >= L[i].y && y < L[i].y + ROW_H)
			return i;
	return -1;
}

static struct wl_cursor_theme *cursor_theme;
static struct wl_surface *cursor_surface;

static void p_enter(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *sf, wl_fixed_t x, wl_fixed_t y)
{
	(void)d; (void)sf;
	A.px = wl_fixed_to_double(x);
	A.py = wl_fixed_to_double(y);
	struct wl_cursor *c = cursor_theme ? wl_cursor_theme_get_cursor(cursor_theme, "left_ptr") : NULL;
	if (c && c->image_count) {
		struct wl_cursor_image *img = c->images[0];
		wl_surface_attach(cursor_surface, wl_cursor_image_get_buffer(img), 0, 0);
		wl_surface_damage(cursor_surface, 0, 0, img->width, img->height);
		wl_surface_commit(cursor_surface);
		wl_pointer_set_cursor(p, serial, cursor_surface, img->hotspot_x, img->hotspot_y);
	}
	A.dirty = true;
}
static void p_leave(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *sf)
{
	(void)d; (void)p; (void)s; (void)sf;
	A.px = A.py = -1;
	A.dirty = true;
}
static void p_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y)
{
	(void)d; (void)p; (void)t;
	A.px = wl_fixed_to_double(x);
	A.py = wl_fixed_to_double(y);
	if (pf_mouvement(A.px, A.py))
		xdg_toplevel_move(A.toplevel, A.seat, pf_serie);
	A.dirty = true;
}

static void clic(double x, double y)
{
	if (A.dialogue) {
		if (dans(A.b_ok, x, y)) {
			nouvelle_tache(A.saisie);
			A.dialogue = false;
		} else if (dans(A.b_annuler, x, y)) {
			A.dialogue = false;
		}
		return;
	}
	for (int i = 0; i < 2; i++)
		if (dans(A.nav[i], x, y)) {
			A.onglet = i;
			return;
		}
	if (A.onglet == T_PERF) {
		for (int i = 0; i < nb_ressources(); i++)
			if (dans(A.res[i], x, y) && y > HEADER_H)
				A.ressource = i;
		return;
	}
	if (dans(A.b_fin, x, y)) {
		fin_de_tache();
		return;
	}
	if (dans(A.b_nouvelle, x, y)) {
		A.dialogue = true;
		A.saisie[0] = '\0';
		return;
	}
	for (int k = 0; k < NK; k++)
		if (dans(A.col[k], x, y)) {
			if (A.tri == k)
				A.tri_desc = !A.tri_desc;
			else {
				A.tri = k;
				A.tri_desc = k != K_NOM && k != K_USER; /* chiffres : les plus gros d'abord */
			}
			return;
		}
	int i = ligne_sous(y);
	if (i < 0)
		return;
	if (L[i].type == L_APP && x < NAV_W + 16 + 34) { /* la flèche ▸ */
		basculer_deplie(L[i].pid);
		return;
	}
	bool double_clic = L[i].pid == A.clic_pid && horloge() - A.clic_t < 0.4;
	A.clic_t = horloge();
	A.clic_pid = L[i].pid;
	choisir_ligne(i);
	if (double_clic && L[i].type == L_APP) /* un processus sans fenêtre : rien à montrer */
		aller_a_la_fenetre(L[i].pid);
}

static void p_button(void *d, struct wl_pointer *p, uint32_t serial, uint32_t t, uint32_t button, uint32_t state)
{
	(void)d; (void)p; (void)t;
	if (button != BTN_LEFT)
		return;
	if (state != WL_POINTER_BUTTON_STATE_PRESSED) {
		pf_relache();
		return;
	}
	pf_serie = serial;
	switch (pf_clic(A.px, A.py)) {
	case 0: break;
	case 1: A.running = false; return;
	default: return;
	}
	A.dirty = true;
	if (A.py < HEADER_H) {
		pf_entete_clic(A.px, A.py);
		return;
	}
	clic(A.px, A.py);
}
static void p_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t axis, wl_fixed_t v)
{
	(void)d; (void)p; (void)t;
	if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL || A.dialogue)
		return;
	A.scroll[A.onglet] += wl_fixed_to_double(v) * 4;
	borner_defilement();
	A.dirty = true;
}
static const struct wl_pointer_listener pointer_listener = {
	.enter = p_enter, .leave = p_leave, .motion = p_motion, .button = p_button, .axis = p_axis,
};

static void kb_keymap(void *dd, struct wl_keyboard *k, uint32_t fmt, int32_t fd, uint32_t size)
{
	(void)dd; (void)k;
	if (fmt != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) {
		close(fd);
		return;
	}
	char *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
	close(fd);
	if (map == MAP_FAILED)
		return;
	struct xkb_keymap *km = xkb_keymap_new_from_string(A.xkb, map, XKB_KEYMAP_FORMAT_TEXT_V1, 0);
	munmap(map, size);
	if (!km)
		return;
	if (A.xkb_state)
		xkb_state_unref(A.xkb_state);
	if (A.keymap)
		xkb_keymap_unref(A.keymap);
	A.keymap = km;
	A.xkb_state = xkb_state_new(km);
}
static void kb_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf, struct wl_array *keys)
{
	(void)d; (void)k; (void)s; (void)sf; (void)keys;
}
static void kb_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf)
{
	(void)d; (void)k; (void)s; (void)sf;
}

static void effacer_car(char *s)
{
	size_t n = strlen(s);
	while (n && (s[n - 1] & 0xc0) == 0x80)
		n--;
	if (n)
		n--;
	s[n] = '\0';
}

static void kb_key(void *dd, struct wl_keyboard *k, uint32_t serial, uint32_t time, uint32_t key, uint32_t state)
{
	(void)dd; (void)k; (void)serial; (void)time;
	if (!A.xkb_state || state != WL_KEYBOARD_KEY_STATE_PRESSED)
		return;
	xkb_keysym_t s = xkb_state_key_get_one_sym(A.xkb_state, key + 8);
	bool ctrl = xkb_state_mod_name_is_active(A.xkb_state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0;
	A.dirty = true;
	char u[16] = "";
	xkb_state_key_get_utf8(A.xkb_state, key + 8, u, sizeof u);
	bool imprimable = (unsigned char)u[0] >= 0x20 && u[0] != 0x7f && !ctrl;

	if (A.dialogue) {
		if (s == XKB_KEY_Escape)
			A.dialogue = false;
		else if (s == XKB_KEY_Return || s == XKB_KEY_KP_Enter) {
			nouvelle_tache(A.saisie);
			A.dialogue = false;
		} else if (s == XKB_KEY_BackSpace)
			effacer_car(A.saisie);
		else if (imprimable && strlen(A.saisie) + strlen(u) < sizeof A.saisie - 1)
			strcat(A.saisie, u);
		return;
	}
	if (ctrl && (s == XKB_KEY_n || s == XKB_KEY_N)) {
		A.dialogue = true;
		A.saisie[0] = '\0';
		return;
	}
	if (s == XKB_KEY_Tab || s == XKB_KEY_ISO_Left_Tab) {
		A.onglet = !A.onglet;
		return;
	}
	if (s == XKB_KEY_Escape) {
		if (A.query[0])
			A.query[0] = '\0';
		else
			A.running = false;
		return;
	}
	if (A.onglet == T_PERF) {
		int n = nb_ressources();
		if (s == XKB_KEY_Down)
			A.ressource = (A.ressource + 1) % n;
		else if (s == XKB_KEY_Up)
			A.ressource = (A.ressource + n - 1) % n;
		return;
	}
	int i = ligne_choisie();
	switch (s) {
	case XKB_KEY_Down:
		for (int j = i + 1; j < NL; j++)
			if (L[j].type != L_SECTION) {
				choisir_ligne(j);
				break;
			}
		return;
	case XKB_KEY_Up:
		for (int j = (i < 0 ? NL : i) - 1; j >= 0; j--)
			if (L[j].type != L_SECTION) {
				choisir_ligne(j);
				break;
			}
		return;
	case XKB_KEY_Right:
	case XKB_KEY_Left:
		if (i >= 0 && L[i].type == L_APP && (L[i].deplie != (s == XKB_KEY_Right)))
			basculer_deplie(L[i].pid);
		return;
	case XKB_KEY_Delete:
	case XKB_KEY_KP_Delete:
		fin_de_tache();
		return;
	case XKB_KEY_Return:
	case XKB_KEY_KP_Enter:
		if (i >= 0 && L[i].type == L_APP)
			aller_a_la_fenetre(L[i].pid);
		return;
	case XKB_KEY_BackSpace:
		effacer_car(A.query);
		return;
	default:
		break;
	}
	if (imprimable && strlen(A.query) + strlen(u) < sizeof A.query - 1) {
		strcat(A.query, u);
		A.scroll[T_PROC] = 0;
	}
}
static void kb_mods(void *dd, struct wl_keyboard *k, uint32_t serial, uint32_t dep, uint32_t lat, uint32_t lck,
		    uint32_t group)
{
	(void)dd; (void)k; (void)serial;
	if (A.xkb_state)
		xkb_state_update_mask(A.xkb_state, dep, lat, lck, 0, 0, group);
}
static void kb_repeat(void *d, struct wl_keyboard *k, int32_t r, int32_t dl) { (void)d; (void)k; (void)r; (void)dl; }
static const struct wl_keyboard_listener kb_listener = {
	.keymap = kb_keymap, .enter = kb_enter, .leave = kb_leave, .key = kb_key, .modifiers = kb_mods,
	.repeat_info = kb_repeat,
};

static void seat_caps(void *d, struct wl_seat *s, uint32_t caps)
{
	(void)d;
	bool kb = caps & WL_SEAT_CAPABILITY_KEYBOARD, ptr = caps & WL_SEAT_CAPABILITY_POINTER;
	if (ptr && !A.pointer) {
		A.pointer = wl_seat_get_pointer(s);
		wl_pointer_add_listener(A.pointer, &pointer_listener, NULL);
	} else if (!ptr && A.pointer) {
		wl_pointer_release(A.pointer);
		A.pointer = NULL;
	}
	if (kb && !A.keyboard) {
		A.keyboard = wl_seat_get_keyboard(s);
		wl_keyboard_add_listener(A.keyboard, &kb_listener, NULL);
	} else if (!kb && A.keyboard) {
		wl_keyboard_release(A.keyboard);
		A.keyboard = NULL;
	}
}
static void seat_name(void *d, struct wl_seat *s, const char *n) { (void)d; (void)s; (void)n; }
static const struct wl_seat_listener seat_listener = { .capabilities = seat_caps, .name = seat_name };

static uint32_t minv(uint32_t a, uint32_t b) { return a < b ? a : b; }

static void reg_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver)
{
	(void)d;
	if (!strcmp(iface, wl_compositor_interface.name))
		A.compositor = wl_registry_bind(r, name, &wl_compositor_interface, minv(ver, 4));
	else if (!strcmp(iface, wl_shm_interface.name))
		A.shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
	else if (!strcmp(iface, wl_seat_interface.name) && !A.seat) {
		A.seat = wl_registry_bind(r, name, &wl_seat_interface, minv(ver, 4));
		wl_seat_add_listener(A.seat, &seat_listener, NULL);
	} else if (!strcmp(iface, xdg_wm_base_interface.name)) {
		A.wm_base = wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
		xdg_wm_base_add_listener(A.wm_base, &wm_listener, NULL);
	}
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t n) { (void)d; (void)r; (void)n; }
static const struct wl_registry_listener reg_listener = { .global = reg_global, .global_remove = reg_remove };

/* --------------------------------------------------- mode texte (sans écran) */

/* plume-taches --liste : les processus et la machine, en texte (tests, terminal) */
static int liste_texte(void)
{
	sys_init(&S);
	usleep(1000000);
	sys_fenetres(&S);
	sys_mesurer(&S);
	char m[32], t[32];
	format_octets((S.mem_total - S.mem_dispo) * 1024.0, m, sizeof m);
	format_octets(S.mem_total * 1024.0, t, sizeof t);
	printf("Processeur %.1f %%  (%d logiques, %s)\nMémoire %s / %s\n", S.cpu, S.ncpu, S.modele_cpu, m, t);
	for (int i = 0; i < S.nd; i++)
		printf("Disque %s  activité %.1f %%\n", S.d[i].nom, S.d[i].activite);
	for (int i = 0; i < S.nr; i++)
		printf("Réseau %s%s  %s\n", S.r[i].nom, S.r[i].wifi ? " (wifi)" : "", S.r[i].ipv4);
	printf("%-7s %-7s %-28s %6s %10s %s\n", "PID", "CHEF", "NOM", "CPU%", "MÉMOIRE", "APPLICATION");
	for (int i = 0; i < S.np; i++) {
		struct proc *p = &S.p[i];
		format_octets(p->mem * 1024.0, m, sizeof m);
		printf("%-7d %-7d %-28s %6.1f %10s %s\n", (int)p->pid, (int)p->chef, p->nom, p->cpu, m,
		       p->fenetre ? p->app : "");
	}
	return 0;
}

int main(int argc, char **argv)
{
	if (argc > 1 && (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help"))) {
		printf("Usage : %s            gestionnaire des tâches (Ctrl + Maj + Échap)\n"
		       "        %s --liste    processus et machine, en texte\n", argv[0], argv[0]);
		return 0;
	}
	setlocale(LC_ALL, "");
	signal(SIGPIPE, SIG_IGN);
	if (argc > 1 && !strcmp(argv[1], "--liste"))
		return liste_texte();
	A.display = wl_display_connect(NULL);
	if (!A.display) {
		fprintf(stderr, "plume-taches : pas de connexion Wayland (lance-le depuis le bureau, ou plume-taches --liste)\n");
		return 1;
	}
	if (pf_deja_ouvert("plume-taches")) /* Ctrl+Maj+Échap une 2e fois : la fenêtre revient devant */
		return 0;
	sys_init(&S);
	A.xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	struct wl_registry *reg = wl_display_get_registry(A.display);
	wl_registry_add_listener(reg, &reg_listener, NULL);
	wl_display_roundtrip(A.display);
	if (!A.compositor || !A.shm || !A.wm_base) {
		fprintf(stderr, "plume-taches : compositeur incomplet\n");
		return 1;
	}
	A.surface = wl_compositor_create_surface(A.compositor);
	A.xdg_surface = xdg_wm_base_get_xdg_surface(A.wm_base, A.surface);
	xdg_surface_add_listener(A.xdg_surface, &xs_listener, NULL);
	A.toplevel = xdg_surface_get_toplevel(A.xdg_surface);
	xdg_toplevel_add_listener(A.toplevel, &tl_listener, NULL);
	xdg_toplevel_set_app_id(A.toplevel, "plume-taches");
	xdg_toplevel_set_title(A.toplevel, "Gestionnaire des tâches");
	xdg_toplevel_set_min_size(A.toplevel, 760, 460);
	wl_surface_commit(A.surface);
	const char *xs = getenv("XCURSOR_SIZE");
	cursor_theme = wl_cursor_theme_load(getenv("XCURSOR_THEME"), xs && atoi(xs) > 0 ? atoi(xs) : 24, A.shm);
	cursor_surface = wl_compositor_create_surface(A.compositor);

	A.running = true;
	double prochaine = horloge() + 1;
	while (A.running) {
		double t = horloge();
		if (t >= prochaine) { /* une mesure par seconde, comme la vitesse « normale » de Windows */
			if (S.tour % 2 == 0)
				sys_fenetres(&S);
			sys_mesurer(&S);
			surveiller_fins();
			prochaine = t + 1;
			A.dirty = true;
		}
		if (A.dirty && !A.frame_cb && A.configured)
			render();
		while (wl_display_prepare_read(A.display) != 0)
			wl_display_dispatch_pending(A.display);
		wl_display_flush(A.display);
		struct pollfd fd = { .fd = wl_display_get_fd(A.display), .events = POLLIN };
		int attendre = A.dirty && !A.frame_cb ? 0 : (int)fmax(0, (prochaine - horloge()) * 1000) + 1;
		if (poll(&fd, 1, attendre) < 0) {
			wl_display_cancel_read(A.display);
			if (errno == EINTR)
				continue;
			break;
		}
		if (fd.revents & POLLIN) {
			if (wl_display_read_events(A.display) < 0)
				break;
		} else {
			wl_display_cancel_read(A.display);
		}
		if (fd.revents & (POLLERR | POLLHUP))
			break;
		if (wl_display_dispatch_pending(A.display) < 0)
			break;
	}
	return 0;
}
