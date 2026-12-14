/* isp_mod.h - ISP modules beside the AE (1.2.0): 2D NR, dynamic defect pixel correction,
 * YUV sharpen, Bayer sharpen.  Same pattern as the exposure attributes: Get -> change
 * only the controlled fields -> MPI-equivalent pre-check -> Set -> read back. */
#ifndef ISP_MOD_H
#define ISP_MOD_H

#include "isp_abi.h"
#include "config.h"
#include "util.h"

enum { ISPM_NR, ISPM_DP, ISPM_YSHP, ISPM_BSHP, ISPM_N };

/* controlled fields (index = bit number in the masks below) */
enum {
    IF_NR_EN, IF_NR_OP, IF_NR_THRESH,
    IF_DP_DYN_EN,
    IF_YS_EN, IF_YS_OP, IF_YS_TEXTURE, IF_YS_EDGE,
    IF_BS_EN,
    IF_N
};
#define IF_BIT(f) (1u << (f))
#define IF_ALL    ((1u << IF_N) - 1)

typedef struct { unsigned valid; HI_U32 v[IF_N]; } isp_vals_t;    /* robcat's values (bit set = known) */
typedef struct { unsigned mask;  HI_U32 v[IF_N]; } isp_target_t;  /* bit set = enforced */

const char *isp_mod_name(int m);           /* nr | dp | yuv_sharpen | bayer_sharpen */
const char *isp_mod_mpi(int m, int set);   /* HI_MPI_ISP_{Get,Set}...Attr */
size_t      isp_mod_size(int m);
unsigned    isp_mod_fields(int m);         /* IF_BIT mask of the module's fields */
const char *isp_field_name(int f);         /* config-style name, also used in state files */
int         isp_field_mod(int f);
int         isp_field_by_name(const char *name);
HI_U32      isp_field_get(int f, const void *mod_struct);
void        isp_field_set(int f, void *mod_struct, HI_U32 v);

/* every check of the module's Set MPI (open libisp mpi_isp.c of the Hi3519V101) */
int  isp_validate(int m, const void *s, char *err, size_t n);

/* target from config; returns 0 (all ISP keys are range-checked by cfg_set) */
void isp_build_target(const ae_cfg_t *c, isp_target_t *t);
void isp_apply(int m, void *s, const isp_target_t *t);
int  isp_diff(int m, const void *s, const isp_target_t *t, char *desc, size_t n);

/* Guarded Get: the struct is read into a buffer followed by ISP_GUARD pattern bytes.
 * A Get that writes past sizeof() (device struct larger than the SDK header) or leaves
 * a controlled field unwritten (probe: two patterns) or returns values its own Set
 * would refuse returns ISP_E_ABI with a message.  Backend errors are passed through. */
#define ISP_GUARD   1024
#define ISP_E_ABI   (-1000)
#define ISP_E_NOSYS (-38)                  /* backend has no such MPI (symbol missing / vreg) */
typedef int (*isp_get_fn)(int m, void *p);
int  isp_get_guarded(isp_get_fn get, int m, void *out, int probe, char *err, size_t n);

void isp_struct_to_json(int m, const void *s, sbuf_t *b);   /* the fields aetuner cares about */
void isp_target_to_json(const isp_target_t *t, sbuf_t *b);
void isp_vals_to_json(const isp_vals_t *v, sbuf_t *b);

#endif
