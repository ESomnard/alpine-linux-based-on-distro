/* JSON minimal : de quoi lire les messages du protocole et paired.json, et en écrire */
#include <locale.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "transfert.h"

struct lecteur {
	const char *p;
	int profondeur;
};

static void blancs(struct lecteur *l)
{
	while (*l->p == ' ' || *l->p == '\t' || *l->p == '\n' || *l->p == '\r')
		l->p++;
}

static void utf8(struct tampon *t, unsigned cp)
{
	char b[5] = { 0 };
	if (cp < 0x80) {
		b[0] = cp;
	} else if (cp < 0x800) {
		b[0] = 0xc0 | cp >> 6;
		b[1] = 0x80 | (cp & 63);
	} else if (cp < 0x10000) {
		b[0] = 0xe0 | cp >> 12;
		b[1] = 0x80 | ((cp >> 6) & 63);
		b[2] = 0x80 | (cp & 63);
	} else {
		b[0] = 0xf0 | cp >> 18;
		b[1] = 0x80 | ((cp >> 12) & 63);
		b[2] = 0x80 | ((cp >> 6) & 63);
		b[3] = 0x80 | (cp & 63);
	}
	tp_ajout(t, "%s", b);
}

static unsigned hex4(const char *p)
{
	unsigned v = 0;
	for (int i = 0; i < 4; i++) {
		char c = p[i];
		v <<= 4;
		if (c >= '0' && c <= '9')
			v |= c - '0';
		else if (c >= 'a' && c <= 'f')
			v |= c - 'a' + 10;
		else if (c >= 'A' && c <= 'F')
			v |= c - 'A' + 10;
		else
			return 0xfffd;
	}
	return v;
}

static char *chaine(struct lecteur *l)
{
	if (*l->p != '"')
		return NULL;
	l->p++;
	struct tampon t = { 0 };
	tp_ajout(&t, "%s", "");
	while (*l->p && *l->p != '"') {
		if (*l->p == '\\') {
			l->p++;
			char c = *l->p;
			if (!c)
				break;
			l->p++;
			switch (c) {
			case 'n': tp_ajout(&t, "\n"); break;
			case 't': tp_ajout(&t, "\t"); break;
			case 'r': tp_ajout(&t, "\r"); break;
			case 'b': tp_ajout(&t, "\b"); break;
			case 'f': tp_ajout(&t, "\f"); break;
			case 'u': {
				if (strlen(l->p) < 4)
					goto rate;
				unsigned cp = hex4(l->p);
				l->p += 4;
				if (cp >= 0xd800 && cp < 0xdc00 && l->p[0] == '\\' && l->p[1] == 'u') {
					unsigned bas = hex4(l->p + 2);
					if (bas >= 0xdc00 && bas < 0xe000) {
						cp = 0x10000 + ((cp - 0xd800) << 10) + (bas - 0xdc00);
						l->p += 6;
					}
				}
				utf8(&t, cp);
				break;
			}
			default: tp_ajout(&t, "%c", c); break;
			}
		} else {
			const char *d = l->p;
			while (*l->p && *l->p != '"' && *l->p != '\\')
				l->p++;
			tp_ajout(&t, "%.*s", (int)(l->p - d), d);
		}
	}
	if (*l->p != '"')
		goto rate;
	l->p++;
	return t.d;
rate:
	tp_liberer(&t);
	return NULL;
}

static struct json *valeur(struct lecteur *l)
{
	blancs(l);
	if (++l->profondeur > 32)
		return NULL;
	struct json *j = calloc(1, sizeof *j);
	if (!j)
		return NULL;
	char c = *l->p;
	if (c == '{' || c == '[') {
		j->type = c == '{' ? J_OBJ : J_TAB;
		l->p++;
		struct json **fin = &j->fils;
		blancs(l);
		if (*l->p == (c == '{' ? '}' : ']')) {
			l->p++;
			goto ok;
		}
		for (;;) {
			char *cle = NULL;
			if (j->type == J_OBJ) {
				blancs(l);
				cle = chaine(l);
				blancs(l);
				if (!cle || *l->p != ':') {
					free(cle);
					goto rate;
				}
				l->p++;
			}
			struct json *f = valeur(l);
			if (!f) {
				free(cle);
				goto rate;
			}
			f->cle = cle;
			*fin = f;
			fin = &f->suivant;
			blancs(l);
			if (*l->p == ',') {
				l->p++;
				continue;
			}
			if (*l->p == (c == '{' ? '}' : ']')) {
				l->p++;
				goto ok;
			}
			goto rate;
		}
	} else if (c == '"') {
		j->type = J_STR;
		if (!(j->str = chaine(l)))
			goto rate;
	} else if (!strncmp(l->p, "true", 4) || !strncmp(l->p, "false", 5)) {
		j->type = J_BOOL;
		j->b = c == 't';
		l->p += j->b ? 4 : 5;
	} else if (!strncmp(l->p, "null", 4)) {
		j->type = J_NUL;
		l->p += 4;
	} else if (c == '-' || (c >= '0' && c <= '9')) {
		/* nombre JSON : toujours avec un point, quelle que soit la langue (en français, strtod
		 * prendrait la virgule de « "v":4,"id" » pour une virgule décimale) */
		char nb[64], *f;
		size_t k = 0;
		const char *d = l->p;
		while (k < sizeof nb - 1 && (strchr("+-eE", *d) || *d == '.' || (*d >= '0' && *d <= '9')) && *d) {
			nb[k++] = *d == '.' ? localeconv()->decimal_point[0] : *d;
			d++;
		}
		nb[k] = '\0';
		j->type = J_NUM;
		j->num = strtod(nb, &f);
		if (f == nb)
			goto rate;
		l->p += f - nb;
	} else {
		goto rate;
	}
ok:
	l->profondeur--;
	return j;
rate:
	json_liberer(j);
	return NULL;
}

struct json *json_lire(const char *texte)
{
	if (!texte)
		return NULL;
	struct lecteur l = { texte, 0 };
	struct json *j = valeur(&l);
	if (!j)
		return NULL;
	blancs(&l);
	if (*l.p) {
		json_liberer(j);
		return NULL;
	}
	return j;
}

void json_liberer(struct json *j)
{
	while (j) {
		struct json *s = j->suivant;
		json_liberer(j->fils);
		free(j->str);
		free(j->cle);
		free(j);
		j = s;
	}
}

struct json *json_champ(const struct json *o, const char *cle)
{
	if (!o || o->type != J_OBJ)
		return NULL;
	for (struct json *f = o->fils; f; f = f->suivant)
		if (f->cle && !strcmp(f->cle, cle))
			return f;
	return NULL;
}

const char *json_texte(const struct json *o, const char *cle)
{
	struct json *f = json_champ(o, cle);
	return f && f->type == J_STR ? f->str : NULL;
}

bool json_entier(const struct json *o, const char *cle, long long *out)
{
	struct json *f = json_champ(o, cle);
	if (!f || f->type != J_NUM || f->num != (double)(long long)f->num)
		return false;
	*out = (long long)f->num;
	return true;
}

bool json_vrai(const struct json *o, const char *cle)
{
	struct json *f = json_champ(o, cle);
	return f && f->type == J_BOOL && f->b;
}

/* ----------------------------------------------------------------- écriture */

void tp_ajout(struct tampon *t, const char *fmt, ...)
{
	va_list ap;
	for (;;) {
		size_t libre = t->cap - t->n;
		va_start(ap, fmt);
		int k = vsnprintf(t->d ? t->d + t->n : NULL, t->d ? libre : 0, fmt, ap);
		va_end(ap);
		if (k < 0)
			return;
		if (t->d && (size_t)k < libre) {
			t->n += k;
			return;
		}
		size_t cap = t->cap ? t->cap : 256;
		while (cap < t->n + k + 1)
			cap *= 2;
		char *d = realloc(t->d, cap);
		if (!d)
			return;
		t->d = d;
		t->cap = cap;
	}
}

void tp_chaine(struct tampon *t, const char *s)
{
	tp_ajout(t, "\"");
	for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
		if (*p == '"' || *p == '\\')
			tp_ajout(t, "\\%c", *p);
		else if (*p == '\n')
			tp_ajout(t, "\\n");
		else if (*p < 0x20)
			tp_ajout(t, "\\u%04x", *p);
		else
			tp_ajout(t, "%c", *p);
	}
	tp_ajout(t, "\"");
}

void tp_liberer(struct tampon *t)
{
	free(t->d);
	memset(t, 0, sizeof *t);
}
