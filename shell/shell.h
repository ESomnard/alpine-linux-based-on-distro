/*
 * plume-shell — barre du haut + dock de Plume Linux, dans le style HUD de plume-hud.
 *
 *   barre : ◆ PLUME (lanceur) · bureaux · fenêtre active · clavier · CPU (graphe) · RAM ·
 *           réseau · son · batterie · heure · ⏻
 *   dock  : applications (glyphes HUD), point lumineux sous les applis ouvertes,
 *           agrandissement au survol, info-bulle, clic = lancer ou afficher
 *
 * Lancé par sway via `swaybar_command` (une barre + un dock par écran).
 * Plume Void, style « Windows » (plume-style) : une barre des tâches en bas à la place des deux.
 */
#ifndef PLUME_SHELL_H
#define PLUME_SHELL_H

#define _GNU_SOURCE
#include <cairo.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wayland-client.h>

#define BAR_H 32
#define DOCK_TILE 48
#define DOCK_GAP 10
#define DOCK_PAD 14
#define DOCK_PANEL_H (DOCK_TILE + 2 * DOCK_PAD + 6)
#ifdef PLUME_VOID
#define DOCK_TIP_H 92   /* place au-dessus du dock : icônes agrandies (loupe) + info-bulle */
#define DOCK_MAG 0.55   /* loupe : +55 % pour l'icône sous la souris, moins pour ses voisines */
#else
#define DOCK_TIP_H 60
#endif
#define DOCK_MARGIN 10
#define DOCK_SURF_H (DOCK_PANEL_H + DOCK_TIP_H + DOCK_MARGIN)
#define TASK_H 48       /* barre des tâches */
#define TASK_SURF_H (TASK_H + DOCK_TIP_H)
#define MAX_WS 16
#ifdef PLUME_VOID
#define MAX_APPS 28 /* épinglées + ouvertes (zone du milieu, comme sur Mac) */
#else
#define MAX_APPS 16
#endif
#define MAX_RUNNING 64
#define CPU_HIST 24

/* ------------------------------ JSON -------------------------------- */
enum jtype { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ };
struct json {
	enum jtype t;
	char *key;
	char *s;
	double n;
	bool b;
	struct json *child, *next;
};
struct json *json_parse(const char *s);
void json_free(struct json *j);
struct json *json_get(struct json *obj, const char *key);
const char *json_str(struct json *obj, const char *key);
bool json_bool(struct json *obj, const char *key);
double json_num(struct json *obj, const char *key);

/* ------------------------------ état -------------------------------- */
struct rect { double x, y, w, h; };

struct buffer {
	struct wl_buffer *wl;
	void *data;
	size_t size;
	cairo_surface_t *cs;
	int w, h;
	bool busy;
};

enum surf_kind { SURF_BAR, SURF_DOCK, SURF_ALTTAB };

struct surf {
	enum surf_kind kind;
	struct output *out;
	struct wl_surface *surface;
	struct zwlr_layer_surface_v1 *layer;
	int width, height;
	bool configured, dirty;
	struct buffer buffers[2];
};

/* éléments de la barre du haut et de la barre des tâches */
enum zone { Z_MENU, Z_VUE, Z_MAJ, Z_CLAVIER, Z_BT, Z_RESEAU, Z_SON, Z_BATTERIE, Z_HEURE, Z_ETEINDRE, Z_BUREAU,
	    Z_CAPTE, Z_NB };

struct output {
	struct wl_list link;
	struct wl_output *wl_output;
	uint32_t global_name;
	int32_t scale;
	char name[32];
	struct surf bar, dock;
	/* zones cliquables (coordonnées logiques de chaque surface) */
	struct rect zone[Z_NB], hit_ws[MAX_WS];
	struct rect hit_app[MAX_APPS];
	struct rect dock_panel;
#ifdef PLUME_VOID
	double panel_w_drawn;   /* largeur du dock au dernier dessin (loupe : zone cliquable à refaire) */
	double task_fin;        /* barre des tâches : où s'arrête la place des applis */
#endif
};

struct workspace {
	int num;
	char name[32];
	char output[32];
	bool focused, visible, urgent;
};

struct app {
	char glyph[16];
	char label[48];
	char cmd[256];
	char app_id[64];
	bool power;             /* icône ⏻ dessinée en vectoriel */
	bool separator_before;
	double hover;           /* 0..1 animé */
#ifdef PLUME_VOID
	bool extra;             /* appli ouverte mais pas épinglée (zone du milieu) */
	bool trash;             /* la corbeille (au bout du dock) */
	long mini_con;          /* fenêtre réduite (pastille jaune) : son numéro sway, sinon 0 */
	double bounce_t;        /* rebond pendant le lancement : heure du clic (0 = pas de rebond) */
#endif
};

enum { CAPTE_MICRO = 1, CAPTE_CAMERA = 2, CAPTE_ECRAN = 4 };

struct shell {
	struct wl_display *display;
	struct wl_compositor *compositor;
	struct wl_shm *shm;
	struct wl_seat *seat;
	struct wl_pointer *pointer;
	struct wl_keyboard *keyboard; /* seulement pour Alt + Tab */
	struct zwlr_layer_shell_v1 *layer_shell;
	struct wl_list outputs;

	struct surf *ptr_surf;
	double px, py;
	int hover_app;          /* -1 = aucun */

	int ipc_ev, ipc_cmd;    /* sockets sway : événements / commandes */

	struct workspace ws[MAX_WS];
	int nws;
	char title[256];
	char focused_app[64];
	char running[MAX_RUNNING][64];
	int nrunning;
	char kb[24];

	struct app apps[MAX_APPS];
	int napps;
#ifdef PLUME_VOID
	struct app cfg[MAX_APPS]; /* le dock tel qu'écrit dans dock.conf (épinglées + ⏻) */
	int ncfg;
	bool taches;              /* style « Windows » : une barre des tâches en bas */
	int hover_zone;           /* son élément sous la souris, -1 = aucun */
	/* loupe façon Mac */
	double mag;               /* 0..1, animé quand la souris entre / sort du dock */
	double mag_x;             /* position de la souris le long du dock */
	struct output *mag_out;
	/* fenêtres réduites (dans le scratchpad de sway) */
	struct { long id; char app_id[64]; char title[96]; } mini[8];
	int nmini;
	int ntrash;               /* éléments dans la corbeille */
	/* glisser une icône du dock : réordonner, ou la tirer dehors pour la retirer */
	int press_app;            /* -1 : aucun bouton enfoncé sur une appli */
	double press_x, press_y;
	int drag_app;             /* -1 : pas de glisser */
	bool drag_out;
	struct output *drag_outp;
	/* fichiers glissés sur le dock (ouvrir avec une appli, jeter à la corbeille) */
	struct wl_data_device_manager *ddm;
	struct wl_data_device *dd;
	struct wl_data_offer *offer, *drop_offer;
	bool offer_uri;
	int drop_app, drop_fd;
	char *drop_buf;
	size_t drop_len;
#endif

	/* système */
	int cpu, ram, bat, vol;
	int maj;            /* mises à jour disponibles (plume-maj) */
	char maj_version[16]; /* nouvelle version d'Alpine publiée, ex. « 3.25 » */
	bool charging, online, wifi, muted, bt;
	int wifi_dbm;       /* force du wifi, 0 = inconnue */
	int capte;          /* quelqu'un écoute ou regarde : CAPTE_MICRO | CAPTE_CAMERA | CAPTE_ECRAN */
	int cpu_hist[CPU_HIST];
	double relire_a;          /* quand relire le volume et la saisie, 0 : rien de prévu */
	unsigned long long prev_idle, prev_total;

	bool running_loop;
};

extern struct shell S;

/* ipc.c */
int ipc_connect(void);
bool ipc_send(int fd, uint32_t type, const char *payload);
char *ipc_recv(int fd, uint32_t *type);
char *ipc_query(uint32_t type, const char *payload);
void ipc_command(const char *fmt, ...);
void ipc_refresh_workspaces(void);
void ipc_refresh_tree(void);
void ipc_refresh_inputs(void);
void jeu_signaler(void); /* Plume Void : un jeu remplit l'écran, ou plus */

/* sys.c */
void sys_update(void);
void sys_relire(void);             /* volume et saisie (lance deux programmes) */
void volume(const char *regler);
void apps_load(void);
bool app_is_running(const struct app *a);

/* draw.c */
void draw_bar(struct output *o, cairo_t *cr, int w, int h);
void draw_dock(struct output *o, cairo_t *cr, int w, int h);
void dock_layout(struct output *o, int w, int h, double *panel_x, double *panel_w);

#ifdef PLUME_VOID
/* menu.c : menu du clic droit sur une appli du dock (comme sur Mac) */
#define MENU_MAX 16
#define MENU_WIN_MAX 8
#define MENU_EXTRA 380 /* hauteur ajoutée au dock quand le menu est ouvert */
enum menu_act { M_FOCUS, M_OPEN, M_NEW, M_HIDE, M_SHOW, M_REMOVE, M_KEEP, M_QUIT, M_EMPTY_TRASH };
struct menu_item {
	char label[160];
	enum menu_act act;
	long arg;               /* M_FOCUS : con_id sway */
	bool check, sep_before;
	struct rect r;          /* zone cliquable (calculée au dessin) */
};
struct menu {
	bool open;
	struct output *out;
	int app, n, nwin, hover;
	struct menu_item it[MENU_MAX];
	long hidden[MENU_MAX];  /* fenêtres réduites (scratchpad) */
	int nhidden;
};
extern struct menu M;
void menu_open(struct output *o, int app);
void appli_clic(struct output *o, int app); /* barre des tâches : clic sur une appli ouverte */
void menu_close(void);
void menu_click(double x, double y);
void menu_motion(double x, double y);
void draw_menu(struct output *o, cairo_t *cr, int W, int H);
/* sys.c : dock = épinglées | ouvertes non épinglées | ⏻ (refait à chaque changement de fenêtres) */
void dock_compose(void);
bool style_taches(void); /* style « Windows » choisi (plume-style) */
void desktop_info(const char *id, char *name, char *cmd, char *icon);
bool desktop_jeu(const char *id); /* un jeu ou un émulateur, d'après son fichier .desktop */
/* menu.c : réécrire le dock (glisser une icône pour la déplacer ou la retirer) */
void dock_move(const char *label, const char *before_label);
void dock_remove_label(const char *label);
/* draw.c : où irait une icône glissée (index de l'appli devant laquelle l'insérer, -1 : en dernier) */
int dock_insert_index(struct output *o);
/* main.c : zones cliquables du dock à refaire (le nombre d'applis a changé) */
void dock_relayout(void);
#endif

/* alttab.c : changer de fenêtre avec Alt + Tab, comme sous Windows.
 *   Alt + Tab tapé vite : retour à la fenêtre d'avant ;
 *   Alt tenu : la liste des fenêtres (la plus récente d'abord), Tab avance,
 *   relâcher Alt va sur la fenêtre choisie. */
#define AT_MAX 32
#define AT_SHOW_DELAY 0.15 /* s : un Alt + Tab plus rapide change de fenêtre sans afficher la liste */
#define AT_TH 150      /* hauteur d'un aperçu */
#define AT_TW_MIN 120  /* largeur d'un aperçu : selon la forme de la fenêtre, entre les deux */
#define AT_TW_MAX 300
struct apercu;
struct at_win {
	long id;
	char app_id[64];
	char label[48];
	char glyph[16];
	char title[160];
	char ws[32];
	char ident[40];         /* identifiant ext-foreign-toplevel (pour l'aperçu) */
	double ratio;           /* largeur / hauteur de la fenêtre */
	struct rect place;      /* sa place sur l'écran, de 0 à 1 (bureaux de la vue d'ensemble) */
	struct apercu *ap;      /* son aperçu, NULL : seulement l'icône */
	bool focused;
};
struct alttab {
	bool open, shown, kbd;  /* ouvert · liste visible · état des touches reçu */
	double t0, t_shown;
	int sel, n;
	struct at_win w[AT_MAX];
	struct rect hit[AT_MAX];
	char cur_ws[32];
	struct surf surf;
	int finish;             /* 0 : rien · 1 : aller sur la fenêtre choisie · 2 : annuler · 3 : sur le bureau dvise */
	/* vue d'ensemble (Super + Tab, comme sous Windows ; Mission Control sur Mac) : les mêmes cartes,
	 * mais elle reste ouverte, avec les bureaux en haut et la souris (glisser, fermer) */
	bool vue;
	struct { int num; char name[32]; struct rect r; } d[MAX_WS + 1]; /* bureaux, puis « nouveau » (sans nom) */
	int nd, dvise;          /* dvise : bureau sous la souris, -1 : aucun */
	int survol, appui;      /* carte sous la souris, carte où le bouton est enfoncé (-1 : aucune) */
	double mx, my, ax, ay;  /* la souris, et où elle a appuyé */
	bool glisse;            /* une carte est tirée vers un bureau */
	double t_images;        /* fenêtres qui ont changé de taille : heure où reprendre leur image (0 : non) */
};
extern struct alttab A;
void vue_ouvrir(void);                     /* ouvre la vue d'ensemble, ou la referme */
void vue_evenement(void);                  /* fenêtres ou bureaux changés pendant qu'elle est ouverte */
void vue_souris(double x, double y);
void vue_bouton(uint32_t button, bool down);
struct rect vue_croix(struct rect carte);  /* la croix pour fermer, dans le coin d'une carte */
void alttab_binding(const char *cmd);      /* « nop plume-alttab … » reçu de sway */
void alttab_window_event(const char *ev);  /* fenêtres : l'ordre « plus récente d'abord » */
void alttab_seed(void);
void alttab_mods(bool alt);              /* Alt tenu ? */
void alttab_key(uint32_t sym);            /* touche (keysym xkb) */
void alttab_pointer(double x, double y, bool click);
void alttab_tick(void);
void alttab_poll(void);                    /* dans la boucle, hors des rappels Wayland */
void draw_alttab(cairo_t *cr, int w, int h);
/* apercu.c : l'image de chaque fenêtre de la liste */
bool apercu_global(struct wl_registry *r, uint32_t name, const char *iface);
void apercus_start(void);
void apercus_refaire(void);                /* reprendre toutes les images (l'ancienne reste en attendant) */
void apercus_free(void);
cairo_surface_t *apercu_image(const struct apercu *a);
/* main.c : la surface plein écran de la liste */
void overlay_open(struct output *o);
void overlay_close(void);

/* main.c */
void mark_dirty(enum surf_kind kind);
void spawn(const char *cmd);
double now_s(void);

#endif
