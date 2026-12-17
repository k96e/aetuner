/* aetuner.c - IMX385 / Hi3519V101 exposure override daemon (handoff "plan A").
 *
 *  1. parse args/config            5. build target, Get -> modify controlled fields -> Set
 *  2. wait until the ISP runs       6. poll every watch_interval_ms, re-apply if robcat reverted
 *  3. settle_delay_s                7. SIGTERM/SIGINT: write snapshot back (restore_on_exit)
 *  4. snapshot robcat's settings       - never calls any Init/Exit/Register MPI
 */
#include "ae_abi.h"
#include "backend.h"
#include "config.h"
#include "ae_logic.h"
#include "isp_proc.h"
#include "http.h"
#include "util.h"
#include "webui.h"
#include "sns.h"
#include "ircut.h"
#include "vpss.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <signal.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define EXIT_RUNTIME 1
#define EXIT_BACKEND 2
#define EXIT_CONFIG  3
#define EXIT_ABI     4
#define EXIT_LOCKED  5

/* fields restored by "--once --restore" when no run-time history exists:
 * everything except the ones robcat itself changes continuously */
/* fields robcat changes at run time (ISO thread, face tracking): restored once, never held */
#define AE_DYN_FIELDS  (TF_COMP | TF_EVBIAS | TF_STRATEGY | TF_HIST_SLOPE | TF_MAX_HIST_OFS)
#define RESTORE_STATIC (TF_ALL & ~AE_DYN_FIELDS)
/* ISP fields robcat's ISO thread rewrites (YuvSharpen every 40 ms in day mode): restored once, never held */
#define ISP_DYN_FIELDS (IF_BIT(IF_YS_EN) | IF_BIT(IF_YS_OP) | IF_BIT(IF_YS_TEXTURE) | IF_BIT(IF_YS_EDGE))

/* per ISP module (NR, DP, YUV sharpen, Bayer sharpen) */
typedef struct {
    int  avail;                    /* -1 not tried, 0 unavailable (no MPI / layout mismatch / failures), 1 ok */
    int  fails;                    /* consecutive Set / read-back failures */
    long sets, overwrites;
    char err[240];
    void *live;                    /* last struct read (isp_mod_size bytes) */
    int  have_live;
} ispm_t;

typedef struct {
    ae_cfg_t cfg;
    ae_cfg_t boot_cfg;             /* configuration at start: what the RESTART_KEYS really run with */
    char cfg_path[256];
    const struct ae_backend *be;
    ae_snapshot_t orig;            /* restore baseline (robcat's values; updated with robcat's later writes) */
    ae_snapshot_t file_snap;       /* factory snapshot from orig_file (if any) */
    ae_snapshot_t state_bl;        /* baseline from the tmpfs state file (same boot, if any) */
    ae_history_t hist;             /* every value aetuner wrote during this boot (tmpfs state) */
    ae_target_t target;
    int  target_ok;
    char target_err[256];
    unsigned touched_mask;
    int  touched_route;
    int  applied_once;
    int  enforcing;
    int  abi_tripped;
    int  last_pass_changed;        /* enforce() wrote something in its last pass */
    long overwrite_count, set_count, set_fail, consecutive_fail, get_fail, hold_rewrites;
    long last_overwrite_ts;
    char last_overwrite[400];
    long long start_ms;
    long long fast_until;          /* fast polling after our own Set (robcat stale-Set race) */
    int  guard_active;             /* daemon: keep the restore target in place until stable */
    long long guard_start, guard_stable_since;
    ae_target_t guard_target;
    long long eff_check_at;        /* effectiveness check of the shutter limit */
    HI_U32 eff_actual;
    int  eff_state;                /* 0 unknown, 1 ok, 2 short */
    char eff_msg[200];
    int  dry_run, once, restore, no_wait, verbose;
    HI_U32 fps_x100;
    HI_U32 fixfps_x100;            /* frame rate measured while in fixfps mode */
    HI_U32 l500;                   /* Lines500ms measured while in fixfps mode (0 = unknown) */
    ISP_EXPOSURE_ATTR_S last_exp;  /* from the latest poll */
    int  have_last;
    char lock_path[128];
    /* 1.2.0 */
    ispm_t ispm[ISPM_N];
    unsigned touched_isp;          /* ISP fields aetuner changed (restore set) */
    long long isp_next;            /* next ISP-module poll */
    int  isp_force;                /* poll the ISP modules in the next enforce() regardless of isp_next */
    long long man_check_at;        /* manual exposure check */
    int  man_state;                /* 0 unknown, 1 ok, 2 differs */
    char man_msg[240];
    HI_U32 man_exp, man_ag;        /* Query result of the last check */
    /* 1.3.0: sensor HCG (IMX385 0x3009 bit 4) */
    const sns_io_t *sio;
    int  hcg_avail;                /* -1 not read yet, 0 disabled (I2C errors / unexpected value), 1 ok */
    int  hcg_reg;                  /* last value read from 0x3009, -1 = none */
    unsigned hcg_bl;               /* driver value with bit 4 cleared (what "off" writes) */
    int  hcg_state;                /* -1 unknown, 0/1 = state aetuner wrote and read back (or found) */
    int  hcg_fails;                /* consecutive failures; 3 disable the switch */
    long hcg_sets, hcg_overwrites, hcg_reads;
    long hcg_read_ts;
    long long hcg_next;            /* next re-read (hcg_check_s > 0) */
    int  hcg_bus, hcg_addr;        /* fixed at start (restart_required keys) */
    char hcg_err[200];
    /* 1.5.0: IR-CUT filter (GPIO7_7) */
    const ircut_io_t *iio;
    int  ircut_avail;              /* -1 not accessed yet, 0 disabled (no /dev/mem, pin not an output), 1 ok */
    int  ircut_night;              /* -1 unknown, 0 day, 1 night: last read, or aetuner's last write */
    int  ircut_data, ircut_dir;    /* GPIO7 DATA / DIR of the last read, -1 = none */
    long ircut_sets, ircut_reads, ircut_read_ts;
    char ircut_err[200];
    /* 1.6.0: VPSS 3DNR (group 0 bNrEn) */
    const vpss_io_t *vio;
    int  nr3d_avail;               /* -1 not read yet, 0 disabled (no /dev/vpss, unexpected layout, failures), 1 ok */
    int  nr3d_on;                  /* bNrEn of the last read, -1 = none */
    int  nr3d_state;               /* -1 unknown, 0/1 = what aetuner wrote and read back (or found) */
    int  nr3d_rd_fails, nr3d_wr_fails;   /* consecutive failures; 3 disable the switch */
    unsigned nr3d_attr[VPSS_ATTR_WORDS]; /* VPSS_GRP_ATTR_S of the last read */
    int  nr3d_have_attr;
    long nr3d_sets, nr3d_overwrites, nr3d_reads, nr3d_read_ts;
    long long nr3d_next;           /* next re-read (nr3d_check_s > 0) */
    char nr3d_err[240];
} app_t;

/* keys read only at start: a change through the API is saved but takes effect after a restart */
static const char *const RESTART_KEYS[] = { "http_port", "http_bind", "log_file", "orig_file", "ctl_socket", "state_file",
                                            "hcg_i2c_bus", "hcg_i2c_addr", NULL };

static int is_restart_key(const char *k)
{
    for (int j = 0; RESTART_KEYS[j]; j++) if (!strcmp(k, RESTART_KEYS[j])) return 1;
    return 0;
}

static volatile sig_atomic_t g_quit, g_reload, g_fpe;
static void on_sig(int s) { if (s == SIGHUP) g_reload = 1; else g_quit = 1; }
/* lib_hiae's own __aeabi_idiv0 does raise(SIGFPE) on a 64-bit division by zero
 * (QueryExposureInfo averages a histogram).  Count it and let the call return. */
static void on_fpe(int s) { (void)s; g_fpe++; }

/* ------------------------------------------------------------------ */
static int take_lock(app_t *a)
{
    int fd = open(a->lock_path, O_RDWR | O_CREAT, 0644);
    if (fd < 0) { LOGW("cannot open lock %s (%s) - continuing without", a->lock_path, strerror(errno)); return 0; }
    struct flock fl;
    memset(&fl, 0, sizeof fl);
    fl.l_type = F_WRLCK;
    fl.l_whence = SEEK_SET;
    if (fcntl(fd, F_SETLK, &fl) != 0) {
        char pid[32] = "?";
        ssize_t r = read(fd, pid, sizeof pid - 1);
        if (r > 0) { pid[r] = 0; char *nl = strchr(pid, '\n'); if (nl) *nl = 0; }
        LOGE("another aetuner is running (pid %s, lock %s)", pid, a->lock_path);
        close(fd);
        return -1;
    }
    char pid[32];
    int n = snprintf(pid, sizeof pid, "%d\n", (int)getpid());
    if (ftruncate(fd, 0) == 0 && write(fd, pid, (size_t)n) < 0) { /* informational only */ }
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    return 0;     /* fd intentionally kept open for the lifetime of the process */
}

static int sleep_interruptible(long ms)
{
    long long end = now_ms() + ms;
    while (!g_quit) {
        long long left = end - now_ms();
        if (left <= 0) return 0;
        struct timeval tv = { (long)(left / 1000), (long)(left % 1000) * 1000 };
        select(0, NULL, NULL, NULL, &tv);
    }
    return -1;
}

/* ISP ready = IntCnt increasing AND a Get succeeds (handoff 5.1 step 2) */
static int wait_isp_ready(app_t *a)
{
    if (a->no_wait || !strcmp(a->be->name, "mock")) return 0;
    long long deadline = now_ms() + a->cfg.isp_ready_timeout_s * 1000;
    long last = -1;
    int warned = 0;
    while (!g_quit) {
        isp_proc_t p;
        if (isp_proc_read(NULL, &p) == 0) {
            if (last >= 0 && p.int_cnt > last) {
                ISP_EXPOSURE_ATTR_S e;
                int r = a->be->get_exp(&e);
                if (r == 0) { LOGI("ISP ready (IntCnt %ld -> %ld)", last, p.int_cnt); return 0; }
                if (!warned++) LOGW("ISP interrupts running but Get failed (0x%x) - waiting", (unsigned)r);
            }
            last = p.int_cnt;
        } else if (!warned++) LOGW("/proc/umap/isp not readable yet - waiting");
        if (now_ms() > deadline) { LOGE("ISP not ready after %ld s - giving up", a->cfg.isp_ready_timeout_s); return -1; }
        if (sleep_interruptible(1000)) return -1;
    }
    return -1;
}

static int read_live(app_t *a, ae_snapshot_t *s)
{
    char err[256];
    memset(s, 0, sizeof *s);
    int r;
    if ((r = a->be->get_exp(&s->exp))) { LOGE("GetExposureAttr failed: 0x%x", (unsigned)r); return EXIT_BACKEND; }
    if ((r = a->be->get_route_ex(&s->rex))) { LOGE("GetAERouteAttrEx failed: 0x%x", (unsigned)r); return EXIT_BACKEND; }
    if ((r = a->be->get_route(&s->route))) { LOGW("GetAERouteAttr failed: 0x%x (ignored)", (unsigned)r); memset(&s->route, 0, sizeof s->route); }
    if (ae_sanity_exp(&s->exp, err, sizeof err)) { LOGE("ABI tripwire: %s", err); return EXIT_ABI; }
    if (ae_sanity_route_ex(&s->rex, err, sizeof err)) { LOGE("ABI tripwire: %s", err); return EXIT_ABI; }
    s->taken_at = wall_s();
    s->valid = 1;
    strcpy(s->source, "live");
    return 0;
}

/* Nominal (fixed) frame rate x100 and Lines500ms for the antiflicker computation.
 * Only sampled while the AE runs in fixed-frame-rate mode: in slow shutter the
 * measured fps drops and must not be mistaken for the frame time of a fixfps target. */
static HI_U32 current_fps(app_t *a)
{
    static ISP_EXP_INFO_S q;
    ISP_EXPOSURE_ATTR_S e;
    if (a->be->get_exp(&e) == 0 && e.stAuto.enAEMode == AE_MODE_FIX_FRAME_RATE && a->be->query(&q) == 0) {
        if (q.u32Fps >= 100 && q.u32Fps <= 24000) a->fixfps_x100 = q.u32Fps;
        if (q.u32LinesPer500ms >= 1000 && q.u32LinesPer500ms <= 400000) a->l500 = q.u32LinesPer500ms;
    }
    if (!a->fixfps_x100) a->fixfps_x100 = 2500;
    return a->fixfps_x100;
}

static void save_state(app_t *a)
{
    if (a->dry_run || !a->cfg.state_file[0]) return;
    if (ae_state_save(a->cfg.state_file, &a->orig, &a->hist)) LOGW("cannot write state %s (%s)", a->cfg.state_file, strerror(errno));
}

static int rebuild_target(app_t *a)
{
    char err[256];
    a->fps_x100 = current_fps(a);
    ae_target_t t;
    a->isp_force = 1;
    a->man_state = 0;
    a->man_check_at = now_ms() + 3000;
    if (!a->cfg.enable) {
        ae_target_restore(&a->orig, a->touched_mask, a->touched_route, a->touched_isp, &t);
        a->target = t;
        a->target_ok = 1;
        a->target_err[0] = 0;
        a->applied_once = 0;
        a->eff_state = 0;
        return 0;
    }
    if (ae_build_target_ex(&a->cfg, &a->orig, a->fps_x100, a->l500, a->touched_mask, &t, err, sizeof err)) {
        a->target_ok = 0;
        strlcpy_s(a->target_err, err, sizeof a->target_err);
        LOGE("target rejected: %s", err);
        return -1;
    }
    a->target = t;
    a->target_ok = 1;
    a->target_err[0] = 0;
    a->applied_once = 0;           /* the next difference is our own change, not robcat's */
    a->eff_state = 0;
    a->eff_check_at = now_ms() + 4000;
    char rs[600];
    ae_route_to_str(&t.route, rs, sizeof rs);
    LOGI("target: exp %u..%u us (AE limit %u us), again<=%u dgain<=%u ispdgain<=%u sysgain<=%u ae_mode=%u af=%u/%u route=%s%s%s",
         t.exp_min, t.exp_max, t.exp_eff, t.ag_max, t.dg_max, t.idg_max, t.sg_max, t.ae_mode, t.af_en, t.af_freq,
         t.route_ctl ? rs : (t.mask & TF_REX_VALID ? "sdk" : "keep"), t.note[0] ? " | " : "", t.note);
    if (t.mask & TF_MANUAL_ALL)
        LOGI("target manual exposure: enOpType=%s exp=%s%u us again=%s%u dgain=%s%u ispdgain=%s%u",
             t.op_type == OP_TYPE_MANUAL ? "manual" : "auto",
             t.me_exp_op == OP_TYPE_MANUAL ? "" : "auto/", t.me_exp, t.me_ag_op == OP_TYPE_MANUAL ? "" : "auto/", t.me_ag,
             t.me_dg_op == OP_TYPE_MANUAL ? "" : "auto/", t.me_dg, t.me_idg_op == OP_TYPE_MANUAL ? "" : "auto/", t.me_idg);
    if (t.isp.mask) {
        sbuf_t b; sb_init(&b); isp_target_to_json(&t.isp, &b);
        LOGI("target ISP modules: %s", b.p ? b.p : "");
        sb_free(&b);
    }
    return 0;
}

/* Record what robcat changed so that a later restore returns robcat's latest values.
 * Only values that aetuner has NEVER written during this boot are learnt: a stale
 * robcat Set re-writes our own earlier values, which must not become "robcat's". */
static void learn_from_robcat(app_t *a, const ISP_EXPOSURE_ATTR_S *cur)
{
    char what[300] = "";
    size_t n = 0;
    for (unsigned b = 1; b & TF_ALL; b <<= 1) {
        if (!(a->target.mask & b)) continue;
        HI_U32 v = ae_field_get(cur, b), o = ae_field_get(&a->orig.exp, b);
        if (v == o || ae_hist_has(&a->hist, b, v)) continue;
        ISP_EXPOSURE_ATTR_S t = a->orig.exp;
        ae_field_set(&t, b, v);
        a->orig.exp = t;
        if (n + 40 < sizeof what) n += (size_t)snprintf(what + n, sizeof what - n, " %s %u->%u", ae_field_name(b), o, v);
    }
    if (n) { LOGI("restore baseline updated with robcat's new values:%s", what); save_state(a); }
}

static void learn_route_from_robcat(app_t *a, const ISP_AE_ROUTE_EX_S *cur)
{
    if (!ae_route_diff(cur, &a->orig.rex) || ae_hist_has_route(&a->hist, cur)) return;
    a->orig.rex = *cur;
    LOGI("restore baseline updated with robcat's new route");
    save_state(a);
}

/* history first, then Set: a crash between the two can only leave an extra history entry */
static void record_write(app_t *a)
{
    if (!a->cfg.enable || a->dry_run) return;    /* restore passes write robcat's values, not ours */
    ae_hist_add(&a->hist, &a->target, &a->orig);
    save_state(a);
}

/* ---------------- sensor HCG (IMX385 0x3009 bit 4) ----------------
 * A manual switch.  Nothing in robcat / libsns_imx385 writes 0x3009 after the sensor init,
 * so there is no enforcement loop: every write is read back once, hcg_check_s > 0 adds a
 * slow re-read (a sensor re-init would show there and is re-written).  The I2C path is
 * independent of the AE: 3 failures in a row or a value other than 0x02 / 0x12 switch only
 * this feature off.  The state file records "aetuner switched HCG on" so that a restart in
 * the same boot (kill -9) can still switch it back. */
static void hcg_disable(app_t *a, const char *msg)
{
    a->hcg_avail = 0;
    a->hcg_state = -1;
    strlcpy_s(a->hcg_err, msg, sizeof a->hcg_err);
    LOGE("HCG switch disabled: %s", msg);
}

static int hcg_fail(app_t *a, const char *msg)
{
    strlcpy_s(a->hcg_err, msg, sizeof a->hcg_err);
    if (++a->hcg_fails >= 3) hcg_disable(a, msg);
    else LOGE("HCG: %s", msg);
    return -1;
}

static int hcg_io_fail(app_t *a, const char *op, int r)
{
    char m[200];
    snprintf(m, sizeof m, "I2C %s of 0x%04x failed (%s %s, bus %d addr 0x%02x): %s", op, SNS_HCG_REG,
             a->sio->name, op, a->hcg_bus, a->hcg_addr, strerror(r < 0 ? -r : r));
    return hcg_fail(a, m);
}

/* single-byte read of 0x3009; the first good read fixes the baseline.  0 ok */
static int hcg_read(app_t *a, unsigned *v)
{
    if (a->hcg_avail == 0) return -1;
    int r = a->sio->read(SNS_HCG_REG, v);
    if (r) return hcg_io_fail(a, "read", r);
    a->hcg_reads++;
    a->hcg_read_ts = wall_s();
    a->hcg_reg = (int)*v;
    if (!sns_hcg_value_ok(*v)) {
        char m[200];
        snprintf(m, sizeof m, "0x3009 reads 0x%02x, expected 0x02 or 0x12 (other sensor mode, or wrong bus / address) - not touched", *v);
        hcg_disable(a, m);
        return -1;
    }
    if (a->hcg_avail < 0) {
        a->hcg_bl = *v & ~SNS_HCG_BIT;
        a->hcg_avail = 1;
        LOGI("HCG: sensor 0x3009 = 0x%02x (%s), %s bus %d addr 0x%02x%s", *v, *v & SNS_HCG_BIT ? "HCG" : "LCG", a->sio->name,
             a->hcg_bus, a->hcg_addr, *v & SNS_HCG_BIT && a->hist.hcg_on ? " - still on from an earlier aetuner run" :
             *v & SNS_HCG_BIT ? " - already on (not by aetuner)" : "");
    }
    return 0;
}

/* switch to on/off and read back.  0 ok (also when the register already had that value) */
static int hcg_set(app_t *a, int on, const char *why)
{
    unsigned v;
    if (hcg_read(a, &v)) return -1;
    unsigned want = sns_hcg_value(a->hcg_bl, on);
    if (v == want) {
        a->hcg_state = on;
        a->hcg_fails = 0;
        a->hcg_err[0] = 0;
        if (on != a->hist.hcg_on && !a->dry_run) { a->hist.hcg_on = on; save_state(a); }   /* hcg=1 found it on: ours now */
        return 0;
    }
    if (a->hcg_state == on) {
        a->hcg_overwrites++;
        LOGW("HCG: 0x3009 changed to 0x%02x behind aetuner's back (sensor re-init?) - %s: writing 0x%02x again", v, why, want);
    }
    if (a->dry_run) {
        printf("DRY-RUN sensor 0x3009: 0x%02x -> 0x%02x (%s)\n", v, want, on ? "HCG" : "LCG");
        return 0;
    }
    if (on && !a->hist.hcg_on) { a->hist.hcg_on = 1; save_state(a); }    /* state first, then write */
    int r = a->sio->write(SNS_HCG_REG, want);
    if (r) return hcg_io_fail(a, "write", r);
    a->hcg_sets++;
    unsigned chk;
    if (hcg_read(a, &chk)) return -1;
    if (chk != want) {
        char m[200];
        snprintf(m, sizeof m, "0x3009 reads 0x%02x after writing 0x%02x", chk, want);
        a->hcg_state = -1;
        return hcg_fail(a, m);
    }
    a->hcg_state = on;
    a->hcg_fails = 0;
    a->hcg_err[0] = 0;
    LOGI("HCG %s (%s): 0x3009 0x%02x -> 0x%02x, read back ok", on ? "on" : "off", why, v, want);
    if (!on && a->hist.hcg_on) { a->hist.hcg_on = 0; save_state(a); }
    return 0;
}

/* what the register should be: 1 / 0, or -1 = leave it alone.  hcg=keep and enable=0 mean
 * "the driver's value", so an HCG that aetuner switched on is switched back. */
static int hcg_wanted(const app_t *a)
{
    if (a->cfg.enable && a->cfg.hcg != CFG_KEEP) return a->cfg.hcg ? 1 : 0;
    return a->hist.hcg_on || a->hcg_state == 1 ? 0 : -1;
}

static int hcg_sync(app_t *a, const char *why)
{
    int w = hcg_wanted(a);
    a->hcg_next = now_ms() + a->cfg.hcg_check_s * 1000;
    if (w < 0) return 0;
    if (a->hcg_avail == 0) return -1;
    return hcg_set(a, w, why);
}

static void hcg_to_json(const app_t *a, sbuf_t *b)
{
    char mode[16];
    cfg_get_text(&a->cfg, "hcg", mode, sizeof mode);
    sb_printf(b, "{\"mode\":\"%s\",\"wanted\":%d,\"avail\":%d,\"reg\":%d,\"reg_hex\":\"", mode, hcg_wanted(a), a->hcg_avail, a->hcg_reg);
    if (a->hcg_reg >= 0) sb_printf(b, "0x%02x", (unsigned)a->hcg_reg);
    sb_printf(b, "\",\"on\":%d,\"state\":%d,\"set_by_aetuner\":%d,\"sets\":%ld,\"overwrites\":%ld,\"reads\":%ld,\"read_ts\":%ld,"
                 "\"check_s\":%ld,\"io\":\"%s\",\"bus\":%d,\"addr\":%d,\"error\":\"",
              a->hcg_reg < 0 ? -1 : (a->hcg_reg & (int)SNS_HCG_BIT) != 0, a->hcg_state, a->hist.hcg_on, a->hcg_sets,
              a->hcg_overwrites, a->hcg_reads, a->hcg_read_ts, a->cfg.hcg_check_s, a->sio ? a->sio->name : "", a->hcg_bus, a->hcg_addr);
    for (const char *p = a->hcg_err; *p; p++) if (*p != '"' && *p != '\\' && (unsigned char)*p >= 0x20) sb_put(b, p, 1);
    sb_puts(b, "\"}");
}

/* ---------------- IR-CUT filter (GPIO7_7, IRCUT.md) ----------------
 * A manual switch.  robcat drives the pin once at boot (day) and never again, so a switch is
 * one masked write with no read-back and no re-read loop; the pin is read only when its state
 * is asked for (GET /api/status, /api/effective, /api/ircut).  The first access reads it once:
 * GPIO7 DIR bit 7 must be 1 (output), otherwise this is not the board of IRCUT.md and the
 * switch is disabled.  The state file records "aetuner switched to night" so that a restart
 * in the same boot (kill -9) can still switch back to day. */
static void ircut_disable(app_t *a, const char *msg)
{
    a->ircut_avail = 0;
    a->ircut_night = -1;
    strlcpy_s(a->ircut_err, msg, sizeof a->ircut_err);
    LOGE("IR-CUT switch disabled: %s", msg);
}

/* read GPIO7 DATA / DIR.  0 ok */
static int ircut_read(app_t *a)
{
    if (a->ircut_avail == 0) return -1;
    unsigned d, dir;
    int r = a->iio->read(&d, &dir);
    if (r) {
        char m[200];
        snprintf(m, sizeof m, "cannot map GPIO7 (0x%08x) through /dev/mem (%s): %s", IRCUT_GPIO_BASE, a->iio->name,
                 strerror(r < 0 ? -r : r));
        ircut_disable(a, m);
        return -1;
    }
    a->ircut_reads++;
    a->ircut_read_ts = wall_s();
    a->ircut_data = (int)d;
    a->ircut_dir = (int)dir;
    if (!(dir & IRCUT_BIT)) {
        char m[200];
        snprintf(m, sizeof m, "GPIO7_7 is not an output (GPIO7 DIR 0x%02x) - not the IR-CUT pin of this board, not touched", dir);
        ircut_disable(a, m);
        return -1;
    }
    a->ircut_night = !(d & IRCUT_BIT);
    if (a->ircut_avail < 0) {
        a->ircut_avail = 1;
        LOGI("IR-CUT: GPIO7_7 = %d (%s), %s%s", !a->ircut_night, a->ircut_night ? "night, filter out" : "day, filter in", a->iio->name,
             a->ircut_night && a->hist.ircut_night ? " - still night from an earlier aetuner run" :
             a->ircut_night ? " - already night (not by aetuner)" : "");
    }
    return 0;
}

/* switch to night / day: one masked write, no read-back.  0 ok (also when already there) */
static int ircut_set(app_t *a, int night, const char *why)
{
    if (a->ircut_avail < 0 && ircut_read(a)) return -1;      /* first access: direction check */
    if (a->ircut_avail == 0) return -1;
    if (a->ircut_night == night) {
        a->ircut_err[0] = 0;
        if (night != a->hist.ircut_night && !a->dry_run) { a->hist.ircut_night = night; save_state(a); }   /* night found: ours now */
        return 0;
    }
    if (a->dry_run) {
        printf("DRY-RUN IR-CUT GPIO7_7: %d -> %d (%s)\n", !a->ircut_night, !night, night ? "night" : "day");
        return 0;
    }
    if (night && !a->hist.ircut_night) { a->hist.ircut_night = 1; save_state(a); }    /* state first, then write */
    int r = a->iio->write(night);
    if (r) {
        snprintf(a->ircut_err, sizeof a->ircut_err, "write of GPIO7_7 failed (%s): %s", a->iio->name, strerror(r < 0 ? -r : r));
        LOGE("IR-CUT: %s", a->ircut_err);
        return -1;
    }
    a->ircut_sets++;
    a->ircut_night = night;
    a->ircut_err[0] = 0;
    LOGI("IR-CUT %s (%s): GPIO7_7 = %d", night ? "night, filter out" : "day, filter in", why, !night);
    if (!night && a->hist.ircut_night) { a->hist.ircut_night = 0; save_state(a); }
    return 0;
}

/* 1 night / 0 day, or -1 = leave it alone.  ircut=keep and enable=0 mean "robcat's value"
 * (day), so a night that aetuner switched to is switched back. */
static int ircut_wanted(const app_t *a)
{
    if (a->cfg.enable && a->cfg.ircut != CFG_KEEP) return a->cfg.ircut ? 1 : 0;
    return a->hist.ircut_night ? 0 : -1;
}

static int ircut_sync(app_t *a, const char *why)
{
    int w = ircut_wanted(a);
    if (w < 0) return 0;
    if (a->ircut_avail == 0) return -1;
    return ircut_set(a, w, why);
}

static void ircut_to_json(const app_t *a, sbuf_t *b)
{
    char mode[16];
    cfg_get_text(&a->cfg, "ircut", mode, sizeof mode);
    sb_printf(b, "{\"mode\":\"%s\",\"wanted\":%d,\"avail\":%d,\"night\":%d,\"data_hex\":\"", mode, ircut_wanted(a), a->ircut_avail, a->ircut_night);
    if (a->ircut_data >= 0) sb_printf(b, "0x%02x", (unsigned)a->ircut_data);
    sb_puts(b, "\",\"dir_hex\":\"");
    if (a->ircut_dir >= 0) sb_printf(b, "0x%02x", (unsigned)a->ircut_dir);
    sb_printf(b, "\",\"set_by_aetuner\":%d,\"sets\":%ld,\"reads\":%ld,\"read_ts\":%ld,\"io\":\"%s\",\"error\":\"",
              a->hist.ircut_night, a->ircut_sets, a->ircut_reads, a->ircut_read_ts, a->iio ? a->iio->name : "");
    for (const char *p = a->ircut_err; *p; p++) if (*p != '"' && *p != '\\' && (unsigned char)*p >= 0x20) sb_put(b, p, 1);
    sb_puts(b, "\"}");
}

/* ---------------- VPSS 3DNR (group 0 bNrEn, VPSS_3DNR.md) ----------------
 * A manual switch.  robcat creates VPSS group 0 with bNrEn = 1 and afterwards only writes the
 * 3DNR strength (SetGrpNRSParam, per ISO class), which leaves bNrEn alone.  A switch is
 * GetGrpAttr -> change bNrEn only -> SetGrpAttr -> GetGrpAttr, and the other 23 words must come
 * back as written.  Every read checks that the structure looks like the video group of
 * VPSS_3DNR.md (vpss_attr_plausible); if it does not, the switch is disabled before anything is
 * written.  While the switch is in use, nr3d_check_s re-reads bNrEn and writes it again if it
 * changed (a group re-created by robcat comes back with NR on).  Failures only disable this
 * switch, never the AE.  The state file records "aetuner switched 3DNR off" so that a restart in
 * the same boot (kill -9) can still switch it back on. */
static void nr3d_disable(app_t *a, const char *msg)
{
    a->nr3d_avail = 0;
    a->nr3d_state = -1;
    strlcpy_s(a->nr3d_err, msg, sizeof a->nr3d_err);
    LOGE("3DNR switch disabled: %s", msg);
}

static int nr3d_fail(app_t *a, int *count, const char *msg)
{
    strlcpy_s(a->nr3d_err, msg, sizeof a->nr3d_err);
    if (a->nr3d_avail < 0 || ++*count >= 3) nr3d_disable(a, msg);
    else LOGE("3DNR: %s", msg);
    return -1;
}

/* fresh GetGrpAttr of the group.  0 ok */
static int nr3d_read(app_t *a)
{
    if (a->nr3d_avail == 0) return -1;
    unsigned w[VPSS_ATTR_WORDS];
    int r = a->vio->get(VPSS_NR_GRP, w);
    if (r) {
        char e[120], m[240];
        vpss_err_text(r, e, sizeof e);
        snprintf(m, sizeof m, "GetGrpAttr of VPSS group %d (%s, %s) failed: %s", VPSS_NR_GRP, VPSS_DEV, a->vio->name, e);
        return nr3d_fail(a, &a->nr3d_rd_fails, m);
    }
    char why[240];
    if (!vpss_attr_plausible(w, why, sizeof why)) { nr3d_disable(a, why); return -1; }
    a->nr3d_rd_fails = 0;
    a->nr3d_reads++;
    a->nr3d_read_ts = wall_s();
    memcpy(a->nr3d_attr, w, sizeof w);
    a->nr3d_have_attr = 1;
    a->nr3d_on = (int)w[VGA_NR];
    if (a->nr3d_avail < 0) {
        a->nr3d_avail = 1;
        LOGI("3DNR: VPSS group %d %ux%u, bNrEn = %d, %u reference frames (%s)%s", VPSS_NR_GRP, w[VGA_MAXW], w[VGA_MAXH], a->nr3d_on,
             w[VGA_NR_REFNUM], a->vio->name, !a->nr3d_on && a->hist.nr3d_off ? " - still off from an earlier aetuner run" :
             !a->nr3d_on ? " - already off (not by aetuner)" : "");
    }
    return 0;
}

/* switch 3DNR on / off.  0 ok (also when it already is) */
static int nr3d_set(app_t *a, int on, const char *why)
{
    if (nr3d_read(a)) return -1;
    if (a->nr3d_on == on) {
        a->nr3d_state = on;
        a->nr3d_wr_fails = 0;
        a->nr3d_err[0] = 0;
        if ((on ? 0 : 1) != a->hist.nr3d_off && !a->dry_run) { a->hist.nr3d_off = !on; save_state(a); }   /* off found: ours now */
        return 0;
    }
    if (a->nr3d_state == on) {
        a->nr3d_overwrites++;
        LOGW("3DNR: bNrEn changed to %d behind aetuner's back (VPSS group re-created?) - %s: writing %d again", a->nr3d_on, why, on);
    }
    if (a->dry_run) {
        printf("DRY-RUN VPSS group %d bNrEn: %d -> %d (3DNR %s)\n", VPSS_NR_GRP, a->nr3d_on, on, on ? "on" : "off");
        return 0;
    }
    if (!on && !a->hist.nr3d_off) { a->hist.nr3d_off = 1; save_state(a); }    /* state first, then write */
    unsigned w[VPSS_ATTR_WORDS];
    memcpy(w, a->nr3d_attr, sizeof w);
    w[VGA_NR] = (unsigned)on;
    int r = a->vio->set(VPSS_NR_GRP, w);
    if (r) {
        char e[120], m[240];
        vpss_err_text(r, e, sizeof e);
        snprintf(m, sizeof m, "SetGrpAttr of VPSS group %d with bNrEn=%d failed: %s", VPSS_NR_GRP, on, e);
        a->nr3d_state = -1;
        return nr3d_fail(a, &a->nr3d_wr_fails, m);
    }
    a->nr3d_sets++;
    if (nr3d_read(a)) { a->nr3d_state = -1; return -1; }
    if (memcmp(a->nr3d_attr, w, sizeof w)) {
        int i = 0;
        while (i < (int)VPSS_ATTR_WORDS - 1 && a->nr3d_attr[i] == w[i]) i++;
        char m[240];
        snprintf(m, sizeof m, "GetGrpAttr after SetGrpAttr (bNrEn=%d) differs at word %d: wrote %u, read %u", on, i, w[i], a->nr3d_attr[i]);
        a->nr3d_state = -1;
        return nr3d_fail(a, &a->nr3d_wr_fails, m);
    }
    a->nr3d_state = on;
    a->nr3d_wr_fails = 0;
    a->nr3d_err[0] = 0;
    LOGI("3DNR %s (%s): VPSS group %d bNrEn %d -> %d, read back ok", on ? "on" : "off", why, VPSS_NR_GRP, !on, on);
    if (on && a->hist.nr3d_off) { a->hist.nr3d_off = 0; save_state(a); }
    return 0;
}

/* 1 on / 0 off, or -1 = leave it alone.  nr3d=keep and enable=0 mean "robcat's value" (on),
 * so a 3DNR that aetuner switched off is switched back on. */
static int nr3d_wanted(const app_t *a)
{
    if (a->cfg.enable && a->cfg.nr3d != CFG_KEEP) return a->cfg.nr3d ? 1 : 0;
    return a->hist.nr3d_off || a->nr3d_state == 0 ? 1 : -1;
}

static int nr3d_sync(app_t *a, const char *why)
{
    int w = nr3d_wanted(a);
    a->nr3d_next = now_ms() + a->cfg.nr3d_check_s * 1000;
    if (w < 0) return 0;
    if (a->nr3d_avail == 0) return -1;
    return nr3d_set(a, w, why);
}

static void nr3d_to_json(const app_t *a, sbuf_t *b)
{
    char mode[16];
    cfg_get_text(&a->cfg, "nr3d", mode, sizeof mode);
    sb_printf(b, "{\"mode\":\"%s\",\"wanted\":%d,\"avail\":%d,\"on\":%d,\"state\":%d,\"set_by_aetuner\":%d,\"grp\":%d,",
              mode, nr3d_wanted(a), a->nr3d_avail, a->nr3d_on, a->nr3d_state, a->hist.nr3d_off, VPSS_NR_GRP);
    if (a->nr3d_have_attr)
        sb_printf(b, "\"max_w\":%u,\"max_h\":%u,\"ref_frames\":%u,", a->nr3d_attr[VGA_MAXW], a->nr3d_attr[VGA_MAXH], a->nr3d_attr[VGA_NR_REFNUM]);
    sb_printf(b, "\"sets\":%ld,\"overwrites\":%ld,\"reads\":%ld,\"read_ts\":%ld,\"check_s\":%ld,\"io\":\"%s\",\"error\":\"",
              a->nr3d_sets, a->nr3d_overwrites, a->nr3d_reads, a->nr3d_read_ts, a->cfg.nr3d_check_s, a->vio ? a->vio->name : "");
    for (const char *p = a->nr3d_err; *p; p++) if (*p != '"' && *p != '\\' && (unsigned char)*p >= 0x20) sb_put(b, p, 1);
    sb_puts(b, "\"}");
}

/* ---------------- ISP modules (NR / DPC / sharpen) ----------------
 * Same pattern as the AE: guarded Get -> change only the controlled fields -> the Set
 * MPI's own checks -> Set -> read back.  A module whose MPI is missing, whose layout
 * looks wrong (guard bytes / probe / implausible values) or that fails 3 times in a row
 * is switched off on its own; the AE enforcement is not affected. */
static void ispm_disable(app_t *a, int m, const char *msg)
{
    ispm_t *s = &a->ispm[m];
    s->avail = 0;
    strlcpy_s(s->err, msg, sizeof s->err);
    LOGE("ISP module %s disabled: %s", isp_mod_name(m), msg);
}

/* read module m (guarded); probe on first use.  0 ok */
static int ispm_read(app_t *a, int m)
{
    ispm_t *s = &a->ispm[m];
    char err[240];
    if (s->avail == 0) return -1;
    if (!s->live && !(s->live = calloc(1, isp_mod_size(m)))) { ispm_disable(a, m, "out of memory"); return -1; }
    int r = isp_get_guarded(a->be->isp_get, m, s->live, s->avail < 0, err, sizeof err);
    if (r == ISP_E_NOSYS) {
        s->avail = 0;
        snprintf(s->err, sizeof s->err, "%s not available with backend %s", isp_mod_mpi(m, 0), a->be->name);
        LOGW("ISP module %s: %s - its keys are ignored", isp_mod_name(m), s->err);
        return -1;
    }
    if (r == ISP_E_ABI) { ispm_disable(a, m, err); return -1; }
    if (r) { a->get_fail++; LOGE("%s", err); return -1; }
    if (s->avail < 0) LOGI("ISP module %s: %s ok (%zu bytes, guard intact)", isp_mod_name(m), isp_mod_mpi(m, 0), isp_mod_size(m));
    s->avail = 1;
    s->have_live = 1;
    return 0;
}

/* first read of a module: robcat's values become the restore baseline.  A live value
 * that aetuner itself wrote earlier in this boot (history) is pollution: take the
 * state file's baseline instead (same rule as ae_resolve_baseline). */
static void ispm_capture(app_t *a, int m)
{
    unsigned fm = isp_mod_fields(m), newb = fm & ~a->orig.isp.valid;
    if (!newb) return;
    char d[300] = "";
    size_t o = 0;
    for (int f = 0; f < IF_N; f++) {
        if (!(newb & IF_BIT(f))) continue;
        HI_U32 v = isp_field_get(f, a->ispm[m].live);
        if ((a->state_bl.isp.valid & IF_BIT(f)) && a->state_bl.isp.v[f] != v && ae_hist_has_isp(&a->hist, f, v)) {
            if (o + 60 < sizeof d) o += (size_t)snprintf(d + o, sizeof d - o, "%s%s %u->%u", o ? ", " : "", isp_field_name(f), v, a->state_bl.isp.v[f]);
            v = a->state_bl.isp.v[f];
        }
        a->orig.isp.v[f] = v;
        a->orig.isp.valid |= IF_BIT(f);
    }
    if (d[0]) LOGW("ISP %s: live values still contain aetuner's earlier writes - baseline corrected from state: %s", isp_mod_name(m), d);
    save_state(a);
}

/* robcat changed a controlled ISP field to a value aetuner never wrote: new baseline */
static void ispm_learn(app_t *a, int m, unsigned mask)
{
    char what[300] = "";
    size_t n = 0;
    for (int f = 0; f < IF_N; f++) {
        if (isp_field_mod(f) != m || !(mask & IF_BIT(f)) || !(a->orig.isp.valid & IF_BIT(f))) continue;
        HI_U32 v = isp_field_get(f, a->ispm[m].live), o = a->orig.isp.v[f];
        if (v == o || ae_hist_has_isp(&a->hist, f, v)) continue;
        a->orig.isp.v[f] = v;
        if (n + 40 < sizeof what) n += (size_t)snprintf(what + n, sizeof what - n, " %s %u->%u", isp_field_name(f), o, v);
    }
    if (n) { LOGI("restore baseline updated with robcat's new ISP values:%s", what); save_state(a); }
}

static unsigned isp_mods_of(unsigned mask)
{
    unsigned mm = 0;
    for (int m = 0; m < ISPM_N; m++) if (mask & isp_mod_fields(m)) mm |= 1u << m;
    return mm;
}

/* before any write of a pass: baseline of every module the target controls */
static void isp_prepare(app_t *a)
{
    unsigned mm = isp_mods_of(a->target.isp.mask);
    for (int m = 0; m < ISPM_N; m++) {
        if (!(mm & (1u << m)) || a->ispm[m].avail == 0) continue;
        if ((a->orig.isp.valid & isp_mod_fields(m)) == isp_mod_fields(m)) continue;
        if (ispm_read(a, m) == 0) ispm_capture(a, m);
    }
}

static void record_write(app_t *a);

/* one pass over the ISP modules; returns 1 if something was written */
static int isp_enforce(app_t *a, const char *why)
{
    const isp_target_t *t = &a->target.isp;
    int changed = 0;
    unsigned mm = isp_mods_of(t->mask);
    if (!mm) return 0;
    for (int m = 0; m < ISPM_N; m++) {
        ispm_t *s = &a->ispm[m];
        if (!(mm & (1u << m)) || s->avail == 0) continue;
        if (ispm_read(a, m)) continue;
        char desc[300], err[240];
        if (!isp_diff(m, s->live, t, desc, sizeof desc)) { s->fails = 0; continue; }
        if (a->applied_once && a->cfg.enable && s->sets) {
            s->overwrites++;
            a->overwrite_count++;
            a->last_overwrite_ts = wall_s();
            snprintf(a->last_overwrite, sizeof a->last_overwrite, "%s: %.300s", isp_mod_name(m), desc);
            LOGW("ISP %s changed by someone else (robcat?): [%s] - re-applying", isp_mod_name(m), desc);
            ispm_learn(a, m, t->mask);
        } else {
            LOGI("%s: ISP %s: %s", why, isp_mod_name(m), desc);
        }
        void *nw = malloc(isp_mod_size(m));
        if (!nw) continue;
        memcpy(nw, s->live, isp_mod_size(m));
        isp_apply(m, nw, t);
        if (isp_validate(m, nw, err, sizeof err)) {
            free(nw);
            ispm_disable(a, m, err);
            continue;
        }
        if (a->dry_run) {
            printf("DRY-RUN %s: %s\n", isp_mod_mpi(m, 1), desc);
            free(nw);
            continue;
        }
        record_write(a);
        int r = a->be->isp_set ? a->be->isp_set(m, nw) : ISP_E_NOSYS;
        free(nw);
        if (r == ISP_E_NOSYS) { ispm_disable(a, m, "Set MPI not available"); continue; }
        if (r) {
            a->set_fail++;
            snprintf(err, sizeof err, "%s failed: 0x%x", isp_mod_mpi(m, 1), (unsigned)r);
            LOGE("%s", err);
            if (++s->fails >= 3) ispm_disable(a, m, err);
            continue;
        }
        a->set_count++;
        s->sets++;
        changed = 1;
        if (a->cfg.enable) a->touched_isp |= t->mask & isp_mod_fields(m);
        if (ispm_read(a, m) == 0 && isp_diff(m, s->live, t, desc, sizeof desc)) {
            snprintf(err, sizeof err, "%s read-back differs after Set: %.200s", isp_mod_name(m), desc);
            LOGE("%s", err);
            if (++s->fails >= 3) ispm_disable(a, m, err);
            continue;
        }
        s->fails = 0;
    }
    return changed;
}

/* one enforcement pass: returns 0 if state == target afterwards; sets last_pass_changed */
static int enforce(app_t *a, const char *why)
{
    a->last_pass_changed = 0;
    if (!a->target_ok || a->abi_tripped) return -1;
    const ae_target_t *t = &a->target;
    char err[256], desc[400];
    int r, changed = 0, recorded = 0;
    long long now0 = now_ms();
    int isp_due = a->target.isp.mask && (a->isp_force || now0 >= a->isp_next);
    if (isp_due) isp_prepare(a);         /* ISP baseline before the first history entry */

    /* 1. route first, so that bAERouteExValid=1 never points at robcat's route */
    if (t->route_ctl) {
        ISP_AE_ROUTE_EX_S cur;
        if ((r = a->be->get_route_ex(&cur))) { a->get_fail++; LOGE("GetAERouteAttrEx: 0x%x", (unsigned)r); return -1; }
        if (ae_sanity_route_ex(&cur, err, sizeof err)) { a->abi_tripped = 1; a->enforcing = 0; LOGE("ABI tripwire, stop: %s", err); return -1; }
        if (ae_route_diff(&cur, &t->route)) {
            char rs[600];
            ae_route_to_str(&cur, rs, sizeof rs);
            if (a->applied_once && a->cfg.enable) {
                a->overwrite_count++;
                a->last_overwrite_ts = wall_s();
                snprintf(a->last_overwrite, sizeof a->last_overwrite, "route_ex -> %.360s", rs);
                LOGW("route_ex was changed by someone else (robcat?) to %s - re-applying", rs);
                learn_route_from_robcat(a, &cur);
            }
            if (a->dry_run) {
                char ws[600];
                ae_route_to_str(&t->route, ws, sizeof ws);
                printf("DRY-RUN SetAERouteAttrEx: %s  ->  %s\n", rs, ws);
            } else {
                if (ae_validate_route_ex(&t->route, 0, 0, err, sizeof err)) { LOGE("route invariant failed, not writing: %s", err); return -1; }
                if (!recorded) { record_write(a); recorded = 1; }
                if ((r = a->be->set_route_ex(&t->route))) {
                    a->set_fail++; a->consecutive_fail++;
                    LOGE("SetAERouteAttrEx failed: 0x%x", (unsigned)r);
                    return -1;
                }
                a->set_count++;
                a->touched_route = 1;
                changed = 1;
            }
        }
    }

    /* 2. exposure attributes: Get -> modify controlled fields -> Set */
    ISP_EXPOSURE_ATTR_S cur;
    if ((r = a->be->get_exp(&cur))) { a->get_fail++; LOGE("GetExposureAttr: 0x%x", (unsigned)r); return -1; }
    if (ae_sanity_exp(&cur, err, sizeof err)) { a->abi_tripped = 1; a->enforcing = 0; LOGE("ABI tripwire, stop: %s", err); return -1; }
    a->last_exp = cur;
    a->have_last = 1;
    int nd = ae_exp_diff(&cur, t, desc, sizeof desc);
    if (nd) {
        if (a->applied_once && a->cfg.enable) {
            a->overwrite_count++;
            a->last_overwrite_ts = wall_s();
            snprintf(a->last_overwrite, sizeof a->last_overwrite, "%s", desc);
            LOGW("exposure attr changed by someone else (robcat?): [%s] - re-applying", desc);
            learn_from_robcat(a, &cur);
        } else if (a->applied_once) {
            LOGW("%s: reverted again by someone else (robcat stale Set?): [%s] - re-writing", why, desc);
        } else {
            LOGI("%s: %s", why, desc);
        }
        ISP_EXPOSURE_ATTR_S nw = cur;
        ae_apply_exp(&nw, t);
        if (ae_validate_exp(&nw, err, sizeof err)) { LOGE("invariant check failed, not writing: %s", err); return -1; }
        if (a->dry_run) {
            printf("DRY-RUN SetExposureAttr: %s\n", desc);
        } else {
            if (!recorded) { record_write(a); recorded = 1; }
            if ((r = a->be->set_exp(&nw))) {
                a->set_fail++; a->consecutive_fail++;
                LOGE("SetExposureAttr failed: 0x%x", (unsigned)r);
                return -1;
            }
            a->set_count++;
            if (a->cfg.enable) a->touched_mask |= t->mask;
            changed = 1;
        }
    }
    /* 3. ISP modules (own cadence; failures only disable the module) */
    int isp_changed = 0;
    if (isp_due) {
        a->isp_force = 0;
        isp_changed = isp_enforce(a, why);
        a->isp_next = now_ms() + (isp_changed ? 1000 : a->cfg.isp_watch_interval_ms);
    }
    if (a->dry_run) { a->applied_once = 1; return 0; }
    if (isp_changed) a->last_pass_changed = 1;

    /* 4. verify */
    if (changed) {
        a->last_pass_changed = 1;
        a->fast_until = now_ms() + (a->cfg.hold_ms > 0 ? a->cfg.hold_ms : 1000);
        ISP_EXPOSURE_ATTR_S chk;
        if (a->be->get_exp(&chk) == 0) {
            a->last_exp = chk;
            if (ae_exp_diff(&chk, t, desc, sizeof desc)) {
                LOGE("read-back differs after Set: %s", desc);
                a->consecutive_fail++;
                return -1;
            }
        }
        if (t->route_ctl) {
            ISP_AE_ROUTE_EX_S rc;
            if (a->be->get_route_ex(&rc) == 0 && ae_route_diff(&rc, &t->route)) {
                LOGE("route read-back differs after Set");
                a->consecutive_fail++;
                return -1;
            }
        }
    }
    a->consecutive_fail = 0;
    a->applied_once = 1;
    return 0;
}

/* Final writes (--once, restore, exit) must survive robcat's stale-struct Set:
 * keep polling every 200 ms and re-write until the state has been equal to the
 * target for hold_ms (give up after hold_max_ms). */
static int hold(app_t *a, const char *why)
{
    long long t0 = now_ms(), stable_since = -1;
    long rewrites = -1;
    long stable_ms = a->cfg.hold_ms, max_ms = a->cfg.hold_max_ms > stable_ms ? a->cfg.hold_max_ms : stable_ms + 1000;
    for (;;) {
        if (a->be->tick) a->be->tick(now_ms());
        a->isp_force = 1;
        int r = enforce(a, why);
        if (!a->cfg.enable) {                                    /* restore: do not fight robcat's ISO thread */
            a->target.mask &= ~AE_DYN_FIELDS;
            a->target.isp.mask &= ~ISP_DYN_FIELDS;
        }
        long long now = now_ms();
        if (r == 0 && a->last_pass_changed) { rewrites++; stable_since = now; }
        else if (r == 0 && stable_since < 0) stable_since = now;
        else if (r != 0) stable_since = -1;
        if (a->dry_run) return r;
        if (r == 0 && stable_since >= 0 && now - stable_since >= stable_ms) {
            if (rewrites > 0) LOGW("%s: robcat reverted the write %ld time(s); stable for %ld ms after %lld ms", why, rewrites, stable_ms, now - t0);
            else LOGI("%s: verified stable for %ld ms", why, stable_ms);
            a->hold_rewrites += rewrites > 0 ? rewrites : 0;
            return 0;
        }
        if (now - t0 >= max_ms) { LOGE("%s: not stable after %ld ms (%ld rewrites)", why, max_ms, rewrites); return -1; }
        struct timeval tv = { 0, 200000 };      /* not interruptible: also used on the exit path */
        select(0, NULL, NULL, NULL, &tv);
    }
}

/* restore robcat's values.  sync=1: hold until stable (once/exit); sync=0: one pass and
 * start the asynchronous guard in the daemon loop (HTTP must stay responsive) */
static int do_restore(app_t *a, const char *why, int sync)
{
    int hr = a->hist.hcg_on || a->hcg_state == 1 ? hcg_set(a, 0, why) : 0;   /* the sensor first: independent of the ISP */
    if (a->hist.ircut_night && ircut_set(a, 0, why) && !hr) hr = -1;          /* IR-CUT back to day */
    if ((a->hist.nr3d_off || a->nr3d_state == 0) && nr3d_set(a, 1, why) && !hr) hr = -1;   /* 3DNR back on */
    if (!a->orig.valid) { LOGE("restore: no snapshot"); return -1; }
    ae_target_t saved = a->target;
    int saved_ok = a->target_ok;
    unsigned mask = a->touched_mask | (a->cfg.enable ? a->target.mask : 0);
    int route = a->touched_route || (a->cfg.enable && a->target.route_ctl);
    unsigned imask = (a->touched_isp | (a->cfg.enable ? a->target.isp.mask : 0)) & a->orig.isp.valid;
    if (!mask && !route && !imask) { LOGI("restore (%s): nothing was changed%s", why, hr ? " (but HCG / IR-CUT / 3DNR could not be switched back)" : ""); return hr; }
    ae_target_restore(&a->orig, mask, route, imask, &a->target);
    a->target_ok = 1;
    a->isp_force = 1;
    a->applied_once = 0;
    int en = a->cfg.enable;
    a->cfg.enable = 0;                 /* no history, no overwrite counting for robcat's own values */
    int r = sync ? hold(a, why) : enforce(a, why);
    a->cfg.enable = en;
    if (r == 0) {
        LOGI("restored robcat values (%s): mask=0x%x route=%d isp=0x%x%s", why, mask, route, imask, sync ? "" : " - guarding");
        if (!sync) {
            a->guard_target = a->target;
            a->guard_target.mask &= ~AE_DYN_FIELDS;
            a->guard_target.isp.mask &= ~ISP_DYN_FIELDS;
            a->guard_active = 1;
            a->guard_start = now_ms();
            a->guard_stable_since = -1;
        }
        a->touched_mask = 0;
        a->touched_route = 0;
        a->touched_isp = 0;
    } else {
        a->target = saved;
        a->target_ok = saved_ok;
    }
    a->applied_once = 0;
    return r ? r : hr;
}

/* daemon: one step of the asynchronous post-restore guard */
static void guard_step(app_t *a)
{
    ae_target_t saved = a->target;
    int saved_ok = a->target_ok, en = a->cfg.enable, ao = a->applied_once;
    a->target = a->guard_target;
    a->target_ok = 1;
    a->cfg.enable = 0;
    a->applied_once = 1;
    int r = enforce(a, "restore guard");
    long long now = now_ms();
    if (r == 0 && !a->last_pass_changed) { if (a->guard_stable_since < 0) a->guard_stable_since = now; }
    else if (r == 0) { a->guard_stable_since = now; a->hold_rewrites++; }
    else a->guard_stable_since = -1;
    a->touched_mask = 0;
    a->touched_route = 0;
    a->touched_isp = 0;
    a->target = saved;
    a->target_ok = saved_ok;
    a->cfg.enable = en;
    a->applied_once = ao;
    if (a->guard_stable_since >= 0 && now - a->guard_stable_since >= a->cfg.hold_ms) {
        LOGI("restore guard: robcat values stable for %ld ms", a->cfg.hold_ms);
        a->guard_active = 0;
    } else if (now - a->guard_start >= a->cfg.hold_max_ms) {
        LOGE("restore guard: not stable after %ld ms - giving up", a->cfg.hold_max_ms);
        a->guard_active = 0;
    }
}

/* Does the AE really use the shutter limit we computed?  Query's actual route
 * shows the limited node times (on the device 30000 us once became 19982 us). */
static void check_effective(app_t *a, int log_always)
{
    const ae_target_t *t = &a->target;
    if (!a->cfg.enable || !t->route_ctl || !t->exp_eff) return;
    if (t->op_type == OP_TYPE_MANUAL && t->me_exp_op == OP_TYPE_MANUAL) return;   /* the AE does not choose the shutter */
    static ISP_EXP_INFO_S q;
    if (a->be->query(&q) != 0) return;
    HI_U32 mx = 0;
    for (unsigned i = 0; i < q.stAERouteEx.u32TotalNum && i < 16; i++)
        if (q.stAERouteEx.astRouteExNode[i].u32IntTime > mx) mx = q.stAERouteEx.astRouteExNode[i].u32IntTime;
    if (!mx) return;
    a->eff_actual = mx;
    HI_U32 tol = t->af_en && t->af_freq ? 1000000u / (4u * t->af_freq) : 200;   /* half a flicker period */
    int st = mx + tol < t->exp_eff ? 2 : 1;
    if (st == 2) snprintf(a->eff_msg, sizeof a->eff_msg, "AE limits the shutter to %u us, expected %u us (programmed %u us)", mx, t->exp_eff, t->exp_max);
    else snprintf(a->eff_msg, sizeof a->eff_msg, "AE shutter limit %u us as expected", mx);
    if (st != a->eff_state || log_always) { if (st == 2) LOGW("%s", a->eff_msg); else LOGI("%s", a->eff_msg); }
    a->eff_state = st;
}

/* Manual exposure: does the sensor really run the requested time / gain?  Query's
 * u32ExpTime / u32AGain are what the AE programmed.  Shutter tolerance: 2 lines or 1%
 * (the time is floored to whole lines); gain 3%. */
static void check_manual(app_t *a, int log_always)
{
    const ae_target_t *t = &a->target;
    if (!a->cfg.enable || !(t->mask & TF_MANUAL_ALL) || t->op_type != OP_TYPE_MANUAL) { a->man_state = 0; return; }
    static ISP_EXP_INFO_S q;
    if (a->be->query(&q) != 0) return;
    a->man_exp = q.u32ExpTime;
    a->man_ag = q.u32AGain;
    HI_U32 l500 = q.u32LinesPer500ms ? q.u32LinesPer500ms : AE_DEFAULT_LINES500;
    char m[240] = "";
    size_t o = 0;
    if (t->me_exp_op == OP_TYPE_MANUAL) {
        double line = 500000.0 / l500, tol = 2 * line > t->me_exp / 100.0 ? 2 * line : t->me_exp / 100.0;
        if ((double)q.u32ExpTime + tol < t->me_exp || (double)q.u32ExpTime > t->me_exp + tol)
            o += (size_t)snprintf(m + o, sizeof m - o, "shutter %u us instead of %u us%s", q.u32ExpTime, t->me_exp,
                                  q.u32ExpTime < t->me_exp && t->ae_mode != AE_MODE_SLOW_SHUTTER ? " (fixfps: one frame at most - try ae_mode=slowshutter)" :
                                  q.u32ExpTime < t->me_exp ? " (limited by the frame: frame = max(E / gain_threshold, exp_min), see SLOW_SHUTTER.md)" : "");
    }
    if (t->me_ag_op == OP_TYPE_MANUAL && t->me_ag) {
        double d = (double)q.u32AGain - t->me_ag;
        if (d < 0) d = -d;
        if (d > t->me_ag * 0.03 && o + 1 < sizeof m)
            o += (size_t)snprintf(m + o, sizeof m - o, "%sagain %u instead of %u%s", o ? "; " : "", q.u32AGain, t->me_ag,
                                  q.u32AGain < t->me_ag ? " (sensor max 31744?)" : "");
    }
    int st = o ? 2 : 1;
    if (st == 1) snprintf(a->man_msg, sizeof a->man_msg, "manual exposure running: %u us, again %u, dgain %u, ispdgain %u, %.2f fps",
                          q.u32ExpTime, q.u32AGain, q.u32DGain, q.u32ISPDGain, q.u32Fps / 100.0);
    else snprintf(a->man_msg, sizeof a->man_msg, "manual exposure not reached: %s", m);
    if (st != a->man_state || log_always) { if (st == 2) LOGW("%s", a->man_msg); else LOGI("%s", a->man_msg); }
    a->man_state = st;
}

/* ------------------------------------------------------------------ */
static int token_ok(const app_t *a, const http_req_t *rq)
{
    if (!a->cfg.http_token[0]) return 1;
    const char *t = http_param(rq, "token");
    if (t && !strcmp(t, a->cfg.http_token)) return 1;
    return !strcmp(rq->token_hdr, a->cfg.http_token);
}

static void json_err(http_resp_t *rs, int status, const char *msg)
{
    rs->status = status;
    sb_puts(&rs->body, "{\"ok\":false,\"error\":\"");
    for (const char *p = msg; *p; p++) if (*p != '"' && *p != '\\' && (unsigned char)*p >= 0x20) sb_put(&rs->body, p, 1);
    sb_puts(&rs->body, "\"}\n");
}

static void api_status(app_t *a, http_resp_t *rs)
{
    ISP_EXP_INFO_S *q = calloc(1, sizeof *q);
    if (!q) { json_err(rs, 503, "oom"); return; }
    int r = a->be->query(q);
    sbuf_t *b = &rs->body;
    sb_puts(b, "{\"ok\":true");
    if (r == 0) {
        unsigned long long sg = ((((unsigned long long)q->u32AGain * q->u32DGain) >> 10) * q->u32ISPDGain) >> 10;
        double lines = q->u32LinesPer500ms ? (double)q->u32ExpTime * q->u32LinesPer500ms / 500000.0 : 0;
        sb_printf(b, ",\"exp_time_us\":%u,\"lines\":%.0f,\"again\":%u,\"dgain\":%u,\"ispdgain\":%u,\"sysgain\":%llu,"
                     "\"sysgain_x\":%.1f,\"iso\":%u,\"ave_lum\":%u,\"hist_error\":%d,\"exposure_is_max\":%u,\"fps\":%.2f,"
                     "\"lines_per_500ms\":%u,\"exposure\":%u",
                  q->u32ExpTime, lines, q->u32AGain, q->u32DGain, q->u32ISPDGain, sg, sg / 1024.0, q->u32ISO,
                  q->u8AveLum, q->s16HistError, q->bExposureIsMAX, q->u32Fps / 100.0, q->u32LinesPer500ms, q->u32Exposure);
    } else {
        sb_printf(b, ",\"query_error\":\"0x%x\"", (unsigned)r);
    }
    free(q);
    if (a->have_last)
        sb_printf(b, ",\"range_max_us\":%u,\"range_ag_max\":%u,\"route_ex_valid\":%u,\"compensation\":%u,\"ev_bias\":%u",
                  a->last_exp.stAuto.stExpTimeRange.u32Max, a->last_exp.stAuto.stAGainRange.u32Max,
                  a->last_exp.bAERouteExValid, a->last_exp.stAuto.u8Compensation, a->last_exp.stAuto.u16EVBias);
    if (a->target_ok && a->cfg.enable && a->target.exp_eff)
        sb_printf(b, ",\"exp_eff_us\":%u,\"effective_exp_max_us\":%u,\"exp_limit_ok\":%d,\"exp_limit_msg\":\"%s\"",
                  a->target.exp_eff, a->eff_actual, a->eff_state == 0 ? -1 : a->eff_state == 1, a->eff_msg);
    if (a->have_last) {
        const ISP_ME_ATTR_S *me = &a->last_exp.stManual;
        sb_printf(b, ",\"op_type\":\"%s\",\"manual\":{\"exp_op\":%u,\"exp_us\":%u,\"again_op\":%u,\"again\":%u,"
                     "\"dgain_op\":%u,\"dgain\":%u,\"ispdgain_op\":%u,\"ispdgain\":%u}",
                  a->last_exp.enOpType == OP_TYPE_MANUAL ? "manual" : "auto", me->enExpTimeOpType, me->u32ExpTime,
                  me->enAGainOpType, me->u32AGain, me->enDGainOpType, me->u32DGain, me->enISPDGainOpType, me->u32ISPDGain);
    }
    if (a->man_state) {
        sb_printf(b, ",\"manual_ok\":%d,\"manual_msg\":\"", a->man_state == 1);
        for (const char *p = a->man_msg; *p; p++) if (*p != '"' && *p != '\\') sb_put(b, p, 1);
        sb_puts(b, "\"");
    }
    sb_printf(b, ",\"sensor_max_exp_us\":%u", ae_sensor_max_exp_us(a->l500 ? a->l500 : AE_DEFAULT_LINES500));
    sb_puts(b, ",\"isp\":{");
    for (int m = 0; m < ISPM_N; m++) {
        const ispm_t *s = &a->ispm[m];
        sb_printf(b, "%s\"%s\":{\"avail\":%d,\"sets\":%ld,\"overwrites\":%ld,\"error\":\"", m ? "," : "", isp_mod_name(m),
                  s->avail, s->sets, s->overwrites);
        for (const char *p = s->err; *p; p++) if (*p != '"' && *p != '\\' && (unsigned char)*p >= 0x20) sb_put(b, p, 1);
        sb_puts(b, "\"");
        if (s->have_live) {
            isp_vals_t v = { 0, { 0 } };
            for (int f = 0; f < IF_N; f++) if (isp_field_mod(f) == m) { v.valid |= IF_BIT(f); v.v[f] = isp_field_get(f, s->live); }
            sb_puts(b, ",\"live\":");
            isp_vals_to_json(&v, b);
        }
        sb_puts(b, "}");
    }
    sb_puts(b, ",\"baseline\":");
    isp_vals_to_json(&a->orig.isp, b);
    sb_puts(b, "}");
    sb_puts(b, ",\"hcg\":");
    hcg_to_json(a, b);
    if (a->ircut_avail != 0) ircut_read(a);           /* the only periodic read: when the state is asked for */
    sb_puts(b, ",\"ircut\":");
    ircut_to_json(a, b);
    if (a->nr3d_avail != 0) nr3d_read(a);             /* one GetGrpAttr ioctl per status request */
    sb_puts(b, ",\"nr3d\":");
    nr3d_to_json(a, b);
    sb_printf(b, ",\"guard_active\":%d,\"hold_rewrites\":%ld,\"l500\":%u", a->guard_active, a->hold_rewrites, a->l500);
    sb_printf(b, ",\"enforcing\":%d,\"enable\":%ld,\"overwrite_count\":%ld,\"last_overwrite_ts\":%ld,\"last_overwrite\":\"",
              a->enforcing && a->cfg.enable && !a->abi_tripped, a->cfg.enable, a->overwrite_count, a->last_overwrite_ts);
    for (const char *p = a->last_overwrite; *p; p++) if (*p != '"' && *p != '\\') sb_put(b, p, 1);
    sb_printf(b, "\",\"set_count\":%ld,\"set_fail\":%ld,\"get_fail\":%ld,\"abi_tripped\":%d,\"uptime_s\":%lld,"
                 "\"backend\":\"%s\",\"dry_run\":%d,\"version\":\"%s\",\"sigfpe\":%d,\"target_ok\":%d,\"target\":",
              a->set_count, a->set_fail, a->get_fail, a->abi_tripped, (now_ms() - a->start_ms) / 1000,
              a->be->name, a->dry_run, AE_VERSION, (int)g_fpe, a->target_ok);
    ae_target_to_json(&a->target, b);
    sb_puts(b, "}\n");
}

static void api_config_post(app_t *a, const http_req_t *rq, http_resp_t *rs)
{
    ae_cfg_t nc = a->cfg;
    char err[256];
    int persist = 1, n = 0;
    sbuf_t restart;
    sb_init(&restart);
    for (int i = 0; i < rq->nparams; i++) {
        const char *k = rq->pk[i], *v = rq->pv[i];
        if (!strcmp(k, "persist")) { persist = strcmp(v, "0") != 0; continue; }
        if (!strcmp(k, "token")) continue;
        if (cfg_set(&nc, k, v, err, sizeof err)) { sb_free(&restart); json_err(rs, 400, err); return; }
        if (is_restart_key(k)) sb_printf(&restart, "%s\"%s\"", restart.len ? "," : "", k);
        n++;
    }
    if (!n) { sb_free(&restart); json_err(rs, 400, "no configuration keys given"); return; }
    if (cfg_validate(&nc, err, sizeof err)) { sb_free(&restart); json_err(rs, 400, err); return; }
    if (nc.enable) {
        ae_target_t t;
        if (ae_build_target_ex(&nc, &a->orig, a->fps_x100 ? a->fps_x100 : 2500, a->l500, a->touched_mask, &t, err, sizeof err)) {
            sb_free(&restart); json_err(rs, 400, err); return;
        }
    }
    int was = (int)a->cfg.enable;
    a->cfg = nc;
#ifndef AE_NO_MOCK
    mock_configure((int)a->cfg.mock_revert_s, 1, http_param(rq, "mock_race") ? (int)a->cfg.mock_race : -1);
#endif
    int ar;
    if (!nc.enable && was) {
        a->cfg.enable = 1;
        ar = do_restore(a, "api: enable=0", 0);
        a->cfg.enable = 0;
        rebuild_target(a);
    } else {
        rebuild_target(a);
        a->enforcing = nc.enable != 0;
        if (nc.enable) a->guard_active = 0;
        ar = nc.enable ? enforce(a, "api config") : 0;
    }
    int hr = hcg_sync(a, "api config");
    int ir = ircut_sync(a, "api config");
    int nr = nr3d_sync(a, "api config");
    int saved = 0;
    if (persist && !a->dry_run) saved = cfg_save(&a->cfg, a->cfg_path) == 0;
    sb_printf(&rs->body, "{\"ok\":true,\"applied\":%s,\"hcg_applied\":%s,\"saved\":%s,\"restart_required\":[%s],\"hcg\":",
              ar == 0 ? "true" : "false", hr == 0 ? "true" : "false", saved ? "true" : "false", restart.p ? restart.p : "");
    hcg_to_json(a, &rs->body);
    sb_printf(&rs->body, ",\"ircut_applied\":%s,\"ircut\":", ir == 0 ? "true" : "false");
    ircut_to_json(a, &rs->body);
    sb_printf(&rs->body, ",\"nr3d_applied\":%s,\"nr3d\":", nr == 0 ? "true" : "false");
    nr3d_to_json(a, &rs->body);
    sb_puts(&rs->body, ",\"target\":");
    ae_target_to_json(&a->target, &rs->body);
    sb_puts(&rs->body, ",\"config\":");
    cfg_to_json(&a->cfg, &rs->body);
    sb_puts(&rs->body, "}\n");
    sb_free(&restart);
}

/* ---------------- GET /api/effective ----------------
 * What is in effect right now, per configuration key and in configuration units, so a client
 * can show "configured / actual" side by side without knowing the SDK structures:
 *   AE keys      fresh GetExposureAttr (+ GetAERouteAttrEx for route)
 *   ISP keys     fresh guarded Get of each module that is not disabled (same as GET /api/isp)
 *   hcg          0x3009 bit 4; read over I2C only when aetuner already uses the switch (hcg != keep),
 *                otherwise the last value read (hcg=keep promises not to touch I2C)
 *   ircut        GPIO7_7, a fresh read (day | night)
 *   nr3d         VPSS group 0 bNrEn, a fresh GetGrpAttr (on | off)
 *   enable       1 while aetuner is enforcing
 *   other keys   the running value: the start value for RESTART_KEYS, else the current config
 * null = not readable now (reason in "source") or not in use in the current ae_mode
 * (exp_max_us vs slow_exp_max_us / slow_gain_threshold).  route_mode cannot be read back:
 * "route" is the RouteEx in effect ("" when RouteEx is not valid).  http_token is never shown. */
typedef struct { sbuf_t *b; int n; } jw_t;

static void json_text(sbuf_t *b, const char *s)
{
    for (; *s; s++) if (*s != '"' && *s != '\\' && (unsigned char)*s >= 0x20) sb_put(b, s, 1);
}
static void jw_key(jw_t *w, const char *k) { sb_printf(w->b, "%s\"%s\":", w->n++ ? "," : "", k); }
static void jw_null(jw_t *w, const char *k) { jw_key(w, k); sb_puts(w->b, "null"); }
static void jw_str(jw_t *w, const char *k, const char *s)
{
    jw_key(w, k);
    sb_puts(w->b, "\"");
    json_text(w->b, s);
    sb_puts(w->b, "\"");
}
static void jw_val(jw_t *w, const char *k, long v)            /* number, or the key's enum name */
{
    char t[32];
    if (cfg_fmt_value(k, v, t, sizeof t)) jw_str(w, k, t);
    else { jw_key(w, k); sb_puts(w->b, t); }
}
static void jw_op(jw_t *w, const char *k, unsigned op, long v) /* manual value or "auto" */
{
    if (op == OP_TYPE_MANUAL) jw_val(w, k, v); else jw_str(w, k, "auto");
}
static void jw_cfg(jw_t *w, const ae_cfg_t *c, const char *k)  /* a value straight from a config */
{
    char t[600];
    long v;
    cfg_get_text(c, k, t, sizeof t);
    if (t[0] && !parse_long(t, &v)) { jw_key(w, k); sb_puts(w->b, t); } else jw_str(w, k, t);
}

static const char *const EFF_HW_KEYS[] = {
    "enable", "exp_min_us", "exp_max_us", "again_max", "dgain_max", "ispdgain_max", "sysgain_max", "ae_mode",
    "slow_gain_threshold", "slow_exp_max_us", "antiflicker_en", "antiflicker_freq", "antiflicker_mode", "compensation",
    "ev_bias", "speed", "tolerance", "strategy", "hist_ratio_slope", "max_hist_offset", "route_mode", "route", "exp_op",
    "me_exp_us", "me_again", "me_dgain", "me_ispdgain", "nr_enable", "nr_thresh", "dpc_dynamic", "sharpen_enable",
    "sharpen_texture", "sharpen_edge", "bayer_sharpen_enable", "hcg", "ircut", "nr3d", "http_token", NULL };

static void api_effective(app_t *a, http_resp_t *rs)
{
    sbuf_t *b = &rs->body;
    jw_t w = { b, 0 }, src = { NULL, 0 };
    sbuf_t sb;
    sb_init(&sb);
    src.b = &sb;
    char e[240];

    sb_printf(b, "{\"ok\":true,\"ts\":%ld,\"effective\":{", wall_s());
    jw_val(&w, "enable", a->enforcing && a->cfg.enable && !a->abi_tripped);

    /* AE */
    ISP_EXPOSURE_ATTR_S x;
    int r = a->be->get_exp(&x), ae_ok = r == 0;
    if (ae_ok) {
        const ISP_AE_ATTR_S *u = &x.stAuto;
        const ISP_ME_ATTR_S *m = &x.stManual;
        int slow = u->enAEMode == AE_MODE_SLOW_SHUTTER;
        jw_val(&w, "exp_min_us", u->stExpTimeRange.u32Min);
        if (slow) { jw_null(&w, "exp_max_us"); jw_val(&w, "slow_exp_max_us", u->stExpTimeRange.u32Max); }
        else { jw_val(&w, "exp_max_us", u->stExpTimeRange.u32Max); jw_null(&w, "slow_exp_max_us"); }
        jw_val(&w, "again_max", u->stAGainRange.u32Max);
        jw_val(&w, "dgain_max", u->stDGainRange.u32Max);
        jw_val(&w, "ispdgain_max", u->stISPDGainRange.u32Max);
        jw_val(&w, "sysgain_max", u->stSysGainRange.u32Max);
        jw_val(&w, "ae_mode", u->enAEMode);
        if (slow) jw_val(&w, "slow_gain_threshold", u->u32GainThreshold); else jw_null(&w, "slow_gain_threshold");
        jw_val(&w, "antiflicker_en", u->stAntiflicker.bEnable);
        jw_val(&w, "antiflicker_freq", u->stAntiflicker.u8Frequency);
        jw_val(&w, "antiflicker_mode", u->stAntiflicker.enMode);
        jw_val(&w, "compensation", u->u8Compensation);
        jw_val(&w, "ev_bias", u->u16EVBias);
        jw_val(&w, "speed", u->u8Speed);
        jw_val(&w, "tolerance", u->u8Tolerance);
        jw_val(&w, "strategy", u->enAEStrategyMode);
        jw_val(&w, "hist_ratio_slope", u->u16HistRatioSlope);
        jw_val(&w, "max_hist_offset", u->u8MaxHistOffset);
        jw_val(&w, "exp_op", x.enOpType);
        jw_op(&w, "me_exp_us", m->enExpTimeOpType, m->u32ExpTime);
        jw_op(&w, "me_again", m->enAGainOpType, m->u32AGain);
        jw_op(&w, "me_dgain", m->enDGainOpType, m->u32DGain);
        jw_op(&w, "me_ispdgain", m->enISPDGainOpType, m->u32ISPDGain);
        jw_str(&src, "ae", "ok");
    } else {
        static const char *const ak[] = { "exp_min_us", "exp_max_us", "slow_exp_max_us", "again_max", "dgain_max", "ispdgain_max",
            "sysgain_max", "ae_mode", "slow_gain_threshold", "antiflicker_en", "antiflicker_freq", "antiflicker_mode",
            "compensation", "ev_bias", "speed", "tolerance", "strategy", "hist_ratio_slope", "max_hist_offset", "exp_op",
            "me_exp_us", "me_again", "me_dgain", "me_ispdgain", NULL };
        for (int i = 0; ak[i]; i++) jw_null(&w, ak[i]);
        snprintf(e, sizeof e, "GetExposureAttr failed: 0x%x", (unsigned)r);
        jw_str(&src, "ae", e);
    }
    jw_null(&w, "route_mode");
    ISP_AE_ROUTE_EX_S *rx = calloc(1, sizeof *rx);
    r = rx ? a->be->get_route_ex(rx) : -1;
    if (r == 0) {
        jw_key(&w, "route");
        sb_puts(b, "\"");
        if (ae_ok && x.bAERouteExValid) {
            unsigned num = rx->u32TotalNum > ISP_AE_ROUTE_EX_MAX_NODES ? ISP_AE_ROUTE_EX_MAX_NODES : rx->u32TotalNum;
            for (unsigned i = 0; i < num; i++)
                sb_printf(b, "%s%u:%u:%u:%u", i ? ";" : "", rx->astRouteExNode[i].u32IntTime, rx->astRouteExNode[i].u32Again,
                          rx->astRouteExNode[i].u32Dgain, rx->astRouteExNode[i].u32IspDgain);
        }
        sb_puts(b, "\"");
        jw_str(&src, "route", "ok");
    } else {
        jw_null(&w, "route");
        snprintf(e, sizeof e, "GetAERouteAttrEx failed: 0x%x", (unsigned)r);
        jw_str(&src, "route", e);
    }
    free(rx);

    /* ISP modules */
    static const char *const mk[ISPM_N][4] = {
        { "nr_enable", "nr_thresh", NULL, NULL }, { "dpc_dynamic", NULL, NULL, NULL },
        { "sharpen_enable", "sharpen_texture", "sharpen_edge", NULL }, { "bayer_sharpen_enable", NULL, NULL, NULL } };
    for (int m = 0; m < ISPM_N; m++) {
        if (ispm_read(a, m) == 0) {
            const void *l = a->ispm[m].live;
            switch (m) {
            case ISPM_NR:
                jw_val(&w, "nr_enable", isp_field_get(IF_NR_EN, l));
                jw_op(&w, "nr_thresh", isp_field_get(IF_NR_OP, l), isp_field_get(IF_NR_THRESH, l));
                break;
            case ISPM_DP:
                jw_val(&w, "dpc_dynamic", isp_field_get(IF_DP_DYN_EN, l));
                break;
            case ISPM_YSHP:
                jw_val(&w, "sharpen_enable", isp_field_get(IF_YS_EN, l));
                jw_op(&w, "sharpen_texture", isp_field_get(IF_YS_OP, l), isp_field_get(IF_YS_TEXTURE, l));
                jw_op(&w, "sharpen_edge", isp_field_get(IF_YS_OP, l), isp_field_get(IF_YS_EDGE, l));
                break;
            default:
                jw_val(&w, "bayer_sharpen_enable", isp_field_get(IF_BS_EN, l));
                break;
            }
            jw_str(&src, isp_mod_name(m), "ok");
        } else {
            for (int i = 0; mk[m][i]; i++) jw_null(&w, mk[m][i]);
            jw_str(&src, isp_mod_name(m), a->ispm[m].err[0] ? a->ispm[m].err : "read failed");
        }
    }

    /* sensor HCG */
    {
        unsigned v;
        int fresh = hcg_wanted(a) >= 0 && a->hcg_avail != 0 && hcg_read(a, &v) == 0;
        if (fresh || a->hcg_reg >= 0) {
            jw_val(&w, "hcg", (a->hcg_reg & (int)SNS_HCG_BIT) != 0);
            jw_str(&src, "hcg", fresh ? "ok" : "last read (hcg=keep: I2C not accessed)");
        } else {
            jw_null(&w, "hcg");
            jw_str(&src, "hcg", a->hcg_err[0] ? a->hcg_err : "not read (hcg=keep: I2C not accessed)");
        }
    }

    /* IR-CUT */
    if (ircut_read(a) == 0) {
        jw_val(&w, "ircut", a->ircut_night);
        jw_str(&src, "ircut", "ok");
    } else {
        jw_null(&w, "ircut");
        jw_str(&src, "ircut", a->ircut_err[0] ? a->ircut_err : "read failed");
    }

    /* VPSS 3DNR */
    if (nr3d_read(a) == 0) {
        jw_val(&w, "nr3d", a->nr3d_on);
        jw_str(&src, "nr3d", "ok");
    } else {
        jw_null(&w, "nr3d");
        jw_str(&src, "nr3d", a->nr3d_err[0] ? a->nr3d_err : "read failed");
    }

    /* everything else: the values the daemon runs with */
    for (int i = 0; cfg_key_at(i); i++) {
        const char *k = cfg_key_at(i);
        int hw = 0;
        for (int j = 0; EFF_HW_KEYS[j]; j++) if (!strcmp(k, EFF_HW_KEYS[j])) { hw = 1; break; }
        if (!hw) jw_cfg(&w, is_restart_key(k) ? &a->boot_cfg : &a->cfg, k);
    }
    sb_puts(b, "},\"source\":{");
    if (sb.p) sb_puts(b, sb.p);
    sb_puts(b, "},\"restart_pending\":[");
    int n = 0;
    for (int j = 0; RESTART_KEYS[j]; j++) {
        char now[300], boot[300];
        cfg_get_text(&a->cfg, RESTART_KEYS[j], now, sizeof now);
        cfg_get_text(&a->boot_cfg, RESTART_KEYS[j], boot, sizeof boot);
        if (strcmp(now, boot)) sb_printf(b, "%s\"%s\"", n++ ? "," : "", RESTART_KEYS[j]);
    }
    sb_printf(b, "],\"route_ex_valid\":%d}\n", ae_ok ? (int)x.bAERouteExValid : -1);
    sb_free(&sb);
}

static void http_handler(const http_req_t *rq, http_resp_t *rs, void *ctx)
{
    app_t *a = ctx;
    int post = !strcmp(rq->method, "POST");
    if (!strcmp(rq->method, "OPTIONS")) { rs->status = 200; return; }
    if (!strcmp(rq->path, "/") || !strcmp(rq->path, "/index.html")) {
        rs->ctype = "text/html; charset=utf-8";
        sb_puts(&rs->body, WEBUI_HTML);
        return;
    }
    if (strncmp(rq->path, "/api/", 5)) { json_err(rs, 404, "not found"); return; }
    if (!token_ok(a, rq)) { json_err(rs, 401, "token required"); return; }
    const char *p = rq->path + 5;
    if (!strcmp(p, "status")) { api_status(a, rs); return; }
    if (!strcmp(p, "effective")) {
        if (post) { json_err(rs, 405, "GET only"); return; }
        api_effective(a, rs);
        return;
    }
    if (!strcmp(p, "config")) {
        if (post) { api_config_post(a, rq, rs); return; }
        sb_puts(&rs->body, "{\"ok\":true,\"config\":");
        cfg_to_json(&a->cfg, &rs->body);
        sb_printf(&rs->body, ",\"target_ok\":%d,\"target_error\":\"", a->target_ok);
        for (const char *s = a->target_err; *s; s++) if (*s != '"' && *s != '\\') sb_put(&rs->body, s, 1);
        sb_puts(&rs->body, "\",\"target\":");
        ae_target_to_json(&a->target, &rs->body);
        sb_puts(&rs->body, "}\n");
        return;
    }
    if (!strcmp(p, "raw")) {
        ISP_EXPOSURE_ATTR_S e;
        ISP_AE_ROUTE_EX_S x;
        ISP_AE_ROUTE_S r;
        ISP_EXP_INFO_S *q = calloc(1, sizeof *q);
        if (!q) { json_err(rs, 503, "oom"); return; }
        int r1 = a->be->get_exp(&e), r2 = a->be->get_route_ex(&x), r3 = a->be->get_route(&r), r4 = a->be->query(q);
        sb_printf(&rs->body, "{\"ok\":%s,\"rc\":[\"0x%x\",\"0x%x\",\"0x%x\",\"0x%x\"]", (r1 || r2) ? "false" : "true",
                  (unsigned)r1, (unsigned)r2, (unsigned)r3, (unsigned)r4);
        if (!r1) { sb_puts(&rs->body, ",\"ISP_EXPOSURE_ATTR_S\":"); ae_exp_to_json(&e, &rs->body); }
        if (!r2) { sb_puts(&rs->body, ",\"ISP_AE_ROUTE_EX_S\":"); ae_rex_to_json(&x, &rs->body); }
        if (!r3) { sb_puts(&rs->body, ",\"ISP_AE_ROUTE_S\":"); ae_route_to_json(&r, &rs->body); }
        if (!r4) { sb_puts(&rs->body, ",\"ISP_EXP_INFO_S\":"); ae_query_to_json(q, &rs->body); }
        sb_puts(&rs->body, "}\n");
        free(q);
        return;
    }
    if (!strcmp(p, "isp")) {         /* read-only: full guarded Get of every module */
        sb_puts(&rs->body, "{\"ok\":true");
        for (int m = 0; m < ISPM_N; m++) {
            ispm_t *s = &a->ispm[m];
            sb_printf(&rs->body, ",\"%s\":", isp_mod_name(m));
            if (s->avail != 0 && ispm_read(a, m) == 0) isp_struct_to_json(m, s->live, &rs->body);
            else {
                sb_puts(&rs->body, "{\"error\":\"");
                for (const char *e = s->err[0] ? s->err : "read failed"; *e; e++)
                    if (*e != '"' && *e != '\\' && (unsigned char)*e >= 0x20) sb_put(&rs->body, e, 1);
                sb_puts(&rs->body, "\"}");
            }
        }
        sb_puts(&rs->body, "}\n");
        return;
    }
    if (!strcmp(p, "hcg")) {         /* read-only: one fresh single-byte read of 0x3009 */
        if (post) { json_err(rs, 405, "GET only - switch with POST /api/config hcg=0|1|keep"); return; }
        unsigned v;
        int r = a->hcg_avail == 0 ? -1 : hcg_read(a, &v);
        sb_printf(&rs->body, "{\"ok\":%s,\"hcg\":", r == 0 ? "true" : "false");
        hcg_to_json(a, &rs->body);
        sb_puts(&rs->body, "}\n");
        if (r) rs->status = 503;
        return;
    }
    if (!strcmp(p, "ircut")) {       /* read-only: one read of GPIO7 */
        if (post) { json_err(rs, 405, "GET only - switch with POST /api/config ircut=day|night|keep"); return; }
        int r = ircut_read(a);
        sb_printf(&rs->body, "{\"ok\":%s,\"ircut\":", r == 0 ? "true" : "false");
        ircut_to_json(a, &rs->body);
        sb_puts(&rs->body, "}\n");
        if (r) rs->status = 503;
        return;
    }
    if (!strcmp(p, "nr3d")) {        /* read-only: one GetGrpAttr of VPSS group 0 */
        if (post) { json_err(rs, 405, "GET only - switch with POST /api/config nr3d=off|on|keep"); return; }
        int r = nr3d_read(a);
        sb_printf(&rs->body, "{\"ok\":%s,\"nr3d\":", r == 0 ? "true" : "false");
        nr3d_to_json(a, &rs->body);
        if (r == 0) {
            sb_puts(&rs->body, ",\"attr\":[");
            for (unsigned i = 0; i < VPSS_ATTR_WORDS; i++) sb_printf(&rs->body, "%s%u", i ? "," : "", a->nr3d_attr[i]);
            sb_puts(&rs->body, "]");
        }
        sb_puts(&rs->body, "}\n");
        if (r) rs->status = 503;
        return;
    }
    if (!strcmp(p, "orig")) {
        sb_printf(&rs->body, "{\"ok\":%s,\"source\":\"%s\",\"taken_at\":%ld,\"file\":\"%s\",\"file_valid\":%d,\"exp\":",
                  a->orig.valid ? "true" : "false", a->orig.source, a->orig.taken_at, a->cfg.orig_file, a->file_snap.valid);
        ae_exp_to_json(&a->orig.exp, &rs->body);
        sb_puts(&rs->body, ",\"route_ex\":");
        ae_rex_to_json(&a->orig.rex, &rs->body);
        sb_puts(&rs->body, ",\"route\":");
        ae_route_to_json(&a->orig.route, &rs->body);
        sb_puts(&rs->body, ",\"isp\":");
        isp_vals_to_json(&a->orig.isp, &rs->body);
        sb_puts(&rs->body, "}\n");
        return;
    }
    if (!strcmp(p, "restore")) {
        if (!post) { json_err(rs, 405, "use POST"); return; }
        int r = do_restore(a, "api restore", 0);
        a->cfg.enable = 0;
        a->enforcing = 0;
        rebuild_target(a);
        const char *ps = http_param(rq, "persist");
        int saved = ps && !strcmp(ps, "1") && !a->dry_run && cfg_save(&a->cfg, a->cfg_path) == 0;
        sb_printf(&rs->body, "{\"ok\":%s,\"enable\":0,\"saved\":%s}\n", r == 0 ? "true" : "false", saved ? "true" : "false");
        if (r) rs->status = 409;
        return;
    }
    if (!strcmp(p, "enable")) {
        if (!post) { json_err(rs, 405, "use POST"); return; }
        const char *on = http_param(rq, "on");
        if (!on || (strcmp(on, "0") && strcmp(on, "1"))) { json_err(rs, 400, "on=0|1 required"); return; }
        int r;
        if (!strcmp(on, "1")) {
            a->cfg.enable = 1;
            a->abi_tripped = 0;
            a->consecutive_fail = 0;
            for (int m = 0; m < ISPM_N; m++) if (a->ispm[m].avail == 0) { a->ispm[m].avail = -1; a->ispm[m].fails = 0; a->ispm[m].err[0] = 0; }
            if (a->hcg_avail == 0) { a->hcg_avail = -1; a->hcg_fails = 0; a->hcg_err[0] = 0; }
            if (a->ircut_avail == 0) { a->ircut_avail = -1; a->ircut_err[0] = 0; }
            if (a->nr3d_avail == 0) { a->nr3d_avail = -1; a->nr3d_rd_fails = a->nr3d_wr_fails = 0; a->nr3d_err[0] = 0; }
            if (rebuild_target(a)) { json_err(rs, 400, a->target_err); return; }
            a->enforcing = 1;
            a->guard_active = 0;
            r = enforce(a, "api enable");
            if (hcg_sync(a, "api enable") && !r) r = -1;
            if (ircut_sync(a, "api enable") && !r) r = -1;
            if (nr3d_sync(a, "api enable") && !r) r = -1;
        } else {
            r = do_restore(a, "api enable=0", 0);
            a->cfg.enable = 0;
            a->enforcing = 0;
            rebuild_target(a);
        }
        const char *ps = http_param(rq, "persist");
        int saved = ps && !strcmp(ps, "1") && !a->dry_run && cfg_save(&a->cfg, a->cfg_path) == 0;
        sb_printf(&rs->body, "{\"ok\":%s,\"enable\":%ld,\"saved\":%s}\n", r == 0 ? "true" : "false", a->cfg.enable, saved ? "true" : "false");
        return;
    }
    json_err(rs, 404, "unknown endpoint");
}


/* ------------------------------------------------------------------ */
static void usage(void)
{
    printf("aetuner %s - IMX385 exposure override (Hi3519V101 V1.0.4.0)\n"
           "usage: aetuner [-c conf] [-p port] [--backend mpi|vreg|mock] [--once [--restore]] [--dry-run]\n"
           "               [--set key=value]... [--no-wait] [--lock file] [-l logfile] [-v] [--print-config]\n"
           "  -c FILE        config (default /app/config/aetuner.conf; missing file = defaults)\n"
           "  -p PORT        HTTP port (overrides http_port; 0 disables)\n"
           "  --backend B    %s(default mpi when available)\n"
           "  --once         apply once and exit (no daemon, no HTTP); with --restore: write snapshot back\n"
           "  --dry-run      print what would be written, never Set\n"
           "  --set k=v      override a config key (repeatable)\n"
           "  --no-wait      skip the ISP-ready wait and settle delay\n"
           "  --print-config print the effective configuration and exit\n"
           "  --http M P [B] local API client: method, path, optional form body (ctl_socket first, then\n"
           "                 TCP via http_bind / interface addresses / 127.0.0.1; 2 s timeouts)\n"
           "  --nolock       test only: do not take the single-instance lock\n"
           "HCG: --set hcg=1 switches the IMX385 to high conversion gain (0x3009 bit 4 over I2C, read back);\n"
           "     hcg=keep / enable=0 / exit switch back what aetuner switched on.  GET /api/hcg reads 0x3009.\n"
           "IR-CUT: --set ircut=night|day switches the filter (GPIO7_7 via /dev/mem, one write);\n"
           "     ircut=keep / enable=0 / exit switch a night set by aetuner back to day.  GET /api/ircut reads the pin.\n"
           "3DNR: --set nr3d=off|on switches the VPSS 3DNR (group 0 bNrEn via /dev/vpss, read back);\n"
           "     nr3d=keep / enable=0 / exit switch a 3DNR that aetuner switched off back on.  GET /api/nr3d reads it.\n"
           "exit codes: 0 ok, 1 runtime error, 2 backend/ISP unavailable, 3 config error, 4 ABI tripwire, 5 already running\n",
           AE_VERSION, backend_list());
}

int main(int argc, char **argv)
{
    static app_t A;
    app_t *a = &A;
    memset(a, 0, sizeof *a);
    for (int m = 0; m < ISPM_N; m++) a->ispm[m].avail = -1;
    a->hcg_avail = -1;
    a->hcg_reg = -1;
    a->hcg_state = -1;
    a->ircut_avail = -1;
    a->ircut_night = -1;
    a->ircut_data = a->ircut_dir = -1;
    a->nr3d_avail = -1;
    a->nr3d_on = -1;
    a->nr3d_state = -1;
    a->start_ms = now_ms();
    strcpy(a->cfg_path, "/app/config/aetuner.conf");
    strcpy(a->lock_path, access("/mnt/ram", W_OK) == 0 ? "/mnt/ram/aetuner.lock" : "/tmp/aetuner.lock");
    const char *be_name = NULL, *log_over = NULL;
    long port_over = -1;
    int print_cfg = 0, nolock = 0;
    const char *hm = NULL, *hp = NULL, *hb = NULL;
    char *sets[64];
    int nsets = 0;

    for (int i = 1; i < argc; i++) {
        const char *s = argv[i];
#define NEXT() (i + 1 < argc ? argv[++i] : (usage(), exit(EXIT_CONFIG), (char *)0))
        if (!strcmp(s, "-c")) strlcpy_s(a->cfg_path, NEXT(), sizeof a->cfg_path);
        else if (!strcmp(s, "-p")) { long v; if (parse_long(NEXT(), &v) || v < 0 || v > 65535) { fprintf(stderr, "bad -p\n"); return EXIT_CONFIG; } port_over = v; }
        else if (!strcmp(s, "--backend")) be_name = NEXT();
        else if (!strcmp(s, "--once")) a->once = 1;
        else if (!strcmp(s, "--restore")) a->restore = 1;
        else if (!strcmp(s, "--dry-run")) a->dry_run = 1;
        else if (!strcmp(s, "--no-wait")) a->no_wait = 1;
        else if (!strcmp(s, "--lock")) strlcpy_s(a->lock_path, NEXT(), sizeof a->lock_path);
        else if (!strcmp(s, "-l")) log_over = NEXT();
        else if (!strcmp(s, "-v")) a->verbose++;
        else if (!strcmp(s, "--print-config")) print_cfg = 1;
        else if (!strcmp(s, "--nolock")) nolock = 1;
        else if (!strcmp(s, "--http")) {
            hm = NEXT(); hp = NEXT();
            if (i + 1 < argc && argv[i + 1][0] != '-') hb = argv[++i];
        }
        else if (!strcmp(s, "--set")) { if (nsets < 64) sets[nsets++] = NEXT(); else NEXT(); }
        else if (!strcmp(s, "-h") || !strcmp(s, "--help")) { usage(); return 0; }
        else if (!strcmp(s, "--version")) { printf("aetuner %s (backends: %s)\n", AE_VERSION, backend_list()); return 0; }
        else { fprintf(stderr, "unknown argument '%s'\n", s); usage(); return EXIT_CONFIG; }
    }
    if (a->restore && !a->once) { fprintf(stderr, "--restore requires --once (daemon: POST /api/restore or SIGTERM)\n"); return EXIT_CONFIG; }

    char err[256];
    cfg_defaults(&a->cfg);
    int lr = cfg_load(&a->cfg, a->cfg_path, err, sizeof err);
    if (lr < 0) { fprintf(stderr, "config error: %s\n", err); return EXIT_CONFIG; }
    for (int i = 0; i < nsets; i++) {
        char *eq = strchr(sets[i], '=');
        if (!eq) { fprintf(stderr, "--set needs key=value\n"); return EXIT_CONFIG; }
        *eq = 0;
        if (cfg_set(&a->cfg, sets[i], eq + 1, err, sizeof err)) { fprintf(stderr, "--set: %s\n", err); return EXIT_CONFIG; }
    }
    if (port_over >= 0) a->cfg.http_port = port_over;
    if (cfg_validate(&a->cfg, err, sizeof err)) { fprintf(stderr, "config error: %s\n", err); return EXIT_CONFIG; }
    a->boot_cfg = a->cfg;
    if (log_over) strlcpy_s(a->boot_cfg.log_file, log_over, sizeof a->boot_cfg.log_file);
    if (hm) return http_client(a->cfg.ctl_socket, a->cfg.http_bind, a->cfg.http_port ? (int)a->cfg.http_port : 8899, hm, hp, hb,
                               a->cfg.http_token[0] ? a->cfg.http_token : NULL);
    if (print_cfg) {
        sbuf_t b; sb_init(&b); cfg_to_text(&a->cfg, &b); fputs(b.p ? b.p : "", stdout); sb_free(&b); return 0;
    }
    log_init(log_over ? log_over : a->cfg.log_file, a->verbose, 256 * 1024);
    LOGI("aetuner %s starting (pid %d, config %s%s, mode %s%s)", AE_VERSION, (int)getpid(), a->cfg_path,
         lr == 1 ? " [missing: defaults]" : "", a->once ? (a->restore ? "once-restore" : "once") : "daemon",
         a->dry_run ? ", dry-run" : "");

    if (!be_name) be_name =
#ifndef AE_NO_MPI
        "mpi";
#else
        "mock";
#endif
    a->be = backend_by_name(be_name);
    if (!a->be) { LOGE("unknown backend '%s' (available: %s)", be_name, backend_list()); return EXIT_CONFIG; }
#ifndef AE_NO_MOCK
    mock_configure((int)a->cfg.mock_revert_s, 1, (int)a->cfg.mock_race);
#endif
    a->hcg_bus = (int)a->cfg.hcg_i2c_bus;
    a->hcg_addr = (int)a->cfg.hcg_i2c_addr;
    sns_i2c_setup(a->hcg_bus, a->hcg_addr);
    a->sio = &sns_io_i2c;
    a->iio = &ircut_io_devmem;
    a->vio = &vpss_io_dev;
#ifndef AE_NO_MOCK
    if (!strcmp(a->be->name, "mock")) { a->sio = &sns_io_mock; a->iio = &ircut_io_mock; a->vio = &vpss_io_mock; }   /* emulated devices */
#endif

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_sig;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sa.sa_handler = on_fpe;
    sigaction(SIGFPE, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    if (!nolock && take_lock(a)) return EXIT_LOCKED;
    if (a->be->open()) { LOGE("backend '%s' cannot be opened - exiting", a->be->name); return EXIT_BACKEND; }
    if (wait_isp_ready(a)) return g_quit ? 0 : EXIT_BACKEND;
    if (!a->once && !a->no_wait && strcmp(a->be->name, "mock") && a->cfg.settle_delay_s > 0) {
        LOGI("settle %ld s (let robcat finish its own setup)", a->cfg.settle_delay_s);
        if (sleep_interruptible(a->cfg.settle_delay_s * 1000)) return 0;
    }

    /* ---- baseline ----
     * live    : what the AE runs now (may still contain aetuner's own values: kill -9,
     *           or robcat's stale Set re-wrote them after the last restore)
     * state   : tmpfs, this boot: robcat baseline + every value aetuner wrote
     * file    : orig_file, factory snapshot (first run ever)                       */
    ae_snapshot_t live;
    int rr = read_live(a, &live);
    if (rr) return rr;
    if (file_exists(a->cfg.orig_file)) {
        if (ae_snapshot_load(&a->file_snap, a->cfg.orig_file, err, sizeof err)) LOGW("ignoring snapshot file: %s", err);
    }
    int sl = 1;
    if (a->cfg.state_file[0]) {
        sl = ae_state_load(a->cfg.state_file, &a->state_bl, &a->hist, err, sizeof err);
        if (sl < 0) { LOGW("ignoring state file %s: %s", a->cfg.state_file, err); memset(&a->hist, 0, sizeof a->hist); memset(&a->state_bl, 0, sizeof a->state_bl); }
        else if (sl == 0) LOGI("state %s: baseline %s, history of earlier aetuner writes loaded", a->cfg.state_file, a->state_bl.valid ? "valid" : "none");
    }
    const ae_snapshot_t *ref = a->state_bl.valid ? &a->state_bl : (a->file_snap.valid ? &a->file_snap : NULL);
    if (a->restore) {
        if (ref) a->orig = *ref;                                         /* save_state() keeps the baseline */
        int was_on = a->hist.hcg_on;                                     /* state file: aetuner had switched HCG on */
        int hr = was_on ? hcg_set(a, 0, "restore") : 0;
        if (was_on) printf("HCG: %s\n", hr ? a->hcg_err : a->dry_run ? "dry-run" : "switched back to LCG (0x3009 read back ok)");
        if (a->hist.ircut_night) {                                       /* state file: aetuner had switched IR-CUT to night */
            int ir = ircut_set(a, 0, "restore");
            printf("IR-CUT: %s\n", ir ? a->ircut_err : a->dry_run ? "dry-run" : "switched back to day (GPIO7_7 = 1)");
            if (ir) hr = -1;
        }
        if (a->hist.nr3d_off) {                                          /* state file: aetuner had switched 3DNR off */
            int nr = nr3d_set(a, 1, "restore");
            printf("3DNR: %s\n", nr ? a->nr3d_err : a->dry_run ? "dry-run" : "switched back on (bNrEn = 1, read back ok)");
            if (nr) hr = -1;
        }
        if (!ref) { LOGE("--restore: no baseline (state %s / snapshot %s)", a->cfg.state_file, a->cfg.orig_file); return EXIT_RUNTIME; }
        a->orig = *ref;
        ae_target_restore(&a->orig, RESTORE_STATIC, 1, IF_ALL, &a->target);
        a->target_ok = 1;
        a->cfg.enable = 0;
        int r = hold(a, "restore");
        printf("RESULT: %s restore from %s%s%s\n", r == 0 && !hr ? "OK" : "FAIL", ref == &a->state_bl ? a->cfg.state_file : a->cfg.orig_file,
               a->hold_rewrites ? " (robcat reverted it, re-written)" : "", hr ? " HCG / IR-CUT / 3DNR not restored" : "");
        return r == 0 && !hr ? 0 : EXIT_RUNTIME;
    }
    {
        char desc[400];
        int nc = ae_resolve_baseline(&live, ref, &a->hist, &a->orig, desc, sizeof desc);
        if (nc) LOGW("live values still contain aetuner's earlier writes - baseline corrected from %s: %s",
                     ref == &a->state_bl ? "state" : "snapshot file", desc);
        /* those fields hold our own values (kill -9): restore them, and a field the config
         * leaves to keep goes back to robcat's value (ae_build_target_ex) */
        for (unsigned b = 1; b & TF_ALL; b <<= 1)
            if (ae_field_get(&live.exp, b) != ae_field_get(&a->orig.exp, b)) a->touched_mask |= b;
    }
    if (sl != 0 && a->file_snap.valid) {
        /* no history of our own writes: only report where robcat's live values differ from the file */
        char d[400] = "";
        size_t o = 0;
        for (unsigned b = 1; b & TF_ALL; b <<= 1) {
            HI_U32 lv = ae_field_get(&live.exp, b), fv = ae_field_get(&a->file_snap.exp, b);
            if (lv != fv && o + 40 < sizeof d) o += (size_t)snprintf(d + o, sizeof d - o, "%s%s %u (file %u)", o ? ", " : "", ae_field_name(b), lv, fv);
        }
        if (ae_route_diff(&live.rex, &a->file_snap.rex) && o + 20 < sizeof d) snprintf(d + o, sizeof d - o, "%sroute_ex", o ? ", " : "");
        if (d[0]) LOGI("no state file: live differs from %s in: %s (taking live as robcat's)", a->cfg.orig_file, d);
    }
    if (!a->hist.nr && sl != 0 && a->file_snap.valid) {
        /* no history (first start after boot or state lost): if the live values look
         * exactly like our target, the live snapshot is not robcat's - use the file */
        ae_target_t probe;
        if (ae_build_target(&a->cfg, &a->file_snap, current_fps(a), a->l500, &probe, err, sizeof err) == 0 &&
            probe.mask && ae_exp_diff(&live.exp, &probe, NULL, 0) == 0) {
            LOGW("live values already match the target - restore source = %s (taken %ld)", a->cfg.orig_file, a->file_snap.taken_at);
            a->orig = a->file_snap;
        }
    }
    if (!a->file_snap.valid && !a->dry_run) {
        if (ae_snapshot_save(&a->orig, a->cfg.orig_file, a->be->name) == 0) LOGI("snapshot written to %s", a->cfg.orig_file);
        else LOGW("could not write snapshot %s (%s)", a->cfg.orig_file, strerror(errno));
    }
    save_state(a);
    {
        char rs[600];
        ae_route_to_str(&a->orig.rex, rs, sizeof rs);
        const ISP_AE_ATTR_S *o = &a->orig.exp.stAuto;
        LOGI("robcat baseline (%s): exp %u..%u us, again<=%u dgain<=%u ispdgain<=%u sysgain<=%u, ae_mode=%u, "
             "antiflicker=%u/%uHz/mode%u, comp=%u, route_ex_valid=%u, route_ex=%s",
             a->orig.source, o->stExpTimeRange.u32Min, o->stExpTimeRange.u32Max, o->stAGainRange.u32Max,
             o->stDGainRange.u32Max, o->stISPDGainRange.u32Max, o->stSysGainRange.u32Max, o->enAEMode,
             o->stAntiflicker.bEnable, o->stAntiflicker.u8Frequency, o->stAntiflicker.enMode, o->u8Compensation,
             a->orig.exp.bAERouteExValid, rs);
    }

    if (rebuild_target(a) && (a->once || a->cfg.enable)) {
        if (a->once) { printf("RESULT: FAIL target: %s\n", a->target_err); return EXIT_CONFIG; }
    }
    a->enforcing = a->cfg.enable != 0;

    if (a->once) {
        if (!a->cfg.enable) { printf("RESULT: OK enable=0, nothing to do\n"); return 0; }
        int r = hold(a, "once");
        int hr = hcg_sync(a, "once");
        int ir = ircut_sync(a, "once");
        int nr = nr3d_sync(a, "once");
        if (r == 0 && !a->dry_run) { check_effective(a, 1); check_manual(a, 1); }
        char rs[600];
        ae_route_to_str(&a->target.route, rs, sizeof rs);
        int isp_bad = 0;
        for (int m = 0; m < ISPM_N; m++) if ((a->target.isp.mask & isp_mod_fields(m)) && a->ispm[m].avail == 0) isp_bad++;
        printf("RESULT: %s exp_max=%u (AE limit %u, measured %u) route=%s%s%s%s\n", r ? "FAIL" : isp_bad || hr || ir || nr ? "PARTIAL" : "OK", a->target.exp_max,
               a->target.exp_eff, a->eff_actual, a->target.route_ctl ? rs : "-", a->target.note[0] ? " note: " : "", a->target.note,
               a->eff_state == 2 ? " WARNING: shutter limit not reached" : "");
        if (a->man_state) printf("MANUAL: %s\n", a->man_msg);
        for (int m = 0; m < ISPM_N; m++)
            if ((a->target.isp.mask & isp_mod_fields(m)) && a->ispm[m].avail == 0) printf("ISP: %s not applied: %s\n", isp_mod_name(m), a->ispm[m].err);
        if (hcg_wanted(a) >= 0) {
            if (hr) printf("HCG: not applied: %s\n", a->hcg_err);
            else if (a->dry_run) printf("HCG: dry-run, 0x3009 = 0x%02x now\n", (unsigned)a->hcg_reg);
            else printf("HCG: %s, 0x3009 = 0x%02x (read back)\n", hcg_wanted(a) ? "on" : "off", (unsigned)a->hcg_reg);
        }
        if (ircut_wanted(a) >= 0) {
            if (ir) printf("IR-CUT: not applied: %s\n", a->ircut_err);
            else if (a->dry_run) printf("IR-CUT: dry-run, GPIO7_7 = %d now\n", !a->ircut_night);
            else printf("IR-CUT: %s, GPIO7_7 = %d\n", ircut_wanted(a) ? "night" : "day", !ircut_wanted(a));
        }
        if (nr3d_wanted(a) >= 0) {
            if (nr) printf("3DNR: not applied: %s\n", a->nr3d_err);
            else if (a->dry_run) printf("3DNR: dry-run, bNrEn = %d now\n", a->nr3d_on);
            else printf("3DNR: %s, VPSS group %d bNrEn = %d (read back)\n", nr3d_wanted(a) ? "on" : "off", VPSS_NR_GRP, a->nr3d_on);
        }
        if ((isp_bad || hr || ir || nr) && !r) r = 1;
        return r == 0 ? 0 : EXIT_RUNTIME;
    }

    /* ---- daemon ---- */
    int lfd[2] = { -1, -1 };
    if (a->cfg.http_port) {
        lfd[0] = http_listen(a->cfg.http_bind, (int)a->cfg.http_port);
        if (lfd[0] < 0) LOGE("HTTP: cannot listen on %s:%ld (%s) - continuing without TCP API", a->cfg.http_bind, a->cfg.http_port, strerror(errno));
        else LOGI("HTTP API on %s:%ld", a->cfg.http_bind, a->cfg.http_port);
    }
    if (a->cfg.ctl_socket[0]) {
        lfd[1] = http_listen_unix(a->cfg.ctl_socket);
        if (lfd[1] < 0) LOGW("control socket %s: %s", a->cfg.ctl_socket, strerror(errno));
        else LOGI("control socket %s (aetuner --http works with lo down)", a->cfg.ctl_socket);
    }
    if (a->cfg.enable) enforce(a, "initial apply");
    hcg_sync(a, "initial apply");
    ircut_sync(a, "initial apply");
    nr3d_sync(a, "initial apply");
    long long next = now_ms() + a->cfg.watch_interval_ms;
    while (!g_quit) {
        if (g_reload) {
            g_reload = 0;
            ae_cfg_t nc;
            cfg_defaults(&nc);
            if (cfg_load(&nc, a->cfg_path, err, sizeof err) < 0) LOGE("SIGHUP reload failed: %s", err);
            else {
                int was = (int)a->cfg.enable;
                a->cfg = nc;
                if (port_over >= 0) a->cfg.http_port = port_over;
                LOGI("config reloaded");
                if (was && !a->cfg.enable) { a->cfg.enable = 1; do_restore(a, "reload enable=0", 0); a->cfg.enable = 0; }
                if (a->cfg.enable) a->guard_active = 0;
#ifndef AE_NO_MOCK
                mock_configure((int)a->cfg.mock_revert_s, 1, (int)a->cfg.mock_race);
#endif
                rebuild_target(a);
                a->enforcing = a->cfg.enable != 0;
                hcg_sync(a, "reload");
                ircut_sync(a, "reload");
                nr3d_sync(a, "reload");
            }
        }
        fd_set rf;
        FD_ZERO(&rf);
        int maxfd = -1;
        http_fdset(lfd, 2, &rf, &maxfd);
        long long now = now_ms();
        int fast = a->guard_active || now < a->fast_until;
        if (fast && next > now + 200) next = now + 200;
        long long wait = next - now;
        if (a->be->tick && wait > 200) wait = 200;
        if (wait < 0) wait = 0;
        struct timeval tv = { (long)(wait / 1000), (long)(wait % 1000) * 1000 };
        int n = select(maxfd + 1, &rf, NULL, NULL, &tv);
        if (n < 0 && errno != EINTR) { LOGE("select: %s", strerror(errno)); sleep_interruptible(100); }
        if (n > 0) http_process(lfd, 2, &rf, http_handler, a);
        else { FD_ZERO(&rf); http_process(lfd, 2, &rf, http_handler, a); }  /* expire idle connections */
        now = now_ms();
        if (a->be->tick) a->be->tick(now);
        if (now >= next) {
            next = now + a->cfg.watch_interval_ms;
            if (a->guard_active && !a->cfg.enable) {
                guard_step(a);
            } else if (a->cfg.enable && a->enforcing && !a->abi_tripped) {
                enforce(a, a->last_pass_changed || now < a->fast_until ? "hold" : "watch");
                if (a->eff_check_at && now >= a->eff_check_at && a->consecutive_fail == 0) { a->eff_check_at = 0; check_effective(a, 1); }
                if (a->man_check_at && now >= a->man_check_at && a->consecutive_fail == 0) { a->man_check_at = now + 5000; check_manual(a, 0); }
                if (a->consecutive_fail >= 5) {
                    LOGE("5 consecutive failures - enforcement paused (POST /api/enable?on=1 to resume)");
                    a->enforcing = 0;
                }
            } else if (a->have_last == 0 || (now / 1000) % 10 == 0) {
                ISP_EXPOSURE_ATTR_S e;
                if (a->be->get_exp(&e) == 0) { a->last_exp = e; a->have_last = 1; }
            }
            if (a->cfg.hcg_check_s > 0 && a->hcg_avail == 1 && now >= a->hcg_next && hcg_wanted(a) >= 0) hcg_sync(a, "check");
            if (a->cfg.nr3d_check_s > 0 && !a->dry_run && a->nr3d_avail == 1 && now >= a->nr3d_next && nr3d_wanted(a) >= 0) nr3d_sync(a, "check");
        }
    }
    LOGI("signal received - exiting");
    if (a->cfg.restore_on_exit && !a->dry_run) {
        if (a->guard_active) {   /* an API restore is still being guarded: finish it synchronously */
            a->target = a->guard_target; a->target_ok = 1; a->guard_active = 0;
            int en = a->cfg.enable; a->cfg.enable = 0; a->applied_once = 0;
            hold(a, "exit (restore guard)");
            a->cfg.enable = en;
            if (a->hist.hcg_on || a->hcg_state == 1) hcg_set(a, 0, "exit");
            if (a->hist.ircut_night) ircut_set(a, 0, "exit");
            if (a->hist.nr3d_off || a->nr3d_state == 0) nr3d_set(a, 1, "exit");
        } else do_restore(a, "exit", 1);
    }
    http_close_all(lfd, 2);
    if (lfd[1] >= 0) unlink(a->cfg.ctl_socket);
    LOGI("bye (overwrites seen: %ld, sets: %ld, set failures: %ld, hold rewrites: %ld, HCG writes: %ld%s, IR-CUT writes: %ld%s, "
         "3DNR writes: %ld%s)", a->overwrite_count, a->set_count, a->set_fail, a->hold_rewrites, a->hcg_sets, a->hist.hcg_on ? ", HCG left ON" : "",
         a->ircut_sets, a->hist.ircut_night ? ", IR-CUT left at night" : "", a->nr3d_sets, a->hist.nr3d_off ? ", 3DNR left OFF" : "");
    return 0;
}
