#ifndef AITNR_RDP_RUNTIME_WIN32_H
#define AITNR_RDP_RUNTIME_WIN32_H
#include "rdp_runtime.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif
typedef struct rdp_win32_backend rdp_win32_backend;

/* Write a NUL-terminated UTF-8 password into the caller-provided buffer.
 * The adapter wipes the temporary buffer immediately after connect returns.
 * A backend never obtains a credential from a command line or an environment value.
 * The resolver is allowed to be called concurrently for different connections. */
typedef rdp_result (*rdp_credential_resolver_v1)(void *, uint64_t, char *, uint32_t);
typedef struct rdp_win32_options_v1 {
    uint32_t size, abi;
    const wchar_t *native_directory; /* Explicit absolute path to a verified private bundle. */
    void *credential_context;
    rdp_credential_resolver_v1 resolve_credential;
} rdp_win32_options_v1;

/* Windows x64, fixed bridge ABI 1, CPU output, strict certificate/NLA.
 * One bundle path per process; an accepted module stays loaded until exit.
 * Destroy the runtime before disposing of this backend; an active link rejects disposal. */
rdp_result rdp_win32_backend_create(const rdp_win32_options_v1 *, rdp_win32_backend **,
                                     rdp_backend_v1 *);
rdp_result rdp_win32_backend_destroy(rdp_win32_backend *);
#ifdef __cplusplus
}
#endif
#endif
