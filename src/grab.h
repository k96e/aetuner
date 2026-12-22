/* grab.h - aegrab: grab ONE frame from the running pipeline of robcat, from a second process.
 *
 *   raw: VI Bayer dump of VI dev 0, read from VI channel 19 (found on the device, see GRAB.md), 12 bit packed,
 *        unpacked to 16 bit little endian.  Same frame as the video, before the ISP.
 *   yuv: HI_MPI_VPSS_GetChnFrame of a VPSS channel that already has a user queue
 *        (depth > 0; on this device group 0 channel 3, 1920x1080, depth 8).  Written as
 *        NV21 (Y plane, then interleaved V/U), strides removed.
 *
 * Nothing of robcat's configuration is changed for yuv.  raw temporarily changes the
 * dump attribute of VI dev 0 and the depth of the raw channel, and turns the dump on;
 * the original values are written to a tmpfs state file first and restored afterwards
 * (also after SIGINT/SIGTERM, and by the next run / `aegrab --restore` after kill -9).
 *
 * The MPI calls go through grab_ops_t so the sequence can be unit tested with a mock. */
#ifndef AE_GRAB_H
#define AE_GRAB_H

#include <stddef.h>
#include <stdint.h>

#define GRAB_VERSION "1.3.1"

/* ---- device ABI (libmpi of Hi3519V101 V1.0.4.0, see GRAB.md section 4) ---- */
#define GRAB_VI_DEV          0
#define GRAB_VI_RAW_CHN_MIN  18      /* VIU_MAX_CHN_NUM (2 + 16): first raw channel; VIU_GET_RAW_CHN(0) of the V1.0.5.0 header */
#define GRAB_VI_RAW_CHN      19      /* default of --raw-chn: on the device (V1.0.4.0, linear mode) the dump frames of
                                      * dev 0 are queued on channel 19; 18 and 20 stay empty (aegrab 1.0.2 field test) */
#define GRAB_VI_RAW_CHN_MAX  22      /* GetFrame / SetFrameDepth accept ViChn <= 22 (cmp r0, #0x16) */
#define GRAB_VI_DUMP_SIZE    32      /* VI_DUMP_ATTR_S: ioctl 0x4020492f / 0x80204930 */
#define GRAB_FRAME_SIZE      184     /* VIDEO_FRAME_INFO_S: ReleaseFrame ioctls 0x40b84915 (VI), 0x40b8501f (VPSS).
                                      * The V1.0.5.0 headers say 192: do NOT use them. */
#define GRAB_GUARD           256     /* pattern bytes after the frame struct (overflow detection) */

#define GRAB_PIXFMT_BAYER_12 14      /* PIXEL_FORMAT_RGB_BAYER_12BPP */
#define GRAB_PIXFMT_SP420    23      /* PIXEL_FORMAT_YUV_SEMIPLANAR_420 */
#define GRAB_DUMP_TYPE_RAW   0       /* VI_DUMP_TYPE_RAW */
#define GRAB_DUMP_SEL_PORT   0       /* VI_DUMP_SEL_PORT */

/* VI_DUMP_ATTR_S (32 bytes, size matches the device ioctl) */
typedef struct {
    uint32_t dump_type, pixfmt;
    uint32_t crop_en;
    int32_t  crop_x, crop_y;
    uint32_t crop_w, crop_h;
    uint32_t dump_sel;
} grab_dump_attr_t;

/* The leading fields of VIDEO_FRAME_S (identical in every Hi3519V101 header; the 8 bytes the
 * device struct is shorter than V1.0.5.0 are in the trailing supplement).  Only these are read;
 * the whole 184 bytes go back to Release* untouched. */
typedef struct {
    uint32_t width, height, field, pixfmt, vidfmt, compress;
    uint32_t phy[3], vir[3], stride[3];
    uint32_t hphy[3], hvir[3], hstride[3];
    int16_t  off_top, off_bottom, off_left, off_right;
    uint64_t pts;
    uint32_t timeref;
} grab_frame_lead_t;

typedef union {
    grab_frame_lead_t f;
    unsigned char     b[GRAB_FRAME_SIZE + GRAB_GUARD];
    uint64_t          align;
} grab_frame_t;

/* ---- MPI access (real: aegrab.c, mock: tests/unittest.c) ---- */
typedef struct {
    int   (*vi_get_dump_attr)(int dev, grab_dump_attr_t *a);
    int   (*vi_set_dump_attr)(int dev, const grab_dump_attr_t *a);
    int   (*vi_get_depth)(int chn, uint32_t *d);
    int   (*vi_set_depth)(int chn, uint32_t d);
    int   (*vi_enable_dump)(int dev);
    int   (*vi_disable_dump)(int dev);
    int   (*vi_get_frame)(int chn, void *frame, int ms);
    int   (*vi_release_frame)(int chn, const void *frame);
    int   (*vpss_get_depth)(int grp, int chn, uint32_t *d);
    int   (*vpss_get_frame)(int grp, int chn, void *frame, int ms);
    int   (*vpss_release_frame)(int grp, int chn, const void *frame);
    int   (*cur_pts)(uint64_t *pts);                 /* HI_MPI_SYS_GetCurPts, microseconds */
    void *(*mmap)(uint32_t phy, uint32_t len);       /* HI_MPI_SYS_Mmap (uncached /dev/mem) */
    void  (*munmap)(void *p, uint32_t len);
    int   (*stop_requested)(void);                   /* SIGINT/SIGTERM seen */
    void  (*diag)(const char *why);                  /* optional: print device state (raw timeout, dump still on) */
} grab_ops_t;

enum { GRAB_RAW = 0, GRAB_YUV = 1 };

typedef struct {
    int      kind;          /* GRAB_RAW | GRAB_YUV */
    int      skip;          /* new frames to discard before the one that is kept */
    int      timeout_ms;    /* whole capture */
    int      vpss_grp, vpss_chn;
    const char *state_path; /* raw: tmpfs record of the original VI dump state */
    int      raw_chn;       /* raw: VI channel the dump frames are read from, 18..22; 0 = GRAB_VI_RAW_CHN (19) */
    int      max_age_ms;    /* yuv, 1.3.0: > 0 (and skip 0) = take the newest frame already queued if its pts is at most
                             * this much older than the request (no wait); otherwise wait for a new one as before */
} grab_opts_t;

typedef struct {
    int       kind;
    uint32_t  width, height, stride0, stride1, pixfmt;
    uint64_t  pts, t0;      /* frame pts / pts when the grab started (us) */
    int       skipped;      /* frames discarded (older than t0 + the requested skip) */
    int       queued;       /* 1.3.0: the frame was already queued at t0 (max_age_ms), pts < t0 */
    long      copy_ms;      /* 1.3.0: time spent copying the planes out of MMZ (uncached mapping) */
    unsigned char *data;    /* raw: width*height uint16 LE; yuv: NV21 width*height*3/2 */
    size_t    len;
} grab_img_t;

/* error codes of grab_raw / grab_yuv */
#define GRAB_E_MPI      1   /* an MPI call failed (message has the hex code) */
#define GRAB_E_TIMEOUT  2
#define GRAB_E_FORMAT   3   /* the frame does not look like the expected layout / format */
#define GRAB_E_STOP     4   /* interrupted by a signal */
#define GRAB_E_BUSY     5   /* another aegrab owns the VI dump */
#define GRAB_E_RESTORE  6   /* capture done or not, but the VI dump state could not be restored */
#define GRAB_E_NOMEM    7

int  grab_raw(const grab_ops_t *o, const grab_opts_t *opt, grab_img_t *img, char *err, size_t n);
int  grab_yuv(const grab_ops_t *o, const grab_opts_t *opt, grab_img_t *img, char *err, size_t n);
/* restore a VI dump state left behind by a killed run (state file present).
 * 0 = nothing to do or restored, GRAB_E_BUSY = owner still alive, GRAB_E_RESTORE = failed */
int  grab_restore_stale(const grab_ops_t *o, const char *state_path, char *msg, size_t n);
void grab_img_free(grab_img_t *img);

/* helpers (exported for the unit tests) */
void grab_frame_init(grab_frame_t *fr);
int  grab_frame_guard_ok(const grab_frame_t *fr);
int  grab_check_frame(const grab_frame_t *fr, int kind, char *err, size_t n);
void grab_unpack12(const unsigned char *src, uint32_t stride, uint32_t w, uint32_t h, uint16_t *dst);
int  grab_state_write(const char *path, const grab_dump_attr_t *a, int chn, uint32_t depth, long pid);
int  grab_state_read(const char *path, grab_dump_attr_t *a, int *chn, uint32_t *depth, long *pid);
const char *grab_kind_name(int kind);

#endif
