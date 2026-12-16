/* grab_dng.c - DNG writer of aegrab (see grab_dng.h, GRAB.md section 9) */
#include "grab_dng.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>

/* ---------------- growable byte buffer ---------------- */

typedef struct { unsigned char *p; size_t len, cap; int oom; } bb_t;

static int bb_reserve(unsigned char **p, size_t *cap, size_t need)
{
    if (need <= *cap) return 0;
    size_t c = *cap ? *cap : 4096;
    while (c < need) c *= 2;
    unsigned char *q = realloc(*p, c);
    if (!q) return -1;
    *p = q;
    *cap = c;
    return 0;
}

static void bb_put(bb_t *b, const void *s, size_t n)
{
    if (b->oom || bb_reserve(&b->p, &b->cap, b->len + n)) { b->oom = 1; return; }
    memcpy(b->p + b->len, s, n);
    b->len += n;
}
static void bb_u16(bb_t *b, unsigned v) { unsigned char c[2] = { (unsigned char)v, (unsigned char)(v >> 8) }; bb_put(b, c, 2); }
static void bb_u32(bb_t *b, uint32_t v)
{
    unsigned char c[4] = { (unsigned char)v, (unsigned char)(v >> 8), (unsigned char)(v >> 16), (unsigned char)(v >> 24) };
    bb_put(b, c, 4);
}

/* ---------------- lossless JPEG (ITU T.81 process 14, SV 1) ---------------- */

typedef struct {
    const uint16_t *img;
    uint32_t iw, ih, stride, x0, y0;
} src_t;

/* sample at block coordinates; beyond the image the last two columns / rows repeat (CFA phase kept) */
static inline unsigned px(const src_t *s, uint32_t x, uint32_t y)
{
    x += s->x0;
    y += s->y0;
    if (x >= s->iw) x = s->iw - 2 + (x & 1);
    if (y >= s->ih) y = s->ih - 2 + (y & 1);
    return s->img[(size_t)y * s->stride + x];
}

static inline int ssss_of(int d)
{
    unsigned a = (unsigned)(d < 0 ? -d : d);
    int n = 0;
    while (a) { n++; a >>= 1; }
    return n;
}

/* difference of sample (x, y) to its prediction, 16 bit modular (T.81 H.1.2.1).  Two interleaved
 * components: component c = x & 1, the "left" neighbour is x - 2. */
static inline int diff_at(const src_t *s, uint32_t x, uint32_t y, int precision)
{
    int pred;
    if (x >= 2) pred = (int)px(s, x - 2, y);
    else if (y > 0) pred = (int)px(s, x, y - 1);
    else pred = 1 << (precision - 1);
    int d = ((int)px(s, x, y) - pred) & 0xffff;
    return d >= 32768 ? d - 65536 : d;
}

/* optimal code lengths limited to 16 bits (T.81 K.2 / K.3; same algorithm as libjpeg) */
static void huff_build(const long freq_in[17], uint8_t bits[17], uint8_t vals[17], int *nvals)
{
    long freq[18];
    int codesize[18], others[18];
    for (int i = 0; i < 17; i++) freq[i] = freq_in[i];
    freq[17] = 1;   /* reserved: no code of all 1 bits */
    for (int i = 0; i < 18; i++) { codesize[i] = 0; others[i] = -1; }
    for (;;) {
        int c1 = -1, c2 = -1;
        long v = 0x7fffffffL;
        for (int i = 0; i < 18; i++) if (freq[i] && freq[i] <= v) { v = freq[i]; c1 = i; }
        v = 0x7fffffffL;
        for (int i = 0; i < 18; i++) if (freq[i] && freq[i] <= v && i != c1) { v = freq[i]; c2 = i; }
        if (c2 < 0) break;
        freq[c1] += freq[c2];
        freq[c2] = 0;
        codesize[c1]++;
        while (others[c1] >= 0) { c1 = others[c1]; codesize[c1]++; }
        others[c1] = c2;
        codesize[c2]++;
        while (others[c2] >= 0) { c2 = others[c2]; codesize[c2]++; }
    }
    int cnt[40];
    memset(cnt, 0, sizeof cnt);
    for (int i = 0; i < 18; i++) if (codesize[i]) cnt[codesize[i]]++;
    for (int i = 39; i > 16; i--) {
        while (cnt[i] > 0) {
            int j = i - 2;
            while (cnt[j] == 0) j--;
            cnt[i] -= 2;
            cnt[i - 1]++;
            cnt[j + 1] += 2;
            cnt[j]--;
        }
    }
    int i = 16;
    while (cnt[i] == 0) i--;
    cnt[i]--;   /* drop the reserved symbol (it has the longest code) */
    bits[0] = 0;
    for (i = 1; i <= 16; i++) bits[i] = (uint8_t)cnt[i];
    *nvals = 0;
    for (int len = 1; len <= 39; len++)
        for (int s = 0; s < 17; s++) if (codesize[s] == len) vals[(*nvals)++] = (uint8_t)s;
}

typedef struct {
    unsigned char **buf;
    size_t *len, *cap;
    uint32_t acc;
    int nbits, oom;
} bw_t;

static inline void bw_byte(bw_t *w, unsigned c)
{
    if (*w->len + 2 > *w->cap && bb_reserve(w->buf, w->cap, *w->len + 2)) { w->oom = 1; return; }
    (*w->buf)[(*w->len)++] = (unsigned char)c;
    if (c == 0xff) (*w->buf)[(*w->len)++] = 0;   /* byte stuffing */
}

static inline void bw_put(bw_t *w, uint32_t v, int n)
{
    if (!n) return;
    w->acc = (w->acc << n) | (v & ((1u << n) - 1));
    w->nbits += n;
    while (w->nbits >= 8) {
        w->nbits -= 8;
        bw_byte(w, (w->acc >> w->nbits) & 0xff);
    }
}

static void raw_put(unsigned char **buf, size_t *len, size_t *cap, const unsigned char *s, size_t n, int *oom)
{
    if (*oom || bb_reserve(buf, cap, *len + n)) { *oom = 1; return; }
    memcpy(*buf + *len, s, n);
    *len += n;
}

int dng_lj92_tile(const uint16_t *img, uint32_t iw, uint32_t ih, uint32_t stride, uint32_t x0, uint32_t y0,
                  uint32_t w, uint32_t h, int precision, unsigned char **buf, size_t *len, size_t *cap)
{
    src_t s = { img, iw, ih, stride, x0, y0 };
    long freq[17];
    memset(freq, 0, sizeof freq);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) freq[ssss_of(diff_at(&s, x, y, precision))]++;
    uint8_t bits[17], vals[17];
    int nv;
    huff_build(freq, bits, vals, &nv);
    uint16_t code[17];
    uint8_t clen[17];
    memset(clen, 0, sizeof clen);
    {
        unsigned c = 0;
        int k = 0;
        for (int l = 1; l <= 16; l++) {
            for (int j = 0; j < bits[l]; j++, k++) { code[vals[k]] = (uint16_t)c++; clen[vals[k]] = (uint8_t)l; }
            c <<= 1;
        }
    }
    int oom = 0;
    unsigned char hdr[128];
    size_t hl = 0;
    /* SOI */
    hdr[hl++] = 0xff; hdr[hl++] = 0xd8;
    /* SOF3: precision, Y, X (per component: w / 2), 2 components */
    hdr[hl++] = 0xff; hdr[hl++] = 0xc3; hdr[hl++] = 0; hdr[hl++] = 14;
    hdr[hl++] = (unsigned char)precision;
    hdr[hl++] = (unsigned char)(h >> 8); hdr[hl++] = (unsigned char)h;
    hdr[hl++] = (unsigned char)((w / 2) >> 8); hdr[hl++] = (unsigned char)(w / 2);
    hdr[hl++] = 2;
    hdr[hl++] = 1; hdr[hl++] = 0x11; hdr[hl++] = 0;
    hdr[hl++] = 2; hdr[hl++] = 0x11; hdr[hl++] = 0;
    /* DHT: one DC table (class 0, id 0) for both components */
    hdr[hl++] = 0xff; hdr[hl++] = 0xc4;
    hdr[hl++] = (unsigned char)((19 + nv) >> 8); hdr[hl++] = (unsigned char)(19 + nv);
    hdr[hl++] = 0x00;
    for (int l = 1; l <= 16; l++) hdr[hl++] = bits[l];
    for (int k = 0; k < nv; k++) hdr[hl++] = vals[k];
    /* SOS: 2 components, table 0; Ss = predictor 1, Se = 0, Ah/Al = 0 */
    hdr[hl++] = 0xff; hdr[hl++] = 0xda; hdr[hl++] = 0; hdr[hl++] = 10; hdr[hl++] = 2;
    hdr[hl++] = 1; hdr[hl++] = 0x00; hdr[hl++] = 2; hdr[hl++] = 0x00;
    hdr[hl++] = 1; hdr[hl++] = 0; hdr[hl++] = 0;
    raw_put(buf, len, cap, hdr, hl, &oom);
    if (oom) return -1;

    /* worst case is ~2 x 32 bits per sample; reserve the typical size up front */
    if (bb_reserve(buf, cap, *len + (size_t)w * h * 2 + 64)) return -1;
    bw_t bw = { buf, len, cap, 0, 0, 0 };
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            int d = diff_at(&s, x, y, precision), t = ssss_of(d);
            bw_put(&bw, code[t], clen[t]);
            if (t && t < 16) bw_put(&bw, (uint32_t)(d < 0 ? d - 1 : d), t);
        }
    if (bw.nbits) bw_put(&bw, 0x7f, 8 - bw.nbits);   /* pad with 1 bits */
    static const unsigned char eoi[2] = { 0xff, 0xd9 };
    raw_put(buf, len, cap, eoi, 2, &bw.oom);
    return bw.oom ? -1 : 0;
}

/* ---------------- TIFF / DNG container ---------------- */

enum { T_BYTE = 1, T_ASCII = 2, T_SHORT = 3, T_LONG = 4, T_RATIONAL = 5, T_UNDEF = 7, T_SRATIONAL = 10 };

typedef struct {
    uint16_t tag, type;
    uint32_t count;
    bb_t v;            /* the value bytes, little endian */
} tent_t;

#define MAXENT 40
typedef struct { tent_t e[MAXENT]; int n; int oom; } ifd_t;

static tent_t *ent(ifd_t *f, uint16_t tag, uint16_t type, uint32_t count)
{
    if (f->n >= MAXENT) { f->oom = 1; return NULL; }
    tent_t *e = &f->e[f->n++];
    memset(e, 0, sizeof *e);
    e->tag = tag; e->type = type; e->count = count;
    return e;
}
static void e_short(ifd_t *f, uint16_t tag, unsigned v) { tent_t *e = ent(f, tag, T_SHORT, 1); if (e) bb_u16(&e->v, v); }
static void e_long(ifd_t *f, uint16_t tag, uint32_t v) { tent_t *e = ent(f, tag, T_LONG, 1); if (e) bb_u32(&e->v, v); }
static void e_ascii(ifd_t *f, uint16_t tag, const char *s)
{
    if (!*s) return;
    tent_t *e = ent(f, tag, T_ASCII, (uint32_t)strlen(s) + 1);
    if (e) bb_put(&e->v, s, strlen(s) + 1);
}
static void e_bytes(ifd_t *f, uint16_t tag, uint16_t type, const void *p, uint32_t n)
{
    tent_t *e = ent(f, tag, type, n);
    if (e) bb_put(&e->v, p, n);
}
static void e_longs(ifd_t *f, uint16_t tag, const uint32_t *v, uint32_t n)
{
    tent_t *e = ent(f, tag, T_LONG, n);
    if (e) for (uint32_t i = 0; i < n; i++) bb_u32(&e->v, v[i]);
}
static void e_rationals(ifd_t *f, uint16_t tag, int sign, const double *v, uint32_t n, uint32_t den)
{
    tent_t *e = ent(f, tag, sign ? T_SRATIONAL : T_RATIONAL, n);
    if (!e) return;
    for (uint32_t i = 0; i < n; i++) {
        double x = v[i] * den;
        if (sign) { int32_t r = (int32_t)lround(x); bb_u32(&e->v, (uint32_t)r); }
        else bb_u32(&e->v, (uint32_t)(x < 0 ? 0 : llround(x)));
        bb_u32(&e->v, den);
    }
}

static int ent_cmp(const void *a, const void *b) { return (int)((const tent_t *)a)->tag - (int)((const tent_t *)b)->tag; }

static size_t ifd_size(const ifd_t *f)
{
    size_t s = 2 + 12 * (size_t)f->n + 4;
    for (int i = 0; i < f->n; i++) if (f->e[i].v.len > 4) s += (f->e[i].v.len + 1) & ~(size_t)1;
    return s;
}

/* write the IFD at offset `off` (= out->len); next IFD 0 */
static void ifd_write(bb_t *out, ifd_t *f)
{
    qsort(f->e, (size_t)f->n, sizeof f->e[0], ent_cmp);
    size_t off = out->len, ext = off + 2 + 12 * (size_t)f->n + 4;
    bb_u16(out, (unsigned)f->n);
    for (int i = 0; i < f->n; i++) {
        tent_t *e = &f->e[i];
        bb_u16(out, e->tag);
        bb_u16(out, e->type);
        bb_u32(out, e->count);
        if (e->v.len <= 4) {
            unsigned char z[4] = { 0, 0, 0, 0 };
            memcpy(z, e->v.p, e->v.len);
            bb_put(out, z, 4);
        } else {
            bb_u32(out, (uint32_t)ext);
            ext += (e->v.len + 1) & ~(size_t)1;
        }
    }
    bb_u32(out, 0);
    for (int i = 0; i < f->n; i++) {
        tent_t *e = &f->e[i];
        if (e->v.len <= 4) continue;
        bb_put(out, e->v.p, e->v.len);
        if (e->v.len & 1) bb_put(out, "", 1);
    }
}

static void ifd_free(ifd_t *f)
{
    for (int i = 0; i < f->n; i++) free(f->e[i].v.p);
    f->n = 0;
}

static int ifd_oom(const ifd_t *f)
{
    if (f->oom) return 1;
    for (int i = 0; i < f->n; i++) if (f->e[i].v.oom) return 1;
    return 0;
}

int dng_build(const dng_info_t *d, const uint16_t *img, unsigned char **out, size_t *len, char *err, size_t n)
{
    *out = NULL;
    *len = 0;
    uint32_t w = d->width, h = d->height;
    if (w < 16 || h < 16 || (w & 1) || (h & 1) || w > 65535 || h > 65535) { snprintf(err, n, "dng: bad size %ux%u", w, h); return GRAB_E_FORMAT; }
    if (d->black >= d->white || d->white > 65535) { snprintf(err, n, "dng: black %u / white %u", d->black, d->white); return GRAB_E_FORMAT; }

    /* image data first (offset 8), then IFD0, then the Exif IFD */
    bb_t o = { 0, 0, 0, 0 };
    uint32_t ntiles = 0, *toff = NULL, *tcnt = NULL, tw = DNG_TILE, th = DNG_TILE;
    size_t raw = (size_t)w * h * 2;
    if (bb_reserve(&o.p, &o.cap, 8 + (d->compression == DNG_COMP_LJ92 ? raw * 3 / 4 : raw) + 4096)) goto oom;
    bb_put(&o, "II*\0\0\0\0\0", 8);   /* IFD0 offset patched below */
    if (d->compression == DNG_COMP_LJ92) {
        /* 256x256 tiles; a smaller image gets one tile of its size rounded up to 16 (TIFF rule) */
        tw = w < DNG_TILE ? (w + 15) & ~15u : DNG_TILE;
        th = h < DNG_TILE ? (h + 15) & ~15u : DNG_TILE;
        uint32_t tx = (w + tw - 1) / tw, ty = (h + th - 1) / th;
        ntiles = tx * ty;
        toff = malloc(ntiles * sizeof *toff);
        tcnt = malloc(ntiles * sizeof *tcnt);
        if (!toff || !tcnt) goto oom;
        for (uint32_t j = 0; j < ty; j++)
            for (uint32_t i = 0; i < tx; i++) {
                uint32_t k = j * tx + i;
                toff[k] = (uint32_t)o.len;
                if (dng_lj92_tile(img, w, h, w, i * tw, j * th, tw, th, 16, &o.p, &o.len, &o.cap)) goto oom;
                tcnt[k] = (uint32_t)o.len - toff[k];
                if (o.len & 1) bb_put(&o, "", 1);
            }
    } else {
        if (bb_reserve(&o.p, &o.cap, o.len + raw + 4096)) goto oom;
        unsigned char *p = o.p + o.len;
        for (size_t i = 0; i < (size_t)w * h; i++) { p[2 * i] = (unsigned char)img[i]; p[2 * i + 1] = (unsigned char)(img[i] >> 8); }
        o.len += raw;
    }
    if (o.oom) goto oom;
    if (o.len & 1) bb_put(&o, "", 1);
    if (o.len > 0xfff00000u) { free(o.p); free(toff); free(tcnt); snprintf(err, n, "dng: too large"); return GRAB_E_FORMAT; }

    ifd_t f0, fx;
    memset(&f0, 0, sizeof f0);
    memset(&fx, 0, sizeof fx);
    /* Exif IFD */
    if (d->exposure_s > 0) {
        double e = d->exposure_s;
        e_rationals(&fx, 33434, 0, &e, 1, 1000000);           /* ExposureTime */
    }
    if (d->iso > 0) e_short(&fx, 34855, (unsigned)(d->iso > 65535 ? 65535 : d->iso));   /* ISOSpeedRatings */
    e_bytes(&fx, 36864, T_UNDEF, "0230", 4);                  /* ExifVersion */
    e_ascii(&fx, 36867, d->datetime);                         /* DateTimeOriginal */

    e_long(&f0, 254, 0);                                       /* NewSubFileType: main image */
    e_long(&f0, 256, w);
    e_long(&f0, 257, h);
    e_short(&f0, 258, 16);                                     /* BitsPerSample */
    e_short(&f0, 259, d->compression == DNG_COMP_LJ92 ? 7 : 1);
    e_short(&f0, 262, 32803);                                  /* PhotometricInterpretation: CFA */
    e_ascii(&f0, 271, d->make);
    e_ascii(&f0, 272, d->model);
    e_short(&f0, 274, 1);                                      /* Orientation */
    e_short(&f0, 277, 1);                                      /* SamplesPerPixel */
    e_short(&f0, 284, 1);                                      /* PlanarConfiguration */
    e_ascii(&f0, 305, d->software);
    e_ascii(&f0, 306, d->datetime);
    if (d->compression == DNG_COMP_LJ92) {
        e_long(&f0, 322, tw);
        e_long(&f0, 323, th);
        e_longs(&f0, 324, toff, ntiles);
        e_longs(&f0, 325, tcnt, ntiles);
    } else {
        e_long(&f0, 273, 8);                                   /* StripOffsets */
        e_long(&f0, 278, h);                                   /* RowsPerStrip */
        e_long(&f0, 279, (uint32_t)raw);                       /* StripByteCounts */
    }
    { tent_t *e = ent(&f0, 33421, T_SHORT, 2); if (e) { bb_u16(&e->v, 2); bb_u16(&e->v, 2); } }   /* CFARepeatPatternDim */
    e_bytes(&f0, 33422, T_BYTE, d->cfa, 4);                    /* CFAPattern */
    tent_t *exif_ptr = ent(&f0, 34665, T_LONG, 1);             /* ExifIFD, patched */
    if (exif_ptr) bb_u32(&exif_ptr->v, 0);
    e_bytes(&f0, 50706, T_BYTE, "\1\4\0\0", 4);                /* DNGVersion 1.4.0.0 */
    e_bytes(&f0, 50707, T_BYTE, "\1\1\0\0", 4);                /* DNGBackwardVersion 1.1.0.0 */
    e_ascii(&f0, 50708, d->unique_model);
    { uint8_t cp[3] = { 0, 1, 2 }; e_bytes(&f0, 50710, T_BYTE, cp, 3); }   /* CFAPlaneColor: R G B */
    e_short(&f0, 50711, 1);                                    /* CFALayout: rectangular */
    e_long(&f0, 50714, d->black);                              /* BlackLevel (1x1 repeat) */
    e_long(&f0, 50717, d->white);                              /* WhiteLevel */
    if (d->has_color) {
        e_rationals(&f0, 50721, 1, d->color_matrix, 9, 10000); /* ColorMatrix1 */
        e_rationals(&f0, 50728, 0, d->neutral, 3, 1000000);    /* AsShotNeutral */
        e_short(&f0, 50778, (unsigned)d->illuminant);          /* CalibrationIlluminant1 */
    }
    free(toff);
    free(tcnt);
    if (ifd_oom(&f0) || ifd_oom(&fx)) { ifd_free(&f0); ifd_free(&fx); goto oom2; }

    uint32_t ifd0 = (uint32_t)o.len, exif = ifd0 + (uint32_t)ifd_size(&f0);
    if (exif_ptr) { exif_ptr->v.len = 0; bb_u32(&exif_ptr->v, exif); }
    o.p[4] = (unsigned char)ifd0; o.p[5] = (unsigned char)(ifd0 >> 8); o.p[6] = (unsigned char)(ifd0 >> 16); o.p[7] = (unsigned char)(ifd0 >> 24);
    ifd_write(&o, &f0);
    ifd_write(&o, &fx);
    ifd_free(&f0);
    ifd_free(&fx);
    if (o.oom) goto oom2;
    *out = o.p;
    *len = o.len;
    return 0;
oom:
    free(toff);
    free(tcnt);
oom2:
    free(o.p);
    snprintf(err, n, "dng: out of memory");
    return GRAB_E_NOMEM;
}

/* ---------------- /proc/umap/isp: AWB gains, CCM, Bayer order, ISO, exposure lines ---------------- */

/* "0x 160" (the proc printer pads inside the hex field) -> "0x160"; then whitespace split */
static int split_hexrow(const char *line, char *tmp, size_t cap, char **tok, int max)
{
    size_t o = 0;
    for (const char *s = line; *s && o + 2 < cap; s++) {
        tmp[o++] = *s;
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
            tmp[o++] = *++s;
            while (s[1] == ' ') s++;
        }
    }
    tmp[o] = 0;
    int n = 0;
    char *s = tmp;
    while (*s && n < max) {
        while (c_isspace((unsigned char)*s)) s++;
        if (!*s) break;
        tok[n++] = s;
        while (*s && !c_isspace((unsigned char)*s)) s++;
        if (*s) *s++ = 0;
    }
    return n;
}

static int hexval(const char *t, unsigned long *v)
{
    if (t[0] != '0' || (t[1] != 'x' && t[1] != 'X') || !t[2]) return -1;
    char *e;
    *v = strtoul(t + 2, &e, 16);
    return *e ? -1 : 0;
}

int grab_isp_meta_read(const char *path, grab_isp_meta_t *m)
{
    static char buf[65536];
    memset(m, 0, sizeof *m);
    if (read_file(path ? path : "/proc/umap/isp", buf, sizeof buf) < 0) return -1;
    char *save = NULL, *prev = NULL, tmp[512], *tok[24];
    for (char *l = strtok_r(buf, "\n", &save); l; prev = l, l = strtok_r(NULL, "\n", &save)) {
        if (!prev) continue;
        if (strstr(prev, "Gain0") && strstr(prev, "Gain3") && strstr(prev, "CoTemp")) {
            unsigned long g[4];
            long ct;
            if (split_hexrow(l, tmp, sizeof tmp, tok, 24) >= 5 && !hexval(tok[0], &g[0]) && !hexval(tok[1], &g[1]) &&
                !hexval(tok[2], &g[2]) && !hexval(tok[3], &g[3]) && !parse_long(tok[4], &ct)) {
                for (int i = 0; i < 4; i++) m->gain[i] = g[i] / 256.0;
                m->cotemp = (int)ct;
                m->have_awb = 1;
            }
        } else if (strstr(prev, "Color00") && strstr(prev, "Color22")) {
            int ok = split_hexrow(l, tmp, sizeof tmp, tok, 24) >= 9;
            for (int i = 0; ok && i < 9; i++) {
                unsigned long v;
                if (hexval(tok[i], &v) || v > 0xffff) ok = 0;
                else m->ccm[i] = (v & 0x8000 ? -(double)(v & 0x7fff) : (double)v) / 256.0;   /* sign + 8.8 magnitude */
            }
            m->have_ccm = ok;
        } else if (strstr(prev, "Again") && strstr(prev, "SysGain") && strstr(prev, "Line")) {
            if (split_hexrow(l, tmp, sizeof tmp, tok, 24) >= 6 && !parse_long(tok[4], &m->iso) && !parse_long(tok[5], &m->line)) m->have_ae = 1;
        } else if (strstr(prev, "Comp") && strstr(prev, "EVbias") && strstr(prev, "Fps")) {
            if (split_hexrow(l, tmp, sizeof tmp, tok, 24) >= 8) m->fps = atof(tok[7]);
        } else if (strstr(prev, "WndX") && strstr(prev, "Bayer")) {
            int k = split_hexrow(l, tmp, sizeof tmp, tok, 24);
            const char *b = k > 0 ? tok[k - 1] : "";
            if (strlen(b) == 4) {
                int ok = 1;
                for (int i = 0; i < 4; i++) {
                    if (b[i] == 'R') m->cfa[i] = 0;
                    else if (b[i] == 'G') m->cfa[i] = 1;
                    else if (b[i] == 'B') m->cfa[i] = 2;
                    else ok = 0;
                }
                m->have_bayer = ok;
            }
        }
    }
    return 0;
}

/* ---------------- colour ---------------- */

/* the device at 5780 K (tests/proc_umap_isp.txt): used when the ISP state cannot be read */
static const double DEF_GAIN[4] = { 0x221 / 256.0, 0x10f / 256.0, 0x10f / 256.0, 0x211 / 256.0 };
static const double DEF_CCM[9] = { 0x160 / 256.0, -0x4d / 256.0, -0x13 / 256.0,
                                   -0x44 / 256.0, 0x181 / 256.0, -0x3d / 256.0,
                                   0x2c / 256.0, -0xba / 256.0, 0x18e / 256.0 };
/* linear sRGB (D65) -> XYZ */
static const double SRGB2XYZ[9] = { 0.4124564, 0.3575761, 0.1804375, 0.2126729, 0.7151522, 0.0721750, 0.0193339, 0.1191920, 0.9503041 };
static const double D65[3] = { 0.95047, 1.0, 1.08883 };

static void mat_mul(const double *a, const double *b, double *r)
{
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) r[i * 3 + j] = a[i * 3] * b[j] + a[i * 3 + 1] * b[3 + j] + a[i * 3 + 2] * b[6 + j];
}

static int mat_inv(const double *m, double *r)
{
    double c[9] = { m[4] * m[8] - m[5] * m[7], m[2] * m[7] - m[1] * m[8], m[1] * m[5] - m[2] * m[4],
                    m[5] * m[6] - m[3] * m[8], m[0] * m[8] - m[2] * m[6], m[2] * m[3] - m[0] * m[5],
                    m[3] * m[7] - m[4] * m[6], m[1] * m[6] - m[0] * m[7], m[0] * m[4] - m[1] * m[3] };
    double det = m[0] * c[0] + m[1] * c[3] + m[2] * c[6];
    if (fabs(det) < 1e-9) return -1;
    for (int i = 0; i < 9; i++) r[i] = c[i] / det;
    return 0;
}

static int color_plausible(const double *g, const double *ccm)
{
    for (int i = 0; i < 4; i++) if (!(g[i] >= 0.25 && g[i] <= 16)) return 0;
    for (int i = 0; i < 3; i++) {
        double s = ccm[i * 3] + ccm[i * 3 + 1] + ccm[i * 3 + 2];
        if (!(s > 0.5 && s < 1.5)) return 0;
    }
    double inv[9];
    return mat_inv(ccm, inv) == 0;
}

/* The ISP renders  sRGB_lin = CCM * diag(gR, gG, gB) * camera  (camera = raw - black).
 * So camera -> XYZ = SRGB2XYZ * CCM * diag(g), and ColorMatrix1 (XYZ -> camera) is its inverse,
 * scaled so that D65 white maps to a camera value of max 1.  The rows of the CCM sum to 1, so the
 * scene white the AWB found maps to D65 in XYZ and to 1/g in camera space = AsShotNeutral:
 * a raw converter reproduces the white balance and the colour rendering of the video. */
static int color_from(const double *g, const double *ccm, dng_info_t *d)
{
    double gg = (g[1] + g[2]) / 2, dg[9] = { g[0], 0, 0, 0, gg, 0, 0, 0, g[3] }, t[9], c2x[9], cm[9];
    mat_mul(ccm, dg, t);
    mat_mul(SRGB2XYZ, t, c2x);
    if (mat_inv(c2x, cm)) return -1;
    double mx = 0;
    for (int i = 0; i < 3; i++) {
        double v = cm[i * 3] * D65[0] + cm[i * 3 + 1] * D65[1] + cm[i * 3 + 2] * D65[2];
        if (v > mx) mx = v;
    }
    if (!(mx > 0)) return -1;
    for (int i = 0; i < 9; i++) d->color_matrix[i] = cm[i] / mx;
    d->neutral[0] = gg / g[0];
    d->neutral[1] = 1.0;
    d->neutral[2] = gg / g[3];
    d->illuminant = 21;   /* D65: the XYZ of the white point the matrix was derived for */
    d->has_color = 1;
    return 0;
}

const char *grab_dng_info(dng_info_t *d, uint32_t w, uint32_t h, const grab_isp_meta_t *m, const grab_dng_opts_t *o, long wall)
{
    memset(d, 0, sizeof *d);
    d->width = w;
    d->height = h;
    d->black = o && o->black >= 0 ? (uint32_t)o->black : DNG_BLACK_DEFAULT;
    d->white = DNG_WHITE_12BIT;
    d->compression = o ? o->compression : DNG_COMP_NONE;
    static const uint8_t rggb[4] = { 0, 1, 1, 2 };
    memcpy(d->cfa, m && m->have_bayer ? m->cfa : rggb, 4);
    strlcpy_s(d->make, "HiSilicon", sizeof d->make);
    strlcpy_s(d->model, "Hi3519V101 IMX385", sizeof d->model);
    strlcpy_s(d->unique_model, "HiSilicon Hi3519V101 IMX385 (aegrab)", sizeof d->unique_model);
    snprintf(d->software, sizeof d->software, "aegrab %s", GRAB_VERSION);
    if (wall > 0) {
        time_t t = (time_t)wall;
        struct tm tm;
        if (!localtime_r(&t, &tm) || strftime(d->datetime, sizeof d->datetime, "%Y:%m:%d %H:%M:%S", &tm) != 19) d->datetime[0] = 0;
    }
    const char *src = "default";
    if (m && m->have_awb && m->have_ccm && color_plausible(m->gain, m->ccm) && color_from(m->gain, m->ccm, d) == 0) src = "isp";
    else color_from(DEF_GAIN, DEF_CCM, d);
    if (m && m->have_ae) {
        if (m->iso > 0) d->iso = (int)(m->iso > 65535 ? 65535 : m->iso);
        if (m->line > 0) d->exposure_s = m->line * (0.5 / DNG_LINES500);
    }
    return src;
}

int grab_dng_encode(const grab_img_t *img, const grab_dng_opts_t *o, unsigned char **out, size_t *len,
                    char *meta, size_t mn, char *err, size_t n)
{
    grab_isp_meta_t m;
    int have = !(o && o->isp_path && !*o->isp_path) && grab_isp_meta_read(o ? o->isp_path : NULL, &m) == 0;
    dng_info_t d;
    const char *src = grab_dng_info(&d, img->width, img->height, have ? &m : NULL, o, wall_s());
    if (meta && mn)
        snprintf(meta, mn, "%s black=%u colour=%s neutral=%.3f,%.3f,%.3f iso=%d exp_us=%.0f", d.compression ? "lj92" : "uncompressed",
                 d.black, src, d.neutral[0], d.neutral[1], d.neutral[2], d.iso, d.exposure_s * 1e6);
    return dng_build(&d, (const uint16_t *)img->data, out, len, err, n);
}
