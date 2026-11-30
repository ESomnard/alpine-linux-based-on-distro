/* TLS (OpenSSL), petit HTTP/1.1 et identité de l'appareil (certificat auto-signé) */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509.h>

#include "connect.h"

/* ---------------------------------------------------------------- connexion */

ssize_t cnx_lire(struct cnx *c, void *buf, size_t n)
{
	if (c->deb < c->fin) {
		size_t k = c->fin - c->deb < n ? c->fin - c->deb : n;
		memcpy(buf, c->lu + c->deb, k);
		c->deb += k;
		return k;
	}
	if (!c->ssl) { /* HTTP simple (page web) */
		ssize_t r;
		do
			r = recv(c->fd, buf, n, 0);
		while (r < 0 && errno == EINTR);
		return r;
	}
	int r = SSL_read(c->ssl, buf, n > 1 << 30 ? 1 << 30 : (int)n);
	if (r > 0)
		return r;
	int e = SSL_get_error(c->ssl, r);
	return e == SSL_ERROR_ZERO_RETURN ? 0 : -1;
}

/* remplit le tampon interne (pour lire des lignes) */
static int remplir(struct cnx *c)
{
	if (c->deb == c->fin)
		c->deb = c->fin = 0;
	if (c->fin == sizeof c->lu) {
		if (!c->deb)
			return -1;
		memmove(c->lu, c->lu + c->deb, c->fin - c->deb);
		c->fin -= c->deb;
		c->deb = 0;
	}
	int r;
	if (!c->ssl) {
		do
			r = recv(c->fd, c->lu + c->fin, sizeof c->lu - c->fin, 0);
		while (r < 0 && errno == EINTR);
	} else {
		r = SSL_read(c->ssl, c->lu + c->fin, sizeof c->lu - c->fin);
	}
	if (r <= 0)
		return -1;
	c->fin += r;
	return r;
}

static int ligne(struct cnx *c, char *out, size_t cap)
{
	for (;;) {
		for (size_t i = c->deb; i < c->fin; i++)
			if (c->lu[i] == '\n') {
				size_t n = i - c->deb;
				if (n && c->lu[i - 1] == '\r')
					n--;
				if (n >= cap)
					return -1;
				memcpy(out, c->lu + c->deb, n);
				out[n] = '\0';
				c->deb = i + 1;
				return n;
			}
		if (c->fin - c->deb > 8192 || remplir(c) < 0)
			return -1;
	}
}

int cnx_ecrire(struct cnx *c, const void *buf, size_t n)
{
	const char *p = buf;
	while (n) {
		if (!c->ssl) {
			ssize_t r = send(c->fd, p, n, MSG_NOSIGNAL);
			if (r < 0 && errno == EINTR)
				continue;
			if (r <= 0)
				return -1;
			p += r;
			n -= r;
			continue;
		}
		int r = SSL_write(c->ssl, p, n > 1 << 20 ? 1 << 20 : (int)n);
		if (r <= 0)
			return -1;
		p += r;
		n -= r;
	}
	return 0;
}

void cnx_fermer(struct cnx *c)
{
	if (c->ssl) {
		SSL_shutdown(c->ssl);
		SSL_free(c->ssl);
		c->ssl = NULL;
	}
	if (c->fd >= 0)
		close(c->fd);
	c->fd = -1;
}

void cnx_delai(struct cnx *c, int s)
{
	struct timeval tv = { s, 0 };
	setsockopt(c->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	setsockopt(c->fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
}

/* -------------------------------------------------------------------- HTTP */

static int entetes(struct cnx *c, struct entetes *h)
{
	char l[8192];
	h->n = 0;
	h->longueur = -1;
	h->morceaux = false;
	for (;;) {
		int k = ligne(c, l, sizeof l);
		if (k < 0)
			return -1;
		if (!k)
			return 0;
		char *dp = strchr(l, ':');
		if (!dp || h->n >= (int)(sizeof h->e / sizeof h->e[0]))
			continue;
		*dp = '\0';
		char *v = dp + 1;
		while (*v == ' ' || *v == '\t')
			v++;
		snprintf(h->e[h->n].nom, sizeof h->e[0].nom, "%s", l);
		snprintf(h->e[h->n].val, sizeof h->e[0].val, "%s", v);
		if (!strcasecmp(l, "content-length"))
			h->longueur = strtoll(v, NULL, 10);
		else if (!strcasecmp(l, "transfer-encoding") && strcasestr(v, "chunked"))
			h->morceaux = true;
		h->n++;
	}
}

int http_lire_requete(struct cnx *c, struct entetes *h)
{
	char l[4096];
	memset(h, 0, sizeof *h);
	if (ligne(c, l, sizeof l) <= 0)
		return -1;
	char *s1 = strchr(l, ' ');
	if (!s1)
		return -1;
	*s1++ = '\0';
	char *s2 = strchr(s1, ' ');
	if (s2)
		*s2 = '\0';
	snprintf(h->methode, sizeof h->methode, "%s", l);
	char *q = strchr(s1, '?');
	if (q) {
		*q++ = '\0';
		snprintf(h->requete, sizeof h->requete, "%s", q);
	}
	snprintf(h->chemin, sizeof h->chemin, "%s", s1);
	return entetes(c, h);
}

int http_lire_reponse(struct cnx *c, struct entetes *h)
{
	char l[1024];
	memset(h, 0, sizeof *h);
	if (ligne(c, l, sizeof l) <= 0 || strncmp(l, "HTTP/", 5))
		return -1;
	char *s = strchr(l, ' ');
	h->statut = s ? atoi(s + 1) : 0;
	return entetes(c, h);
}

const char *http_entete(const struct entetes *h, const char *nom)
{
	for (int i = 0; i < h->n; i++)
		if (!strcasecmp(h->e[i].nom, nom))
			return h->e[i].val;
	return NULL;
}

void corps_ouvrir(struct corps *b, struct cnx *c, const struct entetes *h, bool reponse)
{
	memset(b, 0, sizeof *b);
	b->c = c;
	b->morceaux = h->morceaux;
	b->reste = h->morceaux ? 0 : h->longueur;
	if (!h->morceaux && h->longueur < 0) {
		/* réponse sans longueur : jusqu'à la fermeture ; requête sans longueur : vide */
		b->jusqua_fin = reponse;
		b->reste = 0;
		b->fini = !reponse;
	}
	if (!b->morceaux && !b->jusqua_fin && b->reste == 0)
		b->fini = true;
}

ssize_t corps_lire(struct corps *b, void *buf, size_t n)
{
	if (b->fini || !n)
		return 0;
	if (b->jusqua_fin) {
		ssize_t r = cnx_lire(b->c, buf, n);
		if (r <= 0)
			b->fini = true;
		return r < 0 ? 0 : r;
	}
	if (b->morceaux && b->reste == 0) {
		char l[64];
		if (ligne(b->c, l, sizeof l) < 0)
			return -1;
		if (!l[0] && ligne(b->c, l, sizeof l) < 0) /* CRLF de fin du morceau précédent */
			return -1;
		b->reste = strtoll(l, NULL, 16);
		if (b->reste <= 0) {
			char t[256];
			while (ligne(b->c, t, sizeof t) > 0) /* en-têtes de fin, puis ligne vide */
				;
			b->fini = true;
			return 0;
		}
	}
	size_t k = (long long)n < b->reste ? n : (size_t)b->reste;
	ssize_t r = cnx_lire(b->c, buf, k);
	if (r <= 0)
		return -1;
	b->reste -= r;
	if (!b->morceaux && b->reste == 0)
		b->fini = true;
	return r;
}

char *corps_tout(struct corps *b, size_t max)
{
	size_t n = 0, cap = 1024;
	char *d = malloc(cap);
	if (!d)
		return NULL;
	for (;;) {
		if (n + 4096 + 1 > cap) {
			cap *= 2;
			char *e = realloc(d, cap);
			if (!e) {
				free(d);
				return NULL;
			}
			d = e;
		}
		ssize_t r = corps_lire(b, d + n, 4096);
		if (r < 0) {
			free(d);
			return NULL;
		}
		if (r == 0)
			break;
		n += r;
		if (n > max) {
			free(d);
			return NULL;
		}
	}
	d[n] = '\0';
	return d;
}

static const char *raison(int s)
{
	switch (s) {
	case 200: return "OK";
	case 206: return "Partial Content";
	case 400: return "Bad Request";
	case 401: return "Unauthorized";
	case 403: return "Forbidden";
	case 404: return "Not Found";
	case 409: return "Conflict";
	case 410: return "Gone";
	case 422: return "Unprocessable Entity";
	case 429: return "Too Many Requests";
	case 500: return "Internal Server Error";
	case 503: return "Service Unavailable";
	default: return "Error";
	}
}

int http_repondre(struct cnx *c, int statut, const char *json)
{
	char t[256];
	size_t n = strlen(json);
	int k = snprintf(t, sizeof t,
			 "HTTP/1.1 %d %s\r\ncontent-type: application/json; charset=utf-8\r\ncontent-length: %zu\r\n"
			 "connection: close\r\n\r\n", statut, raison(statut), n);
	if (cnx_ecrire(c, t, k) < 0)
		return -1;
	return cnx_ecrire(c, json, n);
}

int requete_param(const char *q, const char *nom, char *out, size_t cap)
{
	size_t ln = strlen(nom);
	for (const char *p = q; p && *p;) {
		const char *fin = strchr(p, '&');
		size_t len = fin ? (size_t)(fin - p) : strlen(p);
		if (len > ln && !strncmp(p, nom, ln) && p[ln] == '=') {
			snprintf(out, cap, "%.*s", (int)(len - ln - 1), p + ln + 1);
			url_decoder(out);
			return 0;
		}
		p = fin ? fin + 1 : NULL;
	}
	return -1;
}

void url_decoder(char *s)
{
	char *o = s;
	for (char *p = s; *p; p++) {
		if (*p == '%' && p[1] && p[2]) {
			char h[3] = { p[1], p[2], 0 };
			char *f;
			long v = strtol(h, &f, 16);
			if (!*f) {
				*o++ = (char)v;
				p += 2;
				continue;
			}
		}
		*o++ = *p;
	}
	*o = '\0';
}

void url_coder(const char *s, char *out, size_t cap)
{
	static const char x[] = "0123456789ABCDEF";
	size_t k = 0;
	for (const unsigned char *p = (const unsigned char *)s; *p && k + 4 < cap; p++) {
		if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') ||
		    strchr("-_.!~*'()", *p)) {
			out[k++] = *p;
		} else {
			out[k++] = '%';
			out[k++] = x[*p >> 4];
			out[k++] = x[*p & 15];
		}
	}
	out[k] = '\0';
}

/* ------------------------------------------------------------------ client */

static SSL_CTX *ctx_client;
static pthread_once_t une_fois = PTHREAD_ONCE_INIT;

static void init_client(void)
{
	ctx_client = SSL_CTX_new(TLS_client_method());
	SSL_CTX_set_min_proto_version(ctx_client, TLS1_2_VERSION);
	/* certificats auto-signés : on vérifie l'empreinte nous-mêmes, après la poignée de main */
	SSL_CTX_set_verify(ctx_client, SSL_VERIFY_NONE, NULL);
}

static void empreinte(X509 *x, char out[65])
{
	unsigned char *der = NULL;
	int n = i2d_X509(x, &der);
	if (n <= 0) {
		out[0] = '\0';
		return;
	}
	sha256_hex(der, n, out);
	OPENSSL_free(der);
}

int client_connecter(struct cnx *c, const char *hote, int port, const char *fp_attendu, char fp_vu[65], int delai)
{
	pthread_once(&une_fois, init_client);
	memset(c, 0, sizeof *c);
	c->fd = -1;
	char ps[8];
	snprintf(ps, sizeof ps, "%d", port);
	struct addrinfo indice = { .ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM }, *res;
	if (getaddrinfo(hote, ps, &indice, &res))
		return -1;
	int fd = -1;
	for (struct addrinfo *a = res; a && fd < 0; a = a->ai_next) {
		fd = socket(a->ai_family, a->ai_socktype | SOCK_CLOEXEC, 0);
		if (fd < 0)
			continue;
		int fl = fcntl(fd, F_GETFL);
		fcntl(fd, F_SETFL, fl | O_NONBLOCK);
		int r = connect(fd, a->ai_addr, a->ai_addrlen);
		if (r < 0 && errno == EINPROGRESS) {
			struct pollfd p = { fd, POLLOUT, 0 };
			int err = 0;
			socklen_t l = sizeof err;
			if (poll(&p, 1, delai * 1000) == 1 && !getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &l) && !err)
				r = 0;
		}
		if (r < 0) {
			close(fd);
			fd = -1;
			continue;
		}
		fcntl(fd, F_SETFL, fl);
	}
	freeaddrinfo(res);
	if (fd < 0)
		return -1;
	int un = 1;
	setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &un, sizeof un);
	c->fd = fd;
	cnx_delai(c, delai < 10 ? 10 : delai);
	c->ssl = SSL_new(ctx_client);
	SSL_set_fd(c->ssl, fd);
	if (SSL_connect(c->ssl) != 1) {
		cnx_fermer(c);
		return -1;
	}
	X509 *x = SSL_get1_peer_certificate(c->ssl);
	char fp[65] = "";
	if (x) {
		empreinte(x, fp);
		X509_free(x);
	}
	if (fp_vu)
		snprintf(fp_vu, 65, "%s", fp);
	if (!fp[0] || (fp_attendu && strcmp(fp, fp_attendu))) {
		cnx_fermer(c);
		return -2;
	}
	return 0;
}

int client_json(struct cnx *c, const char *methode, const char *chemin, const char *entetes_plus, const char *json,
		int delai_reponse, char **reponse)
{
	if (reponse)
		*reponse = NULL;
	struct tampon t = { 0 };
	tp_ajout(&t, "%s %s HTTP/1.1\r\nhost: plume\r\nuser-agent: plume-transfert-c\r\nconnection: close\r\n%s",
		 methode, chemin, entetes_plus ? entetes_plus : "");
	if (json)
		tp_ajout(&t, "content-type: application/json; charset=utf-8\r\ncontent-length: %zu\r\n\r\n%s",
			 strlen(json), json);
	else if (!strcmp(methode, "GET"))
		tp_ajout(&t, "\r\n");
	else
		tp_ajout(&t, "content-length: 0\r\n\r\n");
	int r = cnx_ecrire(c, t.d, t.n);
	tp_liberer(&t);
	if (r < 0)
		return -1;
	cnx_delai(c, delai_reponse);
	struct entetes h;
	if (http_lire_reponse(c, &h) < 0)
		return -1;
	struct corps b;
	corps_ouvrir(&b, c, &h, true);
	char *d = corps_tout(&b, 1 << 20);
	if (!d)
		return -1;
	if (reponse)
		*reponse = d;
	else
		free(d);
	return h.statut;
}

/* ---------------------------------------------------------------- identité */

void sha256_hex(const void *data, size_t n, char out[65])
{
	unsigned char h[32];
	unsigned int l = 0;
	EVP_Digest(data, n, h, &l, EVP_sha256(), NULL);
	for (int i = 0; i < 32; i++)
		sprintf(out + 2 * i, "%02x", h[i]);
	out[64] = '\0';
}

void hasard_hex(int octets, char *out)
{
	unsigned char b[64];
	if (octets > 64)
		octets = 64;
	RAND_bytes(b, octets);
	for (int i = 0; i < octets; i++)
		sprintf(out + 2 * i, "%02x", b[i]);
	out[2 * octets] = '\0';
}

static char *lire_fichier(const char *chemin, size_t max)
{
	FILE *f = fopen(chemin, "rb");
	if (!f)
		return NULL;
	char *d = malloc(max + 1);
	size_t n = d ? fread(d, 1, max, f) : 0;
	fclose(f);
	if (!d)
		return NULL;
	d[n] = '\0';
	return d;
}

static void copier(const char *de, const char *vers)
{
	char *d = lire_fichier(de, 1 << 20);
	if (!d)
		return;
	int fd = open(vers, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (fd >= 0) {
		ssize_t w = write(fd, d, strlen(d));
		(void)w;
		close(fd);
	}
	free(d);
}

static int creer_certificat(const char *cert, const char *cle)
{
	EVP_PKEY *k = EVP_EC_gen("P-256");
	X509 *x = X509_new();
	if (!k || !x)
		return -1;
	X509_set_version(x, 2);
	unsigned char sn[8];
	RAND_bytes(sn, sizeof sn);
	sn[0] &= 0x7f;
	BIGNUM *bn = BN_bin2bn(sn, sizeof sn, NULL);
	BN_to_ASN1_INTEGER(bn, X509_get_serialNumber(x));
	BN_free(bn);
	X509_gmtime_adj(X509_getm_notBefore(x), -3600);
	X509_time_adj_ex(X509_getm_notAfter(x), 365 * 30, 0, NULL);
	X509_set_pubkey(x, k);
	char cn[64], hx[9];
	hasard_hex(4, hx);
	snprintf(cn, sizeof cn, "plume-transfert-%s", hx);
	X509_NAME *nom = X509_get_subject_name(x);
	X509_NAME_add_entry_by_txt(nom, "CN", MBSTRING_UTF8, (unsigned char *)cn, -1, -1, 0);
	X509_set_issuer_name(x, nom);
	if (!X509_sign(x, k, EVP_sha256()))
		return -1;
	int fd = open(cle, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	FILE *f = fd >= 0 ? fdopen(fd, "w") : NULL;
	if (!f)
		return -1;
	PEM_write_PrivateKey(f, k, NULL, NULL, 0, NULL, NULL);
	fclose(f);
	f = fopen(cert, "w");
	if (!f)
		return -1;
	PEM_write_X509(f, x);
	fclose(f);
	X509_free(x);
	EVP_PKEY_free(k);
	return 0;
}

int identite_charger(struct identite *moi, char *erreur, size_t cap)
{
	const char *home = getenv("HOME");
	const char *xdg = getenv("XDG_DATA_HOME");
	char base[400];
	if (xdg && *xdg)
		snprintf(base, sizeof base, "%s", xdg);
	else
		snprintf(base, sizeof base, "%s/.local/share", home ? home : "/tmp");
	snprintf(moi->dossier, sizeof moi->dossier, "%s/plume-connect", base);
	char cert[600], cle[600], info[600];
	snprintf(cert, sizeof cert, "%s/cert.pem", moi->dossier);
	snprintf(cle, sizeof cle, "%s/key.pem", moi->dossier);
	snprintf(info, sizeof info, "%s/identity.json", moi->dossier);

	struct stat sb;
	if (stat(cert, &sb) != 0) {
		creer_dossiers(base); /* ~/.local/share peut ne pas exister sur un compte neuf */
		mkdir(moi->dossier, 0700);
		/* l'appli Flutter était utilisée sur ce PC : on garde son identité et ses associations
		 * (le téléphone reconnaît ainsi toujours ce PC) */
		char ancien[600], de[700], vers[700];
		snprintf(ancien, sizeof ancien, "%s/com.plume.plume_connect", base);
		snprintf(de, sizeof de, "%s/cert.pem", ancien);
		if (stat(de, &sb) == 0) {
			static const char *f[] = { "cert.pem", "key.pem", "identity.json", "paired.json", "adresses.json", "reglages.json" };
			for (int i = 0; i < 6; i++) {
				snprintf(de, sizeof de, "%s/%s", ancien, f[i]);
				snprintf(vers, sizeof vers, "%s/%s", moi->dossier, f[i]);
				copier(de, vers);
			}
		}
	}
	if (stat(cert, &sb) != 0 || stat(cle, &sb) != 0) {
		if (creer_certificat(cert, cle) < 0) {
			snprintf(erreur, cap, "Impossible de créer le certificat dans %s", moi->dossier);
			return -1;
		}
	}

	/* nom : celui choisi, sinon le nom du PC */
	char hote[64] = "";
	gethostname(hote, sizeof hote - 1);
	snprintf(moi->nom, sizeof moi->nom, "%s", hote[0] && strcmp(hote, "localhost") ? hote : "linux");
	char *ti = lire_fichier(info, 4096);
	struct json *j = json_lire(ti);
	const char *n = json_texte(j, "name");
	if (n && *n)
		snprintf(moi->nom, sizeof moi->nom, "%s", n);
	json_liberer(j);
	free(ti);
	if (stat(info, &sb) != 0) {
		struct tampon t = { 0 };
		tp_ajout(&t, "{\"name\":");
		tp_chaine(&t, moi->nom);
		tp_ajout(&t, "}");
		FILE *f = fopen(info, "w");
		if (f) {
			fputs(t.d, f);
			fclose(f);
		}
		tp_liberer(&t);
	}

	/* empreinte = SHA-256 du certificat (DER) */
	FILE *f = fopen(cert, "r");
	X509 *x = f ? PEM_read_X509(f, NULL, NULL, NULL) : NULL;
	if (f)
		fclose(f);
	if (!x) {
		snprintf(erreur, cap, "Certificat illisible : %s", cert);
		return -1;
	}
	empreinte(x, moi->fp);
	X509_free(x);
	snprintf(moi->id, sizeof moi->id, "%.16s", moi->fp);

	moi->serveur = SSL_CTX_new(TLS_server_method());
	SSL_CTX_set_min_proto_version(moi->serveur, TLS1_2_VERSION);
	if (SSL_CTX_use_certificate_chain_file(moi->serveur, cert) != 1 ||
	    SSL_CTX_use_PrivateKey_file(moi->serveur, cle, SSL_FILETYPE_PEM) != 1) {
		snprintf(erreur, cap, "Certificat ou clé invalide dans %s", moi->dossier);
		return -1;
	}
	return 0;
}
