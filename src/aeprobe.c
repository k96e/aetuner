/* aeprobe.c - READ-ONLY on-device probe.
 * Calls only HI_MPI_ISP_GetXxx and QueryExposureInfo (no Set), maps VirtReg read-only, and
 * cross-checks MPI vs raw VirtReg vs /proc/umap/isp.  Exit 0 = all checks pass. */
#include "ae_abi.h"
#include "backend.h"
#include "ae_logic.h"
#include "vreg_map.h"
#include "isp_proc.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>

static int g_fail, g_warn;
static void check(int ok, int mandatory, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void check(int ok, int mandatory, const char *fmt, ...)
{
    va_list ap;
    printf("CHECK %-4s ", ok ? "PASS" : (mandatory ? "FAIL" : "WARN"));
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    if (!ok) { if (mandatory) g_fail++; else g_warn++; }
}

static void dump_rex(const char *tag, const ISP_AE_ROUTE_EX_S *r)
{
    printf("%s.u32TotalNum=%u\n", tag, r->u32TotalNum);
    for (unsigned i = 0; i < r->u32TotalNum && i < 16; i++) {
        const ISP_AE_ROUTE_EX_NODE_S *d = &r->astRouteExNode[i];
        printf("%s.node%u=IntTime %u Again %u Dgain %u IspDgain %u IrisFNO %u IrisFNOLin %u\n", tag, i,
               d->u32IntTime, d->u32Again, d->u32Dgain, d->u32IspDgain, d->enIrisFNO, d->u32IrisFNOLin);
    }
}

static int exp_equal_noweights(const ISP_EXPOSURE_ATTR_S *a, const ISP_EXPOSURE_ATTR_S *b, char *what, size_t n)
{
    ISP_EXPOSURE_ATTR_S x = *a, y = *b;
    memset(x.stAuto.au8Weight, 0, sizeof x.stAuto.au8Weight);
    memset(y.stAuto.au8Weight, 0, sizeof y.stAuto.au8Weight);
    if (!memcmp(&x, &y, sizeof x)) return 1;
    const unsigned char *p = (const void *)&x, *q = (const void *)&y;
    size_t o = 0;
    what[0] = 0;
    for (size_t i = 0; i < sizeof x; i += 4) {
        HI_U32 u, v;
        memcpy(&u, p + i, 4); memcpy(&v, q + i, 4);
        if (u != v && o + 40 < n) o += (size_t)snprintf(what + o, n - o, "+%u:%u/%u ", (unsigned)i, u, v);
    }
    return 0;
}

static volatile int g_fpe;
static void on_fpe(int s) { (void)s; g_fpe++; }

int main(int argc, char **argv)
{
    signal(SIGFPE, on_fpe);
    int use_mpi = 1, use_vreg = 1, samples = 2;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--no-mpi")) use_mpi = 0;
        else if (!strcmp(argv[i], "--no-vreg")) use_vreg = 0;
        else if (!strcmp(argv[i], "--samples") && i + 1 < argc) samples = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--version")) { printf("aeprobe %s\n", AE_VERSION); return 0; }
        else { printf("usage: aeprobe [--no-mpi] [--no-vreg] [--samples N]\n  read-only: Get/Query + read-only VirtReg map, never writes\n"); return argv[i][1] == 'h' ? 0 : 2; }
    }
    log_init(NULL, 0, 0);
    printf("aeprobe %s (read-only)  pid %d\n", AE_VERSION, (int)getpid());

    isp_proc_t p0, p1;
    int have_proc = isp_proc_read(NULL, &p0) == 0;
    check(have_proc, 1, "/proc/umap/isp readable (IntCnt=%ld)", p0.int_cnt);
    unsigned long mmp = 0, mml = 0;
    int have_mm = mediamem_find("VirtReg1", &mmp, &mml) == 0;
    printf("INFO media-mem VirtReg1 phys=%#lx len=%lu\n", mmp, mml);

    ISP_EXPOSURE_ATTR_S me, ve;
    ISP_AE_ROUTE_EX_S mx, vx;
    ISP_AE_ROUTE_S mr, vr;
    static ISP_EXP_INFO_S mq, vq;
    int mpi_ok = 0, vreg_ok = 0;
    char err[256];

#ifndef AE_NO_MPI
    if (use_mpi) {
        if (be_mpi.open() == 0) {
            /* MPI Get writes fields only: zero padding bytes first so memcmp is meaningful */
            memset(&me, 0, sizeof me); memset(&mx, 0, sizeof mx); memset(&mr, 0, sizeof mr); memset(&mq, 0, sizeof mq);
            int r1 = be_mpi.get_exp(&me), r2 = be_mpi.get_route_ex(&mx), r3 = be_mpi.get_route(&mr), r4 = be_mpi.query(&mq);
            check(r1 == 0, 1, "MPI HI_MPI_ISP_GetExposureAttr rc=0x%x", (unsigned)r1);
            check(r2 == 0, 1, "MPI HI_MPI_ISP_GetAERouteAttrEx rc=0x%x", (unsigned)r2);
            check(r3 == 0, 0, "MPI HI_MPI_ISP_GetAERouteAttr rc=0x%x", (unsigned)r3);
            check(r4 == 0, 1, "MPI HI_MPI_ISP_QueryExposureInfo rc=0x%x", (unsigned)r4);
            if (r1 == 0) {
                sbuf_t b; sb_init(&b); ae_exp_to_text(&me, &b, "mpi.exp."); fputs(b.p ? b.p : "", stdout); sb_free(&b);
                check(ae_sanity_exp(&me, err, sizeof err) == 0, 1, "MPI exposure attr passes MPI-equivalent checks %s", err);
            }
            if (r2 == 0) {
                dump_rex("mpi.route_ex", &mx);
                check(mx.u32TotalNum >= 1 && mx.u32TotalNum <= 16, 1, "route_ex node count %u in 1..16", mx.u32TotalNum);
                check(ae_sanity_route_ex(&mx, err, sizeof err) == 0, 1, "route_ex passes ISP_RouteExCheck rules %s", err);
            }
            if (r3 == 0) printf("mpi.route.u32TotalNum=%u\n", mr.u32TotalNum);
            if (r4 == 0) {
                printf("mpi.query=ExpTime %u AGain %u DGain %u ISPDGain %u Exposure %u IsMax %u HistErr %d AveLum %u Lines500ms %u Fps %u ISO %u\n",
                       mq.u32ExpTime, mq.u32AGain, mq.u32DGain, mq.u32ISPDGain, mq.u32Exposure, mq.bExposureIsMAX,
                       mq.s16HistError, mq.u8AveLum, mq.u32LinesPer500ms, mq.u32Fps, mq.u32ISO);
                dump_rex("mpi.query.actual_route_ex", &mq.stAERouteEx);
            }
            mpi_ok = r1 == 0 && r2 == 0;
        } else check(0, 1, "MPI backend preflight (/dev/isp_dev, /dev/mem)");
    }
#else
    (void)use_mpi;
#endif

    vreg_map_t m;
    if (use_vreg) {
        if (vreg_map_open(&m, 0, err, sizeof err) == 0) {
            printf("INFO vreg AE index %u phys %#lx (%s), ISP0 phys %#lx\n", m.ae_index, m.ae_phys, m.how, m.isp0_phys);
            if (have_mm) check(m.ae_index != 0 || m.ae_phys == mmp, 1, "VirtReg1 address: ioctl/derived %#lx == media-mem %#lx", m.ae_phys, mmp);
            vreg_decode_exp(&m, &ve);
            vreg_decode_rex(&m, &vx);
            vreg_decode_route(&m, &vr);
            vreg_decode_query(&m, &vq);
            vreg_ok = 1;
            printf("vreg.raw[0x000..0x07c]=");
            for (unsigned o = 0; o < 0x80; o += 4) printf("%08x%s", vr_rd32(&m, o), o + 4 < 0x80 ? " " : "\n");
        } else check(0, 1, "vreg read-only map: %s", err);
    }

    if (mpi_ok && vreg_ok) {
        char what[400];
        /* re-read vreg right after a fresh MPI Get to minimise races with robcat */
        ISP_EXPOSURE_ATTR_S me2;
        memset(&me2, 0, sizeof me2);
#ifndef AE_NO_MPI
        be_mpi.get_exp(&me2);
#else
        me2 = me;
#endif
        vreg_decode_exp(&m, &ve);
        int same = exp_equal_noweights(&me2, &ve, what, sizeof what);
        check(same, 1, "ISP_EXPOSURE_ATTR_S: MPI == raw VirtReg decode (all %u bytes except au8Weight) %s",
              (unsigned)sizeof me2, same ? "" : what);
        check(!ae_route_diff(&mx, &vx), 1, "ISP_AE_ROUTE_EX_S: MPI == raw VirtReg decode");
        check(mr.u32TotalNum == vr.u32TotalNum, 0, "ISP_AE_ROUTE_S node count MPI %u == vreg %u", mr.u32TotalNum, vr.u32TotalNum);
        check(mq.u32LinesPer500ms == vq.u32LinesPer500ms && mq.u32Fps == vq.u32Fps, 0,
              "Query LinesPer500ms/Fps MPI %u/%u == vreg %u/%u", mq.u32LinesPer500ms, mq.u32Fps, vq.u32LinesPer500ms, vq.u32Fps);
    }

    const ISP_EXPOSURE_ATTR_S *E = mpi_ok ? &me : (vreg_ok ? &ve : NULL);
    const ISP_AE_ROUTE_EX_S *X = mpi_ok ? &mx : (vreg_ok ? &vx : NULL);
    if (E && have_proc) {
        const ISP_AE_ATTR_S *a = &E->stAuto;
        check(p0.max_ag_t == (long)a->stAGainRange.u32Max, 1, "proc MaxAgT %ld == AGainRange.Max %u", p0.max_ag_t, a->stAGainRange.u32Max);
        check(p0.max_dg_t == (long)a->stDGainRange.u32Max, 1, "proc MaxDgT %ld == DGainRange.Max %u", p0.max_dg_t, a->stDGainRange.u32Max);
        check(p0.max_idg_t == (long)a->stISPDGainRange.u32Max, 1, "proc MaxIDgT %ld == ISPDGainRange.Max %u", p0.max_idg_t, a->stISPDGainRange.u32Max);
        check(p0.max_sg_t == (long)a->stSysGainRange.u32Max, 1, "proc MaxSgT %ld == SysGainRange.Max %u", p0.max_sg_t, a->stSysGainRange.u32Max);
        check(p0.gain_th == (long)a->u32GainThreshold, 1, "proc GainTh %ld == u32GainThreshold %u", p0.gain_th, a->u32GainThreshold);
        /* the proc column titled "AnFlick" prints enAEMode (AE ctx+0x580, read from VirtReg+0x002),
         * not stAntiflicker.bEnable: 1.0.0 compared it with bEnable and failed on site */
        check(p0.anflick == (long)a->enAEMode, 0, "proc \"AnFlick\" column %ld == enAEMode %u (the column shows the AE mode)", p0.anflick, a->enAEMode);
        check(a->stAntiflicker.bEnable == 1 && a->stAntiflicker.u8Frequency == 50, 1,
              "antiflicker enabled at 50 Hz (en=%u freq=%u mode=%u)", a->stAntiflicker.bEnable, a->stAntiflicker.u8Frequency, a->stAntiflicker.enMode);
        double line_us = mq.u32LinesPer500ms ? 500000.0 / mq.u32LinesPer500ms : 29.63;
        if (p0.max_line_t > 0)
            check(labs(p0.max_line_t - (long)(a->stExpTimeRange.u32Max / line_us)) <= 2, 0,
                  "proc MaxLineT %ld ~= ExpTimeRange.Max %u us / %.2f us", p0.max_line_t, a->stExpTimeRange.u32Max, line_us);
        printf("INFO proc comp=%ld vs u8Compensation=%u (robcat adjusts it dynamically)\n", p0.comp, a->u8Compensation);
        if (a->stAntiflicker.bEnable && a->stAntiflicker.u8Frequency) {
            const ISP_EXP_INFO_S *Q = mpi_ok ? &mq : &vq;
            HI_U32 eff = ae_af_effective(a->stExpTimeRange.u32Max, a->stAntiflicker.u8Frequency, Q->u32LinesPer500ms);
            HI_U32 mxr = 0;
            for (unsigned i = 0; i < Q->stAERouteEx.u32TotalNum && i < 16; i++)
                if (Q->stAERouteEx.astRouteExNode[i].u32IntTime > mxr) mxr = Q->stAERouteEx.astRouteExNode[i].u32IntTime;
            printf("INFO antiflicker shutter limit: ExpTimeRange.Max %u us -> AE limit %u us (computed), Query route max IntTime %u us\n",
                   a->stExpTimeRange.u32Max, eff, mxr);
        }
        printf("INFO proc fps=%.2f, line time %.3f us, MaxLine %ld (= %.0f us)\n", p0.fps, line_us, p0.max_line, p0.max_line * line_us);
    }
    if (X && have_proc) {
        check(p0.nodes == (int)X->u32TotalNum, 1, "proc route nodes %d == route_ex u32TotalNum %u", p0.nodes, X->u32TotalNum);
        int gains_ok = 1, units = -1;
        for (int i = 0; i < p0.nodes && i < (int)X->u32TotalNum; i++) {
            const ISP_AE_ROUTE_EX_NODE_S *d = &X->astRouteExNode[i];
            if (p0.node[i][2] != (long)d->u32Again || p0.node[i][3] != (long)d->u32Dgain || p0.node[i][4] != (long)d->u32IspDgain) gains_ok = 0;
            if (p0.node[i][1] == (long)d->u32IntTime) units = units == -1 ? 1 : units;
            else units = 0;
        }
        check(gains_ok, 1, "proc route Again/Dgain/IspDgain == GetAERouteAttrEx nodes");
        printf("INFO route IntTime unit: GetAERouteAttrEx returns %s (proc shows lines)\n",
               units == 1 ? "the same numbers as proc" : "different numbers than proc (us vs lines)");
        for (int i = 0; i < p0.nodes; i++)
            printf("INFO proc node%d IntTime %ld  vs  RouteEx IntTime %u us\n", i, p0.node[i][1], i < 16 ? X->astRouteExNode[i].u32IntTime : 0);
    }
    if (mpi_ok && have_proc)
        printf("INFO query AGain %u vs proc Again %ld (dynamic)\n", mq.u32AGain, p0.again);

    for (int s = 0; s < samples; s++) sleep(1);
    int have1 = isp_proc_read(NULL, &p1) == 0;
    check(have1 && p1.int_cnt > p0.int_cnt, 1, "ISP interrupt count increasing (%ld -> %ld)", p0.int_cnt, p1.int_cnt);
    if (vreg_ok) vreg_map_close(&m);
    printf("PROBE: %s (%d failed, %d warnings)\n", g_fail ? "FAIL" : "PASS", g_fail, g_warn);
    return g_fail ? 1 : 0;
}
