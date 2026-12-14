/* vreg_map.c - VirtReg lookup/mapping and field decoders.
 * Address lookup uses exactly what libisp's VReg_GetVirtAddr does:
 *   ioctl(/dev/isp_dev, VREG_DRV_GETADDR {size, base, phys, virt}) -> phys
 * and is cross-checked against /proc/media-mem (names VirtReg0/1). */
#ifndef AE_NO_VREG
#include "vreg_map.h"
#include "util.h"
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

typedef struct { HI_U32 size, base, phys, virt; } vreg_args_t;   /* 16 bytes, _IOWR('I',0xa3,16) */

int mediamem_find(const char *name, unsigned long *phys, unsigned long *len)
{
    static char buf[32768];
    if (read_file("/proc/media-mem", buf, sizeof buf) < 0) return -1;
    char want[64];
    snprintf(want, sizeof want, "name=\"%s\"", name);
    for (char *l = buf; l && *l;) {
        char *nl = strchr(l, '\n');
        if (nl) *nl = 0;
        unsigned long a, b;
        if (strstr(l, want) && sscanf(strstr(l, "phys("), "phys(0x%lx, 0x%lx)", &a, &b) == 2) {
            *phys = a;
            *len = b - a + 1;
            if (nl) *nl = '\n';
            return 0;
        }
        if (nl) { *nl = '\n'; l = nl + 1; } else break;
    }
    return -1;
}

static int getaddr(int fd, HI_U32 base, unsigned long *phys)
{
    vreg_args_t a = { 0, base, 0, 0 };
    if (ioctl(fd, AE_IOC_VREG_DRV_GETADDR, &a) != 0) return -1;
    *phys = a.phys;
    return a.phys ? 0 : -1;
}

static volatile HI_U32 *map_phys(int fd, unsigned long phys, size_t len, int rw)
{
    void *p = mmap(NULL, len, rw ? (PROT_READ | PROT_WRITE) : PROT_READ, MAP_SHARED, fd, (off_t)phys);
    return p == MAP_FAILED ? NULL : (volatile HI_U32 *)p;
}

int vreg_map_open(vreg_map_t *m, int rw, char *err, size_t n)
{
    memset(m, 0, sizeof *m);
    m->fd_mem = -1;
    m->rw = rw;
    unsigned long mm0 = 0, mm0len = 0, mm1 = 0, mm1len = 0;
    int have_mm0 = mediamem_find("VirtReg0", &mm0, &mm0len) == 0;
    int have_mm1 = mediamem_find("VirtReg1", &mm1, &mm1len) == 0;
    m->mm_ae_phys = have_mm1 ? mm1 : 0;

    int fd = open("/dev/isp_dev", O_RDONLY);
    unsigned long p0 = 0;
    int ioc0 = fd >= 0 && getaddr(fd, AE_VREG_ISP0_BASE, &p0) == 0;
    if (!ioc0 && !have_mm0) {
        if (fd >= 0) close(fd);
        snprintf(err, n, "cannot locate ISP0 VirtReg (ioctl GETADDR failed and no VirtReg0 in /proc/media-mem)");
        return -1;
    }
    if (ioc0 && have_mm0 && p0 != mm0) {
        if (fd >= 0) close(fd);
        snprintf(err, n, "ISP0 VirtReg mismatch: ioctl %#lx vs media-mem %#lx", p0, mm0);
        return -1;
    }
    m->isp0_phys = ioc0 ? p0 : mm0;
    m->fd_mem = open("/dev/mem", (rw ? O_RDWR : O_RDONLY) | O_SYNC);
    if (m->fd_mem < 0) { if (fd >= 0) close(fd); snprintf(err, n, "open /dev/mem failed"); return -1; }
    m->isp0 = map_phys(m->fd_mem, m->isp0_phys, 0x10000, 0);
    if (!m->isp0) { if (fd >= 0) close(fd); vreg_map_close(m); snprintf(err, n, "mmap ISP0 VirtReg failed"); return -1; }
    m->ae_index = (m->isp0[AE_VREG_ALG_SEL >> 2] >> 8) & 0xFF;
    if (m->ae_index > 15) { if (fd >= 0) close(fd); vreg_map_close(m); snprintf(err, n, "AE lib index %u implausible", m->ae_index); return -1; }

    unsigned long pa = 0;
    int ioc1 = fd >= 0 && getaddr(fd, AE_VREG_AE_BASE + (m->ae_index << 12), &pa) == 0;
    if (fd >= 0) close(fd);
    if (ioc1) {
        if (have_mm1 && m->ae_index == 0 && pa != mm1) {
            vreg_map_close(m);
            snprintf(err, n, "AE VirtReg mismatch: ioctl %#lx vs media-mem VirtReg1 %#lx", pa, mm1);
            return -1;
        }
        snprintf(m->how, sizeof m->how, "ioctl GETADDR%s", have_mm1 ? " (= media-mem VirtReg1)" : "");
    } else if (have_mm1 && m->ae_index == 0 && mm1len == 0x1000) {
        pa = mm1;
        snprintf(m->how, sizeof m->how, "media-mem VirtReg1");
    } else {
        vreg_map_close(m);
        snprintf(err, n, "cannot locate AE VirtReg (index %u)", m->ae_index);
        return -1;
    }
    m->ae_phys = pa;
    m->ae = map_phys(m->fd_mem, pa, 0x1000, rw);
    if (!m->ae) { vreg_map_close(m); snprintf(err, n, "mmap AE VirtReg failed"); return -1; }
    return 0;
}

void vreg_map_close(vreg_map_t *m)
{
    if (m->ae) munmap((void *)m->ae, 0x1000);
    if (m->isp0) munmap((void *)m->isp0, 0x10000);
    if (m->fd_mem >= 0) close(m->fd_mem);
    m->ae = m->isp0 = NULL;
    m->fd_mem = -1;
}

/* ---- decoders: one line per field, offsets/encodings from HI_MPI_ISP_GetExposureAttr ---- */
void vreg_decode_exp(const vreg_map_t *m, ISP_EXPOSURE_ATTR_S *e)
{
    memset(e, 0, sizeof *e);
    ISP_AE_ATTR_S *a = &e->stAuto;
    e->bByPass = (HI_BOOL)(vr_rd8(m, VR_BYPASS) & 1);
    e->bHistStatAdjust = (HI_BOOL)(vr_rd16(m, VR_HIST_STAT_ADJ) & 1);
    e->bAERouteExValid = (HI_BOOL)(vr_rd8(m, VR_ROUTEEX_VALID) & 1);
    HI_U32 ot = vr_rd16(m, VR_OPTYPE_BITS);
    e->enOpType = (ot & 1) ? OP_TYPE_MANUAL : OP_TYPE_AUTO;
    e->u8AERunInterval = (HI_U8)vr_rd8(m, VR_RUN_INTERVAL);
    e->stManual.enExpTimeOpType = (ISP_OP_TYPE_E)((ot >> 3) & 1);
    e->stManual.enAGainOpType = (ISP_OP_TYPE_E)((ot >> 9) & 1);
    e->stManual.enDGainOpType = (ISP_OP_TYPE_E)((ot >> 10) & 1);
    e->stManual.enISPDGainOpType = (ISP_OP_TYPE_E)((ot >> 11) & 1);
    e->stManual.u32ExpTime = vr_rd32(m, VR_ME_EXPTIME);
    e->stManual.u32AGain = vr_rd32(m, VR_ME_AGAIN);
    e->stManual.u32DGain = vr_rd32(m, VR_ME_DGAIN);
    e->stManual.u32ISPDGain = vr_rd32(m, VR_ME_ISPDGAIN);
    a->stExpTimeRange.u32Max = vr_rd32(m, VR_EXPT_MAX);
    a->stExpTimeRange.u32Min = vr_rd32(m, VR_EXPT_MIN);
    a->stAGainRange.u32Max = vr_rd32(m, VR_AG_MAX);
    a->stAGainRange.u32Min = vr_rd32(m, VR_AG_MIN);
    a->stDGainRange.u32Max = vr_rd32(m, VR_DG_MAX);
    a->stDGainRange.u32Min = vr_rd32(m, VR_DG_MIN);
    a->stISPDGainRange.u32Max = vr_rd32(m, VR_IDG_MAX);
    a->stISPDGainRange.u32Min = vr_rd32(m, VR_IDG_MIN);
    a->stSysGainRange.u32Max = vr_rd32(m, VR_SG_MAX);
    a->stSysGainRange.u32Min = vr_rd32(m, VR_SG_MIN);
    a->u32GainThreshold = vr_rd32(m, VR_GAIN_TH);
    a->u8Speed = (HI_U8)vr_rd8(m, VR_SPEED);
    a->u16BlackSpeedBias = (HI_U16)vr_rd16(m, VR_BLACK_SPEED_BIAS);
    a->u8Tolerance = (HI_U8)vr_rd8(m, VR_TOLERANCE);
    a->u8Compensation = (HI_U8)vr_rd8(m, VR_COMPENSATION);
    a->u16EVBias = (HI_U16)vr_rd16(m, VR_EVBIAS);
    HI_U32 st = vr_rd8(m, VR_STRATEGY) & 3;
    a->enAEStrategyMode = (ISP_AE_STRATEGY_E)(st > 1 ? 2 : st);
    a->u16HistRatioSlope = (HI_U16)vr_rd16(m, VR_HIST_SLOPE);
    a->u8MaxHistOffset = (HI_U8)vr_rd8(m, VR_MAX_HIST_OFS);
    HI_U32 md = vr_rd8(m, VR_AE_MODE);
    a->enAEMode = (ISP_AE_MODE_E)(md > 1 ? 2 : md);
    HI_U32 af = vr_rd8(m, VR_AF_CTRL);
    a->stAntiflicker.bEnable = (HI_BOOL)((af >> 4) & 1);
    a->stAntiflicker.u8Frequency = (HI_U8)vr_rd8(m, VR_AF_FREQ);
    a->stAntiflicker.enMode = (ISP_ANTIFLICKER_MODE_E)((af & 3) > 1 ? 2 : (af & 3));
    a->stSubflicker.bEnable = (HI_BOOL)(vr_rd8(m, VR_SUBFLICKER_EN) & 1);
    a->stSubflicker.u8LumaDiff = (HI_U8)vr_rd8(m, VR_SUBFLICKER_LD);
    a->stAEDelayAttr.u16BlackDelayFrame = (HI_U16)vr_rd16(m, VR_BLACK_DELAY);
    a->stAEDelayAttr.u16WhiteDelayFrame = (HI_U16)vr_rd16(m, VR_WHITE_DELAY);
    a->bManualExpValue = (HI_BOOL)(vr_rd8(m, VR_MANUAL_EXPVAL_EN) & 1);
    a->u32ExpValue = vr_rd32(m, VR_EXPVALUE);
    HI_U32 fs = vr_rd8(m, VR_FSWDR_MODE) & 3;
    a->enFSWDRMode = (ISP_FSWDR_MODE_E)fs;
    a->bWDRQuick = (HI_BOOL)(vr_rd8(m, VR_WDR_QUICK) & 1);
    a->u16ISOCalCoef = (HI_U16)vr_rd16(m, VR_ISO_CAL);
    /* au8Weight lives in ISP hardware registers (0x113a0000+), not in VirtReg1: left 0 */
}

void vreg_decode_rex(const vreg_map_t *m, ISP_AE_ROUTE_EX_S *r)
{
    memset(r, 0, sizeof *r);
    r->u32TotalNum = vr_rd16(m, VR_ROUTEEX_NUM) & 0xFF;
    unsigned num = r->u32TotalNum > 16 ? 16 : r->u32TotalNum;
    for (unsigned i = 0; i < num; i++) {
        unsigned b = VR_ROUTEEX_NODE + i * 20;
        r->astRouteExNode[i].u32IntTime = vr_rd32(m, b);
        r->astRouteExNode[i].u32Again = vr_rd32(m, b + 4);
        r->astRouteExNode[i].u32Dgain = vr_rd32(m, b + 8);
        r->astRouteExNode[i].u32IspDgain = vr_rd32(m, b + 12);
        r->astRouteExNode[i].enIrisFNO = (ISP_IRIS_F_NO_E)vr_rd32(m, b + 16);
        r->astRouteExNode[i].u32IrisFNOLin = vr_rd16(m, VR_ROUTEEX_FNOLIN + i * 2);
    }
}

void vreg_decode_route(const vreg_map_t *m, ISP_AE_ROUTE_S *r)
{
    memset(r, 0, sizeof *r);
    r->u32TotalNum = vr_rd16(m, VR_ROUTE_NUM) & 0xFF;
    unsigned num = r->u32TotalNum > 16 ? 16 : r->u32TotalNum;
    for (unsigned i = 0; i < num; i++) {
        unsigned b = VR_ROUTE_NODE + i * 12;
        r->astRouteNode[i].u32IntTime = vr_rd32(m, b);
        r->astRouteNode[i].u32SysGain = vr_rd32(m, b + 4);
        r->astRouteNode[i].enIrisFNO = (ISP_IRIS_F_NO_E)vr_rd32(m, b + 8);
        r->astRouteNode[i].u32IrisFNOLin = vr_rd16(m, VR_ROUTE_FNOLIN + i * 2);
    }
}

void vreg_decode_query(const vreg_map_t *m, ISP_EXP_INFO_S *q)
{
    memset(q, 0, sizeof *q);
    q->u32ExpTime = vr_rd32(m, VR_CUR_EXPTIME);
    q->u32ShortExpTime = vr_rd32(m, VR_SHORT_EXPTIME);
    q->u32MedianExpTime = vr_rd32(m, VR_MEDIAN_EXPTIME);
    q->u32LongExpTime = vr_rd32(m, VR_LONG_EXPTIME);
    q->u32RefExpRatio = vr_rd16(m, VR_REF_EXP_RATIO);
    q->u32AGain = vr_rd32(m, VR_CUR_AGAIN);
    q->u32DGain = vr_rd32(m, VR_CUR_DGAIN);
    q->u32ISPDGain = vr_rd32(m, VR_CUR_ISPDGAIN);
    q->u32Exposure = vr_rd32(m, VR_CUR_EXPOSURE);
    q->bExposureIsMAX = (HI_BOOL)(vr_rd16(m, VR_EXP_IS_MAX) & 1);
    q->s16HistError = (HI_S16)vr_rd16(m, VR_HIST_ERROR);
    q->u32LinesPer500ms = vr_rd32(m, VR_LINES_500MS);
    q->u32PirisFNO = vr_rd32(m, VR_PIRIS_FNO);
    q->u32Fps = vr_rd32(m, VR_FPS);
    q->u32ISO = vr_rd32(m, VR_ISO);
    q->u32FirstStableTime = vr_rd32(m, VR_FIRST_STABLE);
    q->u32ISOCalibrate = vr_rd32(m, VR_ISO_CALIBRATE);
    unsigned rn = vr_rd16(m, VR_ACT_ROUTE_NUM) & 0xFF;
    q->stAERoute.u32TotalNum = rn > 16 ? 16 : rn;
    for (unsigned i = 0; i < q->stAERoute.u32TotalNum; i++) {
        unsigned b = VR_ACT_ROUTE_NODE + i * 12;
        q->stAERoute.astRouteNode[i].u32IntTime = vr_rd32(m, b);
        q->stAERoute.astRouteNode[i].u32SysGain = vr_rd32(m, b + 4);
        q->stAERoute.astRouteNode[i].enIrisFNO = (ISP_IRIS_F_NO_E)vr_rd32(m, b + 8);
        q->stAERoute.astRouteNode[i].u32IrisFNOLin = vr_rd16(m, VR_ACT_ROUTE_FNOLIN + i * 2);
    }
    unsigned xn = vr_rd8(m, VR_ACT_ROUTEEX_NUM);
    q->stAERouteEx.u32TotalNum = xn > 16 ? 16 : xn;
    for (unsigned i = 0; i < q->stAERouteEx.u32TotalNum; i++) {
        unsigned b = VR_ACT_ROUTEEX_NODE + i * 20;
        ISP_AE_ROUTE_EX_NODE_S *d = &q->stAERouteEx.astRouteExNode[i];
        d->u32IntTime = vr_rd32(m, b);
        d->u32Again = vr_rd32(m, b + 4);
        d->u32Dgain = vr_rd32(m, b + 8);
        d->u32IspDgain = vr_rd32(m, b + 12);
        d->enIrisFNO = (ISP_IRIS_F_NO_E)vr_rd32(m, b + 16);
        d->u32IrisFNOLin = vr_rd16(m, VR_ACT_ROUTEEX_FNOLIN + i * 2);
    }
}
#endif
