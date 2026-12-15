/* Compile-only check: the public Hi3519V101 SDK header (V1.0.5.0, nearest
 * available to the device's V1.0.4.0) against the offsets recovered from the
 * device's lib_hiae.so and libisp.so, and (1.6.0) against the VPSS_GRP_ATTR_S word layout
 * and ioctl sizes aetuner uses for the 3DNR switch (vpss.h, sizes from libmpi.so).
 * Same cross compiler + flags as the product build.
 * Build: make abicheck  (a compile error == layout mismatch). */
#include <stddef.h>
#include "hi_comm_isp.h"
#include "hi_comm_vpss.h"
#include "vpss.h"
#define AE_OFS(T, m, v, why)  _Static_assert(offsetof(T, m) == (v), "SDK vs device: " #T "." #m " " why);
#define AE_SIZE(T, v, why)     _Static_assert(sizeof(T) == (v), "SDK vs device: sizeof " #T " " why);
#include "abi_expect.h"
#include "isp_abi_expect.h"

/* 1.6.0: VPSS group attributes (vpss.h word indices x 4) and the ioctl size libmpi.so uses */
#define VG(m, w) _Static_assert(offsetof(VPSS_GRP_ATTR_S, m) == (w) * 4, "SDK vs vpss.h: VPSS_GRP_ATTR_S." #m);
_Static_assert(sizeof(VPSS_GRP_ATTR_S) == VPSS_ATTR_SIZE, "SDK vs libmpi ioctl: sizeof VPSS_GRP_ATTR_S");
_Static_assert(((VPSS_IOC_GET_ATTR >> 16) & 0x3fff) == sizeof(VPSS_GRP_ATTR_S), "GetGrpAttr ioctl size");
_Static_assert(((VPSS_IOC_SET_ATTR >> 16) & 0x3fff) == sizeof(VPSS_GRP_ATTR_S), "SetGrpAttr ioctl size");
VG(u32MaxW, VGA_MAXW) VG(u32MaxH, VGA_MAXH) VG(enPixFmt, VGA_PIXFMT) VG(bIeEn, VGA_IE) VG(bDciEn, VGA_DCI)
VG(bNrEn, VGA_NR) VG(stNrAttr.enNrType, VGA_NR_TYPE) VG(stNrAttr.u32RefFrameNum, VGA_NR_REFNUM)
VG(stNrAttr.stNrVideoAttr.enNrRefSource, VGA_NR_REFSRC) VG(stNrAttr.stNrVideoAttr.enNrOutputMode, VGA_NR_OUTMODE)
VG(bHistEn, VGA_HIST) VG(enDieMode, VGA_DIE) VG(bStitchBlendEn, VGA_STITCH)
int abi_sdkcheck_ok;
