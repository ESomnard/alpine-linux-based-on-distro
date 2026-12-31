/*
 * plume-connect — fenêtre de Plume Connect (Wayland + cairo + pango, style de Plume).
 *
 * Appareils     : les appareils associés (en ligne ou non, batterie), leur envoyer des fichiers ou
 *                 le presse-papier ; les appareils à proximité, à associer par un code à 6 chiffres.
 * Notifications : celles du téléphone.
 * Fichiers      : envois (fichiers glissés dans la fenêtre, ou choisis) et fichiers reçus.
 *
 * Fermer la fenêtre ne quitte pas : Plume Connect reste en arrière-plan (notifications, presse-papier,
 * fichiers). Relancer plume-connect fait revenir la fenêtre ; Ctrl+Q quitte pour de bon.
 *
 *   plume-connect            ouvre la fenêtre (ou la fait revenir)
 *   plume-connect --fond     démarre en arrière-plan, sans fenêtre (ouverture de session)
 *   plume-connect --quitter  arrête celui qui tourne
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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-cursor.h>
#include <xkbcommon/xkbcommon.h>

#include "xdg-shell-client-protocol.h"
#include "theme.h"
#include "fenetre.h"
#include "connect.h"

#define FONT "Inter, DejaVu Sans"
#define HEADER_H 64.0
#define NAV_W 196.0
#define TB_H 58.0

#define C_FOND 0x050a10
#define C_ENTETE 0x08131d
#define C_ACCENT C_LINE
#define C_TEXTE 0xffffff
#define C_DOUX 0x9fc3d6
#define C_TERNE 0x6f8fa2
#define C_OK 0x5fd38d
#define C_ERREUR 0xff6b6b
#define C_ATTENTION 0xf0c15a

enum { P_APPAREILS, P_NOTIFS, P_FICHIERS, NP };
enum { DL_AUCUN, DL_IP };

struct buffer { struct wl_buffer *wl; void *data; size_t size; cairo_surface_t *cs; int w, h; bool busy; };
struct rect { double x, y, w, h; };

#define MAX_ZONES 600
enum { Z_NAV, Z_PAIR, Z_FICHIERS, Z_DOSSIER, Z_PP, Z_OUBLIER, Z_ASSOCIER, Z_ACTUALISER, Z_ADRESSE, Z_AUTO,
       Z_ANNULER, Z_VIDER, Z_OUVRIR_RECUS, Z_OUVRIR_FICHIER, Z_NOTIF_X, Z_NOTIFS_VIDER, Z_OUI, Z_NON,
       Z_FERMER_DLG, Z_AJOUTER_IP };
static struct { struct rect r; int action, n; char id[17]; } Z[MAX_ZONES];
static int NZ;

static struct {
	struct wl_display *display;
	struct wl_compositor *compositor;
	struct wl_shm *shm;
	struct wl_seat *seat;
	struct wl_pointer *pointer;
	struct wl_keyboard *keyboard;
	struct xdg_wm_base *wm_base;
	struct wl_data_device_manager *ddm;
	struct wl_data_device *dd;
	struct wl_data_offer *offre;
	bool offre_fichiers;
	struct wl_surface *surface;       /* NULL : fenêtre cachée (Plume Connect tourne en arrière-plan) */
	struct xdg_surface *xdg_surface;
	struct xdg_toplevel *toplevel;
	struct wl_callback *frame_cb;
	struct buffer buffers[2];
	int width, height;
	bool configured, dirty, running, survol_depot;
	struct xkb_context *xkb;
	struct xkb_keymap *keymap;
	struct xkb_state *xkb_state;
	double px, py;
	int page;
	double scroll[NP], content_h[NP];
	char sel[17];                     /* appareil associé choisi */
	int dlg;
	char saisie[128];
	char oublier[17];                 /* 2e clic sur Oublier pour confirmer */
	int instance;                     /* socket : un 2e lancement fait revenir la fenêtre */
} A = { .instance = -1 };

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

/* paragraphe sur plusieurs lignes (haut en y), lignes au plus (0 : toutes) ; renvoie sa hauteur */
static double paragraphe(cairo_t *cr, const char *s, double px, double x, double y, double w, uint32_t col, double a,
			 int lignes)
{
	PangoLayout *l = pango_cairo_create_layout(cr);
	PangoFontDescription *fd = pango_font_description_from_string(FONT);
	pango_font_description_set_absolute_size(fd, px * PANGO_SCALE);
	pango_layout_set_font_description(l, fd);
	pango_font_description_free(fd);
	pango_layout_set_width(l, (int)(w * PANGO_SCALE));
	pango_layout_set_wrap(l, PANGO_WRAP_WORD_CHAR);
	if (lignes > 0) {
		pango_layout_set_height(l, -lignes);
		pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
	}
	pango_layout_set_text(l, s, -1);
	int lw, h;
	pango_layout_get_pixel_size(l, &lw, &h);
	cairo_move_to(cr, x, y);
	rgba(cr, col, a);
	pango_cairo_show_layout(cr, l);
	cairo_new_path(cr);
	g_object_unref(l);
	return h;
}

static bool dans(struct rect r, double x, double y)
{
	return r.w > 0 && x >= r.x && x <= r.x + r.w && y >= r.y && y <= r.y + r.h;
}

static void zone(struct rect r, int action, int n, const char *id)
{
	if (NZ >= MAX_ZONES)
		return;
	Z[NZ].r = r;
	Z[NZ].action = action;
	Z[NZ].n = n;
	snprintf(Z[NZ].id, sizeof Z[0].id, "%s", id ? id : "");
	NZ++;
}

static double largeur_texte(cairo_t *cr, const char *s, double px)
{
	PangoLayout *l = pango_cairo_create_layout(cr);
	PangoFontDescription *fd = pango_font_description_from_string(FONT);
	pango_font_description_set_absolute_size(fd, px * PANGO_SCALE);
	pango_layout_set_font_description(l, fd);
	pango_font_description_free(fd);
	pango_layout_set_text(l, s, -1);
	int w, h;
	pango_layout_get_pixel_size(l, &w, &h);
	g_object_unref(l);
	return w;
}

/* bouton ; x = bord gauche (ou droit si droite) ; renvoie son rectangle (vide si inactif) */
static struct rect bouton(cairo_t *cr, const char *s, double x, double cy, bool droite, bool actif, bool principal,
			  int action, int n, const char *id)
{
	double w = largeur_texte(cr, s, 13) + 28;
	struct rect r = { droite ? x - w : x, cy - 16, w, 32 };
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
	if (actif)
		zone(r, action, n, id);
	return actif ? r : (struct rect){ r.x, r.y, r.w, 0 };
}

/* interrupteur (réglage) : renvoie sa largeur */
static double interrupteur(cairo_t *cr, double x, double cy, bool on, const char *s, int action)
{
	struct rect r = { x, cy - 12, 44, 24 };
	rrect(cr, r.x, r.y, r.w, r.h, 12);
	if (on)
		rgba(cr, C_ACCENT, 0.55);
	else
		cairo_set_source_rgba(cr, 1, 1, 1, 0.1);
	cairo_fill(cr);
	cairo_arc(cr, on ? r.x + r.w - 12 : r.x + 12, cy, 8, 0, 2 * M_PI);
	cairo_set_source_rgba(cr, 1, 1, 1, on ? 1 : 0.6);
	cairo_fill(cr);
	double w = texte(cr, s, 13.5, PANGO_WEIGHT_NORMAL, x + 56, cy, C_TEXTE, 0.9, 0, false);
	zone((struct rect){ x, cy - 14, 56 + w, 28 }, action, 0, NULL);
	return 56 + w;
}

static void barre(cairo_t *cr, double x, double y, double w, double frac, uint32_t col)
{
	rrect(cr, x, y, w, 6, 3);
	cairo_set_source_rgba(cr, 1, 1, 1, 0.08);
	cairo_fill(cr);
	if (frac > 0) {
		rrect(cr, x, y, fmax(6, w * fmin(1, frac)), 6, 3);
		rgba(cr, col, 0.9);
		cairo_fill(cr);
	}
}

static void lancer(const char *cmd)
{
	pid_t p = fork();
	if (p == 0) {
		setsid();
		if (fork() == 0) {
			int nul = open("/dev/null", O_RDWR);
			if (nul >= 0)
				dup2(nul, 0), dup2(nul, 1), dup2(nul, 2);
			execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
			_exit(127);
		}
		_exit(0);
	}
	if (p > 0)
		waitpid(p, NULL, 0);
}

static void guillemets(const char *s, char *out, size_t cap)
{
	size_t k = 0;
	out[k++] = '\'';
	for (; *s && k + 6 < cap; s++) {
		if (*s == '\'') {
			memcpy(out + k, "'\\''", 4);
			k += 4;
		} else {
			out[k++] = *s;
		}
	}
	out[k++] = '\'';
	out[k] = '\0';
}

static void ouvrir(const char *chemin)
{
	char q[2200], c[2300];
	guillemets(chemin, q, sizeof q);
	snprintf(c, sizeof c, "exec xdg-open %s", q);
	lancer(c);
}

static void debit_texte(double o_s, char *buf, int cap)
{
	char t[32];
	format_octets(o_s, t, sizeof t);
	snprintf(buf, cap, "%s/s", t);
}

static void duree_texte(double s, char *buf, int cap)
{
	if (s < 60)
		snprintf(buf, cap, "à l'instant");
	else if (s < 3600)
		snprintf(buf, cap, "il y a %.0f min", floor(s / 60));
	else if (s < 86400)
		snprintf(buf, cap, "il y a %.0f h", floor(s / 3600));
	else
		snprintf(buf, cap, "il y a %.0f j", floor(s / 86400));
}

/* ------------------------------------------------------------- page Appareils */

static const struct appareil *pair_choisi(void)
{
	for (int i = 0; i < C.npairs; i++)
		if (!strcmp(C.pairs[i].id, A.sel))
			return &C.pairs[i];
	return NULL;
}

/* un téléphone (ou un PC) dans un rond ; couleur selon la présence */
static void icone_appareil(cairo_t *cr, double cx, double cy, uint32_t col, bool pc)
{
	cairo_arc(cr, cx, cy, 17, 0, 2 * M_PI);
	rgba(cr, col, 0.14);
	cairo_fill_preserve(cr);
	rgba(cr, col, 0.6);
	cairo_set_line_width(cr, 1.2);
	cairo_stroke(cr);
	rgba(cr, col, 1);
	cairo_set_line_width(cr, 1.6);
	if (pc) {
		rrect(cr, cx - 8, cy - 6, 16, 11, 2);
		cairo_stroke(cr);
		cairo_move_to(cr, cx - 4, cy + 9);
		cairo_line_to(cr, cx + 4, cy + 9);
		cairo_stroke(cr);
	} else {
		rrect(cr, cx - 5.5, cy - 9, 11, 18, 2.5);
		cairo_stroke(cr);
		cairo_move_to(cr, cx - 1.5, cy + 6);
		cairo_line_to(cr, cx + 1.5, cy + 6);
		cairo_stroke(cr);
	}
}

/* petite pile : niveau 0..100 */
static double pile(cairo_t *cr, double x, double cy, int niveau, bool charge)
{
	uint32_t col = charge ? C_OK : niveau <= 15 ? C_ERREUR : C_DOUX;
	rrect(cr, x, cy - 5.5, 20, 11, 2);
	rgba(cr, col, 0.9);
	cairo_set_line_width(cr, 1.2);
	cairo_stroke(cr);
	cairo_rectangle(cr, x + 20.5, cy - 2.5, 2, 5);
	cairo_fill(cr);
	cairo_rectangle(cr, x + 2, cy - 3.5, 16 * fmin(1, fmax(0, niveau / 100.0)), 7);
	cairo_fill(cr);
	char t[24];
	snprintf(t, sizeof t, "%d %%%s", niveau, charge ? " ⚡" : "");
	return 28 + texte(cr, t, 12, PANGO_WEIGHT_MEDIUM, x + 28, cy, col, 1, 0, false);
}

static double section(cairo_t *cr, const char *t, double x, double y)
{
	texte(cr, t, 15, PANGO_WEIGHT_BOLD, x, y + 14, C_ACCENT, 1, 0, false);
	return y + 36;
}

static void dessiner_page_appareils(cairo_t *cr, double x0, double top, double W, double H)
{
	(void)H;
	double x = x0 + 24, w = W - x - 24;
	double y = top - A.scroll[P_APPAREILS];
	double t = coeur_horloge();
	char s[400];

	y = section(cr, "Mes appareils", x, y);
	if (!C.npairs)
		y += paragraphe(cr, "Aucun appareil associé. Ouvre Plume Connect sur le téléphone (connecté au même wifi) : "
			       "il apparaît ci-dessous, dans « À proximité ». Clique sur « Associer », puis vérifie que le "
			       "même code s'affiche des deux côtés.", 13, x, y, w, C_DOUX, 1, 0) + 18;
	for (int i = 0; i < C.npairs; i++) {
		const struct appareil *a = &C.pairs[i];
		bool choisi = !strcmp(a->id, A.sel);
		double h = choisi ? 108 : 60;
		struct rect r = { x, y, w, h };
		bool survol = dans((struct rect){ x, y, w, 60 }, A.px, A.py) && A.py > top;
		rrect(cr, r.x, r.y, r.w, r.h, 10);
		rgba(cr, C_ACCENT, choisi ? 0.14 : survol ? 0.08 : 0.035);
		cairo_fill_preserve(cr);
		rgba(cr, C_ACCENT, choisi ? 0.7 : 0.15);
		cairo_set_line_width(cr, 1);
		cairo_stroke(cr);
		bool en_ligne = a->presence == PR_EN_LIGNE;
		uint32_t col = en_ligne ? C_OK : a->presence == PR_OUBLIE ? C_ATTENTION : C_TERNE;
		icone_appareil(cr, x + 30, y + 30, col, false);
		double droite = x + w - 16;
		if (en_ligne && a->batterie >= 0) {
			pile(cr, droite - 82, y + 30, a->batterie, a->charge);
			droite -= 92;
		}
		texte(cr, a->nom, 14.5, PANGO_WEIGHT_SEMIBOLD, x + 60, y + 20, C_TEXTE, 1, droite - x - 70, false);
		char quand[40];
		if (en_ligne)
			snprintf(s, sizeof s, "● En ligne · %s", a->hote);
		else if (a->presence == PR_OUBLIE)
			snprintf(s, sizeof s, "Ne reconnaît plus ce PC : oublie-le, puis associe-le à nouveau");
		else if (a->presence == PR_INCONNU || a->verif)
			snprintf(s, sizeof s, "Recherche…");
		else if (a->vu > 0) {
			duree_texte(t - a->vu, quand, sizeof quand);
			snprintf(s, sizeof s, "Hors ligne · vu %s", quand);
		} else
			snprintf(s, sizeof s, "Hors ligne · ouvre Plume Connect sur %s", a->nom);
		texte(cr, s, 12, PANGO_WEIGHT_NORMAL, x + 60, y + 41, col == C_TERNE ? C_DOUX : col, 1, droite - x - 70, false);
		zone((struct rect){ x, y, w, 60 }, Z_PAIR, 0, a->id);
		if (choisi) {
			double by = y + 84, bx = x + 60;
			struct rect b = bouton(cr, "Fichiers…", bx, by, false, en_ligne, true, Z_FICHIERS, 0, a->id);
			bx += (b.w ? b.w : largeur_texte(cr, "Fichiers…", 13) + 28) + 10;
			b = bouton(cr, "Dossier…", bx, by, false, en_ligne, false, Z_DOSSIER, 0, a->id);
			bx += (b.w ? b.w : largeur_texte(cr, "Dossier…", 13) + 28) + 10;
			bouton(cr, "Envoyer le presse-papier", bx, by, false, en_ligne, false, Z_PP, 0, a->id);
			bool confirmer = !strcmp(A.oublier, a->id);
			bouton(cr, confirmer ? "Oublier : sûr ?" : "Oublier", x + w - 16, by, true, true, confirmer, Z_OUBLIER,
			       0, a->id);
		}
		y += h + 8;
	}

	/* à proximité : vus sur le réseau et pas encore associés */
	y += 10;
	y = section(cr, "À proximité", x, y);
	int n = 0;
	for (int i = 0; i < C.nvus; i++) {
		const struct vu *v = &C.vus[i];
		if (coeur_associe(v->id, v->fp))
			continue;
		n++;
		struct rect r = { x, y, w, 56 };
		rrect(cr, r.x, r.y, r.w, r.h, 10);
		rgba(cr, C_ACCENT, 0.035);
		cairo_fill_preserve(cr);
		rgba(cr, C_ACCENT, 0.15);
		cairo_set_line_width(cr, 1);
		cairo_stroke(cr);
		icone_appareil(cr, x + 30, y + 28, C_ACCENT, false);
		struct rect b = bouton(cr, "Associer", x + w - 16, y + 28, true, true, true, Z_ASSOCIER, 0, v->id);
		texte(cr, v->nom, 14.5, PANGO_WEIGHT_SEMIBOLD, x + 60, y + 19, C_TEXTE, 1, b.x - x - 80, false);
		snprintf(s, sizeof s, "%s · pas encore associé", v->hote);
		texte(cr, s, 12, PANGO_WEIGHT_NORMAL, x + 60, y + 39, C_DOUX, 1, b.x - x - 80, false);
		y += 64;
	}
	if (!n)
		y += paragraphe(cr, C.decouverte_ok ? "Personne d'autre pour l'instant. Si le téléphone n'apparaît pas tout "
			       "seul (VPN, autre réseau…), ajoute-le par son adresse IP (bouton en haut à droite)."
						    : "Découverte impossible (port UDP 47831 pris) : ajoute les appareils par "
						      "leur adresse IP.", 13, x, y, w, C_DOUX, 1, 0) + 14;

	/* réglage et ce PC */
	y += 14;
	y = section(cr, "Réglages", x, y);
	interrupteur(cr, x, y + 12, C.auto_presse_papier, "Envoyer tout seul ce que je copie sur ce PC aux appareils en ligne",
		     Z_AUTO);
	y += 34;
	if (!C.presse_papier_ok)
		y += paragraphe(cr, "Presse-papier indisponible : wl-clipboard est-il installé ?", 12, x, y, w, C_ATTENTION,
				1, 0) + 8;
	y += 10;
	char ips[300];
	coeur_adresses(ips, sizeof ips);
	for (char *p = ips; (p = strchr(p, ',')); p++)
		*p = ' ';
	snprintf(s, sizeof s, "Ce PC : « %s » · %s · empreinte %.16s…", C.moi.nom, ips[0] ? ips : "pas de réseau", C.moi.fp);
	texte(cr, s, 12, PANGO_WEIGHT_NORMAL, x, y + 8, C_TERNE, 1, w, false);
	y += 24;
	if (C.erreur[0])
		y += paragraphe(cr, C.erreur, 12.5, x, y, w, C_ERREUR, 1, 0) + 8;
	y += paragraphe(cr, "Fermer la fenêtre ne quitte pas : Plume Connect reste en arrière-plan pour recevoir "
		       "notifications, presse-papier et fichiers. Ctrl+Q le quitte pour de bon.", 12, x, y, w, C_TERNE, 1, 0);
	A.content_h[P_APPAREILS] = y + A.scroll[P_APPAREILS] - top + 20;
}

/* ---------------------------------------------------------- page Notifications */

static void dessiner_page_notifs(cairo_t *cr, double x0, double top, double W, double H)
{
	double x = x0 + 24, w = W - x - 24;
	double y = top - A.scroll[P_NOTIFS];
	if (!C.nnotifs) {
		y += paragraphe(cr, "Aucune notification. Celles du téléphone s'affichent ici et dans le coin de l'écran. "
			       "Sur le téléphone, Plume Connect doit avoir l'accès aux notifications (il le demande au "
			       "premier lancement).", 13, x, y + 4, w, C_DOUX, 1, 0) + 10;
	}
	time_t maintenant = time(NULL);
	struct tm auj;
	localtime_r(&maintenant, &auj);
	for (int i = 0; i < C.nnotifs; i++) {
		const struct notif *n = &C.notifs[i];
		double h = n->texte[0] ? 86 : 58;
		if (y + h > -20 && y < H + 20) {
			rrect(cr, x, y, w, h, 10);
			rgba(cr, C_ACCENT, 0.035);
			cairo_fill_preserve(cr);
			rgba(cr, C_ACCENT, 0.15);
			cairo_set_line_width(cr, 1);
			cairo_stroke(cr);
			struct rect b = bouton(cr, "✕", x + w - 12, y + 22, true, true, false, Z_NOTIF_X, i, NULL);
			char quand[40] = "";
			if (n->quand > 0) {
				time_t q = n->quand / 1000;
				struct tm tm;
				localtime_r(&q, &tm);
				strftime(quand, sizeof quand,
					 tm.tm_yday == auj.tm_yday && tm.tm_year == auj.tm_year ? "%H:%M" : "%d/%m %H:%M", &tm);
			}
			char en[300];
			snprintf(en, sizeof en, "%s%s%s%s%s", n->app[0] ? n->app : "", n->app[0] ? " · " : "", n->de,
				 quand[0] ? " · " : "", quand);
			texte(cr, en, 11.5, PANGO_WEIGHT_MEDIUM, x + 18, y + 16, C_ACCENT, 1, b.x - x - 30, false);
			texte(cr, n->titre[0] ? n->titre : "(sans titre)", 14, PANGO_WEIGHT_SEMIBOLD, x + 18, y + 38, C_TEXTE, 1,
			      b.x - x - 30, false);
			if (n->texte[0])
				paragraphe(cr, n->texte, 12.5, x + 18, y + 50, w - 36, C_DOUX, 1, 2);
		}
		y += h + 8;
	}
	A.content_h[P_NOTIFS] = y + A.scroll[P_NOTIFS] - top + 20;
}

/* -------------------------------------------------------------- page Fichiers */

static void dessiner_envoi(cairo_t *cr, const struct envoi *e, double x, double y, double w)
{
	double cy = y + 18;
	uint32_t col = e->etat == E_ERREUR ? C_ERREUR : e->etat == E_FINI ? C_OK : C_ACCENT;
	double bx = x + w;
	if (e->etat == E_ATTENTE || e->etat == E_COURS) {
		struct rect r = bouton(cr, "✕", x + w, cy + 6, true, true, false, Z_ANNULER, e->num, NULL);
		bx = r.x - 12;
	}
	char t1[32], t2[32], info[600];
	format_octets(e->taille, t2, sizeof t2);
	double tw = texte(cr, t2, 12, PANGO_WEIGHT_NORMAL, bx, cy, C_DOUX, 1, 0, true);
	texte(cr, e->nom, 13.5, PANGO_WEIGHT_MEDIUM, x, cy, C_TEXTE, e->etat == E_ANNULE ? 0.5 : 1, bx - x - tw - 16, false);
	double frac = e->taille > 0 ? (double)e->envoye / e->taille : e->etat == E_FINI;
	barre(cr, x, y + 32, bx - x, frac, col);
	switch (e->etat) {
	case E_ATTENTE:
		snprintf(info, sizeof info, "Pour « %s » · en attente", e->dest_nom);
		break;
	case E_COURS: {
		format_octets(e->envoye, t1, sizeof t1);
		double dt = coeur_horloge() - e->debut;
		char d[64] = "";
		if (e->debut > 0 && dt > 1 && e->envoye > e->depart) {
			double v = (e->envoye - e->depart) / dt;
			debit_texte(v, d, sizeof d);
			double reste = (e->taille - e->envoye) / v;
			char r[40] = "";
			if (reste >= 3600)
				snprintf(r, sizeof r, " · %.0f h %02.0f restantes", floor(reste / 3600), fmod(reste / 60, 60));
			else if (reste >= 60)
				snprintf(r, sizeof r, " · %.0f min restantes", ceil(reste / 60));
			else if (reste > 0)
				snprintf(r, sizeof r, " · %.0f s restantes", ceil(reste));
			strncat(d, r, sizeof d - strlen(d) - 1);
		}
		snprintf(info, sizeof info, "Pour « %s » · %s / %s%s%s · %s", e->dest_nom, t1, t2, d[0] ? " · " : "", d, e->phase);
		break;
	}
	default:
		snprintf(info, sizeof info, "%s", e->resultat[0] ? e->resultat : e->etat == E_ANNULE ? "Annulé" : "");
		break;
	}
	texte(cr, info, 12, PANGO_WEIGHT_NORMAL, x, y + 52, e->etat == E_ERREUR ? C_ERREUR : C_DOUX, 1, w, false);
}

static void dessiner_reception(cairo_t *cr, const struct reception *rc, int i, double x, double y, double w)
{
	double cy = y + 18, bx = x + w;
	if (rc->fini) {
		struct rect b = bouton(cr, "Ouvrir", x + w, cy + 6, true, true, false, Z_OUVRIR_FICHIER, i, NULL);
		bx = b.x - 12;
	}
	char a[32], b[32], info[1400];
	format_octets(rc->total, b, sizeof b);
	double tw = texte(cr, b, 12, PANGO_WEIGHT_NORMAL, bx, cy, C_DOUX, 1, 0, true);
	texte(cr, rc->nom, 13.5, PANGO_WEIGHT_MEDIUM, x, cy, C_TEXTE, 1, bx - x - tw - 16, false);
	barre(cr, x, y + 32, bx - x, rc->total ? (double)rc->recu / rc->total : rc->fini,
	      rc->erreur[0] ? C_ERREUR : rc->fini ? C_OK : C_ACCENT);
	format_octets(rc->recu, a, sizeof a);
	if (rc->fini)
		snprintf(info, sizeof info, "De « %s » · vérifié ✓ · %s", rc->de, rc->chemin);
	else if (rc->verif)
		snprintf(info, sizeof info, "De « %s » · vérification de la partie déjà reçue…", rc->de);
	else if (rc->erreur[0])
		snprintf(info, sizeof info, "De « %s » · %s / %s · %s", rc->de, a, b, rc->erreur);
	else {
		char d[32] = "";
		double dt = rc->maj - rc->debut;
		if (dt > 1)
			debit_texte(rc->recu / dt, d, sizeof d);
		snprintf(info, sizeof info, "De « %s » · %s / %s%s%s", rc->de, a, b, d[0] ? " · " : "", d);
	}
	texte(cr, info, 12, PANGO_WEIGHT_NORMAL, x, y + 52, rc->erreur[0] ? C_ERREUR : C_DOUX, 1, w, false);
}

static void dessiner_page_fichiers(cairo_t *cr, double x0, double top, double W, double H)
{
	double x = x0 + 24, w = W - x - 24;
	double y = top - A.scroll[P_FICHIERS];
	const struct appareil *a = pair_choisi();
	bool ok = a && a->presence == PR_EN_LIGNE;

	/* zone de dépôt */
	struct rect d = { x, y, w, 120 };
	double tirets[] = { 7, 5 };
	rrect(cr, d.x, d.y, d.w, d.h, 14);
	rgba(cr, C_ACCENT, A.survol_depot ? 0.16 : 0.04);
	cairo_fill_preserve(cr);
	cairo_set_dash(cr, tirets, 2, 0);
	rgba(cr, C_ACCENT, A.survol_depot ? 1 : ok ? 0.55 : 0.25);
	cairo_set_line_width(cr, 1.4);
	cairo_stroke(cr);
	cairo_set_dash(cr, NULL, 0, 0);
	char t[300];
	if (ok)
		snprintf(t, sizeof t, "Glisse ici des fichiers ou des dossiers pour « %s »", a->nom);
	else if (a)
		snprintf(t, sizeof t, "« %s » n'est pas en ligne", a->nom);
	else
		snprintf(t, sizeof t, C.npairs ? "Choisis d'abord un appareil (page Appareils)" : "Associe d'abord un appareil (page Appareils)");
	texte(cr, t, 15, PANGO_WEIGHT_MEDIUM, x + w / 2 - largeur_texte(cr, t, 15) / 2, y + 38, C_TEXTE, ok ? 1 : 0.55, 0, false);
	double bw1 = largeur_texte(cr, "Fichiers…", 13) + 28, bw2 = largeur_texte(cr, "Dossier…", 13) + 28;
	double bx = x + w / 2 - (bw1 + bw2 + 10) / 2;
	bouton(cr, "Fichiers…", bx, y + 82, false, ok, true, Z_FICHIERS, 0, a ? a->id : NULL);
	bouton(cr, "Dossier…", bx + bw1 + 10, y + 82, false, ok, false, Z_DOSSIER, 0, a ? a->id : NULL);
	y += 120 + 28;

	if (C.nenv) {
		y = section(cr, "Envoyés", x, y) + 6;
		for (int i = C.nenv - 1; i >= 0; i--) {
			if (y > -80 && y < H + 10)
				dessiner_envoi(cr, &C.env[i], x, y, w);
			y += 74;
		}
		y += 6;
	}
	y = section(cr, "Reçus", x, y) + 6;
	snprintf(t, sizeof t, "Les fichiers reçus arrivent dans %s", C.recus);
	if (!C.fichiers_ok)
		snprintf(t, sizeof t, "Réception de fichiers impossible : le port %d est déjà pris.", PC_PORT_FICHIERS);
	y += paragraphe(cr, t, 12.5, x, y, w, C.fichiers_ok ? C_DOUX : C_ERREUR, 1, 0) + 12;
	if (!C.nrec)
		y += paragraphe(cr, "Rien reçu depuis le démarrage de Plume Connect.", 13, x, y, w, C_TERNE, 1, 0) + 10;
	for (int i = 0; i < C.nrec; i++, y += 74)
		if (y > -80 && y < H + 10)
			dessiner_reception(cr, &C.rec[i], i, x, y, w);
	A.content_h[P_FICHIERS] = y + A.scroll[P_FICHIERS] - top + 20;
}

/* --------------------------------------------------------- boîtes de dialogue */

static void carte(cairo_t *cr, double W, double H, double w, double h, double *x, double *y)
{
	cairo_set_source_rgba(cr, 0, 0, 0, 0.6);
	cairo_paint(cr);
	*x = (W - w) / 2;
	*y = (H - h) / 2;
	rrect(cr, *x, *y, w, h, 14);
	rgba(cr, 0x0b1824, 1);
	cairo_fill_preserve(cr);
	rgba(cr, C_ACCENT, 0.6);
	cairo_set_line_width(cr, 1.2);
	cairo_stroke(cr);
}

static bool dessiner_dialogue(cairo_t *cr, double W, double H)
{
	double x, y, w = fmin(540, W - 40);
	char t[300];
	if (C.dlg.type == D_DEMANDE || C.dlg.type == D_CODE) {
		bool demande = C.dlg.type == D_DEMANDE;
		carte(cr, W, H, w, 290, &x, &y);
		snprintf(t, sizeof t, demande ? "Associer « %s » ?" : "Associer « %s »", C.dlg.nom);
		texte(cr, t, 18, PANGO_WEIGHT_BOLD, x + 24, y + 34, C_TEXTE, 1, w - 48, false);
		snprintf(t, sizeof t, demande ? "Vérifie que « %s » affiche exactement le même code :"
					      : "Un code s'affiche sur « %s ». Vérifie qu'il est identique :", C.dlg.nom);
		paragraphe(cr, t, 13, x + 24, y + 58, w - 48, C_DOUX, 1, 0);
		double tw = largeur_texte(cr, C.dlg.code, 44);
		texte(cr, C.dlg.code, 44, PANGO_WEIGHT_BOLD, x + w / 2 - tw / 2, y + 132, C_ACCENT, 1, 0, false);
		paragraphe(cr, "S'ils sont différents, refuse : quelqu'un essaie peut-être de se faire passer pour cet appareil.",
			   12, x + 24, y + 176, w - 48, C_TERNE, 1, 0);
		struct rect o = bouton(cr, demande ? "Les codes sont identiques" : "Identiques", x + w - 24, y + 254, true,
				       true, true, Z_OUI, 0, NULL);
		bouton(cr, demande ? "Refuser" : "Codes différents", o.x - 10, y + 254, true, true, false, Z_NON, 0, NULL);
		return true;
	}
	if (C.dlg.type == D_ATTENTE) {
		carte(cr, W, H, w, 140, &x, &y);
		snprintf(t, sizeof t, "En attente de « %s »…", C.dlg.nom);
		texte(cr, t, 17, PANGO_WEIGHT_BOLD, x + 24, y + 40, C_TEXTE, 1, w - 48, false);
		paragraphe(cr, "Accepte l'association sur l'autre appareil (les codes doivent être identiques).", 13, x + 24,
			   y + 70, w - 48, C_DOUX, 1, 0);
		return true;
	}
	if (A.dlg == DL_IP) {
		carte(cr, W, H, w, 210, &x, &y);
		texte(cr, "Ajouter un appareil par son adresse", 18, PANGO_WEIGHT_BOLD, x + 24, y + 34, C_TEXTE, 1, w - 48, false);
		paragraphe(cr, "Quand il n'apparaît pas tout seul (VPN, autre réseau…) : son adresse IP, affichée dans "
			       "l'appli du téléphone.", 12.5, x + 24, y + 56, w - 48, C_DOUX, 1, 0);
		rrect(cr, x + 24, y + 100, w - 48, 38, 8);
		cairo_set_source_rgba(cr, 1, 1, 1, 0.07);
		cairo_fill_preserve(cr);
		rgba(cr, C_ACCENT, 0.9);
		cairo_set_line_width(cr, 1);
		cairo_stroke(cr);
		snprintf(t, sizeof t, "%s▏", A.saisie);
		texte(cr, A.saisie[0] ? t : "192.168.1.…▏", 14, PANGO_WEIGHT_NORMAL, x + 36, y + 119, C_TEXTE,
		      A.saisie[0] ? 1 : 0.4, w - 70, false);
		struct rect o = bouton(cr, "Ajouter", x + w - 24, y + 174, true, A.saisie[0] != 0, true, Z_AJOUTER_IP, 0, NULL);
		bouton(cr, "Annuler", (o.w ? o.x : x + w - 100) - 10, y + 174, true, true, false, Z_FERMER_DLG, 0, NULL);
		return true;
	}
	return false;
}

/* ------------------------------------------------------------------ l'écran */

static void icone_nav(cairo_t *cr, int i, double x, double cy, uint32_t col)
{
	rgba(cr, col, 1);
	cairo_set_line_width(cr, 1.8);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	if (i == P_APPAREILS) {       /* un téléphone et un écran */
		rrect(cr, x, cy - 7, 7, 13, 1.5);
		rrect(cr, x + 10, cy - 4, 8, 7, 1.5);
		cairo_move_to(cr, x + 12, cy + 6);
		cairo_line_to(cr, x + 16, cy + 6);
	} else if (i == P_NOTIFS) {   /* une cloche */
		cairo_move_to(cr, x + 2, cy + 4);
		cairo_curve_to(cr, x + 4, cy + 2, x + 3, cy - 7, x + 9, cy - 7);
		cairo_curve_to(cr, x + 15, cy - 7, x + 14, cy + 2, x + 16, cy + 4);
		cairo_close_path(cr);
		cairo_move_to(cr, x + 7, cy + 7);
		cairo_line_to(cr, x + 11, cy + 7);
	} else {                      /* deux flèches, aller et retour */
		cairo_move_to(cr, x + 4, cy + 7);
		cairo_line_to(cr, x + 4, cy - 6);
		cairo_move_to(cr, x, cy - 2);
		cairo_line_to(cr, x + 4, cy - 6);
		cairo_line_to(cr, x + 8, cy - 2);
		cairo_move_to(cr, x + 13, cy - 7);
		cairo_line_to(cr, x + 13, cy + 6);
		cairo_move_to(cr, x + 9, cy + 2);
		cairo_line_to(cr, x + 13, cy + 6);
		cairo_line_to(cr, x + 17, cy + 2);
	}
	cairo_stroke(cr);
}

static void dessiner(cairo_t *cr, double W, double H)
{
	NZ = 0;
	rgba(cr, C_FOND, 1);
	cairo_paint(cr);
	bool modal = C.dlg.type != D_AUCUNE || A.dlg != DL_AUCUN;
	if (A.page == P_NOTIFS)
		C.notifs_nouvelles = 0;

	/* navigation à gauche */
	rgba(cr, 0x07101a, 1);
	cairo_rectangle(cr, 0, HEADER_H, NAV_W, H - HEADER_H);
	cairo_fill(cr);
	rgba(cr, C_ACCENT, 0.18);
	cairo_rectangle(cr, NAV_W - 1, HEADER_H, 1, H - HEADER_H);
	cairo_fill(cr);
	static const char *noms[NP] = { "Appareils", "Notifications", "Fichiers" };
	int en_ligne = 0, encours = 0;
	for (int i = 0; i < C.npairs; i++)
		en_ligne += C.pairs[i].presence == PR_EN_LIGNE;
	for (int i = 0; i < C.nenv; i++)
		encours += C.env[i].etat == E_ATTENTE || C.env[i].etat == E_COURS;
	for (int i = 0; i < C.nrec; i++)
		encours += !C.rec[i].fini && !C.rec[i].erreur[0] && C.rec[i].recu < C.rec[i].total;
	for (int i = 0; i < NP; i++) {
		struct rect r = { 10, HEADER_H + 14 + i * 46, NAV_W - 20, 40 };
		bool choisi = A.page == i, survol = dans(r, A.px, A.py) && !modal;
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
		int badge = i == P_APPAREILS ? en_ligne : i == P_NOTIFS ? (int)C.notifs_nouvelles : encours;
		if (badge) {
			char b[12];
			snprintf(b, sizeof b, "%d", badge);
			texte(cr, b, 12, PANGO_WEIGHT_BOLD, r.x + r.w - 12, r.y + r.h / 2, i == P_APPAREILS ? C_OK : C_ACCENT,
			      1, 0, true);
		}
		zone(r, Z_NAV, i, NULL);
	}
	const char *etat = !C.serveur_ok ? "Arrêté (port pris)" : en_ligne ? "Connecté" : "En attente du téléphone";
	texte(cr, etat, 11, PANGO_WEIGHT_NORMAL, 20, H - 40, !C.serveur_ok ? C_ERREUR : en_ligne ? C_OK : C_DOUX, 1,
	      NAV_W - 30, false);
	texte(cr, "Wifi local · TLS · sans cloud", 11, PANGO_WEIGHT_NORMAL, 20, H - 22, C_TERNE, 1, NAV_W - 30, false);

	/* page, qui défile sous la barre d'outils */
	double x0 = NAV_W, top = HEADER_H + TB_H;
	cairo_save(cr);
	cairo_rectangle(cr, x0, top, W - x0, H - top);
	cairo_clip(cr);
	if (A.page == P_APPAREILS)
		dessiner_page_appareils(cr, x0, top + 8, W, H);
	else if (A.page == P_NOTIFS)
		dessiner_page_notifs(cr, x0, top + 8, W, H);
	else
		dessiner_page_fichiers(cr, x0, top + 8, W, H);
	cairo_restore(cr);
	for (int i = 0; i < NZ; i++)
		if (Z[i].action != Z_NAV && Z[i].r.y < top) {
			double cut = top - Z[i].r.y;
			Z[i].r.y = top;
			Z[i].r.h = fmax(0, Z[i].r.h - cut);
		}

	/* barre d'outils */
	rgba(cr, C_FOND, 1);
	cairo_rectangle(cr, x0, HEADER_H, W - x0, TB_H);
	cairo_fill(cr);
	double ty = HEADER_H + TB_H / 2;
	texte(cr, noms[A.page], 18, PANGO_WEIGHT_BOLD, x0 + 24, ty, C_TEXTE, 1, 0, false);
	if (A.page == P_APPAREILS) {
		struct rect r = bouton(cr, "+  Adresse IP", W - 24, ty, true, true, false, Z_ADRESSE, 0, NULL);
		bouton(cr, "↻  Actualiser", r.x - 10, ty, true, true, false, Z_ACTUALISER, 0, NULL);
	} else if (A.page == P_NOTIFS) {
		bouton(cr, "Tout effacer", W - 24, ty, true, C.nnotifs > 0, false, Z_NOTIFS_VIDER, 0, NULL);
	} else {
		bool termines = false;
		for (int i = 0; i < C.nenv; i++)
			termines |= C.env[i].etat != E_ATTENTE && C.env[i].etat != E_COURS;
		for (int i = 0; i < C.nrec; i++)
			termines |= C.rec[i].fini;
		struct rect r = bouton(cr, "Ouvrir le dossier", W - 24, ty, true, true, false, Z_OUVRIR_RECUS, 0, NULL);
		bouton(cr, "Effacer les terminés", r.x - 10, ty, true, termines, false, Z_VIDER, 0, NULL);
	}

	/* en-tête : pastilles, titre */
	cairo_rectangle(cr, 0, 0, W, HEADER_H);
	rgba(cr, C_ENTETE, 1);
	cairo_fill(cr);
	cairo_rectangle(cr, 0, HEADER_H - 1, W, 1);
	rgba(cr, C_ACCENT, 0.35);
	cairo_fill(cr);
	pf_draw(cr, 24, HEADER_H / 2, A.px, A.py);
	double tw = texte(cr, "Plume Connect", 19, PANGO_WEIGHT_BOLD, 24 + PF_LARGEUR, HEADER_H / 2, C_TEXTE, 1, 0, false);
	char sous[200];
	snprintf(sous, sizeof sous, "« %s »  ·  %d appareil%s en ligne", C.moi.nom, en_ligne, en_ligne > 1 ? "s" : "");
	texte(cr, sous, 12.5, PANGO_WEIGHT_NORMAL, W - 24, HEADER_H / 2, C_DOUX, 1, fmax(0, W - 24 - PF_LARGEUR - tw - 80), true);

	/* annonce (quelques secondes) */
	if (C.annonce[0] && coeur_horloge() - C.annonce_t < 5) {
		double aw = fmin(W - NAV_W - 40, largeur_texte(cr, C.annonce, 13) + 36), ax = (W + NAV_W - aw) / 2, ay = H - 60;
		rrect(cr, ax, ay, aw, 38, 19);
		rgba(cr, 0x0f2433, 0.96);
		cairo_fill_preserve(cr);
		rgba(cr, C_ACCENT, 0.7);
		cairo_set_line_width(cr, 1);
		cairo_stroke(cr);
		texte(cr, C.annonce, 13, PANGO_WEIGHT_MEDIUM, ax + 18, ay + 19, C_TEXTE, 1, aw - 36, false);
	}

	if (modal) {
		NZ = 0;
		dessiner_dialogue(cr, W, H);
	}
}

/* ------------------------------------------------------------- choix de fichiers */

struct choix { bool dossier; char dest[17]; };

static void *choisir(void *arg)
{
	struct choix *c = arg;
	const char *cmd = c->dossier
		? "yad --name=plume-connect --file --directory --title='Dossier à envoyer' --width=900 --height=600 2>/dev/null || "
		  "zenity --file-selection --directory --title='Dossier à envoyer' 2>/dev/null"
		: "yad --name=plume-connect --file --multiple --separator='\n' --title='Fichiers à envoyer' --width=900 --height=600 2>/dev/null || "
		  "zenity --file-selection --multiple --separator='\n' --title='Fichiers à envoyer' 2>/dev/null";
	FILE *p = popen(cmd, "r");
	if (p) {
		char l[1200];
		int n = 0;
		while (fgets(l, sizeof l, p)) {
			l[strcspn(l, "\n")] = '\0';
			if (l[0] == '/')
				n += coeur_envoyer(l, c->dest);
		}
		pclose(p);
		if (n) {
			pthread_mutex_lock(&C.m);
			coeur_annoncer("%d fichier%s ajouté%s aux envois", n, n > 1 ? "s" : "", n > 1 ? "s" : "");
			pthread_mutex_unlock(&C.m);
		}
	}
	free(c);
	return NULL;
}

static void choisir_fichiers(const char *dest, bool dossier)
{
	struct choix *c = calloc(1, sizeof *c);
	if (!c)
		return;
	c->dossier = dossier;
	snprintf(c->dest, sizeof c->dest, "%s", dest);
	A.page = P_FICHIERS;
	pthread_t t;
	if (pthread_create(&t, NULL, choisir, c) == 0)
		pthread_detach(t);
	else
		free(c);
}

static void *fil_pp(void *arg)
{
	coeur_presse_papier(arg);
	free(arg);
	return NULL;
}

/* ------------------------------------------------------------------ tampons */

static void buffer_release(void *data, struct wl_buffer *b)
{
	(void)b;
	((struct buffer *)data)->busy = false;
}
static const struct wl_buffer_listener buffer_listener = { .release = buffer_release };

static void liberer_tampon(struct buffer *b)
{
	if (!b->wl)
		return;
	cairo_surface_destroy(b->cs);
	wl_buffer_destroy(b->wl);
	munmap(b->data, b->size);
	memset(b, 0, sizeof *b);
}

static struct buffer *get_buffer(int w, int h)
{
	for (int i = 0; i < 2; i++) {
		struct buffer *b = &A.buffers[i];
		if (b->busy)
			continue;
		if (b->wl && (b->w != w || b->h != h))
			liberer_tampon(b);
		if (!b->wl) {
			int stride = cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, w);
			size_t size = (size_t)stride * h;
			int fd = memfd_create("plume-connect", MFD_CLOEXEC);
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

static void borner_defilement(void)
{
	for (int p = 0; p < NP; p++) {
		double max = A.content_h[p] - (A.height - HEADER_H - TB_H);
		if (A.scroll[p] > max)
			A.scroll[p] = max;
		if (A.scroll[p] < 0)
			A.scroll[p] = 0;
	}
}

static void render(void)
{
	if (!A.surface || !A.configured || A.width <= 0 || A.height <= 0)
		return;
	struct buffer *b = get_buffer(A.width, A.height);
	if (!b)
		return;
	cairo_t *cr = cairo_create(b->cs);
	pthread_mutex_lock(&C.m);
	if (A.sel[0] && !pair_choisi())
		A.sel[0] = '\0';
	if (!A.sel[0] && C.npairs == 1)
		snprintf(A.sel, sizeof A.sel, "%s", C.pairs[0].id);
	dessiner(cr, A.width, A.height);
	pthread_mutex_unlock(&C.m);
	cairo_destroy(cr);
	borner_defilement();
	cairo_surface_flush(b->cs);
	wl_surface_attach(A.surface, b->wl, 0, 0);
	wl_surface_damage_buffer(A.surface, 0, 0, b->w, b->h);
	A.frame_cb = wl_surface_frame(A.surface);
	wl_callback_add_listener(A.frame_cb, &frame_listener, NULL);
	wl_surface_commit(A.surface);
	b->busy = true;
	A.dirty = false;
}

/* ------------------------------------------------------- fenêtre : montrer, cacher */

static void wm_ping(void *d, struct xdg_wm_base *b, uint32_t s) { (void)d; xdg_wm_base_pong(b, s); }
static const struct xdg_wm_base_listener wm_listener = { .ping = wm_ping };

static void xs_configure(void *d, struct xdg_surface *x, uint32_t serial)
{
	(void)d;
	xdg_surface_ack_configure(x, serial);
	if (A.width <= 0 || A.height <= 0) {
		A.width = 1000;
		A.height = 700;
	}
	A.configured = true;
	A.dirty = true;
}
static const struct xdg_surface_listener xs_listener = { .configure = xs_configure };

static void cacher(void);

static void tl_configure(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *st)
{
	(void)d; (void)t; (void)st;
	if (w > 0 && h > 0) {
		A.width = w;
		A.height = h;
	}
	A.dirty = true;
}
static bool fermer_demande;
static void tl_close(void *d, struct xdg_toplevel *t) { (void)d; (void)t; fermer_demande = true; }
static const struct xdg_toplevel_listener tl_listener = { .configure = tl_configure, .close = tl_close };

static void montrer(void)
{
	if (!A.display || !A.compositor)
		return;
	if (A.surface) { /* déjà là : on la ramène devant */
		lancer("swaymsg -q '[app_id=\"plume-connect\"] focus' 2>/dev/null");
		return;
	}
	A.surface = wl_compositor_create_surface(A.compositor);
	A.xdg_surface = xdg_wm_base_get_xdg_surface(A.wm_base, A.surface);
	xdg_surface_add_listener(A.xdg_surface, &xs_listener, NULL);
	A.toplevel = xdg_surface_get_toplevel(A.xdg_surface);
	xdg_toplevel_add_listener(A.toplevel, &tl_listener, NULL);
	xdg_toplevel_set_app_id(A.toplevel, "plume-connect");
	xdg_toplevel_set_title(A.toplevel, "Plume Connect");
	xdg_toplevel_set_min_size(A.toplevel, 720, 480);
	A.configured = false;
	A.width = A.height = 0;
	wl_surface_commit(A.surface);
	A.dirty = true;
}

/* la fenêtre disparaît ; Plume Connect continue en arrière-plan */
static void cacher(void)
{
	if (!A.surface)
		return;
	if (A.frame_cb) {
		wl_callback_destroy(A.frame_cb);
		A.frame_cb = NULL;
	}
	xdg_toplevel_destroy(A.toplevel);
	xdg_surface_destroy(A.xdg_surface);
	wl_surface_destroy(A.surface);
	A.toplevel = NULL;
	A.xdg_surface = NULL;
	A.surface = NULL;
	A.configured = false;
	for (int i = 0; i < 2; i++) {
		A.buffers[i].busy = false;
		liberer_tampon(&A.buffers[i]);
	}
	A.dlg = DL_AUCUN;
	A.oublier[0] = '\0';
}

/* ------------------------------------------------------- glisser-déposer */

static void offre_type(void *d, struct wl_data_offer *o, const char *mime)
{
	(void)d; (void)o;
	if (!strcmp(mime, "text/uri-list"))
		A.offre_fichiers = true;
}
static void offre_sources(void *d, struct wl_data_offer *o, uint32_t a) { (void)d; (void)o; (void)a; }
static void offre_action(void *d, struct wl_data_offer *o, uint32_t a) { (void)d; (void)o; (void)a; }
static const struct wl_data_offer_listener offre_listener = {
	.offer = offre_type, .source_actions = offre_sources, .action = offre_action,
};

static bool depot_possible(void)
{
	pthread_mutex_lock(&C.m);
	const struct appareil *a = pair_choisi();
	bool ok = a && a->presence == PR_EN_LIGNE;
	pthread_mutex_unlock(&C.m);
	return ok;
}

static void dd_offre(void *d, struct wl_data_device *dd, struct wl_data_offer *o)
{
	(void)d; (void)dd;
	A.offre_fichiers = false;
	wl_data_offer_add_listener(o, &offre_listener, NULL);
}
static void dd_entree(void *d, struct wl_data_device *dd, uint32_t serial, struct wl_surface *s, wl_fixed_t x,
		      wl_fixed_t y, struct wl_data_offer *o)
{
	(void)d; (void)dd; (void)s;
	if (A.offre && A.offre != o)
		wl_data_offer_destroy(A.offre);
	A.offre = o;
	A.px = wl_fixed_to_double(x);
	A.py = wl_fixed_to_double(y);
	bool ok = o && A.offre_fichiers && depot_possible();
	if (o)
		wl_data_offer_accept(o, serial, ok ? "text/uri-list" : NULL);
	if (o && wl_data_offer_get_version(o) >= 3)
		wl_data_offer_set_actions(o, ok ? WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY : 0,
					  WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
	if (ok)
		A.page = P_FICHIERS;
	A.survol_depot = ok;
	A.dirty = true;
}
static void dd_sortie(void *d, struct wl_data_device *dd)
{
	(void)d; (void)dd;
	if (A.offre)
		wl_data_offer_destroy(A.offre);
	A.offre = NULL;
	A.survol_depot = false;
	A.dirty = true;
}
static void dd_mouvement(void *d, struct wl_data_device *dd, uint32_t t, wl_fixed_t x, wl_fixed_t y)
{
	(void)d; (void)dd; (void)t;
	A.px = wl_fixed_to_double(x);
	A.py = wl_fixed_to_double(y);
}

static void uri_vers_chemin(char *s)
{
	if (strncmp(s, "file://", 7))
		return;
	char *p = s + 7;
	if (*p != '/')
		p = strchr(p, '/');
	if (!p)
		return;
	memmove(s, p, strlen(p) + 1);
	url_decoder(s);
}

static void dd_depot(void *d, struct wl_data_device *dd)
{
	(void)d; (void)dd;
	struct wl_data_offer *o = A.offre;
	A.survol_depot = false;
	A.dirty = true;
	if (!o || !A.offre_fichiers || !depot_possible())
		return;
	int fds[2];
	if (pipe2(fds, O_CLOEXEC) < 0)
		return;
	wl_data_offer_receive(o, "text/uri-list", fds[1]);
	close(fds[1]);
	wl_display_flush(A.display);
	char *buf = NULL;
	size_t n = 0, cap = 0;
	for (;;) {
		struct pollfd p = { fds[0], POLLIN, 0 };
		if (poll(&p, 1, 2000) <= 0)
			break;
		if (n + 4096 >= cap) {
			cap = cap ? cap * 2 : 8192;
			char *b = realloc(buf, cap);
			if (!b)
				break;
			buf = b;
		}
		ssize_t k = read(fds[0], buf + n, cap - n - 1);
		if (k <= 0)
			break;
		n += k;
	}
	close(fds[0]);
	int total = 0;
	if (buf) {
		buf[n] = '\0';
		for (char *l = strtok(buf, "\r\n"); l; l = strtok(NULL, "\r\n")) {
			if (l[0] == '#')
				continue;
			uri_vers_chemin(l);
			if (l[0] == '/')
				total += coeur_envoyer(l, A.sel);
		}
		free(buf);
	}
	if (wl_data_offer_get_version(o) >= 3)
		wl_data_offer_finish(o);
	wl_data_offer_destroy(o);
	A.offre = NULL;
	pthread_mutex_lock(&C.m);
	if (total)
		coeur_annoncer("%d fichier%s ajouté%s aux envois", total, total > 1 ? "s" : "", total > 1 ? "s" : "");
	else
		coeur_annoncer("Rien à envoyer dans ce qui a été déposé");
	pthread_mutex_unlock(&C.m);
}
static void dd_selection(void *d, struct wl_data_device *dd, struct wl_data_offer *o)
{
	(void)d; (void)dd;
	if (o && o != A.offre)
		wl_data_offer_destroy(o);
}
static const struct wl_data_device_listener dd_listener = {
	.data_offer = dd_offre, .enter = dd_entree, .leave = dd_sortie, .motion = dd_mouvement, .drop = dd_depot,
	.selection = dd_selection,
};

/* ------------------------------------------------------------------- entrées */

static void clic(double x, double y)
{
	for (int i = NZ - 1; i >= 0; i--) {
		if (!dans(Z[i].r, x, y))
			continue;
		int n = Z[i].n;
		const char *id = Z[i].id;
		if (Z[i].action != Z_OUBLIER)
			A.oublier[0] = '\0';
		switch (Z[i].action) {
		case Z_NAV: A.page = n; break;
		case Z_PAIR: snprintf(A.sel, sizeof A.sel, "%s", id); break;
		case Z_FICHIERS: choisir_fichiers(id, false); break;
		case Z_DOSSIER: choisir_fichiers(id, true); break;
		case Z_PP: {
			char *d = strdup(id);
			pthread_t t;
			if (d && pthread_create(&t, NULL, fil_pp, d) == 0)
				pthread_detach(t);
			else
				free(d);
			break;
		}
		case Z_OUBLIER:
			if (!strcmp(A.oublier, id)) {
				coeur_oublier(id);
				A.oublier[0] = '\0';
			} else {
				snprintf(A.oublier, sizeof A.oublier, "%s", id);
			}
			break;
		case Z_ASSOCIER: coeur_associer(id); break;
		case Z_ACTUALISER: coeur_actualiser(); break;
		case Z_ADRESSE: A.dlg = DL_IP; A.saisie[0] = '\0'; break;
		case Z_AUTO: coeur_regler_auto(!C.auto_presse_papier); break;
		case Z_ANNULER: coeur_annuler(n); break;
		case Z_VIDER: coeur_vider_termines(); break;
		case Z_OUVRIR_RECUS: creer_dossiers(C.recus); ouvrir(C.recus); break;
		case Z_OUVRIR_FICHIER: {
			char ch[1100] = "";
			pthread_mutex_lock(&C.m);
			if (n < C.nrec)
				snprintf(ch, sizeof ch, "%s", C.rec[n].chemin);
			pthread_mutex_unlock(&C.m);
			char *s = strrchr(ch, '/');
			if (s && s != ch)
				*s = '\0';
			if (ch[0])
				ouvrir(ch);
			break;
		}
		case Z_NOTIF_X: coeur_effacer_notif(n); break;
		case Z_NOTIFS_VIDER: coeur_vider_notifs(); break;
		case Z_OUI: coeur_repondre(1); break;
		case Z_NON: coeur_repondre(0); break;
		case Z_FERMER_DLG: A.dlg = DL_AUCUN; break;
		case Z_AJOUTER_IP: coeur_ajouter_adresse(A.saisie); A.dlg = DL_AUCUN; break;
		}
		return;
	}
	A.oublier[0] = '\0';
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
	if (A.toplevel && pf_mouvement(A.px, A.py))
		xdg_toplevel_move(A.toplevel, A.seat, pf_serie);
	A.dirty = true;
}
static void p_button(void *d, struct wl_pointer *p, uint32_t serial, uint32_t t, uint32_t button, uint32_t state)
{
	(void)d; (void)p; (void)t;
	if (button != BTN_LEFT || !A.surface)
		return;
	if (state != WL_POINTER_BUTTON_STATE_PRESSED) {
		pf_relache();
		return;
	}
	pf_serie = serial;
	switch (pf_clic(A.px, A.py)) {
	case 0: break;
	case 1: fermer_demande = true; return;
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
	if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL || A.dlg || C.dlg.type)
		return;
	A.scroll[A.page] += wl_fixed_to_double(v) * 4;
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

static void choisir_voisin(int sens)
{
	pthread_mutex_lock(&C.m);
	int i = -1;
	for (int k = 0; k < C.npairs; k++)
		if (!strcmp(C.pairs[k].id, A.sel))
			i = k;
	if (C.npairs) {
		i = i < 0 ? 0 : (i + sens + C.npairs) % C.npairs;
		snprintf(A.sel, sizeof A.sel, "%s", C.pairs[i].id);
	}
	pthread_mutex_unlock(&C.m);
}

static void kb_key(void *dd, struct wl_keyboard *k, uint32_t serial, uint32_t time, uint32_t key, uint32_t state)
{
	(void)dd; (void)k; (void)serial; (void)time;
	if (!A.xkb_state || state != WL_KEYBOARD_KEY_STATE_PRESSED || !A.surface)
		return;
	xkb_keysym_t s = xkb_state_key_get_one_sym(A.xkb_state, key + 8);
	bool ctrl = xkb_state_mod_name_is_active(A.xkb_state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0;
	A.dirty = true;
	char u[16] = "";
	xkb_state_key_get_utf8(A.xkb_state, key + 8, u, sizeof u);
	bool imprimable = (unsigned char)u[0] >= 0x20 && u[0] != 0x7f && !ctrl;

	if (ctrl && (s == XKB_KEY_q || s == XKB_KEY_Q)) {
		A.running = false;
		return;
	}
	if (C.dlg.type == D_DEMANDE || C.dlg.type == D_CODE) {
		if (s == XKB_KEY_Escape)
			coeur_repondre(0);
		return;
	}
	if (A.dlg == DL_IP) {
		if (s == XKB_KEY_Escape)
			A.dlg = DL_AUCUN;
		else if (s == XKB_KEY_Return || s == XKB_KEY_KP_Enter) {
			coeur_ajouter_adresse(A.saisie);
			A.dlg = DL_AUCUN;
		} else if (s == XKB_KEY_BackSpace)
			effacer_car(A.saisie);
		else if (imprimable && strlen(A.saisie) + strlen(u) < sizeof A.saisie - 1)
			strcat(A.saisie, u);
		return;
	}
	if (ctrl && (s == XKB_KEY_o || s == XKB_KEY_O)) {
		if (depot_possible())
			choisir_fichiers(A.sel, false);
		return;
	}
	switch (s) {
	case XKB_KEY_Escape: fermer_demande = true; break;
	case XKB_KEY_Tab: A.page = (A.page + 1) % NP; break;
	case XKB_KEY_ISO_Left_Tab: A.page = (A.page + NP - 1) % NP; break;
	case XKB_KEY_Down: if (A.page == P_APPAREILS) choisir_voisin(1); break;
	case XKB_KEY_Up: if (A.page == P_APPAREILS) choisir_voisin(-1); break;
	case XKB_KEY_F5: coeur_actualiser(); break;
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
	} else if (!strcmp(iface, wl_data_device_manager_interface.name)) {
		A.ddm = wl_registry_bind(r, name, &wl_data_device_manager_interface, minv(ver, 3));
	}
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t n) { (void)d; (void)r; (void)n; }
static const struct wl_registry_listener reg_listener = { .global = reg_global, .global_remove = reg_remove };

/* ------------------------------------------------------- une seule instance */

/* socket abstraite « plume-connect-<uid> » : la première instance écoute ; les suivantes lui
 * demandent de montrer sa fenêtre (ou de quitter), puis s'arrêtent */
static void adresse_instance(struct sockaddr_un *a, socklen_t *l)
{
	memset(a, 0, sizeof *a);
	a->sun_family = AF_UNIX;
	int n = snprintf(a->sun_path + 1, sizeof a->sun_path - 1, "plume-connect-%d", (int)getuid());
	*l = offsetof(struct sockaddr_un, sun_path) + 1 + n;
}

/* envoie un ordre à l'instance qui tourne et affiche sa réponse : 0, ou -1 si elle ne tourne pas */
static int parler_instance(const char *ordre)
{
	struct sockaddr_un a;
	socklen_t l;
	adresse_instance(&a, &l);
	int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (s < 0 || connect(s, (struct sockaddr *)&a, l) < 0) {
		if (s >= 0)
			close(s);
		return -1;
	}
	ssize_t w = write(s, ordre, strlen(ordre));
	w = write(s, "\n", 1);
	(void)w;
	shutdown(s, SHUT_WR);
	char b[4096];
	ssize_t n;
	struct pollfd p = { s, POLLIN, 0 };
	while (poll(&p, 1, 5000) > 0 && (n = read(s, b, sizeof b)) > 0)
		fwrite(b, 1, n, stdout);
	close(s);
	return 0;
}

static int ecouter_instance(void)
{
	struct sockaddr_un a;
	socklen_t l;
	adresse_instance(&a, &l);
	int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (s < 0 || bind(s, (struct sockaddr *)&a, l) < 0 || listen(s, 4) < 0) {
		if (s >= 0)
			close(s);
		return -1;
	}
	return s;
}

static const char *nom_presence(int p)
{
	return p == PR_EN_LIGNE ? "en-ligne" : p == PR_HORS_LIGNE ? "hors-ligne" : p == PR_OUBLIE ? "oublie" : "inconnu";
}

/* plume-connect --etat : ce que sait l'instance, une ligne par chose */
static void ecrire_etat(int c)
{
	struct tampon t = { 0 };
	pthread_mutex_lock(&C.m);
	tp_ajout(&t, "moi %s %s\n", C.moi.id, C.moi.nom);
	tp_ajout(&t, "serveur %s fichiers %s decouverte %s presse-papier %s auto %s batterie %d\n",
		 C.serveur_ok ? "ok" : "non", C.fichiers_ok ? "ok" : "non", C.decouverte_ok ? "ok" : "non",
		 C.presse_papier_ok ? "ok" : "non", C.auto_presse_papier ? "oui" : "non", C.batterie);
	for (int i = 0; i < C.npairs; i++) {
		const struct appareil *p = &C.pairs[i];
		tp_ajout(&t, "appareil %s %s batterie=%d%s %s:%d fichiers=%d %s\n", p->id, nom_presence(p->presence),
			 p->batterie, p->charge ? "+" : "", p->hote[0] ? p->hote : "-", p->port, p->port_fichiers, p->nom);
	}
	for (int i = 0; i < C.nvus; i++)
		if (!coeur_associe(C.vus[i].id, C.vus[i].fp))
			tp_ajout(&t, "proche %s %s:%d %s\n", C.vus[i].id, C.vus[i].hote, C.vus[i].port, C.vus[i].nom);
	for (int i = 0; i < C.nnotifs; i++)
		tp_ajout(&t, "notification %s | %s | %s\n", C.notifs[i].app, C.notifs[i].titre, C.notifs[i].texte);
	static const char *etats[] = { "attente", "cours", "fini", "erreur", "annule" };
	for (int i = 0; i < C.nenv; i++)
		tp_ajout(&t, "envoi %s %lld/%lld %s : %s\n", etats[C.env[i].etat], C.env[i].envoye, C.env[i].taille,
			 C.env[i].nom, C.env[i].resultat[0] ? C.env[i].resultat : C.env[i].phase);
	for (int i = 0; i < C.nrec; i++)
		tp_ajout(&t, "recu %s %lld/%lld %s\n", C.rec[i].fini ? "fini" : "cours", C.rec[i].recu, C.rec[i].total,
			 C.rec[i].fini ? C.rec[i].chemin : C.rec[i].nom);
	if (C.dlg.type != D_AUCUNE)
		tp_ajout(&t, "dialogue %s %s %s\n", C.dlg.type == D_DEMANDE ? "demande" : C.dlg.type == D_CODE ? "code" : "attente",
			 C.dlg.code, C.dlg.nom);
	pthread_mutex_unlock(&C.m);
	ssize_t w = write(c, t.d, t.n);
	(void)w;
	tp_liberer(&t);
}

static void ordre_instance(void)
{
	int c = accept4(A.instance, NULL, NULL, SOCK_CLOEXEC);
	if (c < 0)
		return;
	/* seulement nous-même (la socket abstraite est visible des autres comptes du PC) */
	struct ucred cr;
	socklen_t lc = sizeof cr;
	if (getsockopt(c, SOL_SOCKET, SO_PEERCRED, &cr, &lc) < 0 || cr.uid != getuid()) {
		close(c);
		return;
	}
	char b[2400] = "";
	size_t n = 0;
	struct pollfd p = { c, POLLIN, 0 };
	while (n < sizeof b - 1 && !memchr(b, '\n', n) && poll(&p, 1, 500) > 0) {
		ssize_t k = read(c, b + n, sizeof b - 1 - n);
		if (k <= 0)
			break;
		n += k;
		b[n] = '\0';
	}
	b[strcspn(b, "\n")] = '\0';
	char rep[300] = "";
	if (!strcmp(b, "quitter"))
		A.running = false;
	else if (!strcmp(b, "montrer"))
		montrer();
	else if (!strcmp(b, "etat"))
		ecrire_etat(c);
	else if (!strcmp(b, "accepter") || !strcmp(b, "refuser")) {
		pthread_mutex_lock(&C.m);
		bool ouvert = C.dlg.type == D_DEMANDE || C.dlg.type == D_CODE;
		pthread_mutex_unlock(&C.m);
		if (ouvert)
			coeur_repondre(b[0] == 'a');
		snprintf(rep, sizeof rep, ouvert ? "ok\n" : "aucune demande en cours\n");
	} else if (!strncmp(b, "associer ", 9)) {
		coeur_associer(b + 9);
		snprintf(rep, sizeof rep, "ok\n");
	} else if (!strncmp(b, "envoyer ", 8) && strlen(b) > 8 + 17) {
		char id[17];
		snprintf(id, sizeof id, "%.16s", b + 8);
		int k = coeur_envoyer(b + 8 + 17, id);
		snprintf(rep, sizeof rep, "%d fichier(s) ajouté(s)\n", k);
	} else if (!strncmp(b, "presse-papier", 13)) {
		coeur_presse_papier(b[13] == ' ' ? b + 14 : NULL);
		snprintf(rep, sizeof rep, "ok\n");
	}
	if (rep[0]) {
		ssize_t w = write(c, rep, strlen(rep));
		(void)w;
	}
	close(c);
	A.dirty = true;
}

static void sur_signal(int s)
{
	(void)s;
	A.running = false;
	coeur_reveiller();
}

/* ------------------------------------------------------------------- main */

int main(int argc, char **argv)
{
	bool fond = false;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
			printf("Usage : %s            ouvre Plume Connect (ou fait revenir sa fenêtre)\n"
			       "        %s --fond     démarre en arrière-plan, sans fenêtre\n"
			       "        %s --quitter  arrête Plume Connect\n"
			       "        %s --etat     ce qu'il sait (appareils, notifications, fichiers)\n"
			       "        %s --envoyer ID FICHIER…        envoie des fichiers à un appareil associé\n"
			       "        %s --presse-papier [ID]          envoie le presse-papier\n"
			       "        %s --associer ID · --accepter · --refuser   association par code\n",
			       argv[0], argv[0], argv[0], argv[0], argv[0], argv[0], argv[0]);
			return 0;
		}
		if (!strcmp(argv[i], "--fond"))
			fond = true;
		else if (!strcmp(argv[i], "--quitter") || !strcmp(argv[i], "--etat") || !strcmp(argv[i], "--accepter") ||
			 !strcmp(argv[i], "--refuser") || !strcmp(argv[i], "--presse-papier") ||
			 (!strcmp(argv[i], "--associer") && i + 1 < argc)) {
			char o[200];
			snprintf(o, sizeof o, "%s%s%s", argv[i] + 2, i + 1 < argc ? " " : "", i + 1 < argc ? argv[i + 1] : "");
			if (parler_instance(o) < 0) {
				fprintf(stderr, "plume-connect ne tourne pas\n");
				return 1;
			}
			return 0;
		} else if (!strcmp(argv[i], "--envoyer") && i + 2 < argc) {
			for (int k = i + 2; k < argc; k++) {
				char o[2200], abs[1600];
				if (!realpath(argv[k], abs))
					snprintf(abs, sizeof abs, "%s", argv[k]);
				snprintf(o, sizeof o, "envoyer %.16s %s", argv[i + 1], abs);
				if (parler_instance(o) < 0) {
					fprintf(stderr, "plume-connect ne tourne pas\n");
					return 1;
				}
			}
			return 0;
		}
	}
	setlocale(LC_ALL, "");
	signal(SIGPIPE, SIG_IGN);
	signal(SIGCHLD, SIG_DFL);

	/* déjà lancé : on lui demande de se montrer */
	if (parler_instance(fond ? "rien" : "montrer") == 0)
		return 0;
	A.instance = ecouter_instance();

	A.display = wl_display_connect(NULL);
	if (!A.display && !fond) {
		fprintf(stderr, "plume-connect : pas de connexion Wayland (lance-le depuis le bureau, ou avec --fond)\n");
		return 1;
	}
	if (coeur_demarrer() < 0) {
		fprintf(stderr, "plume-connect : %s\n", C.erreur);
		return 1;
	}
	if (C.erreur[0])
		fprintf(stderr, "plume-connect : %s\n", C.erreur);
	struct sigaction sa = { .sa_handler = sur_signal };
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);

	if (A.display) {
		A.xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
		struct wl_registry *reg = wl_display_get_registry(A.display);
		wl_registry_add_listener(reg, &reg_listener, NULL);
		wl_display_roundtrip(A.display);
		if (!A.compositor || !A.shm || !A.wm_base) {
			fprintf(stderr, "plume-connect : compositeur incomplet\n");
			return 1;
		}
		if (A.ddm && A.seat) {
			A.dd = wl_data_device_manager_get_data_device(A.ddm, A.seat);
			wl_data_device_add_listener(A.dd, &dd_listener, NULL);
		}
		const char *xs = getenv("XCURSOR_SIZE");
		cursor_theme = wl_cursor_theme_load(getenv("XCURSOR_THEME"), xs && atoi(xs) > 0 ? atoi(xs) : 24, A.shm);
		cursor_surface = wl_compositor_create_surface(A.compositor);
		if (!fond)
			montrer();
	}

	A.running = true;
	double prochaine = coeur_horloge() + 1;
	while (A.running) {
		double t = coeur_horloge();
		if (t >= prochaine) { /* débits, « vu il y a… », annonces qui s'effacent */
			prochaine = t + 1;
			A.dirty = true;
		}
		if (fermer_demande) {
			fermer_demande = false;
			cacher();
		}
		pthread_mutex_lock(&C.m);
		bool m = C.montrer;
		C.montrer = false;
		pthread_mutex_unlock(&C.m);
		if (m)
			montrer();
		if (A.display) {
			if (A.dirty && !A.frame_cb && A.configured)
				render();
			while (wl_display_prepare_read(A.display) != 0)
				wl_display_dispatch_pending(A.display);
			wl_display_flush(A.display);
		}
		struct pollfd fd[3] = { { A.display ? wl_display_get_fd(A.display) : -1, POLLIN, 0 },
					{ C.reveil[0], POLLIN, 0 }, { A.instance, POLLIN, 0 } };
		int attendre = A.dirty && !A.frame_cb && A.surface ? 0 : (int)fmax(0, (prochaine - coeur_horloge()) * 1000) + 1;
		if (!A.surface)
			attendre = 1000;
		int r = poll(fd, 3, attendre);
		if (r < 0) {
			if (A.display)
				wl_display_cancel_read(A.display);
			if (errno == EINTR)
				continue;
			break;
		}
		if (A.display) {
			if (fd[0].revents & POLLIN) {
				if (wl_display_read_events(A.display) < 0)
					break;
			} else {
				wl_display_cancel_read(A.display);
			}
		}
		if (fd[1].revents & POLLIN) {
			char b[256];
			while (read(C.reveil[0], b, sizeof b) > 0)
				;
			A.dirty = true;
		}
		if (fd[2].revents & POLLIN)
			ordre_instance();
		if (A.display) {
			if (fd[0].revents & (POLLERR | POLLHUP))
				break;
			if (wl_display_dispatch_pending(A.display) < 0)
				break;
		}
	}
	coeur_quitter();
	/* _exit et pas exit : les fils du presse-papier et de la batterie peuvent tenir un flux stdio
	 * (getline sur wl-paste) que exit() voudrait vider, et tout resterait bloqué */
	fflush(stdout);
	fflush(stderr);
	_exit(0);
}
