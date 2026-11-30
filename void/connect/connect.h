/*
 * plume-connect — relie le téléphone Android au PC sur le wifi de la maison, sans cloud.
 * Version native de Plume Linux (C, Wayland + cairo), au même style que les autres applis Plume.
 *
 * Parle exactement le protocole de l'appli Plume Connect du téléphone (Flutter, plume_core) :
 *   - serveur HTTPS sur le port 47830 (certificat auto-signé EC P-256, vérifié par son empreinte) :
 *       GET /ping · POST /pair/{start,reveal,confirm,cancel} · POST /unpair · POST /message ;
 *   - découverte en UDP sur le port 47831 (multicast 239.255.47.83 + broadcast) ;
 *   - réception de fichiers sur le port 47832 (même protocole que Plume Transfert : reprise,
 *     vérification XXH64) ;
 *   - présence : chaque appareil associé est vérifié régulièrement (/ping authentifié) ;
 *   - messages : état (batterie), notifications du téléphone, presse-papier.
 *
 * Fichiers :  coeur.c (réseau, présence, messages, association, fichiers) · tls.c (TLS, HTTP,
 *             identité) · json.c · xxh64.c · main.c (fenêtre)
 */
#ifndef PLUME_CONNECT_H
#define PLUME_CONNECT_H

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include <openssl/ssl.h>

#define PC_APP "plume-connect"
#define PC_VERSION 1              /* protocole Plume Connect (/ping) */
#define PC_VERSION_UDP 4          /* les annonces UDP portent la version de plume_core */
#define PC_PORT 47830
#define PC_PORT_UDP 47831
#define PC_GROUPE "239.255.47.83"
#define PC_PORT_FICHIERS 47832
#define PC_APP_FICHIERS "plume-transfert" /* le serveur de fichiers de plume_core se présente ainsi */
#define PC_MAX_MESSAGE (60 * 1024)       /* presse-papier : au-delà, l'envoyer comme fichier */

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
uint32_t xxh32(const void *data, size_t n);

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

struct tampon {
	char *d;
	size_t n, cap;
};
void tp_ajout(struct tampon *t, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void tp_chaine(struct tampon *t, const char *s);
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
	char chemin[1024];
	char requete[1536];
	int statut;
	struct { char nom[48]; char val[1024]; } e[40];
	int n;
	long long longueur;
	bool morceaux;
};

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
int client_json(struct cnx *c, const char *methode, const char *chemin, const char *entetes, const char *json,
		int delai_reponse, char **reponse);

struct identite {
	char dossier[512];
	char nom[64];
	char fp[65];
	char id[17];
	SSL_CTX *serveur;
};
int identite_charger(struct identite *moi, char *erreur, size_t cap);
int creer_dossiers(const char *chemin);
void sha256_hex(const void *data, size_t n, char out[65]);
void hasard_hex(int octets, char *out);

/* ------------------------------------------------------------------ cœur */

#define MAX_PAIRS 32
#define MAX_VUS 32
#define MAX_RECEPTIONS 64
#define MAX_ENVOIS 256
#define MAX_NOTIFS 100

enum { PR_INCONNU, PR_EN_LIGNE, PR_HORS_LIGNE, PR_OUBLIE };

struct appareil {          /* associé (paired.json) + ce qu'on sait de lui en ce moment */
	char id[17], nom[64], fp[65], cle[65], date[40];
	int presence;
	char hote[64];
	int port, port_fichiers;   /* port_fichiers : 0 = n'accepte pas de fichiers */
	int echecs;
	double prochain, vu;       /* prochaine vérification · dernière fois en ligne */
	bool verif;                /* vérification en cours */
	int batterie;              /* -1 : inconnue */
	bool charge;
};

struct vu {                /* trouvé sur le réseau (ou ajouté par son adresse) */
	char id[17], nom[64], fp[65], hote[64];
	int port;
	double quand;
	bool manuel;
};

struct notif {             /* notification du téléphone */
	char cle[160], de[64], app[80], titre[200], texte[800];
	long long quand;           /* ms depuis 1970 */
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

enum { D_AUCUNE, D_DEMANDE, D_CODE, D_ATTENTE };
struct dialogue_reseau {
	int type;
	unsigned num;
	char nom[64], code[8];
	int reponse;       /* -1 : pas encore · 0 non · 1 oui */
};

struct coeur {
	pthread_mutex_t m;
	pthread_cond_t cond;
	struct identite moi;
	char recus[1024];  /* ~/Téléchargements/PlumeConnect */
	char erreur[300];
	bool serveur_ok, fichiers_ok, decouverte_ok;

	struct appareil pairs[MAX_PAIRS];
	int npairs;
	struct vu vus[MAX_VUS];
	int nvus;
	struct notif notifs[MAX_NOTIFS]; /* la plus récente en premier */
	int nnotifs;
	unsigned notifs_nouvelles;       /* reçues depuis la dernière visite de la page */
	struct reception rec[MAX_RECEPTIONS];
	int nrec;
	struct envoi env[MAX_ENVOIS];
	int nenv, prochain_num;

	struct dialogue_reseau dlg;
	char annonce[240];
	double annonce_t;

	bool auto_presse_papier;         /* envoyer tout seul ce qui est copié sur le PC */
	bool presse_papier_ok;           /* wl-paste --watch tourne */
	int batterie;                    /* batterie de ce PC (-1 : pas de batterie) */
	bool charge;

	int reveil[2];
	bool montrer;                    /* une demande d'association arrive : faire revenir la fenêtre */
};

extern struct coeur C;

int coeur_demarrer(void);
void coeur_reveiller(void);
double coeur_horloge(void);
void coeur_annoncer(const char *fmt, ...) __attribute__((format(printf, 1, 2))); /* verrou pris */

/* appelés par la fenêtre (verrouillent eux-mêmes) */
void coeur_associer(const char *id_vu);              /* association par code avec un appareil à proximité */
void coeur_ajouter_adresse(const char *hote);
void coeur_oublier(const char *id);
int coeur_envoyer(const char *chemin, const char *dest_id); /* nombre de fichiers ajoutés */
void coeur_presse_papier(const char *dest_id);       /* NULL : à tous les appareils en ligne */
void coeur_regler_auto(bool oui);
void coeur_effacer_notif(int i);
void coeur_vider_notifs(void);
void coeur_annuler(int num);
void coeur_vider_termines(void);
void coeur_actualiser(void);
void coeur_repondre(int oui);
void coeur_adresses(char *out, size_t cap);
bool coeur_associe(const char *id, const char *fp);  /* verrou pris */
void coeur_quitter(void);                             /* « bye » sur le réseau */

void format_octets(double o, char *buf, int cap);
long long longueur(const char *chemin);

#endif
