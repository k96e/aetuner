/* http.h - tiny single-threaded HTTP/1.0 server for the select() loop */
#ifndef AE_HTTP_H
#define AE_HTTP_H

#include "util.h"
#include <sys/select.h>

#define HTTP_MAX_PARAMS 48

typedef struct {
    char method[8];
    char path[128];
    char token_hdr[96];
    int  nparams;
    char *pk[HTTP_MAX_PARAMS], *pv[HTTP_MAX_PARAMS];   /* decoded; query first, then body */
    const char *body;
} http_req_t;

typedef struct {
    int status;
    const char *ctype;
    sbuf_t body;
} http_resp_t;

typedef void (*http_handler_t)(const http_req_t *req, http_resp_t *resp, void *ctx);

int  http_listen(const char *bind_addr, int port);           /* returns fd or -1 */
int  http_listen_unix(const char *path);                     /* AF_UNIX control socket, fd or -1 */
void http_fdset(const int *lfds, int n, fd_set *rfds, int *maxfd);
void http_process(const int *lfds, int n, fd_set *rfds, http_handler_t h, void *ctx);
void http_close_all(const int *lfds, int n);
/* --http client: AF_UNIX socket first (if present), then TCP candidates
 * (bind address, up non-loopback interfaces, 127.0.0.1 if lo is up), each with a
 * 2 s non-blocking connect.  Prints the body; 0 = 2xx, 1 = other status, 2 = unreachable. */
int  http_client(const char *unix_path, const char *bind_addr, int port, const char *method,
                 const char *path, const char *body, const char *token);
const char *http_param(const http_req_t *r, const char *k);
long http_served(void);

#endif
