/*
 * plume-shell — aperçus des fenêtres dans Alt + Tab.
 *
 * sway (1.12 et plus) sait donner l'image d'une fenêtre, même cachée ou sur un autre bureau :
 * ext-foreign-toplevel-list (les fenêtres) + ext-image-copy-capture (leur image).
 * Chaque image est prise une fois, à l'ouverture de la liste, puis gardée en petit.
 * sway plus ancien, ou capture ratée : pas d'image, la liste montre l'icône de l'appli.
 */
#include "shell.h"

#include <fcntl.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

#include "ext-foreign-toplevel-list-v1-client-protocol.h"
#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"

static struct ext_foreign_toplevel_list_v1 *list;
static struct ext_foreign_toplevel_image_capture_source_manager_v1 *sources;
static struct ext_image_copy_capture_manager_v1 *copies;

/* ------------------------- les fenêtres connues de sway ------------------------- */

struct fen {
	struct wl_list link;
	struct ext_foreign_toplevel_handle_v1 *h;
	char ident[40];
};
static struct wl_list fens;

static void h_closed(void *d, struct ext_foreign_toplevel_handle_v1 *h)
{
	struct fen *f = d;
	ext_foreign_toplevel_handle_v1_destroy(h);
	wl_list_remove(&f->link);
	free(f);
}
static void h_done(void *d, struct ext_foreign_toplevel_handle_v1 *h) { (void)d; (void)h; }
static void h_text(void *d, struct ext_foreign_toplevel_handle_v1 *h, const char *t) { (void)d; (void)h; (void)t; }
static void h_ident(void *d, struct ext_foreign_toplevel_handle_v1 *h, const char *id)
{
	(void)h;
	struct fen *f = d;
	snprintf(f->ident, sizeof f->ident, "%s", id);
}
static const struct ext_foreign_toplevel_handle_v1_listener h_listener = {
	.closed = h_closed, .done = h_done, .title = h_text, .app_id = h_text, .identifier = h_ident,
};

static void l_toplevel(void *d, struct ext_foreign_toplevel_list_v1 *l, struct ext_foreign_toplevel_handle_v1 *h)
{
	(void)d; (void)l;
	struct fen *f = calloc(1, sizeof *f);
	if (!f) {
		ext_foreign_toplevel_handle_v1_destroy(h);
		return;
	}
	f->h = h;
	wl_list_insert(&fens, &f->link);
	ext_foreign_toplevel_handle_v1_add_listener(h, &h_listener, f);
}
static void l_finished(void *d, struct ext_foreign_toplevel_list_v1 *l) { (void)d; (void)l; }
static const struct ext_foreign_toplevel_list_v1_listener l_listener = {
	.toplevel = l_toplevel, .finished = l_finished,
};

bool apercu_global(struct wl_registry *r, uint32_t name, const char *iface)
{
	if (!strcmp(iface, ext_foreign_toplevel_list_v1_interface.name) && !list) {
		wl_list_init(&fens);
		list = wl_registry_bind(r, name, &ext_foreign_toplevel_list_v1_interface, 1);
		ext_foreign_toplevel_list_v1_add_listener(list, &l_listener, NULL);
	} else if (!strcmp(iface, ext_foreign_toplevel_image_capture_source_manager_v1_interface.name)) {
		sources = wl_registry_bind(r, name, &ext_foreign_toplevel_image_capture_source_manager_v1_interface, 1);
	} else if (!strcmp(iface, ext_image_copy_capture_manager_v1_interface.name)) {
		copies = wl_registry_bind(r, name, &ext_image_copy_capture_manager_v1_interface, 1);
	} else {
		return false;
	}
	return true;
}

/* ------------------------------ prise d'une image ------------------------------ */

struct apercu {
	struct ext_image_copy_capture_session_v1 *session;
	struct ext_image_copy_capture_frame_v1 *frame;
	struct wl_buffer *buf;
	void *data;
	size_t size;
	uint32_t w, h, fmt;
	bool has_fmt;
	cairo_surface_t *img; /* le résultat, réduit */
	int rates;            /* captures ratées à la suite */
};
static struct apercu ap[AT_MAX];

/* fin de la capture (réussie ou non) : tout rendre sauf l'image réduite */
static void finish(struct apercu *a)
{
	if (a->frame) ext_image_copy_capture_frame_v1_destroy(a->frame);
	if (a->session) ext_image_copy_capture_session_v1_destroy(a->session);
	if (a->buf) wl_buffer_destroy(a->buf);
	if (a->data) munmap(a->data, a->size);
	a->frame = NULL;
	a->session = NULL;
	a->buf = NULL;
	a->data = NULL;
}

static void f_transform(void *d, struct ext_image_copy_capture_frame_v1 *f, uint32_t t) { (void)d; (void)f; (void)t; }
static void f_damage(void *d, struct ext_image_copy_capture_frame_v1 *f, int32_t x, int32_t y, int32_t w, int32_t h)
{
	(void)d; (void)f; (void)x; (void)y; (void)w; (void)h;
}
static void f_time(void *d, struct ext_image_copy_capture_frame_v1 *f, uint32_t hi, uint32_t lo, uint32_t ns)
{
	(void)d; (void)f; (void)hi; (void)lo; (void)ns;
}

static void f_ready(void *d, struct ext_image_copy_capture_frame_v1 *f)
{
	(void)f;
	struct apercu *a = d;
	if (a->fmt == WL_SHM_FORMAT_ABGR8888 || a->fmt == WL_SHM_FORMAT_XBGR8888) { /* rouge et bleu inversés */
		uint32_t *p = a->data;
		for (size_t i = 0; i < a->size / 4; i++)
			p[i] = (p[i] & 0xff00ff00u) | (p[i] & 0xff) << 16 | (p[i] >> 16 & 0xff);
	}
	bool alpha = a->fmt == WL_SHM_FORMAT_ARGB8888 || a->fmt == WL_SHM_FORMAT_ABGR8888;
	cairo_surface_t *src = cairo_image_surface_create_for_data(
		a->data, alpha ? CAIRO_FORMAT_ARGB32 : CAIRO_FORMAT_RGB24, a->w, a->h, a->w * 4);
	/* réduite au double de sa taille dans la liste : nette aussi sur un écran à l'échelle 2 */
	double k = 2.0 * AT_TW_MAX / a->w, kh = 2.0 * AT_TH / a->h;
	if (kh < k) k = kh;
	if (k > 1) k = 1;
	int w = (int)(a->w * k + 0.5), h = (int)(a->h * k + 0.5);
	if (a->img) /* image reprise : la nouvelle remplace l'ancienne */
		cairo_surface_destroy(a->img);
	a->rates = 0;
	a->img = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w > 0 ? w : 1, h > 0 ? h : 1);
	cairo_t *cr = cairo_create(a->img);
	cairo_scale(cr, k, k);
	cairo_set_source_surface(cr, src, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
	cairo_paint(cr);
	cairo_destroy(cr);
	cairo_surface_destroy(src);
	finish(a);
	mark_dirty(SURF_ALTTAB);
}
static void f_failed(void *d, struct ext_image_copy_capture_frame_v1 *f, uint32_t why)
{
	(void)f; (void)why;
	struct apercu *a = d;
	finish(a);
	if (A.vue && a->rates++ < 5) /* la fenêtre change de taille au même moment : on recommence */
		A.t_images = now_s() + 0.4;
}
static const struct ext_image_copy_capture_frame_v1_listener f_listener = {
	.transform = f_transform, .damage = f_damage, .presentation_time = f_time, .ready = f_ready, .failed = f_failed,
};

static void s_size(void *d, struct ext_image_copy_capture_session_v1 *s, uint32_t w, uint32_t h)
{
	(void)s;
	struct apercu *a = d;
	a->w = w;
	a->h = h;
}
static void s_shm(void *d, struct ext_image_copy_capture_session_v1 *s, uint32_t fmt)
{
	(void)s;
	struct apercu *a = d;
	if (a->has_fmt)
		return;
	if (fmt == WL_SHM_FORMAT_ARGB8888 || fmt == WL_SHM_FORMAT_XRGB8888 || fmt == WL_SHM_FORMAT_ABGR8888 ||
	    fmt == WL_SHM_FORMAT_XBGR8888) {
		a->fmt = fmt;
		a->has_fmt = true;
	}
}
static void s_dev(void *d, struct ext_image_copy_capture_session_v1 *s, struct wl_array *v) { (void)d; (void)s; (void)v; }
static void s_dmabuf(void *d, struct ext_image_copy_capture_session_v1 *s, uint32_t f, struct wl_array *m)
{
	(void)d; (void)s; (void)f; (void)m;
}
static void s_done(void *d, struct ext_image_copy_capture_session_v1 *s)
{
	struct apercu *a = d;
	if (a->frame) /* la fenêtre change de taille pendant la capture : sway dira « failed » */
		return;
	if (!a->has_fmt || !a->w || !a->h || a->w > 16384 || a->h > 16384) {
		finish(a);
		return;
	}
	a->size = (size_t)a->w * a->h * 4;
	int fd = memfd_create("plume-apercu", MFD_CLOEXEC);
	if (fd < 0 || ftruncate(fd, a->size) < 0) {
		if (fd >= 0) close(fd);
		finish(a);
		return;
	}
	void *m = mmap(NULL, a->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (m == MAP_FAILED) {
		close(fd);
		finish(a);
		return;
	}
	a->data = m;
	struct wl_shm_pool *pool = wl_shm_create_pool(S.shm, fd, a->size);
	a->buf = wl_shm_pool_create_buffer(pool, 0, a->w, a->h, a->w * 4, a->fmt);
	wl_shm_pool_destroy(pool);
	close(fd);
	a->frame = ext_image_copy_capture_session_v1_create_frame(s);
	ext_image_copy_capture_frame_v1_add_listener(a->frame, &f_listener, a);
	ext_image_copy_capture_frame_v1_attach_buffer(a->frame, a->buf);
	ext_image_copy_capture_frame_v1_damage_buffer(a->frame, 0, 0, a->w, a->h);
	ext_image_copy_capture_frame_v1_capture(a->frame);
}
static void s_stopped(void *d, struct ext_image_copy_capture_session_v1 *s)
{
	(void)s;
	finish(d);
}
static const struct ext_image_copy_capture_session_v1_listener s_listener = {
	.buffer_size = s_size, .shm_format = s_shm, .dmabuf_device = s_dev, .dmabuf_format = s_dmabuf,
	.done = s_done, .stopped = s_stopped,
};

/* une place qu'aucune fenêtre de la liste n'utilise */
static struct apercu *place_libre(void)
{
	for (int k = 0; k < AT_MAX; k++) {
		bool prise = false;
		for (int i = 0; i < A.n && !prise; i++)
			prise = A.w[i].ap == &ap[k];
		if (prise)
			continue;
		finish(&ap[k]);
		if (ap[k].img)
			cairo_surface_destroy(ap[k].img);
		memset(&ap[k], 0, sizeof ap[k]);
		return &ap[k];
	}
	return NULL;
}

/* une image par fenêtre : celles qui n'en ont pas, ou toutes (« refaire ») */
static void prendre(bool refaire)
{
	if (!list || !sources || !copies)
		return;
	for (int i = 0; i < A.n; i++) {
		struct apercu *a = A.w[i].ap;
		if (!A.w[i].ident[0] || (a && (!refaire || a->session)))
			continue;
		struct fen *f;
		wl_list_for_each(f, &fens, link) {
			if (strcmp(f->ident, A.w[i].ident))
				continue;
			if (!a && !(a = place_libre()))
				return;
			a->w = a->h = 0;
			a->has_fmt = false;
			struct ext_image_capture_source_v1 *src =
				ext_foreign_toplevel_image_capture_source_manager_v1_create_source(sources, f->h);
			a->session = ext_image_copy_capture_manager_v1_create_session(copies, src, 0);
			ext_image_copy_capture_session_v1_add_listener(a->session, &s_listener, a);
			ext_image_capture_source_v1_destroy(src);
			A.w[i].ap = a;
			break;
		}
	}
}

void apercus_start(void) { prendre(false); }
void apercus_refaire(void) { prendre(true); }

void apercus_free(void)
{
	for (int i = 0; i < AT_MAX; i++) {
		finish(&ap[i]);
		if (ap[i].img)
			cairo_surface_destroy(ap[i].img);
		memset(&ap[i], 0, sizeof ap[i]);
		A.w[i].ap = NULL;
	}
}

cairo_surface_t *apercu_image(const struct apercu *a)
{
	return a ? a->img : NULL;
}
