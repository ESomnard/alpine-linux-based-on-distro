/*
 * plume-shell — Alt + Tab comme sous Windows.
 *
 * sway envoie la touche par l'IPC (« bindsym Mod1+Tab nop plume-alttab suivante ») :
 * pas de programme à lancer, la liste s'ouvre tout de suite. Elle prend le clavier
 * (surface layer-shell exclusive) pour savoir quand Alt est relâché.
 *   - Alt + Tab tapé vite : on revient sur la fenêtre d'avant, sans rien afficher ;
 *   - Alt tenu : la liste avec l'aperçu de chaque fenêtre (la plus récente d'abord) ; Tab / Maj + Tab / flèches pour choisir,
 *     Suppr ferme la fenêtre choisie, Échap annule, relâcher Alt y va. Un clic aussi.
 */
#include "shell.h"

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

static void walk(struct json *n, struct at_win *out, int *cnt)
{
	if (!n)
		return;
	const char *type = json_str(n, "type");
	const char *was = walk_ws;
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
		struct json *r = json_get(n, "rect");
		double rw = json_num(r, "width"), rh = json_num(r, "height");
		w->ratio = rw > 0 && rh > 0 ? rw / rh : 1.6;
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
	qsort(all, n, sizeof all[0], by_rank);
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
	bool back = strstr(p, "prec") || strstr(p, "préc") || strstr(p, "prev");
	if (A.open) {
		step(back ? -1 : 1);
		return;
	}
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
	if (!A.open)
		return;
	A.kbd = true;
	if (!alt && !A.finish)
		A.finish = 1; /* Alt relâché : on y va */
}

void alttab_key(uint32_t sym)
{
	if (!A.open || A.finish)
		return;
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
	A.open = A.shown = false;
	A.finish = 0;
	overlay_close();
	wl_display_roundtrip(S.display); /* la liste a rendu le clavier avant qu'on change de fenêtre */
	if (id)
		ipc_command("[con_id=%ld] focus", id);
}
