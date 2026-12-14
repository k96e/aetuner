/* backend.h - AE access backends (handoff spec 5.6) */
#ifndef AE_BACKEND_H
#define AE_BACKEND_H

#include "ae_abi.h"

struct ae_backend {
    const char *name;
    int  (*open)(void);
    int  (*get_exp)(ISP_EXPOSURE_ATTR_S *);
    int  (*set_exp)(const ISP_EXPOSURE_ATTR_S *);
    int  (*get_route_ex)(ISP_AE_ROUTE_EX_S *);
    int  (*set_route_ex)(const ISP_AE_ROUTE_EX_S *);
    int  (*get_route)(ISP_AE_ROUTE_S *);
    int  (*set_route)(const ISP_AE_ROUTE_S *);   /* present for completeness; aetuner never calls it */
    int  (*query)(ISP_EXP_INFO_S *);
    /* optional: called periodically by the main loop (mock uses it to emulate robcat) */
    void (*tick)(long long now_ms);
};

/* return values: 0 = OK, otherwise HI_ERR_* (u32 cast to int) or -errno */

#ifndef AE_NO_MPI
extern const struct ae_backend be_mpi;
#endif
#ifndef AE_NO_VREG
extern const struct ae_backend be_vreg;
#endif
#ifndef AE_NO_MOCK
extern const struct ae_backend be_mock;
void mock_configure(int revert_period_s, int iso_jitter, int race);   /* race -1 = keep */
#endif

const struct ae_backend *backend_by_name(const char *name);
const char *backend_list(void);

#endif
