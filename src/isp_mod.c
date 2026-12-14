/* isp_mod.c - ISP module field table, MPI-equivalent checks, guarded Get, JSON */
#include "isp_mod.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>

#define ERR(...) do { if (err && n) snprintf(err, n, __VA_ARGS__); return -1; } while (0)

static const struct { const char *name, *get, *set; size_t size; } MODS[ISPM_N] = {
    { "nr",            "HI_MPI_ISP_GetNRAttr",           "HI_MPI_ISP_SetNRAttr",           sizeof(ISP_NR_ATTR_S) },
    { "dp",            "HI_MPI_ISP_GetDPAttr",           "HI_MPI_ISP_SetDPAttr",           sizeof(ISP_DP_ATTR_S) },
    { "yuv_sharpen",   "HI_MPI_ISP_GetYuvSharpenAttr",   "HI_MPI_ISP_SetYuvSharpenAttr",   sizeof(ISP_YUV_SHARPEN_ATTR_S) },
    { "bayer_sharpen", "HI_MPI_ISP_GetBayerSharpenAttr", "HI_MPI_ISP_SetBayerSharpenAttr", sizeof(ISP_BAYER_SHARPEN_ATTR_S) },
};

static const struct { const char *name; int mod; size_t off, size; } FLD[IF_N] = {
    [IF_NR_EN]      = { "nr_enable",           ISPM_NR,   offsetof(ISP_NR_ATTR_S, bEnable), 4 },
    [IF_NR_OP]      = { "nr_op",               ISPM_NR,   offsetof(ISP_NR_ATTR_S, enOpType), 4 },
    [IF_NR_THRESH]  = { "nr_thresh",           ISPM_NR,   offsetof(ISP_NR_ATTR_S, stManual.u8Thresh), 1 },
    [IF_DP_DYN_EN]  = { "dpc_dynamic",         ISPM_DP,   offsetof(ISP_DP_ATTR_S, stDynamicAttr.bEnable), 4 },
    [IF_YS_EN]      = { "sharpen_enable",      ISPM_YSHP, offsetof(ISP_YUV_SHARPEN_ATTR_S, bEnable), 4 },
    [IF_YS_OP]      = { "sharpen_op",          ISPM_YSHP, offsetof(ISP_YUV_SHARPEN_ATTR_S, enOpType), 4 },
    [IF_YS_TEXTURE] = { "sharpen_texture",     ISPM_YSHP, offsetof(ISP_YUV_SHARPEN_ATTR_S, stManual.u8TextureSt), 1 },
    [IF_YS_EDGE]    = { "sharpen_edge",        ISPM_YSHP, offsetof(ISP_YUV_SHARPEN_ATTR_S, stManual.u8EdgeSt), 1 },
    [IF_BS_EN]      = { "bayer_sharpen_enable", ISPM_BSHP, offsetof(ISP_BAYER_SHARPEN_ATTR_S, bEnable), 4 },
};

const char *isp_mod_name(int m) { return (m >= 0 && m < ISPM_N) ? MODS[m].name : "?"; }
const char *isp_mod_mpi(int m, int set) { return (m >= 0 && m < ISPM_N) ? (set ? MODS[m].set : MODS[m].get) : "?"; }
size_t isp_mod_size(int m) { return (m >= 0 && m < ISPM_N) ? MODS[m].size : 0; }
const char *isp_field_name(int f) { return (f >= 0 && f < IF_N) ? FLD[f].name : "?"; }
int isp_field_mod(int f) { return (f >= 0 && f < IF_N) ? FLD[f].mod : -1; }

unsigned isp_mod_fields(int m)
{
    unsigned b = 0;
    for (int f = 0; f < IF_N; f++) if (FLD[f].mod == m) b |= IF_BIT(f);
    return b;
}

int isp_field_by_name(const char *name)
{
    for (int f = 0; f < IF_N; f++) if (!strcmp(FLD[f].name, name)) return f;
    return -1;
}

HI_U32 isp_field_get(int f, const void *s)
{
    const unsigned char *p = (const unsigned char *)s + FLD[f].off;
    if (FLD[f].size == 1) return p[0];
    HI_U32 v;
    memcpy(&v, p, 4);
    return v;
}

void isp_field_set(int f, void *s, HI_U32 v)
{
    unsigned char *p = (unsigned char *)s + FLD[f].off;
    if (FLD[f].size == 1) p[0] = (unsigned char)v;
    else memcpy(p, &v, 4);
}

/* ------------------------------------------------------------------------ */
int isp_validate(int m, const void *s, char *err, size_t n)
{
    switch (m) {
    case ISPM_NR: {
        const ISP_NR_ATTR_S *a = s;
        if ((HI_U32)a->bEnable > 1) ERR("NR bEnable must be 0/1");
        if ((HI_U32)a->enOpType > 1) ERR("Invalid NR type %u!", (unsigned)a->enOpType);
        return 0;
    }
    case ISPM_DP: {
        const ISP_DP_ATTR_S *a = s;
        const ISP_DP_DYNAMIC_ATTR_S *d = &a->stDynamicAttr;
        const ISP_DP_STATIC_ATTR_S *t = &a->stStaticAttr;
        if ((HI_U32)d->bEnable > 1 || (HI_U32)t->bEnable > 1 || (HI_U32)t->bShow > 1) ERR("DP bEnable/bShow must be 0/1");
        if (d->u16Slope > 0xFFF) ERR("DynamicAttr u16Slope should be less than 0xFFF!");
        if (d->u16Thresh > 0xFFF) ERR("DynamicAttr u16Thresh should be less than 0xFFF!");
        if (d->u16LineThresh > 0xFFF) ERR("DynamicAttr u16LineThresh should be less than 0xFFF!");
        if (d->u16HpThresh > 0xFFF) ERR("DynamicAttr u16HpThresh should be less than 0xFFF!");
        if (t->u16BrightCount > STATIC_DP_COUNT_MAX) ERR("StaticAttr u16BrightCount should be less than STATIC_DP_COUNT_MAX!");
        if (t->u16DarkCount > STATIC_DP_COUNT_MAX) ERR("StaticAttr u16DarkCount should be less than STATIC_DP_COUNT_MAX!");
        if ((unsigned)t->u16BrightCount + t->u16DarkCount > STATIC_DP_COUNT_MAX) ERR("merged DP table larger than STATIC_DP_COUNT_MAX");
        for (int i = 0; i < STATIC_DP_COUNT_MAX; i++)
            if (t->au32BrightTable[i] > 0x3FFFFFF || t->au32DarkTable[i] > 0x3FFFFFF) ERR("au32DarkTable and au32BrightTable should be less than 0x3FFFFFF!");
        return 0;
    }
    case ISPM_YSHP: {
        const ISP_YUV_SHARPEN_ATTR_S *a = s;
        if ((HI_U32)a->bEnable > 1 || (HI_U32)a->stManual.bEnLowLumaShoot > 1) ERR("YUV sharpen bEnable/bEnLowLumaShoot must be 0/1");
        for (int i = 0; i < ISP_AUTO_STENGTH_NUM; i++) {
            if ((HI_U32)a->stAuto.abEnLowLumaShoot[i] > 1) ERR("YUV sharpen abEnLowLumaShoot[%d] must be 0/1", i);
            if (a->stAuto.au8JagCtrl[i] > 0x3F) ERR("Invalid Yuv Sharpen value:%u!", a->stAuto.au8JagCtrl[i]);
        }
        if (a->stManual.u8JagCtrl > 0x3F) ERR("Invalid Yuv Sharpen value:%u!", a->stManual.u8JagCtrl);
        if ((HI_U32)a->enOpType > 1) ERR("Invalid Sharpen Type %u!", (unsigned)a->enOpType);
        return 0;
    }
    case ISPM_BSHP: {
        const ISP_BAYER_SHARPEN_ATTR_S *a = s;
        if ((HI_U32)a->bEnable > 1) ERR("Bayer sharpen bEnable must be 0/1");
        for (int i = 0; i < ISP_AUTO_STENGTH_NUM; i++)
            if (a->stAuto.astShp[i].u16LumaThd > 0xFFF) ERR("Invalid Sharpen value:%u!", a->stAuto.astShp[i].u16LumaThd);
        if (a->stManual.stShp.u16LumaThd > 0xFFF) ERR("Invalid Sharpen value:%u!", a->stManual.stShp.u16LumaThd);
        if ((HI_U32)a->enOpType > 1) ERR("Invalid Sharpen OP Type %u!", (unsigned)a->enOpType);
        if ((HI_U32)a->enShpAlgSel > 1) ERR("Invalid Sharpen Alg Type %u!", (unsigned)a->enShpAlgSel);
        return 0;
    }
    }
    ERR("bad module %d", m);
}

/* ------------------------------------------------------------------------ */
#define TSET(f, val) do { t->mask |= IF_BIT(f); t->v[f] = (HI_U32)(val); } while (0)

void isp_build_target(const ae_cfg_t *c, isp_target_t *t)
{
    memset(t, 0, sizeof *t);
    if (c->nr_enable != CFG_KEEP) TSET(IF_NR_EN, c->nr_enable);
    if (c->nr_thresh >= 0) { TSET(IF_NR_OP, OP_TYPE_MANUAL); TSET(IF_NR_THRESH, c->nr_thresh); }
    else if (c->nr_thresh == CFG_AUTO) TSET(IF_NR_OP, OP_TYPE_AUTO);
    if (c->dpc_dynamic != CFG_KEEP) TSET(IF_DP_DYN_EN, c->dpc_dynamic);
    if (c->sharpen_enable != CFG_KEEP) TSET(IF_YS_EN, c->sharpen_enable);
    if (c->sharpen_texture >= 0 || c->sharpen_edge >= 0) {
        TSET(IF_YS_OP, OP_TYPE_MANUAL);
        if (c->sharpen_texture >= 0) TSET(IF_YS_TEXTURE, c->sharpen_texture);
        if (c->sharpen_edge >= 0) TSET(IF_YS_EDGE, c->sharpen_edge);
    } else if (c->sharpen_texture == CFG_AUTO || c->sharpen_edge == CFG_AUTO) TSET(IF_YS_OP, OP_TYPE_AUTO);
    if (c->bayer_sharpen_enable != CFG_KEEP) TSET(IF_BS_EN, c->bayer_sharpen_enable);
}

void isp_apply(int m, void *s, const isp_target_t *t)
{
    for (int f = 0; f < IF_N; f++)
        if (FLD[f].mod == m && (t->mask & IF_BIT(f))) isp_field_set(f, s, t->v[f]);
}

int isp_diff(int m, const void *s, const isp_target_t *t, char *desc, size_t n)
{
    int cnt = 0;
    size_t o = 0;
    if (desc && n) desc[0] = 0;
    for (int f = 0; f < IF_N; f++) {
        if (FLD[f].mod != m || !(t->mask & IF_BIT(f))) continue;
        HI_U32 cur = isp_field_get(f, s);
        if (cur == t->v[f]) continue;
        cnt++;
        if (desc && o + 1 < n) {
            int w = snprintf(desc + o, n - o, "%s%s %u->%u", o ? ", " : "", FLD[f].name, cur, t->v[f]);
            if (w > 0) o += (size_t)w;
        }
    }
    return cnt;
}

/* ------------------------------------------------------------------------ */
int isp_get_guarded(isp_get_fn get, int m, void *out, int probe, char *err, size_t n)
{
    static const unsigned char pat[2] = { 0xA5, 0x5A };
    size_t sz = isp_mod_size(m);
    unsigned char *buf[2] = { NULL, NULL };
    int passes = probe ? 2 : 1, ret = 0;
    if (!get) { if (err && n) snprintf(err, n, "backend has no ISP module access"); return ISP_E_NOSYS; }
    for (int p = 0; p < passes; p++) {
        buf[p] = malloc(sz + ISP_GUARD);
        if (!buf[p]) { ret = -12; if (err && n) snprintf(err, n, "out of memory"); goto out; }
        memset(buf[p], pat[p], sz + ISP_GUARD);
        int r = get(m, buf[p]);
        if (r) { ret = r; if (err && n) snprintf(err, n, "%s failed: 0x%x", isp_mod_mpi(m, 0), (unsigned)r); goto out; }
        for (size_t i = sz; i < sz + ISP_GUARD; i++)
            if (buf[p][i] != pat[p]) {
                if (err && n) snprintf(err, n, "%s wrote past %zu bytes (byte %zu): the device struct is larger than the SDK header - module disabled",
                                       isp_mod_mpi(m, 0), sz, i);
                ret = ISP_E_ABI;
                goto out;
            }
    }
    if (probe) {
        /* a controlled field the Get never wrote (still pattern A in pass 1, pattern B in pass 2)
         * means its offset is wrong for this library */
        for (int f = 0; f < IF_N; f++) {
            if (FLD[f].mod != m) continue;
            int untouched = 1;
            for (size_t k = 0; k < FLD[f].size; k++)
                if (buf[0][FLD[f].off + k] != pat[0] || buf[1][FLD[f].off + k] != pat[1]) untouched = 0;
            if (untouched) {
                if (err && n) snprintf(err, n, "%s did not write %s (offset %zu): struct layout differs - module disabled",
                                       isp_mod_mpi(m, 0), FLD[f].name, FLD[f].off);
                ret = ISP_E_ABI;
                goto out;
            }
        }
    }
    {
        char e2[160];
        if (isp_validate(m, buf[passes - 1], e2, sizeof e2)) {
            if (err && n) snprintf(err, n, "%s returned values its own Set refuses (%s) - layout mismatch? module disabled",
                                   isp_mod_mpi(m, 0), e2);
            ret = ISP_E_ABI;
            goto out;
        }
    }
    memcpy(out, buf[passes - 1], sz);
out:
    free(buf[0]);
    free(buf[1]);
    return ret;
}

/* ------------------------------------------------------------------------ */
void isp_struct_to_json(int m, const void *s, sbuf_t *b)
{
    switch (m) {
    case ISPM_NR: {
        const ISP_NR_ATTR_S *a = s;
        sb_printf(b, "{\"bEnable\":%u,\"enOpType\":%u,\"stManual\":{\"u8Thresh\":%u,\"u8ThreshLong\":%u},\"stAuto\":{\"au8Thresh\":[",
                  a->bEnable, a->enOpType, a->stManual.u8Thresh, a->stManual.u8ThreshLong);
        for (int i = 0; i < ISP_AUTO_STENGTH_NUM; i++) sb_printf(b, "%s%u", i ? "," : "", a->stAuto.au8Thresh[i]);
        sb_puts(b, "]}}");
        break;
    }
    case ISPM_DP: {
        const ISP_DP_ATTR_S *a = s;
        const ISP_DP_DYNAMIC_ATTR_S *d = &a->stDynamicAttr;
        sb_printf(b, "{\"stDynamicAttr\":{\"bEnable\":%u,\"u16Slope\":%u,\"u16Thresh\":%u,\"u16LineThresh\":%u,\"u16HpThresh\":%u,\"u8BlendRatio\":%u},"
                     "\"stStaticAttr\":{\"bEnable\":%u,\"u16BrightCount\":%u,\"u16DarkCount\":%u,\"bShow\":%u}}",
                  d->bEnable, d->u16Slope, d->u16Thresh, d->u16LineThresh, d->u16HpThresh, d->u8BlendRatio,
                  a->stStaticAttr.bEnable, a->stStaticAttr.u16BrightCount, a->stStaticAttr.u16DarkCount, a->stStaticAttr.bShow);
        break;
    }
    case ISPM_YSHP: {
        const ISP_YUV_SHARPEN_ATTR_S *a = s;
        const ISP_YUV_SHARPEN_MANUAL_ATTR_S *mm = &a->stManual;
        sb_printf(b, "{\"bEnable\":%u,\"enOpType\":%u,\"stManual\":{\"u8TextureSt\":%u,\"u8EdgeSt\":%u,\"u8OverShoot\":%u,\"u8UnderShoot\":%u,"
                     "\"u8TextureThd\":%u,\"u8EdgeThd\":%u,\"u8JagCtrl\":%u},\"stAuto\":{\"au8TextureSt\":[",
                  a->bEnable, a->enOpType, mm->u8TextureSt, mm->u8EdgeSt, mm->u8OverShoot, mm->u8UnderShoot,
                  mm->u8TextureThd, mm->u8EdgeThd, mm->u8JagCtrl);
        for (int i = 0; i < ISP_AUTO_STENGTH_NUM; i++) sb_printf(b, "%s%u", i ? "," : "", a->stAuto.au8TextureSt[i]);
        sb_puts(b, "],\"au8EdgeSt\":[");
        for (int i = 0; i < ISP_AUTO_STENGTH_NUM; i++) sb_printf(b, "%s%u", i ? "," : "", a->stAuto.au8EdgeSt[i]);
        sb_puts(b, "]}}");
        break;
    }
    case ISPM_BSHP: {
        const ISP_BAYER_SHARPEN_ATTR_S *a = s;
        sb_printf(b, "{\"bEnable\":%u,\"enShpAlgSel\":%u,\"enOpType\":%u,\"stManual\":{\"u8SharpenD\":%u,\"u8SharpenUd\":%u,\"u16LumaThd\":%u}}",
                  a->bEnable, a->enShpAlgSel, a->enOpType, a->stManual.stShp.u8SharpenD, a->stManual.stShp.u8SharpenUd,
                  a->stManual.stShp.u16LumaThd);
        break;
    }
    default:
        sb_puts(b, "null");
    }
}

void isp_target_to_json(const isp_target_t *t, sbuf_t *b)
{
    sb_printf(b, "{\"mask\":%u", t->mask);
    for (int f = 0; f < IF_N; f++) if (t->mask & IF_BIT(f)) sb_printf(b, ",\"%s\":%u", FLD[f].name, t->v[f]);
    sb_puts(b, "}");
}

void isp_vals_to_json(const isp_vals_t *v, sbuf_t *b)
{
    sb_puts(b, "{");
    int first = 1;
    for (int f = 0; f < IF_N; f++)
        if (v->valid & IF_BIT(f)) { sb_printf(b, "%s\"%s\":%u", first ? "" : ",", FLD[f].name, v->v[f]); first = 0; }
    sb_puts(b, "}");
}
