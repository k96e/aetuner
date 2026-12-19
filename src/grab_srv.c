/* grab_srv.c - `aegrab serve`: HTTP API that grabs one frame per request (see grab_srv.h, GRAB.md section 8).
 *
 * Deliberately simple: one connection at a time, blocking I/O with deadlines.  A grab takes
 * up to a few seconds and the MPI frame queues are not meant to be read by two grabs at once,
 * so serialising the requests is what we want anyway; other clients wait in the listen backlog. */
#include "grab_srv.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define MAXP 16

typedef struct {
    char method[8];
    char path[128];
    char token[96];
    int  np;
    char *k[MAXP], *v[MAXP];
    char peer[48];
} req_t;

void grab_srv_init(grab_srv_t *s, const grab_ops_t *ops, const grab_opts_t *def, const char *token)
{
    memset(s, 0, sizeof *s);
    s->ops = ops;
    s->def = *def;
    s->token = token && *token ? token : NULL;
    s->start_ms = now_ms();
    s->last_kind = -1;
    s->dng.compression = DNG_COMP_NONE;
    s->dng.black = -1;
    s->dng.isp_path = NULL;
    s->jpeg.quality = JPEG_QUALITY_DEFAULT;
    s->jpeg.scale = 1;
    s->jpeg.range = JPEG_RANGE_FULL;
}

int grab_srv_listen(const char *bind_addr, int port)
{
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((unsigned short)port);
    if (!bind_addr || !*bind_addr) sa.sin_addr.s_addr = htonl(INADDR_ANY);
    else if (inet_pton(AF_INET, bind_addr, &sa.sin_addr) != 1) { errno = EINVAL; return -1; }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (bind(fd, (struct sockaddr *)&sa, sizeof sa) < 0 || listen(fd, 8) < 0) { int e = errno; close(fd); errno = e; return -1; }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    return fd;
}

int grab_srv_status_of(int rc)
{
    switch (rc) {
    case 0:              return 200;
    case GRAB_E_TIMEOUT: return 504;
    case GRAB_E_BUSY:    return 409;
    case GRAB_E_STOP:
    case GRAB_E_NOMEM:   return 503;
    default:             return 500;   /* GRAB_E_MPI, GRAB_E_FORMAT, GRAB_E_RESTORE */
    }
}

static const char *rc_name(int rc)
{
    switch (rc) {
    case 0: return "ok"; case GRAB_E_MPI: return "mpi"; case GRAB_E_TIMEOUT: return "timeout";
    case GRAB_E_FORMAT: return "format"; case GRAB_E_STOP: return "stopped"; case GRAB_E_BUSY: return "busy";
    case GRAB_E_RESTORE: return "restore_failed"; case GRAB_E_NOMEM: return "nomem"; default: return "error";
    }
}

static const char *reason(int st)
{
    switch (st) {
    case 200: return "OK"; case 204: return "No Content"; case 400: return "Bad Request"; case 401: return "Unauthorized";
    case 404: return "Not Found"; case 405: return "Method Not Allowed"; case 409: return "Conflict";
    case 413: return "Payload Too Large"; case 500: return "Internal Server Error"; case 503: return "Service Unavailable";
    case 504: return "Gateway Timeout"; default: return "Error";
    }
}

static int stop_req(const grab_srv_t *s) { return s->ops->stop_requested && s->ops->stop_requested(); }

/* ---------------- I/O ---------------- */

static void set_timeo(int fd, int opt, long long ms)
{
    if (ms < 1) ms = 1;
    struct timeval tv = { (time_t)(ms / 1000), (suseconds_t)(ms % 1000) * 1000 };
    setsockopt(fd, SOL_SOCKET, opt, &tv, sizeof tv);
}

/* 0 = sent completely */
static int send_all(int fd, const void *p, size_t n, long long deadline)
{
    const char *c = p;
    while (n) {
        long long left = deadline - now_ms();
        if (left <= 0) return -1;
        set_timeo(fd, SO_SNDTIMEO, left < 10000 ? left : 10000);
        ssize_t w = send(fd, c, n, MSG_NOSIGNAL);
        if (w < 0) { if (errno == EINTR) continue; return -1; }
        c += w;
        n -= (size_t)w;
    }
    return 0;
}

static const char CORS[] = "Access-Control-Allow-Origin: *\r\nAccess-Control-Allow-Headers: X-Token, Content-Type\r\n"
                           "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n";

static void respond(int fd, int st, const char *ctype, const char *xhdr, const void *body, size_t len)
{
    char hdr[2560];
    int n = snprintf(hdr, sizeof hdr, "HTTP/1.0 %d %s\r\n%s%s%s%sContent-Length: %lu\r\n%s"
                     "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
                     st, reason(st), ctype ? "Content-Type: " : "", ctype ? ctype : "", ctype ? "\r\n" : "",
                     xhdr ? xhdr : "", (unsigned long)len, CORS);
    if (n < 0 || (size_t)n >= sizeof hdr) return;
    long long dl = now_ms() + GRAB_SRV_SEND_MS;
    if (send_all(fd, hdr, (size_t)n, dl) == 0 && len) send_all(fd, body, len, dl);
}

static void respond_json(int fd, int st, sbuf_t *b)
{
    if (b->oom) { static const char m[] = "{\"ok\":false,\"error\":\"out of memory\"}\n"; respond(fd, 503, "application/json", NULL, m, sizeof m - 1); return; }
    respond(fd, st, "application/json", NULL, b->p ? b->p : "", b->len);
}

static void json_str(sbuf_t *b, const char *s)
{
    sb_puts(b, "\"");
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { char e[2] = { '\\', (char)c }; sb_put(b, e, 2); }
        else if (c == '\n') sb_puts(b, "\\n");
        else if (c < 0x20) sb_printf(b, "\\u%04x", c);
        else sb_put(b, (const char *)&c, 1);
    }
    sb_puts(b, "\"");
}

static void respond_err(int fd, int st, const char *code, const char *msg)
{
    sbuf_t b;
    sb_init(&b);
    sb_puts(&b, "{\"ok\":false,\"code\":");
    json_str(&b, code);
    sb_puts(&b, ",\"error\":");
    json_str(&b, msg);
    sb_puts(&b, "}\n");
    respond_json(fd, st, &b);
    sb_free(&b);
}

/* ---------------- request parsing ---------------- */

static int hexv(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

static void urldecode(char *s)
{
    char *o = s;
    for (; *s; s++) {
        if (*s == '+') *o++ = ' ';
        else if (*s == '%' && hexv(s[1]) >= 0 && hexv(s[2]) >= 0) { *o++ = (char)(hexv(s[1]) * 16 + hexv(s[2])); s += 2; }
        else *o++ = *s;
    }
    *o = 0;
}

/* -1 = too many parameters */
static int parse_params(req_t *r, char *s)
{
    char *save = NULL;
    for (char *kv = strtok_r(s, "&", &save); kv; kv = strtok_r(NULL, "&", &save)) {
        char *eq = strchr(kv, '=');
        char *v = kv + strlen(kv);   /* no '=': empty value inside the buffer (urldecode writes to it) */
        if (eq) { *eq = 0; v = eq + 1; }
        urldecode(kv);
        urldecode(v);
        if (!*kv) continue;
        if (r->np >= MAXP) return -1;
        r->k[r->np] = kv;
        r->v[r->np] = v;
        r->np++;
    }
    return 0;
}

static const char *param(const req_t *r, const char *k)
{
    for (int i = 0; i < r->np; i++) if (!strcmp(r->k[i], k)) return r->v[i];
    return NULL;
}

/* read the request head (and a form body of Content-Length bytes).
 * 0 = ok; otherwise the HTTP status to answer with (0 is never an error status; -1 = give up silently) */
static int read_request(const grab_srv_t *s, int fd, char *buf, size_t cap, req_t *r)
{
    long long dl = now_ms() + GRAB_SRV_RECV_MS;
    size_t len = 0, body_off = 0;
    long clen = -1;
    char *eoh = NULL;
    for (;;) {
        if (eoh && len >= body_off + (size_t)clen) break;
        long long left = dl - now_ms();
        if (left <= 0) return -1;
        if (len >= cap - 1) return 413;
        set_timeo(fd, SO_RCVTIMEO, left);
        ssize_t n = recv(fd, buf + len, cap - 1 - len, 0);
        if (n < 0) { if (errno == EINTR && !stop_req(s)) continue; return -1; }
        if (n == 0) return eoh ? 400 : -1;   /* closed before the whole body arrived */
        len += (size_t)n;
        buf[len] = 0;
        if (!eoh) {
            size_t hl = 4;
            if (!(eoh = strstr(buf, "\r\n\r\n"))) { eoh = strstr(buf, "\n\n"); hl = 2; }
            if (!eoh) continue;
            body_off = (size_t)(eoh - buf) + hl;
            clen = 0;
            for (char *l = strchr(buf, '\n'); l && l < eoh; l = strchr(l + 1, '\n')) {
                char *h = l + 1;
                if (!strncasecmp(h, "Content-Length:", 15)) {
                    long v;
                    char tmp[24];
                    h += 15;
                    while (*h == ' ' || *h == '\t') h++;
                    size_t k = 0;
                    while (h[k] && h[k] != '\r' && h[k] != '\n' && k + 1 < sizeof tmp) { tmp[k] = h[k]; k++; }
                    tmp[k] = 0;
                    if (parse_long(str_trim(tmp), &v) || v < 0) return 400;
                    clen = v;
                } else if (!strncasecmp(h, "X-Token:", 8)) {
                    h += 8;
                    while (*h == ' ' || *h == '\t') h++;
                    size_t k = 0;
                    while (h[k] && h[k] != '\r' && h[k] != '\n' && k + 1 < sizeof r->token) { r->token[k] = h[k]; k++; }
                    r->token[k] = 0;
                }
            }
            if (body_off + (size_t)clen > cap - 1) return 413;
        }
    }
    *eoh = 0;
    char *body = buf + body_off;
    body[clen] = 0;
    /* request line: METHOD SP URI SP VERSION */
    char *line_end = strpbrk(buf, "\r\n");
    if (line_end) *line_end = 0;
    char *sp1 = strchr(buf, ' ');
    if (!sp1 || (size_t)(sp1 - buf) >= sizeof r->method) return 400;
    *sp1 = 0;
    strcpy(r->method, buf);
    char *uri = sp1 + 1, *sp2 = strchr(uri, ' ');
    if (sp2) *sp2 = 0;
    char *q = strchr(uri, '?');
    if (q) *q++ = 0;
    if (!*uri || strlen(uri) >= sizeof r->path) return 400;
    strcpy(r->path, uri);
    if (q && parse_params(r, q)) return 400;
    if (clen > 0 && body[0] != '{' && parse_params(r, body)) return 400;
    return 0;
}

/* ---------------- handlers ---------------- */

static int int_param(const req_t *r, const char *k, long lo, long hi, int *out, char *err, size_t n)
{
    const char *v = param(r, k);
    long x;
    if (!v) return 0;
    if (parse_long(v, &x) || x < lo || x > hi) { snprintf(err, n, "%s must be an integer %ld..%ld", k, lo, hi); return -1; }
    *out = (int)x;
    return 0;
}

static const char *srv_kind_name(int kind)
{
    return kind == GRAB_SRV_DNG ? "dng" : kind == GRAB_SRV_JPEG ? "jpeg" : grab_kind_name(kind);
}

static int known_param(const char *k, int kind, int dng, int jpeg)
{
    static const char *const common[] = { "token", "skip", "timeout_ms" };
    for (unsigned i = 0; i < sizeof common / sizeof common[0]; i++) if (!strcmp(k, common[i])) return 1;
    if (kind == GRAB_RAW) return !strcmp(k, "raw_chn") || (dng && (!strcmp(k, "compress") || !strcmp(k, "black")));
    return !strcmp(k, "vpss") || !strcmp(k, "max_age_ms") ||
           (jpeg && (!strcmp(k, "quality") || !strcmp(k, "scale") || !strcmp(k, "range")));
}

/* kind: GRAB_RAW, GRAB_YUV, GRAB_SRV_DNG (a raw grab answered as DNG) or GRAB_SRV_JPEG (a yuv grab answered as JPEG) */
static void do_grab(grab_srv_t *s, int fd, const req_t *r, int rkind)
{
    char err[512];
    int dng = rkind == GRAB_SRV_DNG, jpeg = rkind == GRAB_SRV_JPEG;
    int kind = dng ? GRAB_RAW : jpeg ? GRAB_YUV : rkind;
    grab_opts_t opt = s->def;
    grab_dng_opts_t dopt = s->dng;
    grab_jpeg_opts_t jopt = s->jpeg;
    opt.kind = kind;
    /* only known parameters: a typo must not silently fall back to a default */
    for (int i = 0; i < r->np; i++) {
        if (!known_param(r->k[i], kind, dng, jpeg)) {
            snprintf(err, sizeof err, "unknown parameter '%s' for /api/%s", r->k[i], srv_kind_name(rkind));
            respond_err(fd, 400, "bad_param", err);
            return;
        }
    }
    if (int_param(r, "skip", 0, 100, &opt.skip, err, sizeof err) ||
        int_param(r, "timeout_ms", 100, GRAB_SRV_TIMEOUT_MAX, &opt.timeout_ms, err, sizeof err) ||
        (kind == GRAB_RAW && int_param(r, "raw_chn", GRAB_VI_RAW_CHN_MIN, GRAB_VI_RAW_CHN_MAX, &opt.raw_chn, err, sizeof err)) ||
        (kind == GRAB_YUV && int_param(r, "max_age_ms", 0, GRAB_SRV_TIMEOUT_MAX, &opt.max_age_ms, err, sizeof err)) ||
        (dng && int_param(r, "compress", 0, 1, &dopt.compression, err, sizeof err)) ||
        (dng && int_param(r, "black", 0, DNG_WHITE_12BIT - 1, &dopt.black, err, sizeof err)) ||
        (jpeg && int_param(r, "quality", 1, 100, &jopt.quality, err, sizeof err)) ||
        (jpeg && int_param(r, "scale", 1, 2, &jopt.scale, err, sizeof err))) {
        respond_err(fd, 400, "bad_param", err);
        return;
    }
    const char *rg = jpeg ? param(r, "range") : NULL;
    if (rg && (jopt.range = grab_jpeg_range_of(rg)) < 0) {
        respond_err(fd, 400, "bad_param", "range must be full or limited");
        return;
    }
    const char *vp = kind == GRAB_YUV ? param(r, "vpss") : NULL;
    if (vp) {
        int g, c;
        char extra;
        if (sscanf(vp, "%d:%d%c", &g, &c, &extra) != 2 || g < 0 || g > 127 || c < 0 || c > 11) {
            respond_err(fd, 400, "bad_param", "vpss must be G:C (group 0..127, channel 0..11)");
            return;
        }
        opt.vpss_grp = g;
        opt.vpss_chn = c;
    }
    if (opt.skip < 0) opt.skip = kind == GRAB_RAW ? 1 : 0;

    grab_img_t img;
    long long t = now_ms();
    int rc = kind == GRAB_RAW ? grab_raw(s->ops, &opt, &img, err, sizeof err) : grab_yuv(s->ops, &opt, &img, err, sizeof err);
    long long wait = now_ms() - t, enc_ms = -1;
    char meta[256] = "";
    if (!rc && (dng || jpeg)) {
        /* replace the frame by its DNG (ISP state read right after the grab) / JPEG */
        unsigned char *d = NULL;
        size_t dl = 0;
        long long te = now_ms();
        if (dng) rc = grab_dng_encode(&img, &dopt, &d, &dl, meta, sizeof meta, err, sizeof err);
        else rc = grab_jpeg_encode(&img, &jopt, &d, &dl, &img.width, &img.height, meta, sizeof meta, err, sizeof err);
        enc_ms = now_ms() - te;
        free(img.data);
        img.data = d;
        img.len = dl;
    }

    s->last_kind = rkind;
    s->last_rc = rc;
    s->last_wall = wall_s();
    s->last_wait_ms = wait;
    strlcpy_s(s->last_err, rc ? err : "", sizeof s->last_err);
    if (rc) {
        /* GRAB_E_RESTORE with a frame: the frame is dropped - the device state needs attention first */
        grab_img_free(&img);
        s->grabs_failed++;
        LOGW("%s %s from %s: %s (%s, %lld ms)", r->method, r->path, r->peer, rc_name(rc), err, wait);
        if (rc == GRAB_E_RESTORE) {
            size_t l = strlen(err);
            snprintf(err + l, sizeof err - l, "; POST /api/restore (or `aegrab --restore`) to retry the restore");
        }
        respond_err(fd, grab_srv_status_of(rc), rc_name(rc), err);
        return;
    }
    s->grabs_ok++;
    s->last_pts = img.pts;
    s->last_w = img.width;
    s->last_h = img.height;
    const char *fmt = dng ? (dopt.compression ? "dng-lj92" : "dng") : jpeg ? "jpeg" : kind == GRAB_RAW ? "uint16le-12bit" : "nv21";
    const char *ext = dng ? "dng" : jpeg ? "jpg" : kind == GRAB_RAW ? "raw" : "nv21";
    char enc[48] = "";
    if (enc_ms >= 0) snprintf(enc, sizeof enc, "X-Frame-Encode-Ms: %lld\r\n", enc_ms);
    char x[1536];
    snprintf(x, sizeof x,
             "Content-Disposition: %s; filename=\"aegrab-%llu.%s\"\r\n"
             "X-Frame-Type: %s\r\nX-Frame-Format: %s\r\nX-Frame-Width: %u\r\nX-Frame-Height: %u\r\n"
             "X-Frame-Pts: %llu\r\nX-Frame-Skipped: %d\r\nX-Frame-Queued: %d\r\nX-Frame-Wait-Ms: %lld\r\n"
             "X-Frame-Copy-Ms: %ld\r\n%s%s%s%s"
             "Access-Control-Expose-Headers: X-Frame-Type, X-Frame-Format, X-Frame-Width, X-Frame-Height, "
             "X-Frame-Pts, X-Frame-Skipped, X-Frame-Queued, X-Frame-Wait-Ms, X-Frame-Copy-Ms, X-Frame-Encode-Ms, "
             "X-Dng-Meta, X-Jpeg-Meta, Content-Disposition\r\n",
             jpeg ? "inline" : "attachment", (unsigned long long)img.pts, ext, srv_kind_name(rkind), fmt,
             img.width, img.height, (unsigned long long)img.pts, img.skipped, img.queued, wait, img.copy_ms, enc,
             dng ? "X-Dng-Meta: " : jpeg ? "X-Jpeg-Meta: " : "", meta, (dng || jpeg) ? "\r\n" : "");
    char encl[32] = "";
    if (enc_ms >= 0) snprintf(encl, sizeof encl, " enc_ms=%lld", enc_ms);
    LOGI("%s %s from %s: %ux%u pts=%llu wait_ms=%lld copy_ms=%ld%s skipped=%d%s bytes=%lu%s%s", r->method, r->path, r->peer,
         img.width, img.height, (unsigned long long)img.pts, wait, img.copy_ms, encl, img.skipped, img.queued ? " queued" : "",
         (unsigned long)img.len, meta[0] ? " " : "", meta);
    respond(fd, 200, dng ? "image/x-adobe-dng" : jpeg ? "image/jpeg" : "application/octet-stream", x, img.data, img.len);
    grab_img_free(&img);
}

static void do_status(grab_srv_t *s, int fd)
{
    sbuf_t b;
    sb_init(&b);
    const grab_opts_t *d = &s->def;
    sb_printf(&b, "{\"ok\":true,\"version\":\"%s\",\"pid\":%ld,\"uptime_s\":%lld,\"requests\":%ld,\"grabs_ok\":%ld,\"grabs_failed\":%ld,",
              GRAB_VERSION, (long)getpid(), (now_ms() - s->start_ms) / 1000, s->requests, s->grabs_ok, s->grabs_failed);
    sb_puts(&b, "\"state_file\":");
    json_str(&b, d->state_path);
    sb_printf(&b, ",\"state_pending\":%s,", file_exists(d->state_path) ? "true" : "false");
    sb_printf(&b, "\"defaults\":{\"skip_raw\":%d,\"skip_yuv\":%d,\"timeout_ms\":%d,\"raw_chn\":%d,\"vpss\":\"%d:%d\","
              "\"max_age_ms\":%d,\"dng_compress\":%d,\"dng_black\":%d,\"jpeg_quality\":%d,\"jpeg_scale\":%d,\"jpeg_range\":\"%s\"},",
              d->skip >= 0 ? d->skip : 1, d->skip >= 0 ? d->skip : 0, d->timeout_ms, d->raw_chn ? d->raw_chn : GRAB_VI_RAW_CHN,
              d->vpss_grp, d->vpss_chn, d->max_age_ms, s->dng.compression, s->dng.black >= 0 ? s->dng.black : DNG_BLACK_DEFAULT,
              s->jpeg.quality, s->jpeg.scale, grab_jpeg_range_name(s->jpeg.range));
    if (s->last_kind < 0) sb_puts(&b, "\"last\":null}\n");
    else {
        sb_printf(&b, "\"last\":{\"type\":\"%s\",\"ok\":%s,\"code\":\"%s\",\"wall\":%ld,\"wait_ms\":%lld,", srv_kind_name(s->last_kind),
                  s->last_rc ? "false" : "true", rc_name(s->last_rc), s->last_wall, s->last_wait_ms);
        if (s->last_rc) { sb_puts(&b, "\"error\":"); json_str(&b, s->last_err); }
        else sb_printf(&b, "\"width\":%u,\"height\":%u,\"pts\":%llu", s->last_w, s->last_h, (unsigned long long)s->last_pts);
        sb_puts(&b, "}}\n");
    }
    respond_json(fd, 200, &b);
    sb_free(&b);
}

static void do_restore(grab_srv_t *s, int fd, const req_t *r)
{
    char msg[256];
    int rc = grab_restore_stale(s->ops, s->def.state_path, msg, sizeof msg);
    LOGI("%s %s from %s: %s %s", r->method, r->path, r->peer, rc_name(rc), msg);
    if (rc) { respond_err(fd, grab_srv_status_of(rc), rc_name(rc), msg); return; }
    sbuf_t b;
    sb_init(&b);
    sb_puts(&b, "{\"ok\":true,\"restored\":");
    sb_puts(&b, msg[0] ? "true" : "false");
    sb_puts(&b, ",\"msg\":");
    json_str(&b, msg[0] ? msg : "nothing to restore");
    sb_puts(&b, "}\n");
    respond_json(fd, 200, &b);
    sb_free(&b);
}

static void do_index(int fd)
{
    static const char m[] =
        "{\"ok\":true,\"name\":\"aegrab\",\"version\":\"" GRAB_VERSION "\",\"endpoints\":{"
        "\"GET|POST /api/raw\":\"Bayer frame before the ISP: width*height uint16 LE, 12 bit values, RGGB (params: skip, timeout_ms, raw_chn)\","
        "\"GET|POST /api/yuv\":\"frame after the ISP: NV21 (params: skip, timeout_ms, vpss=G:C, max_age_ms)\","
        "\"GET|POST /api/dng\":\"the raw frame as a DNG file (params: skip, timeout_ms, raw_chn, compress=0|1 lossless JPEG, black)\","
        "\"GET|POST /api/jpeg\":\"the yuv frame as a JPEG file (params: skip, timeout_ms, vpss=G:C, max_age_ms, quality=1..100, scale=1|2, range=full|limited)\","
        "\"GET /api/status\":\"counters and last result\","
        "\"POST /api/restore\":\"undo a VI dump state left behind by a killed raw grab\"}}\n";
    respond(fd, 200, "application/json", NULL, m, sizeof m - 1);
}

void grab_srv_handle(grab_srv_t *s, int fd)
{
    static char buf[GRAB_SRV_RQMAX];
    req_t r;
    memset(&r, 0, sizeof r);
    struct sockaddr_in pa;
    socklen_t pl = sizeof pa;
    if (getpeername(fd, (struct sockaddr *)&pa, &pl) == 0 && pa.sin_family == AF_INET) {
        char ip[INET_ADDRSTRLEN];
        snprintf(r.peer, sizeof r.peer, "%s:%u", inet_ntop(AF_INET, &pa.sin_addr, ip, sizeof ip) ? ip : "?", ntohs(pa.sin_port));
    } else strcpy(r.peer, "local");

    int st = read_request(s, fd, buf, sizeof buf, &r);
    if (st < 0) { close(fd); return; }
    s->requests++;
    if (st) { respond_err(fd, st, "bad_request", st == 413 ? "request too large" : "malformed request"); goto done; }
    LOGD("%s %s from %s", r.method, r.path, r.peer);

    int get = !strcmp(r.method, "GET"), post = !strcmp(r.method, "POST");
    if (!strcmp(r.method, "OPTIONS")) { respond(fd, 204, NULL, NULL, NULL, 0); goto done; }
    if (s->token) {
        const char *t = r.token[0] ? r.token : param(&r, "token");
        if (!t || strcmp(t, s->token)) { respond_err(fd, 401, "unauthorized", "token required (X-Token header or token=)"); goto done; }
    }
    int kind = !strcmp(r.path, "/api/raw") ? GRAB_RAW : !strcmp(r.path, "/api/yuv") ? GRAB_YUV :
               !strcmp(r.path, "/api/dng") ? GRAB_SRV_DNG : !strcmp(r.path, "/api/jpeg") ? GRAB_SRV_JPEG : -1;
    if (kind >= 0) {
        if (!get && !post) respond_err(fd, 405, "method", "use GET or POST");
        else do_grab(s, fd, &r, kind);
    } else if (!strcmp(r.path, "/api/status")) {
        if (!get) respond_err(fd, 405, "method", "use GET");
        else do_status(s, fd);
    } else if (!strcmp(r.path, "/api/restore")) {
        if (!post) respond_err(fd, 405, "method", "use POST");
        else do_restore(s, fd, &r);
    } else if (!strcmp(r.path, "/")) {
        if (!get) respond_err(fd, 405, "method", "use GET");
        else do_index(fd);
    } else respond_err(fd, 404, "not_found", "unknown path; GET / lists the endpoints");
done:
    shutdown(fd, SHUT_WR);
    close(fd);
}

int grab_srv_run(grab_srv_t *s, int lfd)
{
    while (!stop_req(s)) {
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(lfd, &rf);
        struct timeval tv = { 1, 0 };   /* re-check the stop flag at least once a second */
        int n = select(lfd + 1, &rf, NULL, NULL, &tv);
        if (n <= 0) continue;
        int fd = accept(lfd, NULL, NULL);
        if (fd < 0) continue;
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
        fcntl(fd, F_SETFD, FD_CLOEXEC);
        grab_srv_handle(s, fd);
    }
    return 0;
}
