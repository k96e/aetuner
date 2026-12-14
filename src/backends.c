/* backends.c - backend registry */
#include "backend.h"
#include <string.h>

static const struct ae_backend *const all[] = {
#ifndef AE_NO_MPI
    &be_mpi,
#endif
#ifndef AE_NO_VREG
    &be_vreg,
#endif
#ifndef AE_NO_MOCK
    &be_mock,
#endif
};

const struct ae_backend *backend_by_name(const char *name)
{
    for (unsigned i = 0; i < sizeof all / sizeof all[0]; i++)
        if (!strcmp(all[i]->name, name)) return all[i];
    return NULL;
}

const char *backend_list(void)
{
    return ""
#ifndef AE_NO_MPI
           "mpi "
#endif
#ifndef AE_NO_VREG
           "vreg "
#endif
#ifndef AE_NO_MOCK
           "mock"
#endif
        ;
}
