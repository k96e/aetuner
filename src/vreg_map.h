/* vreg_map.h - locate and map the AE ext-register block (VirtReg1) */
#ifndef AE_VREG_MAP_H
#define AE_VREG_MAP_H

#include "ae_abi.h"
#include <stddef.h>

typedef struct {
    volatile HI_U32 *ae;        /* mapped AE block (4KB) */
    volatile HI_U32 *isp0;      /* mapped ISP0 ext block (64KB), may be NULL after open */
    unsigned long ae_phys, isp0_phys;
    unsigned ae_index;          /* AE lib index from ISP0+0x2700 bits[15:8] */
    unsigned long mm_ae_phys;   /* from /proc/media-mem "VirtReg1" (0 = not found) */
    int rw;
    int fd_mem;
    char how[96];
} vreg_map_t;

/* rw=0: O_RDONLY + PROT_READ (probe).  Returns 0 or -1 (message in err). */
int  vreg_map_open(vreg_map_t *m, int rw, char *err, size_t n);
void vreg_map_close(vreg_map_t *m);

/* /proc/media-mem lookup by MMB name; returns 0 and phys/len on success */
int  mediamem_find(const char *name, unsigned long *phys, unsigned long *len);

/* libisp IO_READxx/IO_WRITExx semantics: 32-bit aligned accesses, 8/16-bit = RMW of the word */
static inline HI_U32 vr_rd32(const vreg_map_t *m, unsigned off) { return m->ae[(off & 0xFFC) >> 2]; }
static inline HI_U32 vr_rd16(const vreg_map_t *m, unsigned off) { return (vr_rd32(m, off) >> ((off & 2) * 8)) & 0xFFFF; }
static inline HI_U32 vr_rd8(const vreg_map_t *m, unsigned off)  { return (vr_rd32(m, off) >> ((off & 3) * 8)) & 0xFF; }
static inline void vr_wr32(vreg_map_t *m, unsigned off, HI_U32 v) { m->ae[(off & 0xFFC) >> 2] = v; }
static inline void vr_wr16(vreg_map_t *m, unsigned off, HI_U32 v)
{ unsigned sh = (off & 2) * 8; HI_U32 w = vr_rd32(m, off); w = (w & ~(0xFFFFu << sh)) | ((v & 0xFFFF) << sh); vr_wr32(m, off, w); }
static inline void vr_wr8(vreg_map_t *m, unsigned off, HI_U32 v)
{ unsigned sh = (off & 3) * 8; HI_U32 w = vr_rd32(m, off); w = (w & ~(0xFFu << sh)) | ((v & 0xFF) << sh); vr_wr32(m, off, w); }

/* decoders shared by be_vreg and aeprobe (weights/histograms are not in VirtReg1) */
void vreg_decode_exp(const vreg_map_t *m, ISP_EXPOSURE_ATTR_S *e);
void vreg_decode_rex(const vreg_map_t *m, ISP_AE_ROUTE_EX_S *r);
void vreg_decode_route(const vreg_map_t *m, ISP_AE_ROUTE_S *r);
void vreg_decode_query(const vreg_map_t *m, ISP_EXP_INFO_S *q);

#endif
