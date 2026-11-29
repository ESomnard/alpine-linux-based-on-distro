/*
 * plume-transfert — envoi de (très gros) fichiers entre appareils, version native de Plume Linux.
 *
 * Parle exactement le protocole de l'appli Plume Transfert du téléphone (Flutter, V4) :
 *   - serveur HTTPS sur le port 47820 (certificat auto-signé EC P-256, vérifié par son empreinte) ;
 *   - découverte en UDP sur le port 47821 (multicast 239.255.47.82 + broadcast) ;
 *   - association par code à 6 chiffres (engagement, comme le Bluetooth) ou par QR code ;
 *   - envoi en flux continu, reprise à l'octet près après une coupure, vérification XXH64 ;
 *   - page web sur le port 47822 : envoi depuis un navigateur avec un code à 6 chiffres, sans rien
 *     installer (même page et mêmes routes /api/… que l'appli Flutter).
 *
 * Fichiers :  coeur.c (réseau, réception, envoi, association, découverte) · web.c (page web) ·
 *             tls.c (TLS, HTTP, identité) · json.c · xxh64.c (et XXH32) · main.c (fenêtre)
 */
#ifndef PLUME_TRANSFERT_H
#define PLUME_TRANSFERT_H

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include <openssl/ssl.h>

#define PT_APP "plume-transfert"
#define PT_VERSION 4
#define PT_PORT 47820
#define PT_PORT_UDP 47821
#define PT_GROUPE "239.255.47.82"
#define PT_PORT_WEB 47822 /* page web (HTTP simple) pour les appareils sans l'app : Mac, téléphone d'un ami… */

/* ------------------------------------------------------------------ XXH64 */

struct xxh64 {
	uint64_t v[4];
	uint64_t total;
	uint8_t buf[32];
	int nbuf;
};
void xxh64_init(struct xxh64 *h);
void xxh64_add(struct xxh64 *h, const void *data, size_t n);
uint64_t xxh64_fin(const struct xxh64 *h);
void xxh64_hex(const struct xxh64 *h, char out[17]);
uint32_t xxh32(const void *data, size_t n); /* graine 0 : morceaux envoyés par la page web */

/* ------------------------------------------------------------------- JSON */

enum { J_NUL, J_BOOL, J_NUM, J_STR, J_TAB, J_OBJ };
struct json {
	int type;
	bool b;
	double num;
	char *str;
	char *cle;
	struct json *fils, *suivant;
};
struct json *json_lire(const char *texte);
void json_liberer(struct json *j);
struct json *json_champ(const struct json *obj, const char *cle);
const char *json_texte(const struct json *obj, const char *cle);
bool json_entier(const struct json *obj, const char *cle, long long *out);
bool json_vrai(const struct json *obj, const char *cle);

/* texte qui grandit tout seul (pour fabriquer du JSON) */
struct tampon {
	char *d;
	size_t n, cap;
};
void tp_ajout(struct tampon *t, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void tp_chaine(struct tampon *t, const char *s); /* "s" échappée */
void tp_liberer(struct tampon *t);

/* ------------------------------------------------------------- TLS, HTTP */

struct cnx {
	int fd;
	SSL *ssl;
	unsigned char lu[16384];
	size_t deb, fin;
};

struct entetes {
	char methode[12];
	char chemin[1024]; /* sans la requête « ?… » */
	char requete[1536];
	int statut;        /* réponse seulement */
	struct { char nom[48]; char val[1024]; } e[40];
	int n;
	long long longueur; /* -1 : inconnue */
	bool morceaux;      /* Transfer-Encoding: chunked */
};

/* corps d'une requête ou d'une réponse (Content-Length, morceaux, ou jusqu'à la fermeture) */
struct corps {
	struct cnx *c;
	bool morceaux, jusqua_fin;
	long long reste;
	bool fini;
};

ssize_t cnx_lire(struct cnx *c, void *buf, size_t n);
int cnx_ecrire(struct cnx *c, const void *buf, size_t n);
void cnx_fermer(struct cnx *c);
void cnx_delai(struct cnx *c, int secondes);

int http_lire_requete(struct cnx *c, struct entetes *h);
int http_lire_reponse(struct cnx *c, struct entetes *h);
const char *http_entete(const struct entetes *h, const char *nom);
void corps_ouvrir(struct corps *b, struct cnx *c, const struct entetes *h, bool reponse);
ssize_t corps_lire(struct corps *b, void *buf, size_t n);
char *corps_tout(struct corps *b, size_t max);
int http_repondre(struct cnx *c, int statut, const char *json);
int requete_param(const char *requete, const char *nom, char *out, size_t cap);
void url_decoder(char *s);
void url_coder(const char *s, char *out, size_t cap);

/* client : 0 = connecté · -1 = injoignable · -2 = pas le certificat attendu */
int client_connecter(struct cnx *c, const char *hote, int port, const char *fp_attendu, char fp_vu[65], int delai);
/* requête complète (corps JSON ou vide) puis réponse : renvoie le statut, ou -1 (réseau) */
int client_json(struct cnx *c, const char *methode, const char *chemin, const char *entetes, const char *json,
		int delai_reponse, char **reponse);

/* identité de ce PC : certificat auto-signé + nom */
struct identite {
	char dossier[512];
	char nom[64];
	char fp[65];
	char id[17];
	SSL_CTX *serveur;
};
int identite_charger(struct identite *moi, char *erreur, size_t cap);
int creer_dossiers(const char *chemin); /* mkdir -p */
void sha256_hex(const void *data, size_t n, char out[65]);
void hasard_hex(int octets, char *out);

/* ------------------------------------------------------------------ cœur */

#define MAX_PAIRS 64
#define MAX_VUS 32
#define MAX_RECEPTIONS 64
#define MAX_ENVOIS 512

struct appareil {          /* associé */
	char id[17], nom[64], fp[65], cle[65], date[40];
};

struct vu {                /* trouvé sur le réseau (ou ajouté par son adresse) */
	char id[17], nom[64], fp[65], hote[64];
	int port;
	double quand;
	bool manuel;
};

struct reception {
	char tid[17], nom[512], de[64], chemin[1024], erreur[160];
	long long total, recu;
	bool verif, fini;
	double debut, maj;
};

enum { E_ATTENTE, E_COURS, E_FINI, E_ERREUR, E_ANNULE };
struct envoi {
	int num;
	char chemin[1024], nom[512];
	long long taille, envoye, depart;
	char dest_id[17], dest_nom[64], hote[64];
	int port;
	int etat;
	char phase[160], resultat[300];
	double debut, fin;
	bool annuler;
};

/* boîte de dialogue demandée par le réseau à la fenêtre */
enum { D_AUCUNE, D_DEMANDE, D_CODE, D_ATTENTE };
struct dialogue_reseau {
	int type;
	unsigned num;      /* change à chaque nouvelle demande */
	char nom[64], code[8];
	int reponse;       /* -1 : pas encore · 0 non · 1 oui */
};

struct coeur {
	pthread_mutex_t m;
	pthread_cond_t cond;
	struct identite moi;
	char recus[1024];  /* ~/Téléchargements/PlumeTransfert */
	char erreur[300];  /* impossible de démarrer */
	bool serveur_ok, decouverte_ok;

	struct appareil pairs[MAX_PAIRS];
	int npairs;
	struct vu vus[MAX_VUS];
	int nvus;
	struct reception rec[MAX_RECEPTIONS];
	int nrec;
	struct envoi env[MAX_ENVOIS];
	int nenv, prochain_num;

	struct dialogue_reseau dlg;
	char annonce[200];  /* « Pixel est associé ✓ » (affiché quelques secondes) */
	double annonce_t;

	bool web_ok;        /* page web démarrée (port 47822) */
	char web_code[8];   /* code à saisir dans la page web */
	char web_erreur[200];

	char jeton_qr[33];
	double jeton_fin;

	int reveil[2];      /* un octet écrit ici réveille la fenêtre */
};

extern struct coeur C;

int coeur_demarrer(void);
void coeur_reveiller(void);
double coeur_horloge(void);
void coeur_annoncer(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* appelés par la fenêtre (verrouillent eux-mêmes) */
int coeur_envoyer(const char *chemin, const char *dest_id); /* fichier ou dossier : nombre de fichiers ajoutés */
void coeur_annuler(int num);
void coeur_vider_termines(void);
void coeur_oublier(const char *id);
void coeur_actualiser(void);
void coeur_ajouter_adresse(const char *hote);
void coeur_repondre(int oui);                               /* dialogue en cours */
int coeur_lien_qr(char *out, size_t cap);                   /* plume://pair?… */
void coeur_adresses(char *out, size_t cap);                 /* « 192.168.1.10, 10.0.0.2 » */
bool coeur_associe(const char *id, const char *fp);         /* à appeler verrou pris */

void format_octets(double o, char *buf, int cap);

/* partagés avec web.c (coeur.c) */
long long longueur(const char *chemin);                    /* -1 : n'existe pas */
void notifier(const char *titre, const char *texte);
void nettoyer_nom(const char *in, char *out, size_t cap);  /* chemin relatif sûr */
void cible(const char *rel, char *out, size_t cap);        /* emplacement libre dans C.recus */
struct reception *rec_pour(const char *tid, const char *nom, long long total, const char *de); /* verrou pris */

/* page web (web.c) */
void web_demarrer(void);
void web_nouveau_code(void);                                /* verrouille lui-même */
void web_dossier_partage(char *out, size_t cap);            /* C.recus/À partager */

#endif
