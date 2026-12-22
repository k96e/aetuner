/* grab_jpeg.c - NV21 frame -> JPEG file with libjpeg-turbo (see grab_jpeg.h, GRAB.md section 10) */
#include "grab_jpeg.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>
#include <jpeglib.h>
#include <jerror.h>

int grab_jpeg_range_of(const char *s)
{
    if (!s) return -1;
    if (!strcmp(s, "full")) return JPEG_RANGE_FULL;
    if (!strcmp(s, "limited")) return JPEG_RANGE_LIMITED;
    return -1;
}

const char *grab_jpeg_range_name(int range) { return range == JPEG_RANGE_LIMITED ? "limited" : "full"; }

typedef struct {
    struct jpeg_error_mgr pub;
    jmp_buf jb;
    char msg[JMSG_LENGTH_MAX];
} jerr_t;

static void on_error(j_common_ptr c)
{
    jerr_t *e = (jerr_t *)c->err;
    (*c->err->format_message)(c, e->msg);
    longjmp(e->jb, 1);
}

static void on_message(j_common_ptr c) { (void)c; }   /* warnings: not printed */

/* the planes as libjpeg reads them (raw data, 4:2:0) */
typedef struct {
    uint32_t ow, oh, cw, ch;       /* output size, chroma size */
    const unsigned char *y;        /* luma rows, ystride apart (the frame itself or ybuf) */
    uint32_t ystride;
    unsigned char *ybuf, *cb, *cr; /* cb / cr: cstride x ch */
    uint32_t cstride;
    unsigned char *out;            /* the JPEG file (malloc'd, grown by out_empty); always the live block */
    size_t outcap, outlen;
    int quality, nomem;
    char msg[JMSG_LENGTH_MAX + 64];
} enc_t;

/* Output buffer of the encoder.  Not jpeg_mem_dest: that one stores the buffer address only when it is
 * created and in jpeg_finish_compress, so after an error in between the caller holds the freed first
 * block and cannot reach the current one (1.3.0: double free + leak when an enlargement failed). */
#define OUT_FIRST (64u * 1024)

typedef struct {
    struct jpeg_destination_mgr pub;   /* first member: ci.dest points to it */
    enc_t *e;
} dest_t;

static void out_init(j_compress_ptr c)
{
    enc_t *e = ((dest_t *)c->dest)->e;
    if (!(e->out = malloc(OUT_FIRST))) ERREXIT1(c, JERR_OUT_OF_MEMORY, 10);
    e->outcap = OUT_FIRST;
    c->dest->next_output_byte = e->out;
    c->dest->free_in_buffer = e->outcap;
}

/* buffer full: double it.  On failure e->out stays valid and grab_jpeg_encode frees it */
static boolean out_empty(j_compress_ptr c)
{
    enc_t *e = ((dest_t *)c->dest)->e;
    unsigned char *p = realloc(e->out, e->outcap * 2);
    if (!p) ERREXIT1(c, JERR_OUT_OF_MEMORY, 10);
    e->out = p;
    c->dest->next_output_byte = p + e->outcap;
    c->dest->free_in_buffer = e->outcap;
    e->outcap *= 2;
    return TRUE;
}

static void out_term(j_compress_ptr c)
{
    enc_t *e = ((dest_t *)c->dest)->e;
    e->outlen = e->outcap - c->dest->free_in_buffer;
}

static uint32_t round8(uint32_t v) { return (v + 7u) & ~7u; }

/* 0 or -1 (e->msg); e->out is the caller's to free either way.
 * The setjmp lives here so that nothing of the caller is clobbered. */
static int encode_core(enc_t *e)
{
    struct jpeg_compress_struct ci;
    jerr_t je;
    dest_t dst = { { NULL, 0, out_init, out_empty, out_term }, e };
    memset(&ci, 0, sizeof ci);
    ci.err = jpeg_std_error(&je.pub);
    je.pub.error_exit = on_error;
    je.pub.output_message = on_message;
    if (setjmp(je.jb)) {
        snprintf(e->msg, sizeof e->msg, "libjpeg: %s", je.msg);
        e->nomem = je.pub.msg_code == JERR_OUT_OF_MEMORY;
        jpeg_destroy_compress(&ci);
        return -1;
    }
    jpeg_create_compress(&ci);
    ci.dest = &dst.pub;
    ci.image_width = e->ow;
    ci.image_height = e->oh;
    ci.input_components = 3;
    ci.in_color_space = JCS_YCbCr;
    jpeg_set_defaults(&ci);
    jpeg_set_colorspace(&ci, JCS_YCbCr);
    jpeg_set_quality(&ci, e->quality, TRUE);
    ci.raw_data_in = TRUE;
    ci.dct_method = JDCT_ISLOW;
    ci.optimize_coding = FALSE;          /* standard Huffman tables: one pass */
    ci.comp_info[0].h_samp_factor = 2; ci.comp_info[0].v_samp_factor = 2;
    ci.comp_info[1].h_samp_factor = 1; ci.comp_info[1].v_samp_factor = 1;
    ci.comp_info[2].h_samp_factor = 1; ci.comp_info[2].v_samp_factor = 1;
    jpeg_start_compress(&ci, TRUE);

    JSAMPROW yr[16], br[8], rr[8];
    JSAMPARRAY planes[3] = { yr, br, rr };
    while (ci.next_scanline < ci.image_height) {
        uint32_t base = ci.next_scanline;
        /* rows past the bottom edge repeat the last row (the library needs whole 16-row MCU rows) */
        for (uint32_t i = 0; i < 16; i++) {
            uint32_t r = base + i < e->oh ? base + i : e->oh - 1;
            yr[i] = (JSAMPROW)(e->y + (size_t)r * e->ystride);
        }
        for (uint32_t i = 0; i < 8; i++) {
            uint32_t r = base / 2 + i < e->ch ? base / 2 + i : e->ch - 1;
            br[i] = e->cb + (size_t)r * e->cstride;
            rr[i] = e->cr + (size_t)r * e->cstride;
        }
        if (jpeg_write_raw_data(&ci, planes, 16) != 16) {
            snprintf(e->msg, sizeof e->msg, "libjpeg: raw data not accepted at row %u", base);
            jpeg_destroy_compress(&ci);
            return -1;
        }
    }
    jpeg_finish_compress(&ci);
    jpeg_destroy_compress(&ci);
    return 0;
}

static void make_luts(int range, unsigned char ylut[256], unsigned char clut[256])
{
    for (int i = 0; i < 256; i++) {
        if (range == JPEG_RANGE_LIMITED) {
            double y = (i - 16) * 255.0 / 219.0, c = (i - 128) * 255.0 / 224.0 + 128.0;
            ylut[i] = (unsigned char)(y <= 0 ? 0 : y >= 255 ? 255 : (int)(y + 0.5));
            clut[i] = (unsigned char)(c <= 0 ? 0 : c >= 255 ? 255 : (int)(c + 0.5));
        } else ylut[i] = clut[i] = (unsigned char)i;
    }
}

int grab_jpeg_encode(const grab_img_t *img, const grab_jpeg_opts_t *o, unsigned char **out, size_t *len,
                     uint32_t *ow_out, uint32_t *oh_out, char *meta, size_t mn, char *err, size_t n)
{
    *out = NULL;
    *len = 0;
    err[0] = 0;
    if (meta && mn) meta[0] = 0;
    int q = o && o->quality > 0 ? o->quality : JPEG_QUALITY_DEFAULT;
    int s = o && o->scale > 0 ? o->scale : 1;
    int range = o ? o->range : JPEG_RANGE_FULL;
    uint32_t w = img->width, h = img->height;
    if (q > 100) { snprintf(err, n, "jpeg quality %d outside 1..100", q); return GRAB_E_FORMAT; }
    if (s != 1 && s != 2) { snprintf(err, n, "jpeg scale %d: only 1 or 2", s); return GRAB_E_FORMAT; }
    if (range != JPEG_RANGE_FULL && range != JPEG_RANGE_LIMITED) { snprintf(err, n, "jpeg range %d unknown", range); return GRAB_E_FORMAT; }
    if (img->kind != GRAB_YUV || !img->data || w < 16 || h < 16 || w > 8192 || h > 8192 || (w & 1) || (h & 1) ||
        img->len != (size_t)w * h * 3 / 2) {
        snprintf(err, n, "jpeg needs an NV21 frame (even width/height 16..8192, %ux%u, %lu bytes given)", w, h, (unsigned long)img->len);
        return GRAB_E_FORMAT;
    }
    if (s == 2 && ((w & 3) || (h & 3))) { snprintf(err, n, "jpeg scale 2 needs width and height divisible by 4 (%ux%u)", w, h); return GRAB_E_FORMAT; }

    enc_t e;
    memset(&e, 0, sizeof e);
    e.quality = q;
    e.ow = w / (uint32_t)s; e.oh = h / (uint32_t)s;
    e.cw = e.ow / 2; e.ch = e.oh / 2;
    e.cstride = round8(e.cw);                 /* the library reads whole 8x8 blocks */
    unsigned char ylut[256], clut[256];
    make_luts(range, ylut, clut);

    const unsigned char *Y = img->data, *C = img->data + (size_t)w * h;
    unsigned ymin = 255, ymax = 0;
    for (size_t i = 0; i < (size_t)w * h; i++) {
        unsigned v = Y[i];
        if (v < ymin) ymin = v;
        if (v > ymax) ymax = v;
    }

    int copy_y = s != 1 || range != JPEG_RANGE_FULL || (e.ow & 7);
    e.cb = malloc((size_t)e.cstride * e.ch);
    e.cr = malloc((size_t)e.cstride * e.ch);
    if (copy_y) {
        e.ystride = round8(e.ow);
        e.ybuf = malloc((size_t)e.ystride * e.oh);
        e.y = e.ybuf;
    } else {
        e.ystride = w;
        e.y = Y;
    }
    if (!e.cb || !e.cr || (copy_y && !e.ybuf)) {
        free(e.cb); free(e.cr); free(e.ybuf);
        snprintf(err, n, "out of memory (jpeg planes)");
        return GRAB_E_NOMEM;
    }

    /* luma: copy only when it has to change (half size, range, width not a multiple of 8) */
    if (copy_y) {
        for (uint32_t y = 0; y < e.oh; y++) {
            unsigned char *d = e.ybuf + (size_t)y * e.ystride;
            if (s == 1) {
                const unsigned char *sr = Y + (size_t)y * w;
                for (uint32_t x = 0; x < e.ow; x++) d[x] = ylut[sr[x]];
            } else {
                const unsigned char *a = Y + (size_t)(2 * y) * w, *b = a + w;
                for (uint32_t x = 0; x < e.ow; x++)
                    d[x] = ylut[(a[2 * x] + a[2 * x + 1] + b[2 * x] + b[2 * x + 1] + 2) >> 2];
            }
            for (uint32_t x = e.ow; x < e.ystride; x++) d[x] = d[e.ow - 1];
        }
    }
    /* chroma: NV21 rows are V U V U ...; JPEG Cb = U, Cr = V */
    for (uint32_t y = 0; y < e.ch; y++) {
        unsigned char *db = e.cb + (size_t)y * e.cstride, *dr = e.cr + (size_t)y * e.cstride;
        if (s == 1) {
            const unsigned char *sr = C + (size_t)y * w;
            for (uint32_t x = 0; x < e.cw; x++) { dr[x] = clut[sr[2 * x]]; db[x] = clut[sr[2 * x + 1]]; }
        } else {
            const unsigned char *a = C + (size_t)(2 * y) * w, *b = a + w;
            for (uint32_t x = 0; x < e.cw; x++) {
                const unsigned char *p = a + 4 * x, *r = b + 4 * x;   /* pairs 2x and 2x+1 of two chroma rows */
                dr[x] = clut[(p[0] + p[2] + r[0] + r[2] + 2) >> 2];
                db[x] = clut[(p[1] + p[3] + r[1] + r[3] + 2) >> 2];
            }
        }
        for (uint32_t x = e.cw; x < e.cstride; x++) { db[x] = db[e.cw - 1]; dr[x] = dr[e.cw - 1]; }
    }

    int r = encode_core(&e);
    free(e.ybuf); free(e.cb); free(e.cr);
    if (r) {
        free(e.out);
        snprintf(err, n, "%s", e.msg);
        return e.nomem ? GRAB_E_NOMEM : GRAB_E_FORMAT;
    }
    *out = e.out;
    *len = e.outlen;
    if (ow_out) *ow_out = e.ow;
    if (oh_out) *oh_out = e.oh;
    if (meta && mn) snprintf(meta, mn, "q=%d scale=%d range=%s y=%u..%u", q, s, grab_jpeg_range_name(range), ymin, ymax);
    return 0;
}
