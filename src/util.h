/* util.h - small helpers shared by aetuner / aeprobe / tests */
#ifndef AE_UTIL_H
#define AE_UTIL_H

#include <stddef.h>
#include <stdarg.h>

#define AE_VERSION "1.6.1"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

/* logging (stderr or a size-limited file, rotated to <file>.1) */
enum { L_ERR = 0, L_WARN = 1, L_INFO = 2, L_DBG = 3 };
void log_init(const char *path, int verbose, size_t max_bytes);
void logm(int lvl, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
#define LOGE(...) logm(L_ERR, __VA_ARGS__)
#define LOGW(...) logm(L_WARN, __VA_ARGS__)
#define LOGI(...) logm(L_INFO, __VA_ARGS__)
#define LOGD(...) logm(L_DBG, __VA_ARGS__)

long long now_ms(void);            /* CLOCK_MONOTONIC in ms */
long      wall_s(void);            /* time(NULL) */

/* locale-free character classes (uClibc ctype tables are avoided on purpose) */
static inline int c_isdigit(int c) { return c >= '0' && c <= '9'; }
static inline int c_isspace(int c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v'; }
static inline int c_isalnum(int c) { return c_isdigit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

/* strict parsers: whole string must be consumed; return 0 on success */
int parse_long(const char *s, long *out);
int parse_ulong(const char *s, unsigned long *out);
char *str_trim(char *s);
size_t strlcpy_s(char *dst, const char *src, size_t n);

/* read whole small file into buf (NUL terminated); returns length or -1 */
long read_file(const char *path, char *buf, size_t cap);
/* write file atomically: <path>.tmp + fsync + rename */
int write_file_atomic(const char *path, const char *data, size_t len);
int file_exists(const char *path);

/* growable string buffer */
typedef struct { char *p; size_t len, cap; int oom; } sbuf_t;
void sb_init(sbuf_t *b);
void sb_free(sbuf_t *b);
void sb_put(sbuf_t *b, const char *s, size_t n);
void sb_puts(sbuf_t *b, const char *s);
void sb_printf(sbuf_t *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

#endif
