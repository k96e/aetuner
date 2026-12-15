/* util.c - logging, time, parsing, file and string-buffer helpers */
#include "util.h"

#ifndef AE_LOG_NAME
#define AE_LOG_NAME "aetuner"   /* aegrab builds util.c with -DAE_LOG_NAME=\"aegrab\" */
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

static FILE  *g_log;
static char   g_log_path[256];
static int    g_verbose;
static size_t g_log_max = 256 * 1024;

void log_init(const char *path, int verbose, size_t max_bytes)
{
    g_verbose = verbose;
    if (max_bytes) g_log_max = max_bytes;
    if (g_log && g_log != stderr) fclose(g_log);
    g_log = NULL;
    g_log_path[0] = 0;
    if (path && *path) {
        strlcpy_s(g_log_path, path, sizeof g_log_path);
        g_log = fopen(path, "a");
    }
    if (!g_log) g_log = stderr;
}

static void log_rotate_if_needed(void)
{
    if (g_log == stderr || !g_log_path[0]) return;
    long pos = ftell(g_log);
    if (pos < 0 || (size_t)pos < g_log_max) return;
    char old[300];
    snprintf(old, sizeof old, "%s.1", g_log_path);
    fclose(g_log);
    rename(g_log_path, old);
    g_log = fopen(g_log_path, "w");
    if (!g_log) g_log = stderr;
}

void logm(int lvl, const char *fmt, ...)
{
    static const char *tag[] = { "E", "W", "I", "D" };
    if (lvl > L_INFO + g_verbose) return;
    if (!g_log) g_log = stderr;
    log_rotate_if_needed();
    time_t t = time(NULL);
    struct tm tmv;
    localtime_r(&t, &tmv);
    char ts[32];
    strftime(ts, sizeof ts, "%m-%d %H:%M:%S", &tmv);
    fprintf(g_log, "%s %s " AE_LOG_NAME ": ", ts, tag[lvl < 0 ? 0 : (lvl > 3 ? 3 : lvl)]);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    size_t n = strlen(fmt);
    if (!n || fmt[n - 1] != '\n') fputc('\n', g_log);
    fflush(g_log);
}

long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

long wall_s(void) { return (long)time(NULL); }

int parse_long(const char *s, long *out)
{
    if (!s) return -1;
    while (c_isspace((unsigned char)*s)) s++;
    if (!*s) return -1;
    char *end;
    errno = 0;
    long v = strtol(s, &end, 0);
    if (errno || end == s) return -1;
    while (c_isspace((unsigned char)*end)) end++;
    if (*end) return -1;
    *out = v;
    return 0;
}

int parse_ulong(const char *s, unsigned long *out)
{
    long v;
    if (parse_long(s, &v) || v < 0) {
        /* allow values above LONG_MAX written in hex */
        if (!s) return -1;
        char *end;
        errno = 0;
        unsigned long u = strtoul(s, &end, 0);
        if (errno || end == s || *end || s[0] == '-') return -1;
        *out = u;
        return 0;
    }
    *out = (unsigned long)v;
    return 0;
}

char *str_trim(char *s)
{
    while (c_isspace((unsigned char)*s)) s++;
    size_t n = strlen(s);
    while (n && c_isspace((unsigned char)s[n - 1])) s[--n] = 0;
    return s;
}

size_t strlcpy_s(char *dst, const char *src, size_t n)
{
    size_t l = strlen(src);
    if (n) {
        size_t c = l < n - 1 ? l : n - 1;
        memcpy(dst, src, c);
        dst[c] = 0;
    }
    return l;
}

long read_file(const char *path, char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    size_t n = 0;
    while (n + 1 < cap) {
        ssize_t r = read(fd, buf + n, cap - 1 - n);
        if (r < 0) { if (errno == EINTR) continue; close(fd); return -1; }
        if (r == 0) break;
        n += (size_t)r;
    }
    close(fd);
    buf[n] = 0;
    return (long)n;
}

int write_file_atomic(const char *path, const char *data, size_t len)
{
    char tmp[300];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return -1;
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w < 0) { if (errno == EINTR) continue; close(fd); unlink(tmp); return -1; }
        off += (size_t)w;
    }
    fsync(fd);
    if (close(fd) != 0) { unlink(tmp); return -1; }
    if (rename(tmp, path) != 0) { unlink(tmp); return -1; }
    return 0;
}

int file_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

void sb_init(sbuf_t *b) { b->p = NULL; b->len = b->cap = 0; b->oom = 0; }
void sb_free(sbuf_t *b) { free(b->p); sb_init(b); }

void sb_put(sbuf_t *b, const char *s, size_t n)
{
    if (b->oom) return;
    if (b->len + n + 1 > b->cap) {
        size_t nc = b->cap ? b->cap : 256;
        while (nc < b->len + n + 1) nc *= 2;
        char *np = realloc(b->p, nc);
        if (!np) { b->oom = 1; return; }
        b->p = np;
        b->cap = nc;
    }
    memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = 0;
}

void sb_puts(sbuf_t *b, const char *s) { sb_put(b, s, strlen(s)); }

void sb_printf(sbuf_t *b, const char *fmt, ...)
{
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n < sizeof tmp) { sb_put(b, tmp, (size_t)n); return; }
    char *big = malloc((size_t)n + 1);
    if (!big) { b->oom = 1; return; }
    va_start(ap, fmt);
    vsnprintf(big, (size_t)n + 1, fmt, ap);
    va_end(ap);
    sb_put(b, big, (size_t)n);
    free(big);
}
