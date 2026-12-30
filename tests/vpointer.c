/*
 * Souris virtuelle pour les tests (protocole wlr-virtual-pointer).
 * Contrairement à wlrctl, elle attend que les applis se soient raccordées
 * à la nouvelle souris avant de cliquer.
 *
 *   vpointer W H click X Y [left|right|middle]
 *   vpointer W H drag X1 Y1 X2 Y2
 *   vpointer W H move X Y
 *   vpointer W H wheel X Y CRANS             (molette ; négatif : vers le haut)
 *   vpointer W H trace X1 Y1 X2 Y2 X3 Y3 …   (bouton gauche tenu le long du tracé)
 */
#define _POSIX_C_SOURCE 200809L
#include <linux/input-event-codes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wayland-client.h>

#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"

static struct wl_seat *seat;
static struct zwlr_virtual_pointer_manager_v1 *mgr;

static void global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver)
{
	(void)d; (void)ver;
	if (!strcmp(iface, wl_seat_interface.name) && !seat)
		seat = wl_registry_bind(r, name, &wl_seat_interface, 1);
	else if (!strcmp(iface, zwlr_virtual_pointer_manager_v1_interface.name))
		mgr = wl_registry_bind(r, name, &zwlr_virtual_pointer_manager_v1_interface, 1);
}
static void global_remove(void *d, struct wl_registry *r, uint32_t n) { (void)d; (void)r; (void)n; }
static const struct wl_registry_listener reg = { global, global_remove };

static void pause_ms(long ms)
{
	struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
	nanosleep(&ts, NULL);
}

static uint32_t now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int main(int argc, char **argv)
{
	if (argc < 6) {
		fprintf(stderr, "usage : vpointer W H click X Y [bouton [ms]] | dblclick X Y | menu X1 Y1 X2 Y2 [ms] | drag X1 Y1 X2 Y2 [left|right [ms]] | move X Y [ms]\n");
		return 2;
	}
	struct wl_display *dpy = wl_display_connect(NULL);
	if (!dpy)
		return 1;
	struct wl_registry *r = wl_display_get_registry(dpy);
	wl_registry_add_listener(r, &reg, NULL);
	wl_display_roundtrip(dpy);
	if (!mgr) {
		fprintf(stderr, "vpointer : protocole absent\n");
		return 1;
	}
	uint32_t W = atoi(argv[1]), H = atoi(argv[2]);
	struct zwlr_virtual_pointer_v1 *p = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(mgr, seat);
	wl_display_roundtrip(dpy);
	pause_ms(400); /* le temps que les applis récupèrent la souris */
#define MOVE(x, y) do { zwlr_virtual_pointer_v1_motion_absolute(p, now_ms(), (x), (y), W, H); \
	zwlr_virtual_pointer_v1_frame(p); wl_display_roundtrip(dpy); pause_ms(120); } while (0)
#define BTN(b, st) do { zwlr_virtual_pointer_v1_button(p, now_ms(), (b), (st)); \
	zwlr_virtual_pointer_v1_frame(p); wl_display_roundtrip(dpy); pause_ms(120); } while (0)
	const char *cmd = argv[3];
	if (!strcmp(cmd, "move")) {
		MOVE(atoi(argv[4]) > 6 ? atoi(argv[4]) - 6 : 6, atoi(argv[5])); /* une vraie souris passe par plusieurs points */
		MOVE(atoi(argv[4]), atoi(argv[5]));
		if (argc > 6) /* garder la souris là (capture d'un survol) */
			pause_ms(atoi(argv[6]));
	} else if (!strcmp(cmd, "click")) {
		uint32_t b = BTN_LEFT;
		if (argc > 6 && !strcmp(argv[6], "right")) b = BTN_RIGHT;
		if (argc > 6 && !strcmp(argv[6], "middle")) b = BTN_MIDDLE;
		MOVE(atoi(argv[4]), atoi(argv[5]));
		BTN(b, WL_POINTER_BUTTON_STATE_PRESSED);
		BTN(b, WL_POINTER_BUTTON_STATE_RELEASED);
		if (argc > 7) /* garder la souris là après le clic (menus) */
			pause_ms(atoi(argv[7]));
	} else if (!strcmp(cmd, "wheel") && argc >= 7) {
		int n = atoi(argv[6]), s = n < 0 ? -1 : 1;
		MOVE(atoi(argv[4]) - 6, atoi(argv[5]));
		MOVE(atoi(argv[4]), atoi(argv[5]));
		for (int i = 0; i < n * s; i++) {
			zwlr_virtual_pointer_v1_axis_source(p, WL_POINTER_AXIS_SOURCE_WHEEL);
			zwlr_virtual_pointer_v1_axis_discrete(p, now_ms(), WL_POINTER_AXIS_VERTICAL_SCROLL, wl_fixed_from_int(15 * s), s);
			zwlr_virtual_pointer_v1_frame(p);
			wl_display_roundtrip(dpy);
			pause_ms(80);
		}
		pause_ms(300);
	} else if (!strcmp(cmd, "menu") && argc >= 8) {
		/* clic droit en (X1,Y1), pause, puis clic gauche en (X2,Y2), avec la même souris */
		MOVE(atoi(argv[4]), atoi(argv[5]));
		BTN(BTN_RIGHT, WL_POINTER_BUTTON_STATE_PRESSED);
		BTN(BTN_RIGHT, WL_POINTER_BUTTON_STATE_RELEASED);
		pause_ms(argc > 8 ? atoi(argv[8]) : 1500);
		MOVE(atoi(argv[6]), atoi(argv[7]));
		BTN(BTN_LEFT, WL_POINTER_BUTTON_STATE_PRESSED);
		BTN(BTN_LEFT, WL_POINTER_BUTTON_STATE_RELEASED);
	} else if (!strcmp(cmd, "dblclick")) {
		MOVE(atoi(argv[4]), atoi(argv[5]));
		for (int i = 0; i < 2; i++) {
			BTN(BTN_LEFT, WL_POINTER_BUTTON_STATE_PRESSED);
			BTN(BTN_LEFT, WL_POINTER_BUTTON_STATE_RELEASED);
		}
	} else if (!strcmp(cmd, "trace") && argc >= 8) {
		MOVE(atoi(argv[4]), atoi(argv[5]));
		BTN(BTN_LEFT, WL_POINTER_BUTTON_STATE_PRESSED);
		for (int i = 6; i + 1 < argc; i += 2) {
			int xa = atoi(argv[i - 2]), ya = atoi(argv[i - 1]), xb = atoi(argv[i]), yb = atoi(argv[i + 1]);
			for (int k = 1; k <= 10; k++)
				MOVE(xa + (xb - xa) * k / 10, ya + (yb - ya) * k / 10);
		}
		BTN(BTN_LEFT, WL_POINTER_BUTTON_STATE_RELEASED);
	} else if (!strcmp(cmd, "drag") && argc >= 8) {
		int x1 = atoi(argv[4]), y1 = atoi(argv[5]), x2 = atoi(argv[6]), y2 = atoi(argv[7]);
		uint32_t b = argc > 8 && !strcmp(argv[8], "right") ? BTN_RIGHT : BTN_LEFT;
		int hold = argc > 9 ? atoi(argv[9]) : 0; /* geste lent : petits pas, pause avant de lâcher */
		int steps = hold ? 24 : 8;
		MOVE(x1, y1);
		BTN(b, WL_POINTER_BUTTON_STATE_PRESSED);
		for (int i = 1; i <= steps; i++)
			MOVE(x1 + (x2 - x1) * i / steps, y1 + (y2 - y1) * i / steps);
		if (hold) {
			for (int i = 0; i < hold / 150; i++) /* la souris frémit sur place, comme une vraie main */
				MOVE(x2 + (i & 1), y2);
		}
		BTN(b, WL_POINTER_BUTTON_STATE_RELEASED);
	}
	pause_ms(200);
	zwlr_virtual_pointer_v1_destroy(p);
	wl_display_roundtrip(dpy);
	wl_display_disconnect(dpy);
	return 0;
}
