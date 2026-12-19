/* grab_srv.h - `aegrab serve`: a small HTTP server that grabs one frame per request.
 *
 *   GET|POST /api/raw      grab_raw  -> 200 application/octet-stream, width*height uint16 LE (12 bit values)
 *   GET|POST /api/yuv      grab_yuv  -> 200 application/octet-stream, NV21
 *   GET|POST /api/dng      grab_raw + grab_dng_encode -> 200 image/x-adobe-dng (compress=0|1, black=N)
 *   GET      /api/status   counters, last result, defaults (JSON)
 *   POST     /api/restore  grab_restore_stale (JSON)
 *
 * Frame metadata goes in X-Frame-* response headers; errors are JSON {"ok":false,...}.
 * Requests are served one at a time (a grab blocks the loop; queued connections wait in the
 * listen backlog), so two grabs never overlap.  No web page.  See GRAB.md section 8. */
#ifndef AE_GRAB_SRV_H
#define AE_GRAB_SRV_H

#include "grab.h"
#include "grab_dng.h"
#include "grab_jpeg.h"

#define GRAB_SRV_PORT         8898
#define GRAB_SRV_RQMAX        8192     /* request head + body */
#define GRAB_SRV_RECV_MS      5000     /* the whole request must arrive within this */
#define GRAB_SRV_SEND_MS      60000    /* the whole response must be sent within this */
#define GRAB_SRV_TIMEOUT_MAX  120000   /* largest timeout_ms a request may ask for */
#define GRAB_SRV_DNG          2        /* "kind" of /api/dng (a raw grab, answered as DNG) */
#define GRAB_SRV_JPEG         3        /* "kind" of /api/jpeg (a yuv grab, answered as JPEG; 1.3.0) */

typedef struct {
    const grab_ops_t *ops;
    const char *token;          /* NULL / "" = no token; else X-Token header or token= parameter */
    grab_opts_t def;            /* defaults: skip (-1 = per kind), timeout_ms, vpss, raw_chn, state_path */
    grab_dng_opts_t dng;        /* defaults of /api/dng (init: uncompressed, black DNG_BLACK_DEFAULT, /proc/umap/isp) */
    grab_jpeg_opts_t jpeg;      /* defaults of /api/jpeg (init: quality JPEG_QUALITY_DEFAULT, scale 1, full range) */
    /* counters / last result (for /api/status) */
    long long start_ms;
    long requests, grabs_ok, grabs_failed;
    int  last_kind, last_rc;    /* last_kind -1 = no grab yet; GRAB_SRV_DNG / GRAB_SRV_JPEG = a dng / jpeg request */
    long last_wall;
    long long last_wait_ms;
    uint64_t last_pts;
    uint32_t last_w, last_h;
    char last_err[512];
} grab_srv_t;

void grab_srv_init(grab_srv_t *s, const grab_ops_t *ops, const grab_opts_t *def, const char *token);
int  grab_srv_listen(const char *bind_addr, int port);      /* listening TCP socket or -1 (errno) */
/* read one request from fd, answer it, close fd */
void grab_srv_handle(grab_srv_t *s, int fd);
/* accept loop until ops->stop_requested(); returns 0 */
int  grab_srv_run(grab_srv_t *s, int lfd);
/* HTTP status for a grab_raw / grab_yuv / grab_restore_stale error code */
int  grab_srv_status_of(int rc);

#endif
