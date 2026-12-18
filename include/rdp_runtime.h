#ifndef AITNR_RDP_RUNTIME_H
#define AITNR_RDP_RUNTIME_H

/* Experimental v1 C ABI. No platform headers or third-party types. */
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define RDP_ABI_V1 1u
typedef struct rdp_runtime rdp_runtime;
typedef uint64_t rdp_handle;
typedef int32_t rdp_result;
enum {
    RDP_OK = 0, RDP_PENDING = 1, RDP_INVALID = -1, RDP_STALE_HANDLE = -2,
    RDP_STALE_GENERATION = -3, RDP_NOT_READY = -4, RDP_BUFFER_TOO_SMALL = -5,
    RDP_TIMEOUT = -6, RDP_AUTH = -7, RDP_CERTIFICATE = -8,
    RDP_UNSUPPORTED = -9, RDP_DECODE = -10, RDP_TRANSPORT = -11,
    RDP_NO_MEMORY = -12, RDP_BACKEND_ERROR = -13
};
enum { RDP_OPENING = 1, RDP_READY, RDP_PAUSED, RDP_LOST, RDP_CLOSING, RDP_CLOSED };
enum { RDP_FORMAT_BGRA8 = 1, RDP_INPUT_KEY = 1, RDP_INPUT_MOUSE = 2 };
enum { RDP_CERTIFICATE_VERIFY = 1, RDP_DECODE_SOFTWARE = 1 };
enum { RDP_MOUSE_MOVE = 1, RDP_MOUSE_LEFT_DOWN, RDP_MOUSE_LEFT_UP,
       RDP_MOUSE_RIGHT_DOWN, RDP_MOUSE_RIGHT_UP };

typedef struct rdp_options_v1 {
    uint32_t size, abi;
    const char *host, *user, *domain; /* UTF-8; copied by open(). */
    uint64_t credential_ref;        /* Opaque caller ID, never a password. */
    uint32_t port, width, height, timeout_ms;
    uint32_t certificate_policy, decode_policy;
} rdp_options_v1;

typedef struct rdp_status_v1 {
    uint32_t size, abi;
    uint64_t generation, remote_session_id; /* 0 = unknown, not a handle */
    uint32_t state, width, height, requested_decode, effective_decode;
    rdp_result last_error;
} rdp_status_v1;

typedef struct rdp_frame_v1 {
    uint32_t size, abi;
    uint64_t generation, sequence, monotonic_ns, bytes_required;
    uint32_t width, height, stride, format;
} rdp_frame_v1;

typedef struct rdp_input_v1 {
    uint32_t size, abi;
    uint64_t generation;
    uint32_t kind, x, y;
    uint32_t key, down, extended;
    uint32_t mouse; /* RDP_MOUSE_* */
} rdp_input_v1;

/*
 * An instance can have more than one connection. Per-connection calls are
 * serialized; calls on different connections may overlap. Backends must not
 * call back into the runtime or throw across its C ABI. An adapter may own
 * native callbacks; the consumer polls instead of running on those threads.
 * open returns OK and owns a connection, or error and NULL. close returns OK
 * and frees it only after native callbacks/resources drain. On PENDING or
 * error the connection must stay alive for a later close.
 */
typedef struct rdp_backend_v1 {
    uint32_t size, abi;
    void *user;
    rdp_result (*open)(void *, const rdp_options_v1 *, void **);
    rdp_result (*poll)(void *, rdp_status_v1 *);
    rdp_result (*read_frame)(void *, uint8_t *, uint64_t, rdp_frame_v1 *);
    rdp_result (*send_input)(void *, const rdp_input_v1 *);
    rdp_result (*set_paused)(void *, uint32_t);
    rdp_result (*close)(void *);
} rdp_backend_v1;

/* The backend user context must outlive the runtime. Destroy requires all
 * callers quiesced and invalidates the pointer only on OK. Retry on PENDING. */
rdp_result rdp_runtime_create(const rdp_backend_v1 *, rdp_runtime **);
rdp_result rdp_runtime_destroy(rdp_runtime *);
rdp_result rdp_open(rdp_runtime *, const rdp_options_v1 *, rdp_handle *);
rdp_result rdp_poll(rdp_runtime *, rdp_handle, rdp_status_v1 *);
rdp_result rdp_read_frame(rdp_runtime *, rdp_handle, uint64_t generation,
                          uint8_t *, uint64_t capacity, rdp_frame_v1 *);
rdp_result rdp_send_input(rdp_runtime *, rdp_handle, const rdp_input_v1 *);
rdp_result rdp_pause(rdp_runtime *, rdp_handle, uint64_t generation);
rdp_result rdp_resume(rdp_runtime *, rdp_handle, uint64_t generation);
/* Explicit retry only; never replays earlier input. */
rdp_result rdp_reconnect(rdp_runtime *, rdp_handle, uint64_t generation);
/* Local disconnect, not remote logoff. Closing an unknown nonzero ID is a no-op. */
rdp_result rdp_close(rdp_runtime *, rdp_handle);

#ifdef __cplusplus
}
#endif
#endif
