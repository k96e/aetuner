/* vpss.h - VPSS 3DNR on / off switch (1.6.0), see VPSS_3DNR.md.
 *
 * The 3DNR (temporal + spatial noise reduction) of this camera runs in the VPSS, not in the
 * ISP.  robcat creates VPSS group 0 with bNrEn = 1 and afterwards only writes its strength
 * (HI_MPI_VPSS_SetGrpNRSParam, NRS V3, from per-ISO tables in its ISO thread); it never
 * calls SetGrpAttr again.  bNrEn can be changed while the group runs (tested on the device:
 * accepted, /proc/umap/vpss NrEn follows, video keeps flowing, switching back works), so the
 * switch is: GetGrpAttr -> change bNrEn only -> SetGrpAttr -> GetGrpAttr to check.
 *
 * Access is what libmpi.so does (device md5 d2de8ab145de5cf023ba480179d5e41c, mpi_vpss.c):
 * open("/dev/vpss", O_RDONLY), bind the fd to the group with ioctl 0x4004502a (u32 grp << 16),
 * then one ioctl per call.  The HiSilicon driver returns its HI_ERR_* code as the ioctl return
 * value (e.g. 0xa0078009 = HI_ERR_VPSS_NOT_PERM).  VPSS_GRP_ATTR_S is 96 bytes (the size in
 * the ioctl numbers, the same as sizeof in the Hi3519V101 SDK header hi_comm_vpss.h). */
#ifndef AE_VPSS_H
#define AE_VPSS_H

#include <stddef.h>

#define VPSS_DEV            "/dev/vpss"
#define VPSS_NR_GRP         0            /* the only group robcat creates */
#define VPSS_IOC_BIND       0x4004502au  /* _IOW('P', 0x2a, u32): grp << 16 */
#define VPSS_IOC_GET_ATTR   0x80605001u  /* _IOR('P', 0x01, VPSS_GRP_ATTR_S) HI_MPI_VPSS_GetGrpAttr */
#define VPSS_IOC_SET_ATTR   0x40605000u  /* _IOW('P', 0x00, VPSS_GRP_ATTR_S) HI_MPI_VPSS_SetGrpAttr */
#define VPSS_ATTR_SIZE      96u
#define VPSS_ATTR_WORDS     (VPSS_ATTR_SIZE / 4)

/* VPSS_GRP_ATTR_S as u32 words (hi_comm_vpss.h, Hi3519V101) */
enum {
    VGA_MAXW = 0, VGA_MAXH = 1, VGA_PIXFMT = 2, VGA_IE = 3, VGA_DCI = 4,
    VGA_NR = 5,                 /* bNrEn, byte offset 20 */
    VGA_NR_TYPE = 6,            /* stNrAttr.enNrType: 0 video, 1 snap */
    VGA_NR_REFNUM = 7,          /* stNrAttr.u32RefFrameNum */
    VGA_NR_REFSRC = 8,          /* stNrAttr.stNrVideoAttr.enNrRefSource: 0 RFR, 1 CHN0, 2 SRC */
    VGA_NR_OUTMODE = 9,         /* stNrAttr.stNrVideoAttr.enNrOutputMode: 0 normal, 1 delay */
    VGA_HIST = 10, VGA_DIE = 11, VGA_STITCH = 12
};

typedef struct {
    const char *name;
    /* 0, -errno (open / ioctl failed) or the driver's HI_ERR_* code (as an int) */
    int (*get)(int grp, unsigned w[VPSS_ATTR_WORDS]);
    int (*set)(int grp, const unsigned w[VPSS_ATTR_WORDS]);
} vpss_io_t;

extern const vpss_io_t vpss_io_dev;
#ifndef AE_NO_MOCK
extern const vpss_io_t vpss_io_mock;            /* be_mock.c */
#endif

/* the layout check that guards every write: 1 if the words look like a VPSS_GRP_ATTR_S of a
 * running video group (sizes, enums and booleans in range), else 0 with the reason in why */
int  vpss_attr_plausible(const unsigned w[VPSS_ATTR_WORDS], char *why, size_t n);
/* text for a get / set result: strerror or "HI_ERR 0x........ (name)" */
void vpss_err_text(int r, char *out, size_t n);

#endif
