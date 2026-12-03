/* plume-term — mode HUD : panneaux SYSTÈME, CLAUDE, RÉSEAU, FICHIERS, CLAVIER autour du terminal. */
#include "term.h"
#include "theme.h"

#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <glib.h>
#include <limits.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

struct hud H;
static bool static_dirty; /* couche fixe à refaire (disposition du clavier changée) */
static void cl_update(double dt);

#define C_BG      0x02060b
#define C_TEXT    0xcdeefc
#define C_MUTED   0x5f8ea5
#define C_OK      0x4fe0a4
#define C_ERR     0xff5470
#define C_WARN    0xe6c86e
#define C_PURP    0xb48cff
#define C_BRIGHT  0xe9f9ff
#define FONT      "JetBrains Mono, DejaVu Sans Mono, WenQuanYi Zen Hei"

static const char *JOURS[] = { "DIMANCHE", "LUNDI", "MARDI", "MERCREDI", "JEUDI", "VENDREDI", "SAMEDI" };
static const char *MOIS[] = { "JANV", "FÉVR", "MARS", "AVR", "MAI", "JUIN", "JUIL", "AOÛT", "SEPT", "OCT", "NOV", "DÉC" };

/* ------------------------------ outils ------------------------------- */

static double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

static void rgba(cairo_t *cr, uint32_t c, double a)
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

static void glow_stroke(cairo_t *cr, uint32_t col, double lw, double k)
{
	static const double wd[] = { 8, 4.5, 2 };
	for (int i = 0; i < 3; i++) {
		rgba(cr, col, 0.07 * k * (i + 1));
		cairo_set_line_width(cr, lw + wd[i]);
		cairo_stroke_preserve(cr);
	}
	rgba(cr, col, 1);
	cairo_set_line_width(cr, lw);
	cairo_stroke(cr);
}

static double txt(cairo_t *cr, double px, int weight, double ls, uint32_t col, double a,
		  double x, double cy, int align, double maxw, const char *s)
{
	PangoLayout *l = pango_cairo_create_layout(cr);
	PangoFontDescription *fd = pango_font_description_from_string(FONT);
	pango_font_description_set_absolute_size(fd, px * PANGO_SCALE);
	pango_font_description_set_weight(fd, weight);
	pango_layout_set_font_description(l, fd);
	pango_font_description_free(fd);
	if (ls) {
		PangoAttrList *al = pango_attr_list_new();
		pango_attr_list_insert(al, pango_attr_letter_spacing_new((int)(ls * px * PANGO_SCALE)));
		pango_layout_set_attributes(l, al);
		pango_attr_list_unref(al);
	}
	pango_layout_set_text(l, s, -1);
	if (maxw > 0) {
		pango_layout_set_width(l, (int)(maxw * PANGO_SCALE));
		pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
	}
	int w, h;
	pango_layout_get_pixel_size(l, &w, &h);
	double tx = align == 0 ? x : align == 1 ? x - w / 2.0 : x - w;
	cairo_move_to(cr, tx, cy - h / 2.0);
	rgba(cr, col, a);
	pango_cairo_show_layout(cr, l);
	g_object_unref(l);
	return w;
}

static void panel(cairo_t *cr, struct rect r)
{
	rrect(cr, r.x, r.y, r.w, r.h, 14);
	cairo_pattern_t *g = cairo_pattern_create_linear(0, r.y, 0, r.y + r.h);
	cairo_pattern_add_color_stop_rgba(g, 0, 8 / 255.0, 20 / 255.0, 30 / 255.0, 0.55);
	cairo_pattern_add_color_stop_rgba(g, 1, 3 / 255.0, 8 / 255.0, 14 / 255.0, 1);
	cairo_set_source(cr, g);
	cairo_fill_preserve(cr);
	cairo_pattern_destroy(g);
	glow_stroke(cr, C_LINE, 1.5, 1);
	const double L = 30, rad = 9;
	double bx = r.x + 4, by = r.y + 4;
	cairo_move_to(cr, bx, by + L);
	cairo_line_to(cr, bx, by + rad);
	cairo_arc(cr, bx + rad, by + rad, rad, M_PI, 1.5 * M_PI);
	cairo_line_to(cr, bx + L, by);
	glow_stroke(cr, C_CORNER, 2, 0.8);
	double ex = r.x + r.w - 4, ey = r.y + r.h - 4;
	cairo_move_to(cr, ex, ey - L);
	cairo_line_to(cr, ex, ey - rad);
	cairo_arc(cr, ex - rad, ey - rad, rad, 0, 0.5 * M_PI);
	cairo_line_to(cr, ex - L, ey);
	glow_stroke(cr, C_CORNER, 2, 0.8);
}

/* titre « NOM ─────── droite » ; renvoie la hauteur consommée */
static double title(cairo_t *cr, double x, double y, double w, double vh, const char *t, const char *right)
{
	double px = clampd(1.25 * vh, 10, 15);
	double tw = txt(cr, px, PANGO_WEIGHT_SEMIBOLD, 0.3, C_LINE, 1, x, y + px * 0.6, 0, 0, t);
	double rw = right ? txt(cr, px * 0.9, PANGO_WEIGHT_NORMAL, 0.1, C_MUTED, 1, x + w, y + px * 0.6, 2,
				w - tw - 2 * px, right) : 0;
	double lx = x + tw + 0.6 * px, lx2 = x + w - (rw ? rw + 0.6 * px : 0);
	if (lx2 > lx) {
		cairo_pattern_t *g = cairo_pattern_create_linear(lx, 0, lx2, 0);
		cairo_pattern_add_color_stop_rgba(g, 0, DIM_RGB, 1);
		cairo_pattern_add_color_stop_rgba(g, 1, DIM_RGB, right ? 0.6 : 0);
		cairo_set_source(cr, g);
		cairo_rectangle(cr, lx, y + px * 0.6, lx2 - lx, 1);
		cairo_fill(cr);
		cairo_pattern_destroy(g);
	}
	return px * 1.2 + 1.2 * vh;
}

static void human(double bytes, char *out, size_t cap)
{
	const char *u[] = { "o", "Ko", "Mo", "Go", "To" };
	int i = 0;
	while (bytes >= 1024 && i < 4) {
		bytes /= 1024;
		i++;
	}
	snprintf(out, cap, i ? "%.1f %s" : "%.0f %s", bytes, u[i]);
}

static void graph(cairo_t *cr, struct rect r, const double *v, int n, double max, uint32_t col, bool fill)
{
	if (max <= 0)
		max = 1;
	cairo_save(cr);
	cairo_rectangle(cr, r.x, r.y, r.w, r.h);
	cairo_clip(cr);
	rgba(cr, C_LINEDIM, 0.35);
	cairo_set_line_width(cr, 1);
	for (int i = 1; i < 4; i++) {
		double gy = floor(r.y + r.h * i / 4) + 0.5;
		cairo_move_to(cr, r.x, gy);
		cairo_line_to(cr, r.x + r.w, gy);
	}
	cairo_stroke(cr);
	cairo_new_path(cr);
	for (int i = 0; i < n; i++) {
		double x = r.x + r.w * i / (n - 1), y = r.y + r.h - r.h * clampd(v[i] / max, 0, 1);
		if (i == 0) cairo_move_to(cr, x, y);
		else cairo_line_to(cr, x, y);
	}
	if (fill) {
		cairo_path_t *line = cairo_copy_path(cr);
		cairo_line_to(cr, r.x + r.w, r.y + r.h);
		cairo_line_to(cr, r.x, r.y + r.h);
		cairo_close_path(cr);
		cairo_pattern_t *g = cairo_pattern_create_linear(0, r.y, 0, r.y + r.h);
		cairo_pattern_add_color_stop_rgba(g, 0, ((col >> 16) & 255) / 255.0, ((col >> 8) & 255) / 255.0, (col & 255) / 255.0, 0.35);
		cairo_pattern_add_color_stop_rgba(g, 1, ((col >> 16) & 255) / 255.0, ((col >> 8) & 255) / 255.0, (col & 255) / 255.0, 0.02);
		cairo_set_source(cr, g);
		cairo_fill(cr);
		cairo_pattern_destroy(g);
		cairo_append_path(cr, line);
		cairo_path_destroy(line);
	}
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	glow_stroke(cr, col, 1.5, 0.7);
	cairo_restore(cr);
	rgba(cr, C_LINEDIM, 1);
	cairo_set_line_width(cr, 1);
	cairo_rectangle(cr, r.x + 0.5, r.y + 0.5, r.w - 1, r.h - 1);
	cairo_stroke(cr);
}

static void bar(cairo_t *cr, double x, double y, double w, double h, double frac, uint32_t col)
{
	rrect(cr, x, y, w, h, h / 2);
	rgba(cr, C_LINEDIM, 1);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	double fw = (w - 2) * clampd(frac, 0, 1);
	if (fw > 1) {
		rrect(cr, x + 1, y + 1, fw, h - 2, (h - 2) / 2);
		cairo_pattern_t *g = cairo_pattern_create_linear(x, 0, x + w, 0);
		cairo_pattern_add_color_stop_rgb(g, 0, DIM_RGB);
		cairo_pattern_add_color_stop_rgb(g, 1, ((col >> 16) & 255) / 255.0, ((col >> 8) & 255) / 255.0, (col & 255) / 255.0);
		cairo_set_source(cr, g);
		cairo_fill(cr);
		cairo_pattern_destroy(g);
	}
}

/* ligne « ÉTIQUETTE ........ valeur » ; renvoie la hauteur */
static double kv(cairo_t *cr, double x, double y, double w, double fs, const char *k, const char *v, uint32_t vc)
{
	double kw = txt(cr, fs * 0.85, PANGO_WEIGHT_SEMIBOLD, 0.2, C_LINEDIM, 1, x, y + fs / 2, 0, 0, k);
	txt(cr, fs * 0.9, PANGO_WEIGHT_NORMAL, 0, vc, 1, x + w, y + fs / 2, 2, w - kw - fs, v);
	return fs * 1.55;
}

/* ----------------------------- disposition --------------------------- */

struct layout {
	struct rect head, left, right, claude, term, files, kbd;
	double vh, m;
};

static struct layout lay(int W, int H_)
{
	struct layout L;
	double vh = H_ / 100.0, m = round(1.1 * vh);
	L.vh = vh;
	L.m = m;
	L.head = (struct rect){ m * 1.5, 0, W - 3 * m, round(5.5 * vh) };
	double top = L.head.h + m * 0.6;
	double sw = round(clampd(W * 0.2, 220, 440));
	L.left = (struct rect){ m, top, sw, H_ - top - m };
	L.right = (struct rect){ W - m - sw, top, sw, H_ - top - m };
	/* CLAUDE en haut à droite, RÉSEAU et STOCKAGE en dessous */
	double clh = round(fmin(L.right.h * 0.44, sw * 1.2));
	L.claude = (struct rect){ L.right.x, top, sw, clh };
	L.right.y += clh + m;
	L.right.h -= clh + m;
	double cx = m + sw + m, cw = W - 2 * sw - 4 * m;
	double bh = round(H_ * 0.29);
	L.term = (struct rect){ cx, top, cw, H_ - top - m - bh - m };
	double fw = round(cw * 0.55);
	L.files = (struct rect){ cx, H_ - m - bh, fw, bh };
	L.kbd = (struct rect){ cx + fw + m, H_ - m - bh, cw - fw - m, bh };
	return L;
}

struct rect hud_term_area(int W, int H_)
{
	/* le cadre du terminal (render.c) est dessiné 6 px à l'intérieur */
	struct rect r = lay(W, H_).term;
	return (struct rect){ r.x - 6, r.y - 6, r.w + 12, r.h + 12 };
}

/* ------------------------------ fichiers ----------------------------- */

#define EXT_IMG "png jpg jpeg gif webp bmp svg heic heif avif jxl tif tiff ico"
#define EXT_VID "mp4 mkv webm avi mov m4v mpg mpeg flv wmv"
#define EXT_AUD "mp3 flac ogg opus wav m4a aac wma"
#define EXT_PDF "pdf epub djvu cbz"
#define EXT_ARC "zip tar gz tgz xz zst bz2 7z rar apk iso"
#define EXT_TXT "txt md c h cpp hpp sh py js ts json conf ini cfg log csv html css xml yml yaml toml rs go java lua rb php sql"

static const char *ext_of(const char *name)
{
	const char *d = strrchr(name, '.');
	return d && d != name ? d + 1 : "";
}

static bool ext_in(const char *ext, const char *list)
{
	char buf[256], e[40];
	snprintf(buf, sizeof buf, " %s ", list);
	snprintf(e, sizeof e, " %s ", ext);
	for (char *p = e; *p; p++)
		*p = tolower((unsigned char)*p);
	return *ext && strstr(buf, e) != NULL;
}

static const char *glyph_of(const struct fentry *e, uint32_t *color)
{
	const char *x = ext_of(e->name);
	if (e->dir) { *color = C_LINE; return "▸"; }
	if (ext_in(x, EXT_IMG)) { *color = C_OK; return "▣"; }
	if (ext_in(x, EXT_VID)) { *color = C_PURP; return "▶"; }
	if (ext_in(x, EXT_AUD)) { *color = C_PURP; return "♪"; }
	if (ext_in(x, EXT_PDF)) { *color = C_ERR; return "◧"; }
	if (ext_in(x, EXT_ARC)) { *color = C_WARN; return "▤"; }
	if (ext_in(x, EXT_TXT)) { *color = C_TEXT; return "≡"; }
	if (e->exec) { *color = C_OK; return "⚙"; }
	*color = C_MUTED;
	return "·";
}

static int cmp_fe(const void *a, const void *b)
{
	const struct fentry *x = a, *y = b;
	if (x->dir != y->dir)
		return x->dir ? -1 : 1;
	return strcasecmp(x->name, y->name);
}

static void files_status(const char *fmt, const char *arg)
{
	snprintf(H.status, sizeof H.status, fmt, arg);
	H.status_t = now_s();
	H.cache_dirty = true;
}

static bool query_is_path(void)
{
	return H.query[0] == '/' || H.query[0] == '~';
}

/* recherche : sous-chaîne sans tenir compte des majuscules */
static bool matches(const char *name, const char *q)
{
	size_t n = strlen(name), m = strlen(q);
	if (!m)
		return true;
	for (size_t i = 0; i + m <= n; i++)
		if (!strncasecmp(name + i, q, m))
			return true;
	return false;
}

static void refilter(void)
{
	H.nview = 0;
	bool pathq = query_is_path();
	for (int i = 0; i < H.nent; i++) {
		struct fentry *e = &H.ent[i];
		if (e->hidden && !H.show_hidden && H.query[0] != '.')
			continue;
		if (!pathq && !matches(e->name, H.query))
			continue;
		H.view[H.nview++] = i;
	}
	if (H.sel >= H.nview)
		H.sel = H.nview ? H.nview - 1 : 0;
	if (H.sel < 0)
		H.sel = 0;
	H.snap = true;
	H.cache_dirty = true;
}

static void load_dir(const char *path)
{
	for (int i = 0; i < H.nent; i++)
		free(H.ent[i].name);
	H.nent = 0;
	snprintf(H.cwd, sizeof H.cwd, "%s", path);
	DIR *d = opendir(path);
	if (d) {
		struct dirent *de;
		while ((de = readdir(d)) && H.nent < 4096) {
			if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
				continue;
			if (H.nent == H.cap) {
				int nc = H.cap ? H.cap * 2 : 128;
				struct fentry *ne = realloc(H.ent, sizeof *ne * nc);
				int *nv = realloc(H.view, sizeof *nv * nc);
				if (nv)
					H.view = nv;
				if (!ne || !nv) {
					if (ne)
						H.ent = ne;
					break;
				}
				H.ent = ne;
				H.cap = nc;
			}
			char p[PATH_MAX];
			snprintf(p, sizeof p, "%s/%s", strcmp(path, "/") ? path : "", de->d_name);
			struct stat st;
			if (stat(p, &st) != 0 && lstat(p, &st) != 0)
				continue;
			struct fentry *e = &H.ent[H.nent++];
			e->name = strdup(de->d_name);
			e->dir = S_ISDIR(st.st_mode);
			e->exec = !e->dir && (st.st_mode & S_IXUSR);
			e->hidden = de->d_name[0] == '.';
			e->size = st.st_size;
			e->mtime = st.st_mtime;
		}
		closedir(d);
		qsort(H.ent, H.nent, sizeof H.ent[0], cmp_fe);
	}
	refilter();
}

/* aller dans un dossier (explorateur seulement, le terminal ne bouge pas) */
static bool files_chdir(const char *path)
{
	char real[PATH_MAX];
	struct stat st;
	if (!realpath(path, real)) {
		files_status("Introuvable : %s", path);
		return false;
	}
	if (stat(real, &st) != 0 || !S_ISDIR(st.st_mode)) {
		files_status("Pas un dossier : %s", path);
		return false;
	}
	if (access(real, R_OK | X_OK) != 0) {
		files_status("Accès refusé : %s", real);
		return false;
	}
	H.query[0] = '\0';
	H.sel = 0;
	H.scroll = 0;
	load_dir(real);
	return true;
}

static void files_go_up(void)
{
	if (!strcmp(H.cwd, "/"))
		return;
	char parent[4096], from[256];
	snprintf(parent, sizeof parent, "%s", H.cwd);
	char *sl = strrchr(parent, '/');
	snprintf(from, sizeof from, "%s", sl ? sl + 1 : "");
	if (sl == parent)
		sl[1] = '\0';
	else if (sl)
		*sl = '\0';
	if (files_chdir(parent))
		for (int i = 0; i < H.nview; i++)
			if (!strcmp(H.ent[H.view[i]].name, from))
				H.sel = i; /* on resélectionne le dossier d'où l'on vient */
}

/* « ~/Documents », « /etc » tapés dans la recherche */
static bool files_try_path(const char *q)
{
	char path[PATH_MAX];
	if (q[0] == '~') {
		const char *home = getenv("HOME");
		snprintf(path, sizeof path, "%s%s", home ? home : "", q + 1);
	} else if (q[0] == '/') {
		snprintf(path, sizeof path, "%s", q);
	} else {
		return false;
	}
	files_chdir(path);
	return true;
}

/* dossier du programme au premier plan dans l'onglet actif */
static bool active_cwd(char *out, size_t cap)
{
	struct tab *t = tab_active();
	if (!t)
		return false;
	pid_t pg = tcgetpgrp(t->fd);
	char p[64];
	snprintf(p, sizeof p, "/proc/%d/cwd", (int)(pg > 0 ? pg : t->pid));
	ssize_t n = readlink(p, out, cap - 1);
	if (n <= 0)
		return false;
	out[n] = '\0';
	return true;
}

/* quand le terminal change de dossier, l'explorateur le suit */
static void files_follow(void)
{
	char cwd[4096];
	if (active_cwd(cwd, sizeof cwd) && strcmp(cwd, H.term_cwd)) {
		snprintf(H.term_cwd, sizeof H.term_cwd, "%s", cwd);
		if (strcmp(cwd, H.cwd))
			files_chdir(cwd);
	}
}

/* le shell attend-il une commande ? (aucun programme au premier plan) */
static bool shell_idle(struct tab *t)
{
	return t && tcgetpgrp(t->fd) == t->pid;
}

/* « cd ici » : le terminal va dans le dossier de l'explorateur */
static void type_cd(const char *path)
{
	struct tab *t = tab_active();
	if (!shell_idle(t)) {
		files_status("%s", "Un programme tourne dans le terminal : quitte-le d'abord");
		return;
	}
	/* Ctrl+U efface la ligne en cours, puis cd -- 'chemin' */
	char cmd[PATH_MAX * 4 + 32];
	size_t n = 0;
	n += snprintf(cmd + n, sizeof cmd - n, "\x15" "cd -- '");
	for (const char *p = path; *p && n < sizeof cmd - 8; p++) {
		if (*p == '\'')
			n += snprintf(cmd + n, sizeof cmd - n, "'\\''");
		else
			cmd[n++] = *p;
	}
	n += snprintf(cmd + n, sizeof cmd - n, "'\r");
	tab_write(t, cmd, n);
	t->view = 0;
	snprintf(H.term_cwd, sizeof H.term_cwd, "%s", path);
	hud_focus_files(false);
}

static bool have(const char *prog)
{
	const char *path = getenv("PATH");
	if (!path)
		path = "/usr/local/bin:/usr/bin:/bin";
	char buf[PATH_MAX];
	const char *p = path;
	while (*p) {
		size_t n = strcspn(p, ":");
		snprintf(buf, sizeof buf, "%.*s/%s", (int)n, p, prog);
		if (access(buf, X_OK) == 0)
			return true;
		p += n + (p[n] == ':');
	}
	return false;
}

static bool looks_text(const char *path, off_t size)
{
	if (size > 4 * 1024 * 1024)
		return false;
	FILE *fp = fopen(path, "rb");
	if (!fp)
		return false;
	unsigned char buf[4096];
	size_t n = fread(buf, 1, sizeof buf, fp);
	fclose(fp);
	return memchr(buf, 0, n) == NULL;
}

static void open_entry(struct fentry *e)
{
	char path[PATH_MAX];
	snprintf(path, sizeof path, "%s/%s", strcmp(H.cwd, "/") ? H.cwd : "", e->name);
	if (e->dir) {
		files_chdir(path);
		return;
	}
	const char *x = ext_of(e->name);
	if (ext_in(x, EXT_PDF)) {
		char *argv[] = { "zathura", path, NULL };
		spawn_argv(argv);
	} else if (ext_in(x, EXT_IMG)) {
		char *argv[] = { "imv", path, NULL };
		spawn_argv(argv);
	} else if (ext_in(x, EXT_VID) || ext_in(x, EXT_AUD)) {
		char *argv[] = { "mpv", "--player-operation-mode=pseudo-gui", path, NULL };
		spawn_argv(argv);
	} else if (ext_in(x, EXT_TXT) || looks_text(path, e->size)) {
		/* texte : ouvert dans un nouvel onglet */
		char *argv[] = { have("micro") ? "micro" : "vi", path, NULL };
		if (!open_tab_cmd(argv, H.cwd))
			files_status("%s", "Plus de place pour un onglet");
		else
			hud_focus_files(false);
		return;
	} else {
		files_status("Pas d'application pour « %s »", e->name);
		return;
	}
	files_status("Ouverture de « %s »", e->name);
}

static void activate(int vi)
{
	if (vi >= 0 && vi < H.nview)
		open_entry(&H.ent[H.view[vi]]);
}

static void move_sel(int d)
{
	H.sel += d;
	if (H.sel >= H.nview) H.sel = H.nview - 1;
	if (H.sel < 0) H.sel = 0;
	H.snap = true;
	H.cache_dirty = true;
}

static void add_place(const char *glyph, const char *label, const char *path)
{
	struct stat st;
	if (H.nplaces >= MAX_PLACES || stat(path, &st) != 0 || !S_ISDIR(st.st_mode))
		return;
	struct place *p = &H.places[H.nplaces++];
	snprintf(p->glyph, sizeof p->glyph, "%s", glyph);
	snprintf(p->label, sizeof p->label, "%s", label);
	snprintf(p->path, sizeof p->path, "%s", path);
}

static void places_init(void)
{
	const char *home = getenv("HOME");
	if (!home)
		home = "/";
	add_place("⌂", "Perso", home);
	static const char *dirs[][2] = {
		{ "▭", "Bureau" }, { "▤", "Documents" }, { "↓", "Téléchargements" },
		{ "▣", "Images" }, { "♪", "Musique" }, { "▶", "Vidéos" },
	};
	char p[1024];
	for (size_t i = 0; i < sizeof dirs / sizeof dirs[0]; i++) {
		snprintf(p, sizeof p, "%s/%s", home, dirs[i][1]);
		add_place(dirs[i][0], dirs[i][1], p);
	}
	add_place("/", "Racine", "/");
}

void hud_focus_files(bool on)
{
	if (H.focus == on)
		return;
	H.focus = on;
	H.cache_dirty = true;
	A.dirty = true;
}

/* touches quand l'explorateur a le clavier */
void hud_key(xkb_keysym_t sym, const char *text, bool ctrl)
{
	H.cache_dirty = true;
	A.dirty = true;
	if (ctrl) {
		if (sym == XKB_KEY_h || sym == XKB_KEY_H) {
			H.show_hidden = !H.show_hidden;
			refilter();
		} else if (sym == XKB_KEY_u || sym == XKB_KEY_U) {
			H.query[0] = '\0';
			refilter();
		}
		return;
	}
	switch (sym) {
	case XKB_KEY_Escape:
		if (H.query[0]) {
			H.query[0] = '\0';
			H.sel = 0;
			refilter();
		} else {
			hud_focus_files(false); /* retour au terminal */
		}
		return;
	case XKB_KEY_Up: case XKB_KEY_KP_Up: move_sel(-1); return;
	case XKB_KEY_Down: case XKB_KEY_KP_Down: move_sel(1); return;
	case XKB_KEY_Prior: move_sel(-8); return;
	case XKB_KEY_Next: move_sel(8); return;
	case XKB_KEY_Home: move_sel(-100000); return;
	case XKB_KEY_End: move_sel(100000); return;
	case XKB_KEY_Return: case XKB_KEY_KP_Enter:
		if (H.query[0] && query_is_path())
			files_try_path(H.query);
		else
			activate(H.sel);
		return;
	case XKB_KEY_Right: case XKB_KEY_Tab:
		if (H.nview > 0 && H.ent[H.view[H.sel]].dir)
			activate(H.sel);
		return;
	case XKB_KEY_Left:
		if (!H.query[0])
			files_go_up();
		return;
	case XKB_KEY_BackSpace:
		if (H.query[0]) {
			size_t n = strlen(H.query);
			while (n > 0 && ((unsigned char)H.query[--n] & 0xC0) == 0x80)
				;
			H.query[n] = '\0';
			H.sel = 0;
			refilter();
		} else {
			files_go_up();
		}
		return;
	default:
		break;
	}
	if (text && (unsigned char)text[0] >= 0x20 && text[0] != 0x7f) {
		size_t n = strlen(H.query), m = strlen(text);
		if (n + m < sizeof H.query) {
			memcpy(H.query + n, text, m + 1);
			H.sel = 0;
			refilter();
		}
	}
}

/* ------------------------------ clavier ------------------------------ */

struct kdef {
	uint32_t code;
	double w;
	const char *fixed;
};

#define KROWS 5
static const struct kdef KR0[] = {
	{ KEY_GRAVE, 1, NULL }, { KEY_1, 1, NULL }, { KEY_2, 1, NULL }, { KEY_3, 1, NULL }, { KEY_4, 1, NULL },
	{ KEY_5, 1, NULL }, { KEY_6, 1, NULL }, { KEY_7, 1, NULL }, { KEY_8, 1, NULL }, { KEY_9, 1, NULL },
	{ KEY_0, 1, NULL }, { KEY_MINUS, 1, NULL }, { KEY_EQUAL, 1, NULL }, { KEY_BACKSPACE, 2, "⌫" },
};
static const struct kdef KR1[] = {
	{ KEY_TAB, 1.5, "⇥" }, { KEY_Q, 1, NULL }, { KEY_W, 1, NULL }, { KEY_E, 1, NULL }, { KEY_R, 1, NULL },
	{ KEY_T, 1, NULL }, { KEY_Y, 1, NULL }, { KEY_U, 1, NULL }, { KEY_I, 1, NULL }, { KEY_O, 1, NULL },
	{ KEY_P, 1, NULL }, { KEY_LEFTBRACE, 1, NULL }, { KEY_RIGHTBRACE, 1, NULL }, { KEY_ENTER, 1.5, "⏎" },
};
static const struct kdef KR2[] = {
	{ KEY_CAPSLOCK, 1.75, "VERR" }, { KEY_A, 1, NULL }, { KEY_S, 1, NULL }, { KEY_D, 1, NULL },
	{ KEY_F, 1, NULL }, { KEY_G, 1, NULL }, { KEY_H, 1, NULL }, { KEY_J, 1, NULL }, { KEY_K, 1, NULL },
	{ KEY_L, 1, NULL }, { KEY_SEMICOLON, 1, NULL }, { KEY_APOSTROPHE, 1, NULL }, { KEY_BACKSLASH, 1, NULL },
	{ KEY_ENTER, 1.25, "" },
};
static const struct kdef KR3[] = {
	{ KEY_LEFTSHIFT, 1.25, "⇧" }, { KEY_102ND, 1, NULL }, { KEY_Z, 1, NULL }, { KEY_X, 1, NULL },
	{ KEY_C, 1, NULL }, { KEY_V, 1, NULL }, { KEY_B, 1, NULL }, { KEY_N, 1, NULL }, { KEY_M, 1, NULL },
	{ KEY_COMMA, 1, NULL }, { KEY_DOT, 1, NULL }, { KEY_SLASH, 1, NULL }, { KEY_RIGHTSHIFT, 2.75, "⇧ MAJ" },
};
static const struct kdef KR4[] = {
	{ KEY_LEFTCTRL, 1.5, "CTRL" }, { KEY_ESC, 1.25, "ÉCH" }, { KEY_LEFTALT, 1.25, "ALT" },
	{ KEY_SPACE, 5.5, "ESPACE" }, { KEY_RIGHTALT, 1.5, "ALT GR" }, { KEY_LEFT, 1, "←" },
	{ KEY_UP, 1, "↑" }, { KEY_DOWN, 1, "↓" }, { KEY_RIGHT, 1, "→" },
};
static const struct { const struct kdef *k; int n; } KROWS_DEF[KROWS] = {
	{ KR0, sizeof KR0 / sizeof KR0[0] }, { KR1, sizeof KR1 / sizeof KR1[0] },
	{ KR2, sizeof KR2 / sizeof KR2[0] }, { KR3, sizeof KR3 / sizeof KR3[0] },
	{ KR4, sizeof KR4 / sizeof KR4[0] },
};

static void sym_label(xkb_keysym_t sym, char *out, size_t cap)
{
	out[0] = '\0';
	if (sym == XKB_KEY_NoSymbol)
		return;
	char buf[16];
	int n = xkb_keysym_to_utf8(xkb_keysym_to_upper(sym), buf, sizeof buf);
	if (n > 1 && (unsigned char)buf[0] >= 0x20) {
		snprintf(out, cap, "%s", buf);
		return;
	}
	switch (sym) {
	case XKB_KEY_dead_circumflex: snprintf(out, cap, "^"); break;
	case XKB_KEY_dead_diaeresis: snprintf(out, cap, "¨"); break;
	case XKB_KEY_dead_grave: snprintf(out, cap, "`"); break;
	case XKB_KEY_dead_acute: snprintf(out, cap, "´"); break;
	case XKB_KEY_dead_tilde: snprintf(out, cap, "~"); break;
	default: break;
	}
}

/* disposition à afficher : celle du compositeur si elle est complète
 * (un clavier virtuel peut n'en fournir qu'une partie), sinon fr,us */
static struct xkb_keymap *display_keymap(bool *fallback)
{
	struct xkb_keymap *km = A.keymap;
	if (km) {
		struct xkb_state *probe = xkb_state_new(km);
		if (xkb_state_key_get_one_sym(probe, KEY_A + 8) == XKB_KEY_NoSymbol)
			km = NULL;
		xkb_state_unref(probe);
	}
	*fallback = !km;
	if (!km) {
		static struct xkb_keymap *fb;
		if (!fb && A.xkb_ctx) {
			const char *layout = getenv("XKB_DEFAULT_LAYOUT");
			struct xkb_rule_names names = { .layout = layout && *layout ? layout : "fr,us" };
			fb = xkb_keymap_new_from_names(A.xkb_ctx, &names, 0);
		}
		km = fb;
	}
	return km;
}

static xkb_layout_index_t display_group(bool fallback)
{
	return A.xkb_state && !fallback ? xkb_state_serialize_layout(A.xkb_state, XKB_STATE_LAYOUT_EFFECTIVE) : 0;
}

static const char *friendly(const char *name)
{
	if (!name || !*name)
		return "";
	if (!strncmp(name, "French", 6))
		return "AZERTY";
	if (!strncmp(name, "English", 7))
		return "QWERTY";
	return name;
}

static void keyboard_build(void)
{
	bool fallback;
	struct xkb_keymap *km = display_keymap(&fallback);
	struct xkb_state *plain = NULL, *shift = NULL;
	if (km) {
		plain = xkb_state_new(km);
		shift = xkb_state_new(km);
		xkb_mod_index_t si = xkb_keymap_mod_get_index(km, XKB_MOD_NAME_SHIFT);
		xkb_layout_index_t g = display_group(fallback);
		xkb_state_update_mask(plain, 0, 0, 0, 0, 0, g);
		xkb_state_update_mask(shift, si != XKB_MOD_INVALID ? 1u << si : 0, 0, 0, 0, 0, g);
		snprintf(H.layout_name, sizeof H.layout_name, "%s", friendly(xkb_keymap_layout_get_name(km, g)));
	}
	H.nkeys = 0;
	for (int r = 0; r < KROWS; r++) {
		double x = 0;
		for (int i = 0; i < KROWS_DEF[r].n && H.nkeys < MAX_KEYS; i++) {
			const struct kdef *kd = &KROWS_DEF[r].k[i];
			struct key *k = &H.keys[H.nkeys++];
			double heat = k->heat;
			bool down = k->down;
			memset(k, 0, sizeof *k);
			k->heat = heat;
			k->down = down;
			k->code = kd->code;
			k->x = x;
			k->y = r;
			k->w = kd->w;
			if (kd->fixed) {
				k->special = true;
				snprintf(k->label, sizeof k->label, "%s", kd->fixed);
			} else if (plain) {
				sym_label(xkb_state_key_get_one_sym(plain, kd->code + 8), k->label, sizeof k->label);
				char sl[16];
				sym_label(xkb_state_key_get_one_sym(shift, kd->code + 8), sl, sizeof sl);
				if (strcmp(sl, k->label))
					snprintf(k->shift_label, sizeof k->shift_label, "%s", sl);
			}
			x += kd->w;
		}
	}
	if (plain) xkb_state_unref(plain);
	if (shift) xkb_state_unref(shift);
}

void hud_keymap_changed(void)
{
	keyboard_build();
	static_dirty = true; /* les inscriptions changent (AZERTY ⇄ QWERTY) */
}

void hud_key_light(uint32_t code, bool down)
{
	if (down)
		H.keystrokes++;
	/* tu écris à Claude : l'orbe t'écoute ; Entrée : il se met au travail */
	if (down && H.cl.tab >= 0 && H.cl.tab == A.active && term_focused()) {
		H.cl.in = fmin(1, H.cl.in + 0.45);
		if (code == KEY_ENTER || code == KEY_KPENTER) {
			H.cl.busy = true;
			H.cl.busy_t = H.cl.quiet_t = now_s();
			H.cl.in = 0;
		}
	}
	for (int i = 0; i < H.nkeys; i++)
		if (H.keys[i].code == code) {
			H.keys[i].down = down;
			if (down) {
				H.keys[i].heat = 1;
				if (H.keys[i].label[0])
					snprintf(H.last_key, sizeof H.last_key, "%s", H.keys[i].label);
			}
		}
}

void hud_decay(double dt)
{
	for (int i = 0; i < H.nkeys; i++) {
		struct key *k = &H.keys[i];
		if (k->down)
			k->heat = 1;
		else if (k->heat > 0)
			k->heat = fmax(0, k->heat - dt / 0.9);
	}
	cl_update(dt);
}

/* ------------------------------- claude ------------------------------ */
/* Orbe façon JARVIS qui suit Claude Code dans un onglet. Lancé avec plume-claude, Claude
 * Code appelle plume-claude-etat (ses hooks) qui écrit ce qu'il fait dans
 * $XDG_RUNTIME_DIR/plume-claude-<pid de plume-term>-<onglet> (« analyse », « outil »…) et
 * la dernière demande dans …/plume-claude-…​.demande. Lancé avec un simple « claude »,
 * l'état est déduit : frappe dans l'onglet, Entrée, puis ce que Claude affiche. */

static const double CL_LVL[] = { 0.10, 0.32, 0.50, 0.62, 0.78, 0.62, 0.72 };
static const double CL_SPIN[] = { 0.0, 0.18, 0.40, 1.50, 2.40, 0.90, 0.60 };

static void cl_path(char *out, size_t cap, int slot, const char *suffix)
{
	const char *rt = getenv("XDG_RUNTIME_DIR");
	snprintf(out, cap, "%s/plume-claude-%d-%d%s", rt && *rt ? rt : "/tmp", (int)getpid(), slot, suffix);
}

static bool read_small(const char *path, char *buf, size_t cap, size_t *len)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	ssize_t n = read(fd, buf, cap - 1);
	close(fd);
	if (n < 0)
		return false;
	buf[n] = '\0';
	if (len)
		*len = (size_t)n;
	return true;
}

/* le programme au premier plan est-il Claude Code ? (binaire « claude », ou node + cli.js) */
static bool is_claude(pid_t pid)
{
	char p[64], b[4096];
	size_t n;
	snprintf(p, sizeof p, "/proc/%d/comm", (int)pid);
	if (read_small(p, b, sizeof b, NULL)) {
		b[strcspn(b, "\n")] = '\0';
		if (!strcmp(b, "claude"))
			return true;
	}
	snprintf(p, sizeof p, "/proc/%d/cmdline", (int)pid);
	if (!read_small(p, b, sizeof b, &n))
		return false;
	size_t i = 0;
	for (int k = 0; k < 3 && i < n; k++) {
		const char *arg = b + i, *base = strrchr(arg, '/');
		base = base ? base + 1 : arg;
		if (!strcmp(base, "claude") || strstr(arg, "claude-code"))
			return true;
		i += strlen(arg) + 1;
	}
	return false;
}

static void cl_unlink(int slot)
{
	char p[512];
	cl_path(p, sizeof p, slot, "");
	unlink(p);
	cl_path(p, sizeof p, slot, ".demande");
	unlink(p);
}

/* quel onglet suivre : l'actif s'il fait tourner Claude, sinon celui d'avant, sinon le premier */
static void cl_detect(void)
{
	struct claude_hud *c = &H.cl;
	bool isc[MAX_TABS] = { 0 };
	int first = -1;
	for (int k = 0; k < MAX_TABS; k++) {
		struct tab *t = &A.tabs[k];
		if (!t->used || t->fd < 0)
			continue;
		pid_t pg = tcgetpgrp(t->fd);
		isc[k] = pg > 0 && is_claude(pg);
		if (isc[k] && first < 0)
			first = k;
	}
	int found = A.active >= 0 && A.active < MAX_TABS && isc[A.active] ? A.active
		    : c->tab >= 0 && isc[c->tab] ? c->tab : first;
	/* plume-claude vient d'ouvrir l'onglet : Claude démarre encore */
	if (found < 0 && c->tab >= 0 && A.tabs[c->tab].used && now_s() - c->since < 4)
		return;
	if (found == c->tab)
		return;
	if (c->tab >= 0 && !isc[c->tab])
		cl_unlink(c->tab);
	c->tab = found;
	c->hooks = false;
	c->etat[0] = c->outil[0] = c->detail[0] = c->demande[0] = '\0';
	c->ino_etat = c->ino_demande = 0;
	c->m_etat = c->m_demande = 0;
	c->busy = c->talking = false;
	c->ndemandes = c->noutils = 0;
	c->since = now_s();
	c->last_rx = found >= 0 ? A.tabs[found].rx : 0;
	A.dirty = true;
}

/* JSON → texte d'une ligne (\n, \", é…) */
static void json_unescape(char *s)
{
	char *w = s;
	for (char *r = s; *r; r++) {
		if (*r != '\\' || !r[1]) {
			*w++ = (*r == '\n' || *r == '\t' || *r == '\r') ? ' ' : *r;
			continue;
		}
		r++;
		if (*r == 'n' || *r == 't' || *r == 'r') {
			*w++ = ' ';
		} else if (*r == 'u') {
			unsigned v = 0;
			int i = 1;
			for (; i <= 4 && isxdigit((unsigned char)r[i]); i++)
				v = v * 16 + (isdigit((unsigned char)r[i]) ? r[i] - '0' : tolower((unsigned char)r[i]) - 'a' + 10);
			if (i == 5) {
				r += 4;
				if (v >= 0x20 && (v < 0xd800 || v > 0xdfff))
					w += g_unichar_to_utf8(v, w); /* ≤ 3 octets pour 6 lus */
				else
					*w++ = ' ';
			}
		} else {
			*w++ = *r;
		}
	}
	*w = '\0';
	/* espaces multiples → un seul */
	w = s;
	for (char *r = s; *r; r++)
		if (!(*r == ' ' && (w == s || w[-1] == ' ')))
			*w++ = *r;
	while (w > s && w[-1] == ' ')
		w--;
	*w = '\0';
}

/* pango refuse l'UTF-8 invalide : on coupe au premier octet fautif */
static void utf8_clean(char *s)
{
	const gchar *end;
	if (!g_utf8_validate(s, -1, &end))
		*(char *)end = '\0';
}

/* relit un fichier d'état s'il a été remplacé (plume-claude-etat écrit puis renomme) */
static bool read_if_new(const char *path, ino_t *ino, double *mt, char *buf, size_t cap)
{
	struct stat st;
	if (stat(path, &st) != 0)
		return false;
	double m = st.st_mtim.tv_sec + st.st_mtim.tv_nsec * 1e-9;
	if (st.st_ino == *ino && m == *mt)
		return false;
	*ino = st.st_ino;
	*mt = m;
	return read_small(path, buf, cap, NULL);
}

static void cl_poll(void)
{
	struct claude_hud *c = &H.cl;
	if (c->tab < 0)
		return;
	char p[512], b[2048];
	cl_path(p, sizeof p, c->tab, ".demande");
	if (read_if_new(p, &c->ino_demande, &c->m_demande, b, sizeof b)) {
		json_unescape(b);
		utf8_clean(b);
		snprintf(c->demande, sizeof c->demande, "%s", b);
		utf8_clean(c->demande);
		c->ndemandes++;
		c->demande_t = now_s();
		c->hooks = true;
	}
	cl_path(p, sizeof p, c->tab, "");
	if (read_if_new(p, &c->ino_etat, &c->m_etat, b, sizeof b)) {
		/* 3 lignes : état, outil, détail (commande, fichier…) */
		char *l[3] = { b, b + strlen(b), b + strlen(b) };
		for (int i = 1; i < 3; i++) {
			char *nl = strchr(l[i - 1], '\n');
			if (!nl)
				break;
			*nl = '\0';
			l[i] = nl + 1;
		}
		l[2][strcspn(l[2], "\n")] = '\0';
		snprintf(c->etat, sizeof c->etat, "%s", l[0]);
		snprintf(c->outil, sizeof c->outil, "%s", l[1]);
		json_unescape(l[2]);
		snprintf(c->detail, sizeof c->detail, "%s", l[2]);
		utf8_clean(c->outil);
		utf8_clean(c->detail);
		if (!strcmp(c->etat, "outil"))
			c->noutils++;
		c->hooks = true;
	}
}

/* à chaque tour de boucle : état, énergie, phases de l'animation */
static void cl_update(double dt_real)
{
	struct claude_hud *c = &H.cl;
	double tn = now_s(), dt = fmin(dt_real, 0.1);
	cl_poll();
	/* débit mesuré par fenêtres de 50 ms (la boucle se réveille à chaque bout de sortie) */
	static double win;
	win += dt_real;
	if (c->tab >= 0 && A.tabs[c->tab].used) {
		if (win >= 0.05) {
			unsigned long long rx = A.tabs[c->tab].rx;
			double inst = (double)(rx - c->last_rx) / win;
			c->last_rx = rx;
			c->rate += (inst - c->rate) * fmin(1, win / 0.4);
			win = 0;
		}
	} else {
		c->rate = 0;
	}
	/* 400 o/s → 0 ; 16 Ko/s → 1 : ce que Claude affiche fait danser les barres */
	double out_t = clampd((log10(c->rate + 1) - 2.6) / 1.6, 0, 1);
	c->out += (out_t - c->out) * fmin(1, dt / (out_t > c->out ? 0.08 : 0.5));
	c->in = fmax(0, c->in - dt / 1.1);
	if (c->out > 0.45)
		c->talking = true;
	else if (c->out < 0.25)
		c->talking = false;
	if (c->rate > 150)
		c->quiet_t = tn;
	if (c->busy && tn - c->busy_t > 1.5 && tn - c->quiet_t > 2.5)
		c->busy = false; /* sans hooks : plus rien ne s'affiche, Claude a fini */

	int st;
	if (c->tab < 0)
		st = CL_ABSENT;
	else if (c->hooks && !strcmp(c->etat, "attend"))
		st = CL_ATTEND;
	else if (c->hooks && !strcmp(c->etat, "outil"))
		st = CL_OUTIL;
	else if (c->hooks ? !strcmp(c->etat, "analyse") : c->busy)
		st = c->talking ? CL_REPONSE : CL_ANALYSE;
	else if (c->in > 0.02)
		st = CL_ECOUTE;
	else
		st = CL_PRET;
	if (st != c->state) {
		c->state = st;
		c->state_t = tn;
	}
	double target = CL_LVL[st] + (st == CL_ECOUTE ? 0.4 * c->in
				      : st == CL_ANALYSE || st == CL_REPONSE ? 0.35 * c->out : 0);
	c->level += (target - c->level) * fmin(1, dt / 0.35);
	c->spin += (CL_SPIN[st] - c->spin) * fmin(1, dt / 0.6);
	c->warn += ((st == CL_ATTEND) - c->warn) * fmin(1, dt / 0.3);
	c->a1 += c->spin * dt * 0.35;
	c->a2 -= c->spin * dt;
	c->a3 += c->spin * dt * 2.1;
	c->t += dt * (0.6 + c->level);
}

static bool avatar_plume_god(void);

static int cl_animating(void)
{
	struct claude_hud *c = &H.cl;
	if (c->state >= CL_ECOUTE || c->out > 0.01 || c->in > 0.01)
		return 1;
	if (fabs(c->level - CL_LVL[c->state]) > 0.01 || c->warn > 0.01)
		return 1; /* fondu vers le repos */
	if (avatar_plume_god() && A.focused)
		return 1; /* PLUME-GOD bat des ailes en continu : il faut une image fluide */
	if (c->state == CL_PRET && A.focused)
		return 2; /* respire lentement */
	return 0;
}

/* Ctrl+Maj+A, clic sur l'orbe : rejoint l'onglet de Claude, ou le lance (plume-claude) */
void hud_claude(void)
{
	cl_detect();
	if (H.cl.tab >= 0) {
		focus_tab(H.cl.tab);
	} else {
		char *argv[] = { have("plume-claude") ? "plume-claude" : "claude", NULL };
		if (!open_tab_cmd(argv, NULL)) {
			files_status("%s", "Plus de place pour un onglet");
			return;
		}
		H.cl.tab = A.active;
		H.cl.since = now_s();
		H.cl.last_rx = 0;
		H.cl.hooks = false;
		H.cl.ndemandes = H.cl.noutils = 0;
		H.cl.demande[0] = H.cl.etat[0] = '\0';
		H.cl.ino_etat = H.cl.ino_demande = 0;
	}
	if (A.hud)
		hud_focus_files(false);
	A.dirty = true;
}

int hud_animating(void)
{
	if (now_s() - H.intro_t < 1.1)
		return 1;
	for (int i = 0; i < H.nkeys; i++)
		if (H.keys[i].heat > 0)
			return 1;
	return cl_animating();
}

/* touche cliquée : envoyée au terminal (Maj et Ctrl « collants ») */
static void click_key(struct key *k)
{
	k->heat = 1;
	H.keystrokes++;
	VTermModifier mod = H.sticky_ctrl ? VTERM_MOD_CTRL : VTERM_MOD_NONE;
	switch (k->code) {
	case KEY_LEFTSHIFT:
	case KEY_RIGHTSHIFT: H.sticky_shift = !H.sticky_shift; H.cache_dirty = true; return;
	case KEY_LEFTCTRL: H.sticky_ctrl = !H.sticky_ctrl; H.cache_dirty = true; return;
	case KEY_LEFTALT: case KEY_RIGHTALT: case KEY_CAPSLOCK: return;
	case KEY_BACKSPACE: send_key_to_terminal(VTERM_KEY_BACKSPACE, mod); break;
	case KEY_ENTER: send_key_to_terminal(VTERM_KEY_ENTER, mod); break;
	case KEY_TAB: send_key_to_terminal(VTERM_KEY_TAB, mod); break;
	case KEY_ESC: send_key_to_terminal(VTERM_KEY_ESCAPE, mod); break;
	case KEY_LEFT: send_key_to_terminal(VTERM_KEY_LEFT, mod); break;
	case KEY_RIGHT: send_key_to_terminal(VTERM_KEY_RIGHT, mod); break;
	case KEY_UP: send_key_to_terminal(VTERM_KEY_UP, mod); break;
	case KEY_DOWN: send_key_to_terminal(VTERM_KEY_DOWN, mod); break;
	case KEY_SPACE: send_to_terminal(' ', mod); break;
	default: {
		bool fallback;
		struct xkb_keymap *km = display_keymap(&fallback);
		if (!km)
			break;
		struct xkb_state *st = xkb_state_new(km);
		xkb_mod_index_t si = xkb_keymap_mod_get_index(km, XKB_MOD_NAME_SHIFT);
		xkb_state_update_mask(st, H.sticky_shift && si != XKB_MOD_INVALID ? 1u << si : 0, 0, 0, 0, 0,
				      display_group(fallback));
		xkb_keysym_t sym = xkb_state_key_get_one_sym(st, k->code + 8);
		xkb_state_unref(st);
		uint32_t c = xkb_keysym_to_utf32(sym);
		if (c)
			send_to_terminal(c, mod);
		break;
	}
	}
	H.sticky_shift = false;
	H.sticky_ctrl = false;
	H.cache_dirty = true;
}

/* ------------------------------ panneaux ----------------------------- */

static void header(cairo_t *cr, struct rect r, double vh)
{
	double cy = r.y + r.h / 2;
	double x = r.x + 4;
	x += txt(cr, 2 * vh, PANGO_WEIGHT_NORMAL, 0, C_LINE, 1, x, cy, 0, 0, "◆") + 10;
	x += txt(cr, 1.7 * vh, PANGO_WEIGHT_BOLD, 0.35, C_BRIGHT, 1, x, cy, 0, 0, "PLUME") + 14;
	txt(cr, 1.3 * vh, PANGO_WEIGHT_NORMAL, 0.3, C_MUTED, 1, x, cy, 0, 0, "//  TERMINAL HUD");
	const char *user = getenv("USER");
	char host[64] = "", who[160];
	gethostname(host, sizeof host - 1);
	snprintf(who, sizeof who, "%s@%s", user ? user : "?", host);
	txt(cr, 1.3 * vh, PANGO_WEIGHT_NORMAL, 0.15, C_MUTED, 1, r.x + r.w / 2, cy, 1, 0, who);
	time_t now = time(NULL);
	struct tm tm;
	localtime_r(&now, &tm);
	char hm[16], day[48];
	snprintf(hm, sizeof hm, "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
	snprintf(day, sizeof day, "%s %d %s", JOURS[tm.tm_wday], tm.tm_mday, MOIS[tm.tm_mon]);
	double rx = r.x + r.w - 4;
	rx -= txt(cr, 2 * vh, PANGO_WEIGHT_BOLD, 0.05, C_BRIGHT, 1, rx, cy, 2, 0, hm) + 14;
	txt(cr, 1.2 * vh, PANGO_WEIGHT_NORMAL, 0.25, C_MUTED, 1, rx, cy, 2, 0, day);
	cairo_pattern_t *g = cairo_pattern_create_linear(r.x, 0, r.x + r.w, 0);
	cairo_pattern_add_color_stop_rgba(g, 0, ACC_RGB, 0.0);
	cairo_pattern_add_color_stop_rgba(g, 0.5, ACC_RGB, 0.6);
	cairo_pattern_add_color_stop_rgba(g, 1, ACC_RGB, 0.0);
	cairo_set_source(cr, g);
	cairo_rectangle(cr, r.x, r.y + r.h - 1, r.w, 1);
	cairo_fill(cr);
	cairo_pattern_destroy(g);
}

static void system_panel(cairo_t *cr, struct rect r, double vh)
{
	struct perf *p = &H.perf;
	struct sysinfo_plume *s = &H.sys;
	double pad = 1.5 * vh, x = r.x + pad, w = r.w - 2 * pad, y = r.y + pad;
	double bottom = r.y + r.h - pad;
	cairo_save(cr);
	rrect(cr, r.x, r.y, r.w, r.h, 14);
	cairo_clip(cr);
	double fs = clampd(1.25 * vh, 10, 15), big = 2.5 * vh;
	char buf[128];

	y += title(cr, x, y, w, vh, "SYSTÈME", NULL);
	y += kv(cr, x, y, w, fs, "OS", s->os[0] ? s->os : "Linux", C_TEXT);
	y += kv(cr, x, y, w, fs, "NOYAU", s->kernel, C_TEXT);
	long up = p->uptime;
	if (up >= 86400)
		snprintf(buf, sizeof buf, "%ldj %02ldh%02ld", up / 86400, (up % 86400) / 3600, (up % 3600) / 60);
	else
		snprintf(buf, sizeof buf, "%ldh%02ld", up / 3600, (up % 3600) / 60);
	y += kv(cr, x, y, w, fs, "EN MARCHE", buf, C_TEXT);
	if (s->battery >= 0) {
		snprintf(buf, sizeof buf, "%d%%%s", s->battery, s->charging ? " ⚡" : "");
		y += kv(cr, x, y, w, fs, "BATTERIE", buf, s->battery < 15 && !s->charging ? C_ERR : C_OK);
	}
	y += 0.8 * vh;

	/* CPU */
	y += title(cr, x, y, w, vh, "CPU", s->cpu_model[0] ? s->cpu_model : NULL);
	snprintf(buf, sizeof buf, "%d%%", p->cpu);
	if (p->temp >= 0) {
		char tb[32];
		snprintf(tb, sizeof tb, "%.0f°C · charge %.2f", p->temp, p->load1);
		txt(cr, fs * 0.85, PANGO_WEIGHT_NORMAL, 0.05, p->temp > 85 ? C_ERR : C_MUTED, 1, x, y + big / 2, 0, w * 0.6, tb);
	} else {
		char tb[32];
		snprintf(tb, sizeof tb, "charge %.2f", p->load1);
		txt(cr, fs * 0.85, PANGO_WEIGHT_NORMAL, 0.05, C_MUTED, 1, x, y + big / 2, 0, w * 0.6, tb);
	}
	txt(cr, big, PANGO_WEIGHT_BOLD, 0, p->cpu > 85 ? C_ERR : C_BRIGHT, 1, x + w, y + big / 2, 2, 0, buf);
	y += big + 0.4 * vh;
	double avail = bottom - y;
	double gh = fmax(30, avail * 0.15);
	graph(cr, (struct rect){ x, y, w, gh }, p->cpu_hist, HIST, 100, C_LINE, true);
	y += gh + 0.5 * vh;
	int nc = p->ncores > 32 ? 32 : p->ncores;
	if (nc > 0) {
		double cw = w / nc, ch = 2.2 * vh;
		for (int i = 0; i < nc; i++) {
			double v = p->core[i] / 100.0;
			rgba(cr, C_LINEDIM, 0.6);
			cairo_rectangle(cr, x + i * cw + 1, y, cw - 2, ch);
			cairo_fill(cr);
			rgba(cr, v > 0.85 ? C_ERR : C_LINE, 0.4 + 0.6 * v);
			cairo_rectangle(cr, x + i * cw + 1, y + ch * (1 - v), cw - 2, ch * v);
			cairo_fill(cr);
		}
		y += ch + 1.2 * vh;
	}

	/* mémoire */
	snprintf(buf, sizeof buf, "%.1f / %.1f Go", p->ram_used_gb, p->ram_total_gb);
	y += title(cr, x, y, w, vh, "MÉMOIRE", buf);
	gh = fmax(24, avail * 0.10);
	graph(cr, (struct rect){ x, y, w, gh }, p->ram_hist, HIST, 100, C_OK, true);
	y += gh + 0.7 * vh;
	if (p->swap_total_mb > 0) {
		snprintf(buf, sizeof buf, "%.0f / %.0f Mo", p->swap_used_mb, p->swap_total_mb);
		y += kv(cr, x, y, w, fs, "SWAP ZRAM", buf, C_TEXT) - fs * 0.3;
		bar(cr, x, y, w, 6, p->swap_used_mb / p->swap_total_mb, C_WARN);
		y += 6 + 1.2 * vh;
	}

	/* processus */
	snprintf(buf, sizeof buf, "%d au total", p->nprocs);
	y += title(cr, x, y, w, vh, "PROCESSUS", buf);
	double rh = fs * 1.5;
	for (int i = 0; i < p->ntop && y + rh <= bottom; i++, y += rh) {
		struct proc_top *t = &p->top[i];
		txt(cr, fs * 0.9, PANGO_WEIGHT_NORMAL, 0, i == 0 ? C_BRIGHT : C_TEXT, 1, x, y + rh / 2, 0, w * 0.5, t->name);
		snprintf(buf, sizeof buf, "%.1f%%", t->cpu);
		txt(cr, fs * 0.9, PANGO_WEIGHT_NORMAL, 0, t->cpu > 50 ? C_ERR : C_LINE, 1, x + w * 0.72, y + rh / 2, 2, 0, buf);
		snprintf(buf, sizeof buf, "%.0f Mo", t->mem_mb);
		txt(cr, fs * 0.9, PANGO_WEIGHT_NORMAL, 0, C_MUTED, 1, x + w, y + rh / 2, 2, 0, buf);
	}
	cairo_restore(cr);
}

static void network_panel(cairo_t *cr, struct rect r, double vh)
{
	struct perf *p = &H.perf;
	struct sysinfo_plume *s = &H.sys;
	double pad = 1.5 * vh, x = r.x + pad, w = r.w - 2 * pad, y = r.y + pad;
	double bottom = r.y + r.h - pad;
	cairo_save(cr);
	rrect(cr, r.x, r.y, r.w, r.h, 14);
	cairo_clip(cr);
	double fs = clampd(1.25 * vh, 10, 15);
	char buf[128];

	y += title(cr, x, y, w, vh, "RÉSEAU", s->online ? "● EN LIGNE" : "○ HORS LIGNE");
	/* pastille d'état */
	y += kv(cr, x, y, w, fs, "INTERFACE", s->iface[0] ? s->iface : "aucune", C_TEXT);
	y += kv(cr, x, y, w, fs, "ADRESSE IPV4", s->ipv4[0] ? s->ipv4 : "—", s->ipv4[0] ? C_BRIGHT : C_MUTED);
	y += kv(cr, x, y, w, fs, "PASSERELLE", s->gateway[0] ? s->gateway : "—", C_TEXT);
	if (s->wireless) {
		if (s->wifi_quality >= 0)
			snprintf(buf, sizeof buf, "%d%%", s->wifi_quality);
		else
			snprintf(buf, sizeof buf, "—");
		y += kv(cr, x, y, w, fs, "SIGNAL WIFI", buf, s->wifi_quality >= 0 && s->wifi_quality < 30 ? C_WARN : C_OK);
	}
	snprintf(buf, sizeof buf, "%d", s->tcp_established);
	y += kv(cr, x, y, w, fs, "CONNEXIONS TCP", buf, C_TEXT);
	y += 0.8 * vh;

	/* débit */
	char rx[24], tx[24];
	human(p->rx_rate, rx, sizeof rx);
	human(p->tx_rate, tx, sizeof tx);
	y += title(cr, x, y, w, vh, "DÉBIT", NULL);
	snprintf(buf, sizeof buf, "↓ %s/s", rx);
	txt(cr, fs, PANGO_WEIGHT_SEMIBOLD, 0, C_LINE, 1, x, y + fs / 2, 0, 0, buf);
	snprintf(buf, sizeof buf, "↑ %s/s", tx);
	txt(cr, fs, PANGO_WEIGHT_SEMIBOLD, 0, C_OK, 1, x + w, y + fs / 2, 2, 0, buf);
	y += fs + 0.6 * vh;
	double mx = 1024;
	for (int i = 0; i < HIST; i++) {
		if (p->rx_hist[i] > mx) mx = p->rx_hist[i];
		if (p->tx_hist[i] > mx) mx = p->tx_hist[i];
	}
	double gh = fmax(40, (bottom - y) * 0.28);
	graph(cr, (struct rect){ x, y, w, gh }, p->tx_hist, HIST, mx, C_OK, false);
	graph(cr, (struct rect){ x, y, w, gh }, p->rx_hist, HIST, mx, C_LINE, true);
	y += gh + 0.6 * vh;
	human((double)s->rx_total, rx, sizeof rx);
	human((double)s->tx_total, tx, sizeof tx);
	snprintf(buf, sizeof buf, "reçu %s · envoyé %s", rx, tx);
	txt(cr, fs * 0.85, PANGO_WEIGHT_NORMAL, 0.05, C_MUTED, 1, x, y + fs / 2, 0, w, buf);
	y += fs + 1.4 * vh;

	/* stockage */
	y += title(cr, x, y, w, vh, "STOCKAGE", NULL);
	for (int i = 0; i < s->nmounts && y + fs * 2.6 <= bottom; i++) {
		struct mount_use *m = &s->mounts[i];
		snprintf(buf, sizeof buf, "%.1f / %.0f Go", m->used_gb, m->total_gb);
		double frac = m->total_gb > 0 ? m->used_gb / m->total_gb : 0;
		y += kv(cr, x, y, w, fs, m->path, buf, frac > 0.9 ? C_ERR : C_TEXT) - fs * 0.3;
		bar(cr, x, y, w, 6, frac, frac > 0.9 ? C_ERR : C_LINE);
		y += 6 + 1.1 * vh;
	}
	y += 0.4 * vh;

	/* terminal */
	struct tab *t = tab_active();
	if (t && y + fs * 5 <= bottom) {
		y += title(cr, x, y, w, vh, "TERMINAL", NULL);
		snprintf(buf, sizeof buf, "%d / %d", tab_count(), MAX_TABS);
		y += kv(cr, x, y, w, fs, "ONGLETS", buf, C_TEXT);
		snprintf(buf, sizeof buf, "%d × %d", t->cols, t->rows);
		y += kv(cr, x, y, w, fs, "TAILLE", buf, C_TEXT);
		snprintf(buf, sizeof buf, "%d lignes", t->sb_count);
		if (y + fs * 1.5 <= bottom)
			y += kv(cr, x, y, w, fs, "HISTORIQUE", buf, C_TEXT);
	}
	cairo_restore(cr);
}

static bool hovering(struct rect r)
{
	return r.w > 0 && A.px >= r.x && A.px <= r.x + r.w && A.py >= r.y && A.py <= r.y + r.h;
}

static int utf8_len(const char *s)
{
	int n = 0;
	for (; *s; s++)
		n += ((unsigned char)*s & 0xC0) != 0x80;
	return n;
}

/* fil d'Ariane cliquable : « ~ › Documents › cours » ; les premiers
 * dossiers sont remplacés par « … » s'il n'y a pas la place */
static void crumbs(cairo_t *cr, double x, double cy, double maxw, double fs)
{
	H.ncrumbs = 0;
	const char *home = getenv("HOME");
	size_t hl = home ? strlen(home) : 0;
	bool in_home = hl && !strncmp(H.cwd, home, hl) && (H.cwd[hl] == '/' || H.cwd[hl] == '\0');
	const char *rest = in_home ? H.cwd + hl : H.cwd;
	char root_path[1024];
	snprintf(root_path, sizeof root_path, "%s", in_home ? home : "/");
	/* segments */
	char seg[MAX_CRUMBS][256], acc[MAX_CRUMBS][1024];
	int ns = 0;
	char cur[1024];
	snprintf(cur, sizeof cur, "%s", in_home ? home : "");
	for (const char *s = rest; *s && ns < MAX_CRUMBS - 1;) {
		while (*s == '/')
			s++;
		if (!*s)
			break;
		size_t n = strcspn(s, "/");
		snprintf(seg[ns], sizeof seg[0], "%.*s", (int)n, s);
		size_t cl = strlen(cur);
		snprintf(cur + cl, sizeof cur - cl, "/%s", seg[ns]);
		snprintf(acc[ns], sizeof acc[0], "%s", cur);
		ns++;
		s += n;
	}
	double cwch = fs * 0.62, sep = fs * 1.6;
	double need = cwch * 1.5;
	int first = ns;
	for (int i = ns - 1; i >= 0; i--) {
		double wseg = sep + cwch * utf8_len(seg[i]);
		if (need + wseg + (i > 0 ? sep + cwch : 0) > maxw && i < ns - 1)
			break;
		need += wseg;
		first = i;
	}
	double cx = x;
	double w = txt(cr, fs, PANGO_WEIGHT_SEMIBOLD, 0.03, C_LINE, 1, cx, cy, 0, 0, in_home ? "~" : "/");
	H.r_crumbs[H.ncrumbs] = (struct rect){ cx - 4, cy - fs, w + 8, fs * 2 };
	snprintf(H.crumb_path[H.ncrumbs++], sizeof H.crumb_path[0], "%s", root_path);
	cx += w;
	if (first > 0) {
		cx += txt(cr, fs, PANGO_WEIGHT_NORMAL, 0, C_LINEDIM, 1, cx + fs * 0.4, cy, 0, 0, "›") + fs * 0.8;
		cx += txt(cr, fs, PANGO_WEIGHT_NORMAL, 0, C_MUTED, 1, cx, cy, 0, 0, "…");
	}
	for (int i = first; i < ns && H.ncrumbs < MAX_CRUMBS; i++) {
		cx += txt(cr, fs, PANGO_WEIGHT_NORMAL, 0, C_LINEDIM, 1, cx + fs * 0.4, cy, 0, 0, "›") + fs * 0.8;
		bool last = i == ns - 1;
		double room = x + maxw - cx;
		if (room < fs * 2)
			break;
		struct rect rc = { cx - 4, cy - fs, 0, fs * 2 };
		bool hov = A.px >= rc.x && A.px <= cx + cwch * utf8_len(seg[i]) + 4 && A.py >= rc.y && A.py <= rc.y + rc.h;
		w = txt(cr, fs, last ? PANGO_WEIGHT_SEMIBOLD : PANGO_WEIGHT_NORMAL, 0.02,
			last ? C_BRIGHT : hov ? C_LINE : C_TEXT, 1, cx, cy, 0, room, seg[i]);
		rc.w = w + 8;
		H.r_crumbs[H.ncrumbs] = rc;
		snprintf(H.crumb_path[H.ncrumbs++], sizeof H.crumb_path[0], "%s", acc[i]);
		cx += w;
	}
}

/* petit bouton texte ; renvoie sa largeur */
static double button(cairo_t *cr, double x, double y, double h, double fs, const char *label, bool on,
		     struct rect *out)
{
	double w = fs * 0.62 * utf8_len(label) + fs * 1.4;
	struct rect r = { x - w, y, w, h };
	*out = r;
	bool hov = hovering(r);
	rrect(cr, r.x, r.y, r.w, r.h, 6);
	rgba(cr, C_LINE, on ? 0.18 : hov ? 0.08 : 0);
	cairo_fill_preserve(cr);
	rgba(cr, on || hov ? C_LINE : C_LINEDIM, 1);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	txt(cr, fs * 0.9, PANGO_WEIGHT_NORMAL, 0.03, on ? C_BRIGHT : hov ? C_TEXT : C_MUTED, 1, r.x + w / 2,
	    r.y + h / 2, 1, 0, label);
	return w;
}

static void files_panel(cairo_t *cr, struct rect r, double vh)
{
	double pad = 1.5 * vh, x = r.x + pad, w = r.w - 2 * pad, y = r.y + pad;
	double bottom = r.y + r.h - pad;
	cairo_save(cr);
	rrect(cr, r.x, r.y, r.w, r.h, 14);
	cairo_clip(cr);
	H.r_files = r;
	double fs = clampd(1.2 * vh, 10, 14);

	/* titre + fil d'Ariane */
	double tpx = clampd(1.25 * vh, 10, 15);
	double tw = txt(cr, tpx, PANGO_WEIGHT_SEMIBOLD, 0.3, H.focus ? C_BRIGHT : C_LINE, 1, x, y + tpx * 0.6, 0, 0, "FICHIERS");
	crumbs(cr, x + tw + tpx, y + tpx * 0.6, w - tw - tpx, fs);
	y += tpx * 1.2 + 0.9 * vh;

	/* recherche + boutons */
	double sh = round(fs * 2.2);
	double bx = x + w;
	bx -= button(cr, bx, y, sh, fs, "cd ici", false, &H.r_cdhere) + 4;
	bx -= button(cr, bx, y, sh, fs, H.show_hidden ? "● cachés" : "○ cachés", H.show_hidden, &H.r_hidden) + 6;
	struct rect sr = { x, y, bx - x, sh };
	H.r_search = sr;
	rrect(cr, sr.x, sr.y, sr.w, sr.h, 7);
	cairo_set_source_rgba(cr, 2 / 255.0, 10 / 255.0, 18 / 255.0, 0.9);
	cairo_fill_preserve(cr);
	glow_stroke(cr, H.focus ? C_LINE : C_LINEDIM, 1.1, H.focus ? 0.8 : 0.2);
	double qx = sr.x + fs * 0.7;
	qx += txt(cr, fs * 1.1, PANGO_WEIGHT_NORMAL, 0, C_LINE, 1, qx, sr.y + sh / 2, 0, 0, "⌕") + fs * 0.5;
	double qw = 0, qmax = sr.x + sr.w - qx - fs * 0.6;
	if (H.query[0])
		qw = txt(cr, fs, PANGO_WEIGHT_NORMAL, 0.02, C_BRIGHT, 1, qx, sr.y + sh / 2, 0, qmax, H.query);
	else
		txt(cr, fs * 0.9, PANGO_WEIGHT_NORMAL, 0.02, C_MUTED, 0.8, qx, sr.y + sh / 2, 0, qmax,
		    H.focus ? "filtrer, ou ~/chemin puis ⏎" : "clic ici pour chercher");
	if (H.focus) {
		rgba(cr, C_LINE, 0.9);
		cairo_rectangle(cr, qx + qw + 2, sr.y + sh * 0.25, 1.5, sh * 0.5);
		cairo_fill(cr);
	}
	y += sh + 0.8 * vh;

	/* pied */
	double footer = fs * 1.9;
	double list_bottom = bottom - footer;

	/* raccourcis (colonne de gauche) */
	double pw = round(fmin(w * 0.3, fs * 11)), px = x;
	double prh = fs * 1.75, py = y;
	for (int i = 0; i < H.nplaces; i++) {
		struct place *pl = &H.places[i];
		struct rect pr = { px, py, pw, prh };
		H.r_places[i] = (struct rect){ 0 };
		if (py + prh > list_bottom)
			continue;
		H.r_places[i] = pr;
		bool cur = !strcmp(H.cwd, pl->path), hov = hovering(pr);
		if (cur || hov) {
			rrect(cr, pr.x, pr.y + 1, pr.w, pr.h - 2, 5);
			rgba(cr, C_LINE, cur ? 0.16 : 0.07);
			cairo_fill(cr);
			if (cur) {
				rgba(cr, C_LINE, 1);
				cairo_rectangle(cr, pr.x, pr.y + 4, 2, pr.h - 8);
				cairo_fill(cr);
			}
		}
		txt(cr, fs, PANGO_WEIGHT_NORMAL, 0, cur ? C_BRIGHT : C_LINE, 1, px + fs * 0.9, py + prh / 2, 1, 0, pl->glyph);
		txt(cr, fs * 0.92, cur ? PANGO_WEIGHT_SEMIBOLD : PANGO_WEIGHT_NORMAL, 0.02, cur ? C_BRIGHT : C_TEXT, 1,
		    px + fs * 1.9, py + prh / 2, 0, pw - fs * 2.2, pl->label);
		py += prh;
	}
	rgba(cr, C_LINEDIM, 1);
	cairo_rectangle(cr, px + pw + pad * 0.4, y, 1, list_bottom - y);
	cairo_fill(cr);

	/* liste */
	double lx = px + pw + pad * 0.8, lw = x + w - lx;
	double rh = fs * 1.75;
	H.r_list = (struct rect){ lx, y, lw, list_bottom - y };
	int visible = (int)((list_bottom - y) / rh);
	if (visible < 1)
		visible = 1;
	if (H.snap) {
		if (H.sel < H.scroll)
			H.scroll = H.sel;
		if (H.sel >= H.scroll + visible)
			H.scroll = H.sel - visible + 1;
		H.snap = false;
	}
	if (H.scroll > H.nview - visible)
		H.scroll = H.nview - visible > 0 ? H.nview - visible : 0;
	if (H.scroll < 0)
		H.scroll = 0;
	bool show_date = lw > fs * 34;
	double c_size = show_date ? lx + lw - fs * 9.5 : lx + lw - 6;
	H.nfrows = 0;
	if (H.nview == 0)
		txt(cr, fs * 0.9, PANGO_WEIGHT_NORMAL, 0.03, C_MUTED, 1, lx + lw / 2, y + rh * 1.5, 1, lw - fs,
		    H.query[0] ? (query_is_path() ? "⏎ pour aller à ce chemin" : "Aucun résultat")
			       : access(H.cwd, R_OK) == 0 ? "Dossier vide" : "Accès refusé");
	for (int i = H.scroll; i < H.nview && i < H.scroll + visible && H.nfrows < MAX_FROWS; i++) {
		struct fentry *e = &H.ent[H.view[i]];
		double ry = y + (i - H.scroll) * rh;
		struct rect rc = { lx, ry, lw - 6, rh };
		H.r_frows[H.nfrows] = rc;
		H.frow_idx[H.nfrows++] = i;
		bool sel = i == H.sel, hov = hovering(rc);
		if (sel || hov) {
			rrect(cr, rc.x, rc.y + 1, rc.w, rc.h - 2, 5);
			rgba(cr, C_LINE, sel ? (H.focus ? 0.18 : 0.10) : 0.06);
			cairo_fill(cr);
			if (sel) {
				rgba(cr, C_LINE, H.focus ? 1 : 0.5);
				cairo_rectangle(cr, rc.x, rc.y + 4, 2, rc.h - 8);
				cairo_fill(cr);
			}
		}
		uint32_t gc;
		const char *g = glyph_of(e, &gc);
		txt(cr, fs, PANGO_WEIGHT_NORMAL, 0, gc, e->hidden ? 0.5 : 1, lx + fs * 0.9, ry + rh / 2, 1, 0, g);
		char name[300], sz[24] = "—";
		snprintf(name, sizeof name, "%s%s", e->name, e->dir ? "/" : "");
		if (!e->dir)
			human(e->size, sz, sizeof sz);
		double szw = fs * 0.55 * strlen(sz) + fs;
		txt(cr, fs * 0.95, e->dir ? PANGO_WEIGHT_SEMIBOLD : PANGO_WEIGHT_NORMAL, 0.02,
		    sel ? C_BRIGHT : e->dir ? C_LINE : C_TEXT, e->hidden ? 0.6 : 1, lx + fs * 1.9, ry + rh / 2, 0,
		    c_size - szw - lx - fs * 1.9, name);
		txt(cr, fs * 0.85, PANGO_WEIGHT_NORMAL, 0, C_MUTED, 1, c_size, ry + rh / 2, 2, 0, sz);
		if (show_date) {
			struct tm tm;
			localtime_r(&e->mtime, &tm);
			char dt[24];
			snprintf(dt, sizeof dt, "%02d/%02d/%04d", tm.tm_mday, tm.tm_mon + 1, tm.tm_year + 1900);
			txt(cr, fs * 0.85, PANGO_WEIGHT_NORMAL, 0, C_MUTED, 1, lx + lw - 6, ry + rh / 2, 2, 0, dt);
		}
	}
	/* ascenseur */
	if (H.nview > visible) {
		double lh = list_bottom - y, th = fmax(12, lh * visible / H.nview);
		double ty = y + (lh - th) * H.scroll / (double)(H.nview - visible);
		rgba(cr, C_LINE, 0.6);
		rrect(cr, lx + lw - 3, ty, 3, th, 1.5);
		cairo_fill(cr);
	}

	/* pied */
	double fy = bottom - footer / 2;
	rgba(cr, C_LINEDIM, 1);
	cairo_rectangle(cr, x, list_bottom, w, 1);
	cairo_fill(cr);
	if (H.status[0] && now_s() - H.status_t < 4) {
		txt(cr, fs * 0.85, PANGO_WEIGHT_NORMAL, 0.03, C_WARN, 1, x, fy, 0, w, H.status);
	} else {
		int nd = 0;
		for (int i = 0; i < H.nview; i++)
			nd += H.ent[H.view[i]].dir;
		char info[96];
		snprintf(info, sizeof info, "%d dossier%s · %d fichier%s", nd, nd > 1 ? "s" : "", H.nview - nd,
			 H.nview - nd > 1 ? "s" : "");
		double iw = txt(cr, fs * 0.85, PANGO_WEIGHT_NORMAL, 0.03, C_MUTED, 1, x, fy, 0, 0, info);
		txt(cr, fs * 0.78, PANGO_WEIGHT_NORMAL, 0.03, C_LINEDIM, 1, x + w, fy, 2, w - iw - fs,
		    H.focus ? "↑↓ ⏎ ouvrir · ⌫ parent · Ctrl+H cachés · Échap terminal"
			    : "double-clic : ouvrir · cd ici : le terminal y va");
	}
	cairo_restore(cr);
}

static double kbd_title(cairo_t *cr, struct rect r, double vh)
{
	double pad = 1.5 * vh;
	char right[96];
	snprintf(right, sizeof right, "%s%s%s%s%s · %d frappes", H.layout_name[0] ? H.layout_name : "?",
		 H.sticky_shift ? " · ⇧" : "", H.sticky_ctrl ? " · CTRL" : "", H.last_key[0] ? " · " : "",
		 H.last_key, H.keystrokes);
	return title(cr, r.x + pad, r.y + pad, r.w - 2 * pad, vh, "CLAVIER", right);
}

/* géométrie des touches (dépend seulement de la taille du panneau) */
static void keyboard_geometry(struct rect r, double vh)
{
	double pad = 1.5 * vh, x = r.x + pad, w = r.w - 2 * pad;
	double px = clampd(1.25 * vh, 10, 15);
	double y = r.y + pad + px * 1.2 + 1.2 * vh;
	double ah = r.y + r.h - pad - y;
	double u = fmin(w / 15.0, ah / 5.0);
	double kx = x + (w - u * 15) / 2, ky = y + (ah - u * 5) / 2;
	H.r_kbd = (struct rect){ kx, ky, u * 15, u * 5 };
	double gap = fmax(2, u * 0.1);
	for (int i = 0; i < H.nkeys; i++) {
		struct key *k = &H.keys[i];
		H.r_keys[i] = (struct rect){ kx + k->x * u + gap / 2, ky + k->y * u + gap / 2, k->w * u - gap, u - gap };
	}
}

/* une touche ; « h » = éclat (0 éteinte … 1 vient d'être pressée).
 * opaque : on repeint par-dessus la version éteinte de la couche fixe */
static void draw_key(cairo_t *cr, struct key *k, struct rect kr, double h, bool hov, bool opaque)
{
	double u = H.r_kbd.h / 5;
	double a = 0.035 + 0.40 * h + (hov ? 0.06 : 0);
	rrect(cr, kr.x, kr.y, kr.w, kr.h, u * 0.14);
	if (opaque) {
		/* fond du panneau (≈ 4,10,17) mélangé à la couleur des lignes */
		double br = 4 / 255.0, bg = 10 / 255.0, bb = 17 / 255.0;
		cairo_set_source_rgb(cr, br + (0x4f / 255.0 - br) * a, bg + (0xb8 / 255.0 - bg) * a, bb + (0xe0 / 255.0 - bb) * a);
	} else {
		rgba(cr, C_LINE, a);
	}
	cairo_fill_preserve(cr);
	if (h > 0.05)
		glow_stroke(cr, h > 0.6 ? C_BRIGHT : C_LINE, 1.1, h);
	else {
		rgba(cr, hov ? C_LINE : C_LINEDIM, 1);
		cairo_set_line_width(cr, 1);
		cairo_stroke(cr);
	}
	uint32_t col = h > 0.5 ? C_BG : k->special ? C_MUTED : C_TEXT;
	if (k->label[0]) {
		double fs = k->special ? u * (strlen(k->label) > 4 ? 0.22 : 0.3) : u * 0.38;
		txt(cr, fs, k->special ? PANGO_WEIGHT_SEMIBOLD : PANGO_WEIGHT_NORMAL, k->special ? 0.08 : 0, col, 1,
		    kr.x + kr.w / 2, kr.y + kr.h * (k->shift_label[0] ? 0.62 : 0.5), 1, kr.w - 3, k->label);
	}
	if (k->shift_label[0] && u > 18)
		txt(cr, u * 0.24, PANGO_WEIGHT_NORMAL, 0, h > 0.5 ? C_BG : C_MUTED, 1, kr.x + u * 0.14,
		    kr.y + kr.h * 0.27, 0, 0, k->shift_label);
}

static double key_heat(struct key *k)
{
	double h = k->heat;
	if ((H.sticky_shift && (k->code == KEY_LEFTSHIFT || k->code == KEY_RIGHTSHIFT)) ||
	    (H.sticky_ctrl && k->code == KEY_LEFTCTRL))
		h = fmax(h, 0.7);
	return h;
}

static bool key_hovered(int i)
{
	struct rect kr = H.r_keys[i];
	return A.px >= kr.x && A.px <= kr.x + kr.w && A.py >= kr.y && A.py <= kr.y + kr.h;
}

static void background(cairo_t *cr, int W, int H_)
{
	rgba(cr, C_BG, 1);
	cairo_paint(cr);
	cairo_save(cr);
	cairo_translate(cr, W * 0.5, H_ * 0.4);
	cairo_scale(cr, W * 0.65, H_ * 0.7);
	cairo_pattern_t *g = cairo_pattern_create_radial(0, 0, 0, 0, 0, 1);
	cairo_pattern_add_color_stop_rgba(g, 0, 30 / 255.0, 90 / 255.0, 130 / 255.0, 0.13);
	cairo_pattern_add_color_stop_rgba(g, 1, 30 / 255.0, 90 / 255.0, 130 / 255.0, 0);
	cairo_set_source(cr, g);
	cairo_paint(cr);
	cairo_pattern_destroy(g);
	cairo_restore(cr);
	cairo_set_source_rgba(cr, 1, 1, 1, 0.012);
	for (int y = 0; y < H_; y += 3)
		cairo_rectangle(cr, 0, y, W, 1);
	cairo_fill(cr);
}

/* fond du panneau terminal (le cadre lumineux est dessiné par render.c) */
static void term_backdrop(cairo_t *cr, struct rect r)
{
	rrect(cr, r.x, r.y, r.w, r.h, 12);
	cairo_set_source_rgba(cr, 1 / 255.0, 4 / 255.0, 8 / 255.0, 0.92);
	cairo_fill(cr);
}

/* couche fixe : fond, cadres lumineux (recalculée seulement si la taille change) */
static cairo_surface_t *static_layer;

void hud_draw_back(cairo_t *cr, int W, int H_)
{
	if (!H.cache || H.cache_w != W || H.cache_h != H_ || static_dirty) {
		if (H.cache)
			cairo_surface_destroy(H.cache);
		if (static_layer)
			cairo_surface_destroy(static_layer);
		H.cache = cairo_image_surface_create(CAIRO_FORMAT_RGB24, W, H_);
		static_layer = cairo_image_surface_create(CAIRO_FORMAT_RGB24, W, H_);
		H.cache_w = W;
		H.cache_h = H_;
		static_dirty = false;
		struct layout L = lay(W, H_);
		cairo_t *c = cairo_create(static_layer);
		background(c, W, H_);
		panel(c, L.left);
		panel(c, L.right);
		panel(c, L.claude);
		panel(c, L.files);
		panel(c, L.kbd);
		struct rect ta = hud_term_area(W, H_);
		term_backdrop(c, (struct rect){ ta.x + 6, ta.y + 6, ta.w - 12, ta.h - 12 });
		keyboard_geometry(L.kbd, L.vh);
		for (int i = 0; i < H.nkeys; i++)
			draw_key(c, &H.keys[i], H.r_keys[i], 0, false, false);
		cairo_destroy(c);
		H.cache_dirty = true;
	}
	if (H.cache_dirty) {
		struct layout L = lay(W, H_);
		cairo_t *c = cairo_create(H.cache);
		cairo_set_operator(c, CAIRO_OPERATOR_SOURCE);
		cairo_set_source_surface(c, static_layer, 0, 0);
		cairo_paint(c);
		cairo_set_operator(c, CAIRO_OPERATOR_OVER);
		header(c, L.head, L.vh);
		system_panel(c, L.left, L.vh);
		network_panel(c, L.right, L.vh);
		files_panel(c, L.files, L.vh);
		kbd_title(c, L.kbd, L.vh);
		cairo_destroy(c);
		H.cache_dirty = false;
	}
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_surface(cr, H.cache, 0, 0);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

	/* ouverture : chaque panneau s'allume l'un après l'autre */
	double dt = now_s() - H.intro_t;
	if (dt < 1.1) {
		struct layout L = lay(W, H_);
		struct rect rs[5] = { L.left, L.claude, L.right, L.files, L.kbd };
		for (int i = 0; i < 5; i++) {
			double k = clampd((dt - 0.1 * i) / 0.6, 0, 1);
			if (k >= 1)
				continue;
			rrect(cr, rs[i].x - 4, rs[i].y - 4, rs[i].w + 8, rs[i].h + 8, 16);
			rgba(cr, C_BG, 1 - k);
			cairo_fill(cr);
			if (k > 0) {
				rrect(cr, rs[i].x, rs[i].y, rs[i].w, rs[i].h, 14);
				cairo_set_source_rgba(cr, 0.75, 0.93, 1.0, 0.35 * (1 - k));
				cairo_fill(cr);
			}
		}
	}
}

/* ----------------------------- orbe Claude ---------------------------- */

static const char *cl_tool_fr(const char *t)
{
	static const char *map[][2] = {
		{ "Bash", "commande" }, { "Read", "lecture" }, { "Write", "écriture" }, { "Edit", "modification" },
		{ "MultiEdit", "modification" }, { "NotebookEdit", "modification" }, { "Grep", "recherche" },
		{ "Glob", "recherche" }, { "WebFetch", "page web" }, { "WebSearch", "recherche web" },
		{ "Task", "sous-agent" }, { "Agent", "sous-agent" }, { "TodoWrite", "plan" },
	};
	for (size_t i = 0; i < sizeof map / sizeof map[0]; i++)
		if (!strcmp(t, map[i][0]))
			return map[i][1];
	return !strncmp(t, "mcp__", 5) ? "connecteur" : "outil";
}

/* 3D : rotation autour de X (tangage) et de Y (lacet), perspective douce */
struct v3 {
	double x, y, z;
};
static struct v3 v3_rx(struct v3 v, double a)
{
	double c = cos(a), s = sin(a);
	return (struct v3){ v.x, v.y * c - v.z * s, v.y * s + v.z * c };
}
static struct v3 v3_ry(struct v3 v, double a)
{
	double c = cos(a), s = sin(a);
	return (struct v3){ v.x * c + v.z * s, v.y, -v.x * s + v.z * c };
}
static struct v3 v3_view(struct v3 v, double yaw, double pitch)
{
	return v3_rx(v3_ry(v, yaw), pitch);
}
/* projette (z vers toi) ; renvoie l'échelle due à la perspective */
static double proj3(struct v3 v, double R, double *x, double *y)
{
	double s = 5.0 / (5.0 - v.z);
	*x = v.x * s * R;
	*y = v.y * s * R;
	return s;
}
/* point u d'un cercle de rayon r à la hauteur h, incliné (tilt, autour de X) puis tourné (phase, autour de Y) */
static struct v3 ring_pt(double r, double h, double tilt, double phase, double u)
{
	return v3_ry(v3_rx((struct v3){ cos(u) * r, h, sin(u) * r }, tilt), phase);
}
/* trace la moitié avant ou arrière d'un cercle 3D, plus lumineux vers toi.
 * style : -1 trait fin (épaisseur courante), 0 plein, 1 tirets, 2 trois arcs */
static void ring3d(cairo_t *cr, double R, double r, double h, double tilt, double phase, double pitch,
		   bool front, int style, double al, const double ch[3])
{
	const int N = 96;
	double lw = style < 0 ? cairo_get_line_width(cr) : R * (style == 0 ? 0.016 : style == 1 ? 0.011 : 0.024);
	double rr = sqrt(r * r + h * h);
	for (int i = 0; i < N; i++) {
		if ((style == 1 && i % 4 == 3) || (style == 2 && i % 32 >= 22))
			continue;
		double u0 = i * 2 * M_PI / N, u1 = (i + 1) * 2 * M_PI / N;
		struct v3 p0 = v3_rx(ring_pt(r, h, tilt, phase, u0), pitch);
		struct v3 p1 = v3_rx(ring_pt(r, h, tilt, phase, u1), pitch);
		double zm = (p0.z + p1.z) / 2;
		if ((zm >= 0) != front)
			continue;
		double x0, y0, x1, y1, dep = (zm / rr + 1) / 2;
		proj3(p0, R, &x0, &y0);
		double sp = proj3(p1, R, &x1, &y1);
		cairo_move_to(cr, x0, y0);
		cairo_line_to(cr, x1, y1);
		cairo_set_line_width(cr, fmax(0.8, lw * sp));
		cairo_set_source_rgba(cr, ch[0], ch[1], ch[2], al * (0.15 + 0.85 * dep * dep));
		cairo_stroke(cr);
	}
	cairo_set_line_width(cr, lw);
}

/* couleur du thème, qui vire à l'ambre quand Claude attend ton accord ; énergie, activité, balayage */
static void orb_mood(bool hov, double ch[3], double *e, double *act, double *sc)
{
	struct claude_hud *c = &H.cl;
	double k = clampd(c->warn, 0, 1);
	uint32_t a = C_LINE, b = C_WARN;
	for (int i = 0; i < 3; i++) {
		double x = (a >> (16 - 8 * i)) & 255, y = (b >> (16 - 8 * i)) & 255;
		ch[i] = (x + (y - x) * k) / 255.0;
	}
	*e = clampd(c->level + (hov ? 0.1 : 0), 0, 1);
	*act = c->state == CL_ECOUTE ? c->in
	       : c->state == CL_REPONSE || c->state == CL_ANALYSE ? 0.22 + 0.78 * c->out
	       : c->state == CL_OUTIL ? 0.4 : c->state == CL_ATTEND ? 0.3 : 0.06;
	*sc = clampd((c->spin - 0.5) / 1.2, 0, 1); /* balayage : seulement au travail */
}

/* halo et cercle extérieur gradué (une longue graduation toutes les 10), qui tourne avec a1 */
static void orb_frame(cairo_t *cr, double R, double e, const double ch[3])
{
	cairo_pattern_t *p = cairo_pattern_create_radial(0, 0, R * 0.15, 0, 0, R * 1.1);
	cairo_pattern_add_color_stop_rgba(p, 0, ch[0], ch[1], ch[2], 0.28 * e);
	cairo_pattern_add_color_stop_rgba(p, 0.5, ch[0], ch[1], ch[2], 0.07 * e);
	cairo_pattern_add_color_stop_rgba(p, 1, ch[0], ch[1], ch[2], 0);
	cairo_set_source(cr, p);
	cairo_arc(cr, 0, 0, R * 1.1, 0, 2 * M_PI);
	cairo_fill(cr);
	cairo_pattern_destroy(p);

	cairo_set_line_width(cr, 1);
	cairo_set_source_rgba(cr, ch[0], ch[1], ch[2], 0.22 + 0.2 * e);
	cairo_arc(cr, 0, 0, R * 0.995, 0, 2 * M_PI);
	cairo_stroke(cr);
	for (int i = 0; i < 120; i++) {
		double an = H.cl.a1 + i * 2 * M_PI / 120, r0 = R * (i % 10 ? 0.935 : 0.89);
		cairo_move_to(cr, cos(an) * r0, sin(an) * r0);
		cairo_line_to(cr, cos(an) * R * 0.965, sin(an) * R * 0.965);
	}
	cairo_set_source_rgba(cr, ch[0], ch[1], ch[2], 0.25 + 0.45 * e);
	cairo_set_line_width(cr, fmax(1, R * 0.006));
	cairo_stroke(cr);
}

/* réacteur en 3D : halo et graduations, globe holographique, anneaux gyroscopiques, cœur */
static void orb(cairo_t *cr, double cx, double cy, double R, bool hov)
{
	struct claude_hud *c = &H.cl;
	double ch[3], e, act, sc;
	orb_mood(hov, ch, &e, &act, &sc);
	double cr_ = ch[0], cg = ch[1], cb = ch[2];
#define SRC(al) cairo_set_source_rgba(cr, cr_, cg, cb, (al))

	cairo_save(cr);
	cairo_translate(cr, cx, cy);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	orb_frame(cr, R, e, ch);
	cairo_pattern_t *p;

	/* --- en 3D : globe holographique, maillage, anneaux gyroscopiques --- */
	const double pitch = -0.42;                        /* vu un peu d'en haut */
	const double gyaw = -c->a2 * 0.55 + c->t * 0.12;   /* rotation du globe */
	const double Rs = 0.40;                            /* rayon du globe (fraction de R) */

	/* anneaux : (rayon, inclinaison, précession, vitesse du satellite, style) */
	const double ar[3] = { 0.74, 0.66, 0.70 };
	const double at[3] = { 1.15, -0.95, 0.25 };
	const double ap[3] = { c->a1 * 1.3, -c->a2 * 0.7 + 1.9, c->a3 * 0.35 + 4.1 };

	for (int pass = 0; pass < 2; pass++) { /* 0 : ce qui est derrière, 1 : devant */
		bool front = pass == 1;

		/* anneaux gyroscopiques (moitié arrière d'abord, cachée en partie par le cœur) */
		if (!front)
			for (int j = 0; j < 3; j++)
				ring3d(cr, R, ar[j], 0, at[j], ap[j], pitch, false, j, 0.55 + 0.4 * e, ch);

		/* maillage du globe : 6 méridiens, 3 parallèles */
		cairo_set_line_width(cr, fmax(0.8, R * 0.005));
		for (int m = 0; m < 6; m++)
			ring3d(cr, R, Rs, 0, M_PI / 2, gyaw + m * M_PI / 6, pitch, front, -1, 0.16 + 0.22 * e, ch);
		for (int l = -1; l <= 1; l++) {
			double h = l * Rs * 0.55;
			ring3d(cr, R, sqrt(Rs * Rs - h * h), h, 0, gyaw, pitch, front, -1, 0.16 + 0.22 * e, ch);
		}
		/* plan de balayage qui monte et descend (Claude analyse, utilise un outil) */
		if (sc > 0.01) {
			double h = Rs * 0.92 * sin(c->a3 * 0.8);
			cairo_set_line_width(cr, fmax(1.2, R * 0.012));
			ring3d(cr, R, sqrt(Rs * Rs - h * h) * 1.04, h, 0, gyaw, pitch, front, -1, sc * (0.5 + 0.5 * e), ch);
		}

		/* points du globe (sphère de Fibonacci) : le relief danse avec l'activité */
		const int NP = 240;
		for (int i = 0; i < NP; i++) {
			double yv = 1 - 2 * (i + 0.5) / NP, rad = sqrt(1 - yv * yv), th = i * 2.399963;
			double n = fabs(0.6 * sin(c->t * 6.3 + i * 1.73) + 0.4 * sin(c->t * 10.1 + i * 0.61));
			double d = Rs * (1 + act * 0.22 * n);
			struct v3 v = v3_view((struct v3){ cos(th) * rad * d, yv * d, sin(th) * rad * d }, gyaw, pitch);
			if ((v.z >= 0) != front)
				continue;
			double x, y, sp = proj3(v, R, &x, &y), dep = (v.z / Rs + 1) / 2;
			SRC((0.12 + 0.85 * dep) * (0.35 + 0.65 * e) * (0.7 + 0.6 * n * act));
			cairo_arc(cr, x, y, fmax(0.7, R * (0.007 + 0.009 * dep) * sp), 0, 2 * M_PI);
			cairo_fill(cr);
		}

		/* entre les deux : le cœur, qui respire au repos et gonfle avec l'activité */
		if (!front) {
			double pulse = 0.88 + 0.08 * sin(c->t * 2.2) + 0.18 * act * (0.5 + 0.5 * sin(c->t * 9));
			double rc = R * 0.30 * pulse;
			p = cairo_pattern_create_radial(0, 0, 0, 0, 0, rc);
			cairo_pattern_add_color_stop_rgba(p, 0, 1, 1, 1, 0.2 + 0.75 * e);
			cairo_pattern_add_color_stop_rgba(p, 0.18, 0.75 + 0.25 * cr_, 0.75 + 0.25 * cg, 0.75 + 0.25 * cb, 0.12 + 0.65 * e);
			cairo_pattern_add_color_stop_rgba(p, 0.55, cr_, cg, cb, 0.06 + 0.3 * e);
			cairo_pattern_add_color_stop_rgba(p, 1, cr_, cg, cb, 0);
			cairo_set_source(cr, p);
			cairo_arc(cr, 0, 0, rc, 0, 2 * M_PI);
			cairo_fill(cr);
			cairo_pattern_destroy(p);
		}
	}
	/* moitié avant des anneaux, et leurs satellites */
	for (int j = 0; j < 3; j++)
		ring3d(cr, R, ar[j], 0, at[j], ap[j], pitch, true, j, 0.55 + 0.4 * e, ch);
	for (int j = 0; j < 3; j++) {
		double u = c->a3 * (j == 1 ? -0.9 : 0.7) + j * 2.1;
		struct v3 v = ring_pt(ar[j], 0, at[j], ap[j], u);
		v = v3_view(v, 0, pitch);
		double x, y, sp = proj3(v, R, &x, &y), dep = (v.z / ar[j] + 1) / 2;
		p = cairo_pattern_create_radial(x, y, 0, x, y, R * 0.05 * sp);
		cairo_pattern_add_color_stop_rgba(p, 0, 1, 1, 1, (0.4 + 0.6 * dep) * (0.4 + 0.6 * e));
		cairo_pattern_add_color_stop_rgba(p, 0.3, cr_, cg, cb, (0.3 + 0.5 * dep) * (0.3 + 0.7 * e));
		cairo_pattern_add_color_stop_rgba(p, 1, cr_, cg, cb, 0);
		cairo_set_source(cr, p);
		cairo_arc(cr, x, y, R * 0.05 * sp, 0, 2 * M_PI);
		cairo_fill(cr);
	}
#undef SRC
	cairo_restore(cr);
}

/* ------------------------- emblème PLUME-GOD ------------------------- */

static struct v3 v3_rz(struct v3 v, double a)
{
	double c = cos(a), s = sin(a);
	return (struct v3){ v.x * c - v.y * s, v.x * s + v.y * c, v.z };
}

/* repère de la plume : elle tourne sur sa tige (yaw), penchée vers la droite, vue presque de face */
#define PG_ROLL  0.40
#define PG_PITCH (-0.16)
static struct v3 pg_view(struct v3 v, double yaw)
{
	return v3_rx(v3_rz(v3_ry(v, yaw), PG_ROLL), PG_PITCH);
}

/* tige : de la pointe du calame (s = 0, en bas) au bout de la plume (s = 1, en haut) */
static struct v3 pg_shaft(double s)
{
	return (struct v3){ 0.035 * sin(M_PI * s), 0.47 - 0.95 * s, 0 };
}

/* demi-largeur de l'étendard (u = 0 à sa naissance, 1 au bout) ; le côté gauche est plus étroit */
static double pg_width(double u, int side)
{
	if (u <= 0 || u >= 1)
		return 0;
	return 0.235 * pow(sin(M_PI * pow(u, 0.7)), 0.8) * (side > 0 ? 1 : 0.78);
}

/* boucle 3D déjà projetée : moitié avant ou arrière (par rapport à zc), plus lumineuse vers toi */
static void pg_loop(cairo_t *cr, double R, const struct v3 *p, int n, double zc, double zr, bool front,
		    int dash, double lw, double al, const double ch[3])
{
	for (int i = 0; i < n; i++) {
		if (dash && i % dash >= dash / 2)
			continue;
		struct v3 p0 = p[i], p1 = p[(i + 1) % n];
		double zm = (p0.z + p1.z) / 2;
		if ((zm >= zc) != front)
			continue;
		double x0, y0, x1, y1, dep = clampd(((zm - zc) / zr + 1) / 2, 0, 1);
		proj3(p0, R, &x0, &y0);
		double sp = proj3(p1, R, &x1, &y1);
		cairo_move_to(cr, x0, y0);
		cairo_line_to(cr, x1, y1);
		cairo_set_line_width(cr, fmax(0.8, lw * sp));
		cairo_set_source_rgba(cr, ch[0], ch[1], ch[2], al * (0.2 + 0.8 * dep * dep));
		cairo_stroke(cr);
	}
}

/* auréole divine, perpendiculaire à la tige au-dessus du bout de la plume : anneau d'or blanc qui
 * rayonne (lueur sacrée, couronne de rayons qui scintillent, tirets qui tournent, éclat en étoile) ;
 * toujours dorée, quel que soit le thème */
static const double PG_GOLD[3] = { 1.0, 0.86, 0.52 }, PG_HOLY[3] = { 1.0, 0.97, 0.88 };
static struct v3 pg_halo_pt(double r, double u)
{
	struct v3 v = v3_rx((struct v3){ cos(u) * r, 0, sin(u) * r }, -0.75); /* inclinée vers toi */
	v.y += -0.60;
	return pg_view(v, 0);
}
static void pg_aureole(cairo_t *cr, double R, double spin, bool front, double e)
{
	enum { N = 72 };
	struct claude_hud *c = &H.cl;
	struct v3 p[N], q[N];
	struct v3 c0 = pg_halo_pt(0, 0);
	double g = 0.7 + 0.3 * e; /* l'auréole reste lumineuse même au repos */
	for (int i = 0; i < N; i++) {
		double u = i * 2 * M_PI / N;
		p[i] = pg_halo_pt(0.17, u);
		q[i] = pg_halo_pt(0.215, u + spin);
	}
	if (!front) {
		/* lueur sacrée derrière l'anneau */
		double hx, hy;
		proj3(c0, R, &hx, &hy);
		double rg = R * 0.5 * (0.95 + 0.05 * sin(c->t * 1.7));
		cairo_pattern_t *pt = cairo_pattern_create_radial(hx, hy, 0, hx, hy, rg);
		cairo_pattern_add_color_stop_rgba(pt, 0, PG_HOLY[0], PG_HOLY[1], PG_HOLY[2], 0.13 * g);
		cairo_pattern_add_color_stop_rgba(pt, 0.35, PG_GOLD[0], PG_GOLD[1], PG_GOLD[2], 0.06 * g);
		cairo_pattern_add_color_stop_rgba(pt, 1, PG_GOLD[0], PG_GOLD[1], PG_GOLD[2], 0);
		cairo_set_source(cr, pt);
		cairo_arc(cr, hx, hy, rg, 0, 2 * M_PI);
		cairo_fill(cr);
		cairo_pattern_destroy(pt);
	}
	/* couronne de rayons dans le plan de l'auréole, qui scintillent un par un */
	for (int i = 0; i < 24; i++) {
		double u = i * 2 * M_PI / 24 - spin * 0.25, tw = 0.5 + 0.5 * sin(c->t * 3.1 + i * 2.7);
		double r1 = 0.235 + (i % 2 ? 0.045 : 0.11) * (0.7 + 0.3 * tw);
		struct v3 a = pg_halo_pt(0.225, u), b = pg_halo_pt(r1, u);
		if (((a.z + b.z) / 2 >= c0.z) != front)
			continue;
		double x0, y0, x1, y1;
		proj3(a, R, &x0, &y0);
		proj3(b, R, &x1, &y1);
		cairo_pattern_t *pt = cairo_pattern_create_linear(x0, y0, x1, y1);
		cairo_pattern_add_color_stop_rgba(pt, 0, PG_HOLY[0], PG_HOLY[1], PG_HOLY[2], (0.35 + 0.5 * tw) * g);
		cairo_pattern_add_color_stop_rgba(pt, 1, PG_GOLD[0], PG_GOLD[1], PG_GOLD[2], 0);
		cairo_set_source(cr, pt);
		cairo_move_to(cr, x0, y0);
		cairo_line_to(cr, x1, y1);
		cairo_set_line_width(cr, fmax(0.8, R * (i % 2 ? 0.006 : 0.009)));
		cairo_stroke(cr);
		cairo_pattern_destroy(pt);
	}
	/* l'anneau : large halo d'or, puis le filament presque blanc ; tirets qui tournent autour */
	pg_loop(cr, R, p, N, c0.z, 0.17, front, 0, R * 0.04, 0.08 * g, PG_GOLD);
	pg_loop(cr, R, p, N, c0.z, 0.17, front, 0, R * 0.024, 0.2 * g, PG_GOLD);
	pg_loop(cr, R, p, N, c0.z, 0.17, front, 0, R * 0.018, 0.85 * g, PG_GOLD);
	pg_loop(cr, R, p, N, c0.z, 0.17, front, 0, R * 0.007, 0.95 * g, PG_HOLY);
	pg_loop(cr, R, q, N, c0.z, 0.2, front, 6, R * 0.007, 0.55 * g, PG_GOLD);
	if (front) {
		/* éclat en étoile à quatre branches qui glisse sur l'avant de l'anneau */
		double u = M_PI / 2 + 0.6 * sin(c->t * 0.7), x, y;
		proj3(pg_halo_pt(0.17, u), R, &x, &y);
		double s = R * (0.05 + 0.025 * sin(c->t * 2.3)) * g;
		cairo_pattern_t *pt = cairo_pattern_create_radial(x, y, 0, x, y, s);
		cairo_pattern_add_color_stop_rgba(pt, 0, 1, 1, 1, 0.95);
		cairo_pattern_add_color_stop_rgba(pt, 0.25, PG_HOLY[0], PG_HOLY[1], PG_HOLY[2], 0.5);
		cairo_pattern_add_color_stop_rgba(pt, 1, PG_GOLD[0], PG_GOLD[1], PG_GOLD[2], 0);
		cairo_set_source(cr, pt);
		cairo_new_path(cr);
		for (int k = 0; k < 4; k++) {
			double an = k * M_PI / 2 - M_PI / 2;
			cairo_line_to(cr, x + cos(an) * s, y + sin(an) * s);
			cairo_line_to(cr, x + cos(an + M_PI / 4) * s * 0.14, y + sin(an + M_PI / 4) * s * 0.14);
		}
		cairo_close_path(cr);
		cairo_fill(cr);
		cairo_pattern_destroy(pt);
	}
}

/* la plume holographique : tige lumineuse, barbes en fil de lumière, duvet qui pend à la base.
 * Seule animation : les deux côtés de la plume battent comme des ailes (le bout suit avec un
 * léger retard), le duvet se balance et des flocons s'en détachent et tombent doucement.
 * tt : l'horloge de l'animation (plus Claude travaille, plus les battements sont rapides) */
static void pg_feather(cairo_t *cr, double R, double yaw, double tt, double e, const double ch[3])
{
	const double S0 = 0.17; /* naissance de l'étendard sur la tige */
	const int NB = 30;
	double lw = fmax(0.7, R * 0.0045);
	double beat = tt * 4.0;

	for (int side = -1; side <= 1; side += 2) {
		struct v3 tips[NB + 2];
		int nt = 0;
		tips[nt++] = pg_view(pg_shaft(S0), yaw);
		for (int i = 0; i < NB; i++) {
			double u = (i + 0.5) / NB, s = S0 + (1 - S0) * u, W = pg_width(u, side);
			struct v3 b = pg_shaft(s);
			/* deux fentes dans l'étendard, comme une vraie plume */
			double split = side > 0 ? exp(-pow((u - 0.58) / 0.025, 2)) : exp(-pow((u - 0.34) / 0.025, 2));
			double rise = 0.06 + 0.07 * u + 0.05 * split;
			/* battement d'aile : chaque côté tourne autour de la tige, vers toi puis en arrière */
			double ph = beat - 1.3 * u;
			double fl = 0.22 + 0.62 * (sin(ph) + 0.25 * sin(2 * ph));
			double cf = cos(fl), sf = sin(fl);
			cairo_new_path(cr);
			struct v3 v;
			double zsum = 0;
			for (int k = 0; k <= 6; k++) {
				double q = k / 6.0, ox = W * q, oz = -0.08 * q * q * W / 0.235;
				v = pg_view((struct v3){ b.x + side * (ox * cf + oz * sf), b.y - rise * (q + 0.3 * q * q),
							 oz * cf + ox * sf }, yaw);
				double x, y;
				proj3(v, R, &x, &y);
				if (k)
					cairo_line_to(cr, x, y);
				else
					cairo_move_to(cr, x, y);
				zsum += v.z;
			}
			tips[nt++] = v;
			double dep = clampd((zsum / 7 / 0.25 + 1) / 2, 0, 1);
			cairo_set_line_width(cr, lw);
			cairo_set_source_rgba(cr, ch[0], ch[1], ch[2], clampd((0.18 + 0.5 * e) * (0.45 + 0.55 * dep), 0, 1));
			cairo_stroke(cr);
			/* une perle de lumière au bout de chaque barbe */
			double x, y, sp = proj3(v, R, &x, &y);
			cairo_set_source_rgba(cr, 0.6 + 0.4 * ch[0], 0.6 + 0.4 * ch[1], 0.6 + 0.4 * ch[2],
					      clampd((0.25 + 0.6 * e) * (0.5 + 0.5 * dep) * 0.8, 0, 1));
			cairo_arc(cr, x, y, fmax(0.7, R * (0.0055 + 0.004 * dep) * sp), 0, 2 * M_PI);
			cairo_fill(cr);
		}
		tips[nt++] = pg_view(pg_shaft(1), yaw);
		/* contour de l'étendard : la silhouette du logo */
		for (int pass = 0; pass < 2; pass++) {
			cairo_new_path(cr);
			for (int i = 0; i < nt; i++) {
				double x, y;
				proj3(tips[i], R, &x, &y);
				if (i)
					cairo_line_to(cr, x, y);
				else
					cairo_move_to(cr, x, y);
			}
			cairo_set_line_width(cr, pass ? fmax(0.9, R * 0.007) : R * 0.03);
			cairo_set_source_rgba(cr, ch[0], ch[1], ch[2], pass ? 0.45 + 0.5 * e : 0.05 + 0.08 * e);
			cairo_stroke(cr);
		}
		/* duvet à la base : il pend et se balance doucement */
		for (int i = 0; i < 6; i++) {
			double s = 0.07 + i * 0.017;
			struct v3 b = pg_shaft(s);
			cairo_new_path(cr);
			for (int k = 0; k <= 6; k++) {
				double q = k / 6.0, len = 0.06 + 0.05 * sin(M_PI * (i + 1) / 7.0);
				double wob = 0.018 * sin(q * 6 + tt * 1.2 + i * 1.3 + side);
				struct v3 v = pg_view((struct v3){ b.x + side * len * q, b.y + 0.05 * q * q + wob * q, 0.03 * q }, yaw);
				double x, y;
				proj3(v, R, &x, &y);
				if (k)
					cairo_line_to(cr, x, y);
				else
					cairo_move_to(cr, x, y);
			}
			cairo_set_line_width(cr, lw * 0.8);
			cairo_set_source_rgba(cr, ch[0], ch[1], ch[2], 0.12 + 0.3 * e);
			cairo_stroke(cr);
		}
	}

	/* la tige (rachis), effilée vers le bout, avec sa lueur */
	for (int pass = 0; pass < 2; pass++) {
		const int NS = 28;
		for (int i = 0; i < NS; i++) {
			double s0 = (double)i / NS, s1 = (double)(i + 1) / NS, x0, y0, x1, y1;
			proj3(pg_view(pg_shaft(s0), yaw), R, &x0, &y0);
			double sp = proj3(pg_view(pg_shaft(s1), yaw), R, &x1, &y1);
			cairo_move_to(cr, x0, y0);
			cairo_line_to(cr, x1, y1);
			double w = R * (0.014 - 0.010 * s0) * sp;
			if (pass) {
				cairo_set_line_width(cr, fmax(1, w));
				cairo_set_source_rgba(cr, 0.55 + 0.45 * ch[0], 0.55 + 0.45 * ch[1], 0.55 + 0.45 * ch[2],
						      0.55 + 0.45 * e);
			} else {
				cairo_set_line_width(cr, w * 3.2);
				cairo_set_source_rgba(cr, ch[0], ch[1], ch[2], 0.08 + 0.14 * e);
			}
			cairo_stroke(cr);
		}
	}

	/* pointe du calame : une lueur fixe */
	double nx, ny;
	proj3(pg_view(pg_shaft(0), yaw), R, &nx, &ny);
	double rn = R * 0.05;
	cairo_pattern_t *p = cairo_pattern_create_radial(nx, ny, 0, nx, ny, rn);
	cairo_pattern_add_color_stop_rgba(p, 0, 1, 1, 1, 0.45 + 0.55 * e);
	cairo_pattern_add_color_stop_rgba(p, 0.3, ch[0], ch[1], ch[2], 0.35 + 0.5 * e);
	cairo_pattern_add_color_stop_rgba(p, 1, ch[0], ch[1], ch[2], 0);
	cairo_set_source(cr, p);
	cairo_arc(cr, nx, ny, rn, 0, 2 * M_PI);
	cairo_fill(cr);
	cairo_pattern_destroy(p);

	/* flocons de duvet qui se détachent de la base et tombent en se balançant, puis s'effacent */
	double bx, by;
	proj3(pg_view(pg_shaft(0.12), yaw), R, &bx, &by);
	for (int i = 0; i < 5; i++) {
		double f = fmod(tt * 0.11 + i * 0.2, 1);
		double al = clampd(f / 0.12, 0, 1) * clampd((1 - f) / 0.45, 0, 1);
		double sd = i % 2 ? 1 : -1;
		double x = bx + R * (sd * (0.03 + 0.02 * i) + 0.045 * sin(f * 9 + i * 1.7) * f);
		double y = by + R * (0.02 + 0.30 * f);
		double rot = 0.6 * sin(f * 9 + i * 1.7) + sd * 0.4, len = R * 0.055;
		for (int k = -2; k <= 2; k++) {
			double an = M_PI / 2 + rot + k * 0.45;
			cairo_move_to(cr, x, y);
			cairo_curve_to(cr, x + cos(an) * len * 0.5, y - sin(an) * len * 0.2,
				       x + cos(an) * len, y + sin(an) * len * 0.3,
				       x + cos(an) * len * 1.1, y + sin(an) * len * 0.6);
		}
		cairo_set_line_width(cr, lw);
		cairo_set_source_rgba(cr, ch[0], ch[1], ch[2], al * (0.4 + 0.5 * e));
		cairo_stroke(cr);
	}
}

/* « PLUME-GOD » gravé en bas, le long du cercle gradué */
static void pg_inscription(cairo_t *cr, double R, double e, const double ch[3])
{
	static const char *name = "PLUME-GOD";
	double fs = fmax(6.5, R * 0.068), r = R * 0.80;
	int n = (int)strlen(name);
	double step = fs * 1.05 / r;
	uint32_t col = ((uint32_t)(ch[0] * 255) << 16) | ((uint32_t)(ch[1] * 255) << 8) | (uint32_t)(ch[2] * 255);
	for (int i = 0; i < n; i++) {
		double an = M_PI / 2 + (n / 2.0 - 0.5 - i) * step;
		char ch1[2] = { name[i], 0 };
		cairo_save(cr);
		cairo_translate(cr, cos(an) * r, sin(an) * r);
		cairo_rotate(cr, an - M_PI / 2);
		txt(cr, fs, PANGO_WEIGHT_BOLD, 0, col, 0.4 + 0.45 * e, 0, 0, 1, 0, ch1);
		cairo_restore(cr);
	}
	/* deux petits losanges de part et d'autre */
	for (int sd = -1; sd <= 1; sd += 2) {
		double an = M_PI / 2 + sd * (n / 2.0 + 0.6) * step, x = cos(an) * r, y = sin(an) * r, d = fs * 0.22;
		cairo_move_to(cr, x, y - d);
		cairo_line_to(cr, x + d, y);
		cairo_line_to(cr, x, y + d);
		cairo_line_to(cr, x - d, y);
		cairo_close_path(cr);
		cairo_set_source_rgba(cr, ch[0], ch[1], ch[2], 0.35 + 0.4 * e);
		cairo_fill(cr);
	}
}

/* emblème de PLUME-GOD, posé comme sur logo/plume-god.png : la plume dans une gloire de rayons,
 * son auréole, deux anneaux gyroscopiques et le nom gravé. Tout reste fixe sauf la plume, qui bat
 * des ailes et perd son duvet ; même humeur que l'orbe (énergie, ambre quand Claude attend) */
static void emblem(cairo_t *cr, double cx, double cy, double R, bool hov)
{
	struct claude_hud *c = &H.cl;
	double ch[3], e, act, sc;
	orb_mood(hov, ch, &e, &act, &sc);
	(void)sc;
	/* la pose du logo (voir logo/emblem-export.c) ; on garde l'horloge pour les ailes */
	double tt = c->t, sv[4] = { c->a1, c->a2, c->a3, c->t };
	c->a1 = 0.9, c->a2 = 0.6, c->a3 = 5.1, c->t = 3;
	act = 0.06;
	cairo_save(cr);
	cairo_translate(cr, cx, cy);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	orb_frame(cr, R, e, ch);

	/* gloire : rayons alternés qui tournent lentement derrière la plume */
	cairo_pattern_t *p = cairo_pattern_create_radial(0, 0, R * 0.08, 0, 0, R * 0.84);
	cairo_pattern_add_color_stop_rgba(p, 0, ch[0], ch[1], ch[2], 0.10 + 0.22 * e);
	cairo_pattern_add_color_stop_rgba(p, 0.55, ch[0], ch[1], ch[2], 0.03 + 0.08 * e);
	cairo_pattern_add_color_stop_rgba(p, 1, ch[0], ch[1], ch[2], 0);
	for (int i = 0; i < 24; i++) {
		double an = -c->a1 * 0.5 + c->t * 0.03 + i * 2 * M_PI / 24;
		double len = R * (i % 2 ? 0.56 : 0.84) * (1 + 0.07 * act * sin(c->t * 3 + i));
		double hw = i % 2 ? 0.028 : 0.04;
		cairo_move_to(cr, 0, 0);
		cairo_line_to(cr, cos(an - hw) * len, sin(an - hw) * len);
		cairo_line_to(cr, cos(an + hw) * len, sin(an + hw) * len);
		cairo_close_path(cr);
	}
	cairo_set_source(cr, p);
	cairo_fill(cr);
	cairo_pattern_destroy(p);

	const double pitch = -0.42;
	const double yaw = 0.42 * sin(c->t * 0.33 - c->a2 * 0.25);
	const double ar[2] = { 0.66, 0.62 }, at[2] = { -1.05, 0.22 };
	const double ap[2] = { -c->a2 * 0.7 + 1.9, c->a3 * 0.35 + 4.1 };

	for (int j = 0; j < 2; j++)
		ring3d(cr, R, ar[j], 0, at[j], ap[j], pitch, false, j + 1, 0.45 + 0.4 * e, ch);

	/* cœur : une lueur qui respire au milieu de la plume */
	double pulse = 0.88 + 0.08 * sin(c->t * 2.2) + 0.18 * act * (0.5 + 0.5 * sin(c->t * 9));
	double rc = R * 0.30 * pulse;
	p = cairo_pattern_create_radial(0, 0, 0, 0, 0, rc);
	cairo_pattern_add_color_stop_rgba(p, 0, 0.8 + 0.2 * ch[0], 0.8 + 0.2 * ch[1], 0.8 + 0.2 * ch[2], 0.1 + 0.35 * e);
	cairo_pattern_add_color_stop_rgba(p, 0.4, ch[0], ch[1], ch[2], 0.05 + 0.18 * e);
	cairo_pattern_add_color_stop_rgba(p, 1, ch[0], ch[1], ch[2], 0);
	cairo_set_source(cr, p);
	cairo_arc(cr, 0, 0, rc, 0, 2 * M_PI);
	cairo_fill(cr);
	cairo_pattern_destroy(p);

	double hspin = c->a3 * 0.6 + c->t * 0.2;
	pg_aureole(cr, R, hspin, false, e);
	pg_feather(cr, R, yaw, tt, e, ch);
	pg_aureole(cr, R, hspin, true, e);

	for (int j = 0; j < 2; j++)
		ring3d(cr, R, ar[j], 0, at[j], ap[j], pitch, true, j + 1, 0.45 + 0.4 * e, ch);
	for (int j = 0; j < 2; j++) {
		double u = c->a3 * (j ? 0.7 : -0.9) + j * 2.1;
		struct v3 v = v3_view(ring_pt(ar[j], 0, at[j], ap[j], u), 0, pitch);
		double x, y, sp = proj3(v, R, &x, &y), dep = (v.z / ar[j] + 1) / 2;
		p = cairo_pattern_create_radial(x, y, 0, x, y, R * 0.045 * sp);
		cairo_pattern_add_color_stop_rgba(p, 0, 1, 1, 1, (0.4 + 0.6 * dep) * (0.4 + 0.6 * e));
		cairo_pattern_add_color_stop_rgba(p, 0.3, ch[0], ch[1], ch[2], (0.3 + 0.5 * dep) * (0.3 + 0.7 * e));
		cairo_pattern_add_color_stop_rgba(p, 1, ch[0], ch[1], ch[2], 0);
		cairo_set_source(cr, p);
		cairo_arc(cr, x, y, R * 0.045 * sp, 0, 2 * M_PI);
		cairo_fill(cr);
	}

	pg_inscription(cr, R, e, ch);
	cairo_restore(cr);
	c->a1 = sv[0], c->a2 = sv[1], c->a3 = sv[2], c->t = sv[3];
}

/* PLUME_AVATAR : l'emblème PLUME-GOD par défaut ; « jarvis » remet l'ancien globe holographique */
static bool avatar_plume_god(void)
{
	static int g = -1;
	if (g < 0) {
		const char *v = getenv("PLUME_AVATAR");
		g = !(v && !strcmp(v, "jarvis"));
	}
	return g;
}

static void claude_panel(cairo_t *cr, struct rect r, double vh, double fade)
{
	struct claude_hud *c = &H.cl;
	H.cl.r_panel = r;
	if (fade <= 0)
		return;
	cairo_save(cr);
	rrect(cr, r.x, r.y, r.w, r.h, 14);
	cairo_clip(cr);
	if (fade < 1)
		cairo_push_group(cr);
	double pad = 1.5 * vh, x = r.x + pad, w = r.w - 2 * pad, y = r.y + pad, bottom = r.y + r.h - pad;
	double fs = clampd(1.25 * vh, 10, 15);
	double tn = now_s();
	char right[64], label[48], sub[160], info[480];

	if (c->tab >= 0)
		snprintf(right, sizeof right, "ONGLET %d · %d MIN", c->tab + 1, (int)((tn - c->since) / 60));
	else
		snprintf(right, sizeof right, "ASSISTANT IA");
	y += title(cr, x, y, w, vh, "CLAUDE", right);

	double texth = fs * 4.7, avail = bottom - y - texth;
	double R = fmax(12, fmin(w, avail) / 2 * 0.97);
	double cx = x + w / 2, cy = y + avail / 2;
	bool hov = hypot(A.px - cx, A.py - cy) < R;
	if (avatar_plume_god())
		emblem(cr, cx, cy, R, hov);
	else
		orb(cr, cx, cy, R, hov);

	/* repères latéraux façon visée */
	rgba(cr, C_LINEDIM, 1);
	cairo_set_line_width(cr, 1);
	for (int sd = -1; sd <= 1; sd += 2) {
		double x0 = cx + sd * (R * 1.04), x1 = sd < 0 ? x : x + w;
		if ((x1 - x0) * sd > 6) {
			cairo_move_to(cr, x0, cy + 0.5);
			cairo_line_to(cr, x1, cy + 0.5);
			cairo_move_to(cr, x1, cy - 4);
			cairo_line_to(cr, x1, cy + 5);
		}
	}
	cairo_stroke(cr);

	char quote[440] = "";
	if (c->demande[0])
		snprintf(quote, sizeof quote, "« %s »", c->demande);
	const char *nb_s[2] = { "", "s" };
	switch (c->state) {
	case CL_ABSENT:
		snprintf(label, sizeof label, "EN VEILLE");
		snprintf(sub, sizeof sub, "Claude n'est pas lancé");
		snprintf(info, sizeof info, "clic sur l'orbe ou Ctrl+Maj+A pour lui parler");
		break;
	case CL_PRET:
		snprintf(label, sizeof label, "À TON ÉCOUTE");
		if (c->hooks)
			snprintf(sub, sizeof sub, "%d demande%s · %d outil%s utilisé%s", c->ndemandes, nb_s[c->ndemandes > 1],
				 c->noutils, nb_s[c->noutils > 1], nb_s[c->noutils > 1]);
		else
			snprintf(sub, sizeof sub, "suivi simple (lance-le avec plume-claude)");
		if (c->tab != A.active)
			snprintf(info, sizeof info, "clic : aller à l'onglet %d", c->tab + 1);
		else
			snprintf(info, sizeof info, "%s", quote[0] ? quote : "écris ta demande dans le terminal");
		break;
	case CL_ECOUTE:
		snprintf(label, sizeof label, "JE T'ÉCOUTE");
		snprintf(sub, sizeof sub, "Entrée pour envoyer");
		snprintf(info, sizeof info, "%s", quote);
		break;
	case CL_ANALYSE:
	case CL_REPONSE: {
		double t0 = c->hooks ? c->demande_t : c->busy_t;
		snprintf(label, sizeof label, c->state == CL_ANALYSE ? "ANALYSE" : "RÉPONSE");
		snprintf(sub, sizeof sub, c->state == CL_ANALYSE ? "réfléchit depuis %d s" : "Claude écrit · %d s",
			 t0 > 0 ? (int)(tn - t0) : 0);
		snprintf(info, sizeof info, "%s", quote);
		break;
	}
	case CL_OUTIL:
		snprintf(label, sizeof label, "EXÉCUTION");
		snprintf(sub, sizeof sub, "%s · %s", c->outil[0] ? c->outil : "outil", cl_tool_fr(c->outil));
		snprintf(info, sizeof info, "%s", c->detail[0] ? c->detail : quote);
		break;
	default: /* CL_ATTEND */
		snprintf(label, sizeof label, "AUTORISATION ?");
		snprintf(sub, sizeof sub, "%s%s", c->outil[0] ? c->outil : "Claude",
			 c->outil[0] ? " demande ton accord" : " attend ta réponse");
		snprintf(info, sizeof info, "réponds dans l'onglet %d", c->tab + 1);
		break;
	}
	double ty = y + avail + fs * 1.1;
	uint32_t lc = c->state == CL_ATTEND ? C_WARN : c->state == CL_ABSENT ? C_MUTED : C_BRIGHT;
	/* étiquette qui clignote doucement quand il faut répondre */
	double la = c->state == CL_ATTEND ? 0.65 + 0.35 * sin(tn * 5) : 1;
	txt(cr, fs * 1.4, PANGO_WEIGHT_BOLD, 0.35, lc, la, cx, ty, 1, w, label);
	txt(cr, fs * 0.95, PANGO_WEIGHT_NORMAL, 0.04, c->state == CL_ATTEND ? C_WARN : C_LINE, 1, cx, ty + fs * 1.65, 1, w, sub);
	txt(cr, fs * 0.85, PANGO_WEIGHT_NORMAL, 0.02, C_MUTED, 1, cx, ty + fs * 3.05, 1, w, info);

	if (fade < 1) {
		cairo_pop_group_to_source(cr);
		cairo_paint_with_alpha(cr, fade);
	}
	cairo_restore(cr);
}

/* par-dessus : l'orbe de Claude (animé), les touches allumées, collantes ou survolées */
void hud_draw_front(cairo_t *cr, int W, int H_)
{
	struct layout L = lay(W, H_);
	double dt = now_s() - H.intro_t;
	claude_panel(cr, L.claude, L.vh, dt < 1.1 ? clampd((dt - 0.1) / 0.6, 0, 1) : 1);
	for (int i = 0; i < H.nkeys; i++) {
		struct key *k = &H.keys[i];
		double h = key_heat(k);
		bool hov = key_hovered(i);
		if (h > 0.01 || hov)
			draw_key(cr, k, H.r_keys[i], h, hov, true);
	}
}

/* ------------------------------ entrées ------------------------------ */

static bool in_rect(struct rect r, double x, double y)
{
	return r.w > 0 && x >= r.x && x <= r.x + r.w && y >= r.y && y <= r.y + r.h;
}

bool hud_click(double x, double y, uint32_t button)
{
	if (button != BTN_LEFT)
		return false;
	A.dirty = true;
	H.cache_dirty = true;
	if (in_rect(H.cl.r_panel, x, y)) {
		hud_claude();
		return true;
	}
	if (in_rect(H.r_search, x, y)) {
		hud_focus_files(true);
		return true;
	}
	if (in_rect(H.r_hidden, x, y)) {
		H.show_hidden = !H.show_hidden;
		refilter();
		return true;
	}
	if (in_rect(H.r_cdhere, x, y)) {
		type_cd(H.cwd);
		return true;
	}
	for (int i = 0; i < H.ncrumbs; i++)
		if (in_rect(H.r_crumbs[i], x, y)) {
			files_chdir(H.crumb_path[i]);
			return true;
		}
	for (int i = 0; i < H.nplaces; i++)
		if (in_rect(H.r_places[i], x, y)) {
			files_chdir(H.places[i].path);
			return true;
		}
	for (int i = 0; i < H.nfrows; i++)
		if (in_rect(H.r_frows[i], x, y)) {
			int vi = H.frow_idx[i];
			double tn = now_s();
			hud_focus_files(true);
			if (vi == H.last_click_idx && tn - H.last_click_t < 0.45) {
				H.last_click_idx = -1;
				activate(vi); /* double-clic : ouvrir */
			} else {
				H.sel = vi;
				H.last_click_idx = vi;
				H.last_click_t = tn;
			}
			return true;
		}
	if (in_rect(H.r_files, x, y)) {
		hud_focus_files(true);
		return true;
	}
	for (int i = 0; i < H.nkeys; i++)
		if (in_rect(H.r_keys[i], x, y)) {
			click_key(&H.keys[i]);
			return true;
		}
	return false;
}

bool hud_scroll(double x, double y, int dir)
{
	if (!in_rect(H.r_files, x, y))
		return false;
	H.scroll += dir * 2;
	if (H.scroll < 0)
		H.scroll = 0;
	H.cache_dirty = true;
	return true;
}

/* le survol change-t-il l'affichage des panneaux en cache ? */
bool hud_hover_changed(double ox, double oy, double x, double y)
{
	bool was = in_rect(H.r_files, ox, oy), now = in_rect(H.r_files, x, y);
	if (was || now) {
		H.cache_dirty = true;
		return true;
	}
	return in_rect(H.r_kbd, ox, oy) || in_rect(H.r_kbd, x, y) || in_rect(H.cl.r_panel, ox, oy) ||
	       in_rect(H.cl.r_panel, x, y);
}

void hud_tick(void)
{
	perf_update(&H.perf);
	sys_update(&H.sys);
	files_follow();
	cl_detect();
	H.cache_dirty = true;
}

void hud_init(void)
{
	H.intro_t = now_s();
	static bool done;
	if (done)
		return;
	done = true;
	H.last_click_idx = -1;
	perf_init(&H.perf);
	if (!H.cl.since)
		H.cl.tab = -1;
	sys_update(&H.sys);
	keyboard_build();
	places_init();
	files_follow();
	if (!H.cwd[0]) {
		const char *home = getenv("HOME");
		files_chdir(home ? home : "/");
	}
	H.cache_dirty = true;
}
