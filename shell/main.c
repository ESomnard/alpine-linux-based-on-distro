/* plume-shell — surfaces layer-shell (barre + dock), souris, événements sway, boucle. */
#include "shell.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-cursor.h>
#include <xkbcommon/xkbcommon.h>

#include "wlr-layer-shell-unstable-v1-client-protocol.h"

struct shell S;

double now_s(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

void mark_dirty(enum surf_kind kind)
{
	if (kind == SURF_ALTTAB) {
		A.surf.dirty = true;
		return;
	}
#ifdef PLUME_VOID
	if (S.taches) /* tout est dans la même barre */
		kind = SURF_DOCK;
#endif
	struct output *o;
	wl_list_for_each(o, &S.outputs, link) {
		if (kind == SURF_BAR)
			o->bar.dirty = true;
		else
			o->dock.dirty = true;
	}
}

/* relire bientôt le volume et la saisie : une seule fois, même si vingt événements le demandent ensemble */
static void relire(double dans)
{
	double a = now_s() + dans;
	if (S.relire_a <= 0 || a < S.relire_a)
		S.relire_a = a;
}

void spawn(const char *cmd)
{
	if (!cmd || !*cmd)
		return;
	pid_t p = fork();
	if (p == 0) {
		setsid();
		/* double fork : l'appli ne reste pas rattachée à plume-shell */
		if (fork() == 0) {
			execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
			_exit(127);
		}
		_exit(0);
	}
	if (p > 0)
		while (waitpid(p, NULL, 0) < 0 && errno == EINTR)
			;
}

/* ------------------------------ tampons ------------------------------ */

static void buffer_release(void *data, struct wl_buffer *b)
{
	(void)b;
	((struct buffer *)data)->busy = false;
}
static const struct wl_buffer_listener buffer_listener = { .release = buffer_release };

static void buffer_destroy(struct buffer *b)
{
	if (b->cs) cairo_surface_destroy(b->cs);
	if (b->wl) wl_buffer_destroy(b->wl);
	if (b->data) munmap(b->data, b->size);
	memset(b, 0, sizeof *b);
}

static struct buffer *get_buffer(struct surf *s, int w, int h)
{
	for (int i = 0; i < 2; i++) {
		struct buffer *b = &s->buffers[i];
		if (b->busy)
			continue;
		if (b->wl && (b->w != w || b->h != h))
			buffer_destroy(b);
		if (!b->wl) {
			int stride = cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, w);
			size_t size = (size_t)stride * h;
			int fd = memfd_create("plume-shell", MFD_CLOEXEC);
			if (fd < 0 || ftruncate(fd, size) < 0) {
				if (fd >= 0) close(fd);
				return NULL;
			}
			void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
			if (data == MAP_FAILED) {
				close(fd);
				return NULL;
			}
			struct wl_shm_pool *pool = wl_shm_create_pool(S.shm, fd, size);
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

static void set_dock_input_region(struct surf *s);

static void render(struct surf *s)
{
	if (!s->configured || s->width <= 0 || s->height <= 0)
		return;
	int sc = s->out->scale > 0 ? s->out->scale : 1;
	struct buffer *b = get_buffer(s, s->width * sc, s->height * sc);
	if (!b)
		return;
	cairo_t *cr = cairo_create(b->cs);
	cairo_scale(cr, sc, sc);
#ifdef PLUME_VOID
	if (s->kind == SURF_DOCK) /* largeur du dock changée (loupe, applis) : zone cliquable à jour */
		set_dock_input_region(s);
#endif
	if (s->kind == SURF_BAR)
		draw_bar(s->out, cr, s->width, s->height);
	else if (s->kind == SURF_DOCK)
		draw_dock(s->out, cr, s->width, s->height);
	else
		draw_alttab(cr, s->width, s->height);
	cairo_destroy(cr);
	cairo_surface_flush(b->cs);
	wl_surface_set_buffer_scale(s->surface, sc);
	wl_surface_attach(s->surface, b->wl, 0, 0);
	wl_surface_damage_buffer(s->surface, 0, 0, b->w, b->h);
	wl_surface_commit(s->surface);
	b->busy = true;
	s->dirty = false;
}

/* --------------------------- layer surfaces -------------------------- */

static void set_dock_input_region(struct surf *s)
{
	dock_layout(s->out, s->width, s->height, NULL, NULL);
	struct rect p = s->out->dock_panel;
	struct wl_region *r = wl_compositor_create_region(S.compositor);
#ifdef PLUME_VOID
	if (M.open && M.out == s->out) /* menu ouvert : tout le dock agrandi reçoit les clics */
		wl_region_add(r, 0, 0, s->width, s->height);
	else if (S.taches)
		wl_region_add(r, (int)p.x, (int)p.y, (int)p.w, (int)p.h);
	else if (S.mag > 0.01) /* loupe : les icônes agrandies dépassent du dock */
		wl_region_add(r, (int)p.x, (int)p.y - 34, (int)p.w, (int)p.h + 34);
	else
#endif
	wl_region_add(r, (int)p.x, (int)p.y - 12, (int)p.w, (int)p.h + 12);
	wl_surface_set_input_region(s->surface, r);
	wl_region_destroy(r);
}

#ifdef PLUME_VOID
void dock_relayout(void)
{
	struct output *o;
	wl_list_for_each(o, &S.outputs, link)
		if (o->dock.configured)
			set_dock_input_region(&o->dock);
	if (S.hover_app >= S.napps)
		S.hover_app = -1;
	mark_dirty(SURF_DOCK);
}
#endif

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h)
{
	struct surf *s = data;
	s->width = w;
	s->height = h;
	zwlr_layer_surface_v1_ack_configure(l, serial);
	s->configured = true;
	if (s->kind == SURF_DOCK)
		set_dock_input_region(s);
	render(s);
}

static void destroy_surf(struct surf *s)
{
	if (s == &A.surf)
		apercus_free();
	for (int i = 0; i < 2; i++)
		buffer_destroy(&s->buffers[i]);
	if (s->layer) zwlr_layer_surface_v1_destroy(s->layer);
	if (s->surface) wl_surface_destroy(s->surface);
	s->layer = NULL;
	s->surface = NULL;
	s->configured = false;
}

static void layer_closed(void *data, struct zwlr_layer_surface_v1 *l)
{
	(void)l;
	if (data == &A.surf)
		A.open = A.shown = false;
	destroy_surf(data);
}

static const struct zwlr_layer_surface_v1_listener layer_listener = {
	.configure = layer_configure,
	.closed = layer_closed,
};

static void create_surf(struct output *o, struct surf *s, enum surf_kind kind)
{
	s->kind = kind;
	s->out = o;
	s->surface = wl_compositor_create_surface(S.compositor);
	s->layer = zwlr_layer_shell_v1_get_layer_surface(S.layer_shell, s->surface, o->wl_output,
							 ZWLR_LAYER_SHELL_V1_LAYER_TOP,
							 kind == SURF_BAR ? "plume-bar" : "plume-dock");
	zwlr_layer_surface_v1_add_listener(s->layer, &layer_listener, s);
	if (kind == SURF_BAR) {
		zwlr_layer_surface_v1_set_anchor(s->layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
							   ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
							   ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
		zwlr_layer_surface_v1_set_size(s->layer, 0, BAR_H);
		zwlr_layer_surface_v1_set_exclusive_zone(s->layer, BAR_H);
	} else {
		zwlr_layer_surface_v1_set_anchor(s->layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
							   ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
							   ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
		int h = DOCK_SURF_H, pris = DOCK_PANEL_H + DOCK_MARGIN;
#ifdef PLUME_VOID
		if (S.taches) {
			h = TASK_SURF_H;
			pris = TASK_H;
		}
#endif
		zwlr_layer_surface_v1_set_size(s->layer, 0, h);
		zwlr_layer_surface_v1_set_exclusive_zone(s->layer, pris);
	}
	wl_surface_commit(s->surface);
}

/* Alt + Tab : surface plein écran par-dessus tout, qui prend le clavier (pour voir Alt relâché) */
void overlay_open(struct output *o)
{
	struct surf *s = &A.surf;
	if (s->surface)
		overlay_close();
	s->kind = SURF_ALTTAB;
	s->out = o;
	s->dirty = false;
	s->surface = wl_compositor_create_surface(S.compositor);
	s->layer = zwlr_layer_shell_v1_get_layer_surface(S.layer_shell, s->surface, o->wl_output,
							 ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "plume-alttab");
	zwlr_layer_surface_v1_add_listener(s->layer, &layer_listener, s);
	zwlr_layer_surface_v1_set_anchor(s->layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
						   ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
	zwlr_layer_surface_v1_set_size(s->layer, 0, 0);
	zwlr_layer_surface_v1_set_exclusive_zone(s->layer, -1); /* couvre aussi la barre */
	zwlr_layer_surface_v1_set_keyboard_interactivity(s->layer, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
	wl_surface_commit(s->surface);
	wl_display_flush(S.display);
}

void overlay_close(void)
{
	if (S.ptr_surf == &A.surf)
		S.ptr_surf = NULL;
	destroy_surf(&A.surf);
	A.surf.dirty = false;
}

static void create_output_surfaces(struct output *o)
{
	if (!S.layer_shell || o->dock.surface)
		return;
#ifdef PLUME_VOID
	if (!S.taches)
#endif
		create_surf(o, &o->bar, SURF_BAR);
	create_surf(o, &o->dock, SURF_DOCK);
}

#ifdef PLUME_VOID
/* « swaymsg -t send_tick plume-style » : barre et dock, ou barre des tâches, d'après le choix gardé */
static void style_relire(void)
{
	bool t = style_taches();
	if (t == S.taches)
		return;
	menu_close();
	S.taches = t;
	S.ptr_surf = NULL;
	S.hover_app = S.hover_zone = S.press_app = S.drag_app = -1;
	S.mag = 0;
	struct output *o;
	wl_list_for_each(o, &S.outputs, link) {
		destroy_surf(&o->bar);
		destroy_surf(&o->dock);
		create_output_surfaces(o);
	}
	dock_compose();
}
#endif

/* ------------------------------ écrans ------------------------------- */

static void o_geom(void *d, struct wl_output *w, int32_t x, int32_t y, int32_t pw, int32_t ph, int32_t sp,
		   const char *mk, const char *md, int32_t tr)
{
	(void)d; (void)w; (void)x; (void)y; (void)pw; (void)ph; (void)sp; (void)mk; (void)md; (void)tr;
}
static void o_mode(void *d, struct wl_output *w, uint32_t f, int32_t wd, int32_t h, int32_t r)
{
	(void)d; (void)w; (void)f; (void)wd; (void)h; (void)r;
}
static void o_done(void *d, struct wl_output *w) { (void)d; (void)w; }
static void o_scale(void *d, struct wl_output *w, int32_t s)
{
	(void)w;
	struct output *o = d;
	o->scale = s;
	o->bar.dirty = o->dock.dirty = true;
}
static void o_name(void *d, struct wl_output *w, const char *n)
{
	(void)w;
	struct output *o = d;
	snprintf(o->name, sizeof o->name, "%s", n);
}
static void o_desc(void *d, struct wl_output *w, const char *n) { (void)d; (void)w; (void)n; }

static const struct wl_output_listener output_listener = {
	.geometry = o_geom, .mode = o_mode, .done = o_done, .scale = o_scale, .name = o_name, .description = o_desc,
};

/* ------------------------------ souris ------------------------------- */

static struct surf *find_surf(struct wl_surface *sf)
{
	struct output *o;
	wl_list_for_each(o, &S.outputs, link) {
		if (o->bar.surface == sf) return &o->bar;
		if (o->dock.surface == sf) return &o->dock;
	}
	if (sf && A.surf.surface == sf)
		return &A.surf;
	return NULL;
}

static bool in_rect(struct rect r, double x, double y)
{
	return r.w > 0 && x >= r.x && x <= r.x + r.w && y >= r.y && y <= r.y + r.h;
}

static void update_hover(void)
{
	int h = -1;
	if (S.ptr_surf && S.ptr_surf->kind == SURF_DOCK) {
		struct output *o = S.ptr_surf->out;
		for (int i = 0; i < S.napps; i++) {
			struct rect r = o->hit_app[i];
			r.y -= 10;
			r.h += 14;
			if (in_rect(r, S.px, S.py))
				h = i;
		}
	}
	if (h != S.hover_app) {
		S.hover_app = h;
		mark_dirty(SURF_DOCK);
	}
#ifdef PLUME_VOID
	int z = -1;
	if (S.taches && S.ptr_surf && S.ptr_surf->kind == SURF_DOCK && !M.open)
		for (int i = 0; i < Z_NB; i++)
			if (in_rect(S.ptr_surf->out->zone[i], S.px, S.py))
				z = i;
	if (z != S.hover_zone) {
		S.hover_zone = z;
		mark_dirty(SURF_DOCK);
	}
	/* loupe : suit la souris le long du dock */
	if (S.ptr_surf && S.ptr_surf->kind == SURF_DOCK && !M.open && !S.taches) {
		S.mag_x = S.px;
		S.mag_out = S.ptr_surf->out;
		mark_dirty(SURF_DOCK);
	}
#endif
}

static struct wl_cursor_theme *cursor_theme;
static struct wl_surface *cursor_surface;

static void p_enter(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *sf, wl_fixed_t x, wl_fixed_t y)
{
	(void)d;
	S.ptr_surf = find_surf(sf);
	S.px = wl_fixed_to_double(x);
	S.py = wl_fixed_to_double(y);
	if (cursor_theme) {
		struct wl_cursor *c = wl_cursor_theme_get_cursor(cursor_theme, "left_ptr");
		if (c && c->image_count) {
			struct wl_cursor_image *img = c->images[0];
			wl_surface_attach(cursor_surface, wl_cursor_image_get_buffer(img), 0, 0);
			wl_surface_damage(cursor_surface, 0, 0, img->width, img->height);
			wl_surface_commit(cursor_surface);
			wl_pointer_set_cursor(p, serial, cursor_surface, img->hotspot_x, img->hotspot_y);
		}
	}
	update_hover();
}

static void p_leave(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *sf)
{
	(void)d; (void)p; (void)s; (void)sf;
#ifdef PLUME_VOID
	if (M.open && S.ptr_surf && S.ptr_surf == &M.out->dock)
		menu_close(); /* la souris quitte le dock : le menu se referme */
#endif
	S.ptr_surf = NULL;
	update_hover();
}

static void p_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y)
{
	(void)d; (void)p; (void)t;
	S.px = wl_fixed_to_double(x);
	S.py = wl_fixed_to_double(y);
	if (S.ptr_surf && S.ptr_surf->kind == SURF_ALTTAB) {
		if (A.vue)
			vue_souris(S.px, S.py);
		else
			alttab_pointer(S.px, S.py, false);
		return;
	}
#ifdef PLUME_VOID
	if (M.open) {
		if (S.ptr_surf && S.ptr_surf == &M.out->dock)
			menu_motion(S.px, S.py);
		return;
	}
	/* glisser une icône épinglée : la déplacer dans le dock, ou la tirer dehors pour la retirer */
	if (S.press_app >= 0 && S.press_app < S.napps && S.ptr_surf && S.ptr_surf->kind == SURF_DOCK) {
		struct app *a = &S.apps[S.press_app];
		bool pinned = !a->extra && !a->power && !a->trash && !a->mini_con;
		if (S.drag_app < 0 && pinned && hypot(S.px - S.press_x, S.py - S.press_y) > 6) {
			S.drag_app = S.press_app;
			S.drag_outp = S.ptr_surf->out;
			S.hover_app = -1;
		}
		if (S.drag_app >= 0) {
			S.drag_out = S.py < S.drag_outp->dock_panel.y - 50;
			mark_dirty(SURF_DOCK);
			return;
		}
	}
#endif
	update_hover();
}

static const char *power_cmd(void)
{
	for (int i = 0; i < S.napps; i++)
		if (S.apps[i].power)
			return S.apps[i].cmd;
#ifdef PLUME_VOID
	return "plume-alimentation";
#else
	return "swaynag -t warning -m 'Que faire ?' -B 'Éteindre' 'sudo -n /sbin/poweroff' "
	       "-B 'Redémarrer' 'sudo -n /sbin/reboot' -B 'Déconnexion' 'swaymsg exit'";
#endif
}

/* clic sur un élément de la barre du haut ou de la barre des tâches */
static void click_zone(enum zone z, uint32_t button)
{
	switch (z) {
	case Z_MENU:
		spawn("plume-menu");
		break;
	case Z_VUE:
		vue_ouvrir();
		break;
	case Z_HEURE: /* les notifications reçues (comme sur Mac) */
		spawn("plume-notifications");
		break;
	case Z_BATTERIE:
		spawn("plume-systeme energie");
		break;
	case Z_ETEINDRE:
		spawn(power_cmd());
		break;
	case Z_SON:
		/* clic : panneau son ; clic du milieu : muet (la molette règle le volume) */
		if (button == BTN_MIDDLE)
			volume("wpctl set-mute @DEFAULT_AUDIO_SINK@ toggle; ");
		else
			spawn("command -v plume-son >/dev/null && exec plume-son || exec wpctl set-mute @DEFAULT_AUDIO_SINK@ toggle");
		mark_dirty(SURF_BAR);
		break;
	case Z_BT:
		spawn("command -v plume-bluetooth >/dev/null && exec plume-bluetooth || exec plume-terminal -a plume-btctl -T Bluetooth bluetoothctl");
		break;
	case Z_RESEAU:
		/* wifi : panneau plume-wifi, sinon iwctl dans le terminal */
		spawn("command -v plume-wifi >/dev/null && exec plume-wifi || exec plume-terminal -a plume-iwctl -T 'Wifi — iwctl' iwctl");
		break;
	case Z_MAJ:
		spawn("PLUME_MAJ_FENETRE=1 exec plume-terminal -a plume-maj -T 'Mises à jour' plume-maj");
		break;
	case Z_CLAVIER:
		ipc_command("input type:keyboard xkb_switch_layout next");
		break;
	case Z_BUREAU: /* plume-aimant : toutes les fenêtres se réduisent, puis reviennent */
		free(ipc_query(10, "plume-aimant-bureau")); /* SEND_TICK */
		break;
	case Z_CAPTE: /* qui écoute, qui regarde ; couper le micro, arrêter le partage */
		spawn("command -v plume-visio >/dev/null && exec plume-visio || exec plume-son");
		break;
	case Z_NB:
		break;
	}
}

static void click_bar(struct output *o, uint32_t button)
{
	for (int i = 0; i < S.nws; i++)
		if (in_rect(o->hit_ws[i], S.px, S.py)) {
			if (S.ws[i].focused) /* déjà dessus : la vue d'ensemble */
				vue_ouvrir();
			else
				ipc_command("workspace \"%s\"", S.ws[i].name);
			return;
		}
	for (int z = 0; z < Z_NB; z++)
		if (in_rect(o->zone[z], S.px, S.py)) {
			click_zone(z, button);
			return;
		}
}

static void click_dock(struct output *o, uint32_t button)
{
	for (int i = 0; i < S.napps; i++) {
		struct app *a = &S.apps[i];
		if (!in_rect(o->hit_app[i], S.px, S.py))
			continue;
#ifdef PLUME_VOID
		if (button == BTN_RIGHT && !a->power && a->app_id[0]) { /* clic droit : menu comme sur Mac */
			menu_open(o, i);
			return;
		}
#endif
#ifdef PLUME_VOID
		if (button == BTN_LEFT && a->mini_con) { /* fenêtre réduite : elle revient */
			ipc_command("[con_id=%ld] focus", a->mini_con);
			return;
		}
		if (button == BTN_LEFT && a->trash) {
			spawn(a->cmd);
			return;
		}
		if (button == BTN_LEFT && !a->power && !app_is_running(a) && a->cmd[0])
			a->bounce_t = now_s(); /* rebond jusqu'à l'ouverture */
		if (button == BTN_LEFT && S.taches && app_is_running(a)) {
			appli_clic(o, i);
			return;
		}
#endif
		if (!a->power && button == BTN_LEFT && app_is_running(a)) {
			/* déjà ouvert : on l'affiche */
			ipc_command("[app_id=\"^%s$\"] focus", a->app_id);
			ipc_command("[class=\"^%s$\"] focus", a->app_id);
		} else {
			spawn(a->cmd); /* clic du milieu = nouvelle fenêtre */
		}
		return;
	}
}

static void p_button(void *d, struct wl_pointer *p, uint32_t serial, uint32_t t, uint32_t button, uint32_t state)
{
	(void)d; (void)p; (void)serial; (void)t;
	if (S.ptr_surf && S.ptr_surf->kind == SURF_ALTTAB) {
		if (A.vue) {
			vue_souris(S.px, S.py);
			vue_bouton(button, state == WL_POINTER_BUTTON_STATE_PRESSED);
		} else if (state == WL_POINTER_BUTTON_STATE_PRESSED)
			alttab_pointer(S.px, S.py, true);
		return;
	}
#ifdef PLUME_VOID
	/* dock : bouton gauche relâché -> clic (comme sur Mac), ou fin d'un glisser d'icône */
	if (state == WL_POINTER_BUTTON_STATE_RELEASED && button == BTN_LEFT && S.press_app >= 0) {
		int pa = S.press_app;
		S.press_app = -1;
		if (S.drag_app >= 0) {
			struct output *o = S.drag_outp;
			char label[48];
			snprintf(label, sizeof label, "%s", S.apps[S.drag_app].label);
			if (S.drag_out) {
				dock_remove_label(label);
			} else if (o) {
				int ins = dock_insert_index(o);
				char before[48] = "";
				if (ins >= 0)
					snprintf(before, sizeof before, "%s", S.apps[ins].label);
				dock_move(label, ins >= 0 ? before : NULL);
			}
			S.drag_app = -1;
			S.drag_out = false;
			mark_dirty(SURF_DOCK);
			return;
		}
		if (S.ptr_surf && S.ptr_surf->kind == SURF_DOCK && pa < S.napps &&
		    in_rect(S.ptr_surf->out->hit_app[pa], S.px, S.py)) {
			click_dock(S.ptr_surf->out, BTN_LEFT);
			relire(0.4);
		}
		return;
	}
#endif
	if (state != WL_POINTER_BUTTON_STATE_PRESSED || !S.ptr_surf)
		return;
#ifdef PLUME_VOID
	if (S.hover_zone >= 0 && !M.open) { /* barre des tâches : menu, état, heure… */
		click_zone(S.hover_zone, button);
		relire(0.4);
		return;
	}
	if (S.ptr_surf->kind == SURF_DOCK && button == BTN_LEFT && !M.open) {
		/* bouton gauche enfoncé sur une icône : on attend le relâchement (clic) ou un glisser */
		S.press_app = -1;
		for (int i = 0; i < S.napps; i++)
			if (in_rect(S.ptr_surf->out->hit_app[i], S.px, S.py))
				S.press_app = i;
		S.press_x = S.px;
		S.press_y = S.py;
		return;
	}
	if (M.open) { /* menu ouvert : le clic est pour lui (ou le referme) */
		if (S.ptr_surf == &M.out->dock)
			menu_click(S.px, S.py);
		else
			menu_close();
		return;
	}
#endif
	if (S.ptr_surf->kind == SURF_BAR)
		click_bar(S.ptr_surf->out, button);
	else
		click_dock(S.ptr_surf->out, button);
	relire(0.4);
}

static double axis_acc;
static void p_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t axis, wl_fixed_t v)
{
	(void)d; (void)p; (void)t;
	bool ici = S.ptr_surf && S.ptr_surf->kind == SURF_BAR;
#ifdef PLUME_VOID
	ici = ici || S.hover_zone == Z_SON || S.hover_zone == Z_VUE;
#endif
	if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL || !ici)
		return;
	axis_acc += wl_fixed_to_double(v);
	if (fabs(axis_acc) < 8)
		return;
	bool up = axis_acc < 0;
	axis_acc = 0;
	struct output *o = S.ptr_surf->out;
	if (in_rect(o->zone[Z_SON], S.px, S.py)) {
		volume(up ? "wpctl set-volume -l 1.0 @DEFAULT_AUDIO_SINK@ 5%+; " : "wpctl set-volume @DEFAULT_AUDIO_SINK@ 5%-; ");
		mark_dirty(SURF_BAR);
	} else {
		ipc_command(up ? "workspace prev_on_output" : "workspace next_on_output");
	}
}

static const struct wl_pointer_listener pointer_listener = {
	.enter = p_enter, .leave = p_leave, .motion = p_motion, .button = p_button, .axis = p_axis,
};


#ifdef PLUME_VOID
/* --------- fichiers glissés sur le dock : ouvrir avec l'appli, ou jeter à la corbeille --------- */

static uint32_t dnd_serial;

static void of_offer(void *d, struct wl_data_offer *o, const char *mime)
{
	(void)o;
	if (!strcmp(mime, "text/uri-list"))
		*(bool *)d = true;
}
static void of_src_actions(void *d, struct wl_data_offer *o, uint32_t a) { (void)d; (void)o; (void)a; }
static void of_action(void *d, struct wl_data_offer *o, uint32_t a) { (void)d; (void)o; (void)a; }
static const struct wl_data_offer_listener offer_listener = {
	.offer = of_offer, .source_actions = of_src_actions, .action = of_action,
};
static void offer_free(struct wl_data_offer *o)
{
	if (!o)
		return;
	free(wl_data_offer_get_user_data(o));
	wl_data_offer_destroy(o);
}

static struct output *dnd_out;

/* l'appli (ou la corbeille) sous le fichier glissé, si elle peut le recevoir */
static int drop_app_at(double x, double y)
{
	if (!dnd_out)
		return -1;
	for (int i = 0; i < S.napps; i++) {
		struct app *a = &S.apps[i];
		struct rect r = dnd_out->hit_app[i];
		r.y -= 10;
		r.h += 14;
		if (in_rect(r, x, y) && (a->trash || (a->cmd[0] && !a->power && !a->mini_con)))
			return i;
	}
	return -1;
}

static void dnd_accept(void)
{
	bool *uri = S.offer ? wl_data_offer_get_user_data(S.offer) : NULL;
	bool ok = uri && *uri && S.drop_app >= 0;
	wl_data_offer_accept(S.offer, dnd_serial, ok ? "text/uri-list" : NULL);
	/* copie : le fichier reste où il est (ouvrir avec…) ; la corbeille, elle, le déplace */
	if (ok)
		wl_data_offer_set_actions(S.offer, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY |
						   WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE,
					  S.apps[S.drop_app].trash ? WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE
								   : WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
}

static void dd_data_offer(void *d, struct wl_data_device *dd, struct wl_data_offer *o)
{
	(void)d; (void)dd;
	wl_data_offer_add_listener(o, &offer_listener, calloc(1, sizeof(bool)));
}
static void dd_enter(void *d, struct wl_data_device *dd, uint32_t serial, struct wl_surface *sf, wl_fixed_t x,
		     wl_fixed_t y, struct wl_data_offer *o)
{
	(void)d; (void)dd;
	if (S.offer && S.offer != o && S.offer != S.drop_offer)
		offer_free(S.offer);
	S.offer = o;
	dnd_serial = serial;
	struct surf *s = find_surf(sf);
	dnd_out = s && s->kind == SURF_DOCK ? s->out : NULL;
	S.drop_app = drop_app_at(wl_fixed_to_double(x), wl_fixed_to_double(y));
	if (o)
		dnd_accept();
	mark_dirty(SURF_DOCK);
}
static void dd_leave(void *d, struct wl_data_device *dd)
{
	(void)d; (void)dd;
	if (S.offer && S.offer != S.drop_offer)
		offer_free(S.offer);
	S.offer = NULL;
	if (S.drop_fd < 0)
		S.drop_app = -1;
	mark_dirty(SURF_DOCK);
}
static void dd_motion(void *d, struct wl_data_device *dd, uint32_t t, wl_fixed_t x, wl_fixed_t y)
{
	(void)d; (void)dd; (void)t;
	int a = drop_app_at(wl_fixed_to_double(x), wl_fixed_to_double(y));
	if (a != S.drop_app) {
		S.drop_app = a;
		if (S.offer)
			dnd_accept();
		mark_dirty(SURF_DOCK);
	}
}
static void dd_drop(void *d, struct wl_data_device *dd)
{
	(void)d; (void)dd;
	struct wl_data_offer *o = S.offer;
	S.offer = NULL;
	bool *uri = o ? wl_data_offer_get_user_data(o) : NULL;
	int fds[2];
	if (!o || !uri || !*uri || S.drop_app < 0 || S.drop_fd >= 0 || pipe2(fds, O_CLOEXEC)) {
		offer_free(o);
		S.drop_app = -1;
		return;
	}
	wl_data_offer_receive(o, "text/uri-list", fds[1]);
	close(fds[1]);
	fcntl(fds[0], F_SETFL, O_NONBLOCK);
	S.drop_fd = fds[0];
	S.drop_offer = o;
	free(S.drop_buf);
	S.drop_buf = NULL;
	S.drop_len = 0;
	wl_display_flush(S.display);
}
static void dd_selection(void *d, struct wl_data_device *dd, struct wl_data_offer *o)
{
	(void)d; (void)dd;
	if (o && o != S.offer && o != S.drop_offer)
		offer_free(o);
}
static const struct wl_data_device_listener dd_listener = {
	.data_offer = dd_data_offer, .enter = dd_enter, .leave = dd_leave, .motion = dd_motion,
	.drop = dd_drop, .selection = dd_selection,
};

/* « 'chemin' » pour sh -c (les ' du chemin sont protégés) */
static void sh_quote_append(char *buf, size_t cap, const char *s)
{
	size_t k = strlen(buf);
	if (k + 3 >= cap)
		return;
	buf[k++] = ' ';
	buf[k++] = '\'';
	for (; *s && k + 6 < cap; s++) {
		if (*s == '\'') {
			memcpy(buf + k, "'\\''", 4);
			k += 4;
		} else {
			buf[k++] = *s;
		}
	}
	buf[k++] = '\'';
	buf[k] = '\0';
}

static void dock_drop_read(void)
{
	char tmp[4096];
	for (;;) {
		ssize_t n = read(S.drop_fd, tmp, sizeof tmp);
		if (n > 0) {
			char *nb = realloc(S.drop_buf, S.drop_len + n + 1);
			if (!nb)
				break;
			S.drop_buf = nb;
			memcpy(S.drop_buf + S.drop_len, tmp, n);
			S.drop_len += n;
			S.drop_buf[S.drop_len] = '\0';
			continue;
		}
		if (n < 0 && (errno == EAGAIN || errno == EINTR))
			return;
		break;
	}
	close(S.drop_fd);
	S.drop_fd = -1;
	int ai = S.drop_app;
	S.drop_app = -1;
	if (S.drop_buf && ai >= 0 && ai < S.napps) {
		struct app *a = &S.apps[ai];
		static char cmd[16384];
		snprintf(cmd, sizeof cmd, "%s", a->trash ? "gio trash --" : a->cmd);
		int nfiles = 0;
		for (char *l = strtok(S.drop_buf, "\r\n"); l; l = strtok(NULL, "\r\n")) {
			if (strncmp(l, "file://", 7))
				continue;
			char path[4096];
			const char *s = l + 7;
			if (!strncmp(s, "localhost/", 10))
				s += 9;
			size_t k = 0;
			for (; *s && k + 1 < sizeof path; s++) { /* %20 -> espace… */
				if (*s == '%' && s[1] && s[2]) {
					char h[3] = { s[1], s[2], 0 };
					path[k++] = (char)strtol(h, NULL, 16);
					s += 2;
				} else {
					path[k++] = *s;
				}
			}
			path[k] = '\0';
			sh_quote_append(cmd, sizeof cmd, path);
			nfiles++;
		}
		if (nfiles) {
			spawn(cmd);
			if (!a->trash && !app_is_running(a))
				a->bounce_t = now_s();
		}
	}
	if (S.drop_offer)
		wl_data_offer_finish(S.drop_offer);
	offer_free(S.drop_offer);
	S.drop_offer = NULL;
	free(S.drop_buf);
	S.drop_buf = NULL;
	mark_dirty(SURF_DOCK);
	sys_update();
}
#endif

/* ----------------------- clavier (seulement pour Alt + Tab) ----------------------- */

/* la disposition du clavier, pour lire les touches (Échap, flèches…) quel que soit le clavier */
static struct xkb_context *xkb_ctx;
static struct xkb_keymap *xkb_map;
static struct xkb_state *xkb_st;

static void k_keymap(void *d, struct wl_keyboard *k, uint32_t fmt, int32_t fd, uint32_t size)
{
	(void)d; (void)k;
	char *m = fmt == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 ? mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
	close(fd);
	if (m == MAP_FAILED)
		return;
	if (!xkb_ctx)
		xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	struct xkb_keymap *km = xkb_ctx ? xkb_keymap_new_from_buffer(xkb_ctx, m, strnlen(m, size), XKB_KEYMAP_FORMAT_TEXT_V1,
								    XKB_KEYMAP_COMPILE_NO_FLAGS) : NULL;
	munmap(m, size);
	if (!km)
		return;
	xkb_state_unref(xkb_st);
	xkb_keymap_unref(xkb_map);
	xkb_map = km;
	xkb_st = xkb_state_new(km);
}
static void k_enter(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *sf, struct wl_array *keys)
{
	(void)d; (void)k; (void)serial; (void)sf; (void)keys;
	/* les modificateurs (Alt encore tenu ?) suivent tout de suite : alttab_mods */
}
static void k_leave(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *sf)
{
	(void)d; (void)k; (void)serial; (void)sf;
}
static void k_key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t t, uint32_t key, uint32_t state)
{
	(void)d; (void)k; (void)serial; (void)t;
	if (state == WL_KEYBOARD_KEY_STATE_PRESSED && xkb_st)
		alttab_key(xkb_state_key_get_one_sym(xkb_st, key + 8));
}
static void k_mods(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t dep, uint32_t lat, uint32_t lock,
		   uint32_t group)
{
	(void)d; (void)k; (void)serial;
	if (!xkb_st)
		return;
	xkb_state_update_mask(xkb_st, dep, lat, lock, 0, 0, group);
	alttab_mods(xkb_state_mod_name_is_active(xkb_st, XKB_MOD_NAME_ALT, XKB_STATE_MODS_DEPRESSED) > 0);
}
static void k_repeat(void *d, struct wl_keyboard *k, int32_t rate, int32_t delay)
{
	(void)d; (void)k; (void)rate; (void)delay;
}
static const struct wl_keyboard_listener keyboard_listener = {
	.keymap = k_keymap, .enter = k_enter, .leave = k_leave, .key = k_key, .modifiers = k_mods,
	.repeat_info = k_repeat,
};

static void seat_caps(void *d, struct wl_seat *s, uint32_t caps)
{
	(void)d;
	if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !S.keyboard) {
		S.keyboard = wl_seat_get_keyboard(s);
		wl_keyboard_add_listener(S.keyboard, &keyboard_listener, NULL);
	} else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && S.keyboard) {
		wl_keyboard_release(S.keyboard);
		S.keyboard = NULL;
	}
	if ((caps & WL_SEAT_CAPABILITY_POINTER) && !S.pointer) {
		S.pointer = wl_seat_get_pointer(s);
		wl_pointer_add_listener(S.pointer, &pointer_listener, NULL);
	}
#ifdef PLUME_VOID
	/* plus aucune souris (débranchée, Bluetooth déconnecté) : on lâche l'ancienne, sinon la
	 * barre et le dock restent sourds quand une souris revient */
	else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && S.pointer) {
		wl_pointer_release(S.pointer);
		S.pointer = NULL;
		S.ptr_surf = NULL;
	}
#endif
}
static void seat_name(void *d, struct wl_seat *s, const char *n) { (void)d; (void)s; (void)n; }
static const struct wl_seat_listener seat_listener = { .capabilities = seat_caps, .name = seat_name };

/* ------------------------------ registre ----------------------------- */

static uint32_t minv(uint32_t a, uint32_t b) { return a < b ? a : b; }

static void reg_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver)
{
	(void)d;
	if (apercu_global(r, name, iface))
		return;
	if (!strcmp(iface, wl_compositor_interface.name))
		S.compositor = wl_registry_bind(r, name, &wl_compositor_interface, minv(ver, 4));
	else if (!strcmp(iface, wl_shm_interface.name))
		S.shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
	else if (!strcmp(iface, wl_seat_interface.name) && !S.seat) {
		S.seat = wl_registry_bind(r, name, &wl_seat_interface, minv(ver, 4));
		wl_seat_add_listener(S.seat, &seat_listener, NULL);
	} else if (!strcmp(iface, zwlr_layer_shell_v1_interface.name))
		S.layer_shell = wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, minv(ver, 4));
#ifdef PLUME_VOID
	else if (!strcmp(iface, wl_data_device_manager_interface.name) && ver >= 3)
		S.ddm = wl_registry_bind(r, name, &wl_data_device_manager_interface, 3);
#endif
	else if (!strcmp(iface, wl_output_interface.name)) {
		struct output *o = calloc(1, sizeof *o);
		o->scale = 1;
		o->global_name = name;
		o->wl_output = wl_registry_bind(r, name, &wl_output_interface, minv(ver, 4));
		wl_output_add_listener(o->wl_output, &output_listener, o);
		wl_list_insert(&S.outputs, &o->link);
		if (S.layer_shell)
			create_output_surfaces(o); /* écran branché plus tard */
	}
}

static void reg_remove(void *d, struct wl_registry *r, uint32_t name)
{
	(void)d; (void)r;
	struct output *o, *tmp;
	wl_list_for_each_safe(o, tmp, &S.outputs, link) {
		if (o->global_name != name)
			continue;
		if (S.ptr_surf == &o->bar || S.ptr_surf == &o->dock)
			S.ptr_surf = NULL;
		if (A.surf.out == o) {
			overlay_close();
			A.open = A.shown = false;
			A.surf.out = NULL;
		}
		destroy_surf(&o->bar);
		destroy_surf(&o->dock);
		wl_output_destroy(o->wl_output);
		wl_list_remove(&o->link);
		free(o);
	}
}

static const struct wl_registry_listener reg_listener = { .global = reg_global, .global_remove = reg_remove };

/* ------------------------------ boucle ------------------------------- */

/* un pas d'animation, de dt secondes ; reste-t-il quelque chose à animer ? (dt = 0 : seulement la question) */
static bool animate(double dt)
{
	bool moving = false, encore = false;
	double k = dt / 0.12;
	if (k > 1) k = 1;
	for (int i = 0; i < S.napps; i++) {
		double target = i == S.hover_app ? 1 : 0;
		double v = S.apps[i].hover + (target - S.apps[i].hover) * k;
		if (fabs(v - target) < 0.01)
			v = target;
		if (v != S.apps[i].hover) {
			S.apps[i].hover = v;
			moving = true;
		}
		encore = encore || v != target;
	}
#ifdef PLUME_VOID
	struct output *mo = S.ptr_surf && S.ptr_surf->kind == SURF_DOCK ? S.ptr_surf->out : NULL;
	bool on = mo && !M.open && !S.taches && S.drag_app < 0 && S.py >= mo->dock_panel.y - 40;
	double target = on ? 1 : 0, km = dt / 0.10 > 1 ? 1 : dt / 0.10;
	double v = S.mag + (target - S.mag) * km;
	if (fabs(v - target) < 0.01)
		v = target;
	if (v != S.mag) {
		S.mag = v;
		moving = true;
	}
	encore = encore || v != target;
	for (int i = 0; i < S.napps; i++)
		if (S.apps[i].bounce_t > 0)
			moving = encore = true;
#endif
	if (moving)
		mark_dirty(SURF_DOCK);
	return encore;
}

static bool a_dessiner(void)
{
	struct output *o;
	wl_list_for_each(o, &S.outputs, link)
		if ((o->bar.dirty && o->bar.configured) || (o->dock.dirty && o->dock.configured))
			return true;
	return A.surf.dirty && A.surf.configured;
}

static void handle_ipc_event(void)
{
	uint32_t type;
	char *ev = ipc_recv(S.ipc_ev, &type);
	if (!ev) {
		close(S.ipc_ev);
		S.ipc_ev = -1;
		return;
	}
	type &= 0x7fffffff;
	if (type == 0) {               /* workspace */
		ipc_refresh_workspaces();
		ipc_refresh_tree();
		vue_evenement();
	} else if (type == 3) {        /* window */
		alttab_window_event(ev);
		ipc_refresh_tree();
		if (A.open && A.vue) {
			ipc_refresh_workspaces();
			vue_evenement();
		}
	} else if (type == 5) {        /* binding : « nop plume-alttab … » (Alt + Tab) */
		struct json *j = json_parse(ev);
		const char *cmd = j ? json_str(json_get(j, "binding"), "command") : "";
		if (!strncmp(cmd, "nop plume-alttab", 16))
			alttab_binding(cmd);
		else if (strstr(cmd, "wpctl") || strstr(cmd, "plume-touches son") || strstr(cmd, "pinyin"))
			relire(0.4); /* le temps que ce soit fait */
		json_free(j);
	} else if (type == 7) {        /* tick : « swaymsg -t send_tick plume-vue » (geste à trois doigts, scripts) */
		struct json *j = json_parse(ev);
		if (j && !strcmp(json_str(j, "payload"), "plume-vue"))
			vue_ouvrir();
		if (j && !strcmp(json_str(j, "payload"), "plume-etat")) /* un panneau vient de régler le son, la saisie… */
			relire(0.1);
#ifdef PLUME_VOID
		if (j && !strcmp(json_str(j, "payload"), "plume-style"))
			style_relire();
#endif
		json_free(j);
	} else if (type == 15) {       /* input */
		relire(0.1);
	}
	free(ev);
}

int main(int argc, char **argv)
{
	(void)argc; (void)argv; /* sway passe « -b <bar_id> » : ignoré */
	signal(SIGPIPE, SIG_IGN);
	wl_list_init(&S.outputs);
	S.hover_app = -1;
	S.vol = -1;
#ifdef PLUME_VOID
	S.press_app = S.drag_app = S.drop_app = S.hover_zone = -1;
	S.drop_fd = -1;
	S.taches = style_taches();
#endif

	S.display = wl_display_connect(NULL);
	if (!S.display) {
		fprintf(stderr, "plume-shell : pas de connexion Wayland\n");
		return 1;
	}
	struct wl_registry *reg = wl_display_get_registry(S.display);
	wl_registry_add_listener(reg, &reg_listener, NULL);
	wl_display_roundtrip(S.display);
	if (!S.compositor || !S.shm || !S.layer_shell) {
		fprintf(stderr, "plume-shell : le compositeur ne gère pas wlr-layer-shell\n");
		return 1;
	}
	wl_display_roundtrip(S.display); /* noms et échelles des écrans */

#ifdef PLUME_VOID
	if (S.ddm && S.seat) { /* fichiers glissés sur le dock */
		S.dd = wl_data_device_manager_get_data_device(S.ddm, S.seat);
		wl_data_device_add_listener(S.dd, &dd_listener, NULL);
	}
#endif
	cursor_theme = wl_cursor_theme_load(NULL, 24, S.shm);
	cursor_surface = wl_compositor_create_surface(S.compositor);

	S.ipc_cmd = ipc_connect();
	S.ipc_ev = ipc_connect();
	if (S.ipc_ev >= 0) {
		ipc_send(S.ipc_ev, 2, "[\"workspace\",\"window\",\"binding\",\"tick\",\"input\"]"); /* SUBSCRIBE */
		free(ipc_recv(S.ipc_ev, NULL));
	}
	apps_load();
	if (getenv("PLUME_SHELL_HOVER")) { /* aperçu/tests : survol simulé */
		S.hover_app = atoi(getenv("PLUME_SHELL_HOVER"));
		if (S.hover_app >= 0 && S.hover_app < S.napps)
			S.apps[S.hover_app].hover = 1;
	}
	sys_update();
	ipc_refresh_workspaces();
	ipc_refresh_tree();
	alttab_seed();

	struct output *o;
	wl_list_for_each(o, &S.outputs, link)
		create_output_surfaces(o);

	double last = now_s(), last_sys = last;
	int last_min = -1;
	S.running_loop = true;
	while (S.running_loop) {
		while (wl_display_prepare_read(S.display) != 0)
			wl_display_dispatch_pending(S.display);
		wl_display_flush(S.display);
		/* 30 images par seconde quand quelque chose bouge ; sinon la barre dort jusqu'aux prochaines mesures, ou
		 * jusqu'à la minute suivante */
		struct timespec h;
		clock_gettime(CLOCK_REALTIME, &h);
		double t = now_s(), quand = fmin(last_sys + 2, t + 60 - h.tv_sec % 60 - h.tv_nsec / 1e9);
		if (S.relire_a > 0)
			quand = fmin(quand, S.relire_a);
		if (A.open || animate(0) || a_dessiner())
			quand = fmin(quand, last + 0.033);
		struct pollfd fds[3] = {
			{ .fd = wl_display_get_fd(S.display), .events = POLLIN },
			{ .fd = S.ipc_ev, .events = POLLIN },
#ifdef PLUME_VOID
			{ .fd = S.drop_fd, .events = POLLIN },
#else
			{ .fd = -1, .events = 0 },
#endif
		};
		if (poll(fds, 3, quand > t ? (int)ceil((quand - t) * 1000) : 0) < 0) {
			wl_display_cancel_read(S.display);
			if (errno == EINTR)
				continue;
			break;
		}
		if (fds[0].revents & POLLIN) {
			if (wl_display_read_events(S.display) < 0)
				break;
		} else {
			wl_display_cancel_read(S.display);
		}
		if (fds[0].revents & (POLLERR | POLLHUP))
			break;
		if (wl_display_dispatch_pending(S.display) < 0)
			break;
		if (S.ipc_ev >= 0 && (fds[1].revents & (POLLIN | POLLHUP)))
			handle_ipc_event();
		alttab_poll();
#ifdef PLUME_VOID
		if (S.drop_fd >= 0 && (fds[2].revents & (POLLIN | POLLHUP | POLLERR)))
			dock_drop_read();
#endif
		t = now_s();
		if (t < quand) /* réveillée par un événement : ce qu'il a changé est dessiné au tour suivant */
			continue;
		animate(t - last > 0.1 ? 0.033 : t - last); /* (elle dormait : l'animation commence) */
		alttab_tick();
		last = t;
		if (t - last_sys >= 2.0) {
			sys_update();
#ifdef PLUME_VOID
			jeu_signaler();
#endif
			last_sys = t;
		}
		if (S.relire_a > 0 && t >= S.relire_a) {
			S.relire_a = 0;
			sys_relire();
		}
		time_t wall = time(NULL);
		struct tm tm;
		localtime_r(&wall, &tm);
		if (tm.tm_min != last_min) {
			last_min = tm.tm_min;
			mark_dirty(SURF_BAR);
		}
		wl_list_for_each(o, &S.outputs, link) {
			if (o->bar.dirty) render(&o->bar);
			if (o->dock.dirty) render(&o->dock);
		}
		if (A.surf.dirty) render(&A.surf);
	}
	return 0;
}
