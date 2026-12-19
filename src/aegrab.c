/* aegrab.c - grab ONE frame (raw Bayer or YUV) from robcat's running pipeline and write it to a file.
 *
 *   aegrab raw -o /mnt/usb/f.raw     1920x1080 uint16 LE, 12 bit values, RGGB, before the ISP
 *   aegrab yuv -o /mnt/usb/f.nv21    1920x1080 NV21, as the video (VPSS group 0 channel 3)
 *   aegrab dng -o /mnt/usb/f.dng     the raw frame as a DNG (black/white level, colour, ISO, exposure; --compress = lossless JPEG)
 *   aegrab dng --from f.raw -o f.dng convert a raw file of `aegrab raw` (no device access)
 *   aegrab jpeg -o /mnt/usb/f.jpg    the yuv frame as a JPEG (libjpeg-turbo; --quality, --scale 2, --range limited)
 *   aegrab jpeg --from f.nv21 -o f.jpg  convert an NV21 file of `aegrab yuv` (no device access)
 *   aegrab --restore                 undo the VI dump state left by a killed raw grab
 *   aegrab serve -p 8898             HTTP API: GET /api/raw, /api/yuv, /api/dng or /api/jpeg grabs a frame and returns it
 *
 * Separate from aetuner on purpose: it never touches the exposure, and a slow USB disk or a
 * failure here cannot stall or kill the exposure daemon.  See GRAB.md. */
#include "grab.h"
#include "grab_srv.h"
#include "grab_dng.h"
#include "grab_jpeg.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <signal.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>

typedef int            HI_S32;
typedef unsigned int   HI_U32;
typedef unsigned long long HI_U64;

/* the device's libmpi (V1.0.4.0); struct pointers are passed as void * (layouts: grab.h) */
extern HI_S32 HI_MPI_VI_GetDevDumpAttr(HI_S32 ViDev, void *pstDumpAttr);
extern HI_S32 HI_MPI_VI_SetDevDumpAttr(HI_S32 ViDev, const void *pstDumpAttr);
extern HI_S32 HI_MPI_VI_GetFrameDepth(HI_S32 ViChn, HI_U32 *pu32Depth);
extern HI_S32 HI_MPI_VI_SetFrameDepth(HI_S32 ViChn, HI_U32 u32Depth);
extern HI_S32 HI_MPI_VI_EnableBayerDump(HI_S32 ViDev);
extern HI_S32 HI_MPI_VI_DisableBayerDump(HI_S32 ViDev);
extern HI_S32 HI_MPI_VI_GetFrame(HI_S32 ViChn, void *pstFrameInfo, HI_S32 s32MilliSec);
extern HI_S32 HI_MPI_VI_ReleaseFrame(HI_S32 ViChn, void *pstFrameInfo);
extern HI_S32 HI_MPI_VPSS_GetDepth(HI_S32 VpssGrp, HI_S32 VpssChn, HI_U32 *pu32Depth);
extern HI_S32 HI_MPI_VPSS_GetChnFrame(HI_S32 VpssGrp, HI_S32 VpssChn, void *pstVideoFrame, HI_S32 s32MilliSec);
extern HI_S32 HI_MPI_VPSS_ReleaseChnFrame(HI_S32 VpssGrp, HI_S32 VpssChn, void *pstVideoFrame);
extern HI_S32 HI_MPI_SYS_GetCurPts(HI_U64 *pu64CurPts);
extern void  *HI_MPI_SYS_Mmap(HI_U32 u32PhyAddr, HI_U32 u32Size);
extern HI_S32 HI_MPI_SYS_Munmap(void *pVirAddr, HI_U32 u32Size);

static int m_get_dump(int dev, grab_dump_attr_t *a)        { return HI_MPI_VI_GetDevDumpAttr(dev, a); }
static int m_set_dump(int dev, const grab_dump_attr_t *a)  { return HI_MPI_VI_SetDevDumpAttr(dev, a); }
static int m_vi_get_depth(int chn, uint32_t *d)            { return HI_MPI_VI_GetFrameDepth(chn, d); }
static int m_vi_set_depth(int chn, uint32_t d)             { return HI_MPI_VI_SetFrameDepth(chn, d); }
static int m_en(int dev)                                   { return HI_MPI_VI_EnableBayerDump(dev); }
static int m_dis(int dev)                                  { return HI_MPI_VI_DisableBayerDump(dev); }
static int m_vi_get(int chn, void *f, int ms)              { return HI_MPI_VI_GetFrame(chn, f, ms); }
static int m_vi_rel(int chn, const void *f)                { return HI_MPI_VI_ReleaseFrame(chn, (void *)f); }
static int m_vp_depth(int g, int c, uint32_t *d)           { return HI_MPI_VPSS_GetDepth(g, c, d); }
static int m_vp_get(int g, int c, void *f, int ms)         { return HI_MPI_VPSS_GetChnFrame(g, c, f, ms); }
static int m_vp_rel(int g, int c, const void *f)           { return HI_MPI_VPSS_ReleaseChnFrame(g, c, (void *)f); }
static int m_pts(uint64_t *p)                              { HI_U64 v = 0; int r = HI_MPI_SYS_GetCurPts(&v); *p = v; return r; }
static void *m_mmap(uint32_t phy, uint32_t len)            { return HI_MPI_SYS_Mmap(phy, len); }
static void m_munmap(void *p, uint32_t len)                { HI_MPI_SYS_Munmap(p, len); }

static volatile sig_atomic_t g_stop;
static void on_sig(int s) { (void)s; g_stop = 1; }
static int m_stop(void) { return g_stop != 0; }

/* raw timeout: show what the VI driver and the VB pools say while the dump is still on */
static void m_diag(const char *why)
{
    static const char *const files[] = { "/proc/umap/vi", "/proc/umap/vb" };
    fprintf(stderr, "aegrab: --- diagnostics (%s) ---\n", why);
    for (unsigned i = 0; i < sizeof files / sizeof files[0]; i++) {
        FILE *f = fopen(files[i], "r");
        char line[512];
        fprintf(stderr, "aegrab: === %s\n", files[i]);
        if (!f) { fprintf(stderr, "aegrab: (cannot open: %s)\n", strerror(errno)); continue; }
        while (fgets(line, sizeof line, f)) fputs(line, stderr);
        fclose(f);
    }
    fprintf(stderr, "aegrab: --- end of diagnostics ---\n");
}

static const grab_ops_t mpi_ops = {
    m_get_dump, m_set_dump, m_vi_get_depth, m_vi_set_depth, m_en, m_dis, m_vi_get, m_vi_rel,
    m_vp_depth, m_vp_get, m_vp_rel, m_pts, m_mmap, m_munmap, m_stop, m_diag
};

#define STATE_DEFAULT "/mnt/ram/aegrab.state"

static int usage(int rc)
{
    printf("aegrab %s - grab one frame of the running video pipeline\n"
           "usage: aegrab raw|yuv|dng|jpeg -o FILE [options]\n"
           "       aegrab dng --from RAWFILE -o FILE [--size WxH] [dng options]\n"
           "       aegrab jpeg --from NV21FILE -o FILE [--size WxH] [jpeg options]\n"
           "       aegrab --restore [--state FILE]\n"
           "       aegrab serve [-p PORT] [--bind ADDR] [--token T] [--log FILE] [options]\n"
           "  raw            VI Bayer dump (before the ISP): width x height uint16 little endian, 12 bit values\n"
           "  yuv            VPSS channel frame (after the ISP): NV21 (Y plane, then V/U interleaved), no padding\n"
           "  dng            the raw frame wrapped as a DNG file (CFA, black/white level, ISP white balance + colour matrix)\n"
           "  jpeg           the yuv frame as a JPEG file (baseline 4:2:0, libjpeg-turbo)\n"
           "  -o FILE        output (written as FILE.tmp, then renamed)\n"
           "  --skip N       discard N more new frames first (default: raw 1, yuv 0)\n"
           "  --timeout-ms MS  give up after MS (default 15000; slow shutter = up to 2 s per frame)\n"
           "  --vpss G:C     VPSS group:channel for yuv / jpeg (default 0:3, must already have Depth > 0)\n"
           "  --max-age-ms MS  yuv / jpeg: use the newest frame already queued if at most MS older than the request\n"
           "                 (no wait; for polling); default 0 = wait for a frame newer than the request\n"
           "  --raw-chn N    VI channel the raw dump is read from, 18..22 (default 19)\n"
           "  --state FILE   raw: record of the original VI dump state (default " STATE_DEFAULT ")\n"
           "  --restore      only undo a VI dump state left by a killed raw grab\n"
           "  -v             verbose\n"
           "dng options:\n"
           "  --compress     lossless JPEG compression (DNG compression 7, 256x256 tiles; bit exact)\n"
           "  --black N      black level written to the file (default %d)\n"
           "  --isp FILE     ISP state for white balance / colour / ISO / exposure (default /proc/umap/isp; none = built-in)\n"
           "  --from FILE    convert a raw file of `aegrab raw` instead of grabbing (no device needed; --isp default none)\n"
           "  --size WxH     size of the --from file (default 1920x1080)\n"
           "jpeg options:\n"
           "  --quality Q    1..100 (default %d)\n"
           "  --scale 1|2    2 = half width and height (2x2 average), default 1\n"
           "  --range full|limited  limited = the frame is video range (Y 16..235): expand to 0..255; default full (as is)\n"
           "  --from FILE    convert an NV21 file of `aegrab yuv` instead of grabbing (no device needed)\n"
           "serve: HTTP API, one grab per request (no web page); --skip/--timeout-ms/--vpss/--raw-chn/--state are the defaults\n"
           "  GET|POST /api/raw?skip=&timeout_ms=&raw_chn=   GET|POST /api/yuv?skip=&timeout_ms=&vpss=G:C\n"
           "  GET|POST /api/dng?skip=&timeout_ms=&raw_chn=&compress=0|1&black=N   (--compress/--black/--isp are the defaults)\n"
           "  GET|POST /api/jpeg?skip=&timeout_ms=&vpss=&max_age_ms=&quality=&scale=1|2&range=full|limited  (image/jpeg)\n"
           "  GET /api/status   POST /api/restore   (frame bytes in the body, size/pts in X-Frame-* headers)\n"
           "  -p, --port N   TCP port (default %d)      --bind ADDR  listen address (default 0.0.0.0)\n"
           "  --token T      require X-Token: T or token=T     --log FILE  log file (256 KB, rotated to FILE.1)\n"
           "exit: 0 ok, 1 failed (nothing left changed), 2 usage / device not usable, 3 VI dump state not restored\n",
           GRAB_VERSION, DNG_BLACK_DEFAULT, JPEG_QUALITY_DEFAULT, GRAB_SRV_PORT);
    return rc;
}

static int parse_int_arg(const char *s, long lo, long hi, long *out)
{
    return parse_long(s, out) == 0 && *out >= lo && *out <= hi ? 0 : -1;
}

/* whole file into memory (the --from raw file: 4 MB) */
static unsigned char *slurp(const char *path, size_t *len)
{
    int fd = open(path, O_RDONLY);
    struct stat st;
    if (fd < 0) return NULL;
    if (fstat(fd, &st) || st.st_size <= 0 || st.st_size > 256L * 1024 * 1024) { close(fd); errno = EINVAL; return NULL; }
    unsigned char *p = malloc((size_t)st.st_size);
    size_t off = 0;
    while (p && off < (size_t)st.st_size) {
        ssize_t r = read(fd, p + off, (size_t)st.st_size - off);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { free(p); p = NULL; break; }
        off += (size_t)r;
    }
    close(fd);
    *len = off;
    return p;
}

/* `aegrab dng --from f.raw -o f.dng`: no device access */
static int convert_raw(const char *from, const char *out, uint32_t w, uint32_t h, const grab_dng_opts_t *d)
{
    size_t len = 0;
    grab_img_t img;
    memset(&img, 0, sizeof img);
    img.data = slurp(from, &len);
    if (!img.data) { fprintf(stderr, "aegrab: cannot read %s: %s\n", from, strerror(errno)); return 1; }
    if (len != (size_t)w * h * 2) {
        fprintf(stderr, "aegrab: %s has %lu bytes, %ux%u uint16 needs %lu (use --size WxH)\n", from, (unsigned long)len, w, h,
                (unsigned long)w * h * 2);
        free(img.data);
        return 1;
    }
    img.kind = GRAB_RAW;
    img.width = w;
    img.height = h;
    img.len = len;
    unsigned char *dng = NULL;
    size_t dl = 0;
    char meta[256], err[256];
    int r = grab_dng_encode(&img, d, &dng, &dl, meta, sizeof meta, err, sizeof err);
    grab_img_free(&img);
    if (r) { fprintf(stderr, "aegrab: %s\n", err); return 1; }
    int rc = 0;
    if (write_file_atomic(out, (const char *)dng, dl)) { fprintf(stderr, "aegrab: cannot write %s: %s\n", out, strerror(errno)); rc = 1; }
    else printf("OK dng %ux%u %s bytes=%lu file=%s\n", w, h, meta, (unsigned long)dl, out);
    free(dng);
    return rc;
}

/* `aegrab jpeg --from f.nv21 -o f.jpg`: no device access */
static int convert_nv21(const char *from, const char *out, uint32_t w, uint32_t h, const grab_jpeg_opts_t *j)
{
    size_t len = 0;
    grab_img_t img;
    memset(&img, 0, sizeof img);
    img.data = slurp(from, &len);
    if (!img.data) { fprintf(stderr, "aegrab: cannot read %s: %s\n", from, strerror(errno)); return 1; }
    if (len != (size_t)w * h * 3 / 2) {
        fprintf(stderr, "aegrab: %s has %lu bytes, %ux%u NV21 needs %lu (use --size WxH)\n", from, (unsigned long)len, w, h,
                (unsigned long)w * h * 3 / 2);
        free(img.data);
        return 1;
    }
    img.kind = GRAB_YUV;
    img.width = w;
    img.height = h;
    img.len = len;
    unsigned char *jpg = NULL;
    size_t jl = 0;
    uint32_t ow = 0, oh = 0;
    char meta[256], err[256];
    long long t = now_ms();
    int r = grab_jpeg_encode(&img, j, &jpg, &jl, &ow, &oh, meta, sizeof meta, err, sizeof err);
    long long enc = now_ms() - t;
    grab_img_free(&img);
    if (r) { fprintf(stderr, "aegrab: %s\n", err); return 1; }
    int rc = 0;
    if (write_file_atomic(out, (const char *)jpg, jl)) { fprintf(stderr, "aegrab: cannot write %s: %s\n", out, strerror(errno)); rc = 1; }
    else printf("OK jpeg %ux%u %s enc_ms=%lld bytes=%lu file=%s\n", ow, oh, meta, enc, (unsigned long)jl, out);
    free(jpg);
    return rc;
}

/* `aegrab serve`: stays in the foreground; SIGINT / SIGTERM end it (a raw grab in progress is restored first) */
static int run_server(const grab_opts_t *def, const grab_dng_opts_t *dng, const grab_jpeg_opts_t *jpeg, const char *bind_addr,
                      int port, const char *token)
{
    char msg[256];
    int r = grab_restore_stale(&mpi_ops, def->state_path, msg, sizeof msg);
    if (msg[0]) logm(r ? L_WARN : L_INFO, "startup: %s", msg);
    int lfd = grab_srv_listen(bind_addr, port);
    if (lfd < 0) { fprintf(stderr, "aegrab: cannot listen on %s:%d: %s\n", bind_addr, port, strerror(errno)); return 2; }
    grab_srv_t s;
    grab_srv_init(&s, &mpi_ops, def, token);
    s.dng = *dng;
    s.jpeg = *jpeg;
    LOGI("serve %s: listening on %s:%d%s (raw channel %d, vpss %d:%d, state %s)", GRAB_VERSION, bind_addr, port,
         token ? ", token required" : "", def->raw_chn, def->vpss_grp, def->vpss_chn, def->state_path);
    grab_srv_run(&s, lfd);
    close(lfd);
    LOGI("serve: stopped after %ld requests (%ld frames, %ld failed)", s.requests, s.grabs_ok, s.grabs_failed);
    return 0;
}

int main(int argc, char **argv)
{
    grab_opts_t opt = { GRAB_RAW, -1, 15000, 0, 3, STATE_DEFAULT, GRAB_VI_RAW_CHN };
    grab_dng_opts_t dopt = { DNG_COMP_NONE, -1, NULL };
    grab_jpeg_opts_t jopt = { JPEG_QUALITY_DEFAULT, 1, JPEG_RANGE_FULL };
    const char *out = NULL, *bind_addr = "0.0.0.0", *token = NULL, *logf = NULL, *from = NULL;
    int kind = -1, restore_only = 0, verbose = 0, serve = 0, port = GRAB_SRV_PORT, dng = 0, isp_set = 0, jpg = 0, jpg_set = 0;
    uint32_t fw = 1920, fh = 1080;
    long v;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "raw")) kind = GRAB_RAW;
        else if (!strcmp(a, "yuv")) kind = GRAB_YUV;
        else if (!strcmp(a, "dng")) { kind = GRAB_RAW; dng = 1; }
        else if (!strcmp(a, "jpeg")) { kind = GRAB_YUV; jpg = 1; }
        else if (!strcmp(a, "--quality") && i + 1 < argc && !parse_int_arg(argv[++i], 1, 100, &v)) { jopt.quality = (int)v; jpg_set = 1; }
        else if (!strcmp(a, "--scale") && i + 1 < argc && !parse_int_arg(argv[++i], 1, 2, &v)) { jopt.scale = (int)v; jpg_set = 1; }
        else if (!strcmp(a, "--range") && i + 1 < argc && grab_jpeg_range_of(argv[i + 1]) >= 0) { jopt.range = grab_jpeg_range_of(argv[++i]); jpg_set = 1; }
        else if (!strcmp(a, "--max-age-ms") && i + 1 < argc && !parse_int_arg(argv[++i], 0, 600000, &v)) opt.max_age_ms = (int)v;
        else if (!strcmp(a, "--compress")) dopt.compression = DNG_COMP_LJ92;
        else if (!strcmp(a, "--black") && i + 1 < argc && !parse_int_arg(argv[++i], 0, DNG_WHITE_12BIT - 1, &v)) dopt.black = (int)v;
        else if (!strcmp(a, "--isp") && i + 1 < argc) { i++; dopt.isp_path = !strcmp(argv[i], "none") ? "" : argv[i]; isp_set = 1; }
        else if (!strcmp(a, "--from") && i + 1 < argc) from = argv[++i];
        else if (!strcmp(a, "--size") && i + 1 < argc) {
            unsigned ww, hh;
            char extra;
            if (sscanf(argv[++i], "%ux%u%c", &ww, &hh, &extra) != 2 || ww < 16 || hh < 16 || ww > 8192 || hh > 8192 || (ww & 1) || (hh & 1))
                return usage(2);
            fw = ww; fh = hh;
        }
        else if (!strcmp(a, "-o") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(a, "--skip") && i + 1 < argc && !parse_int_arg(argv[++i], 0, 100, &v)) opt.skip = (int)v;
        else if (!strcmp(a, "--timeout-ms") && i + 1 < argc && !parse_int_arg(argv[++i], 100, 600000, &v)) opt.timeout_ms = (int)v;
        else if (!strcmp(a, "--vpss") && i + 1 < argc) {
            int g, c;
            char extra;
            if (sscanf(argv[++i], "%d:%d%c", &g, &c, &extra) != 2 || g < 0 || g > 127 || c < 0 || c > 11) return usage(2);
            opt.vpss_grp = g; opt.vpss_chn = c;
        }
        else if (!strcmp(a, "--state") && i + 1 < argc) opt.state_path = argv[++i];
        else if (!strcmp(a, "--raw-chn") && i + 1 < argc && !parse_int_arg(argv[++i], GRAB_VI_RAW_CHN_MIN, GRAB_VI_RAW_CHN_MAX, &v)) opt.raw_chn = (int)v;
        else if (!strcmp(a, "--restore")) restore_only = 1;
        else if (!strcmp(a, "serve")) serve = 1;
        else if ((!strcmp(a, "-p") || !strcmp(a, "--port")) && i + 1 < argc && !parse_int_arg(argv[++i], 1, 65535, &v)) port = (int)v;
        else if (!strcmp(a, "--bind") && i + 1 < argc) bind_addr = argv[++i];
        else if (!strcmp(a, "--token") && i + 1 < argc && strlen(argv[i + 1]) < 96) token = argv[++i];
        else if (!strcmp(a, "--log") && i + 1 < argc) logf = argv[++i];
        else if (!strcmp(a, "-v")) verbose = 1;
        else if (!strcmp(a, "--version")) { printf("aegrab %s\n", GRAB_VERSION); return 0; }
        else if (!strcmp(a, "-h") || !strcmp(a, "--help")) return usage(0);
        else { fprintf(stderr, "aegrab: bad argument '%s'\n", a); return usage(2); }
    }
    if (serve ? restore_only || kind >= 0 || out || from : !restore_only && (kind < 0 || !out)) return usage(2);
    if (from && (!(dng || jpg) || restore_only)) { fprintf(stderr, "aegrab: --from only with dng or jpeg\n"); return 2; }
    if (!jpg && !serve && jpg_set) { fprintf(stderr, "aegrab: --quality / --scale / --range only with jpeg or serve\n"); return 2; }
    if (opt.max_age_ms && !serve && kind != GRAB_YUV) { fprintf(stderr, "aegrab: --max-age-ms only with yuv, jpeg or serve\n"); return 2; }
    if (!dng && !serve && (dopt.compression || dopt.black >= 0 || isp_set)) {
        fprintf(stderr, "aegrab: --compress / --black / --isp only with dng or serve\n");
        return 2;
    }
    if (out && strlen(out) > 250) { fprintf(stderr, "aegrab: output path too long\n"); return 2; }
    if (from) {
        log_init(NULL, verbose, 0);
        if (jpg) return convert_nv21(from, out, fw, fh, &jopt);
        if (!isp_set) dopt.isp_path = "";   /* the ISP state of now says nothing about an old file */
        return convert_raw(from, out, fw, fh, &dopt);
    }
    log_init(serve ? logf : NULL, verbose, 0);

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_sig;          /* no SA_RESTART: a blocking Get returns, the loop sees g_stop */
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    const char *need[4] = { kind == GRAB_YUV ? "/dev/vpss" : "/dev/vi", "/dev/mem", "/dev/sys", "/dev/vpss" };
    for (int i = 0; i < (serve ? 4 : 3); i++) {
        if (access(need[i], R_OK | W_OK) != 0) { fprintf(stderr, "aegrab: %s not accessible: %s\n", need[i], strerror(errno)); return 2; }
    }

    char err[512], msg[256];
    if (restore_only) {
        int r = grab_restore_stale(&mpi_ops, opt.state_path, msg, sizeof msg);
        printf("%s: %s\n", r ? "RESTORE FAILED" : "RESTORE OK", msg[0] ? msg : "nothing to restore");
        return r == GRAB_E_RESTORE ? 3 : r ? 1 : 0;
    }

    if (serve) return run_server(&opt, &dopt, &jopt, bind_addr, port, token);

    opt.kind = kind;
    if (opt.skip < 0) opt.skip = kind == GRAB_RAW ? 1 : 0;
    grab_img_t img;
    long long t = now_ms();
    int r = kind == GRAB_RAW ? grab_raw(&mpi_ops, &opt, &img, err, sizeof err) : grab_yuv(&mpi_ops, &opt, &img, err, sizeof err);
    long long tg = now_ms() - t, enc_ms = 0;
    int rc = 0;
    char meta[256] = "";
    if (img.data && jpg) {
        /* the frame is replaced by its JPEG */
        unsigned char *d = NULL;
        size_t dl = 0;
        char jerr[256];
        long long te = now_ms();
        if (grab_jpeg_encode(&img, &jopt, &d, &dl, &img.width, &img.height, meta, sizeof meta, jerr, sizeof jerr)) {
            fprintf(stderr, "aegrab: %s\n", jerr);
            grab_img_free(&img);
            rc = 1;
        } else {
            enc_ms = now_ms() - te;
            free(img.data);
            img.data = d;
            img.len = dl;
        }
    }
    if (img.data && dng) {
        /* the frame is replaced by its DNG; the ISP state is read right after the grab */
        unsigned char *d = NULL;
        size_t dl = 0;
        char derr[256];
        if (grab_dng_encode(&img, &dopt, &d, &dl, meta, sizeof meta, derr, sizeof derr)) {
            fprintf(stderr, "aegrab: %s\n", derr);
            grab_img_free(&img);
            rc = 1;
        } else {
            free(img.data);
            img.data = d;
            img.len = dl;
        }
    }
    if (img.data) {
        if (write_file_atomic(out, (const char *)img.data, img.len) != 0) {
            fprintf(stderr, "aegrab: cannot write %s: %s\n", out, strerror(errno));
            rc = 1;
        } else if (jpg) {
            printf("OK jpeg %ux%u %s pts=%llu wait_ms=%lld copy_ms=%ld enc_ms=%lld skipped=%d%s bytes=%lu file=%s\n", img.width, img.height,
                   meta, (unsigned long long)img.pts, tg, img.copy_ms, enc_ms, img.skipped, img.queued ? " queued=1" : "",
                   (unsigned long)img.len, out);
        } else {
            printf("OK %s %ux%u %s pts=%llu wait_ms=%lld skipped=%d bytes=%lu file=%s\n", dng ? "dng" : grab_kind_name(kind),
                   img.width, img.height, dng ? meta : kind == GRAB_RAW ? "uint16le-12bit" : "nv21", (unsigned long long)img.pts, tg,
                   img.skipped, (unsigned long)img.len, out);
        }
        grab_img_free(&img);
    }
    if (r) {
        fprintf(stderr, "aegrab: %s %s\n", r == GRAB_E_RESTORE ? "WARNING:" : "failed:", err);
        if (r == GRAB_E_RESTORE) fprintf(stderr, "aegrab: run `aegrab --restore` (state in %s)\n", opt.state_path);
        return r == GRAB_E_RESTORE ? 3 : 1;
    }
    return rc;
}
