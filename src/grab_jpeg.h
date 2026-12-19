/* grab_jpeg.h - encode a yuv frame of aegrab (NV21, grab_yuv) as a JPEG file (GRAB.md section 10).
 *
 * libjpeg-turbo (static, Neon SIMD on the device), baseline JFIF, 4:2:0.  The NV21 planes are
 * handed to the library as raw YCbCr data (jpeg_write_raw_data): no RGB conversion and no
 * chroma resampling, only V/U de-interleaving (and the optional range expansion / half size). */
#ifndef AE_GRAB_JPEG_H
#define AE_GRAB_JPEG_H

#include "grab.h"
#include <stddef.h>
#include <stdint.h>

#define JPEG_QUALITY_DEFAULT 80

enum { JPEG_RANGE_FULL = 0, JPEG_RANGE_LIMITED = 1 };

/* options of `aegrab jpeg` / GET /api/jpeg */
typedef struct {
    int quality;    /* 1..100; <= 0 = JPEG_QUALITY_DEFAULT */
    int scale;      /* 1 = full size, 2 = half width and height (2x2 average); <= 0 = 1 */
    int range;      /* JPEG_RANGE_FULL: samples written as they are (JFIF is full range);
                     * JPEG_RANGE_LIMITED: the frame is video range (Y 16..235, C 16..240), expanded to 0..255 */
} grab_jpeg_opts_t;

/* img: an NV21 frame (kind GRAB_YUV, len = width*height*3/2, width and height even; scale 2 needs
 * multiples of 4).  On 0, *out is a malloc'd JPEG file of *len bytes and *ow x *oh its size;
 * meta gets "q=80 scale=1 range=full y=16..235" (y = smallest / largest luma sample of the frame).
 * Errors: GRAB_E_FORMAT (bad frame or options), GRAB_E_NOMEM; *out stays NULL. */
int grab_jpeg_encode(const grab_img_t *img, const grab_jpeg_opts_t *o, unsigned char **out, size_t *len,
                     uint32_t *ow, uint32_t *oh, char *meta, size_t mn, char *err, size_t n);

/* "full" / "limited" -> JPEG_RANGE_*, -1 = unknown */
int grab_jpeg_range_of(const char *s);
const char *grab_jpeg_range_name(int range);

#endif
