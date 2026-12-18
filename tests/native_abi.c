/* Compile against the original header; verify the actual loaded bridge path. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <wchar.h>
#include "ycn_rdp.h"

_Static_assert(sizeof(ycn_rdp_params) == 72, "parameter ABI");
_Static_assert(offsetof(ycn_rdp_params, host) == 0, "host offset");
_Static_assert(offsetof(ycn_rdp_params, port) == 8, "port offset");
_Static_assert(offsetof(ycn_rdp_params, username) == 16, "username offset");
_Static_assert(offsetof(ycn_rdp_params, password) == 32, "password offset");
_Static_assert(offsetof(ycn_rdp_params, desktop_width) == 40, "width offset");
_Static_assert(offsetof(ycn_rdp_params, allow_selfsigned) == 56, "certificate offset");
_Static_assert(offsetof(ycn_rdp_params, use_gfx) == 64, "graphics offset");
_Static_assert(sizeof(ycn_rdp_callbacks) == 40, "callback ABI");
_Static_assert(offsetof(ycn_rdp_callbacks, on_connected) == 0, "connected offset");
_Static_assert(offsetof(ycn_rdp_callbacks, on_disconnected) == 24, "disconnected offset");
_Static_assert(offsetof(ycn_rdp_callbacks, on_error) == 32, "error offset");

int wmain(int argc, wchar_t **argv)
{
    wchar_t expected[32768], actual[32768];
    if (argc != 2 || !GetFullPathNameW(argv[1], 32768, expected, NULL))
        return 2;

#ifdef RDP_LINK_IMPORT_LIBRARY
    uint32_t abi = ycn_rdp_decode_api_version();
    uint32_t caps = ycn_rdp_decode_capabilities();
    HMODULE mod = GetModuleHandleW(L"ycn_rdp.dll");
#else
    typedef uint32_t (*query_fn)(void);
    HMODULE mod = LoadLibraryExW(expected, NULL,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!mod) {
        fprintf(stderr, "LoadLibraryEx failed: %lu\n", GetLastError());
        return 3;
    }
    query_fn abi_query = (query_fn)GetProcAddress(mod, "ycn_rdp_decode_api_version");
    query_fn caps_query = (query_fn)GetProcAddress(mod, "ycn_rdp_decode_capabilities");
    if (!abi_query || !caps_query)
        return 4;
    uint32_t abi = abi_query();
    uint32_t caps = caps_query();
#endif

    if (!mod || !GetModuleFileNameW(mod, actual, 32768) || _wcsicmp(expected, actual))
        return 5;
    if (abi != 1u)
        return 6;
    wprintf(L"native-abi=1 capabilities=0x%lx module=%ls\n", (unsigned long)caps, actual);
    return 0;
}
