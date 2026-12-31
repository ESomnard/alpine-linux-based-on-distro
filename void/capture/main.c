/*
 * plume-capture — Outil Capture d'écran de Plume, à la façon de Windows 11.
 *
 *   Impr écran, Win+Maj+S   l'écran se fige et s'assombrit, une barre apparaît en haut :
 *                           Photo | Vidéo | Texte · Rectangle · Fenêtre · Plein écran · Forme libre
 *                           · Délai (photo, texte) ou Son (vidéo) · ✕
 *   Win+Maj+R               la même barre, en mode Vidéo
 *   Win+Maj+T               la même barre, en mode Texte
 *   Win+Impr                tout l'écran, tout de suite (fichier + presse-papiers)
 *   Alt+Impr                la fenêtre active, tout de suite
 *
 * Photo : copiée dans le presse-papiers et enregistrée dans Images/Captures d'écran ;
 * une notification permet de l'ouvrir. Vidéo : wf-recorder enregistre la zone dans
 * Vidéos/Enregistrements d'écran ; une petite barre (● 00:12 · ■ Arrêter · ✕) reste à
 * l'écran, et relancer plume-capture (Impr écran) arrête aussi l'enregistrement.
 * Texte : celui de la zone (image, PDF scanné, message d'erreur…) est lu par Tesseract, sur ce PC,
 * et copié dans le presse-papiers.
 *
 * L'écran est figé avec grim (une seule image pour tous les écrans) ; la barre et la
 * sélection sont des surfaces wlr-layer-shell « overlay », une par écran.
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
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-cursor.h>
#include <xkbcommon/xkbcommon.h>

#include "theme.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#pragma GCC diagnostic ignored "-Wformat-truncation"

#define FONT "Inter, DejaVu Sans"
#define C_BG 0x02060b
#define C_TEXT 0xcdeefc
#define C_MUTED 0x5f8ea5
#define C_REC 0xff4d5e
#define MAX_OUT 8
#define MAX_WIN 128
#define MAX_PTS 8192

enum { M_PHOTO, M_VIDEO, M_TEXTE };
enum { S_RECT, S_FENETRE, S_ECRAN, S_LIBRE, NSHAPE };
enum { ST_CHOIX, ST_DELAI, ST_ENREG };
/* boutons de la barre */
enum { B_PHOTO, B_VIDEO, B_TEXTE, B_RECT, B_FENETRE, B_ECRAN, B_LIBRE, B_OPTION, B_FERMER, NB };
/* boutons de la barre d'enregistrement */
enum { R_ARRETER, R_ANNULER, NR };

static const int DELAIS[] = { 0, 3, 5, 10 };
static const char *SONS[] = { "aucun", "système", "micro" };

struct buffer { struct wl_buffer *wl; void *data; size_t size; cairo_surface_t *cs; int w, h; bool busy; };
struct rectd { double x, y, w, h; };

struct output {
	struct wl_output *wl;
	uint32_t gname;
	char name[64];
	int scale;                     /* échelle entière du tampon */
	struct rectd r;                /* place dans la disposition (coordonnées logiques de sway) */
	bool focused, known;
	struct wl_surface *surface;
	struct zwlr_layer_surface_v1 *layer;
	struct wl_callback *frame_cb;
	struct buffer buffers[2];
	int w, h;
	bool configured, dirty;
};

static struct {
	struct wl_display *display;
	struct wl_compositor *compositor;
	struct wl_shm *shm;
	struct wl_seat *seat;
	struct wl_pointer *pointer;
	struct wl_keyboard *keyboard;
	struct zwlr_layer_shell_v1 *layer_shell;
	struct xkb_context *xkb;
	struct xkb_keymap *keymap;
	struct xkb_state *xkb_state;
	struct wl_cursor_theme *cursor_theme;
	struct wl_surface *cursor_surface;
	uint32_t ptr_serial;
	const char *cursor_name;

	struct output out[MAX_OUT];
	int nout;
	struct output *ptr_out;        /* écran sous la souris */
	double gx, gy;                 /* souris, coordonnées globales */
	bool running;

	int state, mode, shape, delai, son;
	/* image figée de tous les écrans */
	cairo_surface_t *frozen;
	double fx0, fy0, S;            /* origine de la disposition, pixels par unité logique */
	/* fenêtres visibles (mode Fenêtre) */
	struct rectd win[MAX_WIN];
	int nwin, hover_win;
	/* sélection */
	bool dragging;
	double sx, sy;
	struct { double x, y; } *pts;
	int npts;
	/* barre */
	struct rectd btn[NB];
	int hover_btn;
	struct output *bar_out;
	/* délai */
	double delai_fin, delai_clic;
	/* enregistrement */
	pid_t rec_pid;
	double rec_t0;
	char rec_file[1024], rec_log[256];
	struct output *rec_out;
	struct rectd rec_r;            /* zone enregistrée (globale) */
	struct rectd rbtn[NR], rec_bar;
	int hover_rbtn;
	bool rec_ecran;
} A = { .hover_win = -1, .hover_btn = -1, .hover_rbtn = -1 };

static char pid_path[256];
static volatile sig_atomic_t got_usr1;

/* ------------------------------ outils ------------------------------- */

static double now_s(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void rgb(cairo_t *cr, uint32_t c, double a)
{
	cairo_set_source_rgba(cr, ((c >> 16) & 255) / 255.0, ((c >> 8) & 255) / 255.0, (c & 255) / 255.0, a);
}

static void rrect(cairo_t *cr, double x, double y, double w, double h, double r)
{
	if (r > w / 2) r = w / 2;
	if (r > h / 2) r = h / 2;
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
	cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
	cairo_arc(cr, x + r, y + r, r, M_PI, 1.5 * M_PI);
	cairo_close_path(cr);
}

/* texte centré verticalement sur cy ; align 0 gauche, 1 centre, 2 droite ; renvoie la largeur */
static double txt(cairo_t *cr, double px, int weight, uint32_t col, double a, double x, double cy, int align,
		  const char *s)
{
	static cairo_t *mesure; /* contexte pour mesurer sans dessiner */
	if (!mesure)
		mesure = cairo_create(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1));
	PangoLayout *l = pango_cairo_create_layout(cr ? cr : mesure);
	PangoFontDescription *fd = pango_font_description_from_string(FONT);
	pango_font_description_set_absolute_size(fd, px * PANGO_SCALE);
	pango_font_description_set_weight(fd, weight);
	pango_layout_set_font_description(l, fd);
	pango_font_description_free(fd);
	pango_layout_set_text(l, s, -1);
	int w, h;
	pango_layout_get_pixel_size(l, &w, &h);
	if (cr) {
		double tx = align == 0 ? x : align == 1 ? x - w / 2.0 : x - w;
		cairo_move_to(cr, tx, cy - h / 2.0);
		rgb(cr, col, a);
		pango_cairo_show_layout(cr, l);
		cairo_new_path(cr); /* sinon la forme suivante serait reliée au texte */
	}
	g_object_unref(l);
	return w;
}

static bool in_rect(struct rectd r, double x, double y)
{
	return r.w > 0 && x >= r.x && x <= r.x + r.w && y >= r.y && y <= r.y + r.h;
}

/* lit toute la sortie d'une commande (sh -c) */
static char *run_read(const char *cmd)
{
	FILE *p = popen(cmd, "r");
	if (!p)
		return NULL;
	size_t cap = 4096, n = 0;
	char *buf = malloc(cap);
	size_t k;
	while (buf && (k = fread(buf + n, 1, cap - n - 1, p)) > 0) {
		n += k;
		if (cap - n < 1024) {
			char *nb = realloc(buf, cap *= 2);
			if (!nb) { free(buf); buf = NULL; break; }
			buf = nb;
		}
	}
	pclose(p);
	if (buf)
		buf[n] = '\0';
	return buf;
}

/* lance un programme détaché : argv, entrée standard depuis un fichier (ou rien) */
static pid_t spawn(char *const argv[], const char *stdin_file, bool detach)
{
	pid_t p = fork();
	if (p != 0)
		return p;
	if (detach) {
		setsid();
		if (fork() != 0)
			_exit(0);
	}
	for (int s = 1; s < NSIG; s++)
		signal(s, SIG_DFL);
	int fd = open(stdin_file ? stdin_file : "/dev/null", O_RDONLY);
	if (fd >= 0) {
		dup2(fd, 0);
		close(fd);
	}
	execvp(argv[0], argv);
	_exit(127);
}

static void spawn_wait(char *const argv[], const char *stdin_file)
{
	pid_t p = spawn(argv, stdin_file, true);
	if (p > 0)
		waitpid(p, NULL, 0); /* le premier enfant sort tout de suite */
}

/* dossier XDG (Images, Vidéos) + sous-dossier, créé au besoin */
static void dossier(const char *xdg, const char *defaut, const char *sous, char *out, size_t cap)
{
	char cmd[64];
	snprintf(cmd, sizeof cmd, "xdg-user-dir %s 2>/dev/null", xdg);
	char *d = run_read(cmd);
	const char *home = getenv("HOME");
	char base[900];
	if (d && d[0] == '/') {
		d[strcspn(d, "\n")] = '\0';
		snprintf(base, sizeof base, "%s", d);
	} else {
		snprintf(base, sizeof base, "%s/%s", home ? home : "", defaut);
	}
	free(d);
	/* xdg-user-dir renvoie $HOME quand le dossier n'est pas configuré */
	if (home && !strcmp(base, home))
		snprintf(base, sizeof base, "%s/%s", home, defaut);
	mkdir(base, 0755);
	snprintf(out, cap, "%s/%s", base, sous);
	mkdir(out, 0755);
}

static void horodatage(char *out, size_t cap)
{
	time_t t = time(NULL);
	struct tm tm;
	localtime_r(&t, &tm);
	strftime(out, cap, "%Y-%m-%d %H%M%S", &tm);
}

/* notification ; « Ouvrir » lance la visionneuse (en arrière-plan, après notre sortie) */
static void notifier(const char *titre, const char *corps, const char *fichier, const char *visionneuse)
{
	pid_t p = fork();
	if (p != 0) {
		if (p > 0)
			waitpid(p, NULL, 0);
		return;
	}
	setsid();
	if (fork() != 0)
		_exit(0);
	/* ce processus attend le clic « Ouvrir » : il ne doit garder ni la connexion Wayland
	 * (sinon la barre resterait affichée) ni le nom plume-capture */
	prctl(PR_SET_NAME, "capture-notif");
	for (int fd = 3; fd < 1024; fd++)
		close(fd);
	for (int sg = 1; sg < NSIG; sg++)
		signal(sg, SIG_DFL);
	char *argv[] = { "notify-send", "-a", "Capture d'écran", "-i", (char *)(fichier ? fichier : "camera-photo"),
			 "-A", "default=Ouvrir", (char *)titre, (char *)corps, NULL };
	int pfd[2];
	if (pipe(pfd) < 0)
		_exit(0);
	pid_t n = fork();
	if (n == 0) {
		/* notify-send convertit ses textes depuis la locale : sans locale UTF-8 valide,
		 * il refuse les accents (« Invalid byte sequence ») et n'affiche rien */
		setenv("LC_ALL", "C.UTF-8", 1);
		dup2(pfd[1], 1);
		close(pfd[0]);
		close(pfd[1]);
		execvp(argv[0], argv);
		_exit(127);
	}
	close(pfd[1]);
	char rep[64] = "";
	ssize_t k = read(pfd[0], rep, sizeof rep - 1);
	rep[k > 0 ? k : 0] = '\0';
	waitpid(n, NULL, 0);
	if (fichier && visionneuse && !strncmp(rep, "default", 7)) {
		char *v[] = { (char *)visionneuse, (char *)fichier, NULL };
		execvp(v[0], v);
	}
	_exit(0);
}

/* ------------------------------ sway --------------------------------- */

static void lire_ecrans(void)
{
	char *s = run_read("swaymsg -r -t get_outputs 2>/dev/null | jq -r '.[] | select(.active) | "
			   "\"\\(.name) \\(.rect.x) \\(.rect.y) \\(.rect.width) \\(.rect.height) \\(.focused)\"'");
	if (!s)
		return;
	for (char *l = strtok(s, "\n"); l; l = strtok(NULL, "\n")) {
		char name[64], foc[8];
		double x, y, w, h;
		if (sscanf(l, "%63s %lf %lf %lf %lf %7s", name, &x, &y, &w, &h, foc) != 6)
			continue;
		for (int i = 0; i < A.nout; i++)
			if (!strcmp(A.out[i].name, name)) {
				A.out[i].r = (struct rectd){ x, y, w, h };
				A.out[i].focused = !strcmp(foc, "true");
				A.out[i].known = true;
			}
	}
	free(s);
}

/* fenêtres visibles (les flottantes en dernier : elles sont au-dessus) */
static void lire_fenetres(void)
{
	A.nwin = 0;
	char *s = run_read("swaymsg -r -t get_tree 2>/dev/null | jq -r '[.. | objects | select(.type == \"workspace\")] | "
			   ".[] | (.nodes, .floating_nodes) | .. | objects | select(.visible == true and (.pid // 0) > 0) | "
			   "\"\\(.rect.x) \\(.rect.y) \\(.rect.width) \\(.rect.height)\"'");
	if (!s)
		return;
	for (char *l = strtok(s, "\n"); l && A.nwin < MAX_WIN; l = strtok(NULL, "\n")) {
		struct rectd r;
		if (sscanf(l, "%lf %lf %lf %lf", &r.x, &r.y, &r.w, &r.h) == 4 && r.w > 4 && r.h > 4)
			A.win[A.nwin++] = r;
	}
	free(s);
}

static bool fenetre_active(struct rectd *r)
{
	char *s = run_read("swaymsg -r -t get_tree 2>/dev/null | jq -r '.. | objects | select(.focused == true and "
			   "(.pid // 0) > 0) | \"\\(.rect.x) \\(.rect.y) \\(.rect.width) \\(.rect.height)\"' | head -n 1");
	bool ok = s && sscanf(s, "%lf %lf %lf %lf", &r->x, &r->y, &r->w, &r->h) == 4 && r->w > 0;
	free(s);
	return ok;
}

/* ------------------------------ figer -------------------------------- */

static bool figer(void)
{
	char f[300];
	const char *rt = getenv("XDG_RUNTIME_DIR");
	snprintf(f, sizeof f, "%s/plume-capture-%d.png", rt && *rt ? rt : "/tmp", (int)getpid());
	char *argv[] = { "grim", "-t", "png", "-l", "0", f, NULL };
	pid_t p = spawn(argv, NULL, false);
	int st = 1;
	if (p > 0)
		waitpid(p, &st, 0);
	if (A.frozen) {
		cairo_surface_destroy(A.frozen);
		A.frozen = NULL;
	}
	if (st != 0) {
		unlink(f);
		return false;
	}
	A.frozen = cairo_image_surface_create_from_png(f);
	unlink(f);
	if (cairo_surface_status(A.frozen) != CAIRO_STATUS_SUCCESS)
		return false;
	double x0 = 1e9, y0 = 1e9, x1 = -1e9;
	for (int i = 0; i < A.nout; i++) {
		struct rectd r = A.out[i].r;
		if (!A.out[i].known)
			continue;
		x0 = fmin(x0, r.x);
		y0 = fmin(y0, r.y);
		x1 = fmax(x1, r.x + r.w);
	}
	if (x1 <= x0) { /* sway muet : un seul écran supposé */
		x0 = y0 = 0;
		x1 = cairo_image_surface_get_width(A.frozen);
	}
	A.fx0 = x0;
	A.fy0 = y0;
	A.S = cairo_image_surface_get_width(A.frozen) / (x1 - x0);
	return true;
}

/* ------------------------------ résultat ----------------------------- */

/* découpe la zone (globale) dans l'image figée ; forme libre : le reste est transparent */
/* le morceau r de l'image figée (NULL : hors de l'écran) */
static cairo_surface_t *decouper(struct rectd r, bool libre)
{
	if (!A.frozen)
		return NULL;
	int iw = cairo_image_surface_get_width(A.frozen), ih = cairo_image_surface_get_height(A.frozen);
	double px = floor((r.x - A.fx0) * A.S), py = floor((r.y - A.fy0) * A.S);
	double pw = ceil(r.w * A.S), ph = ceil(r.h * A.S);
	if (px < 0) { pw += px; px = 0; }
	if (py < 0) { ph += py; py = 0; }
	if (px + pw > iw) pw = iw - px;
	if (py + ph > ih) ph = ih - py;
	if (pw < 1 || ph < 1)
		return NULL;
	cairo_surface_t *img = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)pw, (int)ph);
	cairo_t *cr = cairo_create(img);
	if (libre && A.npts > 2) {
		cairo_translate(cr, -px, -py);
		cairo_scale(cr, A.S, A.S);
		cairo_translate(cr, -A.fx0, -A.fy0);
		cairo_move_to(cr, A.pts[0].x, A.pts[0].y);
		for (int i = 1; i < A.npts; i++)
			cairo_line_to(cr, A.pts[i].x, A.pts[i].y);
		cairo_close_path(cr);
		cairo_identity_matrix(cr);
		cairo_clip(cr);
	}
	cairo_set_source_surface(cr, A.frozen, -px, -py);
	cairo_paint(cr);
	cairo_destroy(cr);
	return img;
}

static bool enregistrer_photo(struct rectd r, bool libre)
{
	cairo_surface_t *img = decouper(r, libre);
	if (!img)
		return false;
	int pw = cairo_image_surface_get_width(img), ph = cairo_image_surface_get_height(img);
	char dir[1024], ts[32], file[1200];
	dossier("PICTURES", "Images", "Captures d'écran", dir, sizeof dir);
	horodatage(ts, sizeof ts);
	snprintf(file, sizeof file, "%s/Capture d'écran %s.png", dir, ts);
	cairo_status_t st = cairo_surface_write_to_png(img, file);
	cairo_surface_destroy(img);
	if (st != CAIRO_STATUS_SUCCESS) {
		notifier("Capture impossible", "Le dossier Images/Captures d'écran n'est pas accessible.", NULL, NULL);
		return false;
	}
	char *wl[] = { "wl-copy", "--type", "image/png", NULL };
	spawn_wait(wl, file);
	char corps[300];
	snprintf(corps, sizeof corps, "Copiée dans le presse-papiers (Ctrl+V pour la coller) et enregistrée dans "
				      "Images/Captures d'écran — %d × %d", pw, ph);
	notifier("Capture d'écran", corps, file, "imv");
	return true;
}

/* copie texte dans le presse-papiers */
static void copier_texte(const char *t)
{
	FILE *p = popen("wl-copy --type 'text/plain;charset=utf-8'", "w");
	if (p) {
		fputs(t, p);
		pclose(p);
	}
}

/* lit le texte de la zone. Tesseract est fait pour du papier numérisé : on lui prépare une image comme il
 * les aime, trois fois plus grande, en gris, et sombre sur clair (les fenêtres de Plume sont l'inverse) */
static void lire_texte(struct rectd r, bool libre)
{
	cairo_surface_t *img = decouper(r, libre);
	if (!img)
		return;
	int w = cairo_image_surface_get_width(img), h = cairo_image_surface_get_height(img);
	double k = A.S >= 2 ? 2 : 3;
	while (k > 1 && (w * k > 12000 || h * k > 12000))
		k -= 0.5;
	int W = (int)(w * k), H = (int)(h * k);
	cairo_surface_t *g = cairo_image_surface_create(CAIRO_FORMAT_RGB24, W + 40, H + 40);
	cairo_t *cr = cairo_create(g);
	cairo_translate(cr, 20, 20);
	cairo_scale(cr, k, k);
	cairo_set_source_surface(cr, img, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
	cairo_paint(cr);
	cairo_destroy(cr);
	cairo_surface_destroy(img);
	cairo_surface_flush(g);
	unsigned char *d = cairo_image_surface_get_data(g);
	int st = cairo_image_surface_get_stride(g);
	uint64_t somme = 0;
	for (int y = 20; y < H + 20; y++)
		for (int x = 20; x < W + 20; x++) {
			unsigned char *p = d + y * st + x * 4;
			somme += p[0] = p[1] = p[2] = (unsigned char)((p[0] * 29 + p[1] * 150 + p[2] * 77) >> 8);
		}
	int moyen = (int)(somme / ((uint64_t)W * H));
	for (int y = 0; y < H + 40; y++)
		for (int x = 0; x < W + 40; x++) {
			unsigned char *p = d + y * st + x * 4;
			bool bord = x < 20 || y < 20 || x >= W + 20 || y >= H + 20; /* marge : la couleur du fond */
			unsigned char v = bord ? (unsigned char)moyen : p[0];
			p[0] = p[1] = p[2] = moyen < 128 ? 255 - v : v;
		}
	cairo_surface_mark_dirty(g);
	char file[512], cmd[1200];
	const char *rt = getenv("XDG_RUNTIME_DIR");
	snprintf(file, sizeof file, "%s/plume-capture-texte.png", rt && *rt ? rt : "/tmp");
	cairo_status_t ok = cairo_surface_write_to_png(g, file);
	cairo_surface_destroy(g);
	if (ok != CAIRO_STATUS_SUCCESS) {
		notifier("Lecture impossible", "Plus de place pour l'image à lire.", NULL, NULL);
		return;
	}
	/* toutes les langues installées (le français d'office ; d'autres : sudo apt install tesseract-ocr-…) ;
	 * « equ » et « osd » n'en sont pas. Void appelle la commande tesseract-ocr, pour un jeu du même nom */
	snprintf(cmd, sizeof cmd, "T=$(command -v tesseract-ocr || command -v tesseract) || { echo '!'; exit; }; "
		 "l=$($T --list-langs 2>/dev/null | grep -xE '[a-z]{3}(_[a-z]+)?' | grep -vxE 'osd|equ' | paste -sd+ -); "
		 "$T '%s' - --dpi 300 -l \"$l\" 2>/dev/null", file);
	char *t = run_read(cmd);
	unlink(file);
	size_t n = t ? strlen(t) : 0;
	while (n && strchr(" \n\f\t", t[n - 1]))
		t[--n] = '\0';
	if (!t || !strcmp(t, "!")) {
		notifier("Lecture impossible", "Le lecteur de texte (tesseract-ocr) n'est pas installé.", NULL, NULL);
	} else if (!n) {
		notifier("Aucun texte trouvé", "Choisis une zone un peu plus grande autour du texte.", NULL, NULL);
	} else {
		copier_texte(t);
		char *debut = g_utf8_strlen(t, -1) > 120 ? g_utf8_substring(t, 0, 120) : g_strdup(t);
		char *corps = g_markup_printf_escaped("%s%s", debut, strlen(debut) < n ? "…" : "");
		notifier("Texte copié (Ctrl+V pour le coller)", corps, NULL, NULL);
		g_free(corps);
		g_free(debut);
	}
	free(t);
}

/* ------------------------------ tampons ------------------------------ */

static void buffer_release(void *data, struct wl_buffer *b)
{
	(void)b;
	((struct buffer *)data)->busy = false;
}
static const struct wl_buffer_listener buffer_listener = { .release = buffer_release };

static void buffer_free(struct buffer *b)
{
	if (b->cs) cairo_surface_destroy(b->cs);
	if (b->wl) wl_buffer_destroy(b->wl);
	if (b->data) munmap(b->data, b->size);
	memset(b, 0, sizeof *b);
}

static struct buffer *get_buffer(struct output *o, int w, int h)
{
	for (int i = 0; i < 2; i++) {
		struct buffer *b = &o->buffers[i];
		if (b->busy)
			continue;
		if (b->w != w || b->h != h) {
			buffer_free(b);
			int stride = w * 4;
			size_t size = (size_t)stride * h;
			int fd = memfd_create("plume-capture", MFD_CLOEXEC);
			if (fd < 0 || ftruncate(fd, size) < 0) {
				if (fd >= 0) close(fd);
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
			wl_buffer_add_listener(b->wl, &buffer_listener, b);
			b->data = data;
			b->size = size;
			b->w = w;
			b->h = h;
			b->cs = cairo_image_surface_create_for_data(data, CAIRO_FORMAT_ARGB32, w, h, stride);
		}
		return b;
	}
	return NULL;
}

static void redraw_all(void)
{
	for (int i = 0; i < A.nout; i++)
		A.out[i].dirty = true;
}

/* ------------------------------ dessin ------------------------------- */

static struct rectd sel_rect(void)
{
	return (struct rectd){ fmin(A.sx, A.gx), fmin(A.sy, A.gy), fabs(A.gx - A.sx), fabs(A.gy - A.sy) };
}

static void bouton(cairo_t *cr, struct rectd r, const char *label, bool on, bool hov, bool dim)
{
	rrect(cr, r.x, r.y, r.w, r.h, r.h / 2);
	rgb(cr, C_LINE, on ? 0.28 : hov ? 0.12 : 0);
	cairo_fill_preserve(cr);
	if (on) {
		rgb(cr, C_LINE, 0.9);
		cairo_set_line_width(cr, 1.2);
		cairo_stroke(cr);
	} else {
		cairo_new_path(cr);
	}
	txt(cr, 13, on ? PANGO_WEIGHT_SEMIBOLD : PANGO_WEIGHT_NORMAL, on ? 0xffffff : dim ? C_MUTED : C_TEXT,
	    dim ? 0.5 : 1, r.x + r.w / 2, r.y + r.h / 2, 1, label);
}

static const char *libelle(int b)
{
	static char opt[48];
	switch (b) {
	case B_PHOTO: return "◉  Photo";
	case B_VIDEO: return "●  Vidéo";
	case B_TEXTE: return "T  Texte";
	case B_RECT: return "⬚  Rectangle";
	case B_FENETRE: return "▢  Fenêtre";
	case B_ECRAN: return "▣  Plein écran";
	case B_LIBRE: return "✎  Forme libre";
	case B_OPTION:
		if (A.mode == M_VIDEO)
			snprintf(opt, sizeof opt, "♪  Son : %s", SONS[A.son]);
		else if (A.delai)
			snprintf(opt, sizeof opt, "◷  Délai : %d s…", DELAIS[A.delai]);
		else
			snprintf(opt, sizeof opt, "◷  Sans délai");
		return opt;
	default: return "✕";
	}
}

/* barre en haut de l'écran actif (coordonnées globales) */
static void barre(cairo_t *cr, struct output *o)
{
	double h = 36, pad = 6, gap = 4, sep = 14;
	double w[NB], total = pad * 2;
	for (int b = 0; b < NB; b++) {
		w[b] = b == B_FERMER ? h : txt(NULL, 13, PANGO_WEIGHT_SEMIBOLD, 0, 1, 0, 0, 0, libelle(b)) + 30;
		total += w[b] + gap;
	}
	total += sep * 3;
	double x = o->r.x + (o->r.w - total) / 2, y = o->r.y + 18;
	struct rectd bar = { x, y, total, h + pad * 2 };
	/* ombre + fond */
	rrect(cr, bar.x - 2, bar.y + 3, bar.w + 4, bar.h + 2, (bar.h + 2) / 2);
	cairo_set_source_rgba(cr, 0, 0, 0, 0.35);
	cairo_fill(cr);
	rrect(cr, bar.x, bar.y, bar.w, bar.h, bar.h / 2);
	rgb(cr, C_BG, 0.94);
	cairo_fill_preserve(cr);
	rgb(cr, C_LINEDIM, 1);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	double cx = x + pad;
	for (int b = 0; b < NB; b++) {
		if (b == B_RECT || b == B_OPTION || b == B_FERMER) {
			rgb(cr, C_LINEDIM, 1);
			cairo_rectangle(cr, cx + sep / 2 - 2, y + pad + 8, 1, h - 16);
			cairo_fill(cr);
			cx += sep;
		}
		A.btn[b] = (struct rectd){ cx, y + pad, w[b], h };
		bool on = (b == B_PHOTO && A.mode == M_PHOTO) || (b == B_VIDEO && A.mode == M_VIDEO) || (b == B_TEXTE && A.mode == M_TEXTE) ||
			  (b >= B_RECT && b <= B_LIBRE && A.shape == b - B_RECT);
		bool dim = b == B_LIBRE && A.mode == M_VIDEO; /* pas de vidéo en forme libre */
		bouton(cr, A.btn[b], libelle(b), on, A.hover_btn == b, dim);
		cx += w[b] + gap;
	}
	if (getenv("PLUME_CAPTURE_DEBUG")) /* pour les tests : où cliquer */
		for (int b = 0; b < NB; b++)
			fprintf(stderr, "bouton %d %.0f %.0f\n", b, A.btn[b].x + A.btn[b].w / 2, A.btn[b].y + A.btn[b].h / 2);
	/* consigne */
	const char *aide = A.shape == S_RECT ? "Fais glisser pour choisir une zone"
			   : A.shape == S_FENETRE ? "Clique sur une fenêtre"
			   : A.shape == S_ECRAN ? "Clique sur l'écran à prendre"
					       : "Dessine le contour à la souris";
	char l[160];
	snprintf(l, sizeof l, "%s%s  ·  Échap pour annuler", aide,
		 A.mode == M_VIDEO ? " à filmer" : A.mode == M_TEXTE ? " : son texte sera copié" : "");
	double lw = txt(NULL, 12, PANGO_WEIGHT_NORMAL, 0, 1, 0, 0, 0, l) + 28;
	double ly = bar.y + bar.h + 10;
	rrect(cr, o->r.x + (o->r.w - lw) / 2, ly, lw, 26, 13);
	rgb(cr, C_BG, 0.8);
	cairo_fill(cr);
	txt(cr, 12, PANGO_WEIGHT_NORMAL, C_TEXT, 0.9, o->r.x + o->r.w / 2, ly + 13, 1, l);
}

static void cadre(cairo_t *cr, struct rectd r, uint32_t col)
{
	cairo_rectangle(cr, r.x + 0.5, r.y + 0.5, r.w - 1, r.h - 1);
	rgb(cr, col, 0.25);
	cairo_set_line_width(cr, 5);
	cairo_stroke_preserve(cr);
	rgb(cr, col, 1);
	cairo_set_line_width(cr, 1.5);
	cairo_stroke(cr);
}

static void etiquette_taille(cairo_t *cr, struct rectd r)
{
	char s[48];
	snprintf(s, sizeof s, "%d × %d", (int)lround(r.w * A.S), (int)lround(r.h * A.S));
	double w = txt(NULL, 12, PANGO_WEIGHT_SEMIBOLD, 0, 1, 0, 0, 0, s) + 16;
	double y = r.y + r.h + 8;
	rrect(cr, r.x, y, w, 22, 6);
	rgb(cr, C_BG, 0.85);
	cairo_fill(cr);
	txt(cr, 12, PANGO_WEIGHT_SEMIBOLD, C_TEXT, 1, r.x + 8, y + 11, 0, s);
}

static void dessiner_choix(cairo_t *cr, struct output *o)
{
	/* image figée, assombrie sauf la zone choisie */
	cairo_save(cr);
	cairo_translate(cr, A.fx0, A.fy0);
	cairo_scale(cr, 1 / A.S, 1 / A.S);
	cairo_set_source_surface(cr, A.frozen, 0, 0);
	cairo_paint(cr);
	cairo_restore(cr);

	bool have = false;
	struct rectd hole = { 0 };
	if (A.shape == S_RECT && A.dragging) {
		hole = sel_rect();
		have = hole.w > 0 && hole.h > 0;
	} else if (A.shape == S_FENETRE && A.hover_win >= 0) {
		hole = A.win[A.hover_win];
		have = true;
	} else if (A.shape == S_ECRAN && A.ptr_out) {
		hole = A.ptr_out->r;
		have = true;
	}
	cairo_rectangle(cr, o->r.x, o->r.y, o->r.w, o->r.h);
	if (have)
		cairo_rectangle(cr, hole.x, hole.y, hole.w, hole.h);
	else if (A.shape == S_LIBRE && A.npts > 2) {
		cairo_move_to(cr, A.pts[0].x, A.pts[0].y);
		for (int i = 1; i < A.npts; i++)
			cairo_line_to(cr, A.pts[i].x, A.pts[i].y);
		cairo_close_path(cr);
	}
	cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
	cairo_set_source_rgba(cr, 0, 0, 0, 0.5);
	cairo_fill(cr);
	cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);

	uint32_t col = A.mode == M_VIDEO ? C_REC : C_LINE;
	if (have && A.shape != S_ECRAN) {
		cadre(cr, hole, col);
		if (A.shape == S_RECT)
			etiquette_taille(cr, hole);
	} else if (have) {
		cadre(cr, (struct rectd){ hole.x + 2, hole.y + 2, hole.w - 4, hole.h - 4 }, col);
	}
	if (A.shape == S_LIBRE && A.npts > 1) {
		cairo_move_to(cr, A.pts[0].x, A.pts[0].y);
		for (int i = 1; i < A.npts; i++)
			cairo_line_to(cr, A.pts[i].x, A.pts[i].y);
		cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
		cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
		rgb(cr, col, 0.3);
		cairo_set_line_width(cr, 6);
		cairo_stroke_preserve(cr);
		rgb(cr, col, 1);
		cairo_set_line_width(cr, 2);
		cairo_stroke(cr);
	}
	if (o == A.bar_out)
		barre(cr, o);
}

static void dessiner_delai(cairo_t *cr, struct output *o)
{
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_rgba(cr, 0, 0, 0, 0);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	if (o != A.bar_out)
		return;
	int n = (int)ceil(A.delai_fin - now_s());
	if (n < 1)
		return;
	double cx = o->r.x + o->r.w / 2, cy = o->r.y + 70, r = 34;
	cairo_arc(cr, cx, cy, r, 0, 2 * M_PI);
	rgb(cr, C_BG, 0.85);
	cairo_fill_preserve(cr);
	rgb(cr, C_LINE, 1);
	cairo_set_line_width(cr, 2);
	cairo_stroke(cr);
	char s[8];
	snprintf(s, sizeof s, "%d", n);
	txt(cr, 30, PANGO_WEIGHT_BOLD, 0xffffff, 1, cx, cy, 1, s);
}

/* enregistrement : cadre rouge autour de la zone (dehors : il n'est pas filmé) + barre */
static void dessiner_enreg(cairo_t *cr, struct output *o)
{
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_rgba(cr, 0, 0, 0, 0);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	if (o != A.rec_out)
		return;
	struct rectd z = A.rec_r;
	if (!A.rec_ecran) {
		double dash[] = { 8, 5 };
		cairo_set_dash(cr, dash, 2, 0);
		rgb(cr, C_REC, 0.95);
		cairo_set_line_width(cr, 2);
		cairo_rectangle(cr, z.x - 2, z.y - 2, z.w + 4, z.h + 4);
		cairo_stroke(cr);
		cairo_set_dash(cr, NULL, 0, 0);
	}
	int el = (int)(now_s() - A.rec_t0);
	char t[32];
	snprintf(t, sizeof t, "%02d:%02d", el / 60, el % 60);
	double h = 40, w = 300;
	/* au-dessus de la zone si possible, sinon en dessous, sinon en haut de l'écran */
	double x = fmin(fmax(z.x + z.w / 2 - w / 2, o->r.x + 8), o->r.x + o->r.w - w - 8), y;
	if (z.y - h - 10 >= o->r.y)
		y = z.y - h - 10;
	else if (z.y + z.h + h + 10 <= o->r.y + o->r.h)
		y = z.y + z.h + 10;
	else
		y = o->r.y + 10;
	A.rec_bar = (struct rectd){ x, y, w, h };
	rrect(cr, x, y, w, h, h / 2);
	rgb(cr, C_BG, 0.94);
	cairo_fill_preserve(cr);
	rgb(cr, C_REC, 0.8);
	cairo_set_line_width(cr, 1.2);
	cairo_stroke(cr);
	double blink = fmod(now_s() - A.rec_t0, 1.0) < 0.6 ? 1 : 0.3;
	cairo_arc(cr, x + 22, y + h / 2, 6, 0, 2 * M_PI);
	rgb(cr, C_REC, blink);
	cairo_fill(cr);
	txt(cr, 14, PANGO_WEIGHT_SEMIBOLD, 0xffffff, 1, x + 36, y + h / 2, 0, t);
	A.rbtn[R_ARRETER] = (struct rectd){ x + 104, y + 5, 130, h - 10 };
	A.rbtn[R_ANNULER] = (struct rectd){ x + w - 52, y + 5, 46, h - 10 };
	for (int b = 0; b < NR; b++) {
		struct rectd r = A.rbtn[b];
		rrect(cr, r.x, r.y, r.w, r.h, r.h / 2);
		if (b == R_ARRETER)
			rgb(cr, C_REC, A.hover_rbtn == b ? 1 : 0.8);
		else
			rgb(cr, C_LINE, A.hover_rbtn == b ? 0.2 : 0.08);
		cairo_fill(cr);
		txt(cr, 13, PANGO_WEIGHT_SEMIBOLD, 0xffffff, 1, r.x + r.w / 2, r.y + r.h / 2, 1,
		    b == R_ARRETER ? "■  Arrêter" : "✕");
		if (getenv("PLUME_CAPTURE_DEBUG"))
			fprintf(stderr, "enreg %d %.0f %.0f\n", b, r.x + r.w / 2, r.y + r.h / 2);
	}
}

static const struct wl_callback_listener frame_listener;

static void render(struct output *o)
{
	if (!o->configured || o->w <= 0 || o->h <= 0 || o->frame_cb)
		return;
	struct buffer *b = get_buffer(o, o->w * o->scale, o->h * o->scale);
	if (!b)
		return;
	cairo_t *cr = cairo_create(b->cs);
	cairo_scale(cr, o->scale, o->scale);
	cairo_translate(cr, -o->r.x, -o->r.y);
	if (A.state == ST_CHOIX && A.frozen)
		dessiner_choix(cr, o);
	else if (A.state == ST_DELAI)
		dessiner_delai(cr, o);
	else
		dessiner_enreg(cr, o);
	cairo_destroy(cr);
	cairo_surface_flush(b->cs);
	wl_surface_set_buffer_scale(o->surface, o->scale);
	if (A.state == ST_ENREG && o == A.rec_out) { /* seule la barre reçoit les clics */
		struct wl_region *rg = wl_compositor_create_region(A.compositor);
		wl_region_add(rg, (int)(A.rec_bar.x - o->r.x), (int)(A.rec_bar.y - o->r.y), (int)A.rec_bar.w,
			      (int)A.rec_bar.h);
		wl_surface_set_input_region(o->surface, rg);
		wl_region_destroy(rg);
	}
	wl_surface_attach(o->surface, b->wl, 0, 0);
	wl_surface_damage_buffer(o->surface, 0, 0, b->w, b->h);
	o->frame_cb = wl_surface_frame(o->surface);
	wl_callback_add_listener(o->frame_cb, &frame_listener, o);
	wl_surface_commit(o->surface);
	b->busy = true;
	o->dirty = false;
}

static void frame_done(void *d, struct wl_callback *cb, uint32_t t)
{
	(void)t;
	struct output *o = d;
	wl_callback_destroy(cb);
	o->frame_cb = NULL;
}
static const struct wl_callback_listener frame_listener = { .done = frame_done };

/* ------------------------------ surfaces ----------------------------- */

static void layer_configure(void *d, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h)
{
	struct output *o = d;
	zwlr_layer_surface_v1_ack_configure(l, serial);
	o->w = w;
	o->h = h;
	if (!o->known) /* sway n'a pas répondu : l'écran commence en 0,0 */
		o->r = (struct rectd){ 0, 0, w, h };
	o->configured = true;
	o->dirty = true;
}
static void layer_closed(void *d, struct zwlr_layer_surface_v1 *l)
{
	(void)d; (void)l;
	A.running = false;
}
static const struct zwlr_layer_surface_v1_listener layer_listener = { .configure = layer_configure, .closed = layer_closed };

/* une surface plein écran par écran ; clavier seulement pendant le choix ;
 * pendant l'enregistrement, seule la barre reçoit les clics */
static void surfaces_creer(void)
{
	for (int i = 0; i < A.nout; i++) {
		struct output *o = &A.out[i];
		if (o->surface)
			continue;
		if (A.state == ST_ENREG && o != A.rec_out)
			continue;
		o->surface = wl_compositor_create_surface(A.compositor);
		o->layer = zwlr_layer_shell_v1_get_layer_surface(A.layer_shell, o->surface, o->wl,
								 ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "plume-capture");
		zwlr_layer_surface_v1_add_listener(o->layer, &layer_listener, o);
		zwlr_layer_surface_v1_set_anchor(o->layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
							   ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
		zwlr_layer_surface_v1_set_exclusive_zone(o->layer, -1);
		zwlr_layer_surface_v1_set_keyboard_interactivity(o->layer, A.state == ST_CHOIX ? 1 : 0);
		if (A.state != ST_CHOIX) {
			/* clics traversants (la barre d'enregistrement fixe sa zone au dessin) */
			struct wl_region *rg = wl_compositor_create_region(A.compositor);
			wl_surface_set_input_region(o->surface, rg);
			wl_region_destroy(rg);
		}
		wl_surface_commit(o->surface);
		o->configured = false;
	}
}

static void surfaces_detruire(void)
{
	for (int i = 0; i < A.nout; i++) {
		struct output *o = &A.out[i];
		if (o->frame_cb) {
			wl_callback_destroy(o->frame_cb);
			o->frame_cb = NULL;
		}
		if (o->layer) zwlr_layer_surface_v1_destroy(o->layer);
		if (o->surface) wl_surface_destroy(o->surface);
		o->layer = NULL;
		o->surface = NULL;
		o->configured = false;
		for (int b = 0; b < 2; b++)
			buffer_free(&o->buffers[b]);
	}
	if (A.ptr_out && !A.ptr_out->surface)
		A.ptr_out = NULL;
	wl_display_roundtrip(A.display);
}

/* ------------------------------ actions ------------------------------ */

static struct output *ecran_de(double x, double y)
{
	for (int i = 0; i < A.nout; i++)
		if (in_rect(A.out[i].r, x, y))
			return &A.out[i];
	return A.bar_out ? A.bar_out : &A.out[0];
}

static void choisir_ecran_barre(void)
{
	A.bar_out = &A.out[0];
	for (int i = 0; i < A.nout; i++)
		if (A.out[i].focused)
			A.bar_out = &A.out[i];
}

static void demarrer_enreg(struct rectd z, bool ecran)
{
	struct output *o = ecran_de(z.x + z.w / 2, z.y + z.h / 2);
	/* wf-recorder filme un seul écran : la zone est ramenée dans celui-ci, en tailles paires */
	double x0 = fmax(z.x, o->r.x), y0 = fmax(z.y, o->r.y);
	double x1 = fmin(z.x + z.w, o->r.x + o->r.w), y1 = fmin(z.y + z.h, o->r.y + o->r.h);
	z = (struct rectd){ round(x0), round(y0), floor((x1 - x0) / 2) * 2, floor((y1 - y0) / 2) * 2 };
	if (z.w < 16 || z.h < 16)
		return;
	char dir[1024], ts[32];
	dossier("VIDEOS", "Vidéos", "Enregistrements d'écran", dir, sizeof dir);
	horodatage(ts, sizeof ts);
	snprintf(A.rec_file, sizeof A.rec_file, "%s/Enregistrement d'écran %s.mp4", dir, ts);
	const char *rt = getenv("XDG_RUNTIME_DIR");
	snprintf(A.rec_log, sizeof A.rec_log, "%s/plume-capture-wf.log", rt && *rt ? rt : "/tmp");

	surfaces_detruire(); /* l'écran figé disparaît avant de filmer */
	char geo[96], fic[1100];
	snprintf(geo, sizeof geo, "%d,%d %dx%d", (int)z.x, (int)z.y, (int)z.w, (int)z.h);
	snprintf(fic, sizeof fic, "%s", A.rec_file);
	char *argv[16];
	int n = 0;
	argv[n++] = "wf-recorder";
	if (ecran) {
		argv[n++] = "-o";
		argv[n++] = o->name;
	} else {
		argv[n++] = "-g";
		argv[n++] = geo;
	}
	if (A.son == 1)
		argv[n++] = "--audio=@DEFAULT_MONITOR@";
	else if (A.son == 2)
		argv[n++] = "--audio";
	argv[n++] = "-F";
	argv[n++] = "scale=trunc(iw/2)*2:trunc(ih/2)*2";
	argv[n++] = "-y";
	argv[n++] = "-f";
	argv[n++] = fic;
	argv[n] = NULL;
	pid_t p = fork();
	if (p == 0) {
		for (int s = 1; s < NSIG; s++)
			signal(s, SIG_DFL);
		int fd = open(A.rec_log, O_WRONLY | O_CREAT | O_TRUNC, 0600);
		if (fd >= 0) {
			dup2(fd, 1);
			dup2(fd, 2);
			close(fd);
		}
		int nul = open("/dev/null", O_RDONLY);
		if (nul >= 0)
			dup2(nul, 0);
		execvp(argv[0], argv);
		fprintf(stderr, "wf-recorder introuvable : sudo xbps-install wf-recorder\n");
		_exit(127);
	}
	if (p < 0)
		return;
	A.rec_pid = p;
	A.rec_t0 = now_s();
	A.rec_out = o;
	A.rec_r = ecran ? o->r : z;
	A.rec_ecran = ecran;
	A.state = ST_ENREG;
	surfaces_creer();
}

static void fin_enreg(bool garder)
{
	if (A.rec_pid > 0) {
		kill(A.rec_pid, SIGINT);
		int st = 0;
		for (int i = 0; i < 100 && waitpid(A.rec_pid, &st, WNOHANG) == 0; i++)
			usleep(50000);
		if (waitpid(A.rec_pid, &st, WNOHANG) == 0) {
			kill(A.rec_pid, SIGKILL);
			waitpid(A.rec_pid, &st, 0);
		}
		A.rec_pid = 0;
	}
	struct stat sb;
	if (!garder) {
		unlink(A.rec_file);
	} else if (stat(A.rec_file, &sb) == 0 && sb.st_size > 0) {
		int el = (int)(now_s() - A.rec_t0);
		char corps[300];
		snprintf(corps, sizeof corps, "%d min %02d s — enregistré dans Vidéos/Enregistrements d'écran", el / 60, el % 60);
		notifier("Enregistrement d'écran", corps, A.rec_file, "mpv");
	} else {
		notifier("Enregistrement impossible", "wf-recorder n'a rien enregistré (voir "
			 "$XDG_RUNTIME_DIR/plume-capture-wf.log).", NULL, NULL);
	}
	A.running = false;
}

/* le choix est fait : photo tout de suite, ou début du film */
static void valider(struct rectd z, bool libre, bool ecran)
{
	if (z.w < 3 || z.h < 3)
		return;
	if (A.mode == M_VIDEO) {
		demarrer_enreg(z, ecran);
		return;
	}
	surfaces_detruire();
	if (A.mode == M_TEXTE) {
		wl_display_roundtrip(A.display); /* la lecture prend une seconde : l'écran est rendu tout de suite */
		lire_texte(z, libre);
	} else {
		enregistrer_photo(z, libre);
	}
	A.running = false;
}

static void lancer_delai(void)
{
	surfaces_detruire();
	A.state = ST_DELAI;
	A.delai_fin = now_s() + DELAIS[A.delai];
	surfaces_creer();
}

static void fin_delai(void)
{
	surfaces_detruire();
	usleep(150000); /* le compte à rebours a bien disparu de l'écran */
	A.delai = 0;
	lire_fenetres();
	if (!figer()) {
		A.running = false;
		return;
	}
	A.state = ST_CHOIX;
	surfaces_creer();
}

static void clic_barre(int b)
{
	switch (b) {
	case B_PHOTO: A.mode = M_PHOTO; break;
	case B_VIDEO:
		A.mode = M_VIDEO;
		if (A.shape == S_LIBRE)
			A.shape = S_RECT;
		break;
	case B_TEXTE: A.mode = M_TEXTE; break;
	case B_RECT: case B_FENETRE: case B_ECRAN: case B_LIBRE:
		if (b == B_LIBRE && A.mode == M_VIDEO)
			break;
		A.shape = b - B_RECT;
		/* Plein écran en photo ou en texte : comme Windows, tous les écrans tout de suite */
		if (A.shape == S_ECRAN && A.mode != M_VIDEO && A.nout > 0) {
			double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
			for (int i = 0; i < A.nout; i++) {
				x0 = fmin(x0, A.out[i].r.x);
				y0 = fmin(y0, A.out[i].r.y);
				x1 = fmax(x1, A.out[i].r.x + A.out[i].r.w);
				y1 = fmax(y1, A.out[i].r.y + A.out[i].r.h);
			}
			valider((struct rectd){ x0, y0, x1 - x0, y1 - y0 }, false, false);
		}
		break;
	case B_OPTION:
		if (A.mode == M_VIDEO) {
			A.son = (A.son + 1) % 3;
		} else {
			A.delai = (A.delai + 1) % 4;
			A.delai_clic = now_s(); /* départ 1,5 s après le dernier clic */
		}
		break;
	default: A.running = false; break;
	}
	redraw_all();
}

/* ------------------------------ souris ------------------------------- */

static void set_cursor(const char *name)
{
	if (!A.pointer || !A.cursor_theme || (A.cursor_name && !strcmp(A.cursor_name, name)))
		return;
	struct wl_cursor *c = wl_cursor_theme_get_cursor(A.cursor_theme, name);
	if (!c)
		c = wl_cursor_theme_get_cursor(A.cursor_theme, "left_ptr");
	if (!c || !c->image_count)
		return;
	struct wl_cursor_image *img = c->images[0];
	wl_surface_attach(A.cursor_surface, wl_cursor_image_get_buffer(img), 0, 0);
	wl_surface_damage(A.cursor_surface, 0, 0, img->width, img->height);
	wl_surface_commit(A.cursor_surface);
	wl_pointer_set_cursor(A.pointer, A.ptr_serial, A.cursor_surface, img->hotspot_x, img->hotspot_y);
	A.cursor_name = name;
}

static int btn_at(double x, double y)
{
	if (!A.bar_out || A.state != ST_CHOIX)
		return -1;
	for (int b = 0; b < NB; b++)
		if (in_rect(A.btn[b], x, y))
			return b;
	return -1;
}

static void survol(void)
{
	if (A.state == ST_ENREG) {
		int h = -1;
		for (int b = 0; b < NR; b++)
			if (in_rect(A.rbtn[b], A.gx, A.gy))
				h = b;
		if (h != A.hover_rbtn) {
			A.hover_rbtn = h;
			redraw_all();
		}
		set_cursor("left_ptr");
		return;
	}
	if (A.state != ST_CHOIX)
		return;
	int hb = btn_at(A.gx, A.gy);
	if (hb != A.hover_btn) {
		A.hover_btn = hb;
		redraw_all();
	}
	set_cursor(hb >= 0 ? "left_ptr" : A.shape == S_FENETRE || A.shape == S_ECRAN ? "pointer" : "crosshair");
	if (A.shape == S_FENETRE) {
		int w = -1;
		for (int i = 0; i < A.nwin; i++)
			if (in_rect(A.win[i], A.gx, A.gy))
				w = i; /* la dernière trouvée est au-dessus */
		if (w != A.hover_win) {
			A.hover_win = w;
			redraw_all();
		}
	}
	if (A.dragging || A.shape == S_ECRAN)
		redraw_all();
}

static void p_enter(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *sf, wl_fixed_t x, wl_fixed_t y)
{
	(void)d; (void)p;
	A.ptr_serial = serial;
	A.cursor_name = NULL;
	for (int i = 0; i < A.nout; i++)
		if (A.out[i].surface == sf)
			A.ptr_out = &A.out[i];
	if (A.ptr_out) {
		A.gx = A.ptr_out->r.x + wl_fixed_to_double(x);
		A.gy = A.ptr_out->r.y + wl_fixed_to_double(y);
	}
	survol();
}
static void p_leave(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *sf)
{
	(void)d; (void)p; (void)s; (void)sf;
}
static void p_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y)
{
	(void)d; (void)p; (void)t;
	if (!A.ptr_out)
		return;
	A.gx = A.ptr_out->r.x + wl_fixed_to_double(x);
	A.gy = A.ptr_out->r.y + wl_fixed_to_double(y);
	if (A.dragging && A.shape == S_LIBRE && A.npts < MAX_PTS) {
		A.pts[A.npts].x = A.gx;
		A.pts[A.npts].y = A.gy;
		A.npts++;
	}
	survol();
}
static void p_button(void *d, struct wl_pointer *p, uint32_t serial, uint32_t t, uint32_t button, uint32_t state)
{
	(void)d; (void)p; (void)serial; (void)t;
	bool down = state == WL_POINTER_BUTTON_STATE_PRESSED;
	if (A.state == ST_ENREG) {
		if (down && button == BTN_LEFT) {
			if (in_rect(A.rbtn[R_ARRETER], A.gx, A.gy))
				fin_enreg(true);
			else if (in_rect(A.rbtn[R_ANNULER], A.gx, A.gy))
				fin_enreg(false);
		}
		return;
	}
	if (A.state != ST_CHOIX)
		return;
	if (button == BTN_RIGHT && down) { /* clic droit : annuler */
		A.running = false;
		return;
	}
	if (button != BTN_LEFT)
		return;
	if (down) {
		int b = btn_at(A.gx, A.gy);
		if (b >= 0) {
			clic_barre(b);
			return;
		}
		if (A.shape == S_FENETRE) {
			if (A.hover_win >= 0)
				valider(A.win[A.hover_win], false, false);
		} else if (A.shape == S_ECRAN) {
			struct output *o = ecran_de(A.gx, A.gy);
			valider(o->r, false, true);
		} else {
			A.dragging = true;
			A.sx = A.gx;
			A.sy = A.gy;
			A.npts = 0;
			if (A.shape == S_LIBRE) {
				A.pts[0].x = A.gx;
				A.pts[0].y = A.gy;
				A.npts = 1;
			}
		}
	} else if (A.dragging) {
		A.dragging = false;
		if (A.shape == S_RECT) {
			valider(sel_rect(), false, false);
		} else if (A.npts > 2) {
			double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
			for (int i = 0; i < A.npts; i++) {
				x0 = fmin(x0, A.pts[i].x);
				y0 = fmin(y0, A.pts[i].y);
				x1 = fmax(x1, A.pts[i].x);
				y1 = fmax(y1, A.pts[i].y);
			}
			valider((struct rectd){ x0, y0, x1 - x0, y1 - y0 }, true, false);
		}
		A.npts = 0;
		redraw_all();
	}
}
static void p_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v)
{
	(void)d; (void)p; (void)t; (void)a; (void)v;
}
static const struct wl_pointer_listener pointer_listener = {
	.enter = p_enter, .leave = p_leave, .motion = p_motion, .button = p_button, .axis = p_axis,
};

/* ------------------------------ clavier ------------------------------ */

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
	if (A.xkb_state) xkb_state_unref(A.xkb_state);
	if (A.keymap) xkb_keymap_unref(A.keymap);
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
static void kb_key(void *dd, struct wl_keyboard *k, uint32_t serial, uint32_t time, uint32_t key, uint32_t state)
{
	(void)dd; (void)k; (void)serial; (void)time;
	if (!A.xkb_state || state != WL_KEYBOARD_KEY_STATE_PRESSED || A.state != ST_CHOIX)
		return;
	xkb_keysym_t s = xkb_state_key_get_one_sym(A.xkb_state, key + 8);
	switch (s) {
	case XKB_KEY_Escape: A.running = false; break;
	/* Entrée : tout l'écran sous la souris */
	case XKB_KEY_Return: case XKB_KEY_KP_Enter: {
		struct output *o = ecran_de(A.gx, A.gy);
		valider(o->r, false, true);
		break;
	}
	case XKB_KEY_Tab: clic_barre(A.mode == M_PHOTO ? B_VIDEO : A.mode == M_VIDEO ? B_TEXTE : B_PHOTO); break;
	/* lettres : P photo, V vidéo, T texte, R rectangle, F fenêtre, E écran, L forme libre, D délai / son */
	case XKB_KEY_p: case XKB_KEY_P: clic_barre(B_PHOTO); break;
	case XKB_KEY_v: case XKB_KEY_V: clic_barre(B_VIDEO); break;
	case XKB_KEY_t: case XKB_KEY_T: clic_barre(B_TEXTE); break;
	case XKB_KEY_r: case XKB_KEY_R: clic_barre(B_RECT); break;
	case XKB_KEY_f: case XKB_KEY_F: clic_barre(B_FENETRE); break;
	case XKB_KEY_e: case XKB_KEY_E: clic_barre(B_ECRAN); break;
	case XKB_KEY_l: case XKB_KEY_L: clic_barre(B_LIBRE); break;
	case XKB_KEY_d: case XKB_KEY_D: clic_barre(B_OPTION); break;
	default: break;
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
	/* souris ou clavier débranché puis rebranché : on reprend un objet neuf */
	bool ptr = caps & WL_SEAT_CAPABILITY_POINTER, kb = caps & WL_SEAT_CAPABILITY_KEYBOARD;
	if (ptr && !A.pointer) {
		A.pointer = wl_seat_get_pointer(s);
		wl_pointer_add_listener(A.pointer, &pointer_listener, NULL);
	} else if (!ptr && A.pointer) {
		wl_pointer_release(A.pointer);
		A.pointer = NULL;
		A.cursor_name = NULL;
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

/* ------------------------------ écrans ------------------------------- */

static void o_geometry(void *d, struct wl_output *w, int32_t x, int32_t y, int32_t pw, int32_t ph, int32_t sp,
		       const char *mk, const char *md, int32_t tr)
{
	(void)d; (void)w; (void)x; (void)y; (void)pw; (void)ph; (void)sp; (void)mk; (void)md; (void)tr;
}
static void o_mode(void *d, struct wl_output *w, uint32_t f, int32_t wd, int32_t ht, int32_t r)
{
	(void)d; (void)w; (void)f; (void)wd; (void)ht; (void)r;
}
static void o_done(void *d, struct wl_output *w) { (void)d; (void)w; }
static void o_scale(void *d, struct wl_output *w, int32_t f)
{
	(void)w;
	((struct output *)d)->scale = f > 0 ? f : 1;
}
static void o_name(void *d, struct wl_output *w, const char *n)
{
	(void)w;
	snprintf(((struct output *)d)->name, sizeof ((struct output *)d)->name, "%s", n);
}
static void o_desc(void *d, struct wl_output *w, const char *s) { (void)d; (void)w; (void)s; }
static const struct wl_output_listener output_listener = {
	.geometry = o_geometry, .mode = o_mode, .done = o_done, .scale = o_scale, .name = o_name, .description = o_desc,
};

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
	} else if (!strcmp(iface, zwlr_layer_shell_v1_interface.name))
		A.layer_shell = wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, minv(ver, 4));
	else if (!strcmp(iface, wl_output_interface.name) && A.nout < MAX_OUT) {
		struct output *o = &A.out[A.nout++];
		memset(o, 0, sizeof *o);
		o->gname = name;
		o->scale = 1;
		o->wl = wl_registry_bind(r, name, &wl_output_interface, minv(ver, 4));
		wl_output_add_listener(o->wl, &output_listener, o);
	}
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t n) { (void)d; (void)r; (void)n; }
static const struct wl_registry_listener reg_listener = { .global = reg_global, .global_remove = reg_remove };

/* ------------------------------ instance ----------------------------- */

static void on_term(int s)
{
	(void)s;
	A.running = false;
}
static void on_usr1(int s)
{
	(void)s;
	got_usr1 = 1;
}

/* déjà ouvert ? on lui demande de s'arrêter (enregistrement gardé, ou choix annulé) */
static bool deja_ouvert(void)
{
	const char *rt = getenv("XDG_RUNTIME_DIR");
	snprintf(pid_path, sizeof pid_path, "%s/plume-capture.pid", rt && *rt ? rt : "/tmp");
	FILE *f = fopen(pid_path, "r");
	if (f) {
		int pid = 0;
		bool ok = fscanf(f, "%d", &pid) == 1 && pid > 1 && pid != getpid();
		fclose(f);
		if (ok) {
			char p[64], comm[32] = "";
			snprintf(p, sizeof p, "/proc/%d/comm", pid);
			FILE *c = fopen(p, "r");
			if (c) {
				if (fgets(comm, sizeof comm, c))
					comm[strcspn(comm, "\n")] = '\0';
				fclose(c);
			}
			if (!strcmp(comm, "plume-capture") && kill(pid, SIGUSR1) == 0)
				return true;
		}
	}
	f = fopen(pid_path, "w");
	if (f) {
		fprintf(f, "%d\n", getpid());
		fclose(f);
	}
	return false;
}

static void usage(const char *a0)
{
	printf("Usage : %s [option]\n"
	       "  Outil Capture d'écran de Plume (comme sous Windows 11).\n\n"
	       "  (rien)       barre de capture : Photo/Vidéo/Texte, Rectangle, Fenêtre, Plein écran, Forme libre\n"
	       "  --video      la barre, en mode Vidéo (Win+Maj+R)\n"
	       "  --texte      la barre, en mode Texte (Win+Maj+T) : copie le texte d'une zone de l'écran\n"
	       "  --ecran      tout l'écran tout de suite (Win+Impr)\n"
	       "  --fenetre    la fenêtre active tout de suite (Alt+Impr)\n"
	       "  --arreter    arrête l'enregistrement en cours\n\n"
	       "  Photos : presse-papiers + Images/Captures d'écran\n"
	       "  Vidéos : Vidéos/Enregistrements d'écran (wf-recorder)\n"
	       "  Relancer plume-capture pendant un enregistrement l'arrête.\n", a0);
}

int main(int argc, char **argv)
{
	const char *opt = argc > 1 ? argv[1] : "";
	if (!strcmp(opt, "-h") || !strcmp(opt, "--help")) {
		usage(argv[0]);
		return 0;
	}
	setlocale(LC_ALL, "");
	signal(SIGPIPE, SIG_IGN);
	signal(SIGTERM, on_term);
	signal(SIGINT, on_term);
	signal(SIGUSR1, on_usr1);
	signal(SIGCHLD, SIG_DFL);
	if (deja_ouvert() || !strcmp(opt, "--arreter"))
		return 0;

	A.display = wl_display_connect(NULL);
	if (!A.display) {
		fprintf(stderr, "plume-capture : pas de connexion Wayland\n");
		unlink(pid_path);
		return 1;
	}
	A.xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	struct wl_registry *reg = wl_display_get_registry(A.display);
	wl_registry_add_listener(reg, &reg_listener, NULL);
	wl_display_roundtrip(A.display);
	wl_display_roundtrip(A.display); /* noms et échelles des écrans */
	if (!A.compositor || !A.shm || !A.layer_shell || A.nout == 0) {
		fprintf(stderr, "plume-capture : le compositeur ne gère pas wlr-layer-shell\n");
		unlink(pid_path);
		return 1;
	}
	lire_ecrans();
	choisir_ecran_barre();

	/* captures directes, sans barre */
	if (!strcmp(opt, "--ecran") || !strcmp(opt, "--fenetre")) {
		struct rectd z = { 0 };
		bool ok = figer();
		if (ok && !strcmp(opt, "--fenetre"))
			ok = fenetre_active(&z);
		else if (ok)
			z = (struct rectd){ A.fx0, A.fy0, cairo_image_surface_get_width(A.frozen) / A.S,
					    cairo_image_surface_get_height(A.frozen) / A.S };
		if (ok)
			enregistrer_photo(z, false);
		else
			notifier("Capture impossible", "grim n'a pas pu prendre l'écran.", NULL, NULL);
		unlink(pid_path);
		return ok ? 0 : 1;
	}

	A.pts = malloc(sizeof *A.pts * MAX_PTS);
	A.mode = !strcmp(opt, "--video") ? M_VIDEO : !strcmp(opt, "--texte") ? M_TEXTE : M_PHOTO;
	A.shape = S_RECT;
	lire_fenetres();
	if (!figer()) {
		notifier("Capture impossible", "grim n'a pas pu prendre l'écran.", NULL, NULL);
		unlink(pid_path);
		return 1;
	}
	const char *xs = getenv("XCURSOR_SIZE");
	A.cursor_theme = wl_cursor_theme_load(getenv("XCURSOR_THEME"), xs && atoi(xs) > 0 ? atoi(xs) : 24, A.shm);
	A.cursor_surface = wl_compositor_create_surface(A.compositor);
	A.state = ST_CHOIX;
	surfaces_creer();

	int tick = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	struct itimerspec its = { { 0, 200000000 }, { 0, 200000000 } };
	timerfd_settime(tick, 0, &its, NULL);
	A.running = true;
	int last_sec = -1;
	while (A.running) {
		for (int i = 0; i < A.nout; i++)
			if (A.out[i].dirty && A.out[i].surface)
				render(&A.out[i]);
		while (wl_display_prepare_read(A.display) != 0)
			wl_display_dispatch_pending(A.display);
		wl_display_flush(A.display);
		struct pollfd fds[2] = { { .fd = wl_display_get_fd(A.display), .events = POLLIN },
					 { .fd = tick, .events = POLLIN } };
		if (poll(fds, 2, -1) < 0) {
			wl_display_cancel_read(A.display);
			if (errno != EINTR)
				break;
		} else if (fds[0].revents & POLLIN) {
			if (wl_display_read_events(A.display) < 0)
				break;
		} else {
			wl_display_cancel_read(A.display);
		}
		if (fds[0].revents & (POLLERR | POLLHUP))
			break;
		if (wl_display_dispatch_pending(A.display) < 0)
			break;
		if (got_usr1) { /* Impr écran à nouveau */
			got_usr1 = 0;
			if (A.state == ST_ENREG)
				fin_enreg(true);
			else
				A.running = false;
		}
		if (fds[1].revents & POLLIN) {
			uint64_t e;
			if (read(tick, &e, sizeof e) < 0) { /* rien */ }
			if (A.state == ST_CHOIX && A.mode != M_VIDEO && A.delai && now_s() - A.delai_clic > 1.5) {
				lancer_delai();
			} else if (A.state == ST_DELAI) {
				if (now_s() >= A.delai_fin)
					fin_delai();
				else
					redraw_all();
			} else if (A.state == ST_ENREG) {
				int st;
				if (A.rec_pid > 0 && waitpid(A.rec_pid, &st, WNOHANG) == A.rec_pid) {
					A.rec_pid = 0; /* wf-recorder s'est arrêté tout seul (erreur) */
					fin_enreg(true);
				}
				int sec = (int)((now_s() - A.rec_t0) * 2);
				if (sec != last_sec) {
					last_sec = sec;
					redraw_all();
				}
			}
		}
	}
	if (A.rec_pid > 0)
		fin_enreg(true);
	unlink(pid_path);
	return 0;
}
