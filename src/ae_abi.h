/*
 * ae_abi.h - Hi3519V101 V1.0.4.0 B040 AE MPI structures used by aetuner.
 *
 * Type and member names are identical to Hi3519V101 SDK mpp/include/hi_comm_isp.h
 * (copied from the V1.0.5.0 header, the nearest public version).  Every offset
 * below was re-derived from the disassembly of the device's own lib_hiae.so
 * (md5 3a9bb2ddd78dd8f558c179e94b739647) and is frozen with _Static_assert.
 * See ABI_CHECK.md for the instruction-level evidence of each number.
 * If any assert fires, STOP: the structure layout does not match the device.
 */
#ifndef AE_ABI_H
#define AE_ABI_H

#include <stddef.h>

typedef unsigned char  HI_U8;
typedef unsigned short HI_U16;
typedef unsigned int   HI_U32;
typedef signed short   HI_S16;
typedef int            HI_S32;
typedef enum { HI_FALSE = 0, HI_TRUE = 1 } HI_BOOL;
typedef int ISP_DEV;

typedef enum { OP_TYPE_AUTO = 0, OP_TYPE_MANUAL = 1, OP_TYPE_BUTT } ISP_OP_TYPE_E;
typedef enum { AE_MODE_SLOW_SHUTTER = 0, AE_MODE_FIX_FRAME_RATE = 1, AE_MODE_BUTT } ISP_AE_MODE_E;
typedef enum { AE_EXP_HIGHLIGHT_PRIOR = 0, AE_EXP_LOWLIGHT_PRIOR = 1, AE_STRATEGY_MODE_BUTT } ISP_AE_STRATEGY_E;
typedef enum { ISP_ANTIFLICKER_NORMAL_MODE = 0, ISP_ANTIFLICKER_AUTO_MODE = 1, ISP_ANTIFLICKER_MODE_BUTT } ISP_ANTIFLICKER_MODE_E;
typedef enum { ISP_FSWDR_NORMAL_MODE = 0, ISP_FSWDR_LONG_FRAME_MODE = 1, ISP_FSWDR_AUTO_LONG_FRAME_MODE = 2, ISP_FSWDR_MODE_BUTT } ISP_FSWDR_MODE_E;
typedef enum {
    ISP_IRIS_F_NO_32_0 = 0, ISP_IRIS_F_NO_22_0, ISP_IRIS_F_NO_16_0, ISP_IRIS_F_NO_11_0,
    ISP_IRIS_F_NO_8_0, ISP_IRIS_F_NO_5_6, ISP_IRIS_F_NO_4_0, ISP_IRIS_F_NO_2_8,
    ISP_IRIS_F_NO_2_0, ISP_IRIS_F_NO_1_4, ISP_IRIS_F_NO_1_0, ISP_IRIS_F_NO_BUTT
} ISP_IRIS_F_NO_E;

#define AE_ZONE_ROW    (15)
#define AE_ZONE_COLUMN (17)
#define HIST_5_NUM     (5)
#define HIST_1024_NUM  (1024)
#define ISP_AE_ROUTE_MAX_NODES    (16)
#define ISP_AE_ROUTE_EX_MAX_NODES (16)

typedef struct hiISP_AE_RANGE_S { HI_U32 u32Max; HI_U32 u32Min; } ISP_AE_RANGE_S;
typedef struct hiISP_AE_DELAY_S { HI_U16 u16BlackDelayFrame; HI_U16 u16WhiteDelayFrame; } ISP_AE_DELAY_S;
typedef struct hiISP_ANTIFLICKER_S { HI_BOOL bEnable; HI_U8 u8Frequency; ISP_ANTIFLICKER_MODE_E enMode; } ISP_ANTIFLICKER_S;
typedef struct hiISP_SUBFLICKER_S { HI_BOOL bEnable; HI_U8 u8LumaDiff; } ISP_SUBFLICKER_S;

typedef struct hiISP_AE_ATTR_S {
    ISP_AE_RANGE_S stExpTimeRange;
    ISP_AE_RANGE_S stAGainRange;
    ISP_AE_RANGE_S stDGainRange;
    ISP_AE_RANGE_S stISPDGainRange;
    ISP_AE_RANGE_S stSysGainRange;
    HI_U32 u32GainThreshold;
    HI_U8  u8Speed;
    HI_U16 u16BlackSpeedBias;
    HI_U8  u8Tolerance;
    HI_U8  u8Compensation;
    HI_U16 u16EVBias;
    ISP_AE_STRATEGY_E enAEStrategyMode;
    HI_U16 u16HistRatioSlope;
    HI_U8  u8MaxHistOffset;
    ISP_AE_MODE_E enAEMode;
    ISP_ANTIFLICKER_S stAntiflicker;
    ISP_SUBFLICKER_S  stSubflicker;
    ISP_AE_DELAY_S    stAEDelayAttr;
    HI_BOOL bManualExpValue;
    HI_U32  u32ExpValue;
    ISP_FSWDR_MODE_E enFSWDRMode;
    HI_BOOL bWDRQuick;
    HI_U16  u16ISOCalCoef;
    HI_U8   au8Weight[AE_ZONE_ROW][AE_ZONE_COLUMN];
} ISP_AE_ATTR_S;

typedef struct hiISP_ME_ATTR_S {
    ISP_OP_TYPE_E enExpTimeOpType;
    ISP_OP_TYPE_E enAGainOpType;
    ISP_OP_TYPE_E enDGainOpType;
    ISP_OP_TYPE_E enISPDGainOpType;
    HI_U32 u32ExpTime;
    HI_U32 u32AGain;
    HI_U32 u32DGain;
    HI_U32 u32ISPDGain;
} ISP_ME_ATTR_S;

typedef struct hiISP_EXPOSURE_ATTR_S {
    HI_BOOL       bByPass;
    ISP_OP_TYPE_E enOpType;
    HI_U8         u8AERunInterval;
    HI_BOOL       bHistStatAdjust;
    HI_BOOL       bAERouteExValid;
    ISP_ME_ATTR_S stManual;
    ISP_AE_ATTR_S stAuto;
} ISP_EXPOSURE_ATTR_S;

typedef struct hiISP_AE_ROUTE_NODE_S {
    HI_U32 u32IntTime;
    HI_U32 u32SysGain;
    ISP_IRIS_F_NO_E enIrisFNO;
    HI_U32 u32IrisFNOLin;
} ISP_AE_ROUTE_NODE_S;

typedef struct hiISP_AE_ROUTE_S {
    HI_U32 u32TotalNum;
    ISP_AE_ROUTE_NODE_S astRouteNode[ISP_AE_ROUTE_MAX_NODES];
} ISP_AE_ROUTE_S;

typedef struct hiISP_AE_ROUTE_EX_NODE_S {
    HI_U32 u32IntTime;
    HI_U32 u32Again;
    HI_U32 u32Dgain;
    HI_U32 u32IspDgain;
    ISP_IRIS_F_NO_E enIrisFNO;
    HI_U32 u32IrisFNOLin;
} ISP_AE_ROUTE_EX_NODE_S;

typedef struct hiISP_AE_ROUTE_EX_S {
    HI_U32 u32TotalNum;
    ISP_AE_ROUTE_EX_NODE_S astRouteExNode[ISP_AE_ROUTE_EX_MAX_NODES];
} ISP_AE_ROUTE_EX_S;

typedef struct hiISP_EXP_INFO_S {
    HI_U32 u32ExpTime;
    HI_U32 u32ShortExpTime;
    HI_U32 u32MedianExpTime;
    HI_U32 u32LongExpTime;
    HI_U32 u32AGain;
    HI_U32 u32DGain;
    HI_U32 u32ISPDGain;
    HI_U32 u32Exposure;
    HI_BOOL bExposureIsMAX;
    HI_S16 s16HistError;
    HI_U32 au32AE_Hist1024Value[HIST_1024_NUM];
    HI_U16 au16AE_Hist5Value[HIST_5_NUM];
    HI_U8  u8AveLum;
    HI_U32 u32LinesPer500ms;
    HI_U32 u32PirisFNO;
    HI_U32 u32Fps;
    HI_U32 u32ISO;
    HI_U32 u32ISOCalibrate;
    HI_U32 u32RefExpRatio;
    HI_U32 u32FirstStableTime;
    ISP_AE_ROUTE_S    stAERoute;
    ISP_AE_ROUTE_EX_S stAERouteEx;
} ISP_EXP_INFO_S;

/* ---- error codes (hi_comm_isp.h / hi_errno.h) seen in lib_hiae.so ---- */
#define HI_SUCCESS                0
#define HI_ERR_ISP_ILLEGAL_PARAM  0xA01C8003u  /* movw sl,#0x8003; movt sl,#0xa01c */
#define HI_ERR_ISP_NULL_PTR       0xA01C8006u
#define HI_ERR_ISP_NOT_INIT       0xA01C8040u  /* open(/dev/isp_dev) or ISP_DEV_SET_FD failed */
#define HI_ERR_ISP_MEM_NOT_INIT   0xA01C8041u  /* ISP_MEM_INFO_GET != 1 */

/* ---- ioctls used by the MPI path (constants read from the disassembly) ---- */
#define AE_IOC_ISP_DEV_SET_FD     0x40044900u  /* _IOW('I',0x00,int)   lib_hiae 1b0a0 */
#define AE_IOC_ISP_MEM_INFO_GET   0x8004491Cu  /* _IOR('I',0x1c,HI_BOOL) lib_hiae 1acc4 */
#define AE_IOC_VREG_DRV_GETADDR   0xC01049A3u  /* _IOWR('I',0xa3,16B)  libisp 47004 */
#define AE_IOC_VREG_DRV_INIT      0x401049A0u  /* NEVER used by aetuner (allocates) */

/* ---- VirtReg address space (libisp VReg_GetVirtAddr) ---- */
#define AE_VREG_ISP0_BASE   0x200000u   /* 64KB, VirtReg0 */
#define AE_VREG_AE_BASE     0x250000u   /* + (lib index << 12), 4KB each */
#define AE_VREG_AWB_BASE    0x260000u
#define AE_VREG_ALG_SEL     0x2700u     /* ISP0 ext reg: bits[15:8] = AE lib index */

/* ---- frozen offsets (bytes) - each value is the immediate seen in the
 *      'str rX,[r6,#imm]' / 'ldr rX,[r4,#imm]' of HI_MPI_ISP_Get/SetExposureAttr,
 *      Get/SetAERouteAttr(Ex), QueryExposureInfo (see ABI_CHECK.md) ---- */
#define AE_OFS(T, m, v, why)  _Static_assert(offsetof(T, m) == (v), "ABI mismatch: " #T "." #m " " why);
#define AE_SIZE(T, v, why)     _Static_assert(sizeof(T) == (v), "ABI mismatch: sizeof " #T " " why);
_Static_assert(sizeof(HI_BOOL) == 4 && sizeof(ISP_OP_TYPE_E) == 4, "enum size must be 4 (-fno-short-enums)");
#include "abi_expect.h"
#undef AE_OFS
#undef AE_SIZE

/* ---- AE ext-vreg (VirtReg1) byte offsets, from the same functions ---- */
enum {
    VR_MANUAL_EXPVAL_EN = 0x000, /* u8 bit0  bManualExpValue                */
    VR_BYPASS        = 0x001,   /* u8 bit0  bByPass                          */
    VR_AE_MODE       = 0x002,   /* u8       enAEMode                         */
    VR_AF_FREQ       = 0x008,   /* u8       stAntiflicker.u8Frequency        */
    VR_AF_CTRL       = 0x009,   /* u8 bit4 bEnable, bits1:0 enMode          */
    VR_SPEED         = 0x00B,   /* u8       u8Speed                          */
    VR_TOLERANCE     = 0x00C,   /* u8       u8Tolerance                      */
    VR_COMPENSATION  = 0x00D,   /* u8       u8Compensation                   */
    VR_HIST_ERROR    = 0x00E,   /* u16      Query s16HistError               */
    VR_EXPT_MAX      = 0x010, VR_EXPT_MIN = 0x014,
    VR_AG_MAX        = 0x018, VR_AG_MIN   = 0x01C,
    VR_DG_MAX        = 0x020, VR_DG_MIN   = 0x024,
    VR_IDG_MAX       = 0x028, VR_IDG_MIN  = 0x02C,
    VR_SG_MAX        = 0x030, VR_SG_MIN   = 0x034,
    VR_GAIN_TH       = 0x038,
    VR_BLACK_DELAY   = 0x03C, VR_WHITE_DELAY = 0x03E,
    VR_CUR_EXPTIME   = 0x040, VR_CUR_AGAIN = 0x044, VR_CUR_DGAIN = 0x048, VR_CUR_ISPDGAIN = 0x04C,
    VR_CUR_EXPOSURE  = 0x050, VR_EXP_IS_MAX = 0x054,
    VR_OPTYPE_BITS   = 0x056,   /* u16 bit0 enOpType, bits 3/9/10/11 manual op types */
    VR_ME_EXPTIME    = 0x05C, VR_ME_AGAIN = 0x060, VR_ME_DGAIN = 0x064, VR_ME_ISPDGAIN = 0x068,
    VR_ROUTE_UPDATE  = 0x080,   /* u16 flag: 0 while writing, 1 when done      */
    VR_ROUTE_NUM     = 0x082,   /* u16 (low byte used)                        */
    VR_ROUTE_NODE    = 0x084,   /* 12 bytes/node: IntTime, SysGain, IrisFNO   */
    VR_HIST_STAT_ADJ = 0x156,   /* u16 bit0                                    */
    VR_EVBIAS        = 0x158,   /* u16                                         */
    VR_STRATEGY      = 0x15A,   /* u8 bits1:0                                  */
    VR_MAX_HIST_OFS  = 0x15B,
    VR_HIST_SLOPE    = 0x15C,
    VR_IRIS_TYPE     = 0x176,   /* u16 bits1:0 (1 = P-Iris)                    */
    VR_RUN_INTERVAL  = 0x198,
    VR_SUBFLICKER_EN = 0x19C, VR_SUBFLICKER_LD = 0x19D,
    VR_LINES_500MS   = 0x1C0, VR_PIRIS_FNO = 0x1C4,
    VR_EXPVALUE      = 0x1C8,
    VR_ACT_ROUTE_NODE= 0x1CC,   /* actual route: 12 B/node                     */
    VR_ACT_ROUTE_NUM = 0x28C,
    VR_ROUTEEX_NUM   = 0x28E,   /* u16 (low byte used)                        */
    VR_FPS           = 0x290,
    VR_ROUTEEX_NODE  = 0x294,   /* 20 bytes/node: IntTime, Again, Dgain, IspDgain, IrisFNO */
    VR_ROUTEEX_VALID = 0x3D4,   /* u8 bit0 bAERouteExValid                     */
    VR_ROUTEEX_UPDATE= 0x3D5,   /* u8 flag: 0 while writing, 1 when done       */
    VR_ACT_ROUTEEX_NUM = 0x3D6, VR_ACT_ROUTEEX_NODE = 0x3D8,
    VR_FSWDR_MODE    = 0x526, VR_WDR_QUICK = 0x527, VR_LONG_EXPTIME = 0x528,
    VR_REF_EXP_RATIO = 0x52C, VR_BLACK_SPEED_BIAS = 0x52E,
    VR_ISO           = 0x530, VR_FIRST_STABLE = 0x534, VR_SHORT_EXPTIME = 0x538, VR_MEDIAN_EXPTIME = 0x53C,
    VR_FNOEX_VALID   = 0x54C,
    VR_ROUTE_FNOLIN  = 0x550,   /* u16 x16 */
    VR_ROUTEEX_FNOLIN= 0x570,   /* u16 x16 */
    VR_ACT_ROUTE_FNOLIN = 0x590, VR_ACT_ROUTEEX_FNOLIN = 0x5B0,
    VR_ISO_CAL       = 0x706,   /* u16 u16ISOCalCoef */
    VR_ISO_CALIBRATE = 0x708,
    VR_SIZE          = 0x1000
};

#endif
