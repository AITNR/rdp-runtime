#include "rdp_runtime.h"
#include <atomic>
#include <chrono>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <unordered_map>

namespace {
using Clock = std::chrono::steady_clock;
std::atomic<uint64_t> next_id{1};
template<class T> bool valid(const T *p)
{
    return p && p->size >= sizeof(T) && p->abi == RDP_ABI_V1;
}
template<class T> T init()
{
    T out{};
    out.size = sizeof(T);
    out.abi = RDP_ABI_V1;
    return out;
}
rdp_handle allocate_id()
{
    auto id = next_id.load(std::memory_order_relaxed);
    while (id != std::numeric_limits<uint64_t>::max())
        if (next_id.compare_exchange_weak(id, id + 1, std::memory_order_relaxed))
            return id;
    return 0;
}
struct Session {
    std::mutex mutex;
    rdp_options_v1 options;
    std::string host, user, domain;
    void *link = nullptr;
    rdp_status_v1 state = init<rdp_status_v1>();
    Clock::time_point began;
    bool paused = false;

    explicit Session(const rdp_options_v1 &o)
        : options(o), host(o.host), user(o.user), domain(o.domain ? o.domain : "")
    {
        options.host = host.c_str();
        options.user = user.c_str();
        options.domain = domain.empty() ? nullptr : domain.c_str();
        state.generation = 1;
        state.requested_decode = o.decode_policy;
    }
};
bool valid_options(const rdp_options_v1 *o)
{
    return valid(o) && o->host && *o->host && o->user && *o->user && o->credential_ref
        && o->port >= 1 && o->port <= 65535 && o->width >= 320 && o->width <= 8192
        && o->height >= 200 && o->height <= 8192 && o->timeout_ms >= 1
        && o->timeout_ms <= 120000 && o->certificate_policy == RDP_CERTIFICATE_VERIFY
        && o->decode_policy == RDP_DECODE_SOFTWARE;
}
rdp_result begin(const rdp_backend_v1 &b, Session &s)
{
    s.began = Clock::now();
    s.paused = false;
    s.state.state = RDP_OPENING;
    s.state.width = s.state.height = s.state.effective_decode = 0;
    s.state.remote_session_id = 0;
    auto rc = b.open(b.user, &s.options, &s.link);
    s.state.last_error = rc == RDP_OK && !s.link ? RDP_BACKEND_ERROR : rc;
    if (s.state.last_error != RDP_OK)
        s.state.state = RDP_LOST;
    return s.state.last_error;
}
rdp_result close_link(const rdp_backend_v1 &b, Session &s)
{
    if (!s.link) return RDP_OK;
    auto rc = b.close(s.link);
    if (rc == RDP_OK) s.link = nullptr;
    return rc;
}
void refresh(const rdp_backend_v1 &b, Session &s)
{
    if (!s.link || s.state.state == RDP_LOST || s.state.state == RDP_CLOSING)
        return;
    auto live = init<rdp_status_v1>();
    const auto rc = b.poll(s.link, &live);
    if (rc != RDP_OK || live.state == RDP_LOST || live.state == RDP_CLOSED) {
        s.state.state = RDP_LOST;
        s.state.last_error = rc != RDP_OK ? rc
            : (live.last_error != RDP_OK ? live.last_error : RDP_TRANSPORT);
    } else if (live.state == RDP_READY && live.width && live.height) {
        s.state.state = s.paused ? RDP_PAUSED : RDP_READY;
        s.state.width = live.width;
        s.state.height = live.height;
        s.state.effective_decode = live.effective_decode;
        s.state.remote_session_id = live.remote_session_id;
    } else if (live.state != RDP_OPENING || s.state.state != RDP_OPENING) {
        s.state.state = RDP_LOST;
        s.state.last_error = RDP_BACKEND_ERROR;
    } else if (Clock::now() - s.began >= std::chrono::milliseconds(s.options.timeout_ms)) {
        (void)close_link(b, s);
        s.state.state = RDP_LOST;
        s.state.last_error = RDP_TIMEOUT;
    }
}
rdp_result state_for(const rdp_backend_v1 &b, Session &s, uint64_t generation, uint32_t expected)
{
    if (s.state.state == RDP_CLOSED) return RDP_STALE_HANDLE;
    if (s.state.generation != generation) return RDP_STALE_GENERATION;
    refresh(b, s);
    return s.link && s.state.state == expected ? RDP_OK : RDP_NOT_READY;
}
}

struct rdp_runtime {
    rdp_backend_v1 backend;
    std::mutex table;
    std::unordered_map<rdp_handle, std::shared_ptr<Session>> sessions;
    bool shutting_down = false;

    std::shared_ptr<Session> find(rdp_handle id)
    {
        std::lock_guard<std::mutex> guard(table);
        auto it = sessions.find(id);
        return it == sessions.end() ? nullptr : it->second;
    }
};

extern "C" rdp_result rdp_runtime_create(const rdp_backend_v1 *b, rdp_runtime **out)
{
    if (!out) return RDP_INVALID;
    *out = nullptr;
    if (!valid(b) || !b->open || !b->poll || !b->read_frame || !b->send_input
        || !b->set_paused || !b->close) return RDP_INVALID;
    try {
        auto r = std::make_unique<rdp_runtime>();
        r->backend = *b;
        *out = r.release();
        return RDP_OK;
    } catch (const std::bad_alloc &) { return RDP_NO_MEMORY; }
    catch (...) { return RDP_BACKEND_ERROR; }
}

extern "C" rdp_result rdp_open(rdp_runtime *r, const rdp_options_v1 *o, rdp_handle *out)
{
    if (!out) return RDP_INVALID;
    *out = 0;
    if (!r || !valid_options(o)) return RDP_INVALID;
    try {
        auto s = std::make_shared<Session>(*o);
        auto id = allocate_id();
        if (!id) return RDP_NO_MEMORY;
        std::lock_guard<std::mutex> guard(s->mutex);
        {
            std::lock_guard<std::mutex> table(r->table);
            if (r->shutting_down) return RDP_NOT_READY;
            r->sessions.emplace(id, s);
        }
        auto rc = begin(r->backend, *s);
        if (rc != RDP_OK && !s->link) {
            std::lock_guard<std::mutex> table(r->table);
            r->sessions.erase(id);
        } else {
            *out = id;
        }
        return rc;
    } catch (const std::bad_alloc &) { return RDP_NO_MEMORY; }
    catch (...) { return RDP_BACKEND_ERROR; }
}

extern "C" rdp_result rdp_poll(rdp_runtime *r, rdp_handle id, rdp_status_v1 *out)
{
    if (!r || !valid(out)) return RDP_INVALID;
    auto s = r->find(id);
    if (!s) return RDP_STALE_HANDLE;
    std::lock_guard<std::mutex> guard(s->mutex);
    if (s->state.state == RDP_CLOSED) return RDP_STALE_HANDLE;
    refresh(r->backend, *s);
    *out = s->state;
    return RDP_OK;
}

extern "C" rdp_result rdp_read_frame(rdp_runtime *r, rdp_handle id, uint64_t gen,
                                      uint8_t *dst, uint64_t capacity, rdp_frame_v1 *out)
{
    if (!r || !valid(out) || (!dst && capacity)) return RDP_INVALID;
    auto s = r->find(id);
    if (!s) return RDP_STALE_HANDLE;
    std::lock_guard<std::mutex> guard(s->mutex);
    *out = init<rdp_frame_v1>();
    auto rc = state_for(r->backend, *s, gen, RDP_READY);
    if (rc != RDP_OK) return rc;
    rc = r->backend.read_frame(s->link, dst, capacity, out);
    out->generation = gen;
    if (rc == RDP_OK && (out->format != RDP_FORMAT_BGRA8 || !out->sequence || !out->width
        || !out->height || out->stride < uint64_t(out->width) * 4u
        || out->bytes_required != uint64_t(out->stride) * out->height || out->bytes_required > capacity))
        return RDP_BACKEND_ERROR;
    return rc;
}

extern "C" rdp_result rdp_send_input(rdp_runtime *r, rdp_handle id, const rdp_input_v1 *input)
{
    if (!r || !valid(input)) return RDP_INVALID;
    auto s = r->find(id);
    if (!s) return RDP_STALE_HANDLE;
    std::lock_guard<std::mutex> guard(s->mutex);
    auto rc = state_for(r->backend, *s, input->generation, RDP_READY);
    if (rc != RDP_OK) return rc;
    if (input->kind == RDP_INPUT_KEY) {
        if (!input->key || input->key > 255 || input->down > 1 || input->extended > 1)
            return RDP_INVALID;
    } else if (input->kind == RDP_INPUT_MOUSE) {
        if (input->mouse < RDP_MOUSE_MOVE || input->mouse > RDP_MOUSE_RIGHT_UP
            || input->x >= s->state.width || input->y >= s->state.height) return RDP_INVALID;
    } else return RDP_INVALID;
    return r->backend.send_input(s->link, input);
}
static rdp_result set_paused(rdp_runtime *r, rdp_handle id, uint64_t gen, bool paused)
{
    if (!r) return RDP_INVALID;
    auto s = r->find(id);
    if (!s) return RDP_STALE_HANDLE;
    std::lock_guard<std::mutex> guard(s->mutex);
    const uint32_t target = paused ? RDP_PAUSED : RDP_READY;
    auto rc = state_for(r->backend, *s, gen, paused ? RDP_READY : RDP_PAUSED);
    if (rc != RDP_OK)
        return rc == RDP_NOT_READY && s->state.state == target
            ? RDP_OK : rc;
    rc = r->backend.set_paused(s->link, paused ? 1u : 0u);
    if (rc == RDP_OK) {
        s->paused = paused;
        s->state.state = paused ? RDP_PAUSED : RDP_READY;
    }
    return rc;
}
extern "C" rdp_result rdp_pause(rdp_runtime *r, rdp_handle id, uint64_t gen)
{ return set_paused(r, id, gen, true); }
extern "C" rdp_result rdp_resume(rdp_runtime *r, rdp_handle id, uint64_t gen)
{ return set_paused(r, id, gen, false); }

extern "C" rdp_result rdp_reconnect(rdp_runtime *r, rdp_handle id, uint64_t gen)
{
    if (!r) return RDP_INVALID;
    auto s = r->find(id);
    if (!s) return RDP_STALE_HANDLE;
    std::lock_guard<std::mutex> guard(s->mutex);
    if (s->state.state == RDP_CLOSED) return RDP_STALE_HANDLE;
    if (s->state.generation != gen) return RDP_STALE_GENERATION;
    refresh(r->backend, *s);
    if (s->state.state != RDP_LOST) return RDP_NOT_READY;
    if (s->state.last_error != RDP_TRANSPORT && s->state.last_error != RDP_TIMEOUT)
        return s->state.last_error != RDP_OK ? s->state.last_error : RDP_NOT_READY;
    if (gen == std::numeric_limits<uint64_t>::max()) return RDP_UNSUPPORTED;
    auto rc = close_link(r->backend, *s);
    if (rc != RDP_OK) return rc;
    ++s->state.generation;
    return begin(r->backend, *s);
}

extern "C" rdp_result rdp_close(rdp_runtime *r, rdp_handle id)
{
    if (!r || !id) return RDP_INVALID;
    auto s = r->find(id);
    if (!s) return RDP_OK;
    std::lock_guard<std::mutex> guard(s->mutex);
    if (s->state.state == RDP_CLOSED) return RDP_OK;
    s->state.state = RDP_CLOSING;
    auto rc = close_link(r->backend, *s);
    if (rc != RDP_OK) return rc;
    s->state.state = RDP_CLOSED;
    std::lock_guard<std::mutex> table(r->table);
    r->sessions.erase(id);
    return RDP_OK;
}

extern "C" rdp_result rdp_runtime_destroy(rdp_runtime *r)
{
    if (!r) return RDP_INVALID;
    // The caller has quiesced other callers. Do not allocate while closing.
    r->shutting_down = true;
    rdp_result outcome = RDP_OK;
    for (auto it = r->sessions.begin(); it != r->sessions.end();) {
        auto id = (it++)->first;
        auto rc = rdp_close(r, id);
        if (rc != RDP_OK) outcome = rc;
    }
    if (outcome == RDP_OK) delete r;
    return outcome;
}
