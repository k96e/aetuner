/* unittest.c - logic unit tests (run under qemu-arm: build/ae_unittest tests/proc_umap_isp.txt) */
#include "ae_logic.h"
#include "config.h"
#include "isp_proc.h"
#include "isp_mod.h"
#include "util.h"
#include "sns.h"
#include "ircut.h"
#include "grab.h"
#include "grab_srv.h"
#include "grab_dng.h"
#include "grab_jpeg.h"
#include "vpss.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <unistd.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <setjmp.h>
#include <jpeglib.h>

static int g_n, g_f;

/* Allocation tracing for the out-of-memory tests: the Makefile links the unit tests with
 * -Wl,--wrap=malloc,--wrap=realloc,--wrap=free.  While g_mt.on, allocation number g_mt.fail_at fails
 * and every block is recorded: a leak or a second free shows up on any libc, without ASan. */
void *__real_malloc(size_t n);
void *__real_realloc(void *p, size_t n);
void  __real_free(void *p);
static struct { int on, n, fail_at, live, bad_free; void *p[64]; } g_mt;

static void mt_add(void *p)
{
    for (unsigned i = 0; p && i < sizeof g_mt.p / sizeof g_mt.p[0]; i++) if (!g_mt.p[i]) { g_mt.p[i] = p; g_mt.live++; return; }
}
static int mt_del(void *p)   /* 1 = p is a live block */
{
    for (unsigned i = 0; p && i < sizeof g_mt.p / sizeof g_mt.p[0]; i++) if (g_mt.p[i] == p) { g_mt.p[i] = NULL; g_mt.live--; return 1; }
    return 0;
}
void *__wrap_malloc(size_t n)
{
    if (!g_mt.on) return __real_malloc(n);
    if (++g_mt.n == g_mt.fail_at) return NULL;
    void *p = __real_malloc(n);
    mt_add(p);
    return p;
}
void *__wrap_realloc(void *o, size_t n)
{
    if (!g_mt.on) return __real_realloc(o, n);
    if (++g_mt.n == g_mt.fail_at) return NULL;
    if (o && !mt_del(o)) { g_mt.bad_free++; return NULL; }
    void *p = __real_realloc(o, n);
    mt_add(p ? p : o);
    return p;
}
void __wrap_free(void *p)
{
    if (g_mt.on && p && !mt_del(p)) { g_mt.bad_free++; return; }   /* not passed on: the test reports it */
    __real_free(p);
}
#define T(cond, ...) do { g_n++; if (!(cond)) { g_f++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* robcat state as read on the device (vreg_single_reads.txt + proc) */
static void device_snapshot(ae_snapshot_t *s)
{
    memset(s, 0, sizeof *s);
    ISP_EXPOSURE_ATTR_S *e = &s->exp;
    ISP_AE_ATTR_S *a = &e->stAuto;
    e->u8AERunInterval = 1;
    e->bAERouteExValid = HI_TRUE;
    e->stManual.u32ExpTime = 16384;
    e->stManual.u32AGain = e->stManual.u32DGain = e->stManual.u32ISPDGain = 1024;
    a->stExpTimeRange.u32Max = 10000; a->stExpTimeRange.u32Min = 30;
    a->stAGainRange.u32Max = 31744; a->stAGainRange.u32Min = 1024;
    a->stDGainRange.u32Max = 128000; a->stDGainRange.u32Min = 1024;
    a->stISPDGainRange.u32Max = 8192; a->stISPDGainRange.u32Min = 1024;
    a->stSysGainRange.u32Max = 31744000; a->stSysGainRange.u32Min = 1024;
    a->u32GainThreshold = 31744000;
    a->u8Speed = 64; a->u8Tolerance = 2; a->u8Compensation = 36; a->u16EVBias = 1024;
    a->enAEMode = AE_MODE_FIX_FRAME_RATE;
    a->stAntiflicker.bEnable = HI_TRUE; a->stAntiflicker.u8Frequency = 50; a->stAntiflicker.enMode = ISP_ANTIFLICKER_AUTO_MODE;
    a->stAEDelayAttr.u16BlackDelayFrame = 8;
    a->u32ExpValue = 0x10000;
    memset(a->au8Weight, 1, sizeof a->au8Weight);
    static const HI_U32 n[5][4] = { { 30, 1024, 1024, 1024 }, { 30, 16384, 1024, 1024 }, { 10000, 16384, 1024, 1024 },
                                    { 10000, 16384, 16384, 1024 }, { 10000, 16384, 16384, 4096 } };
    s->rex.u32TotalNum = 5;
    for (int i = 0; i < 5; i++) {
        s->rex.astRouteExNode[i].u32IntTime = n[i][0]; s->rex.astRouteExNode[i].u32Again = n[i][1];
        s->rex.astRouteExNode[i].u32Dgain = n[i][2]; s->rex.astRouteExNode[i].u32IspDgain = n[i][3];
        s->rex.astRouteExNode[i].enIrisFNO = ISP_IRIS_F_NO_1_0; s->rex.astRouteExNode[i].u32IrisFNOLin = 1;
    }
    s->valid = 1;
    strcpy(s->source, "test");
}

static void test_proc(const char *path)
{
    isp_proc_t p;
    T(isp_proc_read(path, &p) == 0, "proc parse");
    T(p.int_cnt == 3018, "IntCnt %ld", p.int_cnt);
    T(p.again == 16228 && p.dgain == 3057 && p.ispdg == 1036 && p.line == 337, "AE line %ld %ld %ld %ld", p.again, p.dgain, p.ispdg, p.line);
    T(p.comp == 36 && p.speed == 64 && p.tole == 2 && p.fps > 24.9 && p.fps < 25.1, "comp line");
    T(p.max_line == 1349 && p.max_line_t == 338 && p.max_ag_t == 31744 && p.max_dg_t == 128000, "max line a %ld %ld %ld %ld", p.max_line, p.max_line_t, p.max_ag_t, p.max_dg_t);
    T(p.max_idg_t == 8192 && p.max_sg_t == 31744000, "glued columns %ld %ld", p.max_idg_t, p.max_sg_t);
    T(p.anflick == 1 && p.slowmod == 1 && p.gain_th == 31744000, "flicker line");
    T(p.nodes == 5 && p.node[2][1] == 337 && p.node[4][4] == 4096 && p.node[1][2] == 16384, "route table nodes=%d", p.nodes);
}

static void test_af(void)
{
    char w[300];
    HI_U32 e;
    const HI_U32 L = 16890;    /* device Lines500ms at 25 fps */
    /* device finding (1.0.0 report): range max 30000 -> 1013 lines -> 2 half-periods = 19982 us */
    T(ae_af_effective(30000, 50, L) == 20000, "30000 us is only 2 periods on the device (%u)", ae_af_effective(30000, 50, L));
    T(ae_af_effective(10000, 50, L) == 10000, "factory 10000 below 1 period kept");
    T(ae_af_effective(30060, 50, L) == 30000, "30060 us -> 3 periods");
    T(ae_af_effective(40000, 0, L) == 40000, "af off: no quantisation");
    T(ae_af_effective(5000, 50, L) == 5000, "below 0.95 period: not quantised");
    T(ae_af_effective(9700, 50, L) == 10000, "0.95..1 period rounds up to 1 period (k=0 -> 1)");
    T(ae_af_quantize(40000, 50, 2500, L, 1, 1, &e, w, sizeof w) == 30060 && e == 30000, "40ms@25fps fixfps+af -> 30060 (AE 30000) got %u/%u", ae_af_quantize(40000, 50, 2500, L, 1, 1, &e, NULL, 0), e);
    T(strstr(w, "30060") != NULL && strstr(w, "AE limit 30000") != NULL, "note text: %s", w);
    T(ae_af_quantize(30000, 50, 2500, L, 1, 1, &e, w, sizeof w) == 30060 && e == 30000, "30ms gets the 2-line margin");
    T(ae_af_effective(ae_af_quantize(30000, 50, 2500, L, 1, 1, NULL, NULL, 0), 50, L) == 30000, "quantize -> effective round trip");
    T(ae_af_quantize(40000, 50, 2500, L, 1, 0, &e, w, sizeof w) == 40060 && e == 40000, "fps_cap=0 keeps 4 periods");
    T(ae_af_quantize(40000, 50, 2500, L, 0, 1, &e, w, sizeof w) == 40060, "slowshutter: no frame cap");
    T(ae_af_quantize(45000, 50, 0, L, 1, 1, &e, w, sizeof w) == 40060 && e == 40000, "45ms -> 4 periods (no fps known)");
    T(ae_af_quantize(5000, 50, 2500, L, 1, 1, &e, w, sizeof w) == 5000 && e == 5000, "below one period untouched");
    T(ae_af_quantize(40000, 60, 2500, L, 1, 1, &e, w, sizeof w) == 33393 && e == 33333, "60Hz -> 4 x 8333 + margin");
    T(ae_af_quantize(80000, 50, 2500, L, 0, 1, &e, w, sizeof w) == 80060, "80ms slow");
    T(ae_af_quantize(85000, 50, 1250, L, 0, 1, &e, w, sizeof w) == 80060 && e == 80000, "85ms slow -> 8 periods");
    T(ae_af_quantize(40000, 0, 2500, L, 1, 1, &e, w, sizeof w) == 40000 && e == 40000, "freq 0 untouched");
    T(ae_af_quantize(30000, 50, 3000, 20268, 1, 1, &e, w, sizeof w) == 30050, "30fps: 30ms fits the 33.3ms frame");
    T(ae_af_quantize(40000, 50, 3000, 20268, 1, 1, &e, w, sizeof w) == 30050 && e == 30000, "30fps: 40ms -> 3 periods");
    T(ae_af_quantize(40000, 50, 2500, 0, 1, 1, &e, w, sizeof w) == 30060, "unknown Lines500ms: default 16875");
    for (HI_U32 x = 10000; x <= 90000; x += 1000) {      /* margin always survives the device floor rounding */
        HI_U32 o = ae_af_quantize(x, 50, 2500, L, 0, 0, &e, NULL, 0);
        if (ae_af_effective(o, 50, L) != e) { T(0, "round trip %u -> %u -> %u != %u", x, o, ae_af_effective(o, 50, L), e); break; }
    }
}

static void test_route(void)
{
    ae_snapshot_t s;
    device_snapshot(&s);
    ISP_AE_ROUTE_EX_S r;
    char e[200];
    ae_route_auto(30, 40000, 31744, 4096, 2048, &s.rex, &r);
    T(r.u32TotalNum == 5, "auto route 5 nodes (%u)", r.u32TotalNum);
    T(r.astRouteExNode[0].u32IntTime == 30 && r.astRouteExNode[1].u32IntTime == 40000 && r.astRouteExNode[1].u32Again == 1024, "node0/1");
    T(r.astRouteExNode[2].u32Again == 31744 && r.astRouteExNode[3].u32Dgain == 4096 && r.astRouteExNode[4].u32IspDgain == 2048, "node2-4");
    T(r.astRouteExNode[4].u32IrisFNOLin == 1 && r.astRouteExNode[0].enIrisFNO == ISP_IRIS_F_NO_1_0, "iris copied");
    T(ae_validate_route_ex(&r, 0, 0, e, sizeof e) == 0, "auto route valid: %s", e);
    T(ae_validate_route_ex(&s.rex, 0, 0, e, sizeof e) == 0, "robcat factory route valid: %s", e);
    ae_route_auto(30, 40000, 31744, 1024, 1024, &s.rex, &r);
    T(r.u32TotalNum == 3, "dedupe when dgain/ispdgain = 1x (%u)", r.u32TotalNum);
    ae_route_auto(50000, 40000, 31744, 4096, 2048, NULL, &r);
    T(r.u32TotalNum == 4 && r.astRouteExNode[0].u32IntTime == 40000 && r.astRouteExNode[0].u32IrisFNOLin == 1024, "exp_min>=exp_max drops node0");

    ISP_AE_ROUTE_EX_S bad = s.rex;
    bad.astRouteExNode[1].u32IntTime = 10000;          /* t and ag change at once */
    T(ae_validate_route_ex(&bad, 0, 0, e, sizeof e) != 0 && strstr(e, "illegal"), "two params changed rejected (%s)", e);
    bad = s.rex; bad.astRouteExNode[4].u32IspDgain = 1024; bad.astRouteExNode[3].u32IspDgain = 4096;
    T(ae_validate_route_ex(&bad, 0, 0, e, sizeof e) != 0, "decreasing exposure rejected");
    bad = s.rex; bad.u32TotalNum = 17;
    T(ae_validate_route_ex(&bad, 0, 0, e, sizeof e) != 0, "17 nodes rejected");
    bad = s.rex; bad.astRouteExNode[0].u32Again = 1000;
    T(ae_validate_route_ex(&bad, 0, 0, e, sizeof e) != 0, "again < 0x400 rejected");
    bad = s.rex; bad.astRouteExNode[4].u32IspDgain = 0x40001;
    T(ae_validate_route_ex(&bad, 0, 0, e, sizeof e) != 0, "ispdgain > 0x40000 rejected");
    bad = s.rex; bad.astRouteExNode[0].u32IntTime = 0;
    T(ae_validate_route_ex(&bad, 0, 0, e, sizeof e) != 0, "IntTime 0 rejected");
    bad.u32TotalNum = 0;
    T(ae_validate_route_ex(&bad, 0, 0, e, sizeof e) == 0, "0 nodes accepted (MPI accepts)");

    T(ae_parse_route("30:1024:1024:1024; 40000:1024:1024:1024 ;40000:8192:1024:1024", &s.rex, &r, e, sizeof e) == 0 && r.u32TotalNum == 3, "parse 3 nodes");
    T(r.astRouteExNode[2].u32Again == 8192 && r.astRouteExNode[2].u32IrisFNOLin == 1, "parse values + iris default from orig");
    T(ae_parse_route("30:1024:1024", &s.rex, &r, e, sizeof e) != 0, "3 fields rejected");
    T(ae_parse_route("30:1024:x:1024", &s.rex, &r, e, sizeof e) != 0, "garbage rejected");
    T(ae_parse_route("", &s.rex, &r, e, sizeof e) != 0, "empty rejected");
    char big[700] = "";
    for (int i = 0; i < 17; i++) strcat(big, "30:1024:1024:1024;");
    T(ae_parse_route(big, &s.rex, &r, e, sizeof e) != 0, "17 nodes rejected by parser");
    char str[600];
    ae_route_to_str(&s.rex, str, sizeof str);
    T(!strcmp(str, "30:1024:1024:1024;30:16384:1024:1024;10000:16384:1024:1024;10000:16384:16384:1024;10000:16384:16384:4096"), "route_to_str %s", str);
}

static void test_validate(void)
{
    ae_snapshot_t s;
    device_snapshot(&s);
    char e[200];
    T(ae_validate_exp(&s.exp, e, sizeof e) == 0, "device snapshot passes MPI checks: %s", e);
    T(ae_sanity_exp(&s.exp, e, sizeof e) == 0, "sanity ok");
    ISP_EXPOSURE_ATTR_S x = s.exp;
    x.stAuto.stAGainRange.u32Min = 1000;
    T(ae_validate_exp(&x, e, sizeof e) != 0 && strstr(e, "0x400"), "AGain min < 0x400 (%s)", e);
    x = s.exp; x.stAuto.u32ExpValue = 0;
    T(ae_validate_exp(&x, e, sizeof e) != 0, "u32ExpValue 0");
    x = s.exp; x.stAuto.au8Weight[3][4] = 16;
    T(ae_validate_exp(&x, e, sizeof e) != 0 && strstr(e, "[3][4]"), "weight > 15 (%s)", e);
    x = s.exp; x.stAuto.stExpTimeRange.u32Min = 50000;
    T(ae_validate_exp(&x, e, sizeof e) != 0, "exp min > max");
    x = s.exp; x.stAuto.enAEMode = 2;
    T(ae_validate_exp(&x, e, sizeof e) != 0, "ae mode 2");
    x = s.exp; x.u8AERunInterval = 0;
    T(ae_validate_exp(&x, e, sizeof e) != 0, "run interval 0");
    x = s.exp; x.stAuto.stSubflicker.u8LumaDiff = 101;
    T(ae_validate_exp(&x, e, sizeof e) != 0, "lumadiff 101");
    x = s.exp; x.stAuto.u32GainThreshold = 1023;
    T(ae_validate_exp(&x, e, sizeof e) != 0, "gain threshold");
    /* garbage (e.g. misaligned struct) must trip the sanity check */
    memset(&x, 0x5a, sizeof x);
    T(ae_sanity_exp(&x, e, sizeof e) != 0, "garbage detected");
}

static void test_target(void)
{
    ae_snapshot_t s;
    device_snapshot(&s);
    ae_cfg_t c;
    ae_target_t t;
    char e[256];
    cfg_defaults(&c);
    T(ae_build_target(&c, &s, 2500, 16890, &t, e, sizeof e) == 0, "default target: %s", e);
    T(t.exp_max == 30060 && t.exp_eff == 30000 && t.exp_max_req == 40000, "af caps 40ms to 3 periods + 2 lines at 25fps fixfps (%u/%u)", t.exp_max, t.exp_eff);
    T(t.ag_max == 31744 && t.dg_max == 4096 && t.idg_max == 2048, "gains");
    T(t.sg_max == 31u * 4 * 2 * 1024, "sysgain auto = product (%u)", t.sg_max);
    T(t.route_ctl && t.route.u32TotalNum == 5 && t.route.astRouteExNode[1].u32IntTime == 30060, "auto route uses the programmed max");
    T((t.mask & TF_EXP_MIN) == 0 && (t.mask & TF_COMP) == 0 && (t.mask & TF_EVBIAS) == 0 && (t.mask & TF_AF_MODE) == 0, "keep fields not controlled");
    T((t.mask & TF_EXP_MAX) && (t.mask & TF_REX_VALID) && t.rex_valid == 1 && (t.mask & TF_AE_MODE) && t.ae_mode == 1, "controlled fields");
    T(t.gain_th == 31744000, "fixfps keeps robcat gain threshold");

    ISP_EXPOSURE_ATTR_S x = s.exp;
    ae_apply_exp(&x, &t);
    T(ae_exp_diff(&x, &t, NULL, 0) == 0, "apply -> no diff");
    T(ae_exp_diff(&s.exp, &t, e, sizeof e) > 0 && strstr(e, "exp_max_us 10000->30060"), "diff text: %s", e);
    T(x.stAuto.u8Compensation == 36 && x.stAuto.u16EVBias == 1024 && x.stAuto.u8Speed == 64 && !memcmp(x.stAuto.au8Weight, s.exp.stAuto.au8Weight, 255),
      "uncontrolled fields untouched");
    T(x.stAuto.stExpTimeRange.u32Min == 30 && x.stAuto.stAntiflicker.enMode == ISP_ANTIFLICKER_AUTO_MODE, "keep values untouched");
    x.stAuto.u8Compensation = 29;  /* robcat ISO thread */
    T(ae_exp_diff(&x, &t, NULL, 0) == 0, "comp change is not a diff");
    x.stAuto.stExpTimeRange.u32Max = 10000;  /* robcat day param */
    T(ae_exp_diff(&x, &t, NULL, 0) == 1, "exp max revert is a diff");

    c.antiflicker_en = 0;
    T(ae_build_target(&c, &s, 2500, 16890, &t, e, sizeof e) == 0 && t.exp_max == 40000 && t.af_en == 0, "af off -> 40ms");
    c.antiflicker_en = 1;
    c.ae_mode = AEM_SLOW;
    T(ae_build_target(&c, &s, 2500, 16890, &t, e, sizeof e) == 0, "slow target %s", e);
    T(t.exp_max == 80060 && t.exp_eff == 80000 && t.ae_mode == AE_MODE_SLOW_SHUTTER && t.gain_th == 32768, "slowshutter %u %u %u", t.exp_max, t.ae_mode, t.gain_th);
    c.ae_mode = AEM_FIXFPS;
    c.route_mode = RM_SDK;
    T(ae_build_target(&c, &s, 2500, 16890, &t, e, sizeof e) == 0 && !t.route_ctl && (t.mask & TF_REX_VALID) && t.rex_valid == 0, "sdk route");
    c.route_mode = RM_KEEP;
    T(ae_build_target(&c, &s, 2500, 16890, &t, e, sizeof e) == 0 && !t.route_ctl && !(t.mask & TF_REX_VALID), "keep route");
    c.route_mode = RM_CUSTOM;
    strcpy(c.route, "30:1024:1024:1024;20000:1024:1024:1024;20000:8192:1024:1024");
    T(ae_build_target(&c, &s, 2500, 16890, &t, e, sizeof e) == 0 && t.route_ctl && t.route.u32TotalNum == 3, "custom route %s", e);
    strcpy(c.route, "30:1024:1024:1024;20000:8192:1024:1024");
    T(ae_build_target(&c, &s, 2500, 16890, &t, e, sizeof e) != 0 && strstr(e, "illegal"), "custom route invalid rejected: %s", e);
    cfg_defaults(&c);
    c.again_max = CFG_KEEP; c.dgain_max = CFG_KEEP; c.ispdgain_max = CFG_KEEP; c.sysgain_max = CFG_KEEP;
    T(ae_build_target(&c, &s, 2500, 16890, &t, e, sizeof e) == 0 && t.ag_max == 31744 && t.dg_max == 128000 && !(t.mask & TF_AG_MAX), "keep gains");
    cfg_defaults(&c);
    c.exp_min_us = 35000;
    T(ae_build_target(&c, &s, 2500, 16890, &t, e, sizeof e) != 0, "exp_min above effective max rejected: %s", e);
    cfg_defaults(&c);
    s.exp.stAuto.stAGainRange.u32Min = 2048;
    c.again_max = 1024;
    T(ae_build_target(&c, &s, 2500, 16890, &t, e, sizeof e) != 0, "again_max below robcat min rejected");
    device_snapshot(&s);

    /* restore target puts robcat values back */
    cfg_defaults(&c);
    ae_build_target(&c, &s, 2500, 16890, &t, e, sizeof e);
    x = s.exp;
    ae_apply_exp(&x, &t);
    ae_target_t rt;
    ae_target_restore(&s, t.mask, 1, 0, &rt);
    ae_apply_exp(&x, &rt);
    T(!memcmp(&x, &s.exp, sizeof x), "restore round trip is byte exact");
    T(!ae_route_diff(&rt.route, &s.rex), "restore route = factory");
}

static void test_config(void)
{
    ae_cfg_t c;
    char e[200], v[600];
    cfg_defaults(&c);
    T(cfg_set(&c, "exp_max_us", "50000", e, sizeof e) == 0 && c.exp_max_us == 50000, "set int");
    T(cfg_set(&c, "exp_max_us", "keep", e, sizeof e) == 0 && c.exp_max_us == CFG_KEEP, "keep");
    T(cfg_set(&c, "sysgain_max", "auto", e, sizeof e) == 0 && c.sysgain_max == CFG_AUTO, "auto");
    T(cfg_set(&c, "speed", "auto", e, sizeof e) != 0, "auto not allowed for speed");
    T(cfg_set(&c, "ae_mode", "slowshutter", e, sizeof e) == 0 && c.ae_mode == AEM_SLOW, "enum");
    T(cfg_set(&c, "ae_mode", "bogus", e, sizeof e) != 0, "bad enum");
    T(cfg_set(&c, "again_max", "100", e, sizeof e) != 0 && strstr(e, "range"), "range check (%s)", e);
    T(cfg_set(&c, "ispdgain_max", "300000", e, sizeof e) != 0, "ispdgain max 0x40000");
    T(cfg_set(&c, "nosuch", "1", e, sizeof e) != 0, "unknown key");
    T(cfg_set(&c, "http_token", "a\"b", e, sizeof e) != 0, "quote rejected in string");
    T(cfg_set(&c, "route_mode", "custom", e, sizeof e) == 0, "route custom");
    c.route[0] = 0;
    T(cfg_validate(&c, e, sizeof e) != 0, "custom without route invalid");
    cfg_defaults(&c);
    c.exp_min_us = 50000;
    T(cfg_validate(&c, e, sizeof e) != 0, "min >= max invalid");
    cfg_defaults(&c);
    cfg_set(&c, "exp_max_us", "35000", e, sizeof e);
    cfg_set(&c, "antiflicker_mode", "normal", e, sizeof e);
    cfg_set(&c, "http_token", "s3cret", e, sizeof e);
    char path[] = "/tmp/aetuner_ut.conf";
    T(cfg_save(&c, path) == 0, "save");
    ae_cfg_t d;
    cfg_defaults(&d);
    T(cfg_load(&d, path, e, sizeof e) == 0, "load %s", e);
    T(d.exp_max_us == 35000 && d.antiflicker_mode == 0 && !strcmp(d.http_token, "s3cret") && d.sysgain_max == CFG_AUTO, "roundtrip");
    cfg_get_text(&d, "exp_min_us", v, sizeof v);
    T(!strcmp(v, "keep"), "get_text keep");
    sbuf_t b;
    sb_init(&b);
    cfg_to_json(&d, &b);
    T(b.p && strstr(b.p, "\"exp_max_us\":35000") && strstr(b.p, "\"http_token\":\"***\"") && strstr(b.p, "\"ae_mode\":\"fixfps\""), "json %s", b.p);
    sb_free(&b);
    FILE *f = fopen(path, "w");
    fputs("# c\nexp_max_us = 20000\n\nbogus_line\n", f);
    fclose(f);
    T(cfg_load(&d, path, e, sizeof e) < 0 && strstr(e, ":4:"), "parse error with line no (%s)", e);
    unlink(path);
}

static void test_snapshot(void)
{
    ae_snapshot_t s, l;
    char e[200];
    device_snapshot(&s);
    s.taken_at = 1234567;
    const char *p = "/tmp/aetuner_ut.orig";
    T(ae_snapshot_save(&s, p, "test") == 0, "save snapshot");
    T(ae_snapshot_load(&l, p, e, sizeof e) == 0, "load snapshot %s", e);
    T(!memcmp(&l.exp, &s.exp, sizeof s.exp) && !memcmp(&l.rex, &s.rex, sizeof s.rex) && l.taken_at == 1234567, "exact roundtrip");
    FILE *f = fopen(p, "w");
    fputs("exp.raw=00\n", f);
    fclose(f);
    T(ae_snapshot_load(&l, p, e, sizeof e) != 0, "corrupt snapshot rejected");
    unlink(p);
}

/* P0-3: a polluted live snapshot must not become robcat's baseline */
static void test_history(void)
{
    ae_snapshot_t s, live, out, bl;
    ae_cfg_t c;
    ae_target_t t;
    ae_history_t h, h2;
    char e[400];
    device_snapshot(&s);
    cfg_defaults(&c);
    c.antiflicker_en = 0;                               /* the 02_once af0 case */
    T(ae_build_target(&c, &s, 2500, 16890, &t, e, sizeof e) == 0, "af0 target %s", e);
    memset(&h, 0, sizeof h);
    ae_hist_add(&h, &t, &s);
    T(ae_hist_has(&h, TF_EXP_MAX, t.exp_max) && ae_hist_has(&h, TF_AF_EN, 0), "history has our writes");
    T(!ae_hist_has(&h, TF_AE_MODE, t.ae_mode), "value equal to robcat's is not recorded (ae_mode %u)", t.ae_mode);
    T(ae_hist_has_route(&h, &t.route) && !ae_hist_has_route(&h, &s.rex), "route history");

    /* robcat's stale Set left our exp_max + antiflicker 0, robcat re-wrote the factory route */
    live = s;
    ae_apply_exp(&live.exp, &t);
    live.exp.stAuto.u8Compensation = 29;                /* robcat ISO thread: genuine robcat value */
    T(ae_resolve_baseline(&live, &s, &h, &out, e, sizeof e) == 5, "all 5 polluted fields corrected: %s", e);
    T(out.exp.stAuto.stExpTimeRange.u32Max == 10000 && out.exp.stAuto.stAntiflicker.bEnable == 1, "baseline back to robcat (%u/%u)",
      out.exp.stAuto.stExpTimeRange.u32Max, out.exp.stAuto.stAntiflicker.bEnable);
    T(out.exp.stAuto.u8Compensation == 29, "robcat's own new value kept");
    T(strstr(e, "exp_max_us 40000->10000") && strstr(e, "antiflicker_en 0->1"), "desc %s", e);
    live.rex = t.route;
    T(ae_resolve_baseline(&live, &s, &h, &out, e, sizeof e) == 6 && !ae_route_diff(&out.rex, &s.rex), "polluted route corrected: %s", e);
    memset(&h2, 0, sizeof h2);
    T(ae_resolve_baseline(&live, &s, &h2, &out, e, sizeof e) == 0, "no history: live accepted as is");
    T(ae_resolve_baseline(&live, NULL, &h, &out, e, sizeof e) == 0, "no reference: live accepted");

    /* tmpfs state round trip */
    const char *p = "/tmp/aetuner_ut.state";
    s.taken_at = 777;
    T(ae_state_save(p, &s, &h) == 0, "state save");
    memset(&bl, 0, sizeof bl);
    T(ae_state_load(p, &bl, &h2, e, sizeof e) == 0, "state load %s", e);
    T(bl.valid && !memcmp(&bl.exp, &s.exp, sizeof s.exp) && !memcmp(&bl.rex, &s.rex, sizeof s.rex) && bl.taken_at == 777, "baseline exact");
    T(ae_hist_has(&h2, TF_EXP_MAX, t.exp_max) && ae_hist_has(&h2, TF_AF_EN, 0) && ae_hist_has_route(&h2, &t.route), "history survives");
    T(!memcmp(&h, &h2, sizeof h), "history byte exact");
    unlink(p);
    T(ae_state_load(p, &bl, &h2, e, sizeof e) == 1, "missing state = 1");
    FILE *f = fopen(p, "w");
    fputs("version=1\nexp.raw=0011\n", f);
    fclose(f);
    T(ae_state_load(p, &bl, &h2, e, sizeof e) < 0, "corrupt state rejected (%s)", e);
    unlink(p);

    /* history is bounded */
    memset(&h, 0, sizeof h);
    for (HI_U32 v = 1; v <= 40; v++) { t.exp_max = 20000 + v; ae_hist_add(&h, &t, NULL); }
    T(ae_hist_has(&h, TF_EXP_MAX, 20040) && !ae_hist_has(&h, TF_EXP_MAX, 20001), "oldest entries dropped");

    /* optional ISO-class fields */
    cfg_defaults(&c);
    T(cfg_set(&c, "hist_ratio_slope", "160", e, sizeof e) == 0 && cfg_set(&c, "max_hist_offset", "24", e, sizeof e) == 0, "hist keys");
    T(ae_build_target(&c, &s, 2500, 16890, &t, e, sizeof e) == 0 && (t.mask & TF_HIST_SLOPE) && (t.mask & TF_MAX_HIST_OFS) &&
      t.hist_slope == 160 && t.max_hist_ofs == 24, "hist fields controlled");
    ISP_EXPOSURE_ATTR_S x = s.exp;
    ae_apply_exp(&x, &t);
    T(x.stAuto.u16HistRatioSlope == 160 && x.stAuto.u8MaxHistOffset == 24, "hist fields applied");
    cfg_defaults(&c);
    T(c.hist_ratio_slope == CFG_KEEP && c.max_hist_offset == CFG_KEEP && c.hold_ms == 3000 && c.hold_max_ms == 15000, "1.1.0 defaults");
    T(!strcmp(c.ctl_socket, "/mnt/ram/aetuner.sock") && !strcmp(c.state_file, "/mnt/ram/aetuner.state"), "socket/state defaults");
    T(cfg_set(&c, "hold_ms", "0", e, sizeof e) == 0 && cfg_validate(&c, e, sizeof e) == 0, "hold_ms=0 allowed (tests)");
}

/* ---------------- 1.2.0 ---------------- */
static void test_v12_exposure(void)
{
    ae_snapshot_t s;
    ae_target_t t;
    ae_cfg_t c;
    char e[256];
    device_snapshot(&s);
    T(ae_sensor_max_exp_us(16890) == 1939994, "sensor max 65533 lines @16890 = %u", ae_sensor_max_exp_us(16890));
    cfg_defaults(&c);
    T(c.exp_op == CFG_KEEP && c.me_exp_us == CFG_KEEP && c.nr_thresh == CFG_KEEP && c.isp_watch_interval_ms == 3000, "1.2.0 defaults");
    T(cfg_set(&c, "slow_exp_max_us", "2000000", e, sizeof e) == 0, "slow_exp_max_us 2 s accepted");
    T(cfg_set(&c, "slow_exp_max_us", "2000001", e, sizeof e) != 0, "slow_exp_max_us > 2 s refused");
    T(cfg_set(&c, "exp_max_us", "1500000", e, sizeof e) == 0, "exp_max_us 1.5 s accepted");
    T(cfg_set(&c, "me_again", "1023", e, sizeof e) != 0 && cfg_set(&c, "me_again", "auto", e, sizeof e) == 0, "me_again range / auto");
    T(cfg_set(&c, "exp_op", "bogus", e, sizeof e) != 0 && cfg_set(&c, "exp_op", "manual", e, sizeof e) == 0, "exp_op enum");

    /* slow shutter: range max clamped to the sensor */
    cfg_defaults(&c);
    cfg_set(&c, "ae_mode", "slowshutter", e, sizeof e);
    cfg_set(&c, "antiflicker_en", "0", e, sizeof e);
    cfg_set(&c, "slow_exp_max_us", "2000000", e, sizeof e);
    T(ae_build_target(&c, &s, 2500, 16890, &t, e, sizeof e) == 0, "slow target: %s", e);
    T(t.exp_max == 1939994 && strstr(t.note, "clamped"), "slow exp_max clamped: %u (%s)", t.exp_max, t.note);

    /* manual: exp_op=manual + numbers -> component op MANUAL + value; auto -> op AUTO */
    cfg_set(&c, "exp_op", "manual", e, sizeof e);
    cfg_set(&c, "me_exp_us", "1500000", e, sizeof e);
    cfg_set(&c, "me_again", "31744", e, sizeof e);
    cfg_set(&c, "me_dgain", "auto", e, sizeof e);
    T(ae_build_target(&c, &s, 2500, 16890, &t, e, sizeof e) == 0, "manual target: %s", e);
    T(t.op_type == OP_TYPE_MANUAL && (t.mask & TF_OP_TYPE) && t.me_exp_op == OP_TYPE_MANUAL && t.me_exp == 1500000 &&
      t.me_ag_op == OP_TYPE_MANUAL && t.me_ag == 31744 && (t.mask & TF_ME_DG_OP) && t.me_dg_op == OP_TYPE_AUTO &&
      !(t.mask & TF_ME_DG) && !(t.mask & TF_ME_IDG_OP), "manual mapping");
    ISP_EXPOSURE_ATTR_S x = s.exp;
    ae_apply_exp(&x, &t);
    T(x.enOpType == OP_TYPE_MANUAL && x.stManual.u32ExpTime == 1500000 && x.stManual.enAGainOpType == OP_TYPE_MANUAL &&
      x.stManual.u32AGain == 31744 && x.stManual.enDGainOpType == OP_TYPE_AUTO && x.stManual.u32DGain == 1024 &&
      x.stManual.enISPDGainOpType == OP_TYPE_AUTO, "manual applied");
    T(ae_validate_exp(&x, e, sizeof e) == 0, "manual struct passes the MPI checks: %s", e);
    T(ae_exp_diff(&x, &t, NULL, 0) == 0 && ae_exp_diff(&s.exp, &t, e, sizeof e) > 0 && strstr(e, "me_exp_us 16384->1500000"), "manual diff: %s", e);
    T(!strstr(t.note, "fixfps"), "no fixfps note in slow shutter");
    /* 1.6.1 slow shutter + manual shutter: frame = max(E / threshold, ExpTimeRange.Min) */
    T((t.mask & TF_EXP_MIN) && t.exp_min == 1500000 && (t.mask & TF_GAIN_TH) && t.gain_th == t.sg_max &&
      strstr(t.note, "slow shutter manual exposure: exp_min 1500000 us"), "slow manual: exp_min = me_exp, threshold = SysGain max (%u, %u, %s)",
      t.exp_min, t.gain_th, t.note);
    T(x.stAuto.stExpTimeRange.u32Min == 1500000 && x.stAuto.u32GainThreshold == t.sg_max, "slow manual override applied");
    cfg_set(&c, "exp_min_us", "1000", e, sizeof e);
    T(ae_build_target(&c, &s, 2500, 16890, &t, e, sizeof e) == 0 && t.exp_min == 1500000 && strstr(t.note, "exp_min_us 1000 not used"),
      "slow manual: a configured exp_min_us is replaced (%s)", t.note);
    cfg_set(&c, "exp_min_us", "keep", e, sizeof e);
    cfg_set(&c, "slow_exp_max_us", "1000000", e, sizeof e);
    T(ae_build_target(&c, &s, 2500, 16890, &t, e, sizeof e) == 0 && t.exp_min == t.exp_max && t.exp_max == 1000000,
      "slow manual above slow_exp_max_us: exp_min = exp_max (%u..%u)", t.exp_min, t.exp_max);
    x = s.exp;
    ae_apply_exp(&x, &t);
    T(ae_validate_exp(&x, e, sizeof e) == 0, "ExpTimeRange Min == Max passes the MPI checks: %s", e);
    cfg_set(&c, "slow_exp_max_us", "2000000", e, sizeof e);
    cfg_set(&c, "me_exp_us", "auto", e, sizeof e);
    T(ae_build_target(&c, &s, 2500, 16890, &t, e, sizeof e) == 0 && !(t.mask & TF_EXP_MIN) && t.gain_th == 32768,
      "manual with the AE's shutter: no override");
    /* leaving manual: what the override wrote goes back to robcat's values (touched) */
    cfg_set(&c, "exp_op", "auto", e, sizeof e);
    cfg_set(&c, "me_exp_us", "keep", e, sizeof e);
    cfg_set(&c, "me_again", "keep", e, sizeof e);
    cfg_set(&c, "me_dgain", "keep", e, sizeof e);
    T(ae_build_target(&c, &s, 2500, 16890, &t, e, sizeof e) == 0 && !(t.mask & TF_EXP_MIN), "auto, nothing touched: exp_min stays keep");
    T(ae_build_target_ex(&c, &s, 2500, 16890, TF_EXP_MIN | TF_GAIN_TH, &t, e, sizeof e) == 0 && (t.mask & TF_EXP_MIN) &&
      t.exp_min == s.exp.stAuto.stExpTimeRange.u32Min && t.gain_th == 32768, "auto after the override: exp_min back to robcat's %u",
      t.exp_min);
    cfg_set(&c, "ae_mode", "keep", e, sizeof e);
    T(ae_build_target_ex(&c, &s, 2500, 16890, TF_EXP_MIN | TF_GAIN_TH, &t, e, sizeof e) == 0 && (t.mask & TF_GAIN_TH) &&
      t.gain_th == s.exp.stAuto.u32GainThreshold && t.exp_min == s.exp.stAuto.stExpTimeRange.u32Min,
      "ae_mode=keep after the override: threshold back to robcat's %u", t.gain_th);
    cfg_set(&c, "ae_mode", "slowshutter", e, sizeof e);
    cfg_set(&c, "exp_op", "manual", e, sizeof e);
    cfg_set(&c, "me_exp_us", "1500000", e, sizeof e);
    cfg_set(&c, "me_again", "31744", e, sizeof e);
    cfg_set(&c, "me_dgain", "auto", e, sizeof e);
    /* fixfps: one frame */
    cfg_set(&c, "ae_mode", "fixfps", e, sizeof e);
    cfg_set(&c, "me_exp_us", "100000", e, sizeof e);
    T(ae_build_target(&c, &s, 2500, 16890, &t, e, sizeof e) == 0 && strstr(t.note, "fixfps: the sensor cannot expose longer than one frame"),
      "fixfps manual note: %s", t.note);
    /* above the sensor */
    cfg_set(&c, "ae_mode", "slowshutter", e, sizeof e);
    cfg_set(&c, "me_exp_us", "2000000", e, sizeof e);
    T(ae_build_target(&c, &s, 2500, 16890, &t, e, sizeof e) == 0 && t.me_exp == 1939994, "me_exp clamped %u", t.me_exp);
    /* me_* without exp_op */
    cfg_set(&c, "exp_op", "keep", e, sizeof e);
    T(ae_build_target(&c, &s, 2500, 16890, &t, e, sizeof e) == 0 && strstr(t.note, "only take effect with exp_op=manual"), "me without op note");
    /* restore of manual fields */
    cfg_set(&c, "exp_op", "manual", e, sizeof e);
    ae_build_target(&c, &s, 2500, 16890, &t, e, sizeof e);
    ae_target_t rt;
    ae_target_restore(&s, t.mask, 0, 0, &rt);
    x = s.exp;
    ae_apply_exp(&x, &t);
    T(ae_exp_diff(&x, &rt, e, sizeof e) > 0 && strstr(e, "exp_op 1->0"), "restore puts enOpType back: %s", e);
    ae_apply_exp(&x, &rt);
    T(!memcmp(&x, &s.exp, sizeof x), "restore = robcat's struct");
    T(ae_field_get(&x, TF_ME_EXP) == 16384 && !strcmp(ae_field_name(TF_ME_EXP), "me_exp_us"), "field table");
}

static void test_v12_isp(void)
{
    ae_cfg_t c;
    char e[300];
    isp_target_t t;
    cfg_defaults(&c);
    isp_build_target(&c, &t);
    T(t.mask == 0, "ISP default: keep everything");
    T(cfg_set(&c, "nr_thresh", "256", e, sizeof e) != 0, "nr_thresh range");
    cfg_set(&c, "nr_thresh", "8", e, sizeof e);
    cfg_set(&c, "dpc_dynamic", "0", e, sizeof e);
    cfg_set(&c, "sharpen_edge", "30", e, sizeof e);
    cfg_set(&c, "bayer_sharpen_enable", "0", e, sizeof e);
    T(cfg_validate(&c, e, sizeof e) == 0, "valid: %s", e);
    isp_build_target(&c, &t);
    T(t.mask == (IF_BIT(IF_NR_OP) | IF_BIT(IF_NR_THRESH) | IF_BIT(IF_DP_DYN_EN) | IF_BIT(IF_YS_OP) | IF_BIT(IF_YS_EDGE) | IF_BIT(IF_BS_EN)),
      "ISP mask 0x%x", t.mask);
    T(t.v[IF_NR_OP] == OP_TYPE_MANUAL && t.v[IF_NR_THRESH] == 8 && t.v[IF_YS_OP] == OP_TYPE_MANUAL && t.v[IF_YS_EDGE] == 30 &&
      t.v[IF_DP_DYN_EN] == 0 && t.v[IF_BS_EN] == 0, "ISP values");
    cfg_set(&c, "sharpen_texture", "auto", e, sizeof e);
    T(cfg_validate(&c, e, sizeof e) != 0, "texture auto + edge number refused");
    cfg_set(&c, "sharpen_edge", "auto", e, sizeof e);
    cfg_set(&c, "nr_thresh", "auto", e, sizeof e);
    isp_build_target(&c, &t);
    T((t.mask & IF_BIT(IF_YS_OP)) && t.v[IF_YS_OP] == OP_TYPE_AUTO && !(t.mask & IF_BIT(IF_YS_EDGE)) &&
      (t.mask & IF_BIT(IF_NR_OP)) && t.v[IF_NR_OP] == OP_TYPE_AUTO && !(t.mask & IF_BIT(IF_NR_THRESH)), "auto -> op AUTO only");

    /* apply / diff / validate on real structs */
    static ISP_NR_ATTR_S nr;
    static ISP_DP_ATTR_S dp;
    static ISP_YUV_SHARPEN_ATTR_S ys;
    memset(&nr, 0, sizeof nr); nr.bEnable = HI_TRUE; nr.stManual.u8Thresh = 40;
    cfg_defaults(&c);
    cfg_set(&c, "nr_thresh", "8", e, sizeof e);
    cfg_set(&c, "dpc_dynamic", "0", e, sizeof e);
    cfg_set(&c, "sharpen_texture", "20", e, sizeof e);
    isp_build_target(&c, &t);
    T(isp_diff(ISPM_NR, &nr, &t, e, sizeof e) == 2 && !strcmp(e, "nr_op 0->1, nr_thresh 40->8"), "NR diff: %s", e);
    isp_apply(ISPM_NR, &nr, &t);
    T(nr.enOpType == OP_TYPE_MANUAL && nr.stManual.u8Thresh == 8 && nr.bEnable && isp_diff(ISPM_NR, &nr, &t, NULL, 0) == 0, "NR apply");
    memset(&dp, 0, sizeof dp); dp.stDynamicAttr.bEnable = HI_TRUE; dp.stStaticAttr.u16BrightCount = 2;
    dp.stStaticAttr.au32BrightTable[0] = 0x10020; dp.stStaticAttr.au32BrightTable[1] = 0x30040;
    isp_apply(ISPM_DP, &dp, &t);
    T(dp.stDynamicAttr.bEnable == 0 && dp.stStaticAttr.u16BrightCount == 2 && dp.stStaticAttr.au32BrightTable[1] == 0x30040, "DP apply keeps static table");
    T(isp_validate(ISPM_DP, &dp, e, sizeof e) == 0, "DP valid");
    dp.stStaticAttr.au32BrightTable[5] = 0x4000000;
    T(isp_validate(ISPM_DP, &dp, e, sizeof e) != 0, "DP table entry > 0x3FFFFFF refused");
    memset(&ys, 0, sizeof ys); ys.bEnable = HI_TRUE;
    isp_apply(ISPM_YSHP, &ys, &t);
    T(ys.enOpType == OP_TYPE_MANUAL && ys.stManual.u8TextureSt == 20 && ys.stManual.u8EdgeSt == 0, "YUV sharpen apply");
    ys.stManual.u8JagCtrl = 0x40;
    T(isp_validate(ISPM_YSHP, &ys, e, sizeof e) != 0, "u8JagCtrl > 0x3F refused");
    T(isp_field_by_name("dpc_dynamic") == IF_DP_DYN_EN && isp_field_mod(IF_YS_EDGE) == ISPM_YSHP &&
      isp_mod_fields(ISPM_NR) == (IF_BIT(IF_NR_EN) | IF_BIT(IF_NR_OP) | IF_BIT(IF_NR_THRESH)), "field table");
}

/* guarded Get: fake MPIs */
static int g_fake_mode;
static int fake_get(int m, void *p)
{
    size_t sz = isp_mod_size(m);
    if (g_fake_mode == 3) return ISP_E_NOSYS;
    if (g_fake_mode == 4) return (int)0xA01C8003;
    memset(p, 0, sz);
    if (m == ISPM_NR) { ((ISP_NR_ATTR_S *)p)->bEnable = HI_TRUE; ((ISP_NR_ATTR_S *)p)->stManual.u8Thresh = 33; }
    if (g_fake_mode == 1) memset((char *)p + sz, 0, 8);                      /* larger device struct */
    if (g_fake_mode == 2 && m == ISPM_NR) memset(p, 0xA5, 4);                 /* bEnable = 0xA5A5A5A5 */
    return 0;
}
static int fake_get_short(int m, void *p) { (void)m; memset(p, 0, 8); return 0; }   /* writes only 8 bytes */

static void test_v12_guard(void)
{
    char e[300];
    static ISP_YUV_SHARPEN_ATTR_S ys;
    ISP_NR_ATTR_S nr;
    g_fake_mode = 0;
    T(isp_get_guarded(fake_get, ISPM_NR, &nr, 1, e, sizeof e) == 0 && nr.stManual.u8Thresh == 33 && nr.bEnable == 1, "guarded get ok");
    g_fake_mode = 1;
    T(isp_get_guarded(fake_get, ISPM_NR, &nr, 0, e, sizeof e) == ISP_E_ABI && strstr(e, "wrote past 28 bytes"), "overrun: %s", e);
    g_fake_mode = 2;
    T(isp_get_guarded(fake_get, ISPM_NR, &nr, 0, e, sizeof e) == ISP_E_ABI && strstr(e, "Set refuses"), "implausible: %s", e);
    g_fake_mode = 3;
    T(isp_get_guarded(fake_get, ISPM_NR, &nr, 1, e, sizeof e) == ISP_E_NOSYS, "nosys passed through");
    T(isp_get_guarded(NULL, ISPM_NR, &nr, 1, e, sizeof e) == ISP_E_NOSYS, "no get -> nosys");
    g_fake_mode = 4;
    T(isp_get_guarded(fake_get, ISPM_NR, &nr, 1, e, sizeof e) == (int)0xA01C8003, "backend error passed through");
    T(isp_get_guarded(fake_get_short, ISPM_YSHP, &ys, 1, e, sizeof e) == ISP_E_ABI && strstr(e, "did not write sharpen_texture"),
      "probe: field never written: %s", e);
}

static void test_v12_state(void)
{
    ae_snapshot_t s, bl;
    ae_history_t h, h2;
    ae_target_t t;
    ae_cfg_t c;
    char e[256], path[64];
    device_snapshot(&s);
    s.isp.valid = IF_BIT(IF_DP_DYN_EN) | IF_BIT(IF_NR_THRESH);
    s.isp.v[IF_DP_DYN_EN] = 1;
    s.isp.v[IF_NR_THRESH] = 40;
    memset(&h, 0, sizeof h);
    cfg_defaults(&c);
    cfg_set(&c, "dpc_dynamic", "0", e, sizeof e);
    cfg_set(&c, "nr_thresh", "8", e, sizeof e);
    cfg_set(&c, "exp_op", "manual", e, sizeof e);
    cfg_set(&c, "me_exp_us", "500000", e, sizeof e);
    ae_build_target(&c, &s, 2500, 16890, &t, e, sizeof e);
    ae_hist_add(&h, &t, &s);
    T(ae_hist_has_isp(&h, IF_DP_DYN_EN, 0) && ae_hist_has_isp(&h, IF_NR_THRESH, 8) && !ae_hist_has_isp(&h, IF_DP_DYN_EN, 1), "ISP history");
    T(ae_hist_has(&h, TF_ME_EXP, 500000) && ae_hist_has(&h, TF_OP_TYPE, OP_TYPE_MANUAL), "manual history");
    snprintf(path, sizeof path, "/tmp/ae_ut_state.%d", (int)getpid());
    T(ae_state_save(path, &s, &h) == 0, "state save");
    memset(&bl, 0, sizeof bl);
    T(ae_state_load(path, &bl, &h2, e, sizeof e) == 0, "state load: %s", e);
    unlink(path);
    T(bl.isp.valid == s.isp.valid && bl.isp.v[IF_DP_DYN_EN] == 1 && bl.isp.v[IF_NR_THRESH] == 40, "ISP baseline round trip");
    T(ae_hist_has_isp(&h2, IF_DP_DYN_EN, 0) && ae_hist_has_isp(&h2, IF_NR_THRESH, 8) && ae_hist_has(&h2, TF_ME_EXP, 500000), "history round trip");
    T(bl.exp.enOpType == s.exp.enOpType && bl.exp.stManual.u32ExpTime == 16384, "manual baseline round trip");
    ae_target_t rt;
    ae_target_restore(&s, 0, 0, IF_ALL, &rt);
    T(rt.isp.mask == s.isp.valid && rt.isp.v[IF_DP_DYN_EN] == 1, "restore only known ISP fields");
}

/* ---------------- 1.3.0: sensor HCG ---------------- */
static void test_v13_hcg(void)
{
    ae_cfg_t c;
    char e[200], v[32];
    cfg_defaults(&c);
    T(c.hcg == CFG_KEEP && c.hcg_check_s == 0 && c.hcg_i2c_bus == 0 && c.hcg_i2c_addr == 0x1a, "1.3.0 defaults (hcg keep, no re-read)");
    T(cfg_set(&c, "hcg", "1", e, sizeof e) == 0 && c.hcg == 1, "hcg=1");
    T(cfg_set(&c, "hcg", "2", e, sizeof e) < 0, "hcg=2 rejected");
    T(cfg_set(&c, "hcg", "auto", e, sizeof e) < 0, "hcg=auto rejected (manual switch only)");
    T(cfg_set(&c, "hcg", "keep", e, sizeof e) == 0 && c.hcg == CFG_KEEP, "hcg=keep");
    T(cfg_set(&c, "hcg_i2c_addr", "0x34", e, sizeof e) == 0 && c.hcg_i2c_addr == 0x34, "hcg_i2c_addr hex");
    T(cfg_set(&c, "hcg_i2c_addr", "0x80", e, sizeof e) < 0, "8-bit form 0x80+ rejected (7-bit address)");
    T(cfg_set(&c, "hcg_check_s", "3601", e, sizeof e) < 0, "hcg_check_s range");
    cfg_get_text(&c, "hcg", v, sizeof v);
    T(!strcmp(v, "keep"), "hcg text keep");
    T(sns_hcg_value_ok(0x02) && sns_hcg_value_ok(0x12), "0x02 / 0x12 accepted");
    T(!sns_hcg_value_ok(0x01) && !sns_hcg_value_ok(0x11) && !sns_hcg_value_ok(0x00) && !sns_hcg_value_ok(0xff) && !sns_hcg_value_ok(0x32),
      "other modes / garbage refused");
    T(sns_hcg_value(0x02, 1) == 0x12 && sns_hcg_value(0x02, 0) == 0x02 && sns_hcg_value(0x12, 0) == 0x02, "on/off values keep FRSEL");

    ae_snapshot_t s, bl;
    ae_history_t h, h2;
    char path[64];
    memset(&s, 0, sizeof s);
    memset(&h, 0, sizeof h);
    h.hcg_on = 1;
    snprintf(path, sizeof path, "/tmp/ae_ut_hcg.%d", (int)getpid());
    T(ae_state_save(path, &s, &h) == 0, "state save");
    T(ae_state_load(path, &bl, &h2, e, sizeof e) == 0 && h2.hcg_on == 1, "hcg_on round trip");
    h.hcg_on = 0;
    T(ae_state_save(path, &s, &h) == 0 && ae_state_load(path, &bl, &h2, e, sizeof e) == 0 && h2.hcg_on == 0, "hcg_on cleared");
    unlink(path);
}

/* ---------------- 1.5.0: IR-CUT ---------------- */
static void test_v15_ircut(void)
{
    ae_cfg_t c;
    char e[200], v[32];
    cfg_defaults(&c);
    T(c.ircut == CFG_KEEP, "1.5.0 default ircut=keep");
    T(cfg_set(&c, "ircut", "night", e, sizeof e) == 0 && c.ircut == 1, "ircut=night");
    cfg_get_text(&c, "ircut", v, sizeof v);
    T(!strcmp(v, "night"), "ircut text night");
    T(cfg_set(&c, "ircut", "day", e, sizeof e) == 0 && c.ircut == 0, "ircut=day");
    T(cfg_set(&c, "ircut", "auto", e, sizeof e) < 0, "ircut=auto rejected (manual switch only)");
    T(cfg_set(&c, "ircut", "2", e, sizeof e) < 0, "ircut=2 rejected");
    T(cfg_set(&c, "ircut", "keep", e, sizeof e) == 0 && c.ircut == CFG_KEEP, "ircut=keep");
    T(IRCUT_GPIO_BASE + IRCUT_MASK_OFS == 0x12147200u && IRCUT_GPIO_BASE + IRCUT_DATA_OFS == 0x121473fcu &&
      IRCUT_MASK_OFS == IRCUT_BIT << 2, "masked data address of GPIO7_7 = 0x12147200 (IRCUT.md)");

    ae_snapshot_t s, bl;
    ae_history_t h, h2;
    char path[64];
    memset(&s, 0, sizeof s);
    memset(&h, 0, sizeof h);
    h.ircut_night = 1;
    snprintf(path, sizeof path, "/tmp/ae_ut_ircut.%d", (int)getpid());
    T(ae_state_save(path, &s, &h) == 0 && ae_state_load(path, &bl, &h2, e, sizeof e) == 0 && h2.ircut_night == 1 && !h2.hcg_on,
      "ircut_night round trip");
    h.ircut_night = 0;
    T(ae_state_save(path, &s, &h) == 0 && ae_state_load(path, &bl, &h2, e, sizeof e) == 0 && h2.ircut_night == 0, "ircut_night cleared");
    unlink(path);
}

/* ---------------- aegrab (grab.c) with a mock MPI ---------------- */
#define MW 64
#define MH 64
static struct {
    grab_dump_attr_t attr;
    uint32_t dep[GRAB_VI_RAW_CHN_MAX + 1], vdepth;
    int deliver;   /* VI channel the emulated driver queues the dump frames to */
    int enabled, gets, rels, old_frames, fail_get, bad_pixfmt, overflow, fail_restore_depth, empty, stop_after;
    int queue_model, old_seq;   /* 1.3.0: a non-blocking get (ms 0) finds the queue empty once the old frames are gone */
    int set_attr_calls, saw_raw_attr, saw_depth1, diags;
    uint64_t now;
    unsigned char raw[MH][100], y[MH][80], c[MH / 2][80];
} M;
static int mk_get_dump(int dev, grab_dump_attr_t *a) { *a = M.attr; return 0; }
static int mk_set_dump(int dev, const grab_dump_attr_t *a)
{
    M.set_attr_calls++;
    if (a->dump_type == GRAB_DUMP_TYPE_RAW && a->pixfmt == GRAB_PIXFMT_BAYER_12 && !a->crop_en) M.saw_raw_attr = 1;
    M.attr = *a;
    return 0;
}
static int mk_vi_get_depth(int chn, uint32_t *d) { if (chn < GRAB_VI_RAW_CHN_MIN || chn > GRAB_VI_RAW_CHN_MAX) return (int)0xa0108002u; *d = M.dep[chn]; return 0; }
static int mk_vi_set_depth(int chn, uint32_t d)
{
    if (chn < GRAB_VI_RAW_CHN_MIN || chn > GRAB_VI_RAW_CHN_MAX) return (int)0xa0108002u;
    if (d != 1 && M.fail_restore_depth) return (int)0xa0108003u;
    if (d == 1) M.saw_depth1 = 1;
    M.dep[chn] = d;
    return 0;
}
static int mk_en(int dev) { M.enabled = 1; memset(M.dep, 0, sizeof M.dep); return 0; }   /* enabling resets the raw channels */
static int mk_dis(int dev) { if (!M.enabled) return (int)0xa0108009u; M.enabled = 0; return 0; }
static int mk_pts(uint64_t *p) { *p = M.now; return 0; }
static void mk_fill(grab_frame_t *f, int yuv)
{
    grab_frame_lead_t *l = &f->f;
    memset(l, 0, sizeof *l);
    l->width = MW; l->height = MH; l->field = 4;
    l->pixfmt = yuv ? GRAB_PIXFMT_SP420 : GRAB_PIXFMT_BAYER_12;
    if (M.bad_pixfmt) l->pixfmt = 16;
    l->phy[0] = yuv ? 0x91000000u : 0x90000000u; l->phy[1] = yuv ? 0x92000000u : 0;
    l->stride[0] = yuv ? 80 : 100; l->stride[1] = yuv ? 80 : 0;
    M.now += 40000;
    l->pts = M.old_frames > 0 ? (M.old_frames--, 1000 + 1000 * (uint64_t)++M.old_seq) : M.now - 1000;   /* old frames: increasing pts < t0 */
    if (M.overflow) f->b[GRAB_FRAME_SIZE + 3] = 0;
}
static int mk_any_get(void *fr, int yuv, int chn, int ms)
{
    if (yuv && M.queue_model && ms == 0 && M.old_frames == 0) return (int)0xa007800eu;
    if (M.stop_after && M.gets >= M.stop_after) return (int)0xa010800eu;
    if (M.empty) return yuv ? (int)0xa007800eu : (int)0xa010800eu;
    if (M.fail_get) return (int)0xa0108010u;
    if (!yuv && (!M.enabled || chn != M.deliver || M.dep[chn] == 0)) return (int)0xa010800eu;
    M.gets++;
    mk_fill(fr, yuv);
    return 0;
}
static int mk_vi_get(int chn, void *f, int ms) { return chn >= GRAB_VI_RAW_CHN_MIN && chn <= GRAB_VI_RAW_CHN_MAX ? mk_any_get(f, 0, chn, ms) : (int)0xa0108002u; }
static int mk_vi_rel(int chn, const void *f) { M.rels++; return 0; }
static int mk_vp_depth(int g, int c, uint32_t *d) { *d = (g == 0 && c == 3) ? M.vdepth : 0; return 0; }
static int mk_vp_get(int g, int c, void *f, int ms) { return mk_any_get(f, 1, 0, ms); }
static int mk_vp_rel(int g, int c, const void *f) { M.rels++; return 0; }
static void *mk_mmap(uint32_t phy, uint32_t len)
{
    if (phy == 0x90000000u && len <= sizeof M.raw) return M.raw;
    if (phy == 0x91000000u && len <= sizeof M.y) return M.y;
    if (phy == 0x92000000u && len <= sizeof M.c) return M.c;
    return NULL;
}
static void mk_munmap(void *p, uint32_t len) { }
static int mk_stop(void) { return M.stop_after && M.gets >= M.stop_after; }
static void mk_diag(const char *why) { if (M.enabled) M.diags++; }
static const grab_ops_t mk_ops = {
    mk_get_dump, mk_set_dump, mk_vi_get_depth, mk_vi_set_depth, mk_en, mk_dis, mk_vi_get, mk_vi_rel,
    mk_vp_depth, mk_vp_get, mk_vp_rel, mk_pts, mk_mmap, mk_munmap, mk_stop, mk_diag
};
static const grab_dump_attr_t mk_orig = { 0, 16, 0, 0, 0, 0, 0, 0 };   /* robcat's (made-up) dump attribute */

static void mk_reset(void)
{
    memset(&M, 0, sizeof M);
    M.attr = mk_orig;
    M.deliver = GRAB_VI_RAW_CHN;   /* 19, as on the device */
    M.vdepth = 8;
    M.now = 5000000;
    /* raw: pixel (x,y) = (y * 64 + x) * 7 & 0xfff, packed 12 bit LE */
    for (int y = 0; y < MH; y++)
        for (int x = 0; x < MW; x += 2) {
            uint32_t a = (uint32_t)((y * MW + x) * 7) & 0xfff, b = (uint32_t)((y * MW + x + 1) * 7) & 0xfff, v = a | (b << 12);
            unsigned char *p = &M.raw[y][x / 2 * 3];
            p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); p[2] = (unsigned char)(v >> 16);
        }
    for (int y = 0; y < MH; y++) for (int x = 0; x < 80; x++) M.y[y][x] = (unsigned char)(x < MW ? y * 16 + x : 0xEE);
    for (int y = 0; y < MH / 2; y++) for (int x = 0; x < 80; x++) M.c[y][x] = (unsigned char)(x < MW ? 200 + y + x % 2 : 0xEE);
}

static int mk_vi_clean(void)
{
    for (int c = 0; c <= GRAB_VI_RAW_CHN_MAX; c++) if (M.dep[c]) return 0;
    return !memcmp(&M.attr, &mk_orig, sizeof mk_orig) && !M.enabled;
}

static void test_grab(void)
{
    char err[512], msg[256], st[] = "/tmp/aegrab_ut.state";
    grab_img_t img;
    grab_opts_t o = { GRAB_RAW, 1, 2000, 0, 3, st };
    unlink(st);

    /* unpack */
    unsigned char pk[6] = { 0x23, 0x61, 0x45, 0xff, 0x0f, 0x00 };
    uint16_t up[4];
    grab_unpack12(pk, 6, 4, 1, up);
    T(up[0] == 0x123 && up[1] == 0x456 && up[2] == 0xfff && up[3] == 0x000, "unpack12 %x %x %x %x", up[0], up[1], up[2], up[3]);

    /* state file round trip */
    grab_dump_attr_t a = { 1, 2, 3, -4, 5, 6, 7, 8 }, b;
    uint32_t d;
    long pid;
    int ch;
    T(grab_state_write(st, &a, 19, 3, 1234) == 0 && grab_state_read(st, &b, &ch, &d, &pid) == 0 && !memcmp(&a, &b, sizeof a) && ch == 19 && d == 3 && pid == 1234,
      "state file round trip");
    T(grab_state_write(st, &a, 19, 3, 1234) != 0, "state file is created exclusively (second writer refused)");
    unlink(st);
    T(grab_state_read(st, &b, &ch, &d, &pid) == 1, "no state file -> 1");
    { const char *old = "aegrab_state=1\npid=5\ndepth=2\nattr=0 1 2 3 4 5 6 7\nend=1\n"; write_file_atomic(st, old, strlen(old)); }
    T(grab_state_read(st, &b, &ch, &d, &pid) == 0 && ch == GRAB_VI_RAW_CHN_MIN && d == 2, "1.0.0/1.0.1 state file (no chn=) -> channel 18");
    unlink(st);

    /* raw: success */
    mk_reset();
    int r = grab_raw(&mk_ops, &o, &img, err, sizeof err);
    T(r == 0, "raw ok (%s)", err);
    T(M.saw_raw_attr && M.saw_depth1, "raw: dump attr RAW/12bpp/no crop and raw channel depth 1 during the grab");
    T(mk_vi_clean() && !file_exists(st), "raw: VI dump attr/depth restored, dump off, state file removed");
    T(img.width == MW && img.height == MH && img.len == MW * MH * 2 && img.skipped == 1, "raw: %ux%u len %lu skipped %d",
      img.width, img.height, (unsigned long)img.len, img.skipped);
    int okpix = img.data != NULL;
    for (int i = 0; okpix && i < MW * MH; i++) if (((uint16_t *)img.data)[i] != ((i * 7) & 0xfff)) okpix = 0;
    T(okpix, "raw: unpacked pixels match");
    T(M.gets == M.rels, "raw: every frame released (%d/%d)", M.gets, M.rels);
    grab_img_free(&img);

    /* the device queues the dump frames on channel 19: --raw-chn 18 (1.0.0..1.0.2 default) times out;
     * frames on another channel are found with --raw-chn and that channel's depth is restored */
    mk_reset();
    o.raw_chn = 18;
    o.timeout_ms = 300;
    r = grab_raw(&mk_ops, &o, &img, err, sizeof err);
    T(r == GRAB_E_TIMEOUT && mk_vi_clean(), "raw: frames on channel 19, reading 18 -> timeout, restored");
    mk_reset();
    M.deliver = 20;
    o.raw_chn = 20;
    o.timeout_ms = 2000;
    r = grab_raw(&mk_ops, &o, &img, err, sizeof err);
    T(r == 0 && img.width == MW && mk_vi_clean() && !file_exists(st), "raw --raw-chn 20: ok, channel 20 depth restored (%s)", err);
    grab_img_free(&img);
    o.raw_chn = 23;
    r = grab_raw(&mk_ops, &o, &img, err, sizeof err);
    T(r == GRAB_E_FORMAT && !file_exists(st), "raw --raw-chn 23 refused before any change");
    o.raw_chn = 0;

    /* raw: frames queued before the request are discarded */
    mk_reset();
    M.old_frames = 2;
    o.skip = 0;
    r = grab_raw(&mk_ops, &o, &img, err, sizeof err);
    T(r == 0 && img.skipped == 2 && img.pts >= img.t0, "raw: 2 frames older than the request discarded (skipped %d)", img.skipped);
    grab_img_free(&img);
    o.skip = 1;

    /* raw: GetFrame hard error -> restored */
    mk_reset();
    M.fail_get = 1;
    r = grab_raw(&mk_ops, &o, &img, err, sizeof err);
    T(r == GRAB_E_MPI && strstr(err, "0xa0108010") && !img.data, "raw: GetFrame error reported (%s)", err);
    T(mk_vi_clean() && !file_exists(st), "raw: restored after a GetFrame error");

    /* raw: wrong pixel format -> released + restored */
    mk_reset();
    M.bad_pixfmt = 1;
    r = grab_raw(&mk_ops, &o, &img, err, sizeof err);
    T(r == GRAB_E_FORMAT && strstr(err, "pixfmt") && M.gets == M.rels && mk_vi_clean(), "raw: wrong pixfmt -> FORMAT, released, restored (%s)", err);

    /* raw: the MPI writes past 184 bytes */
    mk_reset();
    M.overflow = 1;
    r = grab_raw(&mk_ops, &o, &img, err, sizeof err);
    T(r == GRAB_E_FORMAT && strstr(err, "184") && mk_vi_clean(), "raw: guard overwrite detected (%s)", err);

    /* raw: timeout */
    mk_reset();
    M.empty = 1;
    o.timeout_ms = 300;
    long long t = now_ms();
    r = grab_raw(&mk_ops, &o, &img, err, sizeof err);
    T(r == GRAB_E_TIMEOUT && now_ms() - t < 1500 && mk_vi_clean(), "raw: timeout after ~300 ms, restored (%s)", err);
    T(M.diags == 1, "raw timeout: diagnostics printed once, while the dump was still on");
    o.timeout_ms = 2000;

    /* raw: signal while waiting */
    mk_reset();
    M.stop_after = 1;
    r = grab_raw(&mk_ops, &o, &img, err, sizeof err);
    T(r == GRAB_E_STOP && mk_vi_clean() && M.gets == M.rels, "raw: interrupted -> restored");

    /* raw: restore fails -> state file kept, image still returned; a later restore finishes it */
    mk_reset();
    M.fail_restore_depth = 1;
    r = grab_raw(&mk_ops, &o, &img, err, sizeof err);
    T(r == GRAB_E_RESTORE && img.data && file_exists(st) && strstr(err, "NOT restored"), "raw: restore failure -> RESTORE, state kept (%s)", err);
    grab_img_free(&img);
    M.fail_restore_depth = 0;
    /* the state file names this (live, non-aegrab) process: treated as stale */
    r = grab_restore_stale(&mk_ops, st, msg, sizeof msg);
    T(r == 0 && mk_vi_clean() && !file_exists(st), "--restore: VI state restored from the state file (%s)", msg);

    /* killed run: device left in dump mode, state file present -> next grab restores first */
    mk_reset();
    grab_state_write(st, &mk_orig, GRAB_VI_RAW_CHN, 0, 999999);
    M.attr.pixfmt = GRAB_PIXFMT_BAYER_12; M.dep[GRAB_VI_RAW_CHN] = 1; M.enabled = 1;
    r = grab_raw(&mk_ops, &o, &img, err, sizeof err);
    T(r == 0 && mk_vi_clean() && !file_exists(st), "raw after kill -9: stale state restored, grab ok (%s)", err);
    grab_img_free(&img);

    /* incomplete state file (killed while writing it): nothing had been changed -> removed */
    mk_reset();
    write_file_atomic(st, "aegrab_state=1\npid=5\n", 21);
    r = grab_restore_stale(&mk_ops, st, msg, sizeof msg);
    T(r == 0 && !file_exists(st) && mk_vi_clean() && M.set_attr_calls == 0, "incomplete state file removed without touching VI");

    /* yuv */
    o.kind = GRAB_YUV;
    o.skip = 0;
    mk_reset();
    M.old_frames = 3;
    r = grab_yuv(&mk_ops, &o, &img, err, sizeof err);
    T(r == 0 && img.skipped == 3 && img.len == MW * MH * 3 / 2 && M.gets == M.rels, "yuv ok: 3 queued old frames discarded (%s)", err);
    int oky = img.data != NULL;
    for (int y = 0; oky && y < MH; y++) for (int x = 0; x < MW; x++) if (img.data[y * MW + x] != (unsigned char)(y * 16 + x)) oky = 0;
    for (int y = 0; oky && y < MH / 2; y++) for (int x = 0; x < MW; x++) if (img.data[MW * MH + y * MW + x] != (unsigned char)(200 + y + x % 2)) oky = 0;
    T(oky, "yuv: NV21 planes copied without stride padding");
    T(M.set_attr_calls == 0 && mk_vi_clean(), "yuv: VI untouched");
    grab_img_free(&img);
    mk_reset();
    M.vdepth = 0;
    r = grab_yuv(&mk_ops, &o, &img, err, sizeof err);
    T(r == GRAB_E_FORMAT && strstr(err, "depth 0") && M.gets == 0, "yuv: depth 0 refused, nothing fetched");
    mk_reset();
    o.vpss_chn = 1;
    r = grab_yuv(&mk_ops, &o, &img, err, sizeof err);
    T(r == GRAB_E_FORMAT, "yuv: channel without a user queue refused");
    o.vpss_chn = 3;

    /* 1.3.0 max_age_ms: the newest queued frame is taken without waiting when it is recent enough */
    mk_reset();
    M.queue_model = 1;
    M.old_frames = 3;                    /* pts 2000, 3000, 4000; t0 = 5 s */
    o.max_age_ms = 10000;
    r = grab_yuv(&mk_ops, &o, &img, err, sizeof err);
    T(r == 0 && img.queued == 1 && img.pts == 4000 && img.skipped == 2 && M.gets == 3 && M.gets == M.rels && img.copy_ms >= 0,
      "yuv max_age_ms: newest of 3 queued frames used, no wait (pts %llu, skipped %d, gets %d)", (unsigned long long)img.pts, img.skipped, M.gets);
    oky = img.data && img.len == MW * MH * 3 / 2 && img.data[MW + 1] == (unsigned char)(16 + 1);
    T(oky, "yuv max_age_ms: planes copied");
    grab_img_free(&img);
    mk_reset();
    M.queue_model = 1;
    M.old_frames = 3;
    o.max_age_ms = 1000;                 /* newest queued frame is ~5 s old: wait for a new one */
    r = grab_yuv(&mk_ops, &o, &img, err, sizeof err);
    T(r == 0 && img.queued == 0 && img.pts >= img.t0 && img.skipped == 3 && M.gets == 4 && M.gets == M.rels,
      "yuv max_age_ms: queued frame too old -> released, new frame waited for (skipped %d, gets %d)", img.skipped, M.gets);
    grab_img_free(&img);
    mk_reset();
    M.queue_model = 1;
    o.max_age_ms = 10000;                /* empty queue: wait as before */
    r = grab_yuv(&mk_ops, &o, &img, err, sizeof err);
    T(r == 0 && img.queued == 0 && img.pts >= img.t0 && img.skipped == 0 && M.gets == 1 && M.gets == M.rels,
      "yuv max_age_ms: empty queue -> next new frame");
    grab_img_free(&img);
    mk_reset();
    M.queue_model = 1;
    M.old_frames = 2;
    o.skip = 1;                          /* skip > 0 turns max_age_ms off */
    r = grab_yuv(&mk_ops, &o, &img, err, sizeof err);
    T(r == 0 && img.queued == 0 && img.skipped == 3 && img.pts >= img.t0 && M.gets == M.rels, "yuv max_age_ms with skip 1: old behaviour");
    grab_img_free(&img);
    o.skip = 0;
    mk_reset();
    M.queue_model = 1;
    M.old_frames = 2;
    M.bad_pixfmt = 1;
    r = grab_yuv(&mk_ops, &o, &img, err, sizeof err);
    T(r == GRAB_E_FORMAT && !img.data && M.gets == M.rels, "yuv max_age_ms: bad queued frame -> FORMAT, released");
    mk_reset();
    M.queue_model = 1;
    M.old_frames = 2;
    M.fail_get = 1;
    r = grab_yuv(&mk_ops, &o, &img, err, sizeof err);
    T(r == GRAB_E_MPI && !img.data && M.gets == M.rels, "yuv max_age_ms: GetChnFrame error -> MPI");
    o.max_age_ms = 0;
    unlink(st);
}

/* ---------------- aegrab serve (grab_srv.c): HTTP handler with the mock MPI ---------------- */
typedef struct { int status; char head[2048]; char *body; size_t blen; } srv_resp_t;

static void srv_read(int fd, srv_resp_t *rp)
{
    sbuf_t b;
    sb_init(&b);
    char tmp[4096];
    ssize_t n;
    while ((n = read(fd, tmp, sizeof tmp)) > 0) sb_put(&b, tmp, (size_t)n);
    memset(rp, 0, sizeof *rp);
    if (!b.p) return;
    sscanf(b.p, "HTTP/1.0 %d", &rp->status);
    char *e = strstr(b.p, "\r\n\r\n");
    if (!e) { sb_free(&b); return; }
    size_t hl = (size_t)(e - b.p);
    if (hl >= sizeof rp->head) hl = sizeof rp->head - 1;
    memcpy(rp->head, b.p, hl);
    rp->head[hl] = 0;
    rp->blen = b.len - (size_t)(e + 4 - b.p);
    rp->body = malloc(rp->blen + 1);
    memcpy(rp->body, e + 4, rp->blen);
    rp->body[rp->blen] = 0;
    sb_free(&b);
}

/* send `rq` (len bytes, or strlen) through a socketpair to grab_srv_handle and collect the answer */
static void srv_do(grab_srv_t *s, const char *rq, size_t len, srv_resp_t *rp)
{
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv)) { memset(rp, 0, sizeof *rp); return; }
    if (!len) len = strlen(rq);
    if (write(sv[0], rq, len) < 0) { }
    shutdown(sv[0], SHUT_WR);
    grab_srv_handle(s, sv[1]);
    srv_read(sv[0], rp);
    close(sv[0]);
}

static void srv_get(grab_srv_t *s, const char *method, const char *uri, const char *extra, srv_resp_t *rp)
{
    char rq[1024];
    snprintf(rq, sizeof rq, "%s %s HTTP/1.1\r\nHost: x\r\n%s\r\n", method, uri, extra ? extra : "");
    srv_do(s, rq, 0, rp);
}

static long hdr_long(const srv_resp_t *rp, const char *name)
{
    char k[64];
    snprintf(k, sizeof k, "\r\n%s: ", name);
    const char *p = strstr(rp->head, k);
    return p ? atol(p + strlen(k)) : -1;
}

static volatile sig_atomic_t g_srv_term;
static void srv_on_term(int sig) { g_srv_term = 1; }
static int srv_stop(void) { return g_srv_term != 0; }

static void test_grab_srv(void)
{
    char st[] = "/tmp/aegrab_ut_srv.state";
    grab_opts_t def = { GRAB_RAW, -1, 2000, 0, 3, st, GRAB_VI_RAW_CHN };
    grab_srv_t s;
    srv_resp_t r;
    unlink(st);
    grab_srv_init(&s, &mk_ops, &def, NULL);

    T(grab_srv_status_of(0) == 200 && grab_srv_status_of(GRAB_E_TIMEOUT) == 504 && grab_srv_status_of(GRAB_E_BUSY) == 409 &&
      grab_srv_status_of(GRAB_E_STOP) == 503 && grab_srv_status_of(GRAB_E_MPI) == 500 && grab_srv_status_of(GRAB_E_RESTORE) == 500,
      "serve: grab error -> HTTP status mapping");

    mk_reset();
    srv_get(&s, "GET", "/", NULL, &r);
    T(r.status == 200 && r.body && strstr(r.body, "/api/raw") && strstr(r.body, "/api/yuv"), "serve: GET / lists the endpoints");
    free(r.body);

    /* raw: frame bytes in the body, metadata in headers, VI restored */
    mk_reset();
    srv_get(&s, "GET", "/api/raw", NULL, &r);
    T(r.status == 200 && strstr(r.head, "Content-Type: application/octet-stream") && hdr_long(&r, "Content-Length") == MW * MH * 2 &&
      r.blen == MW * MH * 2, "serve: GET /api/raw -> 200, %d bytes (status %d, %lu bytes)", MW * MH * 2, r.status, (unsigned long)r.blen);
    T(hdr_long(&r, "X-Frame-Width") == MW && hdr_long(&r, "X-Frame-Height") == MH && hdr_long(&r, "X-Frame-Skipped") == 1 &&
      strstr(r.head, "X-Frame-Type: raw") && strstr(r.head, "X-Frame-Format: uint16le-12bit") && hdr_long(&r, "X-Frame-Pts") > 0,
      "serve: raw X-Frame-* headers (default skip 1)");
    int okpix = r.blen == MW * MH * 2;
    for (int i = 0; okpix && i < MW * MH; i++) { uint16_t v; memcpy(&v, r.body + 2 * i, 2); if (v != ((i * 7) & 0xfff)) okpix = 0; }
    T(okpix, "serve: raw body = unpacked pixels");
    T(mk_vi_clean() && !file_exists(st) && M.gets == M.rels, "serve: raw restored the VI dump state, every frame released");
    free(r.body);

    /* yuv with parameters in the query, then as a POST form body */
    mk_reset();
    M.old_frames = 2;
    srv_get(&s, "GET", "/api/yuv?skip=1&vpss=0:3&timeout_ms=1000", NULL, &r);
    T(r.status == 200 && r.blen == MW * MH * 3 / 2 && strstr(r.head, "X-Frame-Format: nv21") && hdr_long(&r, "X-Frame-Skipped") == 3 &&
      (unsigned char)r.body[1] == 1 && M.set_attr_calls == 0, "serve: GET /api/yuv?skip=1 -> NV21, 2 old + 1 skipped (status %d)", r.status);
    free(r.body);
    mk_reset();
    srv_do(&s, "POST /api/raw HTTP/1.1\r\nContent-Type: application/x-www-form-urlencoded\r\nContent-Length: 6\r\n\r\nskip=0", 0, &r);
    T(r.status == 200 && hdr_long(&r, "X-Frame-Skipped") == 0, "serve: POST /api/raw with form body skip=0 (status %d)", r.status);
    free(r.body);

    /* bad parameters: 400 before anything is touched */
    static const char *const bad[] = { "/api/raw?skip=abc", "/api/raw?skip=101", "/api/raw?foo=1", "/api/raw?foo", "/api/yuv?raw_chn=19",
                                       "/api/raw?vpss=0:3", "/api/yuv?vpss=0:12", "/api/raw?raw_chn=23", "/api/raw?timeout_ms=50" };
    for (unsigned i = 0; i < ARRAY_SIZE(bad); i++) {
        mk_reset();
        srv_get(&s, "GET", bad[i], NULL, &r);
        T(r.status == 400 && r.body && strstr(r.body, "\"bad_param\"") && M.set_attr_calls == 0 && M.gets == 0 && !file_exists(st),
          "serve: %s -> 400, nothing touched (status %d)", bad[i], r.status);
        free(r.body);
    }

    /* timeout -> 504 JSON, restored */
    mk_reset();
    M.empty = 1;
    long long t = now_ms();
    srv_get(&s, "GET", "/api/raw?timeout_ms=300", NULL, &r);
    T(r.status == 504 && r.body && strstr(r.body, "\"timeout\"") && now_ms() - t < 1500 && mk_vi_clean() && !file_exists(st),
      "serve: no frame -> 504 timeout, restored (status %d)", r.status);
    free(r.body);

    /* interrupted (SIGTERM while waiting) -> 503 */
    mk_reset();
    M.stop_after = 1;
    srv_get(&s, "GET", "/api/raw", NULL, &r);
    T(r.status == 503 && r.body && strstr(r.body, "\"stopped\"") && mk_vi_clean(), "serve: interrupted grab -> 503, restored");
    free(r.body);

    /* restore failure: frame dropped, 500, state kept; status shows it; POST /api/restore finishes it */
    mk_reset();
    M.fail_restore_depth = 1;
    srv_get(&s, "GET", "/api/raw", NULL, &r);
    T(r.status == 500 && r.body && strstr(r.body, "\"restore_failed\"") && strstr(r.body, "/api/restore") && file_exists(st),
      "serve: restore failure -> 500 restore_failed, state file kept (status %d)", r.status);
    free(r.body);
    srv_get(&s, "GET", "/api/status", NULL, &r);
    T(r.status == 200 && r.body && strstr(r.body, "\"state_pending\":true") && strstr(r.body, "\"code\":\"restore_failed\""),
      "serve: /api/status shows the pending state and the last error");
    free(r.body);
    srv_get(&s, "GET", "/api/restore", NULL, &r);
    T(r.status == 405, "serve: GET /api/restore -> 405");
    free(r.body);
    M.fail_restore_depth = 0;
    srv_get(&s, "POST", "/api/restore", NULL, &r);
    T(r.status == 200 && r.body && strstr(r.body, "\"restored\":true") && mk_vi_clean() && !file_exists(st), "serve: POST /api/restore restores");
    free(r.body);
    srv_get(&s, "POST", "/api/restore", NULL, &r);
    T(r.status == 200 && r.body && strstr(r.body, "\"restored\":false"), "serve: POST /api/restore with nothing to do");
    free(r.body);

    srv_get(&s, "GET", "/api/status", NULL, &r);
    T(r.status == 200 && r.body && strstr(r.body, "\"grabs_ok\":3") && strstr(r.body, "\"grabs_failed\":3") &&
      strstr(r.body, "\"raw_chn\":19") && strstr(r.body, "\"vpss\":\"0:3\""), "serve: /api/status counters (%s)", r.body ? r.body : "");
    free(r.body);

    /* routing */
    srv_get(&s, "GET", "/api/nope", NULL, &r);
    T(r.status == 404, "serve: unknown path -> 404");
    free(r.body);
    srv_get(&s, "DELETE", "/api/raw", NULL, &r);
    T(r.status == 405, "serve: DELETE /api/raw -> 405");
    free(r.body);
    srv_get(&s, "OPTIONS", "/api/raw", NULL, &r);
    T(r.status == 204 && strstr(r.head, "Access-Control-Allow-Origin: *"), "serve: OPTIONS -> 204 with CORS headers");
    free(r.body);
    srv_do(&s, "GET /api/sta", 0, &r);
    T(r.status == 0 && r.blen == 0, "serve: incomplete request -> closed without an answer");
    {
        size_t big = GRAB_SRV_RQMAX + 100;
        char *rq = malloc(big);
        memset(rq, 'a', big);
        memcpy(rq, "GET /api/status?x=", 18);
        srv_do(&s, rq, big, &r);
        T(r.status == 413, "serve: request over %d bytes -> 413", GRAB_SRV_RQMAX);
        free(r.body);
        free(rq);
    }
    srv_do(&s, "POST /api/raw HTTP/1.1\r\nContent-Length: 50\r\n\r\nskip=0", 0, &r);
    T(r.status == 400, "serve: body shorter than Content-Length -> 400");
    free(r.body);

    /* token */
    grab_srv_init(&s, &mk_ops, &def, "s3cret");
    mk_reset();
    srv_get(&s, "GET", "/api/raw", NULL, &r);
    T(r.status == 401 && M.gets == 0 && M.set_attr_calls == 0, "serve --token: no token -> 401, nothing grabbed");
    free(r.body);
    srv_get(&s, "GET", "/api/status", "X-Token: wrong\r\n", &r);
    T(r.status == 401, "serve --token: wrong token -> 401");
    free(r.body);
    srv_get(&s, "GET", "/api/status", "X-Token: s3cret\r\n", &r);
    T(r.status == 200, "serve --token: X-Token header accepted");
    free(r.body);
    srv_get(&s, "GET", "/api/yuv?token=s3cret", NULL, &r);
    T(r.status == 200 && r.blen == MW * MH * 3 / 2, "serve --token: token= parameter accepted (not an unknown parameter)");
    free(r.body);

    /* real TCP through grab_srv_listen / grab_srv_run in a child; SIGTERM ends the loop */
    int lfd = grab_srv_listen("127.0.0.1", 0);
    struct sockaddr_in sa;
    socklen_t sl = sizeof sa;
    T(lfd >= 0 && getsockname(lfd, (struct sockaddr *)&sa, &sl) == 0, "serve: listen on 127.0.0.1");
    T(grab_srv_listen("not-an-ip", 1) < 0, "serve: bad bind address refused");
    if (lfd >= 0) {
        mk_reset();
        pid_t pid = fork();
        if (pid == 0) {
            static grab_ops_t ops;
            ops = mk_ops;
            ops.stop_requested = srv_stop;
            struct sigaction sg;
            memset(&sg, 0, sizeof sg);
            sg.sa_handler = srv_on_term;
            sigaction(SIGTERM, &sg, NULL);
            grab_srv_init(&s, &ops, &def, NULL);
            grab_srv_run(&s, lfd);
            _exit(s.grabs_ok == 1 ? 0 : 3);
        }
        close(lfd);
        int c = socket(AF_INET, SOCK_STREAM, 0);
        int ok = c >= 0 && connect(c, (struct sockaddr *)&sa, sizeof sa) == 0;
        const char rq[] = "GET /api/yuv HTTP/1.0\r\n\r\n";
        if (ok) ok = write(c, rq, sizeof rq - 1) == (ssize_t)(sizeof rq - 1);
        if (ok) srv_read(c, &r); else memset(&r, 0, sizeof r);
        if (c >= 0) close(c);
        T(ok && r.status == 200 && r.blen == MW * MH * 3 / 2, "serve: TCP GET /api/yuv through the accept loop (status %d)", r.status);
        free(r.body);
        kill(pid, SIGTERM);
        int ws = 0;
        long long t1 = now_ms();
        while (waitpid(pid, &ws, WNOHANG) == 0 && now_ms() - t1 < 5000) usleep(20000);
        T(WIFEXITED(ws) && WEXITSTATUS(ws) == 0 && now_ms() - t1 < 3000, "serve: SIGTERM ends the loop (exit %d)", WIFEXITED(ws) ? WEXITSTATUS(ws) : -1);
    }
    unlink(st);
}

/* ---------------- 1.3.0: aegrab jpeg (grab_jpeg.c) ---------------- */
typedef struct { struct jpeg_error_mgr pub; jmp_buf jb; } tj_err_t;
static void tj_error(j_common_ptr c) { longjmp(((tj_err_t *)c->err)->jb, 1); }

/* decode to full size YCbCr (the library upsamples the chroma); 0 = ok.  samp: h/v factors of component 0..2 */
static int tj_decode(const unsigned char *f, size_t fl, unsigned char **ycc, uint32_t *w, uint32_t *h, int samp[6])
{
    struct jpeg_decompress_struct d;
    tj_err_t e;
    unsigned char *volatile out = NULL;
    d.err = jpeg_std_error(&e.pub);
    e.pub.error_exit = tj_error;
    if (setjmp(e.jb)) { jpeg_destroy_decompress(&d); free(out); return -1; }
    jpeg_create_decompress(&d);
    jpeg_mem_src(&d, (unsigned char *)f, (unsigned long)fl);
    if (jpeg_read_header(&d, TRUE) != JPEG_HEADER_OK || d.num_components != 3 || d.jpeg_color_space != JCS_YCbCr) { jpeg_destroy_decompress(&d); return -1; }
    for (int i = 0; i < 3; i++) { samp[2 * i] = d.comp_info[i].h_samp_factor; samp[2 * i + 1] = d.comp_info[i].v_samp_factor; }
    d.out_color_space = JCS_YCbCr;
    jpeg_start_decompress(&d);
    out = malloc((size_t)d.output_width * d.output_height * 3);
    while (d.output_scanline < d.output_height) {
        JSAMPROW row = out + (size_t)d.output_scanline * d.output_width * 3;
        jpeg_read_scanlines(&d, &row, 1);
    }
    *w = d.output_width;
    *h = d.output_height;
    jpeg_finish_decompress(&d);
    jpeg_destroy_decompress(&d);
    *ycc = out;
    return 0;
}

/* smooth NV21 test picture: Y = gradient, V/U = slow ramps */
static unsigned char *tj_frame(uint32_t w, uint32_t h, grab_img_t *img)
{
    unsigned char *p = malloc((size_t)w * h * 3 / 2);
    for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++) p[(size_t)y * w + x] = (unsigned char)(30 + (x * 180) / w + (y * 20) / h);
    for (uint32_t y = 0; y < h / 2; y++)
        for (uint32_t x = 0; x < w / 2; x++) {
            p[(size_t)w * h + (size_t)y * w + 2 * x] = (unsigned char)(90 + (x * 80) / (w / 2));       /* V = Cr */
            p[(size_t)w * h + (size_t)y * w + 2 * x + 1] = (unsigned char)(170 - (y * 60) / (h / 2)); /* U = Cb */
        }
    memset(img, 0, sizeof *img);
    img->kind = GRAB_YUV;
    img->width = w;
    img->height = h;
    img->data = p;
    img->len = (size_t)w * h * 3 / 2;
    return p;
}

static double tj_psnr_plane(const unsigned char *ycc, uint32_t w, uint32_t h, int comp, const grab_img_t *src, int scale, int range)
{
    double se = 0;
    uint32_t sw = src->width;
    const unsigned char *Y = src->data, *C = src->data + (size_t)src->width * src->height;
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            double ref;
            if (comp == 0) {
                ref = scale == 1 ? Y[(size_t)y * sw + x]
                                 : (Y[(size_t)(2 * y) * sw + 2 * x] + Y[(size_t)(2 * y) * sw + 2 * x + 1] +
                                    Y[(size_t)(2 * y + 1) * sw + 2 * x] + Y[(size_t)(2 * y + 1) * sw + 2 * x + 1]) / 4.0;
                if (range == JPEG_RANGE_LIMITED) ref = (ref - 16) * 255.0 / 219.0;
            } else {
                /* chroma sample covering this output pixel (nearest; the decoder interpolates) */
                uint32_t cx = scale == 1 ? x / 2 : x, cy = scale == 1 ? y / 2 : y;
                int off = comp == 2 ? 0 : 1;   /* NV21: V first; Cb = U (comp 1), Cr = V (comp 2) */
                ref = C[(size_t)cy * sw + 2 * cx + off];
                if (range == JPEG_RANGE_LIMITED) ref = (ref - 128) * 255.0 / 224.0 + 128;
            }
            if (ref < 0) ref = 0;
            if (ref > 255) ref = 255;
            double d = ycc[((size_t)y * w + x) * 3 + comp] - ref;
            se += d * d;
        }
    double mse = se / ((double)w * h);
    return mse <= 0 ? 99.0 : 10.0 * log10(255.0 * 255.0 / mse);
}

static void test_jpeg(void)
{
    char err[256], meta[128];
    grab_img_t img;
    unsigned char *f = NULL, *ycc = NULL;
    size_t fl = 0;
    uint32_t ow = 0, oh = 0, dw = 0, dh = 0;
    int samp[6];

    T(grab_jpeg_range_of("full") == JPEG_RANGE_FULL && grab_jpeg_range_of("limited") == JPEG_RANGE_LIMITED && grab_jpeg_range_of("tv") < 0 &&
      grab_jpeg_range_of(NULL) < 0 && !strcmp(grab_jpeg_range_name(JPEG_RANGE_LIMITED), "limited"), "jpeg: range names");

    /* sizes: 1080p-like multiple of 8 (luma used in place), widths/heights that are not multiples of 8 / 16 */
    static const uint32_t sz[][2] = { { 96, 64 }, { 64, 40 }, { 70, 38 }, { 18, 16 }, { 200, 120 } };
    for (unsigned i = 0; i < ARRAY_SIZE(sz); i++) {
        unsigned char *p = tj_frame(sz[i][0], sz[i][1], &img);
        grab_jpeg_opts_t o = { 95, 1, JPEG_RANGE_FULL };
        int r = grab_jpeg_encode(&img, &o, &f, &fl, &ow, &oh, meta, sizeof meta, err, sizeof err);
        int d = r ? -1 : tj_decode(f, fl, &ycc, &dw, &dh, samp);
        T(r == 0 && f && fl > 100 && f[0] == 0xff && f[1] == 0xd8 && f[fl - 2] == 0xff && f[fl - 1] == 0xd9 && ow == sz[i][0] && oh == sz[i][1],
          "jpeg %ux%u: encoded (%s, %lu bytes)", sz[i][0], sz[i][1], r ? err : meta, (unsigned long)fl);
        T(d == 0 && dw == sz[i][0] && dh == sz[i][1] && samp[0] == 2 && samp[1] == 2 && samp[2] == 1 && samp[3] == 1 && samp[4] == 1 && samp[5] == 1,
          "jpeg %ux%u: decodes as %ux%u YCbCr 4:2:0", sz[i][0], sz[i][1], dw, dh);
        if (!d) {
            double py = tj_psnr_plane(ycc, dw, dh, 0, &img, 1, JPEG_RANGE_FULL), pb = tj_psnr_plane(ycc, dw, dh, 1, &img, 1, JPEG_RANGE_FULL),
                   pr = tj_psnr_plane(ycc, dw, dh, 2, &img, 1, JPEG_RANGE_FULL);
            T(py > 38 && pb > 30 && pr > 30, "jpeg %ux%u: Y/Cb/Cr match the frame (PSNR %.1f / %.1f / %.1f dB; Cb = U, Cr = V)",
              sz[i][0], sz[i][1], py, pb, pr);
        }
        free(f); f = NULL; free(ycc); ycc = NULL;
        free(p);
    }

    /* meta: quality, luma range; JFIF APP0 present */
    unsigned char *p = tj_frame(64, 48, &img);
    grab_jpeg_opts_t o = { 0, 0, JPEG_RANGE_FULL };   /* defaults */
    int r = grab_jpeg_encode(&img, &o, &f, &fl, &ow, &oh, meta, sizeof meta, err, sizeof err);
    char want[64];
    unsigned ymin = 255, ymax = 0;
    for (int i = 0; i < 64 * 48; i++) { if (p[i] < ymin) ymin = p[i]; if (p[i] > ymax) ymax = p[i]; }
    snprintf(want, sizeof want, "q=%d scale=1 range=full y=%u..%u", JPEG_QUALITY_DEFAULT, ymin, ymax);
    T(r == 0 && !strcmp(meta, want) && fl > 20 && !memcmp(f + 6, "JFIF", 4), "jpeg: defaults, meta '%s' (want '%s'), JFIF header", meta, want);
    size_t l80 = fl;
    free(f); f = NULL;
    o.quality = 20;
    r = grab_jpeg_encode(&img, &o, &f, &fl, &ow, &oh, meta, sizeof meta, err, sizeof err);
    T(r == 0 && fl < l80 && strstr(meta, "q=20"), "jpeg: quality 20 is smaller (%lu < %lu bytes)", (unsigned long)fl, (unsigned long)l80);
    free(f); f = NULL;

    /* half size: 2x2 average of luma and chroma */
    o.quality = 95;
    o.scale = 2;
    r = grab_jpeg_encode(&img, &o, &f, &fl, &ow, &oh, meta, sizeof meta, err, sizeof err);
    int d = r ? -1 : tj_decode(f, fl, &ycc, &dw, &dh, samp);
    T(r == 0 && ow == 32 && oh == 24 && d == 0 && dw == 32 && dh == 24 && strstr(meta, "scale=2"), "jpeg scale 2: 64x48 -> %ux%u", ow, oh);
    if (!d) {
        double py = tj_psnr_plane(ycc, dw, dh, 0, &img, 2, JPEG_RANGE_FULL), pc = tj_psnr_plane(ycc, dw, dh, 2, &img, 2, JPEG_RANGE_FULL);
        T(py > 36 && pc > 28, "jpeg scale 2: luma / Cr are the 2x2 averages (PSNR %.1f / %.1f dB)", py, pc);
    }
    free(f); f = NULL; free(ycc); ycc = NULL;

    /* range limited: 16 -> 0, 235 -> 255, chroma 128 stays */
    o.scale = 1;
    o.range = JPEG_RANGE_LIMITED;
    r = grab_jpeg_encode(&img, &o, &f, &fl, &ow, &oh, meta, sizeof meta, err, sizeof err);
    d = r ? -1 : tj_decode(f, fl, &ycc, &dw, &dh, samp);
    if (!d) {
        double py = tj_psnr_plane(ycc, dw, dh, 0, &img, 1, JPEG_RANGE_LIMITED), pr = tj_psnr_plane(ycc, dw, dh, 2, &img, 1, JPEG_RANGE_LIMITED);
        T(py > 36 && pr > 28 && strstr(meta, "range=limited"), "jpeg range limited: expanded to 0..255 (PSNR %.1f / %.1f dB)", py, pr);
    } else T(0, "jpeg range limited: encode/decode failed (%s)", err);
    free(f); f = NULL; free(ycc); ycc = NULL;
    memset(p, 16, 64 * 24);                  /* top half black, bottom half white (video levels), neutral chroma */
    memset(p + 64 * 24, 235, 64 * 24);
    memset(p + 64 * 48, 128, 64 * 24);
    r = grab_jpeg_encode(&img, &o, &f, &fl, &ow, &oh, meta, sizeof meta, err, sizeof err);
    d = r ? -1 : tj_decode(f, fl, &ycc, &dw, &dh, samp);
    T(d == 0 && ycc[(5 * 64 + 5) * 3] <= 2 && ycc[(40 * 64 + 5) * 3] >= 253 && abs(ycc[(5 * 64 + 5) * 3 + 1] - 128) <= 1 && strstr(meta, "y=16..235"),
      "jpeg range limited: Y 16 -> %d, 235 -> %d, Cb 128 -> %d (%s)", d ? -1 : ycc[(5 * 64 + 5) * 3], d ? -1 : ycc[(40 * 64 + 5) * 3],
      d ? -1 : ycc[(5 * 64 + 5) * 3 + 1], meta);
    free(f); f = NULL; free(ycc); ycc = NULL;

    /* refused: nothing allocated */
    o.range = JPEG_RANGE_FULL;
    static const struct { int q, s, rg; uint32_t w, h; size_t len; int kind; const char *what; } bad[] = {
        { 101, 1, 0, 64, 48, 64 * 48 * 3 / 2, GRAB_YUV, "quality 101" },
        { 80, 3, 0, 64, 48, 64 * 48 * 3 / 2, GRAB_YUV, "scale 3" },
        { 80, 1, 7, 64, 48, 64 * 48 * 3 / 2, GRAB_YUV, "range 7" },
        { 80, 1, 0, 64, 48, 64 * 48 * 2, GRAB_YUV, "length mismatch" },
        { 80, 1, 0, 64, 48, 64 * 48 * 3 / 2, GRAB_RAW, "raw frame" },
        { 80, 1, 0, 63, 48, 63 * 48 * 3 / 2, GRAB_YUV, "odd width" },
        { 80, 1, 0, 8, 8, 8 * 8 * 3 / 2, GRAB_YUV, "8x8 (too small)" },
        { 80, 2, 0, 66, 48, 66 * 48 * 3 / 2, GRAB_YUV, "scale 2 with width 66" },
    };
    for (unsigned i = 0; i < ARRAY_SIZE(bad); i++) {
        grab_img_t b = img;
        b.width = bad[i].w; b.height = bad[i].h; b.len = bad[i].len; b.kind = bad[i].kind;
        grab_jpeg_opts_t bo = { bad[i].q, bad[i].s, bad[i].rg };
        f = (unsigned char *)1;
        r = grab_jpeg_encode(&b, &bo, &f, &fl, &ow, &oh, meta, sizeof meta, err, sizeof err);
        T(r == GRAB_E_FORMAT && !f && fl == 0 && err[0], "jpeg: %s refused (%s)", bad[i].what, err);
    }
    f = NULL;
    free(p);

    /* grab_yuv + grab_jpeg_encode, then GET /api/jpeg through the server */
    char st[] = "/tmp/aegrab_ut_jpeg.state";
    grab_opts_t go = { GRAB_YUV, 0, 2000, 0, 3, st, GRAB_VI_RAW_CHN };
    mk_reset();
    r = grab_yuv(&mk_ops, &go, &img, err, sizeof err);
    grab_jpeg_opts_t jo = { 90, 1, JPEG_RANGE_FULL };
    unsigned char *nv = r ? NULL : img.data;
    grab_img_t keep = img;
    int r2 = r ? -1 : grab_jpeg_encode(&img, &jo, &f, &fl, &ow, &oh, meta, sizeof meta, err, sizeof err);
    d = r2 ? -1 : tj_decode(f, fl, &ycc, &dw, &dh, samp);
    T(d == 0 && dw == MW && dh == MH && tj_psnr_plane(ycc, dw, dh, 0, &keep, 1, JPEG_RANGE_FULL) > 30, "jpeg: grab_yuv + grab_jpeg_encode (%s)", meta);
    free(f); f = NULL; free(ycc); ycc = NULL;

    grab_srv_t s;
    srv_resp_t rp;
    grab_srv_init(&s, &mk_ops, &go, NULL);
    T(s.jpeg.quality == JPEG_QUALITY_DEFAULT && s.jpeg.scale == 1 && s.jpeg.range == JPEG_RANGE_FULL, "serve: jpeg defaults after init");
    mk_reset();
    M.old_frames = 2;
    srv_get(&s, "GET", "/api/jpeg", NULL, &rp);
    d = rp.status == 200 && rp.body ? tj_decode((unsigned char *)rp.body, rp.blen, &ycc, &dw, &dh, samp) : -1;
    T(rp.status == 200 && strstr(rp.head, "Content-Type: image/jpeg") && strstr(rp.head, "X-Frame-Type: jpeg") &&
      strstr(rp.head, "X-Frame-Format: jpeg\r\n") && strstr(rp.head, "Content-Disposition: inline; filename=\"aegrab-") &&
      strstr(rp.head, ".jpg\"") &&strstr(rp.head, "X-Jpeg-Meta: q=80 scale=1 range=full y=") && hdr_long(&rp, "X-Frame-Width") == MW &&
      hdr_long(&rp, "X-Frame-Height") == MH && hdr_long(&rp, "X-Frame-Skipped") == 2 && hdr_long(&rp, "X-Frame-Queued") == 0 &&
      hdr_long(&rp, "X-Frame-Encode-Ms") >= 0 && hdr_long(&rp, "X-Frame-Copy-Ms") >= 0 && hdr_long(&rp, "Content-Length") == (long)rp.blen &&
      strstr(rp.head, "Cache-Control: no-store") && d == 0 && dw == MW && dh == MH && M.gets == M.rels && M.set_attr_calls == 0,
      "serve: GET /api/jpeg -> image/jpeg %ux%u (status %d)", dw, dh, rp.status);
    if (!d) T(tj_psnr_plane(ycc, dw, dh, 0, &keep, 1, JPEG_RANGE_FULL) > 30, "serve: /api/jpeg picture = the yuv frame");
    free(rp.body); free(ycc); ycc = NULL;
    free(nv);
    mk_reset();
    srv_do(&s, "POST /api/jpeg HTTP/1.1\r\nContent-Length: 34\r\n\r\nquality=50&scale=2&range=limited&x", 0, &rp);
    T(rp.status == 400 && rp.body && strstr(rp.body, "unknown parameter 'x'") && M.gets == 0, "serve: POST /api/jpeg with an unknown parameter -> 400");
    free(rp.body);
    mk_reset();
    srv_do(&s, "POST /api/jpeg HTTP/1.1\r\nContent-Length: 32\r\n\r\nquality=50&scale=2&range=limited", 0, &rp);
    T(rp.status == 200 && hdr_long(&rp, "X-Frame-Width") == MW / 2 && hdr_long(&rp, "X-Frame-Height") == MH / 2 &&
      strstr(rp.head, "X-Jpeg-Meta: q=50 scale=2 range=limited") && rp.body && (unsigned char)rp.body[0] == 0xff,
      "serve: POST /api/jpeg quality=50&scale=2&range=limited -> %ldx%ld (status %d)", hdr_long(&rp, "X-Frame-Width"), hdr_long(&rp, "X-Frame-Height"), rp.status);
    free(rp.body);
    mk_reset();
    M.queue_model = 1;
    M.old_frames = 3;
    srv_get(&s, "GET", "/api/jpeg?max_age_ms=60000", NULL, &rp);
    T(rp.status == 200 && hdr_long(&rp, "X-Frame-Queued") == 1 && hdr_long(&rp, "X-Frame-Pts") == 4000 && hdr_long(&rp, "X-Frame-Skipped") == 2 &&
      M.gets == 3 && M.gets == M.rels, "serve: /api/jpeg?max_age_ms -> newest queued frame, no wait");
    free(rp.body);
    mk_reset();
    M.queue_model = 1;
    M.old_frames = 1;
    srv_get(&s, "GET", "/api/yuv?max_age_ms=60000", NULL, &rp);
    T(rp.status == 200 && hdr_long(&rp, "X-Frame-Queued") == 1 && rp.blen == MW * MH * 3 / 2 && !strstr(rp.head, "X-Frame-Encode-Ms:"),
      "serve: /api/yuv?max_age_ms -> queued frame as NV21");
    free(rp.body);
    static const char *const badj[] = { "/api/jpeg?quality=0", "/api/jpeg?quality=101", "/api/jpeg?scale=3", "/api/jpeg?range=tv",
                                        "/api/jpeg?compress=1", "/api/jpeg?raw_chn=19", "/api/jpeg?max_age_ms=-1", "/api/yuv?quality=80",
                                        "/api/raw?max_age_ms=10", "/api/dng?scale=2" };
    for (unsigned i = 0; i < ARRAY_SIZE(badj); i++) {
        mk_reset();
        srv_get(&s, "GET", badj[i], NULL, &rp);
        T(rp.status == 400 && rp.body && strstr(rp.body, "bad_param") && M.gets == 0 && M.set_attr_calls == 0, "serve: %s -> 400 (status %d)", badj[i], rp.status);
        free(rp.body);
    }
    mk_reset();
    M.empty = 1;
    srv_get(&s, "GET", "/api/jpeg?timeout_ms=300", NULL, &rp);
    T(rp.status == 504 && rp.body && strstr(rp.body, "\"timeout\""), "serve: /api/jpeg without a frame -> 504");
    free(rp.body);
    s.jpeg.quality = 60; s.jpeg.scale = 2; s.jpeg.range = JPEG_RANGE_LIMITED; s.def.max_age_ms = 500;
    mk_reset();
    srv_get(&s, "GET", "/api/jpeg", NULL, &rp);
    T(rp.status == 200 && strstr(rp.head, "X-Jpeg-Meta: q=60 scale=2 range=limited") && hdr_long(&rp, "X-Frame-Queued") == 0 &&
      hdr_long(&rp, "X-Frame-Skipped") == 0 && M.gets == 1 && M.gets == M.rels,
      "serve: --quality/--scale/--range/--max-age-ms are the /api/jpeg defaults (a frame newer than the request ends the drain)");
    free(rp.body);
    srv_get(&s, "GET", "/api/status", NULL, &rp);
    T(rp.status == 200 && rp.body && strstr(rp.body, "\"type\":\"jpeg\"") && strstr(rp.body, "\"jpeg_quality\":60") &&
      strstr(rp.body, "\"jpeg_scale\":2") && strstr(rp.body, "\"jpeg_range\":\"limited\"") && strstr(rp.body, "\"max_age_ms\":500") &&
      strstr(rp.body, "\"width\":32"), "serve: /api/status names the jpeg request and defaults (%s)", rp.body ? rp.body : "");
    free(rp.body);
    srv_get(&s, "GET", "/", NULL, &rp);
    T(rp.status == 200 && rp.body && strstr(rp.body, "/api/jpeg") && strstr(rp.body, "max_age_ms"), "serve: GET / lists /api/jpeg");
    free(rp.body);
    unlink(st);
}

/* every allocation of the encoder fails once: no leak, no double free, *out only set on success.
 * (1.3.0 freed libjpeg's first output buffer twice when a later enlargement failed) */
static void test_jpeg_oom(void)
{
    enum { OW = 640, OH = 480 };
    char err[256], meta[128];
    grab_img_t img;
    memset(&img, 0, sizeof img);
    img.kind = GRAB_YUV; img.width = OW; img.height = OH; img.len = OW * OH * 3 / 2;
    img.data = malloc(img.len);
    if (!img.data) { T(0, "jpeg oom: test image"); return; }
    uint32_t x = 1;   /* noise: the file outgrows the first output buffer several times */
    for (size_t i = 0; i < img.len; i++) { x = x * 1103515245u + 12345u; img.data[i] = (unsigned char)(x >> 16); }
    for (int scale = 1; scale <= 2; scale++) {
        grab_jpeg_opts_t o = { 95, scale, JPEG_RANGE_FULL };
        int total = 0, nomem = 0;
        for (int at = 0; at <= total; at++) {   /* at 0: nothing fails, counts the allocations */
            unsigned char *f = NULL;
            size_t fl = 0;
            uint32_t ow, oh;
            memset(&g_mt, 0, sizeof g_mt);
            g_mt.fail_at = at;
            g_mt.on = 1;
            int r = grab_jpeg_encode(&img, &o, &f, &fl, &ow, &oh, meta, sizeof meta, err, sizeof err);
            g_mt.on = 0;
            if (!at) {
                total = g_mt.n;
                T(r == 0 && fl > 65536 && total >= 4, "jpeg oom: scale %d baseline (%d allocations, %lu bytes)", scale, total, (unsigned long)fl);
            }
            if (r) nomem++;
            /* libjpeg retries some pool allocations with a smaller size: success is fine too */
            T(r == 0 ? f && fl && g_mt.live == 1 : r == GRAB_E_NOMEM && !f && !fl && err[0] && g_mt.live == 0,
              "jpeg oom: scale %d allocation %d/%d fails -> rc %d, %d blocks left (%s)", scale, at, total, r, g_mt.live, r ? err : "ok");
            T(g_mt.bad_free == 0, "jpeg oom: scale %d allocation %d/%d fails -> %d frees of a dead block", scale, at, total, g_mt.bad_free);
            if (!g_mt.bad_free) free(f);
        }
        T(nomem >= 4, "jpeg oom: scale %d, %d of %d failures reported as NOMEM", scale, nomem, total);
    }
    free(img.data);
}

/* ---------------- 1.6.0: VPSS 3DNR ---------------- */
static void test_v16_nr3d(void)
{
    ae_cfg_t c;
    char e[300], v[32];
    cfg_defaults(&c);
    T(c.nr3d == CFG_KEEP && c.nr3d_check_s == 5, "1.6.0 default nr3d=keep, nr3d_check_s=5");
    T(cfg_set(&c, "nr3d", "off", e, sizeof e) == 0 && c.nr3d == 0, "nr3d=off");
    cfg_get_text(&c, "nr3d", v, sizeof v);
    T(!strcmp(v, "off"), "nr3d text off");
    T(cfg_set(&c, "nr3d", "on", e, sizeof e) == 0 && c.nr3d == 1, "nr3d=on");
    T(cfg_set(&c, "nr3d", "0", e, sizeof e) == 0 && c.nr3d == 0, "nr3d=0 accepted as off");
    T(cfg_set(&c, "nr3d", "auto", e, sizeof e) < 0, "nr3d=auto rejected (on / off only)");
    T(cfg_set(&c, "nr3d", "2", e, sizeof e) < 0, "nr3d=2 rejected");
    T(cfg_set(&c, "nr3d", "keep", e, sizeof e) == 0 && c.nr3d == CFG_KEEP, "nr3d=keep");
    T(cfg_set(&c, "nr3d_check_s", "3601", e, sizeof e) < 0 && cfg_set(&c, "nr3d_check_s", "0", e, sizeof e) == 0, "nr3d_check_s range");

    /* ioctl numbers of libmpi.so: _IOR / _IOW('P', nr, 96 bytes) */
    T((VPSS_IOC_GET_ATTR >> 16 & 0x3fff) == VPSS_ATTR_SIZE && (VPSS_IOC_SET_ATTR >> 16 & 0x3fff) == VPSS_ATTR_SIZE &&
      (VPSS_IOC_GET_ATTR >> 30) == 2 && (VPSS_IOC_SET_ATTR >> 30) == 1 && (VPSS_IOC_GET_ATTR >> 8 & 0xff) == 'P',
      "VPSS GetGrpAttr / SetGrpAttr ioctls carry 96 bytes, R / W");
    T(VGA_NR * 4 == 20, "bNrEn at byte 20 of VPSS_GRP_ATTR_S");

    unsigned w[VPSS_ATTR_WORDS] = { 1920, 1080, 23, 0, 0, 1, 0, 2, 0, 0, 0, 1 };   /* the device (VPSS_3DNR.md) */
    T(vpss_attr_plausible(w, e, sizeof e), "device group attributes pass the layout check");
    w[VGA_NR] = 0;
    T(vpss_attr_plausible(w, e, sizeof e), "bNrEn 0 passes too");
    w[VGA_NR] = 2;
    T(!vpss_attr_plausible(w, e, sizeof e) && strstr(e, "HI_BOOL"), "bNrEn 2 rejected");
    w[VGA_NR] = 1; w[VGA_MAXW] = 0;
    T(!vpss_attr_plausible(w, e, sizeof e) && strstr(e, "u32MaxW"), "MaxW 0 rejected");
    w[VGA_MAXW] = 1920; w[VGA_NR_TYPE] = 1;
    T(!vpss_attr_plausible(w, e, sizeof e) && strstr(e, "enNrType"), "snap group rejected");
    w[VGA_NR_TYPE] = 0; w[VGA_NR_REFNUM] = 0;
    T(!vpss_attr_plausible(w, e, sizeof e), "0 reference frames rejected");

    vpss_err_text((int)0xa0078009u, e, sizeof e);
    T(strstr(e, "NOT_PERM") && strstr(e, "0xa0078009"), "HI_ERR_VPSS_NOT_PERM named");
    vpss_err_text(-2, e, sizeof e);
    T(strstr(e, "No such file") != NULL, "-ENOENT as strerror");

    ae_snapshot_t s, bl;
    ae_history_t h, h2;
    char path[64];
    memset(&s, 0, sizeof s);
    memset(&h, 0, sizeof h);
    h.nr3d_off = 1;
    snprintf(path, sizeof path, "/tmp/ae_ut_nr3d.%d", (int)getpid());
    T(ae_state_save(path, &s, &h) == 0 && ae_state_load(path, &bl, &h2, e, sizeof e) == 0 && h2.nr3d_off == 1 && !h2.ircut_night && !h2.hcg_on,
      "nr3d_off round trip");
    h.nr3d_off = 0;
    T(ae_state_save(path, &s, &h) == 0 && ae_state_load(path, &bl, &h2, e, sizeof e) == 0 && h2.nr3d_off == 0, "nr3d_off cleared");
    unlink(path);
}

/* ---------------- aegrab dng (grab_dng.c): container, lossless JPEG, colour ---------------- */
static unsigned rd16(const unsigned char *p) { return p[0] | (unsigned)p[1] << 8; }
static uint32_t rd32(const unsigned char *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* a TIFF entry of the IFD at `ifd`: pointer to its value bytes (inline or not), count; NULL = absent */
static const unsigned char *tif_tag(const unsigned char *f, size_t len, uint32_t ifd, unsigned tag, unsigned *type, uint32_t *count)
{
    if (ifd + 2 > len) return NULL;
    unsigned n = rd16(f + ifd);
    static const unsigned tsz[13] = { 0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8 };
    for (unsigned i = 0; i < n && ifd + 2 + 12 * (i + 1) <= len; i++) {
        const unsigned char *e = f + ifd + 2 + 12 * i;
        if (rd16(e) != tag) continue;
        *type = rd16(e + 2);
        *count = rd32(e + 4);
        size_t sz = (size_t)(*type < 13 ? tsz[*type] : 1) * *count;
        if (sz <= 4) return e + 8;
        uint32_t off = rd32(e + 8);
        return off + sz <= len ? f + off : NULL;
    }
    return NULL;
}
static long tif_num(const unsigned char *f, size_t len, uint32_t ifd, unsigned tag, unsigned idx)
{
    unsigned t;
    uint32_t c;
    const unsigned char *v = tif_tag(f, len, ifd, tag, &t, &c);
    if (!v || idx >= c) return -1;
    return t == 3 ? (long)rd16(v + 2 * idx) : t == 4 ? (long)rd32(v + 4 * idx) : t == 1 ? (long)v[idx] : -1;
}
static double tif_rat(const unsigned char *f, size_t len, uint32_t ifd, unsigned tag, unsigned idx)
{
    unsigned t;
    uint32_t c;
    const unsigned char *v = tif_tag(f, len, ifd, tag, &t, &c);
    if (!v || idx >= c || (t != 5 && t != 10)) return -1e9;
    uint32_t a = rd32(v + 8 * idx), b = rd32(v + 8 * idx + 4);
    return t == 10 ? (double)(int32_t)a / (int32_t)b : (double)a / b;
}

/* minimal lossless JPEG decoder (SOF3, 1 DHT, predictor 1, any number of components) -> w*h samples */
typedef struct { const unsigned char *p, *end; uint32_t acc; int n; } brd_t;
static int brd_bit(brd_t *b)
{
    if (!b->n) {
        if (b->p >= b->end) return -1;
        unsigned c = *b->p++;
        if (c == 0xff) { if (b->p < b->end && *b->p == 0) b->p++; else return -1; }
        b->acc = c;
        b->n = 8;
    }
    return (int)(b->acc >> --b->n) & 1;
}
static int lj92_decode(const unsigned char *j, size_t len, uint16_t *out, uint32_t *w, uint32_t *h)
{
    const unsigned char *p = j, *end = j + len;
    int prec = 0, nc = 0, maxcode[17], valptr[17], mincode[17], have = 0;
    unsigned char vals[256];
    uint32_t X = 0, Y = 0;
    if (len < 4 || p[0] != 0xff || p[1] != 0xd8) return -1;
    p += 2;
    for (;;) {
        if (p + 4 > end || p[0] != 0xff) return -1;
        unsigned m = p[1], l = (unsigned)p[2] << 8 | p[3];
        const unsigned char *s = p + 4;
        if (m == 0xc3) { prec = s[0]; Y = (uint32_t)s[1] << 8 | s[2]; X = (uint32_t)s[3] << 8 | s[4]; nc = s[5]; }
        else if (m == 0xc4) {
            const unsigned char *bits = s + 1;
            int k = 0, code = 0;
            memcpy(vals, s + 17, l - 19);
            for (int i = 1; i <= 16; i++) {
                valptr[i] = k; mincode[i] = code;
                code += bits[i - 1]; k += bits[i - 1];
                maxcode[i] = bits[i - 1] ? code - 1 : -1;
                code <<= 1;
            }
            have = 1;
        } else if (m == 0xda) { p += 2 + l; break; }
        else return -1;
        p += 2 + l;
    }
    if (!have || !nc || prec < 2 || prec > 16) return -1;
    brd_t b = { p, end, 0, 0 };
    uint32_t W = X * (uint32_t)nc;
    for (uint32_t y = 0; y < Y; y++)
        for (uint32_t x = 0; x < W; x++) {
            int code = 0, l = 0, t = -1;
            while (l < 16) {
                int bit = brd_bit(&b);
                if (bit < 0) return -1;
                code = code << 1 | bit;
                l++;
                if (maxcode[l] >= 0 && code <= maxcode[l]) { t = vals[valptr[l] + code - mincode[l]]; break; }
            }
            if (t < 0) return -1;
            int d = 0;
            if (t == 16) d = -32768;
            else if (t) {
                for (int i = 0; i < t; i++) { int bit = brd_bit(&b); if (bit < 0) return -1; d = d << 1 | bit; }
                if (d < (1 << (t - 1))) d -= (1 << t) - 1;
            }
            int pred = x >= (uint32_t)nc ? out[y * W + x - nc] : y ? out[(y - 1) * W + x] : 1 << (prec - 1);
            out[y * W + x] = (uint16_t)(pred + d);
        }
    *w = W;
    *h = Y;
    return 0;
}

/* decode the image of a DNG (strip or lj92 tiles) into img (w*h); 0 = ok */
static int dng_decode(const unsigned char *f, size_t len, uint16_t *img, uint32_t w, uint32_t h)
{
    uint32_t ifd = rd32(f + 4);
    long comp = tif_num(f, len, ifd, 259, 0);
    if (comp == 1) {
        long off = tif_num(f, len, ifd, 273, 0), cnt = tif_num(f, len, ifd, 279, 0);
        if (off < 0 || cnt != (long)w * h * 2 || (size_t)(off + cnt) > len) return -1;
        for (size_t i = 0; i < (size_t)w * h; i++) img[i] = (uint16_t)rd16(f + off + 2 * i);
        return 0;
    }
    long tw = tif_num(f, len, ifd, 322, 0), th = tif_num(f, len, ifd, 323, 0);
    if (comp != 7 || tw <= 0 || th <= 0) return -1;
    uint32_t tx = (w + tw - 1) / tw, ty = (h + th - 1) / th;
    uint16_t *t = malloc((size_t)tw * th * 2);
    for (uint32_t k = 0; k < tx * ty; k++) {
        long off = tif_num(f, len, ifd, 324, k), cnt = tif_num(f, len, ifd, 325, k);
        uint32_t dw, dh;
        if (off < 0 || cnt <= 0 || (size_t)(off + cnt) > len || lj92_decode(f + off, (size_t)cnt, t, &dw, &dh) || dw != (uint32_t)tw || dh != (uint32_t)th) { free(t); return -1; }
        uint32_t x0 = k % tx * tw, y0 = k / tx * th;
        for (uint32_t y = 0; y < (uint32_t)th && y0 + y < h; y++)
            for (uint32_t x = 0; x < (uint32_t)tw && x0 + x < w; x++) img[(y0 + y) * w + x0 + x] = t[y * tw + x];
    }
    free(t);
    return 0;
}

static void test_dng(const char *proc)
{
    char err[256], meta[256];
    /* the ISP state of the device */
    grab_isp_meta_t m;
    T(grab_isp_meta_read(proc, &m) == 0 && m.have_awb && m.have_ccm && m.have_ae && m.have_bayer, "dng: /proc/umap/isp parsed");
    T(fabs(m.gain[0] - 0x221 / 256.0) < 1e-9 && fabs(m.gain[1] - 0x10f / 256.0) < 1e-9 && fabs(m.gain[3] - 0x211 / 256.0) < 1e-9 && m.cotemp == 5780,
      "dng: AWB gains 0x221/0x10f/0x10f/0x211, 5780 K (%f %f %d)", m.gain[0], m.gain[3], m.cotemp);
    T(fabs(m.ccm[0] - 0x160 / 256.0) < 1e-9 && fabs(m.ccm[1] + 0x4d / 256.0) < 1e-9 && fabs(m.ccm[6] - 0x2c / 256.0) < 1e-9 &&
      fabs(m.ccm[7] + 0xba / 256.0) < 1e-9, "dng: CCM \"0x 160 0x804d\" = sign + 8.8 magnitude");
    T(m.iso == 4786 && m.line == 337 && !memcmp(m.cfa, "\0\1\1\2", 4), "dng: ISO 4786, 337 lines, RGGB");
    T(grab_isp_meta_read("/nonexistent/isp", &m) < 0, "dng: missing ISP file -> -1");
    grab_isp_meta_read(proc, &m);

    /* colour: ColorMatrix1 * D65 white = AsShotNeutral (up to scale); camera->sRGB of a raw converter = the ISP CCM * WB */
    dng_info_t d;
    grab_dng_opts_t o = { DNG_COMP_NONE, -1, NULL };
    T(!strcmp(grab_dng_info(&d, 64, 64, &m, &o, 0), "isp") && d.has_color && d.illuminant == 21 && d.black == DNG_BLACK_DEFAULT &&
      d.white == 4095 && fabs(d.neutral[0] - 0x10f / (double)0x221) < 1e-6 && d.neutral[1] == 1 && fabs(d.neutral[2] - 0x10f / (double)0x211) < 1e-6 &&
      fabs(d.exposure_s - 337 * 0.5 / DNG_LINES500) < 1e-9 && d.iso == 4786 && !d.datetime[0], "dng: info from the ISP state");
    {
        static const double w[3] = { 0.95047, 1.0, 1.08883 };
        double v[3], mx = 0;
        for (int i = 0; i < 3; i++) { v[i] = d.color_matrix[i * 3] * w[0] + d.color_matrix[i * 3 + 1] * w[1] + d.color_matrix[i * 3 + 2] * w[2]; if (v[i] > mx) mx = v[i]; }
        T(fabs(mx - 1) < 1e-9 && fabs(v[0] / v[1] - d.neutral[0]) < 1e-6 && fabs(v[2] / v[1] - d.neutral[2]) < 1e-6,
          "dng: ColorMatrix1 maps D65 to the as-shot neutral, max 1 (%f %f %f)", v[0], v[1], v[2]);
    }
    grab_isp_meta_t bad = m;
    bad.gain[0] = 0;
    T(!strcmp(grab_dng_info(&d, 64, 64, &bad, &o, 0), "default") && d.has_color && d.iso == 4786, "dng: implausible WB gain -> default colour");
    T(!strcmp(grab_dng_info(&d, 64, 64, NULL, &o, 1700000000), "default") && d.has_color && d.iso == 0 && strlen(d.datetime) == 19 &&
      d.datetime[4] == ':', "dng: no ISP state -> default colour, no ISO, DateTime set (%s)", d.datetime);
    o.black = 200;
    grab_dng_info(&d, 64, 64, &m, &o, 0);
    T(d.black == 200, "dng: --black");

    /* lossless JPEG round trip of a 16 bit block, including +-32768 differences and edge repetition */
    {
        enum { IW = 70, IH = 38 };
        static uint16_t src[IW * IH], dec[64 * 40];
        unsigned seed = 1;
        for (int i = 0; i < IW * IH; i++) { seed = seed * 1103515245u + 12345u; src[i] = (uint16_t)(seed >> 8); }
        src[0] = 0; src[2] = 32768; src[4] = 65535; src[6] = 0;
        unsigned char *b = NULL;
        size_t bl = 0, bc = 0;
        uint32_t dw = 0, dh = 0;
        int r = dng_lj92_tile(src, IW, IH, IW, 32, 16, 64, 40, 16, &b, &bl, &bc);
        T(r == 0 && b && lj92_decode(b, bl, dec, &dw, &dh) == 0 && dw == 64 && dh == 40, "dng: lj92 tile decodes (%ux%u)", dw, dh);
        int ok = 1;
        for (uint32_t y = 0; ok && y < 40; y++)
            for (uint32_t x = 0; x < 64; x++) {
                uint32_t sx = 32 + x, sy = 16 + y;
                if (sx >= IW) sx = IW - 2 + (sx & 1);
                if (sy >= IH) sy = IH - 2 + (sy & 1);
                if (dec[y * 64 + x] != src[sy * IW + sx]) { ok = 0; break; }
            }
        T(ok, "dng: lj92 bit exact, padding repeats the last two columns / rows");
        bl = 0;
        r = dng_lj92_tile(src, IW, IH, IW, 0, 0, 64, 32, 16, &b, &bl, &bc);
        ok = r == 0 && lj92_decode(b, bl, dec, &dw, &dh) == 0;
        for (uint32_t y = 0; ok && y < 32; y++) for (uint32_t x = 0; x < 64; x++) if (dec[y * 64 + x] != src[y * IW + x]) ok = 0;
        T(ok, "dng: lj92 with 0 -> 32768 -> 65535 steps (SSSS 16) bit exact");
        memset(src, 0, sizeof src);
        bl = 0;
        r = dng_lj92_tile(src, IW, IH, IW, 0, 0, 16, 16, 16, &b, &bl, &bc);
        ok = r == 0 && lj92_decode(b, bl, dec, &dw, &dh) == 0;
        for (int i = 0; ok && i < 256; i++) if (dec[i]) ok = 0;
        T(ok, "dng: lj92 of a flat block (one Huffman symbol)");
        free(b);
    }

    /* whole files: 12 bit image 300x270 (partial edge tiles), both compressions */
    {
        enum { W = 300, H = 270 };
        uint16_t *img = malloc(W * H * 2), *back = malloc(W * H * 2);
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) img[y * W + x] = (uint16_t)((240 + x * 13 + y * 7 + ((x ^ y) & 1) * 900) & 0xfff);
        for (int c = 0; c < 2; c++) {
            o.black = -1;
            o.compression = c;
            grab_dng_info(&d, W, H, &m, &o, 1700000000);
            unsigned char *f = NULL;
            size_t fl = 0;
            int r = dng_build(&d, img, &f, &fl, err, sizeof err);
            T(r == 0 && f && fl > 8 && !memcmp(f, "II*\0", 4), "dng[%d]: built (%s)", c, r ? err : "");
            if (r) continue;
            uint32_t ifd = rd32(f + 4);
            unsigned t;
            uint32_t cnt;
            const unsigned char *v;
            T(tif_num(f, fl, ifd, 256, 0) == W && tif_num(f, fl, ifd, 257, 0) == H && tif_num(f, fl, ifd, 258, 0) == 16 &&
              tif_num(f, fl, ifd, 259, 0) == (c ? 7 : 1) && tif_num(f, fl, ifd, 262, 0) == 32803 && tif_num(f, fl, ifd, 277, 0) == 1,
              "dng[%d]: size, 16 bit, compression, CFA", c);
            T(tif_num(f, fl, ifd, 33421, 0) == 2 && tif_num(f, fl, ifd, 33421, 1) == 2 && (v = tif_tag(f, fl, ifd, 33422, &t, &cnt)) &&
              cnt == 4 && !memcmp(v, "\0\1\1\2", 4), "dng[%d]: CFA 2x2 RGGB", c);
            T((v = tif_tag(f, fl, ifd, 50706, &t, &cnt)) && !memcmp(v, "\1\4\0\0", 4) && tif_num(f, fl, ifd, 50714, 0) == 240 &&
              tif_num(f, fl, ifd, 50717, 0) == 4095 && tif_num(f, fl, ifd, 50778, 0) == 21, "dng[%d]: DNGVersion 1.4, black 240, white 4095, D65", c);
            T(fabs(tif_rat(f, fl, ifd, 50728, 0) - d.neutral[0]) < 1e-5 && fabs(tif_rat(f, fl, ifd, 50721, 1) - d.color_matrix[1]) < 1e-4 &&
              tif_rat(f, fl, ifd, 50721, 1) < 0, "dng[%d]: AsShotNeutral, ColorMatrix1 (signed)", c);
            T((v = tif_tag(f, fl, ifd, 50708, &t, &cnt)) && t == 2 && strstr((const char *)v, "aegrab") &&
              (v = tif_tag(f, fl, ifd, 305, &t, &cnt)) && strstr((const char *)v, GRAB_VERSION), "dng[%d]: UniqueCameraModel, Software", c);
            long ex = tif_num(f, fl, ifd, 34665, 0);
            T(ex > 0 && tif_num(f, fl, (uint32_t)ex, 34855, 0) == 4786 && fabs(tif_rat(f, fl, (uint32_t)ex, 33434, 0) - d.exposure_s) < 1e-6 &&
              (v = tif_tag(f, fl, (uint32_t)ex, 36867, &t, &cnt)) && cnt == 20, "dng[%d]: Exif IFD: ISO, ExposureTime, DateTimeOriginal", c);
            if (c) T(tif_num(f, fl, ifd, 322, 0) == DNG_TILE && tif_num(f, fl, ifd, 324, 3) > 0 && tif_num(f, fl, ifd, 324, 4) < 0,
                     "dng[1]: 256x256 tiles, 2x2 of them");
            memset(back, 0, W * H * 2);
            T(dng_decode(f, fl, back, W, H) == 0 && !memcmp(back, img, W * H * 2), "dng[%d]: pixels bit exact", c);
            if (c) T(fl < (size_t)W * H * 2, "dng[1]: smaller than uncompressed (%lu)", (unsigned long)fl);
            free(f);
        }
        d.width = 301;
        unsigned char *f = NULL;
        size_t fl;
        T(dng_build(&d, img, &f, &fl, err, sizeof err) == GRAB_E_FORMAT && !f, "dng: odd width refused");
        free(img);
        free(back);
    }

    /* grab_dng_encode on a frame of the mock grab */
    {
        char st[] = "/tmp/aegrab_ut_dng.state";
        grab_opts_t go = { GRAB_RAW, 1, 2000, 0, 3, st, GRAB_VI_RAW_CHN };
        grab_img_t img;
        unlink(st);
        mk_reset();
        int r = grab_raw(&mk_ops, &go, &img, err, sizeof err);
        unsigned char *f = NULL;
        size_t fl = 0;
        grab_dng_opts_t eo = { DNG_COMP_LJ92, 250, "" };
        int r2 = r ? -1 : grab_dng_encode(&img, &eo, &f, &fl, meta, sizeof meta, err, sizeof err);
        uint16_t back[MW * MH];
        T(r2 == 0 && dng_decode(f, fl, back, MW, MH) == 0 && !memcmp(back, img.data, sizeof back) && strstr(meta, "lj92") &&
          strstr(meta, "black=250") && strstr(meta, "colour=default"), "dng: grab_raw + grab_dng_encode (%s)", meta);
        free(f);
        grab_img_free(&img);

        /* GET /api/dng */
        grab_srv_t s;
        srv_resp_t rp;
        grab_srv_init(&s, &mk_ops, &go, NULL);
        s.dng.isp_path = proc;
        mk_reset();
        srv_get(&s, "GET", "/api/dng", NULL, &rp);
        T(rp.status == 200 && strstr(rp.head, "Content-Type: image/x-adobe-dng") && strstr(rp.head, "X-Frame-Type: dng") &&
          strstr(rp.head, "X-Frame-Format: dng\r\n") && strstr(rp.head, "filename=\"aegrab-") && strstr(rp.head, ".dng\"") &&
          strstr(rp.head, "X-Dng-Meta: uncompressed black=240 colour=isp") && rp.body && rp.blen > MW * MH * 2 &&
          dng_decode((unsigned char *)rp.body, rp.blen, back, MW, MH) == 0 && mk_vi_clean() && M.gets == M.rels,
          "serve: GET /api/dng -> uncompressed DNG with the ISP colour (status %d)", rp.status);
        int ok = 1;
        for (int i = 0; ok && i < MW * MH; i++) if (back[i] != ((i * 7) & 0xfff)) ok = 0;
        T(ok, "serve: /api/dng pixels = the raw frame");
        free(rp.body);
        mk_reset();
        srv_do(&s, "POST /api/dng HTTP/1.1\r\nContent-Length: 19\r\n\r\ncompress=1&black=64", 0, &rp);
        T(rp.status == 200 && strstr(rp.head, "X-Frame-Format: dng-lj92") && strstr(rp.head, "black=64") && rp.body &&
          tif_num((unsigned char *)rp.body, rp.blen, rd32((unsigned char *)rp.body + 4), 259, 0) == 7 &&
          tif_num((unsigned char *)rp.body, rp.blen, rd32((unsigned char *)rp.body + 4), 50714, 0) == 64 &&
          dng_decode((unsigned char *)rp.body, rp.blen, back, MW, MH) == 0, "serve: POST /api/dng compress=1&black=64 (status %d)", rp.status);
        free(rp.body);
        static const char *const badq[] = { "/api/dng?compress=2", "/api/dng?black=4095", "/api/dng?vpss=0:3", "/api/raw?compress=1" };
        for (unsigned i = 0; i < ARRAY_SIZE(badq); i++) {
            mk_reset();
            srv_get(&s, "GET", badq[i], NULL, &rp);
            T(rp.status == 400 && rp.body && strstr(rp.body, "bad_param") && M.gets == 0 && M.set_attr_calls == 0, "serve: %s -> 400", badq[i]);
            free(rp.body);
        }
        mk_reset();
        M.empty = 1;
        srv_get(&s, "GET", "/api/dng?timeout_ms=300", NULL, &rp);
        T(rp.status == 504 && mk_vi_clean(), "serve: /api/dng timeout -> 504, restored");
        free(rp.body);
        mk_reset();
        srv_get(&s, "GET", "/api/status", NULL, &rp);
        T(rp.status == 200 && rp.body && strstr(rp.body, "\"type\":\"dng\"") && strstr(rp.body, "\"dng_black\":240"), "serve: status names the dng request");
        free(rp.body);
        srv_get(&s, "GET", "/", NULL, &rp);
        T(rp.status == 200 && rp.body && strstr(rp.body, "/api/dng"), "serve: GET / lists /api/dng");
        free(rp.body);
        unlink(st);
    }
}

int main(int argc, char **argv)
{
    log_init(NULL, 0, 0);
    test_proc(argc > 1 ? argv[1] : "tests/proc_umap_isp.txt");
    test_af();
    test_route();
    test_validate();
    test_target();
    test_config();
    test_snapshot();
    test_history();
    test_v12_exposure();
    test_v12_isp();
    test_v12_guard();
    test_v12_state();
    test_v13_hcg();
    test_v15_ircut();
    test_grab();
    test_grab_srv();
    test_dng(argc > 1 ? argv[1] : "tests/proc_umap_isp.txt");
    test_jpeg();
    test_jpeg_oom();
    test_v16_nr3d();
    printf("unittest: %d checks, %d failed\n", g_n, g_f);
    return g_f ? 1 : 0;
}
