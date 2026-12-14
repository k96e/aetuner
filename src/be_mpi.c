/* be_mpi.c - backend calling the device's own lib_hiae.so MPI entry points.
 *
 * ONLY these seven functions are referenced (handoff 3.2).  Offline analysis
 * (ABI_CHECK.md section 3) shows their full call closure is:
 *   open/ioctl(ISP_DEV_SET_FD, ISP_MEM_INFO_GET)/close   (lib_hiae, per-dev fd)
 *   IO_READxx/IO_WRITExx -> VReg_GetVirtAddr -> ioctl(VREG_DRV_GETADDR) +
 *   HI_MPI_SYS_Mmap (open /dev/mem O_RDWR|O_DSYNC, mmap MAP_SHARED)
 * i.e. no ISP/SYS/VB init, no sensor/AE registration, no exit paths.
 * Nothing here ever calls an Init/Exit/Register function.
 *
 * 1.2.0: the ISP-module MPIs (NR / DP / YUV + Bayer sharpen, libisp.so) are NOT linked:
 * they are looked up with dlsym() the first time a module is used, so a name that the
 * device's V1.0.4.0 libisp does not export only disables that module (the binary still
 * loads).  In the open Hi3519V101 libisp source their closure is the same as above:
 * lazy open(/dev/isp_dev)+ISP_DEV_SET_FD, ISP_MEM_INFO_GET, IO_READ/WRITE of ext/ISP regs
 * (SetDPAttr also malloc/free).  aeprobe (AE_MPI_READONLY) never looks up a Set.
 */
#ifndef AE_NO_MPI
#include "backend.h"
#include "isp_mod.h"
#include "util.h"
#include <fcntl.h>
#include <unistd.h>
#include <dlfcn.h>
#include <string.h>

extern HI_S32 HI_MPI_ISP_GetExposureAttr(ISP_DEV IspDev, ISP_EXPOSURE_ATTR_S *pstExpAttr);
extern HI_S32 HI_MPI_ISP_GetAERouteAttrEx(ISP_DEV IspDev, ISP_AE_ROUTE_EX_S *pstAERouteAttrEx);
extern HI_S32 HI_MPI_ISP_GetAERouteAttr(ISP_DEV IspDev, ISP_AE_ROUTE_S *pstAERouteAttr);
extern HI_S32 HI_MPI_ISP_QueryExposureInfo(ISP_DEV IspDev, ISP_EXP_INFO_S *pstExpInfo);
#ifndef AE_MPI_READONLY
extern HI_S32 HI_MPI_ISP_SetExposureAttr(ISP_DEV IspDev, const ISP_EXPOSURE_ATTR_S *pstExpAttr);
extern HI_S32 HI_MPI_ISP_SetAERouteAttrEx(ISP_DEV IspDev, const ISP_AE_ROUTE_EX_S *pstAERouteAttrEx);
extern HI_S32 HI_MPI_ISP_SetAERouteAttr(ISP_DEV IspDev, const ISP_AE_ROUTE_S *pstAERouteAttr);
#endif

#define DEV 0

static int mpi_open(void)
{
    /* Pre-flight without touching the MPI: the two device nodes it will open. */
    if (access("/dev/isp_dev", R_OK) != 0) { LOGE("mpi: /dev/isp_dev not accessible"); return -2; }
    if (access("/dev/mem", R_OK | W_OK) != 0) { LOGE("mpi: /dev/mem not accessible"); return -2; }
    return 0;
}

static int mpi_get_exp(ISP_EXPOSURE_ATTR_S *p)         { return HI_MPI_ISP_GetExposureAttr(DEV, p); }
static int mpi_get_rex(ISP_AE_ROUTE_EX_S *p)           { return HI_MPI_ISP_GetAERouteAttrEx(DEV, p); }
static int mpi_get_route(ISP_AE_ROUTE_S *p)            { return HI_MPI_ISP_GetAERouteAttr(DEV, p); }
static int mpi_query(ISP_EXP_INFO_S *p)                { return HI_MPI_ISP_QueryExposureInfo(DEV, p); }
#ifdef AE_MPI_READONLY
/* aeprobe: no Set symbol is referenced at all (readelf --dyn-syms bin/aeprobe | grep Set -> empty) */
static int mpi_set_exp(const ISP_EXPOSURE_ATTR_S *p)   { (void)p; return (int)HI_ERR_ISP_ILLEGAL_PARAM; }
static int mpi_set_rex(const ISP_AE_ROUTE_EX_S *p)     { (void)p; return (int)HI_ERR_ISP_ILLEGAL_PARAM; }
static int mpi_set_route(const ISP_AE_ROUTE_S *p)      { (void)p; return (int)HI_ERR_ISP_ILLEGAL_PARAM; }
#else
static int mpi_set_exp(const ISP_EXPOSURE_ATTR_S *p)   { return HI_MPI_ISP_SetExposureAttr(DEV, p); }
static int mpi_set_rex(const ISP_AE_ROUTE_EX_S *p)     { return HI_MPI_ISP_SetAERouteAttrEx(DEV, p); }
static int mpi_set_route(const ISP_AE_ROUTE_S *p)      { return HI_MPI_ISP_SetAERouteAttr(DEV, p); }
#endif

typedef HI_S32 (*isp_mpi_fn)(ISP_DEV, void *);

static isp_mpi_fn isp_sym(int m, int set)
{
    static void *h;
    static int opened, looked[ISPM_N][2];
    static isp_mpi_fn fn[ISPM_N][2];
    if (m < 0 || m >= ISPM_N) return NULL;
    if (!looked[m][set]) {
        looked[m][set] = 1;
        if (!opened) {
            opened = 1;
            /* already mapped through DT_NEEDED: dlopen only takes a reference */
            h = dlopen("/app/lib/libisp.so", RTLD_NOW);
            if (!h) h = dlopen("libisp.so", RTLD_NOW);
            if (!h) h = dlopen(NULL, RTLD_NOW);
            if (!h) LOGE("mpi: dlopen libisp failed: %s", dlerror());
        }
        void *p = h ? dlsym(h, isp_mod_mpi(m, set)) : NULL;
        if (!p) LOGW("mpi: %s not exported by this libisp - module '%s' unavailable", isp_mod_mpi(m, set), isp_mod_name(m));
        memcpy(&fn[m][set], &p, sizeof p);
    }
    return fn[m][set];
}

static int mpi_isp_get(int m, void *p)
{
    isp_mpi_fn f = isp_sym(m, 0);
    return f ? f(DEV, p) : ISP_E_NOSYS;
}

#ifdef AE_MPI_READONLY
static int mpi_isp_set(int m, const void *p) { (void)m; (void)p; return (int)HI_ERR_ISP_ILLEGAL_PARAM; }
#else
static int mpi_isp_set(int m, const void *p)
{
    isp_mpi_fn f = isp_sym(m, 1);
    return f ? f(DEV, (void *)p) : ISP_E_NOSYS;
}
#endif

const struct ae_backend be_mpi = {
    "mpi", mpi_open, mpi_get_exp, mpi_set_exp, mpi_get_rex, mpi_set_rex,
    mpi_get_route, mpi_set_route, mpi_query, NULL, mpi_isp_get, mpi_isp_set
};
#endif
