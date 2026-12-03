/* Export du logo PLUME-GOD (PNG 1024 px et SVG) avec le vrai code de l'emblème de term/hud.c.
 * Voir generer.sh. */
#include <cairo.h>
#include <pango/pangocairo.h>
#include <math.h>
#include <string.h>
#include <stdio.h>
#include <stdbool.h>
#include <stdint.h>
#define C_LINE 0x4fb8e0
#define C_WARN 0xe6c86e
#define FONT "JetBrains Mono, DejaVu Sans Mono"
enum { CL_ABSENT, CL_PRET, CL_ECOUTE, CL_ANALYSE, CL_OUTIL, CL_REPONSE, CL_ATTEND };
struct claude_hud { int state; double out,in,level,spin,warn,a1,a2,a3,t; };
struct { struct claude_hud cl; } H;
static double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }
static void rgba(cairo_t *cr, uint32_t c, double a){cairo_set_source_rgba(cr,((c>>16)&255)/255.0,((c>>8)&255)/255.0,(c&255)/255.0,a);}
static double txt(cairo_t *cr, double px, int weight, double ls, uint32_t col, double a, double x, double cy, int align, double maxw, const char *s)
{ PangoLayout *l = pango_cairo_create_layout(cr); PangoFontDescription *fd = pango_font_description_from_string(FONT);
 pango_font_description_set_absolute_size(fd, px * PANGO_SCALE); pango_font_description_set_weight(fd, weight);
 pango_layout_set_font_description(l, fd); pango_font_description_free(fd); pango_layout_set_text(l, s, -1);
 int w,h; pango_layout_get_pixel_size(l,&w,&h); double tx = align==0?x:align==1?x-w/2.0:x-w;
 cairo_move_to(cr,tx,cy-h/2.0); rgba(cr,col,a); pango_cairo_show_layout(cr,l); g_object_unref(l); return w; }
#include PART
#include <cairo-svg.h>

static double frame_t = 3; /* horloge des ailes (seule chose qui bouge dans l'emblème) */

/* pose du logo : plume de face, auréole et rayons bien allumés */
static void draw(cairo_t *cr, double W)
{
	cairo_set_source_rgb(cr, 0x02 / 255.0, 0x06 / 255.0, 0x0b / 255.0);
	cairo_paint(cr);
	struct claude_hud *c = &H.cl;
	c->state = CL_PRET;
	c->level = 0.85;
	c->spin = 0.18;
	c->t = frame_t;
	c->a1 = 0.9;
	c->a2 = 0.6;
	c->a3 = 5.1;
	emblem(cr, W / 2, W / 2, W * 0.46, false);
}

/* l'ancien orbe façon JARVIS (globe holographique), gardé en image : logo/jarvis.png */
static void draw_jarvis(cairo_t *cr, double W)
{
	cairo_set_source_rgb(cr, 0x02 / 255.0, 0x06 / 255.0, 0x0b / 255.0);
	cairo_paint(cr);
	struct claude_hud *c = &H.cl;
	c->state = CL_PRET;
	c->level = 0.85;
	c->spin = 0.18;
	c->t = 3;
	c->a1 = 0.9;
	c->a2 = 0.6;
	c->a3 = 5.1;
	orb(cr, W / 2, W / 2, W * 0.46, false);
}

static void png(const char *f, void (*fn)(cairo_t *, double))
{
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, 1024, 1024);
	cairo_t *cr = cairo_create(s);
	fn(cr, 1024);
	cairo_surface_write_to_png(s, f);
	cairo_destroy(cr);
	cairo_surface_destroy(s);
}

int main(int argc, char **argv)
{
	const char *dir = argc > 1 ? argv[1] : ".";
	char f[4096];
	snprintf(f, sizeof f, "%s/jarvis.png", dir);
	png(f, draw_jarvis);
	/* « frames » : 12 images d'un battement d'ailes, pour vérifier l'animation */
	if (argc > 2 && !strcmp(argv[2], "frames")) {
		for (int i = 0; i < 12; i++) {
			cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, 512, 512);
			cairo_t *cr = cairo_create(s);
			frame_t = 3 + i * (2 * M_PI / 4.0) / 12;
			draw(cr, 512);
			snprintf(f, sizeof f, "%s/frame-%02d.png", dir, i);
			cairo_surface_write_to_png(s, f);
			cairo_destroy(cr);
			cairo_surface_destroy(s);
		}
		return 0;
	}
	snprintf(f, sizeof f, "%s/plume-god.png", dir);
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, 1024, 1024);
	cairo_t *cr = cairo_create(s);
	draw(cr, 1024);
	cairo_surface_write_to_png(s, f);
	cairo_destroy(cr);
	cairo_surface_destroy(s);

	snprintf(f, sizeof f, "%s/plume-god.svg", dir);
	s = cairo_svg_surface_create(f, 512, 512);
	cr = cairo_create(s);
	draw(cr, 512);
	cairo_destroy(cr);
	cairo_surface_destroy(s);
	return 0;
}
