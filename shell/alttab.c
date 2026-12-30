/*
 * plume-shell — Alt + Tab comme sous Windows.
 *
 * sway envoie la touche par l'IPC (« bindsym Mod1+Tab nop plume-alttab suivante ») :
 * pas de programme à lancer, la liste s'ouvre tout de suite. Elle prend le clavier
 * (surface layer-shell exclusive) pour savoir quand Alt est relâché.
 *   - Alt + Tab tapé vite : on revient sur la fenêtre d'avant, sans rien afficher ;
 *   - Alt tenu : la liste avec l'aperçu de chaque fenêtre (la plus récente d'abord) ; Tab / Maj + Tab / flèches pour choisir,
 *     Suppr ferme la fenêtre choisie, Échap annule, relâcher Alt y va. Un clic aussi.
 *
 * Vue d'ensemble (Super + Tab, trois doigts vers le haut, clic sur le bureau affiché dans la barre) :
 * les mêmes cartes, mais elle reste ouverte. En haut les bureaux en petit : un clic y va, une fenêtre
 * glissée dessus change de bureau.
 */
#include "shell.h"

#include <linux/input-event-codes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#pragma GCC diagnostic ignored "-Wformat-truncation" /* titres coupés : voulu */

struct alttab A;

/* ------------- ordre « utilisée en dernier d'abord », tenu à jour par sway ------------- */
#define MRU_MAX 256
static long mru[MRU_MAX];
static int nmru;

static void mru_remove(long id)
{
	for (int i = 0; i < nmru; i++)
		if (mru[i] == id) {
			memmove(mru + i, mru + i + 1, (nmru - i - 1) * sizeof mru[0]);
			nmru--;
			return;
		}
}

static void mru_push(long id)
{
	mru_remove(id);
	if (nmru == MRU_MAX)
		nmru--;
	memmove(mru + 1, mru, nmru * sizeof mru[0]);
	mru[0] = id;
	nmru++;
}

static int mru_rank(long id)
{
	for (int i = 0; i < nmru; i++)
		if (mru[i] == id)
			return i;
	return MRU_MAX;
}

void alttab_window_event(const char *ev)
{
	struct json *j = json_parse(ev);
	if (!j)
		return;
	const char *change = json_str(j, "change");
	long id = (long)json_num(json_get(j, "container"), "id");
	if (id) {
		if (!strcmp(change, "focus") || !strcmp(change, "new"))
			mru_push(id);
		else if (!strcmp(change, "close"))
			mru_remove(id);
		if (!strcmp(change, "new")) /* une fenêtre neuve n'est pas encore « utilisée » : derrière la 1re */
			if (nmru > 1 && mru[0] == id) {
				mru[0] = mru[1];
				mru[1] = id;
			}
	}
	json_free(j);
}

/* ----------------------------- les fenêtres ouvertes ----------------------------- */

static bool app_by_id(const char *id, struct at_win *w)
{
	for (int i = 0; i < S.napps; i++)
		if (S.apps[i].app_id[0] && !strcasecmp(S.apps[i].app_id, id)) {
			snprintf(w->label, sizeof w->label, "%s", S.apps[i].label);
			snprintf(w->glyph, sizeof w->glyph, "%s", S.apps[i].glyph);
			return true;
		}
	return false;
}

/* 1re lettre d'un nom, en majuscule (icône de secours) */
static void first_letter(const char *s, char *g, size_t cap)
{
	unsigned char c = (unsigned char)s[0];
	if (!c)
		snprintf(g, cap, "▢");
	else if (c < 0x80)
		snprintf(g, cap, "%c", c >= 'a' && c <= 'z' ? c - 32 : c);
	else
		snprintf(g, cap, "%.*s", c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : 2, s);
}

static const char *walk_ws;
static struct rect walk_o; /* l'écran parcouru */

static struct rect rect_of(struct json *n)
{
	struct json *r = json_get(n, "rect");
	return (struct rect){ json_num(r, "x"), json_num(r, "y"), json_num(r, "width"), json_num(r, "height") };
}

static void walk(struct json *n, struct at_win *out, int *cnt)
{
	if (!n)
		return;
	const char *type = json_str(n, "type");
	const char *was = walk_ws;
	if (!strcmp(type, "output"))
		walk_o = rect_of(n);
	if (!strcmp(type, "workspace"))
		walk_ws = json_str(n, "name");
	if ((!strcmp(type, "con") || !strcmp(type, "floating_con")) && json_get(n, "pid") && *cnt < MRU_MAX) {
		struct at_win *w = &out[(*cnt)++];
		memset(w, 0, sizeof *w);
		w->id = (long)json_num(n, "id");
		const char *id = json_str(n, "app_id");
		if (!*id)
			id = json_str(json_get(n, "window_properties"), "class"); /* applis X11 */
		snprintf(w->app_id, sizeof w->app_id, "%s", id);
		snprintf(w->title, sizeof w->title, "%s", json_str(n, "name"));
		snprintf(w->ws, sizeof w->ws, "%s", walk_ws ? walk_ws : "");
		w->focused = json_bool(n, "focused");
		snprintf(w->ident, sizeof w->ident, "%s", json_str(n, "foreign_toplevel_identifier"));
		struct rect r = rect_of(n);
		w->ratio = r.w > 0 && r.h > 0 ? r.w / r.h : 1.6;
		if (walk_o.w > 0 && walk_o.h > 0)
			w->place = (struct rect){ (r.x - walk_o.x) / walk_o.w, (r.y - walk_o.y) / walk_o.h,
						  r.w / walk_o.w, r.h / walk_o.h };
	}
	struct json *kids = json_get(n, "nodes");
	for (struct json *c = kids ? kids->child : NULL; c; c = c->next)
		walk(c, out, cnt);
	kids = json_get(n, "floating_nodes");
	for (struct json *c = kids ? kids->child : NULL; c; c = c->next)
		walk(c, out, cnt);
	walk_ws = was;
}

static int by_rank(const void *a, const void *b)
{
	const struct at_win *x = a, *y = b;
	if (x->focused != y->focused)
		return x->focused ? -1 : 1;
	int rx = mru_rank(x->id), ry = mru_rank(y->id);
	return rx < ry ? -1 : rx > ry;
}

/* vue d'ensemble : bureau par bureau (les fenêtres réduites à la fin) */
static int ws_rank(const char *ws)
{
	for (int i = 0; i < S.nws; i++)
		if (!strcmp(S.ws[i].name, ws))
			return i;
	return MAX_WS;
}

static int by_ws(const void *a, const void *b)
{
	int rx = ws_rank(((const struct at_win *)a)->ws), ry = ws_rank(((const struct at_win *)b)->ws);
	return rx != ry ? (rx < ry ? -1 : 1) : by_rank(a, b);
}

static int list_windows(struct at_win *out)
{
	char *r = ipc_query(4, NULL); /* GET_TREE */
	struct json *j = json_parse(r);
	free(r);
	if (!j)
		return 0;
	int n = 0;
	walk_ws = NULL;
	walk(j, out, &n);
	json_free(j);
	return n;
}

/* au démarrage : la fenêtre active d'abord, les autres dans l'ordre de l'arbre */
void alttab_seed(void)
{
	static struct at_win all[MRU_MAX];
	int n = list_windows(all);
	for (int i = n - 1; i >= 0; i--)
		if (!all[i].focused)
			mru_push(all[i].id);
	for (int i = 0; i < n; i++)
		if (all[i].focused)
			mru_push(all[i].id);
}

static bool load(void)
{
	static struct at_win all[MRU_MAX];
	int n = list_windows(all);
	/* fenêtres que sway ne nous a pas encore signalées : à la fin, dans l'ordre de l'arbre
	 * (chaque fenêtre a ainsi un rang à elle : le tri de qsort est sans ambiguïté) */
	for (int i = 0; i < n; i++)
		if (mru_rank(all[i].id) == MRU_MAX)
			mru[nmru < MRU_MAX ? nmru++ : MRU_MAX - 1] = all[i].id;
	qsort(all, n, sizeof all[0], A.vue ? by_ws : by_rank);
	A.n = n < AT_MAX ? n : AT_MAX;
	A.cur_ws[0] = '\0';
	for (int i = 0; i < S.nws; i++)
		if (S.ws[i].focused)
			snprintf(A.cur_ws, sizeof A.cur_ws, "%s", S.ws[i].name);
	for (int i = 0; i < A.n; i++) {
		struct at_win *w = &A.w[i];
		*w = all[i];
		bool found = app_by_id(w->app_id, w); /* nom et glyphe du dock */
#ifdef PLUME_VOID
		if (!found && w->app_id[0]) { /* sinon le nom du fichier .desktop */
			char cmd[256], ic[96];
			desktop_info(w->app_id, w->label, cmd, ic);
			found = w->label[0];
		}
#endif
		if (!found)
			snprintf(w->label, sizeof w->label, "%s", w->app_id[0] ? w->app_id : "Fenêtre");
		if (!w->glyph[0])
			first_letter(w->label, w->glyph, sizeof w->glyph);
		if (!strcmp(w->ws, "__i3_scratch"))
			snprintf(w->ws, sizeof w->ws, "réduite");
	}
	return A.n > 0;
}

/* --------------------------------- actions --------------------------------- */

static struct output *focused_output(void)
{
	const char *name = "";
	for (int i = 0; i < S.nws; i++)
		if (S.ws[i].focused)
			name = S.ws[i].output;
	struct output *o, *first = NULL;
	wl_list_for_each(o, &S.outputs, link) {
		if (!strcmp(o->name, name))
			return o;
		first = o;
	}
	return first;
}

static void step(int d)
{
	if (A.n <= 0)
		return;
	A.sel = ((A.sel + d) % A.n + A.n) % A.n;
	mark_dirty(SURF_ALTTAB);
}

void alttab_binding(const char *cmd)
{
	/* cmd = « nop plume-alttab suivante » ou « … precedente » */
	const char *p = strstr(cmd, "plume-alttab");
	if (!p)
		return;
	if (strstr(p, "vue")) {
		vue_ouvrir();
		return;
	}
	bool back = strstr(p, "prec") || strstr(p, "préc") || strstr(p, "prev");
	if (A.open) {
		step(back ? -1 : 1);
		return;
	}
	A.vue = false;
	struct output *o = focused_output();
	if (!o || !load())
		return;
	A.open = true;
	A.shown = A.kbd = false;
	A.finish = 0;
	A.t0 = now_s();
	/* la fenêtre active est en 1re place : Alt + Tab va sur la suivante, Alt + Maj + Tab sur la dernière */
	A.sel = A.w[0].focused ? (back ? A.n - 1 : 1 % A.n) : (back ? A.n - 1 : 0);
	memset(A.hit, 0, sizeof A.hit);
	overlay_open(o);
}

void alttab_mods(bool alt)
{
	if (!A.open || A.vue) /* la vue d'ensemble reste ouverte sans touche tenue */
		return;
	A.kbd = true;
	if (!alt && !A.finish)
		A.finish = 1; /* Alt relâché : on y va */
}

/* flèches haut et bas : la carte la plus proche, une ligne plus loin */
static void ligne(int d)
{
	if (A.sel < 0 || A.sel >= A.n)
		return;
	struct rect c = A.hit[A.sel];
	double mieux = 1e9;
	int but = -1;
	for (int i = 0; i < A.n; i++) {
		double dy = (A.hit[i].y - c.y) * d;
		double e = dy * 10 + fabs(A.hit[i].x + A.hit[i].w / 2 - c.x - c.w / 2);
		if (dy >= 1 && e < mieux) {
			mieux = e;
			but = i;
		}
	}
	if (but >= 0) {
		A.sel = but;
		mark_dirty(SURF_ALTTAB);
	}
}

void alttab_key(uint32_t sym)
{
	if (!A.open || A.finish)
		return;
	if (A.vue && (sym == XKB_KEY_Up || sym == XKB_KEY_Down)) {
		ligne(sym == XKB_KEY_Up ? -1 : 1);
		return;
	}
	switch (sym) {
	case XKB_KEY_Escape:
		A.finish = 2;
		break;
	case XKB_KEY_Return:
	case XKB_KEY_KP_Enter:
	case XKB_KEY_space:
		A.finish = 1;
		break;
	case XKB_KEY_Tab:
	case XKB_KEY_Right:
	case XKB_KEY_Down:
		step(1);
		break;
	case XKB_KEY_ISO_Left_Tab: /* Maj + Tab */
	case XKB_KEY_Left:
	case XKB_KEY_Up:
		step(-1);
		break;
	case XKB_KEY_Home:
		A.sel = 0;
		mark_dirty(SURF_ALTTAB);
		break;
	case XKB_KEY_End:
		A.sel = A.n - 1;
		mark_dirty(SURF_ALTTAB);
		break;
	case XKB_KEY_Delete: /* comme sous Windows : ferme la fenêtre choisie, la liste reste */
		if (A.sel < A.n) {
			ipc_command("[con_id=%ld] kill", A.w[A.sel].id);
			if (A.vue) /* elle suit les fenêtres : la carte part quand l'appli s'est vraiment fermée */
				break;
			memmove(A.w + A.sel, A.w + A.sel + 1, (A.n - A.sel - 1) * sizeof A.w[0]);
			A.n--;
			if (A.n <= 0)
				A.finish = 2;
			else if (A.sel >= A.n)
				A.sel = A.n - 1;
			mark_dirty(SURF_ALTTAB);
		}
		break;
	}
}

void alttab_pointer(double x, double y, bool click)
{
	if (!A.open || !A.shown)
		return;
	for (int i = 0; i < A.n; i++) {
		struct rect r = A.hit[i];
		if (r.w > 0 && x >= r.x && x <= r.x + r.w && y >= r.y && y <= r.y + r.h) {
			if (A.sel != i) {
				A.sel = i;
				mark_dirty(SURF_ALTTAB);
			}
			if (click)
				A.finish = 1;
			return;
		}
	}
	if (click) /* clic à côté : annuler */
		A.finish = 2;
}

/* ------------------------------ vue d'ensemble ------------------------------ */

/* les bureaux qui existent, puis « nouveau » : le premier numéro libre */
static void vue_bureaux(void)
{
	A.nd = 0;
	for (int i = 0; i < S.nws && A.nd < MAX_WS; i++, A.nd++) {
		A.d[A.nd].num = S.ws[i].num;
		snprintf(A.d[A.nd].name, sizeof A.d[0].name, "%s", S.ws[i].name);
	}
	int libre = 1;
	for (int i = 0; i < A.nd; i++)
		if (A.d[i].num == libre) {
			libre++;
			i = -1;
		}
	if (libre <= 10) {
		A.d[A.nd].num = libre;
		A.d[A.nd++].name[0] = '\0';
	}
	if (A.dvise >= A.nd)
		A.dvise = -1;
}

/* (re)lire les fenêtres, en gardant les images déjà prises et la carte choisie */
static void vue_lire(void)
{
	static struct at_win avant[AT_MAX];
	int na = A.n;
	long choisie = A.sel >= 0 && A.sel < na ? A.w[A.sel].id : 0;
	long tenue = A.appui >= 0 && A.appui < na ? A.w[A.appui].id : 0;
	memcpy(avant, A.w, na * sizeof avant[0]);
	load();
	int sel = -1;
	A.appui = -1;
	for (int i = 0; i < A.n; i++) {
		for (int j = 0; j < na; j++)
			if (avant[j].id == A.w[i].id) {
				A.w[i].ap = avant[j].ap;
				if (fabs(avant[j].ratio - A.w[i].ratio) > 0.01) /* le temps qu'elle se redessine */
					A.t_images = now_s() + 0.4;
			}
		if (A.w[i].id == choisie)
			sel = i;
		if (A.w[i].id == tenue)
			A.appui = i;
	}
	if (A.appui < 0) /* celle que la souris tirait s'est fermée */
		A.glisse = false;
	for (int i = 0; i < A.n && sel < 0 && !choisie; i++)
		if (A.w[i].focused)
			sel = i;
	A.sel = sel >= 0 ? sel : A.sel < A.n ? A.sel : A.n > 0 ? A.n - 1 : 0;
	if (A.survol >= A.n)
		A.survol = -1;
	vue_bureaux();
	apercus_start();
	mark_dirty(SURF_ALTTAB);
}

void vue_ouvrir(void)
{
	if (A.open) { /* la même touche la referme */
		if (A.vue)
			A.finish = 2;
		return;
	}
	struct output *o = focused_output();
	if (!o)
		return;
	ipc_refresh_workspaces();
	A.vue = true;
	A.n = A.sel = 0;
	A.survol = A.appui = A.dvise = -1;
	A.glisse = false;
	A.t_images = 0;
	A.finish = 0;
	memset(A.hit, 0, sizeof A.hit);
	vue_lire();
	A.open = A.shown = A.kbd = true;
	A.t0 = A.t_shown = now_s();
	overlay_open(o);
}

void vue_evenement(void)
{
	if (A.open && A.vue && !A.finish)
		vue_lire();
}

struct rect vue_croix(struct rect c)
{
	return (struct rect){ c.x + c.w - 30, c.y + 6, 22, 22 };
}

static bool dans(struct rect r, double x, double y)
{
	return r.w > 0 && x >= r.x && x <= r.x + r.w && y >= r.y && y <= r.y + r.h;
}

/* la carte i va sur le bureau d */
static void vue_deplacer(int i, int d)
{
	const struct at_win *w = &A.w[i];
	if (!strcmp(w->ws, A.d[d].name))
		return;
	if (ws_rank(w->ws) == MAX_WS) /* réduite : elle revient d'abord */
		ipc_command("[con_id=%ld] scratchpad show", w->id);
	if (A.d[d].name[0])
		ipc_command("[con_id=%ld] move container to workspace \"%s\"", w->id, A.d[d].name);
	else
		ipc_command("[con_id=%ld] move container to workspace number %d", w->id, A.d[d].num);
	ipc_refresh_workspaces();
	/* sway a pu suivre la fenêtre : on reste sur le bureau où l'on était */
	for (int i = 0; i < S.nws; i++)
		if (S.ws[i].focused && strcmp(S.ws[i].name, A.cur_ws)) {
			ipc_command("workspace \"%s\"", A.cur_ws);
			ipc_refresh_workspaces();
			break;
		}
	vue_lire();
}

void vue_souris(double x, double y)
{
	if (!A.open)
		return;
	A.mx = x;
	A.my = y;
	if (A.appui >= 0 && !A.glisse && hypot(x - A.ax, y - A.ay) > 8)
		A.glisse = true;
	int carte = -1, bureau = -1;
	for (int i = 0; i < A.n; i++)
		if (dans(A.hit[i], x, y))
			carte = i;
	for (int i = 0; i < A.nd; i++)
		if (dans(A.d[i].r, x, y))
			bureau = i;
	if (carte == A.survol && bureau == A.dvise && !A.glisse && carte < 0)
		return;
	A.survol = carte;
	A.dvise = bureau;
	if (carte >= 0 && !A.glisse)
		A.sel = carte;
	mark_dirty(SURF_ALTTAB);
}

void vue_bouton(uint32_t button, bool down)
{
	if (!A.open || A.finish)
		return;
	if (down) {
		vue_souris(A.mx, A.my); /* les cartes ont pu bouger sous une souris immobile */
		if (button == BTN_LEFT) {
			A.appui = A.survol;
			A.ax = A.mx;
			A.ay = A.my;
		} else if (button == BTN_MIDDLE && A.survol >= 0) {
			ipc_command("[con_id=%ld] kill", A.w[A.survol].id);
		}
		return;
	}
	if (button != BTN_LEFT)
		return;
	int carte = A.appui;
	A.appui = -1;
	if (A.glisse) { /* lâchée sur un bureau : elle y va ; ailleurs : rien */
		A.glisse = false;
		mark_dirty(SURF_ALTTAB);
		if (carte >= 0 && carte < A.n && A.dvise >= 0)
			vue_deplacer(carte, A.dvise);
	} else if (A.dvise >= 0) {
		A.finish = 3;
	} else if (carte >= 0 && carte == A.survol) {
		if (dans(vue_croix(A.hit[carte]), A.mx, A.my)) {
			ipc_command("[con_id=%ld] kill", A.w[carte].id);
		} else {
			A.sel = carte;
			A.finish = 1;
		}
	} else if (carte < 0 && A.survol < 0) { /* clic à côté : on referme */
		A.finish = 2;
	}
}

void alttab_tick(void)
{
	if (!A.open)
		return;
	double t = now_s();
	if (!A.shown && t - A.t0 >= AT_SHOW_DELAY) {
		A.shown = true;
		A.t_shown = t;
		apercus_start();
		mark_dirty(SURF_ALTTAB);
	}
	if (A.vue && A.t_images > 0 && t >= A.t_images) {
		A.t_images = 0;
		apercus_refaire();
	}
	if (A.shown && t - A.t_shown < 0.2)
		mark_dirty(SURF_ALTTAB); /* fondu d'entrée */
	/* aucun état des touches reçu : le clavier qui a tapé Alt + Tab a déjà disparu (clavier
	 * virtuel, débranché…), donc Alt n'est plus tenu : comme un appui rapide */
	if (!A.kbd && t - A.t0 > 0.4 && !A.finish)
		A.finish = 1;
}

void alttab_poll(void)
{
	if (!A.open || !A.finish)
		return;
	long id = A.finish == 1 && A.sel >= 0 && A.sel < A.n ? A.w[A.sel].id : 0;
	int bureau = A.finish == 3 && A.dvise < A.nd ? A.dvise : -1;
	A.open = A.shown = false;
	A.finish = 0;
	overlay_close();
	wl_display_roundtrip(S.display); /* la liste a rendu le clavier avant qu'on change de fenêtre */
	if (id)
		ipc_command("[con_id=%ld] focus", id);
	else if (bureau >= 0 && A.d[bureau].name[0])
		ipc_command("workspace \"%s\"", A.d[bureau].name);
	else if (bureau >= 0)
		ipc_command("workspace number %d", A.d[bureau].num);
}
