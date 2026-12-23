/* http.c - minimal, defensive HTTP server: one request per connection,
 * 16 KB request limit, 5 s deadline, max 8 concurrent connections. */
#include "http.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <net/if.h>

#define MAXC 8
#define RQMAX 16384

typedef struct { int fd; long long deadline; size_t len; char buf[RQMAX + 1]; } conn_t;
static conn_t g_c[MAXC];
static int g_init;
static long g_served;

long http_served(void) { return g_served; }

static void http_init_once(void)
{
    if (g_init) return;
    for (int i = 0; i < MAXC; i++) g_c[i].fd = -1;
    g_init = 1;
}

int http_listen_unix(const char *path)
{
    http_init_once();
    if (!path || !*path) return -1;
    struct sockaddr_un su;
    memset(&su, 0, sizeof su);
    su.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof su.sun_path) return -1;
    strcpy(su.sun_path, path);
    unlink(path);                       /* caller holds the single-instance lock */
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    if (bind(fd, (struct sockaddr *)&su, sizeof su) < 0 || listen(fd, 8) < 0) { close(fd); return -1; }
    chmod(path, 0600);
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    return fd;
}

int http_listen(const char *bind_addr, int port)
{
    http_init_once();
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((unsigned short)port);
    if (!bind_addr || !*bind_addr || inet_pton(AF_INET, bind_addr, &sa.sin_addr) != 1) sa.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&sa, sizeof sa) < 0 || listen(fd, 8) < 0) { close(fd); return -1; }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    return fd;
}

void http_fdset(const int *lfds, int nl, fd_set *r, int *maxfd)
{
    for (int k = 0; k < nl; k++) {
        if (lfds[k] < 0) continue;
        FD_SET(lfds[k], r);
        if (lfds[k] > *maxfd) *maxfd = lfds[k];
    }
    for (int i = 0; i < MAXC; i++)
        if (g_c[i].fd >= 0) { FD_SET(g_c[i].fd, r); if (g_c[i].fd > *maxfd) *maxfd = g_c[i].fd; }
}

static void cclose(conn_t *c) { if (c->fd >= 0) close(c->fd); c->fd = -1; c->len = 0; }

void http_close_all(const int *lfds, int nl)
{
    for (int i = 0; i < MAXC; i++) cclose(&g_c[i]);
    for (int k = 0; k < nl; k++) if (lfds[k] >= 0) close(lfds[k]);
}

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

static void parse_params(http_req_t *r, char *s)
{
    char *save = NULL;
    for (char *kv = strtok_r(s, "&", &save); kv && r->nparams < HTTP_MAX_PARAMS; kv = strtok_r(NULL, "&", &save)) {
        char *eq = strchr(kv, '=');
        char *v = kv + strlen(kv);   /* no '=': empty value inside the buffer (urldecode writes to it) */
        if (eq) { *eq = 0; v = eq + 1; }
        urldecode(kv);
        urldecode(v);
        if (!*kv) continue;
        r->pk[r->nparams] = kv;
        r->pv[r->nparams] = v;
        r->nparams++;
    }
}

const char *http_param(const http_req_t *r, const char *k)
{
    for (int i = 0; i < r->nparams; i++) if (!strcmp(r->pk[i], k)) return r->pv[i];
    return NULL;
}

static const char *reason(int s)
{
    switch (s) { case 200: return "OK"; case 400: return "Bad Request"; case 401: return "Unauthorized";
    case 404: return "Not Found"; case 405: return "Method Not Allowed"; case 409: return "Conflict";
    case 413: return "Payload Too Large"; case 503: return "Service Unavailable"; default: return "Error"; }
}

static void send_all(int fd, const char *p, size_t n)
{
    while (n) {
        ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w < 0) { if (errno == EINTR) continue; return; }
        p += w;
        n -= (size_t)w;
    }
}

static void respond(conn_t *c, http_resp_t *rs)
{
    char hdr[256];
    int n = snprintf(hdr, sizeof hdr,
                     "HTTP/1.0 %d %s\r\nContent-Type: %s\r\nContent-Length: %u\r\n"
                     "Access-Control-Allow-Origin: *\r\nAccess-Control-Allow-Headers: X-Token, Content-Type\r\n"
                     "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
                     rs->status, reason(rs->status), rs->ctype ? rs->ctype : "application/json",
                     (unsigned)rs->body.len);
    /* switch to blocking with a send timeout so a slow client cannot wedge us */
    fcntl(c->fd, F_SETFL, fcntl(c->fd, F_GETFL) & ~O_NONBLOCK);
    struct timeval tv = { 2, 0 };
    setsockopt(c->fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    send_all(c->fd, hdr, (size_t)n);
    if (rs->body.len) send_all(c->fd, rs->body.p, rs->body.len);
    g_served++;
}

static void simple(conn_t *c, int status, const char *msg)
{
    http_resp_t rs = { status, "application/json", { 0 } };
    sb_init(&rs.body);
    sb_printf(&rs.body, "{\"ok\":false,\"error\":\"%s\"}\n", msg);
    respond(c, &rs);
    sb_free(&rs.body);
}

/* returns 1 when a complete request was handled (connection must be closed) */
static int try_handle(conn_t *c, http_handler_t h, void *ctx)
{
    c->buf[c->len] = 0;
    char *eoh = strstr(c->buf, "\r\n\r\n");
    size_t hl = 4;
    if (!eoh) { eoh = strstr(c->buf, "\n\n"); hl = 2; }
    if (!eoh) { if (c->len >= RQMAX) { simple(c, 413, "request too large"); return 1; } return 0; }
    size_t body_off = (size_t)(eoh - c->buf) + hl;
    long clen = 0;
    char token[96] = "";
    /* scan headers (case-insensitive names) */
    for (char *l = strchr(c->buf, '\n'); l && l < eoh; l = strchr(l + 1, '\n')) {
        char *s = l + 1;
        if (!strncasecmp(s, "Content-Length:", 15)) clen = atol(s + 15);
        else if (!strncasecmp(s, "X-Token:", 8)) {
            s += 8;
            while (*s == ' ') s++;
            size_t k = 0;
            while (s[k] && s[k] != '\r' && s[k] != '\n' && k + 1 < sizeof token) { token[k] = s[k]; k++; }
            token[k] = 0;
        }
    }
    if (clen < 0 || body_off + (size_t)clen > RQMAX) { simple(c, 413, "request too large"); return 1; }
    if (c->len < body_off + (size_t)clen) return 0;   /* wait for body */
    *eoh = 0;
    http_req_t rq;
    memset(&rq, 0, sizeof rq);
    char *sp1 = strchr(c->buf, ' ');
    if (!sp1) { simple(c, 400, "bad request line"); return 1; }
    *sp1 = 0;
    strlcpy_s(rq.method, c->buf, sizeof rq.method);
    char *uri = sp1 + 1, *sp2 = strchr(uri, ' ');
    if (sp2) *sp2 = 0;
    char *nl = strchr(uri, '\r'); if (nl) *nl = 0;
    nl = strchr(uri, '\n'); if (nl) *nl = 0;
    char *q = strchr(uri, '?');
    if (q) *q++ = 0;
    if (strlen(uri) >= sizeof rq.path) { simple(c, 400, "path too long"); return 1; }
    strcpy(rq.path, uri);
    strlcpy_s(rq.token_hdr, token, sizeof rq.token_hdr);
    if (q) parse_params(&rq, q);
    char *body = c->buf + body_off;
    body[clen] = 0;
    rq.body = body;
    if (clen > 0 && !strchr(body, '{')) parse_params(&rq, body);
    http_resp_t rs = { 200, "application/json", { 0 } };
    sb_init(&rs.body);
    h(&rq, &rs, ctx);
    if (rs.body.oom) { sb_free(&rs.body); simple(c, 503, "out of memory"); return 1; }
    respond(c, &rs);
    sb_free(&rs.body);
    return 1;
}

void http_process(const int *lfds, int nl, fd_set *r, http_handler_t h, void *ctx)
{
    long long now = now_ms();
    for (int k = 0; k < nl; k++) {
        int lfd = lfds[k];
        if (lfd < 0 || !FD_ISSET(lfd, r)) continue;
        for (;;) {
            int fd = accept(lfd, NULL, NULL);
            if (fd < 0) break;
            int slot = -1;
            for (int i = 0; i < MAXC; i++) if (g_c[i].fd < 0) { slot = i; break; }
            if (slot < 0) { close(fd); continue; }
            fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
            fcntl(fd, F_SETFD, FD_CLOEXEC);
            g_c[slot].fd = fd;
            g_c[slot].len = 0;
            g_c[slot].deadline = now + 5000;
        }
    }
    for (int i = 0; i < MAXC; i++) {
        conn_t *c = &g_c[i];
        if (c->fd < 0) continue;
        if (now > c->deadline) { cclose(c); continue; }
        if (FD_ISSET(c->fd, r)) {
            ssize_t n = recv(c->fd, c->buf + c->len, RQMAX - c->len, 0);
            if (n <= 0) { if (n < 0 && (errno == EAGAIN || errno == EINTR)) continue; cclose(c); continue; }
            c->len += (size_t)n;
            if (try_handle(c, h, ctx)) { cclose(c); continue; }
        }
    }
}

/* ------------------------------------------------------------------------ */
static int connect_timeout(int fd, const struct sockaddr *sa, socklen_t len, int ms)
{
    int fl = fcntl(fd, F_GETFL);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    int r = connect(fd, sa, len);
    if (r < 0 && errno == EINPROGRESS) {
        fd_set w;
        FD_ZERO(&w);
        FD_SET(fd, &w);
        struct timeval tv = { ms / 1000, (ms % 1000) * 1000 };
        r = select(fd + 1, NULL, &w, NULL, &tv);
        if (r == 1) {
            int e = 0;
            socklen_t el = sizeof e;
            getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &el);
            if (e) { errno = e; r = -1; } else r = 0;
        } else { if (r == 0) errno = ETIMEDOUT; r = -1; }
    }
    fcntl(fd, F_SETFL, fl);
    return r;
}

/* IPv4 addresses of interfaces that are UP; loopback last and only if UP */
static int local_addrs(struct in_addr *out, int max)
{
    int n = 0, lo_up = 0;
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return 0;
    char buf[2048];
    struct ifconf ifc;
    ifc.ifc_len = sizeof buf;
    ifc.ifc_buf = buf;
    if (ioctl(s, SIOCGIFCONF, &ifc) == 0) {
        struct ifreq *ifr = (struct ifreq *)buf;
        int cnt = ifc.ifc_len / (int)sizeof(struct ifreq);
        for (int i = 0; i < cnt && n < max - 1; i++) {
            struct ifreq q = ifr[i];
            if (ioctl(s, SIOCGIFFLAGS, &q) != 0 || !(q.ifr_flags & IFF_UP)) continue;
            struct in_addr a = ((struct sockaddr_in *)&ifr[i].ifr_addr)->sin_addr;
            if (q.ifr_flags & IFF_LOOPBACK) { lo_up = 1; continue; }
            out[n++] = a;
        }
    }
    close(s);
    if (lo_up && n < max) out[n++].s_addr = htonl(INADDR_LOOPBACK);
    return n;
}

int http_client(const char *unix_path, const char *bind_addr, int port, const char *method,
                const char *path, const char *body, const char *token)
{
    int fd = -1;
    char where[96] = "";
    struct stat st;
    if (unix_path && *unix_path && stat(unix_path, &st) == 0 && S_ISSOCK(st.st_mode)) {
        struct sockaddr_un su;
        memset(&su, 0, sizeof su);
        su.sun_family = AF_UNIX;
        strlcpy_s(su.sun_path, unix_path, sizeof su.sun_path);
        fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd >= 0 && connect_timeout(fd, (struct sockaddr *)&su, sizeof su, 2000) != 0) { close(fd); fd = -1; }
        else snprintf(where, sizeof where, "unix:%s", unix_path);
    }
    if (fd < 0) {
        struct in_addr cand[8];
        int nc = 0;
        struct in_addr b;
        if (bind_addr && *bind_addr && strcmp(bind_addr, "0.0.0.0") && inet_pton(AF_INET, bind_addr, &b) == 1) cand[nc++] = b;
        else nc = local_addrs(cand, 8);
        if (!nc) { fprintf(stderr, "no reachable local address (control socket %s missing, no interface up)\n", unix_path ? unix_path : "-"); return 2; }
        for (int i = 0; i < nc && fd < 0; i++) {
            struct sockaddr_in sa;
            memset(&sa, 0, sizeof sa);
            sa.sin_family = AF_INET;
            sa.sin_port = htons((unsigned short)port);
            sa.sin_addr = cand[i];
            char ip[32];
            inet_ntop(AF_INET, &cand[i], ip, sizeof ip);
            snprintf(where, sizeof where, "%s:%d", ip, port);
            fd = socket(AF_INET, SOCK_STREAM, 0);
            if (fd < 0) { perror("socket"); return 2; }
            if (connect_timeout(fd, (struct sockaddr *)&sa, sizeof sa, 2000) != 0) {
                fprintf(stderr, "connect %s: %s\n", where, strerror(errno));
                close(fd);
                fd = -1;
            }
        }
        if (fd < 0) return 2;
    }
    struct timeval tv = { 10, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    char hdr[700];
    size_t bl = body ? strlen(body) : 0;
    int n = snprintf(hdr, sizeof hdr, "%s %s HTTP/1.0\r\nHost: localhost\r\nContent-Type: application/x-www-form-urlencoded\r\n"
                     "Content-Length: %u\r\n%s%s%s\r\n", method, path, (unsigned)bl,
                     token ? "X-Token: " : "", token ? token : "", token ? "\r\n" : "");
    if (n < 0 || (size_t)n >= sizeof hdr || send(fd, hdr, (size_t)n, MSG_NOSIGNAL) < 0 || (bl && send(fd, body, bl, MSG_NOSIGNAL) < 0)) {
        fprintf(stderr, "send to %s failed\n", where); close(fd); return 2;
    }
    sbuf_t rb;
    sb_init(&rb);
    char buf[2048];
    ssize_t r;
    while ((r = recv(fd, buf, sizeof buf, 0)) > 0) sb_put(&rb, buf, (size_t)r);
    close(fd);
    if (!rb.p) { fprintf(stderr, "empty response from %s\n", where); return 2; }
    int status = 0;
    sscanf(rb.p, "HTTP/%*s %d", &status);
    char *bodyp = strstr(rb.p, "\r\n\r\n");
    fputs(bodyp ? bodyp + 4 : rb.p, stdout);
    sb_free(&rb);
    return status >= 200 && status < 300 ? 0 : 1;
}
