/* Compile-only check: the public Hi3519V101 SDK header (V1.0.5.0, nearest
 * available to the device's V1.0.4.0) against the offsets recovered from the
 * device's lib_hiae.so and libisp.so.  Same cross compiler + flags as the product build.
 * Build: make abicheck  (a compile error == layout mismatch). */
#include <stddef.h>
#include "hi_comm_isp.h"
#define AE_OFS(T, m, v, why)  _Static_assert(offsetof(T, m) == (v), "SDK vs device: " #T "." #m " " why);
#define AE_SIZE(T, v, why)     _Static_assert(sizeof(T) == (v), "SDK vs device: sizeof " #T " " why);
#include "abi_expect.h"
#include "isp_abi_expect.h"
int abi_sdkcheck_ok;
