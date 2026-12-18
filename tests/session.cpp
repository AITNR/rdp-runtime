#include "rdp_runtime.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <future>
#include <iostream>
#include <mutex>
#include <new>
#include <thread>

#define REQUIRE(e) do { if (!(e)) { std::cerr << __LINE__ << ": " #e "\n"; std::abort(); } } while (0)
template<class T> static T abi() { T t{}; t.size=sizeof(T); t.abi=RDP_ABI_V1; return t; }

struct Fixture {
    std::atomic<bool> lost[2]{}, pending[2]{}, opening[2]{}, hold_input{false};
    std::atomic<uint32_t> keys[2]{}, opens{0}, closes{0};
    std::mutex lock;
    std::condition_variable event;
    bool blocked=false;
};
struct Link { Fixture* owner; size_t who; uint64_t frame=0; bool paused=false; };
static rdp_result open_mock(void *p, const rdp_options_v1 *o, void **out)
{
    auto f=static_cast<Fixture*>(p);
    if (o->credential_ref==3) return RDP_AUTH;
    if (o->credential_ref==4) return RDP_CERTIFICATE;
    auto l=new(std::nothrow) Link{f, static_cast<size_t>(o->credential_ref-1)};
    if (!l) return RDP_NO_MEMORY;
    f->opens++;
    *out=l;
    return RDP_OK;
}
static rdp_result poll_mock(void *p, rdp_status_v1 *s)
{
    auto l=static_cast<Link*>(p);
    s->state=l->owner->lost[l->who] ? RDP_LOST : l->owner->opening[l->who] ? RDP_OPENING : RDP_READY;
    s->last_error=s->state==RDP_LOST ? RDP_TRANSPORT : RDP_OK;
    s->width=640;
    s->height=480;
    s->effective_decode=RDP_DECODE_SOFTWARE;
    return RDP_OK;
}
static rdp_result frame_mock(void *p, uint8_t *dst, uint64_t capacity, rdp_frame_v1 *f)
{
    auto l=static_cast<Link*>(p);
    f->format=RDP_FORMAT_BGRA8; f->width=2; f->height=2; f->stride=8;
    f->bytes_required=16;
    if (capacity<16) return RDP_BUFFER_TOO_SMALL;
    f->sequence=++l->frame;
    std::memset(dst, static_cast<int>(l->who+1), 16);
    return RDP_OK;
}
static rdp_result input_mock(void *p, const rdp_input_v1 *)
{
    auto l=static_cast<Link*>(p); auto f=l->owner;
    if (l->who==0 && f->hold_input) {
        std::unique_lock<std::mutex> hold(f->lock);
        f->blocked=true;
        f->event.notify_all();
        f->event.wait(hold,[f]{return !f->hold_input;});
    }
    f->keys[l->who]++;
    return RDP_OK;
}
static rdp_result pause_mock(void *p, uint32_t pause)
{
    static_cast<Link*>(p)->paused=(pause!=0);
    return RDP_OK;
}
static rdp_result close_mock(void *p)
{
    auto l=static_cast<Link*>(p);
    if (l->owner->pending[l->who]) return RDP_PENDING;
    l->owner->closes++;
    delete l;
    return RDP_OK;
}
static rdp_options_v1 options(uint64_t ref)
{
    auto o=abi<rdp_options_v1>();
    o.host="mock.test"; o.user="fixture"; o.credential_ref=ref; o.port=3389;
    o.width=640; o.height=480; o.timeout_ms=3000;
    o.certificate_policy=RDP_CERTIFICATE_VERIFY; o.decode_policy=RDP_DECODE_SOFTWARE;
    return o;
}
int main()
{
    Fixture f;
    auto b=abi<rdp_backend_v1>();
    b.user=&f; b.open=open_mock; b.poll=poll_mock; b.read_frame=frame_mock;
    b.send_input=input_mock; b.set_paused=pause_mock; b.close=close_mock;
    rdp_runtime *r=nullptr, *other=nullptr;
    REQUIRE(rdp_runtime_create(&b,&r)==RDP_OK);
    REQUIRE(rdp_runtime_create(&b,&other)==RDP_OK);
    rdp_handle a=0,c=0, bad=100;
    auto aopt=options(1), copt=options(2), badopt=options(3), certopt=options(4);
    REQUIRE(rdp_open(r,&badopt,&bad)==RDP_AUTH && !bad);
    REQUIRE(rdp_open(r,&certopt,&bad)==RDP_CERTIFICATE && !bad);
    REQUIRE(rdp_open(r,&aopt,&a)==RDP_OK && rdp_open(r,&copt,&c)==RDP_OK && a!=c);
    auto s=abi<rdp_status_v1>();
    REQUIRE(rdp_poll(r,a,&s)==RDP_OK && s.state==RDP_READY && s.generation==1);
    REQUIRE(rdp_poll(other,a,&s)==RDP_STALE_HANDLE);
    REQUIRE(rdp_runtime_destroy(other)==RDP_OK);
    uint8_t pixels[16]{};
    auto frame=abi<rdp_frame_v1>();
    REQUIRE(rdp_read_frame(r,a,1,nullptr,0,&frame)==RDP_BUFFER_TOO_SMALL && frame.bytes_required==16);
    REQUIRE(rdp_read_frame(r,a,1,pixels,16,&frame)==RDP_OK && pixels[0]==1 && frame.generation==1);
    REQUIRE(rdp_read_frame(r,c,1,pixels,16,&frame)==RDP_OK && pixels[0]==2);
    auto key=abi<rdp_input_v1>();
    key.kind=RDP_INPUT_KEY; key.key=30; key.generation=1;
    REQUIRE(rdp_pause(r,a,1)==RDP_OK && rdp_pause(r,a,1)==RDP_OK);
    REQUIRE(rdp_send_input(r,a,&key)==RDP_NOT_READY);
    REQUIRE(rdp_send_input(r,c,&key)==RDP_OK);
    REQUIRE(rdp_resume(r,a,1)==RDP_OK);
    key.kind=RDP_INPUT_MOUSE; key.mouse=RDP_MOUSE_MOVE; key.x=640;
    REQUIRE(rdp_send_input(r,a,&key)==RDP_INVALID && f.keys[0]==0);
    key.kind=RDP_INPUT_KEY; f.hold_input=true;
    auto input=std::async(std::launch::async,[&]{return rdp_send_input(r,a,&key);});
    {
        std::unique_lock<std::mutex> l(f.lock);
        REQUIRE(f.event.wait_for(l,std::chrono::seconds(2),[&]{return f.blocked;}));
    }
    auto unaffected=std::async(std::launch::async,[&]{return rdp_send_input(r,c,&key);});
    REQUIRE(unaffected.wait_for(std::chrono::seconds(2))==std::future_status::ready
            && unaffected.get()==RDP_OK);
    f.hold_input=false; f.event.notify_all();
    REQUIRE(input.get()==RDP_OK);
    f.lost[0]=true; f.pending[0]=true;
    REQUIRE(rdp_poll(r,a,&s)==RDP_OK && s.state==RDP_LOST);
    REQUIRE(rdp_reconnect(r,a,1)==RDP_PENDING && f.opens==2);
    f.lost[0]=false; f.pending[0]=false;
    REQUIRE(rdp_reconnect(r,a,1)==RDP_OK && f.opens==3);
    REQUIRE(rdp_send_input(r,a,&key)==RDP_STALE_GENERATION && f.keys[0]==1);
    REQUIRE(rdp_read_frame(r,a,1,pixels,16,&frame)==RDP_STALE_GENERATION);
    REQUIRE(rdp_read_frame(r,a,2,pixels,16,&frame)==RDP_OK && frame.sequence==1);
    REQUIRE(rdp_close(r,a)==RDP_OK && rdp_close(r,a)==RDP_OK);
    REQUIRE(rdp_poll(r,a,&s)==RDP_STALE_HANDLE);
    REQUIRE(rdp_send_input(r,c,&key)==RDP_OK && f.keys[1]==3);
    f.pending[1]=true;
    REQUIRE(rdp_runtime_destroy(r)==RDP_PENDING);
    REQUIRE(rdp_open(r,&aopt,&bad)==RDP_NOT_READY && !bad);
    REQUIRE(rdp_send_input(r,c,&key)==RDP_NOT_READY);
    f.pending[1]=false;
    REQUIRE(rdp_runtime_destroy(r)==RDP_OK && f.closes==3);
    REQUIRE(rdp_runtime_create(&b,&r)==RDP_OK);
    f.opening[0]=true; aopt.timeout_ms=1;
    REQUIRE(rdp_open(r,&aopt,&a)==RDP_OK);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    REQUIRE(rdp_poll(r,a,&s)==RDP_OK && s.state==RDP_LOST && s.last_error==RDP_TIMEOUT);
    REQUIRE(rdp_runtime_destroy(r)==RDP_OK && f.closes==4);
    REQUIRE(rdp_runtime_create(&b,&r)==RDP_OK);
    f.opening[0]=false;
    auto old=a;
    for (int i=0; i<100; ++i) {
        REQUIRE(rdp_open(r,&aopt,&a)==RDP_OK && a!=old);
        REQUIRE(rdp_close(r,a)==RDP_OK);
        old=a;
    }
    REQUIRE(rdp_runtime_destroy(r)==RDP_OK && f.closes==104);
    std::cout << "session contract: ABI, dual isolation, lost/reconnect, timeout and close passed\n";
}
