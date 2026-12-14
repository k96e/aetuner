/*
 * isp_abi.h - Hi3519V101 ISP module structures used by aetuner 1.2.0 (NR, defect pixel,
 * YUV sharpen, Bayer sharpen).
 *
 * Type and member names are identical to the Hi3519V101 SDK mpp/include/hi_comm_isp.h.
 * Two independent copies were compared field by field and are identical:
 *   - V1.0.5.0 SDK header (GitHub openhisilicon/HIVIEW mod/mpp/3519/inc/hisisdk)
 *   - OpenIPC openhisilicon libraries/isp/arch/hi3519v101/include/hi_comm_isp.h, i.e.
 *     the header the open libisp source (mpi_isp.c) of this chip is built with.
 * Unlike the AE structures (ae_abi.h) these layouts were NOT re-derived from the
 * device's own libisp.so (not available offline).  aetuner therefore never trusts
 * them blindly: every Get goes into a buffer with guard bytes (isp_mod.c) and a
 * module whose Get writes past sizeof() or returns implausible values is disabled.
 * See ABI_CHECK.md section 11 for how to verify them against the device library.
 */
#ifndef ISP_ABI_H
#define ISP_ABI_H

#include "ae_abi.h"

#define ISP_AUTO_STENGTH_NUM (16)
#define STATIC_DP_COUNT_MAX  (4095)
#define ISP_YUV_SHPLUMA_NUM  (4)

/* ---- 2D noise reduction: HI_MPI_ISP_Get/SetNRAttr ---- */
typedef struct hiISP_NR_MANUAL_ATTR_S {
    HI_U8 u8Thresh;                 /* [0, 0xFF] noise reduction strength (high spatial frequencies) */
    HI_U8 u8ThreshLong;             /* [0, 0xFF] same, long frame (WDR only) */
} ISP_NR_MANUAL_ATTR_S;
typedef struct hiISP_NR_AUTO_ATTR_S {
    HI_U8 au8Thresh[ISP_AUTO_STENGTH_NUM];   /* per ISO class */
} ISP_NR_AUTO_ATTR_S;
typedef struct hiISP_NR_ATTR_S {
    HI_BOOL bEnable;
    ISP_OP_TYPE_E enOpType;
    ISP_NR_MANUAL_ATTR_S stManual;
    ISP_NR_AUTO_ATTR_S   stAuto;
} ISP_NR_ATTR_S;

/* ---- defect pixel correction: HI_MPI_ISP_Get/SetDPAttr ---- */
typedef struct hiISP_DP_DYNAMIC_ATTR_S {
    HI_BOOL bEnable;                /* dynamic (on-the-fly) correction: removes isolated bright pixels = stars */
    HI_U16  u16Slope;               /* [0, 0xFFF] */
    HI_U16  u16Thresh;              /* [0, 0xFFF] */
    HI_U16  u16LineThresh;          /* [0, 0xFFF] */
    HI_U16  u16HpThresh;            /* [0, 0xFFF] */
    HI_U8   u8BlendRatio;           /* [0, 0xFF] */
} ISP_DP_DYNAMIC_ATTR_S;
typedef struct hiISP_DP_STATIC_ATTR_S {
    HI_BOOL bEnable;                /* static table (calibrated hot pixels): aetuner never changes it */
    HI_U16  u16BrightCount;
    HI_U16  u16DarkCount;
    HI_U32  au32BrightTable[STATIC_DP_COUNT_MAX];
    HI_U32  au32DarkTable[STATIC_DP_COUNT_MAX];
    HI_BOOL bShow;
} ISP_DP_STATIC_ATTR_S;
typedef struct hiISP_DP_ATTR_S {
    ISP_DP_DYNAMIC_ATTR_S stDynamicAttr;
    ISP_DP_STATIC_ATTR_S  stStaticAttr;
} ISP_DP_ATTR_S;

/* ---- YUV domain sharpen: HI_MPI_ISP_Get/SetYuvSharpenAttr ---- */
typedef struct hiISP_YUV_SHARPEN_MANUAL_ATTR_S {
    HI_BOOL bEnLowLumaShoot;
    HI_U8 u8TextureSt;              /* [0, 0xFF] detail sharpen strength */
    HI_U8 u8EdgeSt;                 /* [0, 0xFF] edge sharpen strength */
    HI_U8 u8OverShoot;
    HI_U8 u8UnderShoot;
    HI_U8 u8TextureThd;
    HI_U8 u8EdgeThd;
    HI_U8 u8JagCtrl;                /* [0, 0x3F] */
    HI_U8 u8SaltCtrl;
    HI_U8 u8PepperCtrl;
    HI_U8 u8DetailCtrl;
    HI_U8 au8LumaThd[ISP_YUV_SHPLUMA_NUM];
    HI_U8 au8LumaWgt[ISP_YUV_SHPLUMA_NUM];
} ISP_YUV_SHARPEN_MANUAL_ATTR_S;
typedef struct hiISP_YUV_SHARPEN_AUTO_ATTR_S {
    HI_BOOL abEnLowLumaShoot[ISP_AUTO_STENGTH_NUM];
    HI_U8 au8TextureSt[ISP_AUTO_STENGTH_NUM];
    HI_U8 au8EdgeSt[ISP_AUTO_STENGTH_NUM];
    HI_U8 au8OverShoot[ISP_AUTO_STENGTH_NUM];
    HI_U8 au8UnderShoot[ISP_AUTO_STENGTH_NUM];
    HI_U8 au8TextureThd[ISP_AUTO_STENGTH_NUM];
    HI_U8 au8EdgeThd[ISP_AUTO_STENGTH_NUM];
    HI_U8 au8JagCtrl[ISP_AUTO_STENGTH_NUM];
    HI_U8 au8SaltCtrl[ISP_AUTO_STENGTH_NUM];
    HI_U8 au8PepperCtrl[ISP_AUTO_STENGTH_NUM];
    HI_U8 au8DetailCtrl[ISP_AUTO_STENGTH_NUM];
    HI_U8 au8LumaThd[ISP_YUV_SHPLUMA_NUM][ISP_AUTO_STENGTH_NUM];
    HI_U8 au8LumaWgt[ISP_YUV_SHPLUMA_NUM][ISP_AUTO_STENGTH_NUM];
} ISP_YUV_SHARPEN_AUTO_ATTR_S;
typedef struct hiISP_YUV_SHARPEN_ATTR_S {
    HI_BOOL bEnable;
    ISP_OP_TYPE_E enOpType;
    ISP_YUV_SHARPEN_MANUAL_ATTR_S stManual;
    ISP_YUV_SHARPEN_AUTO_ATTR_S   stAuto;
} ISP_YUV_SHARPEN_ATTR_S;

/* ---- Bayer domain sharpen: HI_MPI_ISP_Get/SetBayerSharpenAttr ---- */
typedef enum { SHARPEN_TYPE = 0, SHARPEN_TYPE_EX = 1, SHARPEN_TYPE_BUTT } ISP_SHARPEN_TYPE_E;
typedef struct hiISP_BAYER_SHARPEN_S {
    HI_U8  u8SharpenD;
    HI_U8  u8SharpenUd;
    HI_U16 u16LumaThd;              /* [0, 0xFFF] */
} ISP_BAYER_SHARPEN_S;
typedef struct hiISP_BAYER_SHARPEN_EX_S {
    HI_U8 u8SharpenHF;
    HI_U8 u8SharpenMF;
    HI_U8 u8SharpenLF;
    HI_U8 u8SadAmplifier;
} ISP_BAYER_SHARPEN_EX_S;
typedef struct hiISP_BAYER_SHARPEN_MANUAL_ATTR_S {
    ISP_BAYER_SHARPEN_S stShp;
    ISP_BAYER_SHARPEN_EX_S stShpEx;
} ISP_BAYER_SHARPEN_MANUAL_ATTR_S;
typedef struct hiISP_BAYER_SHARPEN_AUTO_ATTR_S {
    ISP_BAYER_SHARPEN_S astShp[ISP_AUTO_STENGTH_NUM];
    ISP_BAYER_SHARPEN_EX_S astShpEx[ISP_AUTO_STENGTH_NUM];
} ISP_BAYER_SHARPEN_AUTO_ATTR_S;
typedef struct hiISP_BAYER_SHARPEN_ATTR_S {
    HI_BOOL bEnable;
    ISP_SHARPEN_TYPE_E enShpAlgSel;
    ISP_OP_TYPE_E enOpType;
    ISP_BAYER_SHARPEN_MANUAL_ATTR_S stManual;
    ISP_BAYER_SHARPEN_AUTO_ATTR_S   stAuto;
} ISP_BAYER_SHARPEN_ATTR_S;

/* Layout of the SDK header (computed by gcc -fno-short-enums for ARM EABI and checked on
 * the host build as well).  Only the offsets of the fields aetuner writes matter for the
 * correctness of a Set; the sizes matter for the Get buffer (guarded at run time). */
_Static_assert(sizeof(ISP_NR_ATTR_S) == 28, "ISP_NR_ATTR_S size");
_Static_assert(offsetof(ISP_NR_ATTR_S, enOpType) == 4, "NR enOpType");
_Static_assert(offsetof(ISP_NR_ATTR_S, stManual.u8Thresh) == 8, "NR u8Thresh");
_Static_assert(sizeof(ISP_DP_ATTR_S) == 32788, "ISP_DP_ATTR_S size");
_Static_assert(offsetof(ISP_DP_ATTR_S, stStaticAttr) == 16, "DP stStaticAttr");
_Static_assert(sizeof(ISP_YUV_SHARPEN_ATTR_S) == 384, "ISP_YUV_SHARPEN_ATTR_S size");
_Static_assert(offsetof(ISP_YUV_SHARPEN_ATTR_S, stManual.u8TextureSt) == 12, "YUV shp u8TextureSt");
_Static_assert(offsetof(ISP_YUV_SHARPEN_ATTR_S, stManual.u8EdgeSt) == 13, "YUV shp u8EdgeSt");
_Static_assert(sizeof(ISP_BAYER_SHARPEN_ATTR_S) == 148, "ISP_BAYER_SHARPEN_ATTR_S size");
_Static_assert(offsetof(ISP_BAYER_SHARPEN_ATTR_S, enOpType) == 8, "Bayer shp enOpType");

#endif
