/* config.c - table driven key=value configuration */
#include "config.h"
#include <stdio.h>
#include <string.h>
#include <stddef.h>

typedef enum { T_INT, T_STR } ktype_t;

typedef struct { const char *name; long val; } kenum_t;

typedef struct {
    const char *key;
    ktype_t type;
    size_t off;
    size_t size;           /* for strings */
    long min, max;
    int allow_keep, allow_auto;
    const kenum_t *enums;  /* optional names */
    const char *help;
} kdesc_t;

static const kenum_t E_AEMODE[] = { { "fixfps", AEM_FIXFPS }, { "slowshutter", AEM_SLOW }, { NULL, 0 } };
static const kenum_t E_AFMODE[] = { { "normal", 0 }, { "auto", 1 }, { NULL, 0 } };
static const kenum_t E_STRAT[]  = { { "highlight", 0 }, { "lowlight", 1 }, { NULL, 0 } };
static const kenum_t E_OPTYPE[] = { { "auto", EOP_AUTO }, { "manual", EOP_MANUAL }, { NULL, 0 } };
static const kenum_t E_IRCUT[]  = { { "day", 0 }, { "night", 1 }, { NULL, 0 } };
static const kenum_t E_ONOFF[]  = { { "off", 0 }, { "on", 1 }, { NULL, 0 } };
static const kenum_t E_ROUTE[]  = { { "auto", RM_AUTO }, { "sdk", RM_SDK }, { "custom", RM_CUSTOM }, { "keep", RM_KEEP }, { NULL, 0 } };

#define I(k, mn, mx, keep, aut, en, h) { #k, T_INT, offsetof(ae_cfg_t, k), 0, mn, mx, keep, aut, en, h }
#define S(k, h) { #k, T_STR, offsetof(ae_cfg_t, k), sizeof(((ae_cfg_t *)0)->k), 0, 0, 0, 0, NULL, h }

static const kdesc_t K[] = {
    I(enable,              0, 1,          0, 0, NULL,     "0 = stop enforcing and restore robcat snapshot"),
    I(exp_min_us,          1, AE_EXP_US_MAX, 1, 0, NULL,  "stAuto.stExpTimeRange.u32Min (us); slowshutter + manual shutter: set to me_exp_us by aetuner"),
    I(exp_max_us,          1, AE_EXP_US_MAX, 1, 0, NULL,  "stAuto.stExpTimeRange.u32Max (us)"),
    I(again_max,           1024, 0x3FFFFF, 1, 0, NULL,    "stAuto.stAGainRange.u32Max (1024 = 1x)"),
    I(dgain_max,           1024, 0x3FFFFF, 1, 0, NULL,    "stAuto.stDGainRange.u32Max"),
    I(ispdgain_max,        1024, 0x40000, 1, 0, NULL,     "stAuto.stISPDGainRange.u32Max"),
    I(sysgain_max,         1024, 0x7FFFFFFF, 1, 1, NULL,  "stAuto.stSysGainRange.u32Max (auto = product)"),
    I(ae_mode,             0, 1,          1, 0, E_AEMODE, "fixfps | slowshutter"),
    I(slow_gain_threshold, 1024, 0x7FFFFFFF, 0, 0, NULL,  "u32GainThreshold used in slowshutter mode (frame ~ E / threshold); manual shutter: SysGain max"),
    I(slow_exp_max_us,     1, AE_EXP_US_MAX, 0, 0, NULL,  "exp_max_us used in slowshutter mode (sensor limit 65533 lines, ~1.94 s)"),
    I(antiflicker_en,      0, 1,          1, 0, NULL,     "stAntiflicker.bEnable"),
    I(antiflicker_freq,    1, 255,        1, 0, NULL,     "stAntiflicker.u8Frequency (Hz)"),
    I(antiflicker_mode,    0, 1,          1, 0, E_AFMODE, "stAntiflicker.enMode normal | auto"),
    I(compensation,        0, 255,        1, 0, NULL,     "u8Compensation (robcat changes it dynamically!)"),
    I(ev_bias,             0, 65535,      1, 0, NULL,     "u16EVBias (robcat changes it dynamically!)"),
    I(speed,               0, 255,        1, 0, NULL,     "u8Speed"),
    I(tolerance,           0, 255,        1, 0, NULL,     "u8Tolerance"),
    I(strategy,            0, 1,          1, 0, E_STRAT,  "enAEStrategyMode highlight | lowlight"),
    I(hist_ratio_slope,    0, 65535,      1, 0, NULL,     "u16HistRatioSlope (robcat sets it per ISO class, see README)"),
    I(max_hist_offset,     0, 255,        1, 0, NULL,     "u8MaxHistOffset (robcat sets it per ISO class)"),
    I(route_mode,          0, 3,          0, 0, E_ROUTE,  "auto | sdk | custom | keep"),
    S(route,                                              "custom route: t:ag:dg:idg;... (max 16 nodes)"),
    I(watch_interval_ms,   100, 60000,    0, 0, NULL,     "poll period"),
    I(settle_delay_s,      0, 600,        0, 0, NULL,     "wait after ISP ready before snapshot"),
    I(restore_on_exit,     0, 1,          0, 0, NULL,     "write snapshot back on SIGTERM/SIGINT"),
    I(http_port,           0, 65535,      0, 0, NULL,     "0 disables HTTP"),
    S(http_token,                                         "if set, required as token=... or X-Token header"),
    S(http_bind,                                          "listen address (default 0.0.0.0)"),
    S(orig_file,                                          "robcat snapshot file (never overwritten)"),
    S(log_file,                                           "empty = stderr; else size-limited file (256KB, .1 rotation)"),
    I(isp_ready_timeout_s, 1, 3600,       0, 0, NULL,     "max wait for ISP to run"),
    I(mock_revert_s,       0, 3600,       0, 0, NULL,     "mock backend: emulate robcat reverting every N s (0 = never)"),
    I(fps_cap,             0, 1,          0, 0, NULL,     "fixfps+antiflicker: keep exposure below one frame (AE can't reach it anyway)"),
    I(hold_ms,             0, 60000,      0, 0, NULL,     "after a write keep verifying until stable this long (robcat stale-Set race)"),
    I(hold_max_ms,         0, 120000,     0, 0, NULL,     "give up holding after this long"),
    S(state_file,                                         "tmpfs run-time state: baseline + values aetuner wrote (this boot)"),
    S(ctl_socket,                                         "local AF_UNIX control socket for --http (empty = none)"),
    I(mock_race,           0, 1000,       0, 0, NULL,     "mock only: revert the next N Sets with an emulated stale robcat Set"),
    I(exp_op,              0, 1,          1, 0, E_OPTYPE, "enOpType auto | manual (manual: the me_* values below)"),
    I(me_exp_us,           1, AE_EXP_US_MAX, 1, 1, NULL,  "stManual.u32ExpTime (us); auto = shutter stays automatic"),
    I(me_again,            1024, 0x3FFFFF, 1, 1, NULL,    "stManual.u32AGain (1024 = 1x); auto = automatic"),
    I(me_dgain,            1024, 0x3FFFFF, 1, 1, NULL,    "stManual.u32DGain; auto = automatic"),
    I(me_ispdgain,         1024, 0x40000, 1, 1, NULL,     "stManual.u32ISPDGain; auto = automatic"),
    I(nr_enable,           0, 1,          1, 0, NULL,     "2D noise reduction bEnable (HI_MPI_ISP_SetNRAttr)"),
    I(nr_thresh,           0, 255,        1, 1, NULL,     "NR strength: number = manual u8Thresh, auto = per-ISO table"),
    I(dpc_dynamic,         0, 1,          1, 0, NULL,     "dynamic defect pixel correction (removes single-pixel stars); static table untouched"),
    I(sharpen_enable,      0, 1,          1, 0, NULL,     "YUV sharpen bEnable (HI_MPI_ISP_SetYuvSharpenAttr)"),
    I(sharpen_texture,     0, 255,        1, 1, NULL,     "YUV sharpen detail strength: number = manual u8TextureSt, auto = per-ISO"),
    I(sharpen_edge,        0, 255,        1, 1, NULL,     "YUV sharpen edge strength: number = manual u8EdgeSt, auto = per-ISO"),
    I(bayer_sharpen_enable, 0, 1,         1, 0, NULL,     "Bayer sharpen bEnable (HI_MPI_ISP_SetBayerSharpenAttr)"),
    I(isp_watch_interval_ms, 500, 60000,  0, 0, NULL,     "poll period of the ISP modules above (their Get is heavier)"),
    I(hcg,                 0, 1,          1, 0, NULL,     "IMX385 high conversion gain (0x3009 bit 4 over I2C): 1 = HCG, 0 = LCG, keep = driver value"),
    I(hcg_check_s,         0, 3600,       0, 0, NULL,     "0 = read 0x3009 back only after aetuner's own writes; n = also re-read every n s"),
    I(hcg_i2c_bus,         0, 15,         0, 0, NULL,     "sensor I2C bus (/dev/i2c-N)"),
    I(hcg_i2c_addr,        0x03, 0x77,    0, 0, NULL,     "sensor 7-bit I2C address (IMX385: 0x1a = 0x34 in 8-bit form)"),
    I(ircut,               0, 1,          1, 0, E_IRCUT,  "IR-CUT filter (GPIO7_7 via /dev/mem): day = filter in, night = filter out, keep = leave it (boot: day)"),
    I(nr3d,                0, 1,          1, 0, E_ONOFF,  "VPSS 3DNR (group 0 bNrEn via /dev/vpss): off | on | keep = leave it (robcat: on)"),
    I(nr3d_check_s,        0, 3600,       0, 0, NULL,     "while nr3d is not keep: re-read bNrEn every n s, write again if changed (0 = only on status reads)"),
};

void cfg_defaults(ae_cfg_t *c)
{
    memset(c, 0, sizeof *c);
    c->enable = 1;
    c->exp_min_us = CFG_KEEP;
    c->exp_max_us = 40000;
    c->again_max = 31744;
    c->dgain_max = 4096;
    c->ispdgain_max = 2048;
    c->sysgain_max = CFG_AUTO;
    c->ae_mode = AEM_FIXFPS;
    c->slow_gain_threshold = 32768;
    c->slow_exp_max_us = 80000;
    c->antiflicker_en = 1;
    c->antiflicker_freq = 50;
    c->antiflicker_mode = CFG_KEEP;   /* robcat uses enMode=1 (auto); see README */
    c->compensation = CFG_KEEP;
    c->ev_bias = CFG_KEEP;
    c->speed = CFG_KEEP;
    c->tolerance = CFG_KEEP;
    c->strategy = CFG_KEEP;
    c->route_mode = RM_AUTO;
    c->watch_interval_ms = 1000;
    c->settle_delay_s = 10;
    c->restore_on_exit = 1;
    c->http_port = 8899;
    strcpy(c->http_bind, "0.0.0.0");
    strcpy(c->orig_file, "/app/config/aetuner.orig");
    c->isp_ready_timeout_s = 120;
    c->mock_revert_s = 0;
    c->fps_cap = 1;
    c->hist_ratio_slope = CFG_KEEP;
    c->max_hist_offset = CFG_KEEP;
    c->hold_ms = 3000;
    c->hold_max_ms = 15000;
    strcpy(c->state_file, "/mnt/ram/aetuner.state");
    strcpy(c->ctl_socket, "/mnt/ram/aetuner.sock");
    c->exp_op = CFG_KEEP;
    c->me_exp_us = c->me_again = c->me_dgain = c->me_ispdgain = CFG_KEEP;
    c->nr_enable = c->nr_thresh = c->dpc_dynamic = CFG_KEEP;
    c->sharpen_enable = c->sharpen_texture = c->sharpen_edge = c->bayer_sharpen_enable = CFG_KEEP;
    c->isp_watch_interval_ms = 3000;
    c->hcg = CFG_KEEP;
    c->hcg_check_s = 0;
    c->hcg_i2c_bus = 0;
    c->hcg_i2c_addr = 0x1a;
    c->ircut = CFG_KEEP;
    c->nr3d = CFG_KEEP;
    c->nr3d_check_s = 5;
}

static const kdesc_t *find(const char *key)
{
    for (size_t i = 0; i < ARRAY_SIZE(K); i++)
        if (!strcmp(K[i].key, key)) return &K[i];
    return NULL;
}

int cfg_is_key(const char *key) { return find(key) != NULL; }
const char *cfg_key_at(int i) { return (i >= 0 && (size_t)i < ARRAY_SIZE(K)) ? K[i].key : NULL; }

int cfg_set(ae_cfg_t *c, const char *key, const char *val, char *err, size_t errlen)
{
    const kdesc_t *d = find(key);
    if (!d) { snprintf(err, errlen, "unknown key '%s'", key); return -1; }
    char *base = (char *)c;
    if (d->type == T_STR) {
        if (strlen(val) >= d->size) { snprintf(err, errlen, "%s: value too long", key); return -1; }
        for (const char *p = val; *p; p++)
            if ((unsigned char)*p < 0x20 || *p == '"' || *p == '\\') { snprintf(err, errlen, "%s: illegal character", key); return -1; }
        strlcpy_s(base + d->off, val, d->size);
        return 0;
    }
    long v;
    if (d->allow_keep && !strcmp(val, "keep")) v = CFG_KEEP;
    else if (d->allow_auto && !strcmp(val, "auto")) v = CFG_AUTO;
    else {
        int found = 0;
        if (d->enums)
            for (const kenum_t *e = d->enums; e->name; e++)
                if (!strcmp(e->name, val)) { v = e->val; found = 1; break; }
        if (!found) {
            if (parse_long(val, &v)) { snprintf(err, errlen, "%s: '%s' is not a valid value", key, val); return -1; }
            if (v < d->min || v > d->max) { snprintf(err, errlen, "%s: %ld out of range [%ld, %ld]", key, v, d->min, d->max); return -1; }
        }
    }
    *(long *)(base + d->off) = v;
    return 0;
}

int cfg_validate(const ae_cfg_t *c, char *err, size_t errlen)
{
    if (c->exp_min_us != CFG_KEEP && c->exp_max_us != CFG_KEEP && c->exp_min_us >= c->exp_max_us) {
        snprintf(err, errlen, "exp_min_us (%ld) must be < exp_max_us (%ld)", c->exp_min_us, c->exp_max_us); return -1;
    }
    if (c->exp_min_us != CFG_KEEP && c->exp_min_us >= c->slow_exp_max_us && c->ae_mode == AEM_SLOW) {
        snprintf(err, errlen, "exp_min_us must be < slow_exp_max_us"); return -1;
    }
    if ((c->sharpen_texture == CFG_AUTO && c->sharpen_edge >= 0) || (c->sharpen_edge == CFG_AUTO && c->sharpen_texture >= 0)) {
        snprintf(err, errlen, "sharpen_texture/sharpen_edge: a number means manual sharpen, 'auto' means automatic - do not mix"); return -1;
    }
    if (c->route_mode == RM_CUSTOM && !c->route[0]) { snprintf(err, errlen, "route_mode=custom needs route="); return -1; }
    if (c->http_port && c->http_port < 1) { snprintf(err, errlen, "bad http_port"); return -1; }
    return 0;
}

int cfg_load(ae_cfg_t *c, const char *path, char *err, size_t errlen)
{
    static char buf[16384];
    long n = read_file(path, buf, sizeof buf);
    if (n < 0) return 1;
    int lineno = 0;
    for (char *line = buf, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        lineno++;
        char *s = str_trim(line);
        if (!*s || *s == '#') continue;
        char *eq = strchr(s, '=');
        if (!eq) { snprintf(err, errlen, "%s:%d: expected key=value", path, lineno); return -1; }
        *eq = 0;
        char *k = str_trim(s), *v = str_trim(eq + 1);
        char e2[160];
        if (cfg_set(c, k, v, e2, sizeof e2)) { snprintf(err, errlen, "%s:%d: %s", path, lineno, e2); return -1; }
    }
    return cfg_validate(c, err, errlen);
}

void cfg_get_text(const ae_cfg_t *c, const char *key, char *out, size_t n)
{
    const kdesc_t *d = find(key);
    if (!d) { out[0] = 0; return; }
    const char *base = (const char *)c;
    if (d->type == T_STR) { strlcpy_s(out, base + d->off, n); return; }
    long v = *(const long *)(base + d->off);
    if (v == CFG_KEEP && d->allow_keep) { strlcpy_s(out, "keep", n); return; }
    if (v == CFG_AUTO && d->allow_auto) { strlcpy_s(out, "auto", n); return; }
    if (d->enums)
        for (const kenum_t *e = d->enums; e->name; e++)
            if (e->val == v) { strlcpy_s(out, e->name, n); return; }
    snprintf(out, n, "%ld", v);
}

int cfg_fmt_value(const char *key, long v, char *out, size_t n)
{
    const kdesc_t *d = find(key);
    if (d && d->enums)
        for (const kenum_t *e = d->enums; e->name; e++)
            if (e->val == v) { strlcpy_s(out, e->name, n); return 1; }
    snprintf(out, n, "%ld", v);
    return 0;
}

void cfg_to_text(const ae_cfg_t *c, sbuf_t *b)
{
    sb_puts(b, "# aetuner configuration (key=value; '#' starts a comment)\n"
               "# keys accept 'keep' where noted = leave robcat's value untouched\n");
    char v[600];
    for (size_t i = 0; i < ARRAY_SIZE(K); i++) {
        cfg_get_text(c, K[i].key, v, sizeof v);
        sb_printf(b, "# %s%s\n%s=%s\n", K[i].help, K[i].allow_keep ? " [keep]" : "", K[i].key, v);
    }
}

int cfg_save(const ae_cfg_t *c, const char *path)
{
    sbuf_t b;
    sb_init(&b);
    cfg_to_text(c, &b);
    int r = b.oom ? -1 : write_file_atomic(path, b.p, b.len);
    sb_free(&b);
    return r;
}

void cfg_to_json(const ae_cfg_t *c, sbuf_t *b)
{
    char v[600];
    sb_puts(b, "{");
    for (size_t i = 0; i < ARRAY_SIZE(K); i++) {
        cfg_get_text(c, K[i].key, v, sizeof v);
        const char *base = (const char *)c;
        int numeric = K[i].type == T_INT && *(const long *)(base + K[i].off) >= 0 &&
                      !(K[i].enums);
        if (!strcmp(K[i].key, "http_token")) { if (v[0]) strcpy(v, "***"); numeric = 0; }
        sb_printf(b, "%s\"%s\":", i ? "," : "", K[i].key);
        if (numeric) sb_puts(b, v);
        else sb_printf(b, "\"%s\"", v);   /* strings validated: no quotes/backslashes/control chars */
    }
    sb_puts(b, "}");
}
