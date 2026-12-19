/* grab.c - single-frame grab sequences of aegrab (see grab.h, GRAB.md) */
#include "grab.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>

_Static_assert(sizeof(grab_dump_attr_t) == GRAB_VI_DUMP_SIZE, "VI_DUMP_ATTR_S is 32 bytes on the device");
_Static_assert(__builtin_offsetof(grab_frame_lead_t, phy) == 24, "u32PhyAddr at 24");
_Static_assert(__builtin_offsetof(grab_frame_lead_t, stride) == 48, "u32Stride at 48");
_Static_assert(__builtin_offsetof(grab_frame_lead_t, pts) == 104, "u64pts at 104");
_Static_assert(sizeof(grab_frame_lead_t) <= GRAB_FRAME_SIZE, "lead fits");

#define GUARD_BYTE 0xA5
#define ERR_CODE(r) ((unsigned)(r) & 0x1fffu)
#define EN_ERR_BUF_EMPTY 14

const char *grab_kind_name(int kind) { return kind == GRAB_RAW ? "raw" : "yuv"; }

void grab_frame_init(grab_frame_t *fr) { memset(fr->b, GUARD_BYTE, sizeof fr->b); }

int grab_frame_guard_ok(const grab_frame_t *fr)
{
    for (size_t i = GRAB_FRAME_SIZE; i < sizeof fr->b; i++) if (fr->b[i] != GUARD_BYTE) return 0;
    return 1;
}

void grab_img_free(grab_img_t *img) { free(img->data); img->data = NULL; img->len = 0; }

static void lead_desc(const grab_frame_lead_t *f, char *s, size_t n)
{
    snprintf(s, n, "w=%u h=%u pixfmt=%u compress=%u phy=%#x/%#x stride=%u/%u pts=%llu", f->width, f->height,
             f->pixfmt, f->compress, f->phy[0], f->phy[1], f->stride[0], f->stride[1], (unsigned long long)f->pts);
}

int grab_check_frame(const grab_frame_t *fr, int kind, char *err, size_t n)
{
    const grab_frame_lead_t *f = &fr->f;
    char d[200];
    lead_desc(f, d, sizeof d);
    if (!grab_frame_guard_ok(fr)) { snprintf(err, n, "the MPI wrote past %d bytes of the frame struct (ABI mismatch)", GRAB_FRAME_SIZE); return GRAB_E_FORMAT; }
    if (f->width < 64 || f->width > 4608 || f->height < 64 || f->height > 4096 || (f->width & 1) || (f->height & 1)) {
        snprintf(err, n, "implausible frame size (ABI mismatch?): %s", d);
        return GRAB_E_FORMAT;
    }
    if (f->compress != 0) { snprintf(err, n, "compressed frame not supported: %s", d); return GRAB_E_FORMAT; }
    if (kind == GRAB_RAW) {
        if (f->pixfmt != GRAB_PIXFMT_BAYER_12) { snprintf(err, n, "not a 12 bit Bayer frame (want pixfmt %d): %s", GRAB_PIXFMT_BAYER_12, d); return GRAB_E_FORMAT; }
        if (!f->phy[0] || f->stride[0] < (f->width * 12 + 7) / 8 || f->stride[0] > 4 * f->width + 256) {
            snprintf(err, n, "implausible raw address/stride: %s", d);
            return GRAB_E_FORMAT;
        }
    } else {
        if (f->pixfmt != GRAB_PIXFMT_SP420) { snprintf(err, n, "not a YUV semi-planar 4:2:0 frame (want pixfmt %d): %s", GRAB_PIXFMT_SP420, d); return GRAB_E_FORMAT; }
        if (!f->phy[0] || !f->phy[1] || f->stride[0] < f->width || f->stride[1] < f->width ||
            f->stride[0] > 2 * f->width + 256 || f->stride[1] > 2 * f->width + 256) {
            snprintf(err, n, "implausible yuv addresses/strides: %s", d);
            return GRAB_E_FORMAT;
        }
    }
    return 0;
}

/* 12 bit packed, little endian bit stream: 3 bytes = 2 pixels (p0 = bits 0..11, p1 = bits 12..23) */
void grab_unpack12(const unsigned char *src, uint32_t stride, uint32_t w, uint32_t h, uint16_t *dst)
{
    for (uint32_t y = 0; y < h; y++) {
        const unsigned char *s = src + (size_t)y * stride;
        uint16_t *d = dst + (size_t)y * w;
        for (uint32_t x = 0; x + 1 < w; x += 2, s += 3) {
            uint32_t v = s[0] | ((uint32_t)s[1] << 8) | ((uint32_t)s[2] << 16);
            d[x] = (uint16_t)(v & 0xfff);
            d[x + 1] = (uint16_t)(v >> 12);
        }
    }
}

/* ---------------- state file (raw only) ---------------- */

int grab_state_write(const char *path, const grab_dump_attr_t *a, int chn, uint32_t depth, long pid)
{
    const uint32_t *w = (const uint32_t *)a;
    char buf[256];
    int len = snprintf(buf, sizeof buf, "aegrab_state=1\npid=%ld\nchn=%d\ndepth=%u\nattr=%08x %08x %08x %08x %08x %08x %08x %08x\nend=1\n",
                       pid, chn, depth, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0) return -1;
    int ok = write(fd, buf, (size_t)len) == len;
    fsync(fd);
    if (close(fd) != 0) ok = 0;
    if (!ok) { unlink(path); return -1; }
    return 0;
}

/* 0 = valid, 1 = no file, -1 = present but incomplete (killed while writing: nothing was changed yet) */
int grab_state_read(const char *path, grab_dump_attr_t *a, int *chn, uint32_t *depth, long *pid)
{
    char buf[512];
    if (read_file(path, buf, sizeof buf) < 0) return errno == ENOENT ? 1 : -1;
    uint32_t w[8];
    unsigned d;
    long p;
    int c = GRAB_VI_RAW_CHN_MIN;   /* 1.0.0 / 1.0.1 files have no chn= line: they always used 18 */
    char *s;
    if (!strstr(buf, "aegrab_state=1\n") || !strstr(buf, "\nend=1\n")) return -1;
    if (!(s = strstr(buf, "\npid=")) || sscanf(s + 5, "%ld", &p) != 1) return -1;
    if (!(s = strstr(buf, "\ndepth=")) || sscanf(s + 7, "%u", &d) != 1) return -1;
    if ((s = strstr(buf, "\nchn=")) && (sscanf(s + 5, "%d", &c) != 1 || c < GRAB_VI_RAW_CHN_MIN || c > GRAB_VI_RAW_CHN_MAX)) return -1;
    if (!(s = strstr(buf, "\nattr=")) ||
        sscanf(s + 6, "%x %x %x %x %x %x %x %x", &w[0], &w[1], &w[2], &w[3], &w[4], &w[5], &w[6], &w[7]) != 8) return -1;
    memcpy(a, w, sizeof w);
    *chn = c;
    *depth = d;
    *pid = p;
    return 0;
}

static int pid_is_aegrab(long pid)
{
    if (pid <= 0 || pid == (long)getpid()) return 0;
    if (kill((pid_t)pid, 0) != 0 && errno != EPERM) return 0;
    char path[64], cmd[256];
    snprintf(path, sizeof path, "/proc/%ld/cmdline", pid);
    long n = read_file(path, cmd, sizeof cmd);
    if (n <= 0) return 0;
    for (long i = 0; i < n; i++) if (!cmd[i]) cmd[i] = ' ';
    return strstr(cmd, "aegrab") != NULL;
}

/* put the VI dump back: dump off, raw channel depth, dump attribute.  Returns 0 or GRAB_E_RESTORE. */
static int vi_restore(const grab_ops_t *o, const grab_dump_attr_t *a, int chn, uint32_t depth, int disable, char *msg, size_t n)
{
    int rd = disable ? o->vi_disable_dump(GRAB_VI_DEV) : 0;
    int rp = o->vi_set_depth(chn, depth);
    int ra = o->vi_set_dump_attr(GRAB_VI_DEV, a);
    if (rp || ra) {
        snprintf(msg, n, "VI dump state NOT restored (DisableBayerDump %#x, SetFrameDepth(%d,%u) %#x, SetDevDumpAttr %#x)",
                 (unsigned)rd, chn, depth, (unsigned)rp, (unsigned)ra);
        return GRAB_E_RESTORE;
    }
    if (rd) LOGW("DisableBayerDump: %#x (dump probably already off)", (unsigned)rd);
    return 0;
}

int grab_restore_stale(const grab_ops_t *o, const char *path, char *msg, size_t n)
{
    grab_dump_attr_t a;
    uint32_t depth;
    long pid;
    int chn;
    msg[0] = 0;
    int r = grab_state_read(path, &a, &chn, &depth, &pid);
    if (r == 1) return 0;
    if (r < 0) {
        /* written before any change: an incomplete file means nothing was touched */
        LOGW("%s incomplete - removed (no VI change had been made)", path);
        unlink(path);
        return 0;
    }
    if (pid_is_aegrab(pid)) { snprintf(msg, n, "another aegrab (pid %ld) is capturing raw (%s)", pid, path); return GRAB_E_BUSY; }
    LOGW("restoring the VI dump state left by pid %ld (%s)", pid, path);
    if (vi_restore(o, &a, chn, depth, 1, msg, n)) return GRAB_E_RESTORE;
    unlink(path);
    snprintf(msg, n, "VI dump state of pid %ld restored (dump off, channel %d depth %u)", pid, chn, depth);
    return 0;
}

/* ---------------- frame wait ---------------- */

typedef struct {
    const grab_ops_t *o;
    const grab_opts_t *opt;
    int  (*get)(const grab_opts_t *opt, const grab_ops_t *o, void *fr, int ms);
    int  (*rel)(const grab_opts_t *opt, const grab_ops_t *o, const void *fr);
} src_t;

static int raw_chn(const grab_opts_t *opt) { return opt->raw_chn ? opt->raw_chn : GRAB_VI_RAW_CHN; }
static int vi_get(const grab_opts_t *opt, const grab_ops_t *o, void *fr, int ms) { return o->vi_get_frame(raw_chn(opt), fr, ms); }
static int vi_rel(const grab_opts_t *opt, const grab_ops_t *o, const void *fr) { return o->vi_release_frame(raw_chn(opt), fr); }
static int vp_get(const grab_opts_t *opt, const grab_ops_t *o, void *fr, int ms) { return o->vpss_get_frame(opt->vpss_grp, opt->vpss_chn, fr, ms); }
static int vp_rel(const grab_opts_t *opt, const grab_ops_t *o, const void *fr) { return o->vpss_release_frame(opt->vpss_grp, opt->vpss_chn, fr); }

static void release(const src_t *s, const grab_frame_t *fr)
{
    int r = s->rel(s->opt, s->o, fr);
    if (r) LOGW("Release%sFrame: %#x", s->opt->kind == GRAB_RAW ? "" : "Chn", (unsigned)r);
}

/* layout / format / pts checks of a frame just fetched; on failure it is released */
static int fetched_ok(const src_t *s, grab_frame_t *fr, uint64_t t0, char *err, size_t n)
{
    int c = grab_check_frame(fr, s->opt->kind, err, n);
    if (c) { release(s, fr); return c; }
    uint64_t now = 0;
    if (s->o->cur_pts(&now) == 0 && (fr->f.pts > now + 5000000ull || fr->f.pts + 600000000ull < t0)) {
        char d[200];
        lead_desc(&fr->f, d, sizeof d);
        snprintf(err, n, "implausible pts (now %llu, start %llu): %s", (unsigned long long)now, (unsigned long long)t0, d);
        release(s, fr);
        return GRAB_E_FORMAT;
    }
    return 0;
}

/* 1.3.0 (yuv, max_age_ms): empty the queue without waiting (timeout 0) and keep only the newest
 * frame (stopping early at a frame newer than t0); it is used if its pts is at most max_age_ms
 * before t0.  *got = 1: fr is held.  Every other frame taken out is released and counted in *skipped. */
static int latest_frame(const src_t *s, grab_frame_t *fr, uint64_t t0, int *skipped, int *got, char *err, size_t n)
{
    const grab_ops_t *o = s->o;
    grab_frame_t tmp;
    *got = 0;
    for (int i = 0; i < 64; i++) {   /* the queue holds a few frames (depth 8); bounded anyway */
        if (o->stop_requested && o->stop_requested()) break;   /* next_frame reports it */
        grab_frame_init(&tmp);
        int r = s->get(s->opt, o, &tmp, 0);
        if (r) {
            if (ERR_CODE(r) == EN_ERR_BUF_EMPTY || r == -1) break;   /* queue empty */
            snprintf(err, n, "Get%sFrame failed: %#x", s->opt->kind == GRAB_RAW ? "" : "Chn", (unsigned)r);
            if (*got) { release(s, fr); *got = 0; }
            return GRAB_E_MPI;
        }
        int c = fetched_ok(s, &tmp, t0, err, n);
        if (c) { if (*got) { release(s, fr); *got = 0; } return c; }
        if (*got) { release(s, fr); (*skipped)++; }
        memcpy(fr, &tmp, sizeof tmp);
        *got = 1;
        if (fr->f.pts >= t0) break;   /* already newer than the request: as good as waiting */
    }
    if (*got && fr->f.pts + (uint64_t)s->opt->max_age_ms * 1000u < t0) {   /* too old: wait for a new one */
        release(s, fr);
        (*skipped)++;
        *got = 0;
    }
    return 0;
}

/* Wait for the first frame with pts >= t0, then skip opt->skip more.  On 0 the frame is held. */
static int next_frame(const src_t *s, grab_frame_t *fr, uint64_t t0, long long deadline, int *skipped, char *err, size_t n)
{
    const grab_ops_t *o = s->o;
    int skip = s->opt->skip, last = 0;
    *skipped = 0;
    for (;;) {
        if (o->stop_requested && o->stop_requested()) { snprintf(err, n, "interrupted"); return GRAB_E_STOP; }
        long long left = deadline - now_ms();
        if (left <= 0) {
            snprintf(err, n, "no frame within the timeout (last code %#x, %d frames discarded)", (unsigned)last, *skipped);
            return GRAB_E_TIMEOUT;
        }
        grab_frame_init(fr);
        /* slices of <= 3 s: a 2 s slow-shutter frame normally arrives within one call;
         * a signal interrupts the call (no SA_RESTART) and is seen at the top of the loop */
        int r = s->get(s->opt, o, fr, left > 3000 ? 3000 : (int)left);
        if (r) {
            last = r;
            if (o->stop_requested && o->stop_requested()) continue;
            if (ERR_CODE(r) == EN_ERR_BUF_EMPTY || r == -1) continue;   /* nothing yet / EINTR */
            snprintf(err, n, "Get%sFrame failed: %#x", s->opt->kind == GRAB_RAW ? "" : "Chn", (unsigned)r);
            return GRAB_E_MPI;
        }
        int c = fetched_ok(s, fr, t0, err, n);
        if (c) return c;
        if (fr->f.pts < t0) { release(s, fr); (*skipped)++; continue; }   /* queued before we asked */
        if (skip > 0) { release(s, fr); skip--; (*skipped)++; continue; }
        return 0;
    }
}

/* copy one plane out of MMZ, dropping the stride */
static int copy_plane(const grab_ops_t *o, uint32_t phy, uint32_t stride, uint32_t rowlen, uint32_t rows, unsigned char *dst, char *err, size_t n)
{
    uint32_t len = stride * rows;
    unsigned char *p = o->mmap(phy, len);
    if (!p) { snprintf(err, n, "HI_MPI_SYS_Mmap(%#x, %u) failed", phy, len); return GRAB_E_MPI; }
    for (uint32_t y = 0; y < rows; y++) memcpy(dst + (size_t)y * rowlen, p + (size_t)y * stride, rowlen);
    o->munmap(p, len);
    return 0;
}

static int deadline_of(const grab_opts_t *opt) { return opt->timeout_ms > 0 ? opt->timeout_ms : 15000; }

int grab_raw(const grab_ops_t *o, const grab_opts_t *opt, grab_img_t *img, char *err, size_t n)
{
    memset(img, 0, sizeof *img);
    img->kind = GRAB_RAW;
    err[0] = 0;
    char msg[256];
    int r = grab_restore_stale(o, opt->state_path, msg, sizeof msg);
    if (r) { snprintf(err, n, "%s", msg); return r; }
    if (msg[0]) LOGI("%s", msg);

    grab_dump_attr_t orig, want;
    uint32_t odepth = 0;
    int chn = raw_chn(opt);
    if (chn < GRAB_VI_RAW_CHN_MIN || chn > GRAB_VI_RAW_CHN_MAX) { snprintf(err, n, "raw channel %d outside %d..%d", chn, GRAB_VI_RAW_CHN_MIN, GRAB_VI_RAW_CHN_MAX); return GRAB_E_FORMAT; }
    if ((r = o->vi_get_dump_attr(GRAB_VI_DEV, &orig))) { snprintf(err, n, "HI_MPI_VI_GetDevDumpAttr: %#x", (unsigned)r); return GRAB_E_MPI; }
    if ((r = o->vi_get_depth(chn, &odepth))) { snprintf(err, n, "HI_MPI_VI_GetFrameDepth(%d): %#x", chn, (unsigned)r); return GRAB_E_MPI; }
    LOGI("VI dev %d dump attr: type %u pixfmt %u crop %u sel %u; raw channel %d depth %u", GRAB_VI_DEV,
         orig.dump_type, orig.pixfmt, orig.crop_en, orig.dump_sel, chn, odepth);
    if (grab_state_write(opt->state_path, &orig, chn, odepth, (long)getpid())) {
        snprintf(err, n, "cannot create state file %s: %s (nothing changed)", opt->state_path, strerror(errno));
        return errno == EEXIST ? GRAB_E_BUSY : GRAB_E_MPI;
    }

    int rc = 0, enabled = 0, held = 0;
    grab_frame_t fr;
    unsigned char *packed = NULL;
    want = orig;
    want.dump_type = GRAB_DUMP_TYPE_RAW;
    want.pixfmt = GRAB_PIXFMT_BAYER_12;
    want.crop_en = 0;
    want.dump_sel = GRAB_DUMP_SEL_PORT;
    uint64_t t0 = 0;
    if ((r = o->vi_set_dump_attr(GRAB_VI_DEV, &want))) { snprintf(err, n, "HI_MPI_VI_SetDevDumpAttr: %#x", (unsigned)r); rc = GRAB_E_MPI; goto out; }
    if ((r = o->cur_pts(&t0))) { snprintf(err, n, "HI_MPI_SYS_GetCurPts: %#x", (unsigned)r); rc = GRAB_E_MPI; goto out; }
    enabled = 1;
    if ((r = o->vi_enable_dump(GRAB_VI_DEV))) { snprintf(err, n, "HI_MPI_VI_EnableBayerDump: %#x", (unsigned)r); rc = GRAB_E_MPI; goto out; }
    /* 1.0.1: the raw channel depth is set AFTER EnableBayerDump (order of the SDK's vi_bayerdump;
     * 1.0.0 set it before and got no frame on the device - enabling may reset the raw channel) */
    if ((r = o->vi_set_depth(chn, 1))) { snprintf(err, n, "HI_MPI_VI_SetFrameDepth(%d, 1): %#x", chn, (unsigned)r); rc = GRAB_E_MPI; goto out; }
    {
        grab_dump_attr_t now_a;
        int ra = o->vi_get_dump_attr(GRAB_VI_DEV, &now_a);
        if (!ra) LOGI("dump on: attr type %u pixfmt %u crop %u sel %u; reading channel %d", now_a.dump_type, now_a.pixfmt,
                      now_a.crop_en, now_a.dump_sel, chn);
        else LOGW("read back after EnableBayerDump: GetDevDumpAttr %#x", (unsigned)ra);
        /* the depth of every raw channel 18..22 (read only), for diagnosis */
        char dl[160];
        size_t l = 0;
        dl[0] = 0;
        for (int c = GRAB_VI_RAW_CHN_MIN; c <= GRAB_VI_RAW_CHN_MAX && l < sizeof dl; c++) {
            uint32_t d = 0;
            int rr = o->vi_get_depth(c, &d);
            l += (size_t)(rr ? snprintf(dl + l, sizeof dl - l, " %d:err %#x", c, (unsigned)rr) : snprintf(dl + l, sizeof dl - l, " %d:%u", c, d));
        }
        LOGI("raw channel depths:%s", dl);
    }

    src_t s = { o, opt, vi_get, vi_rel };
    if ((rc = next_frame(&s, &fr, t0, now_ms() + deadline_of(opt), &img->skipped, err, n))) {
        if (rc == GRAB_E_TIMEOUT && o->diag) o->diag("raw: no frame while the dump is on");   /* before restoring */
        goto out;
    }
    held = 1;
    const grab_frame_lead_t *f = &fr.f;
    img->width = f->width; img->height = f->height; img->stride0 = f->stride[0]; img->pixfmt = f->pixfmt;
    img->pts = f->pts; img->t0 = t0;
    packed = malloc((size_t)f->stride[0] * f->height);
    img->len = (size_t)f->width * f->height * 2;
    img->data = malloc(img->len);
    if (!packed || !img->data) { snprintf(err, n, "out of memory"); rc = GRAB_E_NOMEM; goto out; }
    long long tc = now_ms();
    if ((rc = copy_plane(o, f->phy[0], f->stride[0], f->stride[0], f->height, packed, err, n))) goto out;
    img->copy_ms = (long)(now_ms() - tc);
    release(&s, &fr);   /* give the VB block back before the (slower) unpacking */
    held = 0;
    grab_unpack12(packed, img->stride0, img->width, img->height, (uint16_t *)img->data);

out:
    if (held) { src_t s2 = { o, opt, vi_get, vi_rel }; release(&s2, &fr); }
    free(packed);
    if (rc) grab_img_free(img);
    char rmsg[256];
    if (vi_restore(o, &orig, chn, odepth, enabled, rmsg, sizeof rmsg)) {
        /* keep the state file: the next run or `aegrab --restore` retries */
        if (rc) { size_t l = strlen(err); snprintf(err + l, n - l, "; %s", rmsg); }
        else snprintf(err, n, "%s", rmsg);   /* the image (if any) is still returned */
        return GRAB_E_RESTORE;
    }
    unlink(opt->state_path);
    return rc;
}

int grab_yuv(const grab_ops_t *o, const grab_opts_t *opt, grab_img_t *img, char *err, size_t n)
{
    memset(img, 0, sizeof *img);
    img->kind = GRAB_YUV;
    err[0] = 0;
    uint32_t depth = 0;
    int r = o->vpss_get_depth(opt->vpss_grp, opt->vpss_chn, &depth);
    if (r) { snprintf(err, n, "HI_MPI_VPSS_GetDepth(%d, %d): %#x", opt->vpss_grp, opt->vpss_chn, (unsigned)r); return GRAB_E_MPI; }
    if (depth == 0) {
        snprintf(err, n, "VPSS group %d channel %d has depth 0 (no user queue); aegrab does not change robcat's channels - "
                 "use a channel with Depth > 0 in /proc/umap/vpss", opt->vpss_grp, opt->vpss_chn);
        return GRAB_E_FORMAT;
    }
    uint64_t t0 = 0;
    if ((r = o->cur_pts(&t0))) { snprintf(err, n, "HI_MPI_SYS_GetCurPts: %#x", (unsigned)r); return GRAB_E_MPI; }
    grab_frame_t fr;
    src_t s = { o, opt, vp_get, vp_rel };
    int rc = 0, got = 0;
    if (opt->max_age_ms > 0 && opt->skip <= 0 && (rc = latest_frame(&s, &fr, t0, &img->skipped, &got, err, n))) return rc;
    if (!got) {
        int sk = 0;
        rc = next_frame(&s, &fr, t0, now_ms() + deadline_of(opt), &sk, err, n);
        img->skipped += sk;
        if (rc) return rc;
    }
    img->queued = got && fr.f.pts < t0;
    const grab_frame_lead_t *f = &fr.f;
    img->width = f->width; img->height = f->height; img->stride0 = f->stride[0]; img->stride1 = f->stride[1];
    img->pixfmt = f->pixfmt; img->pts = f->pts; img->t0 = t0;
    size_t ylen = (size_t)f->width * f->height;
    img->len = ylen * 3 / 2;
    img->data = malloc(img->len);
    long long tc = now_ms();
    if (!img->data) { snprintf(err, n, "out of memory"); rc = GRAB_E_NOMEM; }
    else if (!(rc = copy_plane(o, f->phy[0], f->stride[0], f->width, f->height, img->data, err, n)))
        rc = copy_plane(o, f->phy[1], f->stride[1], f->width, f->height / 2, img->data + ylen, err, n);
    img->copy_ms = (long)(now_ms() - tc);
    release(&s, &fr);
    LOGD("yuv: %ux%u pts %llu%s, %d discarded, copy %ld ms", f->width, f->height, (unsigned long long)f->pts,
         got ? " (already queued)" : "", img->skipped, img->copy_ms);
    if (rc) grab_img_free(img);
    return rc;
}
