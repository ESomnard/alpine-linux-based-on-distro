/* XXH64 en flux continu : même résultat que packages/plume_core/lib/src/xxh64.dart (graine 0) */
#include <string.h>

#include "transfert.h"

#define P1 0x9E3779B185EBCA87ULL
#define P2 0xC2B2AE3D27D4EB4FULL
#define P3 0x165667B19E3779F9ULL
#define P4 0x85EBCA77C2B2AE63ULL
#define P5 0x27D4EB2F165667C5ULL

static inline uint64_t rotl(uint64_t x, int r) { return (x << r) | (x >> (64 - r)); }
static inline uint64_t rond(uint64_t acc, uint64_t v) { return rotl(acc + v * P2, 31) * P1; }
static inline uint64_t fusion(uint64_t acc, uint64_t v) { return (acc ^ rond(0, v)) * P1 + P4; }

static inline uint64_t lit64(const uint8_t *p)
{
	uint64_t v;
	memcpy(&v, p, 8); /* x86_64 : petit-boutiste */
	return v;
}
static inline uint32_t lit32(const uint8_t *p)
{
	uint32_t v;
	memcpy(&v, p, 4);
	return v;
}

void xxh64_init(struct xxh64 *h)
{
	memset(h, 0, sizeof *h);
	h->v[0] = P1 + P2;
	h->v[1] = P2;
	h->v[2] = 0;
	h->v[3] = 0 - P1;
}

static void bande(struct xxh64 *h, const uint8_t *p)
{
	h->v[0] = rond(h->v[0], lit64(p));
	h->v[1] = rond(h->v[1], lit64(p + 8));
	h->v[2] = rond(h->v[2], lit64(p + 16));
	h->v[3] = rond(h->v[3], lit64(p + 24));
}

void xxh64_add(struct xxh64 *h, const void *data, size_t n)
{
	const uint8_t *p = data;
	h->total += n;
	if (h->nbuf) {
		size_t k = (size_t)(32 - h->nbuf) < n ? (size_t)(32 - h->nbuf) : n;
		memcpy(h->buf + h->nbuf, p, k);
		h->nbuf += k;
		p += k;
		n -= k;
		if (h->nbuf < 32)
			return;
		bande(h, h->buf);
		h->nbuf = 0;
	}
	uint64_t v0 = h->v[0], v1 = h->v[1], v2 = h->v[2], v3 = h->v[3];
	while (n >= 32) {
		v0 = rond(v0, lit64(p));
		v1 = rond(v1, lit64(p + 8));
		v2 = rond(v2, lit64(p + 16));
		v3 = rond(v3, lit64(p + 24));
		p += 32;
		n -= 32;
	}
	h->v[0] = v0, h->v[1] = v1, h->v[2] = v2, h->v[3] = v3;
	if (n) {
		memcpy(h->buf, p, n);
		h->nbuf = n;
	}
}

uint64_t xxh64_fin(const struct xxh64 *h)
{
	uint64_t r;
	if (h->total >= 32) {
		r = rotl(h->v[0], 1) + rotl(h->v[1], 7) + rotl(h->v[2], 12) + rotl(h->v[3], 18);
		for (int i = 0; i < 4; i++)
			r = fusion(r, h->v[i]);
	} else {
		r = P5;
	}
	r += h->total;
	int i = 0;
	for (; i + 8 <= h->nbuf; i += 8) {
		r ^= rond(0, lit64(h->buf + i));
		r = rotl(r, 27) * P1 + P4;
	}
	if (i + 4 <= h->nbuf) {
		r ^= (uint64_t)lit32(h->buf + i) * P1;
		r = rotl(r, 23) * P2 + P3;
		i += 4;
	}
	for (; i < h->nbuf; i++) {
		r ^= h->buf[i] * P5;
		r = rotl(r, 11) * P1;
	}
	r ^= r >> 33;
	r *= P2;
	r ^= r >> 29;
	r *= P3;
	r ^= r >> 32;
	return r;
}

void xxh64_hex(const struct xxh64 *h, char out[17])
{
	static const char x[] = "0123456789abcdef";
	uint64_t v = xxh64_fin(h);
	for (int i = 15; i >= 0; i--, v >>= 4)
		out[i] = x[v & 15];
	out[16] = '\0';
}
