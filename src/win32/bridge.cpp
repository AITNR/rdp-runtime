#include "rdp_runtime_win32.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <atomic>
#include <chrono>
#include <cstring>
#include <cwchar>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include "ycn_rdp.h"

namespace {
std::mutex loader;
std::wstring pinned_path;
constexpr unsigned max_path = 32768;
constexpr uint32_t pointer_flags[] = {0, 0x0800, 0x9000, 0x1000, 0xA000, 0x2000};
constexpr const wchar_t *shared_names[] = {
    L"ycn_rdp.dll", L"freerdp3.dll", L"freerdp-client3.dll", L"winpr3.dll",
    L"avcodec-63.dll", L"avutil-61.dll", L"swscale-10.dll", L"swresample-7.dll",
    L"libcrypto-3-x64.dll", L"libssl-3-x64.dll", L"legacy.dll", L"cjson.dll", L"z.dll"
};
bool loaded_beneath(const std::wstring &dir)
{
    wchar_t name[max_path];
    for (auto module : shared_names) {
        const auto h = GetModuleHandleW(module);
        if (!h) continue;
        const DWORD n = GetModuleFileNameW(h, name, max_path);
        if (!n || n >= max_path || _wcsicmp(name, (dir + L"\\" + module).c_str()))
            return false;
    }
    return true;
}
template<class T> bool bind(T &address, HMODULE dll, const char *name)
{
    const auto proc = GetProcAddress(dll, name);
    static_assert(sizeof(address) == sizeof(proc), "unsupported function pointer ABI");
    std::memcpy(&address, &proc, sizeof(address));
    return address != nullptr;
}
rdp_result map_error(int value)
{
    switch (value) {
    case YCN_OK: return RDP_OK;
    case YCN_ERR_INVALID_ARG: return RDP_INVALID;
    case YCN_ERR_NO_MEMORY: return RDP_NO_MEMORY;
    case YCN_ERR_SESSION_NOT_FOUND:
    case YCN_ERR_NOT_CONNECTED: return RDP_NOT_READY;
    default: return RDP_BACKEND_ERROR;
    }
}
}
struct rdp_win32_backend {
    HMODULE module = nullptr;
    rdp_win32_options_v1 opts{};
    std::atomic<uint32_t> active{0};
    decltype(&ycn_rdp_decode_api_version) version = nullptr;
    decltype(&ycn_rdp_connect_ex2) connect = nullptr;
    decltype(&ycn_rdp_disconnect_with_diagnostics_v1) disconnect = nullptr;
    decltype(&ycn_rdp_get_teardown_diagnostics_v1) teardown = nullptr;
    decltype(&ycn_rdp_copy_frame) copy = nullptr;
    decltype(&ycn_rdp_send_key) key = nullptr;
    decltype(&ycn_rdp_send_mouse) mouse = nullptr;
    decltype(&ycn_rdp_set_session_decode_paused_v1) pause = nullptr;
    ~rdp_win32_backend() { if (module) FreeLibrary(module); }
};
namespace {
struct Link {
    rdp_win32_backend *bridge;
    std::mutex sample;
    int id = 0;
    uint32_t width = 0, height = 0;
    uint64_t frame_number = 0, last_copy = 0;
    bool sampled = false;
    uint32_t state = RDP_OPENING;
    rdp_result error = RDP_OK;
    bool disconnect_requested = false;
    bool terminal_callback = false;
    explicit Link(rdp_win32_backend *b) : bridge(b) {}
};
void connected(void *u, int, uint32_t w, uint32_t h)
{
    auto l = static_cast<Link *>(u);
    std::lock_guard<std::mutex> guard(l->sample);
    l->width = w; l->height = h; l->state = RDP_READY;
}
void resized(void *u, int, uint32_t w, uint32_t h)
{
    auto l = static_cast<Link *>(u);
    std::lock_guard<std::mutex> guard(l->sample);
    l->width = w; l->height = h; l->last_copy = l->frame_number; l->sampled = false;
}
void framed(void *u, int, uint32_t w, uint32_t h, uint32_t)
{
    auto l = static_cast<Link *>(u);
    std::lock_guard<std::mutex> guard(l->sample);
    l->width = w; l->height = h; ++l->frame_number;
}
void disconnected(void *u, int, int reason, const char *)
{
    auto l = static_cast<Link *>(u);
    std::lock_guard<std::mutex> guard(l->sample);
    // This native callback fires before teardown completes.
    l->terminal_callback = true;
    l->error = l->state == RDP_READY && reason == YCN_DISCONNECT_REMOTE
        ? RDP_TRANSPORT : RDP_BACKEND_ERROR;
    l->state = RDP_LOST;
}
rdp_result open_native(void *p, const rdp_options_v1 *o, void **out)
{
    auto b = static_cast<rdp_win32_backend *>(p);
    *out = nullptr;
    // The pinned native bridge copies into fixed-size fields using _TRUNCATE.
    // Refuse oversized identities instead of connecting to a truncated target.
    if (strnlen_s(o->host, 256) == 256 || strnlen_s(o->user, 128) == 128
        || (o->domain && strnlen_s(o->domain, 128) == 128)) return RDP_INVALID;
    std::unique_ptr<Link> l(new (std::nothrow) Link(b));
    if (!l) return RDP_NO_MEMORY;
    struct Wipe {
        char value[256]{};
        ~Wipe() { SecureZeroMemory(value, sizeof(value)); }
    } secret;
    auto resolved = b->opts.resolve_credential(b->opts.credential_context, o->credential_ref,
                                                secret.value, static_cast<uint32_t>(sizeof(secret.value)));
    if (resolved != RDP_OK) return resolved;
    if (!std::memchr(secret.value, '\0', sizeof(secret.value)) || !secret.value[0])
        return RDP_AUTH;
    ycn_rdp_params args{};
    args.host = o->host; args.port = static_cast<uint16_t>(o->port);
    args.username = o->user; args.domain = o->domain; args.password = secret.value;
    args.desktop_width = o->width; args.desktop_height = o->height; args.color_depth = 32;
    args.use_nla = 1; args.allow_selfsigned = 0; args.enable_audio = 0; args.use_gfx = 1;
    ycn_rdp_callbacks callbacks{connected, framed, resized, disconnected, nullptr};
    const int rc = b->connect(&args, &callbacks, l.get(), YCN_DECODE_POLICY_SOFTWARE, 0);
    if (rc <= 0) return rc < 0 ? map_error(rc) : RDP_BACKEND_ERROR;
    l->id = rc;
    b->active.fetch_add(1, std::memory_order_relaxed);
    *out = l.release();
    return RDP_OK;
}
rdp_result poll_native(void *p, rdp_status_v1 *out)
{
    auto l = static_cast<Link *>(p);
    std::lock_guard<std::mutex> guard(l->sample);
    out->state = l->state;
    out->last_error = l->error;
    out->width = l->width; out->height = l->height;
    // The bridge has no evidence here of a remote logon ID or negotiated mode.
    out->remote_session_id = 0; out->effective_decode = 0;
    return RDP_OK;
}
rdp_result frame_native(void *p, uint8_t *dst, uint64_t size, rdp_frame_v1 *out)
{
    auto l = static_cast<Link *>(p);
    uint64_t observed;
    {
        std::lock_guard<std::mutex> guard(l->sample);
        observed = l->frame_number;
        if (!observed || observed <= l->last_copy) return RDP_NOT_READY;
    }
    uint8_t probe = 0;
    const bool query = !dst || !size;
    const auto cap = static_cast<uint32_t>(size > UINT32_MAX ? UINT32_MAX : size);
    const int rc = l->bridge->copy(l->id, query ? &probe : dst, query ? 1u : cap,
                                    &out->width, &out->height, &out->stride);
    out->bytes_required = static_cast<uint64_t>(out->stride) * out->height;
    out->format = RDP_FORMAT_BGRA8;
    if (rc == YCN_ERR_NO_MEMORY && out->bytes_required)
        return RDP_BUFFER_TOO_SMALL;
    if (rc != YCN_OK) return map_error(rc);
    if (query) return RDP_BUFFER_TOO_SMALL;
    {
        std::lock_guard<std::mutex> guard(l->sample);
        if (l->state != RDP_READY || l->frame_number != observed
            || l->width != out->width || l->height != out->height)
            return RDP_NOT_READY;   // Caller must discard the buffer on failure.
        l->last_copy = observed;
        l->sampled = true;
    }
    out->sequence = observed;
    out->monotonic_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    return RDP_OK;
}
rdp_result input_native(void *p, const rdp_input_v1 *in)
{
    auto l = static_cast<Link *>(p);
    {
        std::lock_guard<std::mutex> guard(l->sample);
        if (l->state != RDP_READY) return RDP_NOT_READY;
        if (in->kind == RDP_INPUT_MOUSE && (in->x >= l->width || in->y >= l->height
            || in->x > UINT16_MAX || in->y > UINT16_MAX || !l->sampled))
            return RDP_INVALID;
    }
    if (in->kind == RDP_INPUT_KEY)
        return map_error(l->bridge->key(l->id, in->down, in->extended, static_cast<uint16_t>(in->key)));
    return map_error(l->bridge->mouse(l->id, pointer_flags[in->mouse],
                     static_cast<uint16_t>(in->x), static_cast<uint16_t>(in->y)));
}
rdp_result pause_native(void *p, uint32_t pause)
{
    auto l = static_cast<Link *>(p);
    auto rc = map_error(l->bridge->pause(l->id, pause));
    if (rc == RDP_OK) {
        std::lock_guard<std::mutex> guard(l->sample);
        l->last_copy = l->frame_number;
        l->sampled = false;
    }
    return rc;
}
rdp_result close_native(void *p)
{
    auto l = static_cast<Link *>(p);
    auto b = l->bridge;
    ycn_rdp_teardown_diagnostics_v1 teardown{};
    if (!l->disconnect_requested) {
        ycn_rdp_disconnect_diagnostics_v1 status{};
        b->disconnect(l->id, &status);
        l->disconnect_requested = status.signal_stop_error == 0 && status.duplicate_stop_error == 0;
    }
    {
        std::lock_guard<std::mutex> guard(l->sample);
        if (!l->terminal_callback) return RDP_PENDING;
    }
    if (b->teardown(l->id, &teardown) == 1) return RDP_PENDING;
    b->active.fetch_sub(1, std::memory_order_relaxed);
    delete l;
    return RDP_OK;
}
}
extern "C" rdp_result rdp_win32_backend_create(const rdp_win32_options_v1 *o,
                                               rdp_win32_backend **out, rdp_backend_v1 *v)
{
    if (!out || !v || v->size < sizeof(*v) || v->abi != RDP_ABI_V1) return RDP_INVALID;
    *out = nullptr;
    if (!o || o->size < sizeof(*o) || o->abi != RDP_ABI_V1 || !o->native_directory
        || !o->resolve_credential) return RDP_INVALID;
    try {
        wchar_t full[max_path];
        const auto *supplied = o->native_directory;
        if (std::wcslen(supplied) < 3 || supplied[1] != L':' || (supplied[2] != L'\\' && supplied[2] != L'/'))
            return RDP_INVALID; // Do not use implicit, relative or network DLL search paths.
        const DWORD length = GetFullPathNameW(supplied, max_path, full, nullptr);
        if (length < 4 || length >= max_path) return RDP_INVALID;
        std::wstring dir(full,length);
        while (dir.back() == L'\\') dir.pop_back();
        const auto path = dir + L"\\ycn_rdp.dll";
        const DWORD attrs = GetFileAttributesW(path.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
            return RDP_INVALID;
        auto b = std::make_unique<rdp_win32_backend>();
        std::lock_guard<std::mutex> guard(loader);
        if ((!pinned_path.empty() && _wcsicmp(pinned_path.c_str(), path.c_str()))
            || !loaded_beneath(dir)) return RDP_UNSUPPORTED;
        b->module = LoadLibraryExW(path.c_str(), nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!b->module || !loaded_beneath(dir)) return RDP_UNSUPPORTED;
        if (!bind(b->version,b->module,"ycn_rdp_decode_api_version") || b->version() != 1
            || !bind(b->connect,b->module,"ycn_rdp_connect_ex2")
            || !bind(b->disconnect,b->module,"ycn_rdp_disconnect_with_diagnostics_v1")
            || !bind(b->teardown,b->module,"ycn_rdp_get_teardown_diagnostics_v1")
            || !bind(b->copy,b->module,"ycn_rdp_copy_frame")
            || !bind(b->key,b->module,"ycn_rdp_send_key")
            || !bind(b->mouse,b->module,"ycn_rdp_send_mouse")
            || !bind(b->pause,b->module,"ycn_rdp_set_session_decode_paused_v1")) return RDP_UNSUPPORTED;
        HMODULE pinned = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN,path.c_str(),&pinned)
            || pinned != b->module) return RDP_BACKEND_ERROR;
        pinned_path = path;
        b->opts = *o;
        b->opts.native_directory = nullptr;
        *v = {sizeof(*v), RDP_ABI_V1, b.get(), open_native, poll_native,
              frame_native, input_native, pause_native, close_native};
        *out = b.release();
        return RDP_OK;
    } catch (const std::bad_alloc &) { return RDP_NO_MEMORY; }
    catch (...) { return RDP_BACKEND_ERROR; }
}
extern "C" rdp_result rdp_win32_backend_destroy(rdp_win32_backend *p)
{
    if (!p) return RDP_INVALID;
    if (p->active.load(std::memory_order_relaxed)) return RDP_PENDING;
    delete p;
    return RDP_OK;
}
