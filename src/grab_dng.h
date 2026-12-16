/* grab_dng.h - wrap a raw Bayer frame of aegrab into a DNG file (Adobe DNG 1.4, readable by
 * Lightroom / Camera Raw, darktable, RawTherapee, LibRaw / rawpy, dcraw ...).
 *
 *   IFD0 = the raw image: CFA (PhotometricInterpretation 32803), 2x2 CFAPattern from the ISP's
 *   Bayer order (RGGB on the device), 16 bit samples, BlackLevel / WhiteLevel, ColorMatrix1,
 *   AsShotNeutral, CalibrationIlluminant1, Make / Model / UniqueCameraModel / Software / DateTime,
 *   plus an Exif IFD (ExposureTime, ISOSpeedRatings, DateTimeOriginal).
 *
 *   compression: none   -> one strip of width*height uint16 (Compression 1)
 *                lj92   -> lossless JPEG (Compression 7, ITU T.81 process 14, predictor 1),
 *                          256x256 tiles (smaller images: one tile), each tile one JPEG with 2 interleaved components
 *                          (the same layout as Adobe's DNG writer; the colour of the left
 *                          neighbour predicts every sample).  Bit exact, typically ~50-60 %.
 *
 * Colour: the ISP's live AWB gains and CCM (/proc/umap/isp) give AsShotNeutral and a
 * ColorMatrix1 consistent with what the video shows (see GRAB.md section 9).  No colour data
 * readable -> the device values of a 5780 K daylight scene are used (marked "isp=default"). */
#ifndef AE_GRAB_DNG_H
#define AE_GRAB_DNG_H

#include "grab.h"
#include <stddef.h>
#include <stdint.h>

#define DNG_TILE            256       /* tile width / height for lj92 (multiple of 16, TIFF rule) */
#define DNG_BLACK_DEFAULT   240       /* measured on the device (GRAB.md section 2) */
#define DNG_WHITE_12BIT     4095
#define DNG_LINES500        16875     /* sensor lines per 0.5 s (AE_DEFAULT_LINES500): 29.63 us per line */

enum { DNG_COMP_NONE = 0, DNG_COMP_LJ92 = 1 };

/* everything that goes into the file besides the pixels */
typedef struct {
    uint32_t width, height;           /* even */
    uint32_t black, white;
    uint8_t  cfa[4];                  /* CFAPattern: 0 = R, 1 = G, 2 = B; RGGB = {0,1,1,2} */
    int      compression;             /* DNG_COMP_* */
    char     make[32], model[48], unique_model[64], software[32];
    char     datetime[20];            /* "YYYY:MM:DD HH:MM:SS" or "" */
    int      has_color;               /* color_matrix / neutral / illuminant valid */
    double   color_matrix[9];         /* XYZ -> camera, row major */
    double   neutral[3];              /* AsShotNeutral */
    int      illuminant;              /* EXIF LightSource code (21 = D65) */
    double   exposure_s;              /* 0 = unknown */
    int      iso;                     /* 0 = unknown */
} dng_info_t;

/* what /proc/umap/isp says at grab time (all optional) */
typedef struct {
    int    have_awb, have_ccm, have_ae, have_bayer;
    double gain[4];                   /* AWB Gain0..3 (R, Gr, Gb, B), 1.0 = 0x100 */
    int    cotemp;                    /* K */
    double ccm[9];                    /* white balanced camera RGB -> linear sRGB, rows sum to ~1 */
    long   iso, line;
    double fps;
    uint8_t cfa[4];
} grab_isp_meta_t;

/* options of `aegrab dng` / GET /api/dng */
typedef struct {
    int compression;                  /* DNG_COMP_* */
    int black;                        /* < 0 = DNG_BLACK_DEFAULT */
    const char *isp_path;             /* NULL = /proc/umap/isp; "" = do not read (defaults) */
} grab_dng_opts_t;

/* Build the whole file in memory.  img: width*height samples, row major.  0 or GRAB_E_FORMAT /
 * GRAB_E_NOMEM (*out = NULL).  Free *out with free(). */
int  dng_build(const dng_info_t *d, const uint16_t *img, unsigned char **out, size_t *len, char *err, size_t n);

/* Parse /proc/umap/isp (path NULL = the real one).  0 = file read (fields have_* individually) */
int  grab_isp_meta_read(const char *path, grab_isp_meta_t *m);
/* dng_info_t of a grabbed raw frame: size, levels, colour from m (or the built-in defaults when
 * m is NULL / implausible), exposure, ISO, time.  Returns a short description for logs:
 * "isp" when the colour came from m, "default" otherwise. */
const char *grab_dng_info(dng_info_t *d, uint32_t w, uint32_t h, const grab_isp_meta_t *m, const grab_dng_opts_t *o, long wall);

/* grab_raw output -> DNG bytes (reads the ISP state through o->isp_path).  meta (optional) gets
 * a one-line description: "lj92 black=240 isp=isp wb=... iso=... exp_us=...". */
int  grab_dng_encode(const grab_img_t *img, const grab_dng_opts_t *o, unsigned char **out, size_t *len,
                     char *meta, size_t mn, char *err, size_t n);

/* lossless JPEG of one w x h block (w even) taken from img (row stride `stride` samples) at
 * (x0, y0); samples beyond iw x ih repeat the last two columns / rows (CFA phase kept).
 * Appends to *buf (grown with realloc).  0 or -1 (out of memory).  Exported for the tests. */
int  dng_lj92_tile(const uint16_t *img, uint32_t iw, uint32_t ih, uint32_t stride, uint32_t x0, uint32_t y0,
                   uint32_t w, uint32_t h, int precision, unsigned char **buf, size_t *len, size_t *cap);

#endif
