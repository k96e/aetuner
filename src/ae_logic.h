/* ae_logic.h - target generation, validation and diffing (backend independent) */
#ifndef AE_LOGIC_H
#define AE_LOGIC_H

#include "ae_abi.h"
#include "config.h"

/* controlled-field bits */
enum {
    TF_EXP_MAX   = 1u << 0,  TF_EXP_MIN  = 1u << 1,
    TF_AG_MAX    = 1u << 2,  TF_DG_MAX   = 1u << 3,
    TF_IDG_MAX   = 1u << 4,  TF_SG_MAX   = 1u << 5,
    TF_GAIN_TH   = 1u << 6,  TF_AE_MODE  = 1u << 7,
    TF_AF_EN     = 1u << 8,  TF_AF_FREQ  = 1u << 9,
    TF_AF_MODE   = 1u << 10, TF_COMP     = 1u << 11,
    TF_EVBIAS    = 1u << 12, TF_SPEED    = 1u << 13,
    TF_TOL       = 1u << 14, TF_STRATEGY = 1u << 15,
    TF_REX_VALID = 1u << 16,
    TF_HIST_SLOPE = 1u << 17, TF_MAX_HIST_OFS = 1u << 18,
    TF_NBITS     = 19,
    TF_ALL       = (1u << 19) - 1
};

/* generic per-field access (table in ae_logic.c) */
const char *ae_field_name(unsigned bit);
HI_U32 ae_field_get(const ISP_EXPOSURE_ATTR_S *e, unsigned bit);
void   ae_field_set(ISP_EXPOSURE_ATTR_S *e, unsigned bit, HI_U32 v);

typedef struct {
    ISP_EXPOSURE_ATTR_S exp;
    ISP_AE_ROUTE_EX_S   rex;
    ISP_AE_ROUTE_S      route;
    long  taken_at;       /* wall clock */
    int   valid;
    char  source[16];     /* "live" | "file" */
} ae_snapshot_t;

typedef struct {
    unsigned mask;
    HI_U32 exp_max, exp_min, ag_max, dg_max, idg_max, sg_max, gain_th;
    HI_U32 ae_mode, af_en, af_freq, af_mode, comp, evbias, speed, tol, strategy, rex_valid;
    HI_U32 hist_slope, max_hist_ofs;
    HI_U32 exp_eff;                 /* shutter limit (us) the AE can really reach with this target */
    int    route_ctl;               /* 1: route below is enforced */
    ISP_AE_ROUTE_EX_S route;
    HI_U32 exp_max_req;             /* what the config asked for (before antiflicker/fps adjust) */
    char   note[600];               /* human readable adjustments */
} ae_target_t;

/* Build the target from config + robcat snapshot + nominal fps (x100) and Lines500ms
 * (both from Query in fixfps mode; 0 = unknown -> 2500 / AE_DEFAULT_LINES500). */
int  ae_build_target(const ae_cfg_t *cfg, const ae_snapshot_t *orig, HI_U32 fps_x100, HI_U32 lines500,
                     ae_target_t *t, char *err, size_t n);
/* Target that puts `mask` fields (and the route if route_ctl) back to the snapshot values. */
void ae_target_restore(const ae_snapshot_t *orig, unsigned mask, int route_ctl, ae_target_t *t);
/* Copy the controlled fields of t into e (Get -> modify -> Set). */
void ae_apply_exp(ISP_EXPOSURE_ATTR_S *e, const ae_target_t *t);
/* Number of controlled fields where cur differs from t; desc gets "name old->new, ..." */
int  ae_exp_diff(const ISP_EXPOSURE_ATTR_S *cur, const ae_target_t *t, char *desc, size_t n);
/* 0 if identical in the fields MPI stores (num + num nodes); desc optional */
int  ae_route_diff(const ISP_AE_ROUTE_EX_S *a, const ISP_AE_ROUTE_EX_S *b);

/* Mirrors every check of HI_MPI_ISP_SetExposureAttr (lib_hiae 1a028) + invariants. */
int  ae_validate_exp(const ISP_EXPOSURE_ATTR_S *e, char *err, size_t n);
/* Mirrors ISP_RouteExCheck (lib_hiae 1e4e4), DC-iris / P-iris rules. */
int  ae_validate_route_ex(const ISP_AE_ROUTE_EX_S *r, int piris, int fnoex_valid, char *err, size_t n);
/* ABI tripwire on values read back from the device. */
int  ae_sanity_exp(const ISP_EXPOSURE_ATTR_S *e, char *err, size_t n);
int  ae_sanity_route_ex(const ISP_AE_ROUTE_EX_S *r, char *err, size_t n);

/* "t:ag:dg:idg[:fno[:fnolin]];..." ; iris fields default to orig node 0 */
int  ae_parse_route(const char *s, const ISP_AE_ROUTE_EX_S *orig, ISP_AE_ROUTE_EX_S *out, char *err, size_t n);
void ae_route_to_str(const ISP_AE_ROUTE_EX_S *r, char *buf, size_t n);
/* auto (shutter-priority) route as in handoff 5.3 */
void ae_route_auto(HI_U32 exp_min, HI_U32 exp_max, HI_U32 ag, HI_U32 dg, HI_U32 idg,
                   const ISP_AE_ROUTE_EX_S *orig, ISP_AE_ROUTE_EX_S *out);
/* Antiflicker (see ABI_CHECK 2.5).  The AE lib converts ExpTimeRange.Max to WHOLE lines
 * (floor(us*Lines500/500000)) and keeps k = floor(lines*f/Lines500) half-periods.
 * Programming exactly k*T therefore loses a period (30000 us = 1013 lines < 3*337.8).
 * Returns the value to program: k*T + AE_AF_MARGIN_LINES lines, back in us (ceil);
 * *eff = k*T, the limit the AE will really use.  fixfps+fps_cap: k*T + margin must
 * stay below one frame (sensor max = VMAX-2 lines). */
#define AE_AF_MARGIN_LINES 2
#define AE_DEFAULT_LINES500 16875
HI_U32 ae_af_quantize(HI_U32 exp_us, HI_U32 freq, HI_U32 fps_x100, HI_U32 lines500, int fixfps, int fps_cap,
                      HI_U32 *eff, char *why, size_t n);
/* model of the AE library: effective shutter limit for a programmed ExpTimeRange.Max */
HI_U32 ae_af_effective(HI_U32 range_max_us, HI_U32 freq, HI_U32 lines500);

/* values aetuner has written during this boot (persisted in tmpfs, see state_file) */
#define AE_HIST_VALS   16
#define AE_HIST_ROUTES 8
typedef struct {
    unsigned n[TF_NBITS];
    HI_U32   v[TF_NBITS][AE_HIST_VALS];
    unsigned nr;
    ISP_AE_ROUTE_EX_S r[AE_HIST_ROUTES];
} ae_history_t;
/* masked fields (+ route if route_ctl) whose value differs from robcat's (orig may be NULL) */
void ae_hist_add(ae_history_t *h, const ae_target_t *t, const ae_snapshot_t *orig);
int  ae_hist_has(const ae_history_t *h, unsigned bit, HI_U32 v);
int  ae_hist_has_route(const ae_history_t *h, const ISP_AE_ROUTE_EX_S *r);
/* Start-up baseline: a live value that aetuner itself wrote earlier in this boot (it is
 * in the history) and that differs from ref is pollution -> take ref's value.
 * Returns the number of corrected items; desc lists them. */
int  ae_resolve_baseline(const ae_snapshot_t *live, const ae_snapshot_t *ref, const ae_history_t *h,
                         ae_snapshot_t *out, char *desc, size_t n);
/* tmpfs state = baseline + history.  load: 0 ok, 1 missing, -1 corrupt */
int  ae_state_save(const char *path, const ae_snapshot_t *baseline, const ae_history_t *h);
int  ae_state_load(const char *path, ae_snapshot_t *baseline, ae_history_t *h, char *err, size_t n);

/* snapshot (de)serialisation: exact hex of the structs + readable summary */
int  ae_snapshot_save(const ae_snapshot_t *s, const char *path, const char *backend);
int  ae_snapshot_load(ae_snapshot_t *s, const char *path, char *err, size_t n);

/* JSON helpers */
#include "util.h"
void ae_exp_to_json(const ISP_EXPOSURE_ATTR_S *e, sbuf_t *b);
void ae_rex_to_json(const ISP_AE_ROUTE_EX_S *r, sbuf_t *b);
void ae_route_to_json(const ISP_AE_ROUTE_S *r, sbuf_t *b);
void ae_query_to_json(const ISP_EXP_INFO_S *q, sbuf_t *b);
void ae_target_to_json(const ae_target_t *t, sbuf_t *b);
/* key=value text dump (aeprobe) */
void ae_exp_to_text(const ISP_EXPOSURE_ATTR_S *e, sbuf_t *b, const char *prefix);

#endif
