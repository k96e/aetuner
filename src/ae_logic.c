/* ae_logic.c - target generation, MPI-equivalent validation, diffing, snapshot IO */
#include "ae_logic.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stddef.h>
#include <stdarg.h>

typedef unsigned long long u64;

#define ERR(...) do { if (err && n) snprintf(err, n, __VA_ARGS__); return -1; } while (0)

/* ------------------------------------------------------------------------ */
HI_U32 ae_af_quantize(HI_U32 exp_us, HI_U32 freq, HI_U32 fps_x100, HI_U32 lines500, int fixfps, int fps_cap,
                      HI_U32 *eff, char *why, size_t n)
{
    if (why && n) why[0] = 0;
    if (eff) *eff = exp_us;
    if (!freq) return exp_us;
    u64 k = (u64)exp_us * 2u * freq / 1000000u;            /* whole flicker half-periods requested */
    if (k == 0) return exp_us;                               /* shorter than 1/(2f): AE does not quantise */
    double L = lines500 ? (double)lines500 : (double)AE_DEFAULT_LINES500;
    double per = L / freq;                                   /* lines per half-period (L lines per 0.5 s) */
    if (fixfps && fps_cap && fps_x100 > 0) {
        double max_lines = L * 200.0 / fps_x100 - 2.0;       /* sensor max = VMAX - 2 */
        while (k > 1 && k * per + AE_AF_MARGIN_LINES > max_lines) k--;
    }
    HI_U32 e = (HI_U32)(k * 1000000ull / (2u * freq));
    double lines = k * per + AE_AF_MARGIN_LINES;
    HI_U32 out = (HI_U32)(lines * 500000.0 / L + 0.999999);
    if (eff) *eff = e;
    if (why && n && (out != exp_us || e != exp_us))
        snprintf(why, n, "exp_max %u->%u us = %llu x %u us + %d lines (antiflicker %uHz, Lines500ms %.0f%s); AE limit %u us",
                 exp_us, out, k, (unsigned)(1000000u / (2u * freq)), AE_AF_MARGIN_LINES, freq, L,
                 (fixfps && fps_cap && fps_x100) ? ", below one frame" : "", e);
    return out;
}

HI_U32 ae_af_effective(HI_U32 range_max_us, HI_U32 freq, HI_U32 lines500)
{
    if (!freq) return range_max_us;
    u64 L = lines500 ? lines500 : AE_DEFAULT_LINES500;
    /* lib_hiae AeCalcAntiflicker2 (re/evidence/dis_AeCalcAntiflicker2.isra.4.txt), x in 1/256 lines:
     *   if (x < L*4864/(20*f)) return x;          below 0.95 half-period: not quantised
     *   k = x*f/(256*L); if (!k) k = 1;           floor to whole half-periods
     *   return k*256*L/f;
     * x arrives already floored to whole lines (device: 30000 us -> 1013 lines -> k = 2) */
    u64 lines = (u64)range_max_us * L / 500000u;
    if (lines * 256u < L * 4864u / (20u * freq)) return range_max_us;
    u64 k = lines * freq / L;
    if (k == 0) k = 1;
    return (HI_U32)(k * 1000000ull / (2u * freq));
}

HI_U32 ae_sensor_max_exp_us(HI_U32 lines500)
{
    u64 L = lines500 ? lines500 : AE_DEFAULT_LINES500;
    return (HI_U32)((u64)AE_SNS_MAX_INT_LINES * 500000u / L);
}

static void note_add(ae_target_t *t, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void note_add(ae_target_t *t, const char *fmt, ...)
{
    size_t l = strlen(t->note);
    if (l + 3 >= sizeof t->note) return;
    if (l) { strcpy(t->note + l, "; "); l += 2; }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t->note + l, sizeof t->note - l, fmt, ap);
    va_end(ap);
}

void ae_route_auto(HI_U32 exp_min, HI_U32 exp_max, HI_U32 ag, HI_U32 dg, HI_U32 idg,
                   const ISP_AE_ROUTE_EX_S *orig, ISP_AE_ROUTE_EX_S *out)
{
    HI_U32 nodes[5][4] = {
        { exp_min, 1024, 1024, 1024 },
        { exp_max, 1024, 1024, 1024 },
        { exp_max, ag,   1024, 1024 },
        { exp_max, ag,   dg,   1024 },
        { exp_max, ag,   dg,   idg  },
    };
    memset(out, 0, sizeof *out);
    unsigned k = 0;
    for (unsigned i = 0; i < 5; i++) {
        if (i == 0 && exp_min >= exp_max) continue;
        if (k && !memcmp(&out->astRouteExNode[k - 1], nodes[i], sizeof nodes[i])) continue;
        ISP_AE_ROUTE_EX_NODE_S *d = &out->astRouteExNode[k];
        d->u32IntTime = nodes[i][0];
        d->u32Again = nodes[i][1];
        d->u32Dgain = nodes[i][2];
        d->u32IspDgain = nodes[i][3];
        /* iris fields are copied from robcat's route (handoff 5.3) */
        if (orig && orig->u32TotalNum > 0 && orig->u32TotalNum <= ISP_AE_ROUTE_EX_MAX_NODES) {
            unsigned j = k < orig->u32TotalNum ? k : orig->u32TotalNum - 1;
            d->enIrisFNO = orig->astRouteExNode[j].enIrisFNO;
            d->u32IrisFNOLin = orig->astRouteExNode[j].u32IrisFNOLin;
        } else {
            d->enIrisFNO = ISP_IRIS_F_NO_1_0;
            d->u32IrisFNOLin = 1024;
        }
        k++;
    }
    out->u32TotalNum = k;
}

int ae_parse_route(const char *s, const ISP_AE_ROUTE_EX_S *orig, ISP_AE_ROUTE_EX_S *out, char *err, size_t n)
{
    char buf[600];
    if (strlen(s) >= sizeof buf) ERR("route string too long");
    strcpy(buf, s);
    memset(out, 0, sizeof *out);
    unsigned k = 0;
    char *save = NULL;
    for (char *tok = strtok_r(buf, ";", &save); tok; tok = strtok_r(NULL, ";", &save)) {
        tok = str_trim(tok);
        if (!*tok) continue;
        if (k >= ISP_AE_ROUTE_EX_MAX_NODES) ERR("route: more than %d nodes", ISP_AE_ROUTE_EX_MAX_NODES);
        unsigned long v[6];
        int cnt = 0;
        char *s2 = NULL;
        for (char *f = strtok_r(tok, ":", &s2); f; f = strtok_r(NULL, ":", &s2)) {
            if (cnt >= 6) ERR("route node %u: too many fields", k);
            if (parse_ulong(str_trim(f), &v[cnt]) || v[cnt] > 0xFFFFFFFFul) ERR("route node %u: bad number '%s'", k, f);
            cnt++;
        }
        if (cnt < 4) ERR("route node %u: need t:ag:dg:idg", k);
        ISP_AE_ROUTE_EX_NODE_S *d = &out->astRouteExNode[k];
        d->u32IntTime = (HI_U32)v[0];
        d->u32Again = (HI_U32)v[1];
        d->u32Dgain = (HI_U32)v[2];
        d->u32IspDgain = (HI_U32)v[3];
        if (cnt >= 5) d->enIrisFNO = (ISP_IRIS_F_NO_E)v[4];
        else if (orig && orig->u32TotalNum) d->enIrisFNO = orig->astRouteExNode[0].enIrisFNO;
        else d->enIrisFNO = ISP_IRIS_F_NO_1_0;
        if (cnt >= 6) d->u32IrisFNOLin = (HI_U32)v[5];
        else if (orig && orig->u32TotalNum) d->u32IrisFNOLin = orig->astRouteExNode[0].u32IrisFNOLin;
        else d->u32IrisFNOLin = 1024;
        k++;
    }
    if (!k) ERR("route: no nodes");
    out->u32TotalNum = k;
    return 0;
}

void ae_route_to_str(const ISP_AE_ROUTE_EX_S *r, char *buf, size_t n)
{
    size_t o = 0;
    buf[0] = 0;
    unsigned num = r->u32TotalNum > ISP_AE_ROUTE_EX_MAX_NODES ? ISP_AE_ROUTE_EX_MAX_NODES : r->u32TotalNum;
    for (unsigned i = 0; i < num && o + 1 < n; i++) {
        const ISP_AE_ROUTE_EX_NODE_S *d = &r->astRouteExNode[i];
        int w = snprintf(buf + o, n - o, "%s%u:%u:%u:%u", i ? ";" : "", d->u32IntTime, d->u32Again, d->u32Dgain, d->u32IspDgain);
        if (w < 0) break;
        o += (size_t)w;
    }
}

/* ------------------------------------------------------------------------ */
int ae_validate_exp(const ISP_EXPOSURE_ATTR_S *e, char *err, size_t n)
{
    const ISP_AE_ATTR_S *a = &e->stAuto;
    /* order and messages follow HI_MPI_ISP_SetExposureAttr */
    if ((HI_U32)e->bByPass > 1) ERR("Invalid AE bByPass input!");
    if ((HI_U32)e->bHistStatAdjust > 1) ERR("Invalid AE HistStatAdjust input!");
    if ((HI_U32)e->bAERouteExValid > 1) ERR("Invalid bAERouteExValid input!");
    if ((HI_U32)e->enOpType > 1) ERR("Invalid exposure type!");
    if (e->u8AERunInterval == 0) ERR("AE run interval must larger than 0!");
    if ((HI_U32)a->enAEMode > 1) ERR("Invalid AE mode!");
    if ((HI_U32)a->enAEStrategyMode > 1) ERR("Invalid AE strategy mode!");
    if (a->stExpTimeRange.u32Max < a->stExpTimeRange.u32Min) ERR("ExpTimeMax should not be less than ExpTimeMin!");
    if (a->stAGainRange.u32Max < a->stAGainRange.u32Min) ERR("AGainMax should not be less than AGainMin!");
    if (a->stAGainRange.u32Min < 0x400 || a->stAGainRange.u32Max < 0x400) ERR("AGainMax/AGainMin should not be less than 0x400!");
    if (a->stDGainRange.u32Max < a->stDGainRange.u32Min) ERR("DGainMax should not be less than DGainMin!");
    if (a->stDGainRange.u32Min < 0x400 || a->stDGainRange.u32Max < 0x400) ERR("DGainMax/DGainMin should not be less than 0x400!");
    if (a->stISPDGainRange.u32Max < a->stISPDGainRange.u32Min) ERR("ISPDGainMax should not be less than ISPDGainMin!");
    if (a->stISPDGainRange.u32Min < 0x400 || a->stISPDGainRange.u32Max < 0x400) ERR("ISPDGainMax/ISPDGainMin should not be less than 0x400!");
    if (a->stSysGainRange.u32Max < a->stSysGainRange.u32Min) ERR("SysGainMax should not be less than SysGainMin!");
    if (a->stSysGainRange.u32Min < 0x400 || a->stSysGainRange.u32Max < 0x400) ERR("SysGainMax/SysGainMin should not be less than 0x400!");
    if (a->u32GainThreshold < 0x400) ERR("Gain threshold for Slow Shutter Mode should not be less than 0x400!");
    if ((HI_U32)a->stAntiflicker.bEnable > 1) ERR("Invalid anti flicker bEnable input!");
    if ((HI_U32)a->stAntiflicker.enMode > 1) ERR("Invalid anti flicker mode input!");
    if ((HI_U32)a->stSubflicker.bEnable > 1) ERR("Invalid AE Subflicker Enable input!");
    if (a->stSubflicker.u8LumaDiff > 100) ERR("Subflicker u8LumaDiff should not be larger than 0x64!");
    if ((HI_U32)a->bManualExpValue > 1) ERR("Invalid AE bManualExpValue input!");
    if (a->u32ExpValue == 0) ERR("u32ExpValue must larger than 0!");
    for (int r = 0; r < AE_ZONE_ROW; r++)
        for (int c = 0; c < AE_ZONE_COLUMN; c++)
            if (a->au8Weight[r][c] > 15) ERR("au8Weight[%d][%d] should not be larger than 0xF!", r, c);
    if ((HI_U32)a->enFSWDRMode > 2) ERR("Invalid AE FSWDR mode input!");
    if ((HI_U32)a->bWDRQuick > 1) ERR("Invalid AE bWDRQuick input!");
    /* aetuner invariants (not enforced by MPI): */
    if (a->stExpTimeRange.u32Max == 0) ERR("ExpTimeMax must be > 0");
    if ((HI_U32)e->stManual.enExpTimeOpType > 1 || (HI_U32)e->stManual.enAGainOpType > 1 ||
        (HI_U32)e->stManual.enDGainOpType > 1 || (HI_U32)e->stManual.enISPDGainOpType > 1) ERR("stManual op type out of range");
    return 0;
}

int ae_sanity_exp(const ISP_EXPOSURE_ATTR_S *e, char *err, size_t n)
{
    char e2[160];
    if (ae_validate_exp(e, e2, sizeof e2)) ERR("value read back fails MPI checks (%s) - ABI mismatch?", e2);
    const ISP_AE_ATTR_S *a = &e->stAuto;
    if (a->stExpTimeRange.u32Max > 10000000u) ERR("ExpTimeRange.Max=%u implausible - ABI mismatch?", a->stExpTimeRange.u32Max);
    if (a->stAntiflicker.u8Frequency > 200) ERR("antiflicker freq=%u implausible", a->stAntiflicker.u8Frequency);
    if (a->stAGainRange.u32Max > 0x3FFFFF * 16u) ERR("AGain max=%u implausible", a->stAGainRange.u32Max);
    return 0;
}

static u64 node_exposure(const ISP_AE_ROUTE_EX_NODE_S *d, u64 *sg)
{
    u64 t = (u64)d->u32Dgain * d->u32Again;
    u64 g = (t * d->u32IspDgain) >> 20;   /* lib: umull/mla then lsr #20 */
    if (sg) *sg = g;
    return g * d->u32IntTime;
}

int ae_validate_route_ex(const ISP_AE_ROUTE_EX_S *r, int piris, int fnoex_valid, char *err, size_t n)
{
    if (r->u32TotalNum > ISP_AE_ROUTE_EX_MAX_NODES) ERR("Error! The route_ex node number %u is larger than 16!", r->u32TotalNum);
    for (unsigned i = 0; i < r->u32TotalNum; i++) {
        const ISP_AE_ROUTE_EX_NODE_S *d = &r->astRouteExNode[i];
        if (d->u32IntTime < 1) ERR("node %u: IntTime should not be less than 1", i);
        if (d->u32Again < 0x400) ERR("node %u: Again should not be less than 0x400", i);
        if (d->u32Again > 0x3FFFFF) ERR("node %u: Again should not be larger than 0x3FFFFF", i);
        if (d->u32Dgain < 0x400) ERR("node %u: Dgain should not be less than 0x400", i);
        if (d->u32Dgain > 0x3FFFFF) ERR("node %u: Dgain should not be larger than 0x3FFFFF", i);
        if (d->u32IspDgain < 0x400) ERR("node %u: IspDgain should not be less than 0x400", i);
        if (d->u32IspDgain > 0x40000) ERR("node %u: IspDgain should not be larger than 0x40000", i);
        if (piris) {
            if ((HI_U32)d->enIrisFNO > ISP_IRIS_F_NO_1_0) ERR("node %u: IrisFNO > F1.0", i);
            if (fnoex_valid && (d->u32IrisFNOLin < 1 || d->u32IrisFNOLin > 1024)) ERR("node %u: IrisFNOLin range is [1, 1024]", i);
        }
        u64 sg, ex = node_exposure(d, &sg);
        if (sg > 0xFFFFFFFFull) ERR("node %u: equivalent SysGain larger than 0xFFFFFFFF", i);
        if (piris ? ex > 0x1FFFFFFFFFFFFFull : (ex >> 63)) ERR("node %u: exposure too large", i);
    }
    for (unsigned i = 0; i + 1 < r->u32TotalNum; i++) {
        const ISP_AE_ROUTE_EX_NODE_S *a = &r->astRouteExNode[i], *b = &r->astRouteExNode[i + 1];
        u64 ea = node_exposure(a, NULL), eb = node_exposure(b, NULL);
        if (ea > eb) ERR("Error! The route_ex node[%u]'s mutiply is larger than node[%u]!", i, i + 1);
        int changed = (a->u32IntTime != b->u32IntTime) + (a->u32Again != b->u32Again) +
                      (a->u32Dgain != b->u32Dgain) + (a->u32IspDgain != b->u32IspDgain) +
                      (piris ? (a->enIrisFNO != b->enIrisFNO) : 0);
        if (changed > 1 && ea != eb) ERR("Error! The route_ex node[%u]&node[%u]'s param is illegal! (only one parameter may change between nodes)", i, i + 1);
    }
    return 0;
}

int ae_sanity_route_ex(const ISP_AE_ROUTE_EX_S *r, char *err, size_t n)
{
    char e2[200];
    if (r->u32TotalNum > ISP_AE_ROUTE_EX_MAX_NODES) ERR("route_ex num=%u > 16 - ABI mismatch?", r->u32TotalNum);
    if (ae_validate_route_ex(r, 0, 0, e2, sizeof e2)) ERR("route_ex read back fails checks (%s)", e2);
    return 0;
}

/* ------------------------------------------------------------------------ */
#define CTL(bit, field, val) do { t->mask |= (bit); t->field = (HI_U32)(val); } while (0)

int ae_build_target(const ae_cfg_t *cfg, const ae_snapshot_t *orig, HI_U32 fps_x100, HI_U32 lines500,
                    ae_target_t *t, char *err, size_t n)
{
    return ae_build_target_ex(cfg, orig, fps_x100, lines500, 0, t, err, n);
}

int ae_build_target_ex(const ae_cfg_t *cfg, const ae_snapshot_t *orig, HI_U32 fps_x100, HI_U32 lines500,
                       unsigned touched, ae_target_t *t, char *err, size_t n)
{
    const ISP_AE_ATTR_S *o = &orig->exp.stAuto;
    memset(t, 0, sizeof *t);

    HI_U32 ae_mode = cfg->ae_mode == CFG_KEEP ? (HI_U32)o->enAEMode : (HI_U32)cfg->ae_mode;
    int slow = ae_mode == AE_MODE_SLOW_SHUTTER;
    if (cfg->ae_mode != CFG_KEEP) {
        CTL(TF_AE_MODE, ae_mode, ae_mode);
        CTL(TF_GAIN_TH, gain_th, slow ? (HI_U32)cfg->slow_gain_threshold : o->u32GainThreshold);
    }
    t->ae_mode = ae_mode;

    HI_U32 af_en = cfg->antiflicker_en == CFG_KEEP ? (HI_U32)o->stAntiflicker.bEnable : (HI_U32)cfg->antiflicker_en;
    HI_U32 af_freq = cfg->antiflicker_freq == CFG_KEEP ? o->stAntiflicker.u8Frequency : (HI_U32)cfg->antiflicker_freq;
    HI_U32 af_mode = cfg->antiflicker_mode == CFG_KEEP ? (HI_U32)o->stAntiflicker.enMode : (HI_U32)cfg->antiflicker_mode;
    if (cfg->antiflicker_en != CFG_KEEP) CTL(TF_AF_EN, af_en, af_en);
    if (cfg->antiflicker_freq != CFG_KEEP) CTL(TF_AF_FREQ, af_freq, af_freq);
    if (cfg->antiflicker_mode != CFG_KEEP) CTL(TF_AF_MODE, af_mode, af_mode);
    t->af_en = af_en; t->af_freq = af_freq; t->af_mode = af_mode;

    /* exposure time range */
    int exp_ctl = slow ? 1 : cfg->exp_max_us != CFG_KEEP;
    HI_U32 req = slow ? (HI_U32)cfg->slow_exp_max_us
                      : (cfg->exp_max_us == CFG_KEEP ? o->stExpTimeRange.u32Max : (HI_U32)cfg->exp_max_us);
    HI_U32 emax = req, eff = req;
    if (exp_ctl && af_en)
        emax = ae_af_quantize(req, af_freq, fps_x100, lines500, !slow, (int)cfg->fps_cap, &eff, t->note, sizeof t->note);
    else if (af_en)
        eff = ae_af_effective(emax, af_freq, lines500);
    {   /* sensor limit: VMAX <= 0xFFFF lines, integration <= VMAX-2 (slow shutter only gets there) */
        HI_U32 smax = ae_sensor_max_exp_us(lines500);
        if (exp_ctl && emax > smax) {
            note_add(t, "exp_max %u us above the sensor limit, clamped to %u us (%u lines x %.2f us)", emax, smax,
                     AE_SNS_MAX_INT_LINES, 500000.0 / (lines500 ? lines500 : AE_DEFAULT_LINES500));
            emax = smax;
        }
        if (eff > smax) eff = smax;
    }
    t->exp_eff = eff;
    t->exp_max_req = req;
    if (exp_ctl) CTL(TF_EXP_MAX, exp_max, emax);
    else t->exp_max = emax;
    HI_U32 emin = cfg->exp_min_us == CFG_KEEP ? o->stExpTimeRange.u32Min : (HI_U32)cfg->exp_min_us;
    if (cfg->exp_min_us != CFG_KEEP) CTL(TF_EXP_MIN, exp_min, emin);
    else t->exp_min = emin;
    if (emin >= t->exp_max) ERR("exp_min (%u us) must be below effective exp_max (%u us)", emin, t->exp_max);

    /* gains */
    HI_U32 ag = cfg->again_max == CFG_KEEP ? o->stAGainRange.u32Max : (HI_U32)cfg->again_max;
    HI_U32 dg = cfg->dgain_max == CFG_KEEP ? o->stDGainRange.u32Max : (HI_U32)cfg->dgain_max;
    HI_U32 idg = cfg->ispdgain_max == CFG_KEEP ? o->stISPDGainRange.u32Max : (HI_U32)cfg->ispdgain_max;
    if (ag < o->stAGainRange.u32Min) ERR("again_max %u below robcat AGain min %u", ag, o->stAGainRange.u32Min);
    if (dg < o->stDGainRange.u32Min) ERR("dgain_max %u below robcat DGain min %u", dg, o->stDGainRange.u32Min);
    if (idg < o->stISPDGainRange.u32Min) ERR("ispdgain_max %u below robcat ISPDGain min %u", idg, o->stISPDGainRange.u32Min);
    if (cfg->again_max != CFG_KEEP) CTL(TF_AG_MAX, ag_max, ag); else t->ag_max = ag;
    if (cfg->dgain_max != CFG_KEEP) CTL(TF_DG_MAX, dg_max, dg); else t->dg_max = dg;
    if (cfg->ispdgain_max != CFG_KEEP) CTL(TF_IDG_MAX, idg_max, idg); else t->idg_max = idg;
    HI_U32 sg;
    if (cfg->sysgain_max == CFG_KEEP) sg = o->stSysGainRange.u32Max;
    else if (cfg->sysgain_max == CFG_AUTO) {
        u64 p = (((u64)ag * dg) >> 10) * idg >> 10;
        sg = p > 0xFFFFFFFFull ? 0xFFFFFFFFu : (HI_U32)p;
    } else sg = (HI_U32)cfg->sysgain_max;
    if (sg < o->stSysGainRange.u32Min) ERR("sysgain_max %u below robcat SysGain min %u", sg, o->stSysGainRange.u32Min);
    if (cfg->sysgain_max != CFG_KEEP) CTL(TF_SG_MAX, sg_max, sg); else t->sg_max = sg;

    if (cfg->compensation != CFG_KEEP) CTL(TF_COMP, comp, cfg->compensation);
    if (cfg->ev_bias != CFG_KEEP) CTL(TF_EVBIAS, evbias, cfg->ev_bias);
    if (cfg->speed != CFG_KEEP) CTL(TF_SPEED, speed, cfg->speed);
    if (cfg->tolerance != CFG_KEEP) CTL(TF_TOL, tol, cfg->tolerance);
    if (cfg->strategy != CFG_KEEP) CTL(TF_STRATEGY, strategy, cfg->strategy);
    if (cfg->hist_ratio_slope != CFG_KEEP) CTL(TF_HIST_SLOPE, hist_slope, cfg->hist_ratio_slope);
    if (cfg->max_hist_offset != CFG_KEEP) CTL(TF_MAX_HIST_OFS, max_hist_ofs, cfg->max_hist_offset);

    /* manual exposure (enOpType + stManual) */
    {
        const ISP_ME_ATTR_S *om = &orig->exp.stManual;
        HI_U32 op = cfg->exp_op == CFG_KEEP ? (HI_U32)orig->exp.enOpType : (HI_U32)cfg->exp_op;
        if (cfg->exp_op != CFG_KEEP) CTL(TF_OP_TYPE, op_type, op); else t->op_type = op;
        int nman = 0;
#define ME(key, bop, bval, fop, fval, oop, oval) do { \
            t->fop = (HI_U32)(oop); t->fval = (oval); \
            if (cfg->key == CFG_AUTO) CTL(bop, fop, OP_TYPE_AUTO); \
            else if (cfg->key != CFG_KEEP) { CTL(bop, fop, OP_TYPE_MANUAL); CTL(bval, fval, cfg->key); nman++; } \
        } while (0)
        ME(me_exp_us, TF_ME_EXP_OP, TF_ME_EXP, me_exp_op, me_exp, om->enExpTimeOpType, om->u32ExpTime);
        ME(me_again, TF_ME_AG_OP, TF_ME_AG, me_ag_op, me_ag, om->enAGainOpType, om->u32AGain);
        ME(me_dgain, TF_ME_DG_OP, TF_ME_DG, me_dg_op, me_dg, om->enDGainOpType, om->u32DGain);
        ME(me_ispdgain, TF_ME_IDG_OP, TF_ME_IDG, me_idg_op, me_idg, om->enISPDGainOpType, om->u32ISPDGain);
#undef ME
        if (op == OP_TYPE_MANUAL && t->me_exp_op == OP_TYPE_MANUAL) {
            HI_U32 smax = ae_sensor_max_exp_us(lines500);
            if ((t->mask & TF_ME_EXP) && t->me_exp > smax) {
                note_add(t, "me_exp_us %u above the sensor limit, clamped to %u us", t->me_exp, smax);
                t->me_exp = smax;
            }
            if (!slow) {
                HI_U32 fps = fps_x100 ? fps_x100 : 2500;
                double L = lines500 ? (double)lines500 : (double)AE_DEFAULT_LINES500;
                HI_U32 frame_us = (HI_U32)((L * 200.0 / fps - 2.0) * 500000.0 / L);
                if (t->me_exp > frame_us)
                    note_add(t, "fixfps: the sensor cannot expose longer than one frame (%u us at %.2f fps) - use ae_mode=slowshutter for a %u us manual exposure",
                             frame_us, fps / 100.0, t->me_exp);
            }
            if (t->me_exp > t->exp_max)
                note_add(t, "me_exp_us %u is above ExpTimeRange.Max %u: if the AE clamps the manual time to the range (status manual_ok=0), raise %s",
                         t->me_exp, t->exp_max, slow ? "slow_exp_max_us" : "exp_max_us");
        }
        if (op != OP_TYPE_MANUAL && nman) note_add(t, "me_* values only take effect with exp_op=manual");

        /* 1.6.1 slow shutter + manual shutter (SLOW_SHUTTER.md): the AE sets the frame to
         * clamp(E / u32GainThreshold, ExpTimeRange.Min, ExpTimeRange.Max) lines + 2 and limits
         * the manual shutter to that frame, with E frozen at the auto -> manual switch.
         * ExpTimeRange.Min = me_exp makes the frame long enough whatever E is; a threshold of
         * SysGain max keeps E / threshold small, so the frame is not longer than needed. */
        if (slow && op == OP_TYPE_MANUAL && t->me_exp_op == OP_TYPE_MANUAL) {
            HI_U32 lo = t->me_exp < t->exp_max ? t->me_exp : t->exp_max;
            HI_U32 th = t->sg_max > o->stSysGainRange.u32Min ? t->sg_max : o->stSysGainRange.u32Min;
            if (th < 1024) th = 1024;
            if (cfg->exp_min_us != CFG_KEEP && (HI_U32)cfg->exp_min_us != lo)
                note_add(t, "exp_min_us %ld not used: slow shutter manual exposure", cfg->exp_min_us);
            if (lo < 1) lo = 1;
            CTL(TF_EXP_MIN, exp_min, lo);
            CTL(TF_GAIN_TH, gain_th, th);
            note_add(t, "slow shutter manual exposure: exp_min %u us, gain_threshold %u (frame = max(E / threshold, exp_min), SLOW_SHUTTER.md)",
                     lo, th);
        }
    }

    /* A field aetuner has written (touched) that is left to keep now goes back to robcat's
     * value: the override above must not leave ExpTimeRange.Min at the manual shutter (fixfps
     * would then have Min > Max) or the threshold at SysGain max once it no longer applies. */
    if (touched & TF_EXP_MIN & ~t->mask) CTL(TF_EXP_MIN, exp_min, o->stExpTimeRange.u32Min);   /* checked above */
    if (touched & TF_GAIN_TH & ~t->mask) CTL(TF_GAIN_TH, gain_th, o->u32GainThreshold);

    /* ISP modules */
    isp_build_target(cfg, &t->isp);

    /* route */
    switch (cfg->route_mode) {
    case RM_KEEP:
        break;
    case RM_SDK:
        CTL(TF_REX_VALID, rex_valid, HI_FALSE);
        break;
    case RM_AUTO:
        ae_route_auto(t->exp_min, t->exp_max, ag, dg, idg, &orig->rex, &t->route);
        t->route_ctl = 1;
        CTL(TF_REX_VALID, rex_valid, HI_TRUE);
        break;
    case RM_CUSTOM: {
        char e2[200];
        if (ae_parse_route(cfg->route, &orig->rex, &t->route, e2, sizeof e2)) ERR("%s", e2);
        t->route_ctl = 1;
        CTL(TF_REX_VALID, rex_valid, HI_TRUE);
        /* the AE floors node times like the range max: a node of exactly k periods loses one */
        HI_U32 rmax = 0;
        for (unsigned i = 0; i < t->route.u32TotalNum; i++) {
            HI_U32 nt = t->route.astRouteExNode[i].u32IntTime, ne = af_en ? ae_af_effective(nt, af_freq, lines500) : nt;
            if (ne > eff) ne = eff;
            if (ne > rmax) rmax = ne;
            if (af_en && af_freq && (u64)ne * 2u * af_freq / 1000000u < (u64)nt * 2u * af_freq / 1000000u) {
                size_t l = strlen(t->note);
                snprintf(t->note + l, sizeof t->note - l, "%sWARNING route node %u: %u us is only %u us in effect with antiflicker (use %u)",
                         l ? "; " : "", i, nt, ne, ae_af_quantize(nt, af_freq, fps_x100, lines500, 0, 0, NULL, NULL, 0));
            }
        }
        if (rmax && rmax < t->exp_eff) t->exp_eff = rmax;
        break;
    }
    default:
        ERR("bad route_mode");
    }
    if (t->route_ctl) {
        char e2[200];
        if (ae_validate_route_ex(&t->route, 0, 0, e2, sizeof e2)) ERR("route rejected: %s", e2);
    }

    /* final: the struct we would Set must pass the MPI checks */
    ISP_EXPOSURE_ATTR_S probe = orig->exp;
    ae_apply_exp(&probe, t);
    char e3[200];
    if (ae_validate_exp(&probe, e3, sizeof e3)) ERR("target rejected: %s", e3);
    return 0;
}

/* field table: bit, config-style name, offset of the value in ae_target_t */
typedef struct { unsigned bit; const char *name; size_t toff; } fdesc_t;
#define FD(b, n, m) { b, n, offsetof(ae_target_t, m) }
static const fdesc_t FIELDS[TF_NBITS] = {
    FD(TF_EXP_MAX, "exp_max_us", exp_max),        FD(TF_EXP_MIN, "exp_min_us", exp_min),
    FD(TF_AG_MAX, "again_max", ag_max),           FD(TF_DG_MAX, "dgain_max", dg_max),
    FD(TF_IDG_MAX, "ispdgain_max", idg_max),      FD(TF_SG_MAX, "sysgain_max", sg_max),
    FD(TF_GAIN_TH, "gain_threshold", gain_th),    FD(TF_AE_MODE, "ae_mode", ae_mode),
    FD(TF_AF_EN, "antiflicker_en", af_en),        FD(TF_AF_FREQ, "antiflicker_freq", af_freq),
    FD(TF_AF_MODE, "antiflicker_mode", af_mode),  FD(TF_COMP, "compensation", comp),
    FD(TF_EVBIAS, "ev_bias", evbias),             FD(TF_SPEED, "speed", speed),
    FD(TF_TOL, "tolerance", tol),                 FD(TF_STRATEGY, "strategy", strategy),
    FD(TF_REX_VALID, "route_ex_valid", rex_valid), FD(TF_HIST_SLOPE, "hist_ratio_slope", hist_slope),
    FD(TF_MAX_HIST_OFS, "max_hist_offset", max_hist_ofs),
    FD(TF_OP_TYPE, "exp_op", op_type),
    FD(TF_ME_EXP_OP, "me_exp_op", me_exp_op),         FD(TF_ME_EXP, "me_exp_us", me_exp),
    FD(TF_ME_AG_OP, "me_again_op", me_ag_op),         FD(TF_ME_AG, "me_again", me_ag),
    FD(TF_ME_DG_OP, "me_dgain_op", me_dg_op),         FD(TF_ME_DG, "me_dgain", me_dg),
    FD(TF_ME_IDG_OP, "me_ispdgain_op", me_idg_op),    FD(TF_ME_IDG, "me_ispdgain", me_idg),
};
static int fidx(unsigned bit) { for (int i = 0; i < TF_NBITS; i++) if (FIELDS[i].bit == bit) return i; return -1; }
static HI_U32 *tval(ae_target_t *t, int i) { return (HI_U32 *)((char *)t + FIELDS[i].toff); }
static HI_U32 tget(const ae_target_t *t, int i) { return *(const HI_U32 *)((const char *)t + FIELDS[i].toff); }

const char *ae_field_name(unsigned bit) { int i = fidx(bit); return i < 0 ? "?" : FIELDS[i].name; }

HI_U32 ae_field_get(const ISP_EXPOSURE_ATTR_S *e, unsigned bit)
{
    const ISP_AE_ATTR_S *a = &e->stAuto;
    switch (bit) {
    case TF_EXP_MAX: return a->stExpTimeRange.u32Max;      case TF_EXP_MIN: return a->stExpTimeRange.u32Min;
    case TF_AG_MAX: return a->stAGainRange.u32Max;         case TF_DG_MAX: return a->stDGainRange.u32Max;
    case TF_IDG_MAX: return a->stISPDGainRange.u32Max;     case TF_SG_MAX: return a->stSysGainRange.u32Max;
    case TF_GAIN_TH: return a->u32GainThreshold;           case TF_AE_MODE: return (HI_U32)a->enAEMode;
    case TF_AF_EN: return (HI_U32)a->stAntiflicker.bEnable; case TF_AF_FREQ: return a->stAntiflicker.u8Frequency;
    case TF_AF_MODE: return (HI_U32)a->stAntiflicker.enMode; case TF_COMP: return a->u8Compensation;
    case TF_EVBIAS: return a->u16EVBias;                   case TF_SPEED: return a->u8Speed;
    case TF_TOL: return a->u8Tolerance;                    case TF_STRATEGY: return (HI_U32)a->enAEStrategyMode;
    case TF_REX_VALID: return (HI_U32)e->bAERouteExValid;  case TF_HIST_SLOPE: return a->u16HistRatioSlope;
    case TF_MAX_HIST_OFS: return a->u8MaxHistOffset;
    case TF_OP_TYPE: return (HI_U32)e->enOpType;
    case TF_ME_EXP_OP: return (HI_U32)e->stManual.enExpTimeOpType;   case TF_ME_EXP: return e->stManual.u32ExpTime;
    case TF_ME_AG_OP: return (HI_U32)e->stManual.enAGainOpType;      case TF_ME_AG: return e->stManual.u32AGain;
    case TF_ME_DG_OP: return (HI_U32)e->stManual.enDGainOpType;      case TF_ME_DG: return e->stManual.u32DGain;
    case TF_ME_IDG_OP: return (HI_U32)e->stManual.enISPDGainOpType;  case TF_ME_IDG: return e->stManual.u32ISPDGain;
    }
    return 0;
}

void ae_field_set(ISP_EXPOSURE_ATTR_S *e, unsigned bit, HI_U32 v)
{
    ISP_AE_ATTR_S *a = &e->stAuto;
    switch (bit) {
    case TF_EXP_MAX: a->stExpTimeRange.u32Max = v; break;      case TF_EXP_MIN: a->stExpTimeRange.u32Min = v; break;
    case TF_AG_MAX: a->stAGainRange.u32Max = v; break;         case TF_DG_MAX: a->stDGainRange.u32Max = v; break;
    case TF_IDG_MAX: a->stISPDGainRange.u32Max = v; break;     case TF_SG_MAX: a->stSysGainRange.u32Max = v; break;
    case TF_GAIN_TH: a->u32GainThreshold = v; break;           case TF_AE_MODE: a->enAEMode = (ISP_AE_MODE_E)v; break;
    case TF_AF_EN: a->stAntiflicker.bEnable = (HI_BOOL)v; break; case TF_AF_FREQ: a->stAntiflicker.u8Frequency = (HI_U8)v; break;
    case TF_AF_MODE: a->stAntiflicker.enMode = (ISP_ANTIFLICKER_MODE_E)v; break; case TF_COMP: a->u8Compensation = (HI_U8)v; break;
    case TF_EVBIAS: a->u16EVBias = (HI_U16)v; break;           case TF_SPEED: a->u8Speed = (HI_U8)v; break;
    case TF_TOL: a->u8Tolerance = (HI_U8)v; break;             case TF_STRATEGY: a->enAEStrategyMode = (ISP_AE_STRATEGY_E)v; break;
    case TF_REX_VALID: e->bAERouteExValid = (HI_BOOL)v; break; case TF_HIST_SLOPE: a->u16HistRatioSlope = (HI_U16)v; break;
    case TF_MAX_HIST_OFS: a->u8MaxHistOffset = (HI_U8)v; break;
    case TF_OP_TYPE: e->enOpType = (ISP_OP_TYPE_E)v; break;
    case TF_ME_EXP_OP: e->stManual.enExpTimeOpType = (ISP_OP_TYPE_E)v; break;   case TF_ME_EXP: e->stManual.u32ExpTime = v; break;
    case TF_ME_AG_OP: e->stManual.enAGainOpType = (ISP_OP_TYPE_E)v; break;      case TF_ME_AG: e->stManual.u32AGain = v; break;
    case TF_ME_DG_OP: e->stManual.enDGainOpType = (ISP_OP_TYPE_E)v; break;      case TF_ME_DG: e->stManual.u32DGain = v; break;
    case TF_ME_IDG_OP: e->stManual.enISPDGainOpType = (ISP_OP_TYPE_E)v; break;  case TF_ME_IDG: e->stManual.u32ISPDGain = v; break;
    }
}

void ae_target_restore(const ae_snapshot_t *orig, unsigned mask, int route_ctl, unsigned isp_mask, ae_target_t *t)
{
    memset(t, 0, sizeof *t);
    t->mask = mask & TF_ALL;
    for (int i = 0; i < TF_NBITS; i++) *tval(t, i) = ae_field_get(&orig->exp, FIELDS[i].bit);
    t->exp_max_req = t->exp_max;
    t->exp_eff = 0;
    t->route_ctl = route_ctl;
    t->route = orig->rex;
    t->isp.mask = isp_mask & orig->isp.valid & IF_ALL;
    memcpy(t->isp.v, orig->isp.v, sizeof t->isp.v);
    snprintf(t->note, sizeof t->note, "restore robcat snapshot (%s)", orig->source);
}

void ae_apply_exp(ISP_EXPOSURE_ATTR_S *e, const ae_target_t *t)
{
    for (int i = 0; i < TF_NBITS; i++)
        if (t->mask & FIELDS[i].bit) ae_field_set(e, FIELDS[i].bit, tget(t, i));
}

int ae_exp_diff(const ISP_EXPOSURE_ATTR_S *e, const ae_target_t *t, char *desc, size_t n)
{
    int cnt = 0;
    size_t o = 0;
    if (desc && n) desc[0] = 0;
    for (int i = 0; i < TF_NBITS; i++) {
        if (!(t->mask & FIELDS[i].bit)) continue;
        HI_U32 cur = ae_field_get(e, FIELDS[i].bit), want = tget(t, i);
        if (cur == want) continue;
        cnt++;
        if (desc && o + 1 < n) {
            int w = snprintf(desc + o, n - o, "%s%s %u->%u", o ? ", " : "", FIELDS[i].name, cur, want);
            if (w > 0) o += (size_t)w;
        }
    }
    return cnt;
}

int ae_route_diff(const ISP_AE_ROUTE_EX_S *a, const ISP_AE_ROUTE_EX_S *b)
{
    if (a->u32TotalNum != b->u32TotalNum) return 1;
    unsigned num = a->u32TotalNum > ISP_AE_ROUTE_EX_MAX_NODES ? ISP_AE_ROUTE_EX_MAX_NODES : a->u32TotalNum;
    for (unsigned i = 0; i < num; i++) {
        const ISP_AE_ROUTE_EX_NODE_S *x = &a->astRouteExNode[i], *y = &b->astRouteExNode[i];
        if (x->u32IntTime != y->u32IntTime || x->u32Again != y->u32Again || x->u32Dgain != y->u32Dgain ||
            x->u32IspDgain != y->u32IspDgain || x->enIrisFNO != y->enIrisFNO ||
            (x->u32IrisFNOLin & 0xFFFF) != (y->u32IrisFNOLin & 0xFFFF))  /* FNOLin is stored as u16 */
            return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------------ */
static void hex_out(sbuf_t *b, const void *p, size_t len)
{
    static const char hx[] = "0123456789abcdef";
    const unsigned char *s = p;
    for (size_t i = 0; i < len; i++) { char c[2] = { hx[s[i] >> 4], hx[s[i] & 15] }; sb_put(b, c, 2); }
}

static int hex_in(const char *s, void *p, size_t len)
{
    unsigned char *d = p;
    if (strlen(s) != len * 2) return -1;
    for (size_t i = 0; i < len; i++) {
        int v = 0;
        for (int k = 0; k < 2; k++) {
            char c = s[i * 2 + k];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= c - '0';
            else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
            else return -1;
        }
        d[i] = (unsigned char)v;
    }
    return 0;
}

int ae_snapshot_save(const ae_snapshot_t *s, const char *path, const char *backend)
{
    sbuf_t b;
    sb_init(&b);
    char rs[600];
    const ISP_AE_ATTR_S *a = &s->exp.stAuto;
    sb_printf(&b, "# aetuner %s: robcat exposure snapshot (backend %s, unix time %ld)\n"
                  "# *.raw lines are the exact MPI structs (V1.0.4.0 layout, see ABI_CHECK.md); the rest is informational\n",
              AE_VERSION, backend, s->taken_at);
    sb_printf(&b, "version=1\ntaken_at=%ld\n", s->taken_at);
    sb_printf(&b, "exp_max_us=%u\nexp_min_us=%u\nagain_max=%u\ndgain_max=%u\nispdgain_max=%u\nsysgain_max=%u\n",
              a->stExpTimeRange.u32Max, a->stExpTimeRange.u32Min, a->stAGainRange.u32Max, a->stDGainRange.u32Max,
              a->stISPDGainRange.u32Max, a->stSysGainRange.u32Max);
    sb_printf(&b, "gain_threshold=%u\nae_mode=%u\nantiflicker=%u/%u/%u\ncompensation=%u\nev_bias=%u\nroute_ex_valid=%u\n",
              a->u32GainThreshold, a->enAEMode, a->stAntiflicker.bEnable, a->stAntiflicker.u8Frequency,
              a->stAntiflicker.enMode, a->u8Compensation, a->u16EVBias, s->exp.bAERouteExValid);
    ae_route_to_str(&s->rex, rs, sizeof rs);
    sb_printf(&b, "route_ex=%s\n", rs);
    sb_puts(&b, "exp.raw="); hex_out(&b, &s->exp, sizeof s->exp); sb_puts(&b, "\n");
    sb_puts(&b, "rex.raw="); hex_out(&b, &s->rex, sizeof s->rex); sb_puts(&b, "\n");
    sb_puts(&b, "route.raw="); hex_out(&b, &s->route, sizeof s->route); sb_puts(&b, "\n");
    int r = b.oom ? -1 : write_file_atomic(path, b.p, b.len);
    sb_free(&b);
    return r;
}

int ae_snapshot_load(ae_snapshot_t *s, const char *path, char *err, size_t n)
{
    static char buf[8192];
    if (read_file(path, buf, sizeof buf) < 0) ERR("cannot read %s", path);
    memset(s, 0, sizeof *s);
    int got = 0;
    char *save = NULL;
    for (char *l = strtok_r(buf, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
        if (!strncmp(l, "exp.raw=", 8)) { if (hex_in(l + 8, &s->exp, sizeof s->exp)) ERR("%s: bad exp.raw", path); got |= 1; }
        else if (!strncmp(l, "rex.raw=", 8)) { if (hex_in(l + 8, &s->rex, sizeof s->rex)) ERR("%s: bad rex.raw", path); got |= 2; }
        else if (!strncmp(l, "route.raw=", 10)) { if (hex_in(l + 10, &s->route, sizeof s->route)) ERR("%s: bad route.raw", path); got |= 4; }
        else if (!strncmp(l, "taken_at=", 9)) s->taken_at = atol(l + 9);
    }
    if ((got & 3) != 3) ERR("%s: incomplete snapshot", path);
    char e2[200];
    if (ae_sanity_exp(&s->exp, e2, sizeof e2)) ERR("%s: %s", path, e2);
    if (ae_sanity_route_ex(&s->rex, e2, sizeof e2)) ERR("%s: %s", path, e2);
    s->valid = 1;
    strcpy(s->source, "file");
    return 0;
}

/* ------------------------------------------------------------------------ */
void ae_exp_to_json(const ISP_EXPOSURE_ATTR_S *e, sbuf_t *b)
{
    const ISP_AE_ATTR_S *a = &e->stAuto;
    const ISP_ME_ATTR_S *m = &e->stManual;
    sb_printf(b, "{\"bByPass\":%u,\"enOpType\":%u,\"u8AERunInterval\":%u,\"bHistStatAdjust\":%u,\"bAERouteExValid\":%u,",
              e->bByPass, e->enOpType, e->u8AERunInterval, e->bHistStatAdjust, e->bAERouteExValid);
    sb_printf(b, "\"stManual\":{\"enExpTimeOpType\":%u,\"enAGainOpType\":%u,\"enDGainOpType\":%u,\"enISPDGainOpType\":%u,"
                 "\"u32ExpTime\":%u,\"u32AGain\":%u,\"u32DGain\":%u,\"u32ISPDGain\":%u},",
              m->enExpTimeOpType, m->enAGainOpType, m->enDGainOpType, m->enISPDGainOpType,
              m->u32ExpTime, m->u32AGain, m->u32DGain, m->u32ISPDGain);
    sb_printf(b, "\"stAuto\":{\"stExpTimeRange\":{\"u32Max\":%u,\"u32Min\":%u},\"stAGainRange\":{\"u32Max\":%u,\"u32Min\":%u},"
                 "\"stDGainRange\":{\"u32Max\":%u,\"u32Min\":%u},\"stISPDGainRange\":{\"u32Max\":%u,\"u32Min\":%u},"
                 "\"stSysGainRange\":{\"u32Max\":%u,\"u32Min\":%u},\"u32GainThreshold\":%u,",
              a->stExpTimeRange.u32Max, a->stExpTimeRange.u32Min, a->stAGainRange.u32Max, a->stAGainRange.u32Min,
              a->stDGainRange.u32Max, a->stDGainRange.u32Min, a->stISPDGainRange.u32Max, a->stISPDGainRange.u32Min,
              a->stSysGainRange.u32Max, a->stSysGainRange.u32Min, a->u32GainThreshold);
    sb_printf(b, "\"u8Speed\":%u,\"u16BlackSpeedBias\":%u,\"u8Tolerance\":%u,\"u8Compensation\":%u,\"u16EVBias\":%u,"
                 "\"enAEStrategyMode\":%u,\"u16HistRatioSlope\":%u,\"u8MaxHistOffset\":%u,\"enAEMode\":%u,",
              a->u8Speed, a->u16BlackSpeedBias, a->u8Tolerance, a->u8Compensation, a->u16EVBias,
              a->enAEStrategyMode, a->u16HistRatioSlope, a->u8MaxHistOffset, a->enAEMode);
    sb_printf(b, "\"stAntiflicker\":{\"bEnable\":%u,\"u8Frequency\":%u,\"enMode\":%u},\"stSubflicker\":{\"bEnable\":%u,\"u8LumaDiff\":%u},"
                 "\"stAEDelayAttr\":{\"u16BlackDelayFrame\":%u,\"u16WhiteDelayFrame\":%u},\"bManualExpValue\":%u,\"u32ExpValue\":%u,"
                 "\"enFSWDRMode\":%u,\"bWDRQuick\":%u,\"u16ISOCalCoef\":%u,\"au8Weight\":[",
              a->stAntiflicker.bEnable, a->stAntiflicker.u8Frequency, a->stAntiflicker.enMode,
              a->stSubflicker.bEnable, a->stSubflicker.u8LumaDiff, a->stAEDelayAttr.u16BlackDelayFrame,
              a->stAEDelayAttr.u16WhiteDelayFrame, a->bManualExpValue, a->u32ExpValue, a->enFSWDRMode, a->bWDRQuick,
              a->u16ISOCalCoef);
    for (int r = 0; r < AE_ZONE_ROW; r++) {
        sb_puts(b, r ? ",[" : "[");
        for (int c = 0; c < AE_ZONE_COLUMN; c++) sb_printf(b, "%s%u", c ? "," : "", a->au8Weight[r][c]);
        sb_puts(b, "]");
    }
    sb_puts(b, "]}}");
}

void ae_rex_to_json(const ISP_AE_ROUTE_EX_S *r, sbuf_t *b)
{
    unsigned num = r->u32TotalNum > ISP_AE_ROUTE_EX_MAX_NODES ? ISP_AE_ROUTE_EX_MAX_NODES : r->u32TotalNum;
    sb_printf(b, "{\"u32TotalNum\":%u,\"astRouteExNode\":[", r->u32TotalNum);
    for (unsigned i = 0; i < num; i++) {
        const ISP_AE_ROUTE_EX_NODE_S *d = &r->astRouteExNode[i];
        sb_printf(b, "%s{\"u32IntTime\":%u,\"u32Again\":%u,\"u32Dgain\":%u,\"u32IspDgain\":%u,\"enIrisFNO\":%u,\"u32IrisFNOLin\":%u}",
                  i ? "," : "", d->u32IntTime, d->u32Again, d->u32Dgain, d->u32IspDgain, d->enIrisFNO, d->u32IrisFNOLin);
    }
    sb_puts(b, "]}");
}

void ae_route_to_json(const ISP_AE_ROUTE_S *r, sbuf_t *b)
{
    unsigned num = r->u32TotalNum > ISP_AE_ROUTE_MAX_NODES ? ISP_AE_ROUTE_MAX_NODES : r->u32TotalNum;
    sb_printf(b, "{\"u32TotalNum\":%u,\"astRouteNode\":[", r->u32TotalNum);
    for (unsigned i = 0; i < num; i++) {
        const ISP_AE_ROUTE_NODE_S *d = &r->astRouteNode[i];
        sb_printf(b, "%s{\"u32IntTime\":%u,\"u32SysGain\":%u,\"enIrisFNO\":%u,\"u32IrisFNOLin\":%u}",
                  i ? "," : "", d->u32IntTime, d->u32SysGain, d->enIrisFNO, d->u32IrisFNOLin);
    }
    sb_puts(b, "]}");
}

void ae_query_to_json(const ISP_EXP_INFO_S *q, sbuf_t *b)
{
    sb_printf(b, "{\"u32ExpTime\":%u,\"u32ShortExpTime\":%u,\"u32MedianExpTime\":%u,\"u32LongExpTime\":%u,"
                 "\"u32AGain\":%u,\"u32DGain\":%u,\"u32ISPDGain\":%u,\"u32Exposure\":%u,\"bExposureIsMAX\":%u,"
                 "\"s16HistError\":%d,\"u8AveLum\":%u,\"u32LinesPer500ms\":%u,\"u32PirisFNO\":%u,\"u32Fps\":%u,"
                 "\"u32ISO\":%u,\"u32ISOCalibrate\":%u,\"u32RefExpRatio\":%u,\"u32FirstStableTime\":%u,\"au16AE_Hist5Value\":[%u,%u,%u,%u,%u],",
              q->u32ExpTime, q->u32ShortExpTime, q->u32MedianExpTime, q->u32LongExpTime, q->u32AGain, q->u32DGain,
              q->u32ISPDGain, q->u32Exposure, q->bExposureIsMAX, q->s16HistError, q->u8AveLum, q->u32LinesPer500ms,
              q->u32PirisFNO, q->u32Fps, q->u32ISO, q->u32ISOCalibrate, q->u32RefExpRatio, q->u32FirstStableTime,
              q->au16AE_Hist5Value[0], q->au16AE_Hist5Value[1], q->au16AE_Hist5Value[2], q->au16AE_Hist5Value[3],
              q->au16AE_Hist5Value[4]);
    sb_puts(b, "\"stAERoute\":");
    ae_route_to_json(&q->stAERoute, b);
    sb_puts(b, ",\"stAERouteEx\":");
    ae_rex_to_json(&q->stAERouteEx, b);
    sb_puts(b, "}");
}

void ae_target_to_json(const ae_target_t *t, sbuf_t *b)
{
    char rs[600];
    ae_route_to_str(&t->route, rs, sizeof rs);
    sb_printf(b, "{\"mask\":%u,\"exp_max_us\":%u,\"exp_max_requested_us\":%u,\"exp_min_us\":%u,\"again_max\":%u,\"dgain_max\":%u,"
                 "\"ispdgain_max\":%u,\"sysgain_max\":%u,\"gain_threshold\":%u,\"ae_mode\":%u,\"exp_eff_us\":%u,\"antiflicker_en\":%u,"
                 "\"antiflicker_freq\":%u,\"antiflicker_mode\":%u,\"route_ctl\":%d,\"route\":\"%s\",\"note\":\"",
              t->mask, t->exp_max, t->exp_max_req, t->exp_min, t->ag_max, t->dg_max, t->idg_max, t->sg_max, t->gain_th,
              t->ae_mode, t->exp_eff, t->af_en, t->af_freq, t->af_mode, t->route_ctl, rs);
    for (const char *p = t->note; *p; p++) if (*p != '"' && *p != '\\' && (unsigned char)*p >= 0x20) sb_put(b, p, 1);
    sb_printf(b, "\",\"exp_op\":%u,\"me_exp_op\":%u,\"me_exp_us\":%u,\"me_again_op\":%u,\"me_again\":%u,\"me_dgain_op\":%u,"
                 "\"me_dgain\":%u,\"me_ispdgain_op\":%u,\"me_ispdgain\":%u,\"isp\":",
              t->op_type, t->me_exp_op, t->me_exp, t->me_ag_op, t->me_ag, t->me_dg_op, t->me_dg, t->me_idg_op, t->me_idg);
    isp_target_to_json(&t->isp, b);
    sb_puts(b, "}");
}

void ae_exp_to_text(const ISP_EXPOSURE_ATTR_S *e, sbuf_t *b, const char *p)
{
    const ISP_AE_ATTR_S *a = &e->stAuto;
    sb_printf(b, "%sbByPass=%u\n%senOpType=%u\n%su8AERunInterval=%u\n%sbHistStatAdjust=%u\n%sbAERouteExValid=%u\n",
              p, e->bByPass, p, e->enOpType, p, e->u8AERunInterval, p, e->bHistStatAdjust, p, e->bAERouteExValid);
    sb_printf(b, "%sstManual=%u/%u/%u/%u exp=%u ag=%u dg=%u idg=%u\n", p, e->stManual.enExpTimeOpType,
              e->stManual.enAGainOpType, e->stManual.enDGainOpType, e->stManual.enISPDGainOpType, e->stManual.u32ExpTime,
              e->stManual.u32AGain, e->stManual.u32DGain, e->stManual.u32ISPDGain);
    sb_printf(b, "%sstExpTimeRange=%u..%u\n%sstAGainRange=%u..%u\n%sstDGainRange=%u..%u\n%sstISPDGainRange=%u..%u\n%sstSysGainRange=%u..%u\n",
              p, a->stExpTimeRange.u32Min, a->stExpTimeRange.u32Max, p, a->stAGainRange.u32Min, a->stAGainRange.u32Max,
              p, a->stDGainRange.u32Min, a->stDGainRange.u32Max, p, a->stISPDGainRange.u32Min, a->stISPDGainRange.u32Max,
              p, a->stSysGainRange.u32Min, a->stSysGainRange.u32Max);
    sb_printf(b, "%su32GainThreshold=%u\n%su8Speed=%u\n%su16BlackSpeedBias=%u\n%su8Tolerance=%u\n%su8Compensation=%u\n%su16EVBias=%u\n",
              p, a->u32GainThreshold, p, a->u8Speed, p, a->u16BlackSpeedBias, p, a->u8Tolerance, p, a->u8Compensation, p, a->u16EVBias);
    sb_printf(b, "%senAEStrategyMode=%u\n%su16HistRatioSlope=%u\n%su8MaxHistOffset=%u\n%senAEMode=%u\n",
              p, a->enAEStrategyMode, p, a->u16HistRatioSlope, p, a->u8MaxHistOffset, p, a->enAEMode);
    sb_printf(b, "%sstAntiflicker=en %u freq %u mode %u\n%sstSubflicker=en %u lumadiff %u\n%sstAEDelayAttr=%u/%u\n",
              p, a->stAntiflicker.bEnable, a->stAntiflicker.u8Frequency, a->stAntiflicker.enMode, p, a->stSubflicker.bEnable,
              a->stSubflicker.u8LumaDiff, p, a->stAEDelayAttr.u16BlackDelayFrame, a->stAEDelayAttr.u16WhiteDelayFrame);
    sb_printf(b, "%sbManualExpValue=%u\n%su32ExpValue=%u\n%senFSWDRMode=%u\n%sbWDRQuick=%u\n%su16ISOCalCoef=%u\n",
              p, a->bManualExpValue, p, a->u32ExpValue, p, a->enFSWDRMode, p, a->bWDRQuick, p, a->u16ISOCalCoef);
}

/* ------------------------------------------------------------------------ */
void ae_hist_add(ae_history_t *h, const ae_target_t *t, const ae_snapshot_t *orig)
{
    for (int i = 0; i < TF_NBITS; i++) {
        if (!(t->mask & FIELDS[i].bit)) continue;
        HI_U32 v = tget(t, i);
        if (orig && orig->valid && ae_field_get(&orig->exp, FIELDS[i].bit) == v) continue;   /* robcat's own value */
        if (ae_hist_has(h, FIELDS[i].bit, v)) continue;
        if (h->n[i] < AE_HIST_VALS) h->v[i][h->n[i]++] = v;
        else { memmove(&h->v[i][0], &h->v[i][1], (AE_HIST_VALS - 1) * sizeof(HI_U32)); h->v[i][AE_HIST_VALS - 1] = v; }
    }
    for (int f = 0; f < IF_N; f++) {
        if (!(t->isp.mask & IF_BIT(f))) continue;
        HI_U32 v = t->isp.v[f];
        if (orig && (orig->isp.valid & IF_BIT(f)) && orig->isp.v[f] == v) continue;
        if (ae_hist_has_isp(h, f, v)) continue;
        if (h->in[f] < AE_HIST_VALS) h->iv[f][h->in[f]++] = v;
        else { memmove(&h->iv[f][0], &h->iv[f][1], (AE_HIST_VALS - 1) * sizeof(HI_U32)); h->iv[f][AE_HIST_VALS - 1] = v; }
    }
    if (t->route_ctl && !ae_hist_has_route(h, &t->route) && !(orig && orig->valid && !ae_route_diff(&orig->rex, &t->route))) {
        if (h->nr < AE_HIST_ROUTES) h->r[h->nr++] = t->route;
        else { memmove(&h->r[0], &h->r[1], (AE_HIST_ROUTES - 1) * sizeof h->r[0]); h->r[AE_HIST_ROUTES - 1] = t->route; }
    }
}

int ae_hist_has(const ae_history_t *h, unsigned bit, HI_U32 v)
{
    int i = fidx(bit);
    if (i < 0) return 0;
    for (unsigned j = 0; j < h->n[i] && j < AE_HIST_VALS; j++) if (h->v[i][j] == v) return 1;
    return 0;
}

int ae_hist_has_isp(const ae_history_t *h, int f, HI_U32 v)
{
    if (f < 0 || f >= IF_N) return 0;
    for (unsigned j = 0; j < h->in[f] && j < AE_HIST_VALS; j++) if (h->iv[f][j] == v) return 1;
    return 0;
}

int ae_hist_has_route(const ae_history_t *h, const ISP_AE_ROUTE_EX_S *r)
{
    for (unsigned j = 0; j < h->nr && j < AE_HIST_ROUTES; j++) if (!ae_route_diff(&h->r[j], r)) return 1;
    return 0;
}

int ae_resolve_baseline(const ae_snapshot_t *live, const ae_snapshot_t *ref, const ae_history_t *h,
                        ae_snapshot_t *out, char *desc, size_t n)
{
    *out = *live;
    if (desc && n) desc[0] = 0;
    if (!ref || !ref->valid) return 0;
    int cnt = 0;
    size_t o = 0;
    for (int i = 0; i < TF_NBITS; i++) {
        unsigned b = FIELDS[i].bit;
        HI_U32 lv = ae_field_get(&live->exp, b), rv = ae_field_get(&ref->exp, b);
        if (lv == rv || !ae_hist_has(h, b, lv)) continue;
        ae_field_set(&out->exp, b, rv);
        cnt++;
        if (desc && o + 1 < n) { int w = snprintf(desc + o, n - o, "%s%s %u->%u", o ? ", " : "", FIELDS[i].name, lv, rv); if (w > 0) o += (size_t)w; }
    }
    if (ae_route_diff(&live->rex, &ref->rex) && ae_hist_has_route(h, &live->rex)) {
        out->rex = ref->rex;
        cnt++;
        if (desc && o + 1 < n) { int w = snprintf(desc + o, n - o, "%sroute_ex", o ? ", " : ""); if (w > 0) o += (size_t)w; }
    }
    if (cnt) strcpy(out->source, "live+state");
    return cnt;
}

int ae_state_save(const char *path, const ae_snapshot_t *bl, const ae_history_t *h)
{
    sbuf_t b;
    sb_init(&b);
    sb_printf(&b, "# aetuner %s run-time state (tmpfs, this boot only): baseline + values aetuner wrote\nversion=1\n", AE_VERSION);
    if (bl && bl->valid) {
        sb_printf(&b, "taken_at=%ld\n", bl->taken_at);
        sb_puts(&b, "exp.raw="); hex_out(&b, &bl->exp, sizeof bl->exp); sb_puts(&b, "\n");
        sb_puts(&b, "rex.raw="); hex_out(&b, &bl->rex, sizeof bl->rex); sb_puts(&b, "\n");
    }
    for (int i = 0; i < TF_NBITS; i++) {
        if (!h->n[i]) continue;
        sb_printf(&b, "hist.%s=", FIELDS[i].name);
        for (unsigned j = 0; j < h->n[i]; j++) sb_printf(&b, "%s%u", j ? "," : "", h->v[i][j]);
        sb_puts(&b, "\n");
    }
    for (unsigned j = 0; j < h->nr; j++) { sb_puts(&b, "hist.route="); hex_out(&b, &h->r[j], sizeof h->r[j]); sb_puts(&b, "\n"); }
    for (int f = 0; f < IF_N; f++) {
        if (bl && (bl->isp.valid & IF_BIT(f))) sb_printf(&b, "isp.bl.%s=%u\n", isp_field_name(f), bl->isp.v[f]);
        if (!h->in[f]) continue;
        sb_printf(&b, "isp.hist.%s=", isp_field_name(f));
        for (unsigned j = 0; j < h->in[f]; j++) sb_printf(&b, "%s%u", j ? "," : "", h->iv[f][j]);
        sb_puts(&b, "\n");
    }
    if (h->hcg_on) sb_puts(&b, "sns.hcg_on=1\n");
    if (h->ircut_night) sb_puts(&b, "gpio.ircut_night=1\n");
    if (h->nr3d_off) sb_puts(&b, "vpss.nr3d_off=1\n");
    int r = b.oom ? -1 : write_file_atomic(path, b.p, b.len);
    sb_free(&b);
    return r;
}

int ae_state_load(const char *path, ae_snapshot_t *bl, ae_history_t *h, char *err, size_t n)
{
    static char buf[16384];
    memset(bl, 0, sizeof *bl);
    memset(h, 0, sizeof *h);
    if (read_file(path, buf, sizeof buf) < 0) return 1;
    int got = 0;
    for (char *l = buf, *next; l && *l; l = next) {
        next = strchr(l, '\n');
        if (next) *next++ = 0;
        if (!strncmp(l, "exp.raw=", 8)) { if (hex_in(l + 8, &bl->exp, sizeof bl->exp)) ERR("%s: bad exp.raw", path); got |= 1; }
        else if (!strncmp(l, "rex.raw=", 8)) { if (hex_in(l + 8, &bl->rex, sizeof bl->rex)) ERR("%s: bad rex.raw", path); got |= 2; }
        else if (!strncmp(l, "taken_at=", 9)) bl->taken_at = atol(l + 9);
        else if (!strncmp(l, "sns.hcg_on=", 11)) h->hcg_on = atoi(l + 11) == 1;
        else if (!strncmp(l, "gpio.ircut_night=", 17)) h->ircut_night = atoi(l + 17) == 1;
        else if (!strncmp(l, "vpss.nr3d_off=", 14)) h->nr3d_off = atoi(l + 14) == 1;
        else if (!strncmp(l, "isp.bl.", 7) || !strncmp(l, "isp.hist.", 9)) {
            int bl_line = l[4] == 'b';
            char *eq = strchr(l, '=');
            if (!eq) continue;
            *eq = 0;
            int f = isp_field_by_name(l + (bl_line ? 7 : 9));
            if (f < 0) continue;
            if (bl_line) { bl->isp.v[f] = (HI_U32)strtoul(eq + 1, NULL, 0); bl->isp.valid |= IF_BIT(f); }
            else for (char *v = strtok(eq + 1, ","); v && h->in[f] < AE_HIST_VALS; v = strtok(NULL, ",")) h->iv[f][h->in[f]++] = (HI_U32)strtoul(v, NULL, 0);
        }
        else if (!strncmp(l, "hist.route=", 11)) {
            if (h->nr < AE_HIST_ROUTES && hex_in(l + 11, &h->r[h->nr], sizeof h->r[0]) == 0) h->nr++;
        } else if (!strncmp(l, "hist.", 5)) {
            char *eq = strchr(l, '=');
            if (!eq) continue;
            *eq = 0;
            int i = -1;
            for (int k = 0; k < TF_NBITS; k++) if (!strcmp(l + 5, FIELDS[k].name)) i = k;
            if (i < 0) continue;
            for (char *v = strtok(eq + 1, ","); v && h->n[i] < AE_HIST_VALS; v = strtok(NULL, ",")) h->v[i][h->n[i]++] = (HI_U32)strtoul(v, NULL, 0);
        }
    }
    if ((got & 3) == 3) {
        char e2[200];
        if (ae_sanity_exp(&bl->exp, e2, sizeof e2) || ae_sanity_route_ex(&bl->rex, e2, sizeof e2)) ERR("%s: baseline %s", path, e2);
        bl->valid = 1;
        strcpy(bl->source, "state");
    }
    return 0;
}
