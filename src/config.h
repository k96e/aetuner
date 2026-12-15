/* config.h - aetuner configuration (key=value file, HTTP API uses the same keys) */
#ifndef AE_CONFIG_H
#define AE_CONFIG_H

#include "ae_abi.h"
#include "util.h"

#define CFG_KEEP  (-1L)     /* leave robcat's value untouched */
#define CFG_AUTO  (-2L)     /* derived (sysgain_max = product of the three maxima) */

enum { AEM_FIXFPS = AE_MODE_FIX_FRAME_RATE, AEM_SLOW = AE_MODE_SLOW_SHUTTER };
enum { RM_AUTO = 0, RM_SDK = 1, RM_CUSTOM = 2, RM_KEEP = 3 };
enum { EOP_AUTO = OP_TYPE_AUTO, EOP_MANUAL = OP_TYPE_MANUAL };

typedef struct {
    long enable;
    long exp_min_us, exp_max_us;
    long again_max, dgain_max, ispdgain_max, sysgain_max;
    long ae_mode;
    long slow_gain_threshold, slow_exp_max_us;
    long antiflicker_en, antiflicker_freq, antiflicker_mode;
    long compensation, ev_bias, speed, tolerance, strategy;
    long route_mode;
    char route[512];
    long watch_interval_ms, settle_delay_s, restore_on_exit;
    long http_port;
    char http_token[64];
    char http_bind[32];
    char orig_file[256];
    char log_file[256];
    long isp_ready_timeout_s;
    long mock_revert_s;
    long fps_cap;              /* 1: cap exposure below one frame time in fixfps when antiflicker is on */
    long hist_ratio_slope, max_hist_offset;   /* optional, robcat changes them per ISO class */
    long hold_ms, hold_max_ms; /* after a write: keep verifying until stable for hold_ms (robcat stale-Set race) */
    char state_file[128];      /* tmpfs: baseline + values aetuner wrote this boot */
    char ctl_socket[128];      /* local AF_UNIX control socket (works with lo down); empty = none */
    long mock_race;            /* mock: next N Sets are reverted by an emulated stale robcat Set */
    /* 1.2.0: manual exposure (enOpType + stManual).  me_*: keep | auto (that component stays
     * automatic) | number (that component is fixed; only effective with exp_op=manual) */
    long exp_op;
    long me_exp_us, me_again, me_dgain, me_ispdgain;
    /* 1.2.0: ISP modules (HI_MPI_ISP_*NRAttr / *DPAttr / *YuvSharpenAttr / *BayerSharpenAttr) */
    long nr_enable, nr_thresh;
    long dpc_dynamic;
    long sharpen_enable, sharpen_texture, sharpen_edge;
    long bayer_sharpen_enable;
    long isp_watch_interval_ms;
    /* 1.3.0: IMX385 high conversion gain (sensor register 0x3009 bit 4, written over I2C) */
    long hcg;                  /* keep | 0 | 1 */
    long hcg_check_s;          /* 0 = read back only after own writes; n = also re-read every n s */
    long hcg_i2c_bus, hcg_i2c_addr;
    /* 1.5.0: IR-CUT filter (GPIO7_7, see IRCUT.md) */
    long ircut;                /* keep | 0 = day (filter in) | 1 = night (filter out) */
    /* 1.6.0: VPSS 3DNR (VPSS group 0 bNrEn, see VPSS_3DNR.md) */
    long nr3d;                 /* keep | 0 = off | 1 = on */
    long nr3d_check_s;         /* while nr3d != keep: re-read bNrEn every n s and write it again if changed; 0 = never */
} ae_cfg_t;

/* longest exposure the sensor driver can produce: VMAX is clamped to 0xFFFF lines
 * (libsns_imx385 cmos_slow_framerate_set) and the integration time is at most VMAX-2 */
#define AE_SNS_FULL_LINES_MAX 0xFFFFu
#define AE_SNS_MAX_INT_LINES  (AE_SNS_FULL_LINES_MAX - 2u)
#define AE_EXP_US_MAX         2000000L     /* config limit; the target clamps to the sensor limit */

void cfg_defaults(ae_cfg_t *c);
/* set one key; returns 0 or -1 with message in err */
int  cfg_set(ae_cfg_t *c, const char *key, const char *val, char *err, size_t errlen);
/* cross-field validation; returns 0 or -1 */
int  cfg_validate(const ae_cfg_t *c, char *err, size_t errlen);
/* load file (missing file = defaults, returns 1); 0 ok; -1 parse error */
int  cfg_load(ae_cfg_t *c, const char *path, char *err, size_t errlen);
int  cfg_save(const ae_cfg_t *c, const char *path);
void cfg_to_text(const ae_cfg_t *c, sbuf_t *b);
void cfg_to_json(const ae_cfg_t *c, sbuf_t *b);
/* value of one key as text ("keep", "auto", enum name or number) */
void cfg_get_text(const ae_cfg_t *c, const char *key, char *out, size_t n);
int  cfg_is_key(const char *key);
/* format a raw value of an integer key in configuration terms: its enum name if it has one
 * (ae_mode 1 -> "fixfps"), else the number.  Returns 1 when out is a name, 0 for a number */
int  cfg_fmt_value(const char *key, long v, char *out, size_t n);
const char *cfg_key_at(int i);

#endif
