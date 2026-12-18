#include "rdp_runtime_win32.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <chrono>
#include <cstring>
#include <cstdlib>
#include <cwchar>
#include <future>
#include <iostream>
#include <thread>

#define REQUIRE(test) do { if (!(test)) { std::cerr << __LINE__ << ": " #test "\n"; std::abort(); } } while (0)

struct Listener {
    SOCKET sock = INVALID_SOCKET;
    uint16_t port = 0;
    Listener()
    {
        sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        REQUIRE(sock != INVALID_SOCKET);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        REQUIRE(bind(sock, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0);
        REQUIRE(listen(sock, 1) == 0);
        int n = sizeof(addr);
        REQUIRE(getsockname(sock, reinterpret_cast<sockaddr*>(&addr), &n) == 0);
        port = ntohs(addr.sin_port);
    }
    Listener(const Listener &) = delete;
    Listener& operator=(const Listener &) = delete;
    ~Listener() { closesocket(sock); }
    bool accept_one() const
    {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(sock, &fds);
        timeval duration{5, 0};
        if (select(0, &fds, nullptr, nullptr, &duration) != 1) return false;
        sockaddr_in peer{};
        int n = sizeof(peer);
        auto client = accept(sock, reinterpret_cast<sockaddr*>(&peer), &n);
        if (client == INVALID_SOCKET) return false;
        closesocket(client); // Deliberately ends the TCP link without speaking any RDP.
        return peer.sin_family == AF_INET && peer.sin_addr.s_addr == htonl(INADDR_LOOPBACK);
    }
};
static rdp_result fixture_credential(void *, uint64_t ref, char *secret, uint32_t cap)
{
    const char dummy[] = "synthetic-never-authenticated";
    if ((ref != 1 && ref != 2) || sizeof(dummy) > cap) return RDP_AUTH;
    std::memcpy(secret, dummy, sizeof(dummy));
    return RDP_OK;
}
static rdp_options_v1 opts(uint16_t port, uint64_t ref)
{
    return {sizeof(rdp_options_v1), RDP_ABI_V1, "127.0.0.1", "not-a-user", nullptr,
            ref, port, 640, 480, 3000, RDP_CERTIFICATE_VERIFY, RDP_DECODE_SOFTWARE};
}
static void expect_lost(rdp_runtime *r, rdp_handle id)
{
    rdp_status_v1 s{sizeof(s), RDP_ABI_V1};
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + std::chrono::seconds(6);
    do {
        REQUIRE(rdp_poll(r, id, &s) == RDP_OK);
        if (s.state == RDP_LOST) break;
        REQUIRE(s.state == RDP_OPENING);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    } while (Clock::now() < deadline);
    REQUIRE(s.state == RDP_LOST && s.remote_session_id == 0);
    rdp_input_v1 attempted{sizeof(attempted), RDP_ABI_V1};
    attempted.generation = s.generation;
    attempted.kind = RDP_INPUT_KEY;
    attempted.key = 30;
    REQUIRE(rdp_send_input(r, id, &attempted) == RDP_NOT_READY);
}
int wmain(int argc, wchar_t **argv)
{
    REQUIRE(argc == 2 || argc == 3);
    const long rounds = argc == 3 ? std::wcstol(argv[2], nullptr, 10) : 1;
    REQUIRE(rounds > 0 && rounds <= 50);
    WSADATA ws{};
    REQUIRE(WSAStartup(MAKEWORD(2,2), &ws) == 0);
    rdp_win32_backend *native = nullptr;
    rdp_backend_v1 b{sizeof(b), RDP_ABI_V1};
    rdp_win32_options_v1 setup{sizeof(setup), RDP_ABI_V1, argv[1], nullptr, fixture_credential};
    REQUIRE(rdp_win32_backend_create(&setup, &native, &b) == RDP_OK);
    rdp_runtime *runtime = nullptr;
    REQUIRE(rdp_runtime_create(&b, &runtime) == RDP_OK);
    for (long round = 1; round <= rounds; ++round) {
        Listener left, right;
        auto left_result = std::async(std::launch::async, [&]{return left.accept_one();});
        auto right_result = std::async(std::launch::async, [&]{return right.accept_one();});
        auto a = opts(left.port, 1), c = opts(right.port, 2);
        rdp_handle i = 0, j = 0;
        REQUIRE(rdp_open(runtime, &a, &i) == RDP_OK);
        REQUIRE(rdp_open(runtime, &c, &j) == RDP_OK && i != j);
        REQUIRE(left_result.get() && right_result.get());
        expect_lost(runtime, i);
        expect_lost(runtime, j);
        rdp_result x = RDP_PENDING, y = RDP_PENDING;
        for (int n = 0; n < 30 && (x == RDP_PENDING || y == RDP_PENDING); ++n) {
            if (x == RDP_PENDING) x = rdp_close(runtime, i);
            if (y == RDP_PENDING) y = rdp_close(runtime, j);
            if (x == RDP_PENDING || y == RDP_PENDING)
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        REQUIRE(x == RDP_OK && y == RDP_OK);
        if (round <= 2 || round == rounds || round % 5 == 0) {
            DWORD handles = 0;
            REQUIRE(GetProcessHandleCount(GetCurrentProcess(), &handles));
            std::cout << "round=" << round << " process_handles=" << handles << "\n";
        }
    }
    REQUIRE(rdp_runtime_destroy(runtime) == RDP_OK);
    REQUIRE(rdp_win32_backend_destroy(native) == RDP_OK);
    WSACleanup();
    std::cout << "real bridge: loopback TCP failures isolated and cleaned; no RDP login or input\n";
}
