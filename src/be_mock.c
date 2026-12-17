/* be_mock.c - in-memory backend for qemu / dry runs.
 * Initial state = device values (handoff appendix A + vreg_single_reads.txt).
 * tick() emulates robcat:
 *   - every revert_s seconds: Sony385_SetDayParam (ExpTimeRange.Max=10000,
 *     5-node factory route, comp 68, RouteExValid=1)          -> must be re-applied
 *   - every 3 s: ISO thread changes comp/EVBias (not controlled) -> must be ignored
 *   - mock_race=N: the next N Sets are undone ~1 tick later by an emulated stale
 *     robcat Get/Set (robcat Gets, we Set, robcat Sets its old copy)
 * query() emulates the AE result for a fixed dark scene by walking the route, with the
 * device's shutter quantisation (Lines500ms 16890; floor to whole lines, then floor to
 * whole flicker half-periods; fixfps: at most VMAX-2 lines).
 * AETUNER_MOCK_STATE=<file>: share the mock ISP state between processes (tests only).
 * 1.2.0: manual exposure (enOpType/stManual) is honoured by query(); slow shutter is
 * limited to VMAX 0xFFFF (65533 lines); ISP modules NR / DP / YUV sharpen / Bayer sharpen
 * with robcat's SetDayParam resetting sharpen + dynamic DPC.  Fault injection:
 *   AETUNER_MOCK_ISP_ABI=<module>    its Get writes 64 bytes past sizeof (layout mismatch)
 *   AETUNER_MOCK_ISP_NOSYS=<module>  its MPIs are missing (symbol not in libisp.so)
 * 1.3.0: sensor register 0x3009 (HCG switch, sns.h).  HCG on doubles the sensitivity seen by
 * query() (the AE needs half the gain).  Fault injection:
 *   AETUNER_MOCK_SNS_REG=<v>         value after "sensor init" (default 0x02)
 *   AETUNER_MOCK_SNS_FAIL=read|write|all   I2C transfers fail with -EIO
 *   AETUNER_MOCK_SNS_STUCK=1         writes are acknowledged but do not change the register
 *   AETUNER_MOCK_SNS_REINIT_S=<n>    every n s the sensor is re-initialised (robcat restart)
 * 1.5.0: GPIO7 (IR-CUT on bit 7, ircut.h), boot state day (DATA 0x80, DIR 0x80).  Fault injection:
 *   AETUNER_MOCK_IRCUT_DIR=<v>       value of the GPIO7 direction register (bit 7 = 0: not an output)
 *   AETUNER_MOCK_IRCUT_FAIL=1        /dev/mem cannot be opened (-EACCES)
 * 1.6.1: slow shutter frame length as lib_hiae computes it (SLOW_SHUTTER.md): E (lines x gain,
 * 1024 = 1x) is frozen when enOpType goes auto -> manual (the scene's need at that moment); the
 * frame is clamp(E / u32GainThreshold, ExpTimeRange.Min, Max) lines + 2 (25 fps at least) and
 * the manual shutter is limited to ExpTimeRange and to the frame.
 * 1.6.0: VPSS group 0 attributes (vpss.h) as on the device: 1920x1080 SP420, bNrEn 1, 2 reference
 * frames.  Fault injection:
 *   AETUNER_MOCK_NR3D_FAIL=open|get|set   no /dev/vpss (-ENOENT) | Get fails (-EIO) | Set refused (HI_ERR_VPSS_NOT_PERM)
 *   AETUNER_MOCK_NR3D_LAYOUT=bad     Get returns a structure that does not look like the video group
 *   AETUNER_MOCK_NR3D_STUCK=1        Set is acknowledged but does not change anything
 *   AETUNER_MOCK_NR3D_RECREATE_S=<n> every n s robcat "re-creates" the group (bNrEn back to 1) */
#ifndef AE_NO_MOCK
#include "backend.h"
#include "ae_logic.h"
#include "isp_mod.h"
#include "util.h"
#include "sns.h"
#include "ircut.h"
#include "vpss.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static ISP_EXPOSURE_ATTR_S m_exp;
static ISP_AE_ROUTE_EX_S   m_rex;
static ISP_AE_ROUTE_S      m_route;
static int  m_inited, m_revert_s, m_jitter = 1;
static long long m_last_revert, m_last_jitter;
static double m_need = 542000.0;   /* exposure need of the dark scene, us * gain */
static double m_frozen_e = -1;     /* AE's E (lines * gain, 1024 = 1x) saved at auto -> manual; < 0: not yet */
static unsigned m_sets, m_reverts;
static int m_race;                           /* remaining stale-Set reverts to emulate */
static int m_race_pending;
static ISP_EXPOSURE_ATTR_S m_race_exp;       /* robcat's stale copy */
static ISP_AE_ROUTE_EX_S   m_race_rex;
static unsigned m_races_done;
#define MOCK_L500 16890u                     /* device: Lines500ms at 25 fps */
static const char *m_state_path;
static ISP_NR_ATTR_S            m_nr;
static ISP_DP_ATTR_S            m_dp;
static ISP_YUV_SHARPEN_ATTR_S   m_ys;
static ISP_BAYER_SHARPEN_ATTR_S m_bs;
static unsigned m_isp_sets;
static unsigned m_sns = SNS_LCG_VAL, m_sns_init = SNS_LCG_VAL;   /* IMX385 0x3009 */
static int m_sns_reinit_s;
static long long m_last_sns_reinit;
static unsigned m_gpio7 = IRCUT_BIT, m_gpio7_dir = IRCUT_BIT;   /* GPIO7 DATA / DIR: day */
static unsigned m_vpss[VPSS_ATTR_WORDS] = { 1920, 1080, 23, 0, 0, 1, 0, 2, 0, 0, 0, 1 };   /* VPSS group 0 */
static int m_vpss_recreate_s;
static long long m_last_vpss_recreate;
static void *isp_ptr(int m)
{
    switch (m) { case ISPM_NR: return &m_nr; case ISPM_DP: return &m_dp; case ISPM_YSHP: return &m_ys; case ISPM_BSHP: return &m_bs; }
    return NULL;
}

/* ---- optional cross-process state (tests: a second aetuner = "robcat") ---- */
#define MOCK_MAGIC 0x4d4f434bu
static void state_load(void)
{
    if (!m_state_path) return;
    FILE *f = fopen(m_state_path, "rb");
    if (!f) return;
    unsigned mg = 0;
    ISP_EXPOSURE_ATTR_S e; ISP_AE_ROUTE_EX_S x; ISP_AE_ROUTE_S r;
    if (fread(&mg, sizeof mg, 1, f) == 1 && mg == MOCK_MAGIC && fread(&e, sizeof e, 1, f) == 1 &&
        fread(&x, sizeof x, 1, f) == 1 && fread(&r, sizeof r, 1, f) == 1) {
        m_exp = e; m_rex = x; m_route = r;
        for (int m = 0; m < ISPM_N; m++) {
            unsigned char tmp[sizeof(ISP_DP_ATTR_S)];
            if (fread(tmp, isp_mod_size(m), 1, f) != 1) break;
            memcpy(isp_ptr(m), tmp, isp_mod_size(m));
        }
        unsigned v;
        if (fread(&v, sizeof v, 1, f) == 1) m_sns = v & 0xff;
        if (fread(&v, sizeof v, 1, f) == 1) m_gpio7 = v & 0xff;
        unsigned w[VPSS_ATTR_WORDS];
        if (fread(w, sizeof w, 1, f) == 1) memcpy(m_vpss, w, sizeof w);
        double fe;
        if (fread(&fe, sizeof fe, 1, f) == 1) m_frozen_e = fe;
    }
    fclose(f);
}
static void state_save(void)
{
    if (!m_state_path) return;
    char tmp[300];
    snprintf(tmp, sizeof tmp, "%s.%d", m_state_path, (int)getpid());
    FILE *f = fopen(tmp, "wb");
    if (!f) return;
    unsigned mg = MOCK_MAGIC;
    int ok = fwrite(&mg, sizeof mg, 1, f) == 1 && fwrite(&m_exp, sizeof m_exp, 1, f) == 1 &&
             fwrite(&m_rex, sizeof m_rex, 1, f) == 1 && fwrite(&m_route, sizeof m_route, 1, f) == 1;
    for (int m = 0; ok && m < ISPM_N; m++) ok = fwrite(isp_ptr(m), isp_mod_size(m), 1, f) == 1;
    if (ok) ok = fwrite(&m_sns, sizeof m_sns, 1, f) == 1;
    if (ok) ok = fwrite(&m_gpio7, sizeof m_gpio7, 1, f) == 1;
    if (ok) ok = fwrite(m_vpss, sizeof m_vpss, 1, f) == 1;
    if (ok) ok = fwrite(&m_frozen_e, sizeof m_frozen_e, 1, f) == 1;
    if (fclose(f) || !ok) { unlink(tmp); return; }
    rename(tmp, m_state_path);
}

static void factory_route(ISP_AE_ROUTE_EX_S *r)
{
    static const HI_U32 n[5][4] = {
        { 30, 1024, 1024, 1024 }, { 30, 16384, 1024, 1024 }, { 10000, 16384, 1024, 1024 },
        { 10000, 16384, 16384, 1024 }, { 10000, 16384, 16384, 4096 } };
    memset(r, 0, sizeof *r);
    r->u32TotalNum = 5;
    for (int i = 0; i < 5; i++) {
        r->astRouteExNode[i].u32IntTime = n[i][0];
        r->astRouteExNode[i].u32Again = n[i][1];
        r->astRouteExNode[i].u32Dgain = n[i][2];
        r->astRouteExNode[i].u32IspDgain = n[i][3];
        r->astRouteExNode[i].enIrisFNO = ISP_IRIS_F_NO_1_0;
        r->astRouteExNode[i].u32IrisFNOLin = 1;
    }
}

static void robcat_day_param(void)
{
    /* GetExposureAttr -> modify -> SetExposureAttr: the MPI refuses the whole Set when its
     * checks fail (1.6.1: ExpTimeRange.Min above 10000 us = slow shutter manual override) */
    ISP_EXPOSURE_ATTR_S e = m_exp;
    ISP_AE_ATTR_S *a = &e.stAuto;
    e.bAERouteExValid = HI_TRUE;
    a->u8Speed = 64;
    a->stExpTimeRange.u32Max = 10000;
    a->u8MaxHistOffset = 16;
    a->u8Compensation = 68;
    char err[200];
    if (ae_validate_exp(&e, err, sizeof err)) LOGI("mock: robcat SetDayParam SetExposureAttr refused by the MPI: %s", err);
    else m_exp = e;
    factory_route(&m_rex);
    /* SetDayParam also rewrites sharpen and defect pixel correction (Get/Set{DP,Sharpen,
     * YuvSharpen}Attr in ROBCAT_ANALYSIS.md); NR is not touched by robcat */
    m_dp.stDynamicAttr.bEnable = HI_TRUE;
    m_ys.bEnable = HI_TRUE;
    m_ys.enOpType = OP_TYPE_AUTO;
    m_bs.bEnable = HI_TRUE;
}

static void isp_init(void)
{
    memset(&m_nr, 0, sizeof m_nr);
    m_nr.bEnable = HI_TRUE; m_nr.enOpType = OP_TYPE_AUTO;
    m_nr.stManual.u8Thresh = 40;
    for (int i = 0; i < ISP_AUTO_STENGTH_NUM; i++) m_nr.stAuto.au8Thresh[i] = (HI_U8)(20 + 10 * i);
    memset(&m_dp, 0, sizeof m_dp);
    m_dp.stDynamicAttr.bEnable = HI_TRUE;
    m_dp.stDynamicAttr.u16Slope = 0x2c; m_dp.stDynamicAttr.u16Thresh = 0x40;
    m_dp.stDynamicAttr.u16LineThresh = 0x54; m_dp.stDynamicAttr.u16HpThresh = 0x60;
    m_dp.stDynamicAttr.u8BlendRatio = 0;
    m_dp.stStaticAttr.u16BrightCount = 3;
    m_dp.stStaticAttr.au32BrightTable[0] = (10u << 16) | 20; m_dp.stStaticAttr.au32BrightTable[1] = (300u << 16) | 400;
    m_dp.stStaticAttr.au32BrightTable[2] = (1000u << 16) | 1500;
    memset(&m_ys, 0, sizeof m_ys);
    m_ys.bEnable = HI_TRUE; m_ys.enOpType = OP_TYPE_AUTO;
    m_ys.stManual.u8TextureSt = 48; m_ys.stManual.u8EdgeSt = 64; m_ys.stManual.u8OverShoot = 64; m_ys.stManual.u8UnderShoot = 64;
    m_ys.stManual.u8JagCtrl = 16;
    for (int i = 0; i < ISP_AUTO_STENGTH_NUM; i++) {
        m_ys.stAuto.au8TextureSt[i] = (HI_U8)(64 - 3 * i); m_ys.stAuto.au8EdgeSt[i] = (HI_U8)(80 - 3 * i);
        m_ys.stAuto.au8JagCtrl[i] = 16;
    }
    memset(&m_bs, 0, sizeof m_bs);
    m_bs.bEnable = HI_TRUE; m_bs.enShpAlgSel = SHARPEN_TYPE; m_bs.enOpType = OP_TYPE_AUTO;
    m_bs.stManual.stShp.u8SharpenD = 64; m_bs.stManual.stShp.u8SharpenUd = 64; m_bs.stManual.stShp.u16LumaThd = 0x80;
    for (int i = 0; i < ISP_AUTO_STENGTH_NUM; i++) m_bs.stAuto.astShp[i].u16LumaThd = 0x80;
}

static void mock_init(void)
{
    if (m_inited) return;
    memset(&m_exp, 0, sizeof m_exp);
    ISP_AE_ATTR_S *a = &m_exp.stAuto;
    m_exp.bByPass = HI_FALSE;
    m_exp.enOpType = OP_TYPE_AUTO;
    m_exp.u8AERunInterval = 1;
    m_exp.bAERouteExValid = HI_TRUE;
    m_exp.stManual.u32ExpTime = 16384;
    m_exp.stManual.u32AGain = m_exp.stManual.u32DGain = m_exp.stManual.u32ISPDGain = 1024;
    a->stExpTimeRange.u32Max = 10000;   a->stExpTimeRange.u32Min = 30;
    a->stAGainRange.u32Max = 31744;     a->stAGainRange.u32Min = 1024;
    a->stDGainRange.u32Max = 128000;    a->stDGainRange.u32Min = 1024;
    a->stISPDGainRange.u32Max = 8192;   a->stISPDGainRange.u32Min = 1024;
    a->stSysGainRange.u32Max = 31744000; a->stSysGainRange.u32Min = 1024;
    a->u32GainThreshold = 31744000;
    a->u8Speed = 64; a->u8Tolerance = 2; a->u8Compensation = 36; a->u16EVBias = 1024;
    a->enAEStrategyMode = AE_EXP_HIGHLIGHT_PRIOR; a->u16HistRatioSlope = 128; a->u8MaxHistOffset = 16;
    a->enAEMode = AE_MODE_FIX_FRAME_RATE;
    a->stAntiflicker.bEnable = HI_TRUE; a->stAntiflicker.u8Frequency = 50; a->stAntiflicker.enMode = ISP_ANTIFLICKER_AUTO_MODE;
    a->stAEDelayAttr.u16BlackDelayFrame = 8;
    a->u32ExpValue = 0x10000;
    a->u16ISOCalCoef = 256;
    memset(a->au8Weight, 1, sizeof a->au8Weight);
    factory_route(&m_rex);
    memset(&m_route, 0, sizeof m_route);
    isp_init();
    const char *s = getenv("AETUNER_MOCK_NEED");
    if (s && atof(s) > 0) m_need = atof(s);
    s = getenv("AETUNER_MOCK_REVERT_S");      /* test harness: emulate robcat reverts */
    if (s && atoi(s) > 0 && !m_revert_s) m_revert_s = atoi(s);
    s = getenv("AETUNER_MOCK_RACE");
    if (s && atoi(s) > 0 && !m_race) m_race = atoi(s);
    s = getenv("AETUNER_MOCK_SNS_REG");
    if (s && *s) m_sns = m_sns_init = (unsigned)strtoul(s, NULL, 0) & 0xff;
    s = getenv("AETUNER_MOCK_SNS_REINIT_S");
    if (s && atoi(s) > 0) m_sns_reinit_s = atoi(s);
    s = getenv("AETUNER_MOCK_NR3D_RECREATE_S");
    if (s && atoi(s) > 0) m_vpss_recreate_s = atoi(s);
    s = getenv("AETUNER_MOCK_IRCUT_DIR");
    if (s && *s) m_gpio7_dir = (unsigned)strtoul(s, NULL, 0) & 0xff;
    m_last_revert = m_last_jitter = m_last_sns_reinit = m_last_vpss_recreate = now_ms();
    m_inited = 1;
    s = getenv("AETUNER_MOCK_STATE");
    if (s && *s) {
        m_state_path = s;
        if (access(s, F_OK) == 0) state_load(); else state_save();
    }
}

void mock_configure(int revert_period_s, int iso_jitter, int race)
{
    const char *s = getenv("AETUNER_MOCK_REVERT_S");
    m_revert_s = revert_period_s ? revert_period_s : (s ? atoi(s) : 0);
    m_jitter = iso_jitter;
    if (race >= 0) {                                  /* -1: keep the remaining count */
        s = getenv("AETUNER_MOCK_RACE");
        m_race = race ? race : (s ? atoi(s) : 0);
    }
}

/* robcat's thread did its Get before our Set: remember its (old) copy */
static void race_arm(void)
{
    if (m_race <= 0 || m_race_pending) return;
    m_race_exp = m_exp;
    m_race_rex = m_rex;
    m_race_pending = 1;
}

/* the AE's E for the dark scene in auto (what it saves at auto -> manual) */
static double scene_e(void)
{
    double need = m_sns & SNS_HCG_BIT ? m_need / 2 : m_need;
    return need / (500000.0 / MOCK_L500) * 1024.0;
}

/* ExpTimeRange / manual time -> lines as AeExtRegsRead does: (us * Lines500 + 250000) / 500000 */
static double ae_lines(HI_U32 us) { return (double)(((unsigned long long)us * MOCK_L500 + 250000u) / 500000u); }

static int mk_open(void) { mock_init(); LOGI("mock: backend ready (revert every %d s, scene need %.0f)", m_revert_s, m_need); return 0; }
static int mk_get_exp(ISP_EXPOSURE_ATTR_S *e) { mock_init(); state_load(); *e = m_exp; return 0; }
static int mk_get_rex(ISP_AE_ROUTE_EX_S *r) { mock_init(); state_load(); *r = m_rex; return 0; }
static int mk_get_route(ISP_AE_ROUTE_S *r) { mock_init(); state_load(); *r = m_route; return 0; }

static int mk_set_exp(const ISP_EXPOSURE_ATTR_S *e)
{
    char err[200];
    mock_init();
    if (ae_validate_exp(e, err, sizeof err)) { LOGE("mock: SetExposureAttr rejected: %s", err); return (int)HI_ERR_ISP_ILLEGAL_PARAM; }
    state_load();
    race_arm();
    if (m_exp.enOpType != OP_TYPE_MANUAL && e->enOpType == OP_TYPE_MANUAL) m_frozen_e = scene_e();
    m_exp = *e;
    m_sets++;
    state_save();
    return 0;
}

static int mk_set_rex(const ISP_AE_ROUTE_EX_S *r)
{
    char err[200];
    mock_init();
    if (ae_validate_route_ex(r, 0, 0, err, sizeof err)) { LOGE("mock: SetAERouteAttrEx rejected: %s", err); return (int)HI_ERR_ISP_ILLEGAL_PARAM; }
    state_load();
    race_arm();
    m_rex = *r;
    m_sets++;
    state_save();
    return 0;
}

static int mk_set_route(const ISP_AE_ROUTE_S *r) { mock_init(); state_load(); m_route = *r; state_save(); return 0; }

/* device shutter limit in lines (see ae_af_effective / ABI_CHECK.md "antiflicker") */
static double limit_lines(double t_us, const ISP_AE_ATTR_S *a, int slow)
{
    const double L = MOCK_L500;
    double lines = (double)(long long)(t_us * L / 500000.0);             /* floor to lines */
    double vmax = L * 2.0 / 25.0;                                        /* 25 fps frame */
    if (!slow && lines > (double)(long long)vmax - 2) lines = (double)(long long)vmax - 2;
    if (lines > AE_SNS_MAX_INT_LINES) lines = AE_SNS_MAX_INT_LINES;      /* VMAX 0xFFFF */
    if (a->stAntiflicker.bEnable && a->stAntiflicker.u8Frequency) {
        double f = a->stAntiflicker.u8Frequency;
        long long k = (long long)(lines * f / L);                         /* floor to half-periods */
        if (k == 0 && lines * 256.0 >= (double)(long long)(L * 4864.0 / (20.0 * f))) k = 1;   /* >= 0.95 period */
        if (k >= 1) lines = (double)(long long)(k * L / f);
    }
    return lines;
}

/* emulate the AE result: walk the (limited) route until the exposure need is met */
static int mk_query(ISP_EXP_INFO_S *q)
{
    mock_init();
    memset(q, 0, sizeof *q);
    const ISP_AE_ATTR_S *a = &m_exp.stAuto;
    int slow = a->enAEMode == AE_MODE_SLOW_SHUTTER;
    const double L = MOCK_L500;
    double line_us = 500000.0 / L;
    double frame_us = 40000.0;
    double tmax = limit_lines(a->stExpTimeRange.u32Max, a, slow) * line_us;
    ISP_AE_ROUTE_EX_S r = m_rex;
    if (!m_exp.bAERouteExValid || !r.u32TotalNum) {
        /* "sdk" default: shutter first, then again, dgain, ispdgain */
        ae_route_auto(a->stExpTimeRange.u32Min, a->stExpTimeRange.u32Max, a->stAGainRange.u32Max,
                      a->stDGainRange.u32Max, a->stISPDGainRange.u32Max, NULL, &r);
    }
    /* actual route (as Query reports it): node times limited like the shutter */
    for (unsigned i = 0; i < r.u32TotalNum && i < 16; i++) {
        double nt = r.astRouteExNode[i].u32IntTime;
        double ql = limit_lines(nt, a, slow) * line_us;
        if (ql < nt - line_us) nt = ql;               /* floored to whole half-periods */
        if (nt > tmax) nt = tmax;
        r.astRouteExNode[i].u32IntTime = (HI_U32)nt;
    }
    double need = m_sns & SNS_HCG_BIT ? m_need / 2 : m_need;   /* HCG: twice the sensitivity */
    double t = a->stExpTimeRange.u32Min, ag = 1, dg = 1, ig = 1;
    double agmax = a->stAGainRange.u32Max / 1024.0, dgmax = a->stDGainRange.u32Max / 1024.0, igmax = a->stISPDGainRange.u32Max / 1024.0;
    int sat = 1;
    for (unsigned i = 0; i < r.u32TotalNum; i++) {
        const ISP_AE_ROUTE_EX_NODE_S *d = &r.astRouteExNode[i];
        double nt = d->u32IntTime < tmax ? d->u32IntTime : tmax;
        double na = d->u32Again / 1024.0, nd = d->u32Dgain / 1024.0, ni = d->u32IspDgain / 1024.0;
        if (na > agmax) na = agmax;
        if (nd > dgmax) nd = dgmax;
        if (ni > igmax) ni = igmax;
        double e0 = t * ag * dg * ig, e1 = nt * na * nd * ni;
        if (need <= e1 && e1 > 0) {
            double f = e1 > e0 ? (need - e0) / (e1 - e0) : 1.0;
            if (f < 0) f = 0;
            t = t + (nt - t) * f; ag = ag + (na - ag) * f; dg = dg + (nd - dg) * f; ig = ig + (ni - ig) * f;
            sat = 0;
            break;
        }
        t = nt; ag = na; dg = nd; ig = ni;
    }
    if (a->stAntiflicker.bEnable && a->stAntiflicker.u8Frequency) {   /* AE quantises the shutter */
        /* whole half-periods (1 line tolerance: t may already be floor(k*L/f) lines) */
        double f = a->stAntiflicker.u8Frequency;
        long long k = (long long)((t + line_us) * 2.0 * f / 1e6);
        double qt = k >= 1 ? (double)(long long)(k * L / f) * line_us : t;
        if (qt > 0 && qt < t - line_us) { ag *= t / qt; t = qt; if (ag > agmax) { dg *= ag / agmax; ag = agmax; } }
    }
    double man_frame = 0;                         /* manual slow shutter: frame length in lines */
    if (m_exp.enOpType == OP_TYPE_MANUAL) {
        /* manual components replace the AE's choice; the shutter is limited by the frame
         * (fixfps: VMAX-2 lines at 25 fps, slow shutter: VMAX up to 0xFFFF) but not
         * quantised to flicker periods */
        const ISP_ME_ATTR_S *me = &m_exp.stManual;
        if (me->enExpTimeOpType == OP_TYPE_MANUAL) {
            /* lib_hiae: the manual time is clamped to ExpTimeRange (V+0x056 bit 12, set by
             * AeExtRegsDefault) and to the frame of AeCalcSlowFrameRate (SLOW_SHUTTER.md 1-2) */
            double lines = ae_lines(me->u32ExpTime);
            double minl = ae_lines(a->stExpTimeRange.u32Min), maxl = ae_lines(a->stExpTimeRange.u32Max);
            if (lines > maxl) lines = maxl;
            if (lines < minl) lines = minl;
            double base = (double)(long long)(L * 2.0 / 25.0), frame = base;
            if (slow && maxl > base - 2) {
                double th = a->u32GainThreshold, e = m_frozen_e >= 0 ? m_frozen_e : scene_e();
                if (th < a->stSysGainRange.u32Min) th = a->stSysGainRange.u32Min;
                if (th > a->stSysGainRange.u32Max) th = a->stSysGainRange.u32Max;
                if (th < 1) th = 1;
                double fl = (double)(long long)(e / th);
                if (fl > maxl) fl = maxl;
                if (fl < minl) fl = minl;
                if (fl >= base - 2) frame = fl + 2;
            }
            if (frame > AE_SNS_MAX_INT_LINES + 2) frame = AE_SNS_MAX_INT_LINES + 2;   /* VMAX 0xFFFF */
            if (lines > frame - 2) lines = frame - 2;
            if (lines < 1) lines = 1;
            t = lines * line_us;
            if (frame > base) man_frame = frame;
        }
        if (me->enAGainOpType == OP_TYPE_MANUAL) ag = (me->u32AGain < 31744 ? me->u32AGain : 31744) / 1024.0;
        if (me->enDGainOpType == OP_TYPE_MANUAL) dg = (me->u32DGain < 128000 ? me->u32DGain : 128000) / 1024.0;
        if (me->enISPDGainOpType == OP_TYPE_MANUAL) ig = (me->u32ISPDGain < 8192 ? me->u32ISPDGain : 8192) / 1024.0;
        sat = 0;
    }
    double fps = 25.0;
    if (man_frame) fps = 1e6 / (man_frame * line_us);
    else if (slow && t > frame_us) fps = 1e6 / (t + line_us);
    q->u32ExpTime = (HI_U32)t;
    q->u32LongExpTime = q->u32ExpTime;
    q->u32AGain = (HI_U32)(ag * 1024);
    q->u32DGain = (HI_U32)(dg * 1024);
    q->u32ISPDGain = (HI_U32)(ig * 1024);
    double sysg = ag * dg * ig;
    q->u32Exposure = (HI_U32)(t * sysg / 10.0);
    q->bExposureIsMAX = sat ? HI_TRUE : HI_FALSE;
    q->s16HistError = sat ? -40 : 1;
    q->u8AveLum = sat ? 40 : 72;
    q->u32LinesPer500ms = (HI_U32)(fps / 25.0 * L + 0.5);
    q->u32Fps = (HI_U32)(fps * 100 + 0.5);
    q->u32ISO = (HI_U32)(sysg * 100);
    q->u32ISOCalibrate = q->u32ISO;
    q->u32RefExpRatio = 64;
    q->u32FirstStableTime = 1280000;
    q->stAERouteEx = r;
    return 0;
}

static void mk_tick(long long now)
{
    mock_init();
    state_load();
    if (m_race_pending) {                    /* robcat's stale Set lands */
        m_race_pending = 0;
        m_race--;
        m_races_done++;
        m_exp = m_race_exp;
        m_rex = m_race_rex;
        state_save();
        LOGI("mock: robcat stale Set emulated (#%u, %d left): our write was overwritten", m_races_done, m_race);
    }
    if (m_revert_s > 0 && now - m_last_revert >= (long long)m_revert_s * 1000) {
        m_last_revert = now;
        m_reverts++;
        robcat_day_param();
        state_save();
        LOGI("mock: robcat Sony385_SetDayParam emulated (#%u): exp_max=10000, factory route", m_reverts);
    }
    if (m_sns_reinit_s > 0 && now - m_last_sns_reinit >= (long long)m_sns_reinit_s * 1000) {
        m_last_sns_reinit = now;
        m_sns = m_sns_init;
        state_save();
        LOGI("mock: sensor re-initialised: 0x3009=0x%02x", m_sns);
    }
    if (m_vpss_recreate_s > 0 && now - m_last_vpss_recreate >= (long long)m_vpss_recreate_s * 1000) {
        m_last_vpss_recreate = now;
        m_vpss[VGA_NR] = 1;
        state_save();
        LOGI("mock: robcat re-created VPSS group 0 (bNrEn = 1)");
    }
    if (m_jitter && now - m_last_jitter >= 3000) {
        m_last_jitter = now;
        ISP_AE_ATTR_S *a = &m_exp.stAuto;
        a->u8Compensation = a->u8Compensation == 36 ? 29 : 36;   /* ISO thread / face tracking */
        a->u16EVBias = a->u16EVBias == 1024 ? 1400 : 1024;
        state_save();
    }
}

static int env_names(const char *var, int m)
{
    const char *s = getenv(var);
    if (!s || !*s) return 0;
    if (!strcmp(s, "all")) return 1;
    size_t l = strlen(isp_mod_name(m));
    for (const char *p = s; (p = strstr(p, isp_mod_name(m))) != NULL; p += l)
        if ((p == s || p[-1] == ',') && (p[l] == 0 || p[l] == ',')) return 1;
    return 0;
}

static int mk_isp_get(int m, void *p)
{
    mock_init();
    if (m < 0 || m >= ISPM_N) return (int)HI_ERR_ISP_ILLEGAL_PARAM;
    if (env_names("AETUNER_MOCK_ISP_NOSYS", m)) return ISP_E_NOSYS;
    state_load();
    memcpy(p, isp_ptr(m), isp_mod_size(m));
    if (env_names("AETUNER_MOCK_ISP_ABI", m)) memset((unsigned char *)p + isp_mod_size(m), 0, 64);   /* larger device struct */
    return 0;
}

static int mk_isp_set(int m, const void *p)
{
    char err[200];
    mock_init();
    if (m < 0 || m >= ISPM_N) return (int)HI_ERR_ISP_ILLEGAL_PARAM;
    if (env_names("AETUNER_MOCK_ISP_NOSYS", m)) return ISP_E_NOSYS;
    if (isp_validate(m, p, err, sizeof err)) { LOGE("mock: %s rejected: %s", isp_mod_mpi(m, 1), err); return (int)HI_ERR_ISP_ILLEGAL_PARAM; }
    state_load();
    memcpy(isp_ptr(m), p, isp_mod_size(m));
    m_isp_sets++;
    state_save();
    return 0;
}

/* ---- emulated IMX385 on I2C (only 0x3009 exists) ---- */
static int sns_fail(const char *op)
{
    const char *s = getenv("AETUNER_MOCK_SNS_FAIL");
    return s && (!strcmp(s, "all") || strstr(s, op));
}
static int mk_sns_read(unsigned reg, unsigned *val)
{
    mock_init();
    if (sns_fail("read")) return -EIO;
    if (reg != SNS_HCG_REG) return -ENXIO;
    state_load();
    *val = m_sns;
    return 0;
}
static int mk_sns_write(unsigned reg, unsigned val)
{
    mock_init();
    if (sns_fail("write")) return -EIO;
    if (reg != SNS_HCG_REG) return -ENXIO;
    const char *s = getenv("AETUNER_MOCK_SNS_STUCK");
    if (s && atoi(s) > 0) return 0;
    state_load();
    m_sns = val & 0xff;
    state_save();
    return 0;
}
const sns_io_t sns_io_mock = { "mock", mk_sns_read, mk_sns_write };

/* ---- emulated GPIO7 (IR-CUT on bit 7) ---- */
static int ircut_fail(void)
{
    const char *s = getenv("AETUNER_MOCK_IRCUT_FAIL");
    return s && atoi(s) > 0;
}
static int mk_ircut_read(unsigned *data, unsigned *dir)
{
    mock_init();
    if (ircut_fail()) return -EACCES;
    state_load();
    *data = m_gpio7;
    *dir = m_gpio7_dir;
    return 0;
}
static int mk_ircut_write(int night)
{
    mock_init();
    if (ircut_fail()) return -EACCES;
    state_load();
    m_gpio7 = night ? m_gpio7 & ~IRCUT_BIT : m_gpio7 | IRCUT_BIT;   /* masked write: bit 7 only */
    state_save();
    return 0;
}
const ircut_io_t ircut_io_mock = { "mock", mk_ircut_read, mk_ircut_write };

/* ---- emulated /dev/vpss (group 0 attributes) ---- */
static int nr3d_fail(const char *op)
{
    const char *s = getenv("AETUNER_MOCK_NR3D_FAIL");
    return s && (!strcmp(s, "all") || strstr(s, op));
}
static int mk_vpss_get(int grp, unsigned w[VPSS_ATTR_WORDS])
{
    mock_init();
    if (nr3d_fail("open")) return -ENOENT;
    if (nr3d_fail("get")) return -EIO;
    if (grp != 0) return (int)0xa0078005u;                       /* HI_ERR_VPSS_UNEXIST */
    state_load();
    memcpy(w, m_vpss, sizeof m_vpss);
    const char *s = getenv("AETUNER_MOCK_NR3D_LAYOUT");
    if (s && !strcmp(s, "bad")) { w[VGA_MAXW] = 0; w[VGA_NR] = 7; }
    return 0;
}
static int mk_vpss_set(int grp, const unsigned w[VPSS_ATTR_WORDS])
{
    mock_init();
    if (nr3d_fail("open")) return -ENOENT;
    if (nr3d_fail("set")) return (int)0xa0078009u;               /* HI_ERR_VPSS_NOT_PERM */
    if (grp != 0) return (int)0xa0078005u;
    const char *s = getenv("AETUNER_MOCK_NR3D_STUCK");
    if (s && atoi(s) > 0) return 0;
    state_load();
    if (w[VGA_MAXW] != m_vpss[VGA_MAXW] || w[VGA_MAXH] != m_vpss[VGA_MAXH] || w[VGA_NR] > 1) return (int)0xa0078003u;   /* ILLEGAL_PARAM */
    memcpy(m_vpss, w, sizeof m_vpss);
    state_save();
    return 0;
}
const vpss_io_t vpss_io_mock = { "mock", mk_vpss_get, mk_vpss_set };

const struct ae_backend be_mock = {
    "mock", mk_open, mk_get_exp, mk_set_exp, mk_get_rex, mk_set_rex,
    mk_get_route, mk_set_route, mk_query, mk_tick, mk_isp_get, mk_isp_set
};
#endif
