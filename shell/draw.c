/* plume-shell — dessin de la barre et du dock (palette et motifs de plume-hud). */
#include "shell.h"
#include "theme.h"

#include <math.h>
#include <pango/pangocairo.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifdef PLUME_VOID
#include <librsvg/rsvg.h>
#endif

#define C_BG      0x02060b
#define C_TEXT    0xcdeefc
#define C_MUTED   0x5f8ea5
#define C_OK      0x4fe0a4
#define C_ERR     0xff5470
#define C_WARN    0xe6c86e
#define C_BRIGHT  0xe9f9ff
#define FONT      "JetBrains Mono, DejaVu Sans Mono"
#define FONT_SYM  "JetBrains Mono, DejaVu Sans, WenQuanYi Zen Hei"

static const char *JOURS[] = { "dim", "lun", "mar", "mer", "jeu", "ven", "sam" };
static const char *MOIS[] = { "janv", "févr", "mars", "avr", "mai", "juin", "juil",
			      "août", "sept", "oct", "nov", "déc" };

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

static void glow_stroke(cairo_t *cr, uint32_t col, double lw, double strength)
{
	static const double widths[] = { 8, 4.5, 2 };
	for (int i = 0; i < 3; i++) {
		rgba(cr, col, 0.07 * strength * (i + 1));
		cairo_set_line_width(cr, lw + widths[i]);
		cairo_stroke_preserve(cr);
	}
	rgba(cr, col, 1);
	cairo_set_line_width(cr, lw);
	cairo_stroke(cr);
}

static PangoLayout *mk(cairo_t *cr, const char *family, double px, int weight, double ls_em, const char *s)
{
	PangoLayout *l = pango_cairo_create_layout(cr);
	PangoFontDescription *fd = pango_font_description_from_string(family);
	pango_font_description_set_absolute_size(fd, px * PANGO_SCALE);
	pango_font_description_set_weight(fd, weight);
	pango_layout_set_font_description(l, fd);
	pango_font_description_free(fd);
	if (ls_em) {
		PangoAttrList *al = pango_attr_list_new();
		pango_attr_list_insert(al, pango_attr_letter_spacing_new((int)(ls_em * px * PANGO_SCALE)));
		pango_layout_set_attributes(l, al);
		pango_attr_list_unref(al);
	}
	pango_layout_set_text(l, s, -1);
	return l;
}

/* Dessine un texte centré verticalement sur cy. align : 0 gauche, 1 centre, 2 droite.
 * Renvoie la largeur. maxw > 0 : coupe avec « … ». */
static double txt(cairo_t *cr, const char *family, double px, int weight, double ls, uint32_t col, double a,
		  double x, double cy, int align, double maxw, const char *s)
{
	PangoLayout *l = mk(cr, family, px, weight, ls, s);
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
	cairo_new_path(cr); /* sinon la forme suivante serait reliée au texte */
	g_object_unref(l);
	return w;
}

static double txt_w(cairo_t *cr, const char *family, double px, int weight, double ls, const char *s)
{
	PangoLayout *l = mk(cr, family, px, weight, ls, s);
	int w, h;
	pango_layout_get_pixel_size(l, &w, &h);
	g_object_unref(l);
	return w;
}

static void power_icon(cairo_t *cr, double cx, double cy, double r, uint32_t col, double a)
{
	cairo_new_path(cr);
	cairo_arc(cr, cx, cy, r, -M_PI / 2 + 0.75, -M_PI / 2 - 0.75 + 2 * M_PI);
	cairo_move_to(cr, cx, cy - r - 1.5);
	cairo_line_to(cr, cx, cy - r * 0.15);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	rgba(cr, col, a * 0.25);
	cairo_set_line_width(cr, 5);
	cairo_stroke_preserve(cr);
	rgba(cr, col, a);
	cairo_set_line_width(cr, 1.8);
	cairo_stroke(cr);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
}

/* symbole Bluetooth d'un seul trait (aucune police de Plume n'a la rune ᛒ) */
static void bt_icon(cairo_t *cr, double cx, double cy, double h, uint32_t col)
{
	double q = h / 4;
	cairo_new_path(cr);
	cairo_move_to(cr, cx - q, cy - q);
	cairo_line_to(cr, cx + q, cy + q);
	cairo_line_to(cr, cx, cy + 2 * q);
	cairo_line_to(cr, cx, cy - 2 * q);
	cairo_line_to(cr, cx + q, cy - q);
	cairo_line_to(cr, cx - q, cy + q);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	rgba(cr, col, 1);
	cairo_set_line_width(cr, 1.4);
	cairo_stroke(cr);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_MITER);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
}

/* quelqu'un écoute ou regarde : micro orange, caméra verte, écran partagé rouge ; dessiné vers la gauche depuis x,
 * renvoie la largeur */
#define CAPTE_L 21
static double capte_icons(cairo_t *cr, double x, double cy)
{
	double debut = x;
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	cairo_set_line_width(cr, 1.5);
	if (S.capte & CAPTE_ECRAN) { /* un écran, et une flèche qui en sort */
		double cx = (x -= CAPTE_L) + CAPTE_L / 2.0;
		rrect(cr, cx - 8, cy - 6, 16, 11, 2);
		cairo_move_to(cr, cx - 4, cy + 7.5);
		cairo_line_to(cr, cx + 4, cy + 7.5);
		cairo_move_to(cr, cx, cy + 2.5);
		cairo_line_to(cr, cx, cy - 3.5);
		cairo_move_to(cr, cx - 2.5, cy - 1);
		cairo_line_to(cr, cx, cy - 3.5);
		cairo_line_to(cr, cx + 2.5, cy - 1);
		rgba(cr, C_ERR, 1);
		cairo_stroke(cr);
	}
	if (S.capte & CAPTE_CAMERA) {
		double cx = (x -= CAPTE_L) + CAPTE_L / 2.0;
		rgba(cr, C_OK, 1);
		rrect(cr, cx - 8, cy - 5, 10.5, 10, 2.5);
		cairo_fill(cr);
		cairo_move_to(cr, cx + 4, cy - 1);
		cairo_line_to(cr, cx + 7.5, cy - 3.5);
		cairo_line_to(cr, cx + 7.5, cy + 3.5);
		cairo_line_to(cr, cx + 4, cy + 1);
		cairo_close_path(cr);
		cairo_fill_preserve(cr);
		cairo_stroke(cr);
	}
	if (S.capte & CAPTE_MICRO) {
		double cx = (x -= CAPTE_L) + CAPTE_L / 2.0;
		rgba(cr, 0xffb454, 1);
		rrect(cr, cx - 2.8, cy - 8, 5.6, 10, 2.8);
		cairo_fill(cr);
		cairo_new_path(cr);
		cairo_arc(cr, cx, cy - 1, 5.2, 0, M_PI);
		cairo_move_to(cr, cx, cy + 4.2);
		cairo_line_to(cr, cx, cy + 7.5);
		cairo_move_to(cr, cx - 3, cy + 7.5);
		cairo_line_to(cr, cx + 3, cy + 7.5);
		cairo_stroke(cr);
	}
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_MITER);
	return debut - x;
}

static void bracket(cairo_t *cr, double x, double y, double dx, double dy, double L)
{
	cairo_move_to(cr, x, y + dy * L);
	cairo_line_to(cr, x, y);
	cairo_line_to(cr, x + dx * L, y);
	glow_stroke(cr, C_CORNER, 1.5, 0.6);
}

/* =============================== BARRE =============================== */

/* segment de droite : dessine à gauche de *x et recule *x */
static void sep(cairo_t *cr, double *x, double cy)
{
	*x -= 10;
	rgba(cr, C_LINEDIM, 1);
	cairo_rectangle(cr, *x, cy - 7, 1, 14);
	cairo_fill(cr);
	*x -= 10;
}

static double seg_text(cairo_t *cr, double *x, double cy, uint32_t col, const char *s)
{
	double w = txt(cr, FONT_SYM, 12, PANGO_WEIGHT_NORMAL, 0.04, col, 1, *x, cy, 2, 0, s);
	*x -= w;
	return w;
}

static double seg_key(cairo_t *cr, double *x, double cy, const char *s)
{
	*x -= 6;
	double w = txt(cr, FONT, 10, PANGO_WEIGHT_SEMIBOLD, 0.2, C_LINE, 1, *x, cy, 2, 0, s);
	*x -= w;
	return w + 6;
}

/* force du wifi de 1 (faible) à 4, mêmes seuils que plume-wifi */
static int wifi_niveau(void)
{
	int f = S.wifi_dbm;
	return !f || f >= -60 ? 4 : f >= -67 ? 3 : f >= -75 ? 2 : 1;
}

void draw_bar(struct output *o, cairo_t *cr, int W, int H)
{
	double cy = H / 2.0;
	/* fond translucide + filet lumineux en bas */
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_rgba(cr, 2 / 255.0, 6 / 255.0, 11 / 255.0, 0.90);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, W, 0);
	cairo_pattern_add_color_stop_rgba(g, 0, ACC_RGB, 0.0);
	cairo_pattern_add_color_stop_rgba(g, 0.5, ACC_RGB, 0.55);
	cairo_pattern_add_color_stop_rgba(g, 1, ACC_RGB, 0.0);
	cairo_set_source(cr, g);
	cairo_rectangle(cr, 0, H - 1, W, 1);
	cairo_fill(cr);
	cairo_pattern_destroy(g);
	bracket(cr, 3.5, H - 3.5, 1, -1, 9);
	bracket(cr, W - 3.5, H - 3.5, -1, -1, 9);

	/* ◆ PLUME */
	double x = 16;
	double lw = txt(cr, FONT_SYM, 13, PANGO_WEIGHT_NORMAL, 0, C_LINE, 1, x, cy, 0, 0, "◆");
	double lw2 = txt(cr, FONT, 12, PANGO_WEIGHT_BOLD, 0.32, C_BRIGHT, 1, x + lw + 8, cy, 0, 0, "PLUME");
	o->zone[Z_MENU] = (struct rect){ x - 6, 0, lw + 8 + lw2 + 12, H };
	x += lw + 8 + lw2 + 20;

	/* bureaux de cet écran (tous si les noms ne correspondent pas) */
	bool match = false;
	for (int i = 0; i < S.nws; i++)
		if (o->name[0] && !strcmp(S.ws[i].output, o->name))
			match = true;
	for (int i = 0; i < MAX_WS; i++)
		o->hit_ws[i] = (struct rect){ 0 };
	for (int i = 0; i < S.nws; i++) {
		struct workspace *w = &S.ws[i];
		if (match && strcmp(w->output, o->name))
			continue;
		double tw = txt_w(cr, FONT, 11, PANGO_WEIGHT_BOLD, 0, w->name);
		double pw = tw + 16 < 24 ? 24 : tw + 16, ph = 20;
		rrect(cr, x, cy - ph / 2, pw, ph, 5);
		uint32_t tc;
		if (w->urgent) {
			rgba(cr, C_ERR, 1);
			cairo_fill(cr);
			tc = C_BG;
		} else if (w->focused) {
			rgba(cr, C_LINE, 0.25);
			cairo_set_line_width(cr, 4);
			cairo_stroke_preserve(cr);
			rgba(cr, C_LINE, 1);
			cairo_fill(cr);
			tc = C_BG;
		} else {
			rgba(cr, w->visible ? C_LINE : C_LINEDIM, 1);
			cairo_set_line_width(cr, 1);
			cairo_stroke(cr);
			tc = w->visible ? C_TEXT : C_MUTED;
		}
		txt(cr, FONT, 11, PANGO_WEIGHT_BOLD, 0, tc, 1, x + pw / 2, cy, 1, 0, w->name);
		o->hit_ws[i] = (struct rect){ x, 0, pw, H };
		x += pw + 6;
	}
	double left_end = x + 12;

	/* ----- côté droit, de droite à gauche ----- */
	double rx = W - 16;
	power_icon(cr, rx - 8, cy, 6.5, C_MUTED, 1);
	o->zone[Z_ETEINDRE] = (struct rect){ rx - 22, 0, 30, H };
	rx -= 16;
	sep(cr, &rx, cy);

	time_t now = time(NULL);
	struct tm tm;
	localtime_r(&now, &tm);
	char hm[8], day[32];
	snprintf(hm, sizeof hm, "%02d:%02d", tm.tm_hour, tm.tm_min);
	snprintf(day, sizeof day, "%s %d %s", JOURS[tm.tm_wday], tm.tm_mday, MOIS[tm.tm_mon]);
#ifdef PLUME_VOID
	double clock_end = rx + 4;
#endif
	double cw = txt(cr, FONT, 13, PANGO_WEIGHT_BOLD, 0.05, C_BRIGHT, 1, rx, cy, 2, 0, hm);
	rx -= cw + 10;
	rx -= txt(cr, FONT, 11, PANGO_WEIGHT_NORMAL, 0.08, C_MUTED, 1, rx, cy, 2, 0, day);
#ifdef PLUME_VOID
	o->zone[Z_HEURE] = (struct rect){ rx - 4, 0, clock_end - rx + 4, H };
#endif
	sep(cr, &rx, cy);

	char buf[48];
	if (S.bat >= 0) {
#ifdef PLUME_VOID
		double bat_fin = rx + 4;
#endif
		snprintf(buf, sizeof buf, "%s%d%%", S.charging ? "⚡" : "", S.bat);
		seg_text(cr, &rx, cy, S.bat <= 15 && !S.charging ? C_ERR : C_TEXT, buf);
		seg_key(cr, &rx, cy, "BAT");
#ifdef PLUME_VOID
		o->zone[Z_BATTERIE] = (struct rect){ rx - 4, 0, bat_fin - rx + 4, H };
#endif
		sep(cr, &rx, cy);
	}

	double vx0 = rx;
	if (S.vol >= 0) {
		if (S.muted)
			snprintf(buf, sizeof buf, "muet");
		else
			snprintf(buf, sizeof buf, "%d%%", S.vol);
		seg_text(cr, &rx, cy, S.muted ? C_MUTED : C_TEXT, buf);
		seg_key(cr, &rx, cy, "SON");
		o->zone[Z_SON] = (struct rect){ rx - 4, 0, vx0 - rx + 8, H };
		sep(cr, &rx, cy);
	} else {
		o->zone[Z_SON] = (struct rect){ 0 };
	}

	if (S.maj > 0 || S.maj_version[0]) {
		double mx0 = rx;
		if (S.maj > 0)
			snprintf(buf, sizeof buf, "⬆ %d", S.maj);
		else
			snprintf(buf, sizeof buf, "★ %s", S.maj_version);
		seg_text(cr, &rx, cy, C_CORNER, buf);
		seg_key(cr, &rx, cy, "MAJ");
		o->zone[Z_MAJ] = (struct rect){ rx - 4, 0, mx0 - rx + 8, H };
		sep(cr, &rx, cy);
	} else {
		o->zone[Z_MAJ] = (struct rect){ 0 };
	}

	if (S.bt) {
		double bx0 = rx;
		bt_icon(cr, rx - 4, cy, 14, C_TEXT);
		rx -= 8;
		seg_key(cr, &rx, cy, "BT");
		o->zone[Z_BT] = (struct rect){ rx - 4, 0, bx0 - rx + 8, H };
		sep(cr, &rx, cy);
	} else {
		o->zone[Z_BT] = (struct rect){ 0 };
	}

	double nx0 = rx;
	seg_text(cr, &rx, cy, S.online ? C_TEXT : C_ERR, S.online ? (S.wifi ? "WIFI" : "ETH") : "HORS LIGNE");
	rx -= 8;
	if (S.wifi && S.wifi_dbm) {
		/* orange puis rouge : trop faible, la connexion coupe */
		int f = S.wifi_dbm, lvl = wifi_niveau();
		for (int i = 3; i >= 0; i--) {
			double h = 4 + i * 3;
			cairo_rectangle(cr, rx - 3, cy + 6.5 - h, 3, h);
			rgba(cr, i >= lvl ? C_LINEDIM : lvl > 1 ? C_OK : f >= -80 ? 0xffb454 : C_ERR, i >= lvl ? 0.7 : 1);
			cairo_fill(cr);
			rx -= i ? 4.5 : 5;
		}
	} else {
		cairo_arc(cr, rx - 3, cy, 6, 0, 2 * M_PI);
		rgba(cr, S.online ? C_OK : C_ERR, 0.22);
		cairo_fill(cr);
		cairo_arc(cr, rx - 3, cy, 3, 0, 2 * M_PI);
		rgba(cr, S.online ? C_OK : C_ERR, 1);
		cairo_fill(cr);
		rx -= 6;
	}
	o->zone[Z_RESEAU] = (struct rect){ rx - 4, 0, nx0 - rx + 8, H };
	sep(cr, &rx, cy);

	snprintf(buf, sizeof buf, "%d%%", S.ram);
	seg_text(cr, &rx, cy, S.ram >= 90 ? C_ERR : C_TEXT, buf);
	seg_key(cr, &rx, cy, "RAM");
	sep(cr, &rx, cy);

	/* CPU : mini-graphe */
	snprintf(buf, sizeof buf, "%d%%", S.cpu);
	seg_text(cr, &rx, cy, S.cpu >= 90 ? C_ERR : C_TEXT, buf);
	rx -= 8;
	double gw = CPU_HIST * 3, gh = 14, gx = rx - gw, gy = cy + gh / 2;
	for (int i = 0; i < CPU_HIST; i++) {
		double v = S.cpu_hist[i] / 100.0, bh = v * gh < 1 ? 1 : v * gh;
		rgba(cr, v > 0.85 ? C_ERR : C_LINE, 0.35 + 0.65 * (i + 1) / CPU_HIST);
		cairo_rectangle(cr, gx + i * 3, gy - bh, 2, bh);
		cairo_fill(cr);
	}
	rx = gx;
	seg_key(cr, &rx, cy, "CPU");
	sep(cr, &rx, cy);

	if (S.kb[0]) {
		double kx0 = rx;
		seg_text(cr, &rx, cy, C_LINE, S.kb);
		o->zone[Z_CLAVIER] = (struct rect){ rx - 4, 0, kx0 - rx + 8, H };
		sep(cr, &rx, cy);
	}

	o->zone[Z_CAPTE] = (struct rect){ 0 };
	if (S.capte) {
		double w = capte_icons(cr, rx, cy);
		rx -= w;
		o->zone[Z_CAPTE] = (struct rect){ rx - 4, 0, w + 8, H };
		sep(cr, &rx, cy);
	}

	/* ----- centre : fenêtre active ----- */
	double avail = rx - left_end - 20;
	if (avail > 80 && (S.title[0] || S.focused_app[0])) {
		char up[64];
		size_t i = 0;
		for (; S.focused_app[i] && i + 1 < sizeof up; i++)
			up[i] = (S.focused_app[i] >= 'a' && S.focused_app[i] <= 'z') ? S.focused_app[i] - 32 : S.focused_app[i];
		up[i] = '\0';
		double aw = up[0] ? txt_w(cr, FONT, 10, PANGO_WEIGHT_SEMIBOLD, 0.2, up) + 12 : 0;
		double tw = txt_w(cr, FONT_SYM, 11.5, PANGO_WEIGHT_NORMAL, 0, S.title);
		if (tw > avail - aw)
			tw = avail - aw;
		double total = aw + tw, cx = W / 2.0;
		double sx = cx - total / 2;
		if (sx < left_end)
			sx = left_end;
		if (sx + total > rx - 20)
			sx = rx - 20 - total;
		if (up[0])
			txt(cr, FONT, 10, PANGO_WEIGHT_SEMIBOLD, 0.2, C_LINE, 1, sx, cy, 0, 0, up);
		txt(cr, FONT_SYM, 11.5, PANGO_WEIGHT_NORMAL, 0, C_MUTED, 1, sx + aw, cy, 0, tw + 1, S.title);
	}
}

/* =============================== DOCK ================================ */

#ifdef PLUME_VOID
/* ---- icônes du dock : logo Plume, sinon l'icône de l'appli (thème Papirus, hicolor…) ---- */
#define ICON_PX 160

static cairo_surface_t *load_icon(const char *path)
{
	size_t n = strlen(path);
	cairo_surface_t *s = NULL;
	if (n > 4 && !strcmp(path + n - 4, ".svg")) {
		RsvgHandle *h = rsvg_handle_new_from_file(path, NULL);
		if (!h)
			return NULL;
		s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, ICON_PX, ICON_PX);
		cairo_t *c = cairo_create(s);
		RsvgRectangle vp = { 0, 0, ICON_PX, ICON_PX };
		bool ok = rsvg_handle_render_document(h, c, &vp, NULL);
		cairo_destroy(c);
		g_object_unref(h);
		if (!ok) {
			cairo_surface_destroy(s);
			s = NULL;
		}
	} else if (n > 4 && !strcmp(path + n - 4, ".png")) {
		cairo_surface_t *src = cairo_image_surface_create_from_png(path);
		if (cairo_surface_status(src) == CAIRO_STATUS_SUCCESS) {
			int w = cairo_image_surface_get_width(src), hh = cairo_image_surface_get_height(src);
			s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, ICON_PX, ICON_PX);
			cairo_t *c = cairo_create(s);
			double k = (double)ICON_PX / (w > hh ? w : hh);
			cairo_translate(c, (ICON_PX - w * k) / 2, (ICON_PX - hh * k) / 2);
			cairo_scale(c, k, k);
			cairo_set_source_surface(c, src, 0, 0);
			cairo_pattern_set_filter(cairo_get_source(c), CAIRO_FILTER_GOOD);
			cairo_paint(c);
			cairo_destroy(c);
		}
		cairo_surface_destroy(src);
	}
	return s;
}

static bool find_theme_icon(const char *name, char *out, size_t cap)
{
	if (!name[0])
		return false;
	if (name[0] == '/') {
		snprintf(out, cap, "%s", name);
		return access(out, R_OK) == 0;
	}
	static const char *dirs[] = {
		"/usr/share/icons/Papirus/64x64/apps", "/usr/share/icons/Papirus/48x48/apps",
		"/usr/share/icons/hicolor/scalable/apps", "/usr/share/icons/hicolor/256x256/apps",
		"/usr/share/icons/hicolor/128x128/apps", "/usr/share/icons/hicolor/64x64/apps",
		"/usr/share/icons/hicolor/48x48/apps", "/usr/share/icons/Adwaita/scalable/apps",
		"/var/lib/flatpak/exports/share/icons/hicolor/scalable/apps",
		"/var/lib/flatpak/exports/share/icons/hicolor/128x128/apps", "/usr/share/pixmaps", NULL,
	};
	static const char *ext[] = { ".svg", ".png" };
	for (int d = 0; dirs[d]; d++)
		for (int e = 0; e < 2; e++) {
			snprintf(out, cap, "%s/%s%s", dirs[d], name, ext[e]);
			if (access(out, R_OK) == 0)
				return true;
		}
	return false;
}

/* *plume : logo de la famille Plume (carré arrondi avec une marge de 8 sur 128) */
static cairo_surface_t *app_icon(const struct app *a, bool *plume)
{
	static struct { char id[64]; cairo_surface_t *s; bool plume; } cache[MAX_APPS * 3];
	static int n;
	const char *key = a->app_id;
	*plume = false;
	if (!key[0] || a->power)
		return NULL;
	for (int i = 0; i < n; i++)
		if (!strcmp(cache[i].id, key)) {
			*plume = cache[i].plume;
			return cache[i].s;
		}
	if (n >= (int)(sizeof cache / sizeof cache[0]))
		return NULL;
	snprintf(cache[n].id, sizeof cache[0].id, "%s", key);
	char name[96], path[512];
	if (!strcmp(key, "@corbeille"))
		snprintf(name, sizeof name, "plume-corbeille");
	else if (!strcmp(key, "@corbeille-pleine"))
		snprintf(name, sizeof name, "plume-corbeille-pleine");
	else
		snprintf(name, sizeof name, "%s", key);
	snprintf(path, sizeof path, "/usr/share/icons/hicolor/scalable/apps/%s.svg", name);
	if (!strncmp(name, "plume-", 6) && access(path, R_OK) == 0) {
		cache[n].plume = true;
	} else {
		char lbl[48], cmd[256], ic[96] = "";
		desktop_info(key, lbl, cmd, ic);
		if (!find_theme_icon(ic[0] ? ic : key, path, sizeof path))
			path[0] = '\0';
	}
	cache[n].s = path[0] ? load_icon(path) : NULL;
	*plume = cache[n].plume;
	return cache[n++].s;
}

/* rebond pendant le lancement (comme sur Mac) : jusqu'à 3 s, ou dès que l'appli est ouverte */
static double bounce_off(struct app *a)
{
	if (a->bounce_t <= 0)
		return 0;
	double t = now_s() - a->bounce_t;
	if (t > 3.0 || app_is_running(a)) {
		a->bounce_t = 0;
		return 0;
	}
	return fabs(sin(t * M_PI * 2.2)) * 16 * (1 - t / 6);
}

/* ======================= DOCK (Plume Void, façon Mac) ======================= */

/* sans loupe : position du centre de chaque case (la loupe se règle sur ces positions fixes) */
static void dock_base(int W, double *cx, double *base_w)
{
	int seps = 0;
	for (int i = 0; i < S.napps; i++)
		seps += S.apps[i].separator_before;
	double bw = S.napps * DOCK_TILE + (S.napps - 1) * DOCK_GAP + seps * (DOCK_GAP + 1) + 2 * DOCK_PAD;
	double x = (W - bw) / 2.0 + DOCK_PAD;
	for (int i = 0; i < S.napps; i++) {
		if (S.apps[i].separator_before)
			x += DOCK_GAP + 1;
		cx[i] = x + DOCK_TILE / 2.0;
		x += DOCK_TILE + DOCK_GAP;
	}
	*base_w = bw;
}

#define TASK_MENU_W 54 /* ◆ */
#define TASK_VUE_W 42  /* vue d'ensemble */
#define TASK_TILE 46
#define TASK_ICON 30

void dock_layout(struct output *o, int W, int H, double *panel_x, double *panel_w)
{
	if (S.taches) { /* sur toute la largeur ; les cases rétrécissent quand il y a trop d'applis */
		double x = TASK_MENU_W + TASK_VUE_W + 6, y = H - TASK_H;
		double w = S.napps ? ((o->task_fin > 0 ? o->task_fin : W - 340) - x) / S.napps : 0;
		if (w > TASK_TILE) w = TASK_TILE;
		if (w < 8) w = 8;
		o->dock_panel = (struct rect){ 0, y, W, TASK_H };
		for (int i = 0; i < S.napps; i++)
			o->hit_app[i] = (struct rect){ x + i * w, y, w, TASK_H };
		if (panel_x) *panel_x = 0;
		if (panel_w) *panel_w = W;
		return;
	}
	double cx[MAX_APPS], base_w, sc[MAX_APPS], extra = 0;
	dock_base(W, cx, &base_w);
	for (int i = 0; i < S.napps; i++) {
		double s = 1;
		if (S.mag > 0 && S.mag_out == o && S.drag_app < 0) { /* loupe en vague autour de la souris */
			double d = (S.mag_x - cx[i]) / (DOCK_TILE * 1.3);
			s = 1 + DOCK_MAG * S.mag * exp(-d * d);
		}
		sc[i] = s;
		extra += DOCK_TILE * (s - 1);
	}
	/* comme sur Mac : le point sous la souris ne bouge pas, les voisines s'écartent de chaque côté */
	double shift = 0;
	if (S.mag > 0 && S.mag_out == o && S.drag_app < 0)
		for (int i = 0; i < S.napps; i++) {
			double cov = (S.mag_x - (cx[i] - DOCK_TILE / 2.0)) / DOCK_TILE;
			shift += DOCK_TILE * (sc[i] - 1) * (cov < 0 ? 0 : cov > 1 ? 1 : cov);
		}
	double pw = base_w + extra, px = (W - base_w) / 2.0 - shift;
	double py = H - DOCK_MARGIN - DOCK_PANEL_H;
	o->dock_panel = (struct rect){ px, py, pw, DOCK_PANEL_H };
	double x = px + DOCK_PAD;
	for (int i = 0; i < S.napps; i++) {
		if (S.apps[i].separator_before)
			x += DOCK_GAP + 1;
		double w = DOCK_TILE * sc[i];
		o->hit_app[i] = (struct rect){ x, py + DOCK_PAD + DOCK_TILE - w, w, w }; /* grandit vers le haut */
		x += w + DOCK_GAP;
	}
	if (panel_x) *panel_x = px;
	if (panel_w) *panel_w = pw;
}

/* une icône : logo, icône du thème, ou lettre dans une case (secours) */
static void dock_icon(cairo_t *cr, struct app *a, double tx, double ty, double tw, double hv, bool run, double alpha)
{
	bool plume;
	cairo_surface_t *ic = app_icon(a, &plume);
	cairo_push_group(cr);
	if (ic) {
		double full = plume ? tw * 128.0 / 112.0 : tw, off = plume ? tw * 8.0 / 112.0 : 0;
		cairo_save(cr);
		cairo_translate(cr, tx - off, ty - off);
		cairo_scale(cr, full / ICON_PX, full / ICON_PX);
		cairo_set_source_surface(cr, ic, 0, 0);
		cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
		cairo_paint(cr);
		cairo_restore(cr);
	} else {
		double sc = tw / DOCK_TILE;
		rrect(cr, tx, ty, tw, tw, 12 * sc);
		cairo_set_source_rgba(cr, ACC_RGB, 0.05 + 0.10 * hv + (run ? 0.04 : 0));
		cairo_fill_preserve(cr);
		rgba(cr, run || hv > 0.3 ? C_LINE : C_LINEDIM, run ? 0.7 : 1);
		cairo_set_line_width(cr, 1);
		cairo_stroke(cr);
		uint32_t gc = hv > 0.5 ? C_BRIGHT : run ? C_TEXT : C_LINE;
		if (a->power)
			power_icon(cr, tx + tw / 2, ty + tw / 2, tw * 0.2, hv > 0.5 ? C_ERR : C_MUTED, 1);
		else {
			bool ascii = (unsigned char)a->glyph[0] < 0x80;
			txt(cr, FONT_SYM, (ascii ? 17 : 22) * sc, ascii ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_NORMAL, 0, gc, 1,
			    tx + tw / 2, ty + tw / 2, 1, 0, a->glyph);
		}
	}
	if (a->mini_con) { /* fenêtre réduite : petite pastille jaune dans le coin */
		cairo_arc(cr, tx + tw - tw * 0.14, ty + tw - tw * 0.14, tw * 0.13, 0, 2 * M_PI);
		cairo_set_source_rgb(cr, 0.996, 0.737, 0.18);
		cairo_fill_preserve(cr);
		cairo_set_source_rgb(cr, 0.87, 0.63, 0.14);
		cairo_set_line_width(cr, 1);
		cairo_stroke(cr);
	}
	cairo_pop_group_to_source(cr);
	cairo_paint_with_alpha(cr, alpha);
}

/* info-bulle centrée sur cx, posée sur « bas » */
static void bulle(cairo_t *cr, int W, double cx, double bas, double al, const char *s)
{
	double lw = txt_w(cr, FONT, 12, PANGO_WEIGHT_SEMIBOLD, 0.08, s);
	if (lw > 360)
		lw = 360;
	double bw = lw + 24, bh = 26, bx = cx - bw / 2, by = bas - bh;
	if (bx + bw > W - 4) bx = W - 4 - bw;
	if (bx < 4) bx = 4;
	if (by < 2) by = 2;
	cairo_push_group(cr);
	rrect(cr, bx, by, bw, bh, 7);
	cairo_set_source_rgba(cr, 3 / 255.0, 8 / 255.0, 14 / 255.0, 0.96);
	cairo_fill_preserve(cr);
	glow_stroke(cr, C_LINE, 1, 0.8);
	txt(cr, FONT, 12, PANGO_WEIGHT_SEMIBOLD, 0.08, C_BRIGHT, 1, bx + bw / 2, by + bh / 2, 1, 360, s);
	cairo_pop_group_to_source(cr);
	cairo_paint_with_alpha(cr, al);
}

/* où une icône glissée irait (parmi les épinglées) : index de l'appli devant laquelle on l'insère */
int dock_insert_index(struct output *o)
{
	for (int i = 0; i < S.napps; i++) {
		struct app *a = &S.apps[i];
		if (a->extra || a->power || a->trash || i == S.drag_app)
			continue;
		struct rect t = o->hit_app[i];
		if (S.px < t.x + t.w / 2)
			return i;
	}
	return -1; /* à la fin des épinglées */
}

/* ---------- barre des tâches (style « Windows ») : tout sauf les applis ---------- */

static void croix(cairo_t *cr, double cx, double cy, double r, uint32_t col)
{
	cairo_move_to(cr, cx - r, cy - r);
	cairo_line_to(cr, cx + r, cy + r);
	cairo_move_to(cr, cx + r, cy - r);
	cairo_line_to(cr, cx - r, cy + r);
	rgba(cr, col, 1);
	cairo_set_line_width(cr, 1.8);
	cairo_stroke(cr);
}

static void reseau_icon(cairo_t *cr, double cx, double cy)
{
	cairo_new_path(cr);
	if (S.online && !S.wifi) { /* câble : un écran sur son pied */
		rrect(cr, cx - 8, cy - 7, 16, 11, 2);
		cairo_move_to(cr, cx, cy + 4);
		cairo_line_to(cr, cx, cy + 7.5);
		cairo_move_to(cr, cx - 4.5, cy + 7.5);
		cairo_line_to(cr, cx + 4.5, cy + 7.5);
		rgba(cr, C_TEXT, 1);
		cairo_set_line_width(cr, 1.6);
		cairo_stroke(cr);
		return;
	}
	int niveau = S.online ? wifi_niveau() : 0;
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_width(cr, 2);
	for (int i = 0; i < 4; i++) { /* le point, puis trois arcs */
		cairo_new_path(cr);
		if (i)
			cairo_arc(cr, cx, cy + 6, 1 + 4.2 * i, -0.76 * M_PI, -0.24 * M_PI);
		else
			cairo_arc(cr, cx, cy + 6, 0.8, 0, 2 * M_PI);
		rgba(cr, i < niveau ? C_TEXT : C_LINEDIM, 1);
		cairo_stroke(cr);
	}
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
	if (!S.online)
		croix(cr, cx + 7, cy + 4, 3, C_ERR);
}

static void son_icon(cairo_t *cr, double cx, double cy)
{
	uint32_t col = S.muted ? C_MUTED : C_TEXT;
	cairo_new_path(cr);
	cairo_move_to(cr, cx - 10, cy - 3);
	cairo_line_to(cr, cx - 6.5, cy - 3);
	cairo_line_to(cr, cx - 2, cy - 7);
	cairo_line_to(cr, cx - 2, cy + 7);
	cairo_line_to(cr, cx - 6.5, cy + 3);
	cairo_line_to(cr, cx - 10, cy + 3);
	cairo_close_path(cr);
	rgba(cr, col, 1);
	cairo_fill(cr);
	if (S.muted || !S.vol) {
		croix(cr, cx + 5, cy, 3, C_ERR);
		return;
	}
	for (int i = 0; i < 1 + (S.vol > 33) + (S.vol > 66); i++) {
		cairo_new_path(cr);
		cairo_arc(cr, cx - 1.5, cy, 4 + 3.4 * i, -M_PI / 4, M_PI / 4);
		rgba(cr, col, 1);
		cairo_set_line_width(cr, 1.6);
		cairo_stroke(cr);
	}
}

static void batterie_icon(cairo_t *cr, double cx, double cy)
{
	uint32_t col = S.bat <= 15 && !S.charging ? C_ERR : C_TEXT;
	rrect(cr, cx - 11, cy - 5.5, 19, 11, 3);
	rgba(cr, col, 0.9);
	cairo_set_line_width(cr, 1.4);
	cairo_stroke(cr);
	cairo_rectangle(cr, cx + 9, cy - 2, 2, 4);
	cairo_fill(cr);
	rrect(cr, cx - 9, cy - 3.5, 15 * (S.bat > 100 ? 100 : S.bat) / 100.0, 7, 1.5);
	rgba(cr, S.charging ? C_OK : col, 1);
	cairo_fill(cr);
	if (S.charging) { /* éclair */
		cairo_move_to(cr, cx + 0.5, cy - 7);
		cairo_line_to(cr, cx - 4.5, cy + 1);
		cairo_line_to(cr, cx - 1.5, cy + 1);
		cairo_line_to(cr, cx - 3, cy + 7);
		cairo_line_to(cr, cx + 2, cy - 1);
		cairo_line_to(cr, cx - 1, cy - 1);
		cairo_close_path(cr);
		rgba(cr, C_BG, 1);
		cairo_set_line_width(cr, 1.6);
		cairo_stroke_preserve(cr);
		rgba(cr, C_BRIGHT, 1);
		cairo_fill(cr);
	}
}

/* le nom d'un élément, pour son info-bulle : les icônes seules ne disent pas tout */
static const char *zone_nom(enum zone z, char *buf, size_t cap)
{
	static const char *jours[] = { "dimanche", "lundi", "mardi", "mercredi", "jeudi", "vendredi", "samedi" };
	static const char *mois[] = { "janvier", "février", "mars", "avril", "mai", "juin", "juillet", "août",
				      "septembre", "octobre", "novembre", "décembre" };
	static const char *signal[] = { "faible", "moyen", "bon", "très bon" };
	time_t t = time(NULL);
	struct tm tm;
	switch (z) {
	case Z_MENU:
		return "Toutes les applications";
	case Z_VUE:
		return "Vue d'ensemble : fenêtres et bureaux";
	case Z_MAJ:
		snprintf(buf, cap, S.maj > 1 ? "%d mises à jour" : "%d mise à jour", S.maj);
		return S.maj > 0 ? buf : "Nouvelle version";
	case Z_CLAVIER:
		snprintf(buf, cap, "Clavier : %s", S.kb);
		return buf;
	case Z_BT:
		return "Bluetooth";
	case Z_RESEAU:
		if (!S.online)
			return "Hors ligne";
		if (!S.wifi)
			return "Connecté par câble";
		snprintf(buf, cap, "Wifi : signal %s", signal[wifi_niveau() - 1]);
		return buf;
	case Z_SON:
		snprintf(buf, cap, "Son : %d %%", S.vol);
		return S.muted ? "Son coupé" : buf;
	case Z_BATTERIE:
		snprintf(buf, cap, "Batterie : %d %%%s", S.bat, S.charging ? ", en charge" : "");
		return buf;
	case Z_HEURE:
		localtime_r(&t, &tm);
		snprintf(buf, cap, "%s %d%s %s %d", jours[tm.tm_wday], tm.tm_mday, tm.tm_mday == 1 ? "er" : "", mois[tm.tm_mon],
			 tm.tm_year + 1900);
		return buf;
	case Z_ETEINDRE:
		return "Éteindre, redémarrer, se déconnecter";
	case Z_BUREAU:
		return "Afficher le bureau";
	case Z_CAPTE: {
		static const char *qui[] = { "", "Micro utilisé", "Caméra allumée", "Micro et caméra utilisés", "Écran partagé",
					     "Micro utilisé, écran partagé", "Caméra allumée, écran partagé",
					     "Micro et caméra utilisés, écran partagé" };
		return qui[S.capte & 7];
	}
	case Z_NB:
		break;
	}
	return "";
}

/* un élément de largeur w qui finit à *x ; renvoie son milieu */
static double element(struct output *o, cairo_t *cr, enum zone z, double *x, double w, double y)
{
	*x -= w;
	o->zone[z] = (struct rect){ *x, y, w, TASK_H };
	if (S.hover_zone == (int)z && S.ptr_surf && S.ptr_surf->out == o) {
		rrect(cr, *x + 2, y + 5, w - 4, TASK_H - 10, 6);
		cairo_set_source_rgba(cr, 1, 1, 1, 0.09);
		cairo_fill(cr);
	}
	return *x + w / 2;
}

static void draw_taches(struct output *o, cairo_t *cr, int W, int H)
{
	double y = H - TASK_H, cy = y + TASK_H / 2.0, x, c, w;
	char buf[48], date[16];
	memset(o->zone, 0, sizeof o->zone);
	memset(o->hit_ws, 0, sizeof o->hit_ws);
	/* comme la barre du haut : fond translucide, filet lumineux */
	cairo_rectangle(cr, 0, y, W, TASK_H);
	cairo_set_source_rgba(cr, 2 / 255.0, 6 / 255.0, 11 / 255.0, 0.92);
	cairo_fill(cr);
	cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, W, 0);
	cairo_pattern_add_color_stop_rgba(g, 0, ACC_RGB, 0.0);
	cairo_pattern_add_color_stop_rgba(g, 0.5, ACC_RGB, 0.55);
	cairo_pattern_add_color_stop_rgba(g, 1, ACC_RGB, 0.0);
	cairo_set_source(cr, g);
	cairo_rectangle(cr, 0, y, W, 1);
	cairo_fill(cr);
	cairo_pattern_destroy(g);

	/* à gauche : toutes les applications, vue d'ensemble (avec le numéro du bureau s'il y en a plusieurs) */
	x = TASK_MENU_W;
	c = element(o, cr, Z_MENU, &x, TASK_MENU_W, y);
	txt(cr, FONT_SYM, 24, PANGO_WEIGHT_NORMAL, 0, S.hover_zone == Z_MENU ? C_BRIGHT : C_LINE, 1, c, cy, 1, 0, "◆");
	x = TASK_MENU_W + TASK_VUE_W;
	c = element(o, cr, Z_VUE, &x, TASK_VUE_W, y);
	rgba(cr, C_MUTED, 1);
	cairo_set_line_width(cr, 1.4);
	rrect(cr, c - 5, cy - 9, 15, 12, 2);
	cairo_stroke(cr);
	rrect(cr, c - 10, cy - 4, 15, 12, 2);
	rgba(cr, C_BG, 1);
	cairo_fill_preserve(cr);
	rgba(cr, C_TEXT, 1);
	cairo_stroke(cr);
	for (int i = 0; i < S.nws && S.nws > 1; i++)
		if (S.ws[i].visible && (!o->name[0] || !strcmp(S.ws[i].output, o->name))) {
			txt(cr, FONT, 9, PANGO_WEIGHT_BOLD, 0, C_BRIGHT, 1, c - 2.5, cy + 2, 1, 0, S.ws[i].name);
			break;
		}

	/* à droite, en partant du bout : afficher le bureau, ⏻, heure et date, état */
	x = W;
	element(o, cr, Z_BUREAU, &x, 12, y);
	rgba(cr, S.hover_zone == Z_BUREAU ? C_LINE : C_LINEDIM, 1);
	cairo_rectangle(cr, x + 1, cy - 9, 1, 18);
	cairo_fill(cr);
	c = element(o, cr, Z_ETEINDRE, &x, 36, y);
	power_icon(cr, c, cy, 6.5, S.hover_zone == Z_ETEINDRE ? C_ERR : C_MUTED, 1);

	time_t now = time(NULL);
	struct tm tm;
	localtime_r(&now, &tm);
	strftime(buf, sizeof buf, "%H:%M", &tm);
	strftime(date, sizeof date, "%d/%m/%Y", &tm);
	c = element(o, cr, Z_HEURE, &x, txt_w(cr, FONT, 11, PANGO_WEIGHT_NORMAL, 0, date) + 18, y);
	txt(cr, FONT, 13, PANGO_WEIGHT_BOLD, 0.05, C_BRIGHT, 1, c, cy - 8, 1, 0, buf);
	txt(cr, FONT, 11, PANGO_WEIGHT_NORMAL, 0, C_MUTED, 1, c, cy + 9, 1, 0, date);

	if (S.bat >= 0) {
		snprintf(buf, sizeof buf, "%d%%", S.bat);
		w = txt_w(cr, FONT, 11.5, PANGO_WEIGHT_NORMAL, 0, buf);
		c = element(o, cr, Z_BATTERIE, &x, w + 44, y);
		batterie_icon(cr, x + 20, cy);
		txt(cr, FONT, 11.5, PANGO_WEIGHT_NORMAL, 0, S.bat <= 15 && !S.charging ? C_ERR : C_TEXT, 1, x + 36, cy, 0, 0, buf);
	}
	if (S.vol >= 0)
		son_icon(cr, element(o, cr, Z_SON, &x, 38, y), cy);
	reseau_icon(cr, element(o, cr, Z_RESEAU, &x, 38, y), cy);
	if (S.bt)
		bt_icon(cr, element(o, cr, Z_BT, &x, 30, y), cy, 16, C_TEXT);
	if (S.kb[0]) {
		w = txt_w(cr, FONT, 11.5, PANGO_WEIGHT_SEMIBOLD, 0, S.kb);
		c = element(o, cr, Z_CLAVIER, &x, w + 18, y);
		txt(cr, FONT, 11.5, PANGO_WEIGHT_SEMIBOLD, 0, C_TEXT, 1, c, cy, 1, 0, S.kb);
	}
	if (S.maj > 0 || S.maj_version[0]) {
		if (S.maj > 0)
			snprintf(buf, sizeof buf, "⬆ %d", S.maj);
		else
			snprintf(buf, sizeof buf, "★ %s", S.maj_version);
		w = txt_w(cr, FONT_SYM, 12, PANGO_WEIGHT_NORMAL, 0, buf);
		c = element(o, cr, Z_MAJ, &x, w + 18, y);
		txt(cr, FONT_SYM, 12, PANGO_WEIGHT_NORMAL, 0, C_CORNER, 1, c, cy, 1, 0, buf);
	}
	if (S.capte) {
		int n = !!(S.capte & CAPTE_MICRO) + !!(S.capte & CAPTE_CAMERA) + !!(S.capte & CAPTE_ECRAN);
		c = element(o, cr, Z_CAPTE, &x, n * CAPTE_L + 14, y);
		capte_icons(cr, c + n * CAPTE_L / 2.0, cy);
	}
	o->task_fin = x - 8;
}

void draw_dock(struct output *o, cairo_t *cr, int W, int H)
{
	cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

	if (S.taches)
		draw_taches(o, cr, W, H); /* d'abord : la place des applis dépend de ce qu'il y a à droite */
	double px, pw;
	dock_layout(o, W, H, &px, &pw);
	o->panel_w_drawn = pw;
	struct rect p = o->dock_panel;

	if (!S.taches) { /* panneau HUD */
		rrect(cr, p.x, p.y, p.w, p.h, 18);
		cairo_pattern_t *g = cairo_pattern_create_linear(0, p.y, 0, p.y + p.h);
		cairo_pattern_add_color_stop_rgba(g, 0, 8 / 255.0, 20 / 255.0, 30 / 255.0, 0.78);
		cairo_pattern_add_color_stop_rgba(g, 1, 3 / 255.0, 8 / 255.0, 14 / 255.0, 0.94);
		cairo_set_source(cr, g);
		cairo_fill_preserve(cr);
		cairo_pattern_destroy(g);
		glow_stroke(cr, C_LINE, 1.5, 0.9);
		bracket(cr, p.x + 5, p.y + 5, 1, 1, 18);
		bracket(cr, p.x + p.w - 5, p.y + p.h - 5, -1, -1, 18);
	}

	bool dragging = S.drag_app >= 0 && S.drag_outp == o;
	int ins = dragging && !S.drag_out ? dock_insert_index(o) : -2;
	for (int i = 0; i < S.napps; i++) {
		struct app *a = &S.apps[i];
		struct rect t = o->hit_app[i];
		if (a->separator_before) {
			rgba(cr, C_LINEDIM, 1);
			cairo_rectangle(cr, t.x - DOCK_GAP - 1, p.y + DOCK_PAD + 6, 1, DOCK_TILE - 12);
			cairo_fill(cr);
		}
		if (ins == i || (ins == -1 && i > 0 && !S.apps[i - 1].extra && !S.apps[i - 1].trash && !S.apps[i - 1].power &&
				 (a->extra || a->trash || a->power))) {
			/* là où l'icône glissée va se placer */
			rgba(cr, C_LINE, 1);
			if (S.taches)
				cairo_rectangle(cr, t.x - 1, p.y + 7, 2, p.h - 14);
			else
				cairo_rectangle(cr, t.x - DOCK_GAP / 2.0 - 1, p.y + DOCK_PAD, 2, DOCK_TILE);
			cairo_fill(cr);
		}
		if (dragging && i == S.drag_app)
			continue; /* dessinée sous la souris, plus bas */
		double hv = a->hover;
		double tw = t.w, tx = t.x, ty = t.y - bounce_off(a);
		bool run = app_is_running(a), foc = run && S.focused_app[0] && !strcasecmp(S.focused_app, a->app_id);
		if (S.taches) { /* l'icône au milieu de sa case, éclairée au survol et quand l'appli est devant */
			tw = t.w - 6 < TASK_ICON ? t.w - 6 : TASK_ICON;
			tx = t.x + (t.w - tw) / 2;
			ty = t.y + (t.h - tw) / 2 - 2 - bounce_off(a) * 0.35;
			rrect(cr, t.x + 2, t.y + 5, t.w - 4, t.h - 10, 6);
			cairo_set_source_rgba(cr, 1, 1, 1, 0.09 * hv + (foc ? 0.10 : 0));
			cairo_fill(cr);
		}
		if (i == S.drop_app) { /* un fichier glissé au-dessus : l'appli s'éclaire */
			rrect(cr, tx - 4, ty - 4, tw + 8, tw + 8, 14);
			cairo_set_source_rgba(cr, ACC_RGB, 0.30);
			cairo_fill_preserve(cr);
			glow_stroke(cr, C_LINE, 1.5, 1);
		}
		dock_icon(cr, a, tx, ty, tw, hv, run, 1);
		/* « ouvert » : un trait sous l'icône (barre des tâches), un point (dock) */
		if (run && S.taches) {
			double l = foc ? 18 : 7;
			rrect(cr, t.x + (t.w - l) / 2, p.y + p.h - 6, l, 3, 1.5);
			rgba(cr, foc ? C_LINE : C_MUTED, 1);
			cairo_fill(cr);
		} else if (run) {
			double dx = t.x + t.w / 2.0, dy = p.y + p.h - 7;
			cairo_arc(cr, dx, dy, foc ? 5 : 4, 0, 2 * M_PI);
			rgba(cr, foc ? C_OK : C_LINE, 0.25);
			cairo_fill(cr);
			cairo_arc(cr, dx, dy, foc ? 2.5 : 2, 0, 2 * M_PI);
			rgba(cr, foc ? C_OK : C_LINE, 1);
			cairo_fill(cr);
		}
	}
	/* l'icône qu'on glisse suit la souris ; tirée hors du dock, elle va disparaître */
	if (dragging && S.drag_app < S.napps) {
		struct app *a = &S.apps[S.drag_app];
		double tw = S.taches ? TASK_ICON * 1.2 : DOCK_TILE * 1.1;
		dock_icon(cr, a, S.px - tw / 2, S.py - tw / 2, tw, 1, false, S.drag_out ? 0.45 : 0.9);
		if (S.drag_out)
			txt(cr, FONT, 12, PANGO_WEIGHT_SEMIBOLD, 0.06, C_BRIGHT, 1, S.px, S.py - tw / 2 - 12, 1, 0,
			    S.taches ? "Détacher de la barre" : "Retirer du Dock");
	}

	if (M.open && M.out == o) {
		draw_menu(o, cr, W, H);
		return; /* pas d'info-bulle sous le menu */
	}
	/* info-bulle, au-dessus de l'icône agrandie */
	if (!dragging && S.hover_app >= 0 && S.hover_app < S.napps && S.apps[S.hover_app].hover > 0.2) {
		struct rect t = o->hit_app[S.hover_app];
		bulle(cr, W, t.x + t.w / 2.0, t.y - 14, S.apps[S.hover_app].hover, S.apps[S.hover_app].label);
	} else if (!dragging && S.hover_zone >= 0 && S.ptr_surf && S.ptr_surf->out == o) {
		char buf[64];
		struct rect t = o->zone[S.hover_zone];
		bulle(cr, W, t.x + t.w / 2.0, t.y - 14, 1, zone_nom(S.hover_zone, buf, sizeof buf));
	}
}
#endif

#ifndef PLUME_VOID
void dock_layout(struct output *o, int W, int H, double *panel_x, double *panel_w)
{
	int seps = 0;
	for (int i = 0; i < S.napps; i++)
		if (S.apps[i].separator_before)
			seps++;
	double pw = S.napps * DOCK_TILE + (S.napps - 1) * DOCK_GAP + seps * (DOCK_GAP + 1) + 2 * DOCK_PAD;
	double px = (W - pw) / 2.0;
	double py = H - DOCK_MARGIN - DOCK_PANEL_H;
	o->dock_panel = (struct rect){ px, py, pw, DOCK_PANEL_H };
	double x = px + DOCK_PAD;
	for (int i = 0; i < S.napps; i++) {
		if (S.apps[i].separator_before)
			x += DOCK_GAP + 1;
		o->hit_app[i] = (struct rect){ x, py + DOCK_PAD, DOCK_TILE, DOCK_TILE };
		x += DOCK_TILE + DOCK_GAP;
	}
	if (panel_x) *panel_x = px;
	if (panel_w) *panel_w = pw;
}

void draw_dock(struct output *o, cairo_t *cr, int W, int H)
{
	cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

	double px, pw;
	dock_layout(o, W, H, &px, &pw);
	struct rect p = o->dock_panel;

	/* panneau HUD */
	rrect(cr, p.x, p.y, p.w, p.h, 18);
	cairo_pattern_t *g = cairo_pattern_create_linear(0, p.y, 0, p.y + p.h);
	cairo_pattern_add_color_stop_rgba(g, 0, 8 / 255.0, 20 / 255.0, 30 / 255.0, 0.78);
	cairo_pattern_add_color_stop_rgba(g, 1, 3 / 255.0, 8 / 255.0, 14 / 255.0, 0.94);
	cairo_set_source(cr, g);
	cairo_fill_preserve(cr);
	cairo_pattern_destroy(g);
	glow_stroke(cr, C_LINE, 1.5, 0.9);
	bracket(cr, p.x + 5, p.y + 5, 1, 1, 18);
	bracket(cr, p.x + p.w - 5, p.y + p.h - 5, -1, -1, 18);

	for (int i = 0; i < S.napps; i++) {
		struct app *a = &S.apps[i];
		struct rect t = o->hit_app[i];
		if (a->separator_before) {
			rgba(cr, C_LINEDIM, 1);
			cairo_rectangle(cr, t.x - DOCK_GAP - 1, t.y + 6, 1, t.h - 12);
			cairo_fill(cr);
		}
		double hv = a->hover;
		double sc = 1 + 0.18 * hv, lift = 7 * hv;
		double tw = DOCK_TILE * sc;
		double tx = t.x + (DOCK_TILE - tw) / 2, ty = t.y + DOCK_TILE - tw - lift;
		bool run = app_is_running(a);

		rrect(cr, tx, ty, tw, tw, 12 * sc);
		cairo_set_source_rgba(cr, ACC_RGB, 0.05 + 0.10 * hv + (run ? 0.04 : 0));
		cairo_fill_preserve(cr);
		if (hv > 0.05)
			glow_stroke(cr, C_LINE, 1.2, hv);
		else {
			rgba(cr, run ? C_LINE : C_LINEDIM, run ? 0.7 : 1);
			cairo_set_line_width(cr, 1);
			cairo_stroke(cr);
		}
		uint32_t gc = hv > 0.5 ? C_BRIGHT : run ? C_TEXT : C_LINE;
		if (a->power)
			power_icon(cr, tx + tw / 2, ty + tw / 2, tw * 0.2, hv > 0.5 ? C_ERR : C_MUTED, 1);
		else {
			bool ascii = (unsigned char)a->glyph[0] < 0x80;
			txt(cr, FONT_SYM, (ascii ? 17 : 22) * sc, ascii ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_NORMAL,
			    0, gc, 1, tx + tw / 2, ty + tw / 2, 1, 0, a->glyph);
		}
		/* point « ouvert » */
		if (run) {
			bool foc = S.focused_app[0] && !strcasecmp(S.focused_app, a->app_id);
			double dx = t.x + DOCK_TILE / 2.0, dy = p.y + p.h - 7;
			cairo_arc(cr, dx, dy, foc ? 5 : 4, 0, 2 * M_PI);
			rgba(cr, foc ? C_OK : C_LINE, 0.25);
			cairo_fill(cr);
			cairo_arc(cr, dx, dy, foc ? 2.5 : 2, 0, 2 * M_PI);
			rgba(cr, foc ? C_OK : C_LINE, 1);
			cairo_fill(cr);
		}
	}

	/* info-bulle */
	if (S.hover_app >= 0 && S.hover_app < S.napps && S.apps[S.hover_app].hover > 0.2) {
		struct app *a = &S.apps[S.hover_app];
		struct rect t = o->hit_app[S.hover_app];
		double al = a->hover;
		double lw = txt_w(cr, FONT, 12, PANGO_WEIGHT_SEMIBOLD, 0.08, a->label);
		double bw = lw + 24, bh = 26, cx = t.x + DOCK_TILE / 2.0;
		double bx = cx - bw / 2, by = p.y - 16 - bh - 6 * al;
		if (bx < 4) bx = 4;
		if (bx + bw > W - 4) bx = W - 4 - bw;
		cairo_push_group(cr);
		rrect(cr, bx, by, bw, bh, 7);
		cairo_set_source_rgba(cr, 3 / 255.0, 8 / 255.0, 14 / 255.0, 0.96);
		cairo_fill_preserve(cr);
		glow_stroke(cr, C_LINE, 1, 0.8);
		cairo_move_to(cr, cx - 6, by + bh);
		cairo_line_to(cr, cx, by + bh + 6);
		cairo_line_to(cr, cx + 6, by + bh);
		cairo_close_path(cr);
		rgba(cr, C_LINE, 1);
		cairo_fill(cr);
		txt(cr, FONT, 12, PANGO_WEIGHT_SEMIBOLD, 0.08, C_BRIGHT, 1, bx + bw / 2, by + bh / 2, 1, 0, a->label);
		cairo_pop_group_to_source(cr);
		cairo_paint_with_alpha(cr, al);
	}
}

#endif /* !PLUME_VOID */

#ifdef PLUME_VOID
/* ======================= MENU DU CLIC DROIT (Mac) ======================= */

void draw_menu(struct output *o, cairo_t *cr, int W, int H)
{
	(void)H;
	if (M.app < 0 || M.app >= S.napps)
		return;
	const double fs = 12.5, ih = 30, sh = 9, pad = 6;
	double w = 210, h = 2 * pad;
	for (int i = 0; i < M.n; i++) {
		double tw = txt_w(cr, FONT_SYM, fs, PANGO_WEIGHT_NORMAL, 0, M.it[i].label) + 58;
		if (tw > w)
			w = tw;
		h += ih + (M.it[i].sep_before ? sh : 0);
	}
	if (w > 380)
		w = 380;
	struct rect t = o->hit_app[M.app];
	double x = t.x + t.w / 2.0 - w / 2, y = o->dock_panel.y - 14 - h;
	if (x < 8) x = 8;
	if (x + w > W - 8) x = W - 8 - w;
	if (y < 4) y = 4;

	/* fond et contour (style HUD de Plume) */
	rrect(cr, x, y, w, h, 10);
	cairo_set_source_rgba(cr, 3 / 255.0, 8 / 255.0, 14 / 255.0, 0.97);
	cairo_fill_preserve(cr);
	glow_stroke(cr, C_LINE, 1.2, 0.8);
	/* petite pointe vers l'icône */
	double cx = t.x + t.w / 2.0;
	cairo_move_to(cr, cx - 7, y + h);
	cairo_line_to(cr, cx, y + h + 7);
	cairo_line_to(cr, cx + 7, y + h);
	cairo_close_path(cr);
	rgba(cr, C_LINE, 1);
	cairo_fill(cr);

	double yy = y + pad;
	for (int i = 0; i < M.n; i++) {
		struct menu_item *it = &M.it[i];
		if (it->sep_before) {
			rgba(cr, C_LINEDIM, 1);
			cairo_rectangle(cr, x + 12, yy + sh / 2, w - 24, 1);
			cairo_fill(cr);
			yy += sh;
		}
		it->r = (struct rect){ x + 4, yy, w - 8, ih };
		bool hv = i == M.hover;
		if (hv) {
			rrect(cr, it->r.x, it->r.y + 1, it->r.w, it->r.h - 2, 6);
			cairo_set_source_rgba(cr, ACC_RGB, 0.22);
			cairo_fill(cr);
		}
		if (it->check)
			txt(cr, FONT_SYM, fs, PANGO_WEIGHT_BOLD, 0, C_OK, 1, x + 14, yy + ih / 2, 0, 0, "✓");
		uint32_t col = hv ? C_BRIGHT : it->act == M_FOCUS ? C_TEXT : C_TEXT;
		txt(cr, FONT_SYM, fs, it->act == M_FOCUS ? PANGO_WEIGHT_NORMAL : PANGO_WEIGHT_SEMIBOLD, 0, col, 1,
		    x + 34, yy + ih / 2, 0, w - 46, it->label);
		yy += ih;
	}
}
#endif

/* ============================ ALT + TAB ============================== */

#define AT_GAP 14
#define AT_PAD 24
#define AT_HEAD 50
#define AT_FOOT 36
#define AT_IN 10    /* marge dans une carte */
#define AT_TITLE 34 /* icône + titre, au-dessus de l'aperçu */

static void at_icon(cairo_t *cr, const struct at_win *w, double x, double y, double s, bool sel)
{
#ifdef PLUME_VOID
	struct app a = { 0 };
	snprintf(a.glyph, sizeof a.glyph, "%s", w->glyph);
	snprintf(a.app_id, sizeof a.app_id, "%s", w->app_id);
	dock_icon(cr, &a, x, y, s, sel ? 1 : 0, true, 1);
#else
	double k = s / DOCK_TILE;
	rrect(cr, x, y, s, s, 14 * k);
	cairo_set_source_rgba(cr, ACC_RGB, sel ? 0.16 : 0.07);
	cairo_fill_preserve(cr);
	rgba(cr, sel ? C_LINE : C_LINEDIM, 1);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	bool ascii = (unsigned char)w->glyph[0] < 0x80;
	txt(cr, FONT_SYM, (ascii ? 17 : 22) * k, ascii ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_NORMAL, 0,
	    sel ? C_BRIGHT : C_TEXT, 1, x + s / 2, y + s / 2, 1, 0, w->glyph);
#endif
}

/* l'aperçu d'une fenêtre dans un cadre, entier et centré ; à défaut son icône */
static void at_image(cairo_t *cr, const struct at_win *w, struct rect r, double rayon, bool sel)
{
	cairo_save(cr);
	rrect(cr, r.x, r.y, r.w, r.h, rayon);
	cairo_clip(cr);
	rgba(cr, C_BG, 0.85);
	cairo_paint(cr);
	cairo_surface_t *img = apercu_image(w->ap);
	if (img) {
		double iw = cairo_image_surface_get_width(img), ih = cairo_image_surface_get_height(img);
		double k = r.w / iw < r.h / ih ? r.w / iw : r.h / ih;
		cairo_translate(cr, r.x + (r.w - iw * k) / 2, r.y + (r.h - ih * k) / 2);
		cairo_scale(cr, k, k);
		cairo_set_source_surface(cr, img, 0, 0);
		cairo_paint(cr);
	} else {
		double s = (r.h < r.w ? r.h : r.w) * 0.45;
		at_icon(cr, w, r.x + (r.w - s) / 2, r.y + (r.h - s) / 2, s, sel);
	}
	cairo_restore(cr);
}

/* une carte : icône, titre, aperçu */
static void at_card(cairo_t *cr, const struct at_win *w, struct rect c, double th, bool sel)
{
	rrect(cr, c.x, c.y, c.w, c.h, 12);
	cairo_set_source_rgba(cr, ACC_RGB, sel ? 0.14 : 0.035);
	cairo_fill_preserve(cr);
	if (sel) {
		glow_stroke(cr, C_LINE, 1.6, 1);
		bracket(cr, c.x + 4, c.y + 4, 1, 1, 12);
		bracket(cr, c.x + c.w - 4, c.y + c.h - 4, -1, -1, 12);
	} else {
		rgba(cr, C_LINEDIM, 0.9);
		cairo_set_line_width(cr, 1);
		cairo_stroke(cr);
	}
	at_icon(cr, w, c.x + AT_IN, c.y + 7, 20, sel);
	txt(cr, FONT_SYM, 11, PANGO_WEIGHT_SEMIBOLD, 0, sel ? C_BRIGHT : C_TEXT, 1, c.x + AT_IN + 28, c.y + 17, 0,
	    c.w - 2 * AT_IN - 28 - (A.vue && sel ? 24 : 0), w->title[0] ? w->title : w->label);
	double ty = c.y + AT_TITLE;
	at_image(cr, w, (struct rect){ c.x + AT_IN, ty, c.w - 2 * AT_IN, th }, 6, sel);
	/* sur un autre bureau (ou réduite) : son numéro dans le coin */
	if (w->ws[0] && strcmp(w->ws, A.cur_ws)) {
		double bw = txt_w(cr, FONT, 10, PANGO_WEIGHT_BOLD, 0.04, w->ws) + 12;
		rrect(cr, c.x + c.w - bw - AT_IN - 4, ty + 4, bw, 18, 5);
		rgba(cr, C_BG, 0.9);
		cairo_fill_preserve(cr);
		rgba(cr, C_LINEDIM, 1);
		cairo_set_line_width(cr, 1);
		cairo_stroke(cr);
		txt(cr, FONT, 10, PANGO_WEIGHT_BOLD, 0.04, C_LINE, 1, c.x + c.w - AT_IN - 4 - bw / 2, ty + 13, 1, 0, w->ws);
	}
}

/* les cartes à la suite, ligne par ligne, chacune à la forme de sa fenêtre ; elles rétrécissent
 * jusqu'à tenir dans maxw × maxh. Rend la hauteur d'un aperçu. */
static double at_layout(double base, double maxw, double maxh, double *cw, double *rw, int *row, int *rows, double *widest)
{
	for (double th = base;; th *= 0.88) {
		double k = th / AT_TH;
		int n = 0;
		*widest = 0;
		rw[0] = -AT_GAP;
		for (int i = 0; i < A.n; i++) {
			double tw = A.w[i].ratio * th;
			if (tw < AT_TW_MIN * k) tw = AT_TW_MIN * k;
			if (tw > AT_TW_MAX * k) tw = AT_TW_MAX * k;
			cw[i] = tw + 2 * AT_IN;
			if (rw[n] > 0 && rw[n] + AT_GAP + cw[i] > maxw)
				rw[++n] = -AT_GAP;
			row[i] = n;
			rw[n] += AT_GAP + cw[i];
			if (rw[n] > *widest) *widest = rw[n];
		}
		*rows = n + 1;
		if (*rows * (AT_TITLE + th + AT_IN) + n * AT_GAP <= maxh || th < 50)
			return th;
	}
}

/* ------------------------------ vue d'ensemble ------------------------------ */
#define VUE_HAUT 22    /* au-dessus des bureaux */
#define VUE_BUREAU 100 /* hauteur d'un bureau en petit */
#define VUE_NOM 24     /* son nom, dessous */
#define VUE_AIDE 44

static void draw_vue(cairo_t *cr, int W, int H)
{
	rgba(cr, C_BG, 0.95); /* le bureau derrière se devine à peine */
	cairo_paint(cr);

	/* les bureaux en petit, avec leurs fenêtres à leur place */
	double bh = VUE_BUREAU, bw = bh * W / H, gap = 18, tot = A.nd * bw + (A.nd - 1) * gap;
	if (tot > W - 80) {
		double k = (W - 80) / tot;
		bh *= k; bw *= k; gap *= k; tot *= k;
	}
	double x = (W - tot) / 2;
	for (int d = 0; d < A.nd; d++, x += bw + gap) {
		bool neuf = !A.d[d].name[0], ici = !neuf && !strcmp(A.d[d].name, A.cur_ws), vise = d == A.dvise;
		struct rect r = { x, VUE_HAUT, bw, bh };
		A.d[d].r = (struct rect){ x, VUE_HAUT, bw, bh + VUE_NOM };
		rrect(cr, r.x, r.y, r.w, r.h, 8);
		cairo_set_source_rgba(cr, ACC_RGB, vise ? 0.24 : neuf ? 0.03 : 0.08);
		cairo_fill(cr);
		cairo_save(cr);
		rrect(cr, r.x, r.y, r.w, r.h, 8);
		cairo_clip(cr);
		for (int i = A.n - 1; i >= 0 && !neuf; i--) { /* la plus récente par-dessus */
			const struct at_win *w = &A.w[i];
			if (strcmp(w->ws, A.d[d].name) || (A.glisse && i == A.appui))
				continue;
			at_image(cr, w, (struct rect){ r.x + w->place.x * r.w, r.y + w->place.y * r.h,
						       w->place.w * r.w, w->place.h * r.h }, 2, false);
		}
		cairo_restore(cr);
		if (neuf)
			txt(cr, FONT, 26, PANGO_WEIGHT_NORMAL, 0, vise ? C_BRIGHT : C_MUTED, 1, r.x + r.w / 2, r.y + r.h / 2, 1, 0, "+");
		rrect(cr, r.x, r.y, r.w, r.h, 8);
		if (ici || vise) {
			glow_stroke(cr, vise ? C_BRIGHT : C_LINE, 1.6, 1);
		} else {
			rgba(cr, C_LINEDIM, 0.9);
			cairo_set_line_width(cr, 1);
			cairo_stroke(cr);
		}
		char nom[48];
		if (neuf)
			snprintf(nom, sizeof nom, "Nouveau");
		else
			snprintf(nom, sizeof nom, "Bureau %s", A.d[d].name);
		txt(cr, FONT_SYM, 11, ici ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_NORMAL, 0.04, ici || vise ? C_BRIGHT : C_MUTED, 1,
		    r.x + r.w / 2, r.y + r.h + VUE_NOM / 2.0 + 1, 1, bw + gap, nom);
	}
	double haut = VUE_HAUT + bh + VUE_NOM + 12;
	rgba(cr, C_LINEDIM, 0.7);
	cairo_rectangle(cr, 40, haut, W - 80, 1);
	cairo_fill(cr);

	/* les fenêtres : les mêmes cartes que Alt + Tab, en plus grand */
	double y0 = haut + 18, place = H - VUE_AIDE - y0;
	if (A.n > 0) {
		double cw[AT_MAX], rw[AT_MAX], widest;
		int row[AT_MAX], rows;
		double th = at_layout(AT_TH * 1.7, W - 80, place, cw, rw, row, &rows, &widest);
		double ch = AT_TITLE + th + AT_IN, cx = 0;
		y0 += (place - rows * ch - (rows - 1) * AT_GAP) / 2;
		for (int i = 0; i < A.n; i++) {
			cx = i && row[i] == row[i - 1] ? cx + cw[i - 1] + AT_GAP : (W - rw[row[i]]) / 2;
			struct rect c = { cx, y0 + row[i] * (ch + AT_GAP), cw[i], ch };
			A.hit[i] = c;
			bool tiree = A.glisse && i == A.appui;
			if (tiree)
				cairo_push_group(cr);
			at_card(cr, &A.w[i], c, th, i == A.sel);
			if (i == A.sel && !A.glisse) { /* la croix pour fermer */
				struct rect f = vue_croix(c);
				bool sur = A.mx >= f.x && A.mx <= f.x + f.w && A.my >= f.y && A.my <= f.y + f.h;
				double mx = f.x + f.w / 2, my = f.y + f.h / 2;
				cairo_arc(cr, mx, my, 9, 0, 2 * M_PI);
				rgba(cr, C_ERR, sur ? 1 : 0.55);
				cairo_fill(cr);
				rgba(cr, C_BG, 1);
				cairo_set_line_width(cr, 1.8);
				cairo_move_to(cr, mx - 3.4, my - 3.4);
				cairo_line_to(cr, mx + 3.4, my + 3.4);
				cairo_move_to(cr, mx + 3.4, my - 3.4);
				cairo_line_to(cr, mx - 3.4, my + 3.4);
				cairo_stroke(cr);
			}
			if (tiree) {
				cairo_pop_group_to_source(cr);
				cairo_paint_with_alpha(cr, 0.3);
			}
		}
	} else {
		txt(cr, FONT_SYM, 16, PANGO_WEIGHT_SEMIBOLD, 0.02, C_MUTED, 1, W / 2.0, y0 + place / 2, 1, 0,
		    "Aucune fenêtre ouverte");
	}
	txt(cr, FONT_SYM, 11, PANGO_WEIGHT_NORMAL, 0.04, C_MUTED, 1, W / 2.0, H - VUE_AIDE / 2.0, 1, W - 40,
	    A.glisse ? "Lâche la fenêtre sur un bureau, en haut"
		     : "Clic ou Entrée  y aller   ·   glisser vers un bureau  déplacer   ·   Suppr  fermer   ·   Échap  quitter");

	/* la fenêtre glissée suit la souris */
	if (A.glisse && A.appui >= 0 && A.appui < A.n) {
		const struct at_win *w = &A.w[A.appui];
		double lh = 92, lw = lh * (w->ratio > 2 ? 2 : w->ratio < 0.8 ? 0.8 : w->ratio);
		struct rect r = { A.mx - lw / 2, A.my - lh / 2, lw, lh };
		at_image(cr, w, r, 6, true);
		rrect(cr, r.x, r.y, r.w, r.h, 6);
		glow_stroke(cr, C_LINE, 1.6, 1);
	}
}

void draw_alttab(cairo_t *cr, int W, int H)
{
	cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	if (!A.shown || (A.n <= 0 && !A.vue)) /* Alt + Tab tapé vite : rien à l'écran */
		return;
	double al = (now_s() - A.t_shown) / 0.12;
	if (al > 1) al = 1;
	cairo_push_group(cr);
	if (A.vue) {
		draw_vue(cr, W, H);
		cairo_pop_group_to_source(cr);
		cairo_paint_with_alpha(cr, al);
		return;
	}

	/* écran un peu assombri, comme sous Windows */
	cairo_set_source_rgba(cr, 2 / 255.0, 6 / 255.0, 11 / 255.0, 0.38);
	cairo_paint(cr);

	/* trop de fenêtres pour l'écran : aperçus plus petits */
	double cw[AT_MAX], rw[AT_MAX], widest;
	int row[AT_MAX], rows;
	double th = at_layout(AT_TH, W - 2 * AT_PAD - 40, H - 40 - AT_HEAD - AT_FOOT - AT_PAD, cw, rw, row, &rows, &widest);
	double pw = widest + 2 * AT_PAD;
	if (pw < 720) pw = 720; /* la ligne d'aide tient en entier */
	double ph = AT_HEAD + rows * (AT_TITLE + th + AT_IN) + (rows - 1) * AT_GAP + AT_FOOT + AT_PAD;
	double ch = AT_TITLE + th + AT_IN;
	double px = (W - pw) / 2, py = (H - ph) / 2;
	if (py < 8) py = 8;

	/* panneau HUD */
	rrect(cr, px, py, pw, ph, 18);
	cairo_pattern_t *g = cairo_pattern_create_linear(0, py, 0, py + ph);
	cairo_pattern_add_color_stop_rgba(g, 0, 8 / 255.0, 20 / 255.0, 30 / 255.0, 0.93);
	cairo_pattern_add_color_stop_rgba(g, 1, 3 / 255.0, 8 / 255.0, 14 / 255.0, 0.97);
	cairo_set_source(cr, g);
	cairo_fill_preserve(cr);
	cairo_pattern_destroy(g);
	glow_stroke(cr, C_LINE, 1.5, 0.9);
	bracket(cr, px + 6, py + 6, 1, 1, 22);
	bracket(cr, px + pw - 6, py + ph - 6, -1, -1, 22);

	/* en-tête : le titre complet de la fenêtre choisie */
	const struct at_win *cur = &A.w[A.sel];
	double hy = py + AT_HEAD / 2.0 + 4;
	double tw = txt(cr, FONT, 11, PANGO_WEIGHT_BOLD, 0.18, C_LINE, 1, px + AT_PAD, hy, 0, 0, "◆ FENÊTRES");
	char nb[32];
	snprintf(nb, sizeof nb, "%d/%d", A.sel + 1, A.n);
	double nw = txt(cr, FONT, 11, PANGO_WEIGHT_NORMAL, 0.08, C_MUTED, 1, px + pw - AT_PAD, hy, 2, 0, nb);
	txt(cr, FONT_SYM, 13, PANGO_WEIGHT_SEMIBOLD, 0.02, C_BRIGHT, 1, px + AT_PAD + tw + 18, hy, 0,
	    pw - 2 * AT_PAD - tw - nw - 36, cur->title[0] ? cur->title : cur->label);
	rgba(cr, C_LINEDIM, 0.8);
	cairo_rectangle(cr, px + AT_PAD, py + AT_HEAD - 2, pw - 2 * AT_PAD, 1);
	cairo_fill(cr);

	/* les cartes, centrées ligne par ligne */
	double gy = py + AT_HEAD + 12, x = 0;
	for (int i = 0; i < A.n; i++) {
		x = i && row[i] == row[i - 1] ? x + cw[i - 1] + AT_GAP : (W - rw[row[i]]) / 2;
		double y = gy + row[i] * (ch + AT_GAP);
		A.hit[i] = (struct rect){ x, y, cw[i], ch };
		at_card(cr, &A.w[i], A.hit[i], th, i == A.sel);
	}

	/* aide */
	txt(cr, FONT_SYM, 11, PANGO_WEIGHT_NORMAL, 0.04, C_MUTED, 1, px + pw / 2, py + ph - AT_FOOT / 2.0 - 4, 1,
	    pw - 2 * AT_PAD, "Tab / ← →  choisir   ·   Suppr  fermer   ·   Échap  annuler   ·   lâcher Alt  y aller");

	cairo_pop_group_to_source(cr);
	cairo_paint_with_alpha(cr, al);
}
