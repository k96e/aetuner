/* be_vreg.c - direct VirtReg1 backend (fallback if MPI cannot be used).
 * Writes only the fields whose value changed, with the same encodings and the
 * same write order as HI_MPI_ISP_SetExposureAttr / SetAERouteAttrEx.
 * Never touches ISP hardware registers (AE weight table) - weights are not
 * part of what aetuner controls. */
#ifndef AE_NO_VREG
#include "backend.h"
#include "vreg_map.h"
#include "ae_logic.h"
#include "util.h"
#include <string.h>

static vreg_map_t g_m;
static int g_open;

static int vr_open(void)
{
    char err[200];
    if (g_open) return 0;
    if (vreg_map_open(&g_m, 1, err, sizeof err)) { LOGE("vreg: %s", err); return -2; }
    LOGI("vreg: AE block index %u phys %#lx via %s", g_m.ae_index, g_m.ae_phys, g_m.how);
    g_open = 1;
    return 0;
}

static int vr_get_exp(ISP_EXPOSURE_ATTR_S *e)
{
    if (!g_open) return (int)HI_ERR_ISP_NOT_INIT;
    vreg_decode_exp(&g_m, e);
    /* weights are not readable here: fill with a neutral table so the MPI checks pass */
    memset(e->stAuto.au8Weight, 1, sizeof e->stAuto.au8Weight);
    return 0;
}

static int vr_set_exp(const ISP_EXPOSURE_ATTR_S *n)
{
    if (!g_open) return (int)HI_ERR_ISP_NOT_INIT;
    char err[200];
    if (ae_validate_exp(n, err, sizeof err)) { LOGE("vreg: set_exp rejected: %s", err); return (int)HI_ERR_ISP_ILLEGAL_PARAM; }
    ISP_EXPOSURE_ATTR_S c;
    vreg_decode_exp(&g_m, &c);
    const ISP_AE_ATTR_S *a = &n->stAuto, *o = &c.stAuto;
#define W32(off, f) do { if (a->f != o->f) vr_wr32(&g_m, off, a->f); } while (0)
    if (n->bAERouteExValid != c.bAERouteExValid)
        vr_wr8(&g_m, VR_ROUTEEX_VALID, (vr_rd8(&g_m, VR_ROUTEEX_VALID) & ~1u) | (n->bAERouteExValid & 1));
    W32(VR_EXPT_MAX, stExpTimeRange.u32Max);
    W32(VR_EXPT_MIN, stExpTimeRange.u32Min);
    W32(VR_AG_MAX, stAGainRange.u32Max);
    W32(VR_AG_MIN, stAGainRange.u32Min);
    W32(VR_DG_MAX, stDGainRange.u32Max);
    W32(VR_DG_MIN, stDGainRange.u32Min);
    W32(VR_IDG_MAX, stISPDGainRange.u32Max);
    W32(VR_IDG_MIN, stISPDGainRange.u32Min);
    W32(VR_SG_MAX, stSysGainRange.u32Max);
    W32(VR_SG_MIN, stSysGainRange.u32Min);
    W32(VR_GAIN_TH, u32GainThreshold);
#undef W32
    if (a->u8Speed != o->u8Speed) vr_wr8(&g_m, VR_SPEED, a->u8Speed);
    if (a->u8Tolerance != o->u8Tolerance) vr_wr8(&g_m, VR_TOLERANCE, a->u8Tolerance);
    if (a->u8Compensation != o->u8Compensation) vr_wr8(&g_m, VR_COMPENSATION, a->u8Compensation);
    if (a->u16EVBias != o->u16EVBias) vr_wr16(&g_m, VR_EVBIAS, a->u16EVBias);
    if (a->enAEStrategyMode != o->enAEStrategyMode)
        vr_wr8(&g_m, VR_STRATEGY, (vr_rd8(&g_m, VR_STRATEGY) & ~3u) | (a->enAEStrategyMode & 3));
    if (a->enAEMode != o->enAEMode) vr_wr8(&g_m, VR_AE_MODE, a->enAEMode);
    if (a->stAntiflicker.bEnable != o->stAntiflicker.bEnable)
        vr_wr8(&g_m, VR_AF_CTRL, (vr_rd8(&g_m, VR_AF_CTRL) & 0xEF) | ((a->stAntiflicker.bEnable & 1) << 4));
    if (a->stAntiflicker.u8Frequency != o->stAntiflicker.u8Frequency) vr_wr8(&g_m, VR_AF_FREQ, a->stAntiflicker.u8Frequency);
    if (a->stAntiflicker.enMode != o->stAntiflicker.enMode)
        vr_wr8(&g_m, VR_AF_CTRL, (vr_rd8(&g_m, VR_AF_CTRL) & 0xFC) | (a->stAntiflicker.enMode & 3));
    /* manual exposure (1.2.0): values V+0x05c..0x068, op types in the u16 at V+0x056
     * (bit0 enOpType, bit3 ExpTime, bit9 AGain, bit10 DGain, bit11 ISPDGain - lib_hiae
     * SetExposureAttr 1a164..1a75c).  Values first, then the component op types, enOpType
     * last: the AE never runs a manual component with a stale value.  (The MPI writes
     * enOpType first; the end state is the same.) */
    {
        const ISP_ME_ATTR_S *m = &n->stManual, *om = &c.stManual;
        if (m->u32ExpTime != om->u32ExpTime) vr_wr32(&g_m, VR_ME_EXPTIME, m->u32ExpTime);
        if (m->u32AGain != om->u32AGain) vr_wr32(&g_m, VR_ME_AGAIN, m->u32AGain);
        if (m->u32DGain != om->u32DGain) vr_wr32(&g_m, VR_ME_DGAIN, m->u32DGain);
        if (m->u32ISPDGain != om->u32ISPDGain) vr_wr32(&g_m, VR_ME_ISPDGAIN, m->u32ISPDGain);
        HI_U32 ot = vr_rd16(&g_m, VR_OPTYPE_BITS), nt = ot;
        nt = (nt & ~(1u << 3)) | (((HI_U32)m->enExpTimeOpType & 1) << 3);
        nt = (nt & ~(1u << 9)) | (((HI_U32)m->enAGainOpType & 1) << 9);
        nt = (nt & ~(1u << 10)) | (((HI_U32)m->enDGainOpType & 1) << 10);
        nt = (nt & ~(1u << 11)) | (((HI_U32)m->enISPDGainOpType & 1) << 11);
        if (nt != ot) vr_wr16(&g_m, VR_OPTYPE_BITS, nt);
        if ((nt & 1) != ((HI_U32)n->enOpType & 1)) vr_wr16(&g_m, VR_OPTYPE_BITS, (nt & ~1u) | ((HI_U32)n->enOpType & 1));
    }
    /* any other difference is not something aetuner changes: report it */
    ISP_EXPOSURE_ATTR_S chk;
    vreg_decode_exp(&g_m, &chk);
    memcpy(chk.stAuto.au8Weight, n->stAuto.au8Weight, sizeof chk.stAuto.au8Weight);
    if (memcmp(&chk, n, sizeof chk)) LOGD("vreg: fields outside the controlled set differ (left untouched)");
    return 0;
}

static int vr_get_rex(ISP_AE_ROUTE_EX_S *r)
{
    if (!g_open) return (int)HI_ERR_ISP_NOT_INIT;
    vreg_decode_rex(&g_m, r);
    return 0;
}

static int vr_set_rex(const ISP_AE_ROUTE_EX_S *r)
{
    if (!g_open) return (int)HI_ERR_ISP_NOT_INIT;
    char err[200];
    int piris = (vr_rd16(&g_m, VR_IRIS_TYPE) & 3) == 1;
    int fnoex = vr_rd8(&g_m, VR_FNOEX_VALID) & 1;
    if (ae_validate_route_ex(r, piris, fnoex, err, sizeof err)) { LOGE("vreg: route rejected: %s", err); return (int)HI_ERR_ISP_ILLEGAL_PARAM; }
    /* same sequence as HI_MPI_ISP_SetAERouteAttrEx (lib_hiae 1ecd8..1edbc) */
    vr_wr8(&g_m, VR_ROUTEEX_UPDATE, 0);
    vr_wr16(&g_m, VR_ROUTEEX_NUM, r->u32TotalNum & 0xFF);
    for (unsigned i = 0; i < r->u32TotalNum; i++) {
        unsigned b = VR_ROUTEEX_NODE + i * 20;
        const ISP_AE_ROUTE_EX_NODE_S *d = &r->astRouteExNode[i];
        vr_wr32(&g_m, b, d->u32IntTime);
        vr_wr32(&g_m, b + 4, d->u32Again);
        vr_wr32(&g_m, b + 8, d->u32Dgain);
        vr_wr32(&g_m, b + 12, d->u32IspDgain);
        vr_wr32(&g_m, b + 16, d->enIrisFNO);
        vr_wr16(&g_m, VR_ROUTEEX_FNOLIN + i * 2, d->u32IrisFNOLin);
    }
    vr_wr8(&g_m, VR_ROUTEEX_UPDATE, 1);
    return 0;
}

static int vr_get_route(ISP_AE_ROUTE_S *r)
{
    if (!g_open) return (int)HI_ERR_ISP_NOT_INIT;
    vreg_decode_route(&g_m, r);
    return 0;
}

static int vr_set_route(const ISP_AE_ROUTE_S *r)
{
    (void)r;
    LOGE("vreg: set_route is not implemented (aetuner never changes the non-ex route)");
    return (int)HI_ERR_ISP_ILLEGAL_PARAM;
}

static int vr_query(ISP_EXP_INFO_S *q)
{
    if (!g_open) return (int)HI_ERR_ISP_NOT_INIT;
    vreg_decode_query(&g_m, q);
    return 0;
}

const struct ae_backend be_vreg = {
    "vreg", vr_open, vr_get_exp, vr_set_exp, vr_get_rex, vr_set_rex,
    vr_get_route, vr_set_route, vr_query, NULL
};
#endif
