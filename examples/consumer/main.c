/* Standalone installed-SDK smoke. Deliberately refuses credentials before networking. */
#include "rdp_runtime_win32.h"
#include <stdio.h>

static rdp_result reject_credential(void *user, uint64_t ref, char *out, uint32_t cap)
{
    (void)user; (void)ref; (void)out; (void)cap;
    return RDP_AUTH;
}
int wmain(int argc, wchar_t **argv)
{
    if (argc != 2) return 2;
    rdp_win32_backend *windows = NULL;
    rdp_backend_v1 bridge = {sizeof(bridge), RDP_ABI_V1};
    const rdp_win32_options_v1 native = {sizeof(native), RDP_ABI_V1, argv[1], NULL, reject_credential};
    rdp_result rc = rdp_win32_backend_create(&native, &windows, &bridge);
    if (rc != RDP_OK) { fprintf(stderr, "bridge load: %d\n", rc); return 3; }

    rdp_runtime *runtime = NULL;
    rc = rdp_runtime_create(&bridge, &runtime);
    if (rc != RDP_OK) {
        rdp_win32_backend_destroy(windows);
        return 4;
    }
    const rdp_options_v1 session = {sizeof(session), RDP_ABI_V1,
        "127.0.0.1", "blocked-smoke-fixture", NULL, 1, 3389, 640, 480, 500,
        RDP_CERTIFICATE_VERIFY, RDP_DECODE_SOFTWARE};
    rdp_handle handle = 0;
    char oversized_host[257];
    for (int n = 0; n < 256; ++n) oversized_host[n] = 'x';
    oversized_host[256] = 0;
    rdp_options_v1 too_long = session;
    too_long.host = oversized_host;
    if (rdp_open(runtime, &too_long, &handle) != RDP_INVALID || handle) return 8;
    rc = rdp_open(runtime, &session, &handle);
    if (rdp_runtime_destroy(runtime) != RDP_OK) return 5;
    if (rdp_win32_backend_destroy(windows) != RDP_OK) return 6;
    if (rc != RDP_AUTH || handle) return 7;
    puts("installed C SDK loaded verified native bridge; resolver refused; no connection opened");
    return 0;
}
