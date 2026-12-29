// socket.cpp - see socket.h. Windows needs ws2_32 linked.
#include "socket.h"

#include <cstdio>
#include <cstring>
#include <mutex>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
// Disables the WSAECONNRESET-on-next-recv behaviour after an ICMP
// port-unreachable, which otherwise breaks UDP clients on Windows.
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace ne::net {
namespace {

#ifdef _WIN32
using SocketHandle = SOCKET;
constexpr SocketHandle kBad = INVALID_SOCKET;
int LastError() { return WSAGetLastError(); }
bool WouldBlock(int e) { return e == WSAEWOULDBLOCK || e == WSAECONNRESET; }
#else
using SocketHandle = int;
constexpr SocketHandle kBad = -1;
int LastError() { return errno; }
bool WouldBlock(int e) { return e == EAGAIN || e == EWOULDBLOCK || e == ECONNRESET; }
#endif

std::string ErrorString(const char* what, int err) {
    char buf[256];
#ifdef _WIN32
    std::snprintf(buf, sizeof(buf), "%s failed (WSA error %d)", what, err);
#else
    std::snprintf(buf, sizeof(buf), "%s failed: %s (%d)", what, std::strerror(err), err);
#endif
    return buf;
}

// Refcounted WSAStartup (no-op on POSIX). A socket holds one ref while
// open; Address::Parse takes one for the duration of getaddrinfo.
#ifdef _WIN32
struct WinsockState {
    std::mutex mutex;
    int refs = 0;
};
WinsockState& State() { static WinsockState s; return s; }
#endif

bool WinsockAcquire() {
#ifdef _WIN32
    WinsockState& s = State();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (s.refs == 0) {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
    }
    ++s.refs;
#endif
    return true;
}
void WinsockRelease() {
#ifdef _WIN32
    WinsockState& s = State();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (s.refs > 0 && --s.refs == 0) WSACleanup();
#endif
}

sockaddr_in ToSockaddr(const Address& a) {
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(a.port);
    sa.sin_addr.s_addr = htonl(a.ipv4);
    return sa;
}
Address FromSockaddr(const sockaddr_in& sa) {
    return {uint32_t(ntohl(sa.sin_addr.s_addr)),
            ntohs(sa.sin_port)};
}

bool ParseDottedQuad(const std::string& host, uint32_t& out) {
    unsigned parts[4];
    size_t pos = 0;
    for (int i = 0; i < 4; ++i) {
        if (pos >= host.size() || host[pos] < '0' || host[pos] > '9') return false;
        unsigned v = 0;
        int digits = 0;
        while (pos < host.size() && host[pos] >= '0' && host[pos] <= '9') {
            v = v * 10 + unsigned(host[pos] - '0');
            ++pos;
            if (++digits > 3 || v > 255) return false;
        }
        parts[i] = v;
        if (i < 3) {
            if (pos >= host.size() || host[pos] != '.') return false;
            ++pos;
        }
    }
    if (pos != host.size()) return false;
    out = (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];
    return true;
}

} // namespace

std::string Address::ToString() const {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u:%u",
                  (ipv4 >> 24) & 0xFF, (ipv4 >> 16) & 0xFF,
                  (ipv4 >> 8) & 0xFF, ipv4 & 0xFF, unsigned(port));
    return buf;
}

bool Address::Parse(const std::string& host, uint16_t port, Address& out) {
    if (host.empty() || host == "0.0.0.0" || host == "*") {
        out = {0u, port};
        return true;
    }
    if (host == "localhost") {
        out = {0x7F000001u, port};
        return true;
    }
    uint32_t quad = 0;
    if (ParseDottedQuad(host, quad)) {
        out = {quad, port};
        return true;
    }
    if (!WinsockAcquire()) return false;
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* res = nullptr;
    bool ok = false;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &res) == 0 && res) {
        const sockaddr_in* sa = reinterpret_cast<const sockaddr_in*>(res->ai_addr);
        out = {uint32_t(ntohl(sa->sin_addr.s_addr)), port};
        ok = true;
    }
    if (res) freeaddrinfo(res);
    WinsockRelease();
    return ok;
}

UdpSocket::~UdpSocket() { Close(); }

UdpSocket::UdpSocket(UdpSocket&& o) noexcept : handle_(o.handle_) {
    o.handle_ = kInvalid;
}
UdpSocket& UdpSocket::operator=(UdpSocket&& o) noexcept {
    if (this != &o) {
        Close();
        handle_ = o.handle_;
        o.handle_ = kInvalid;
    }
    return *this;
}

bool UdpSocket::Open(uint16_t port, std::string& error, bool enableBroadcast) {
    Close();
    error.clear();
    if (!WinsockAcquire()) {
        error = "WSAStartup failed";
        return false;
    }
    SocketHandle s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == kBad) {
        error = ErrorString("socket", LastError());
        WinsockRelease();
        return false;
    }
    auto fail = [&](const char* what) {
        error = ErrorString(what, LastError());
#ifdef _WIN32
        closesocket(s);
#else
        ::close(s);
#endif
        WinsockRelease();
        return false;
    };
    int yes = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR,
               reinterpret_cast<const char*>(&yes), int(sizeof(yes)));
    if (enableBroadcast)
        setsockopt(s, SOL_SOCKET, SO_BROADCAST,
                   reinterpret_cast<const char*>(&yes), int(sizeof(yes)));
#ifdef _WIN32
    u_long nonBlocking = 1;
    if (ioctlsocket(s, FIONBIO, &nonBlocking) != 0) return fail("ioctlsocket(FIONBIO)");
    BOOL connReset = FALSE;
    DWORD bytesReturned = 0;
    WSAIoctl(s, SIO_UDP_CONNRESET, &connReset,
             DWORD(sizeof(connReset)),
             nullptr, 0, &bytesReturned, nullptr, nullptr); // best effort
#else
    int flags = fcntl(s, F_GETFL, 0);
    if (flags < 0 || fcntl(s, F_SETFL, flags | O_NONBLOCK) < 0)
        return fail("fcntl(O_NONBLOCK)");
#endif
    sockaddr_in sa = ToSockaddr(Address::Any(port));
    if (bind(s, reinterpret_cast<const sockaddr*>(&sa),
             int(sizeof(sa))) != 0)
        return fail("bind");
    handle_ = static_cast<uintptr_t>(s);
    return true;
}

void UdpSocket::Close() {
    if (handle_ == kInvalid) return;
    SocketHandle s = static_cast<SocketHandle>(handle_);
    handle_ = kInvalid;
#ifdef _WIN32
    closesocket(s);
#else
    ::close(s);
#endif
    WinsockRelease();
}

uint16_t UdpSocket::LocalPort() const {
    if (!IsOpen()) return 0;
    sockaddr_in sa{};
#ifdef _WIN32
    int len = int(sizeof(sa));
#else
    socklen_t len = sizeof(sa);
#endif
    if (getsockname(static_cast<SocketHandle>(handle_),
                    reinterpret_cast<sockaddr*>(&sa), &len) != 0)
        return 0;
    return ntohs(sa.sin_port);
}

bool UdpSocket::SetBroadcast(bool enable) {
    if (!IsOpen()) return false;
    int v = enable ? 1 : 0;
    return setsockopt(static_cast<SocketHandle>(handle_), SOL_SOCKET, SO_BROADCAST,
                      reinterpret_cast<const char*>(&v), int(sizeof(v))) == 0;
}

bool UdpSocket::SetBuffers(int recvBytes, int sendBytes) {
    if (!IsOpen()) return false;
    bool ok = true;
    if (recvBytes > 0)
        ok = setsockopt(static_cast<SocketHandle>(handle_), SOL_SOCKET, SO_RCVBUF,
                        reinterpret_cast<const char*>(&recvBytes),
                        int(sizeof(recvBytes))) == 0 && ok;
    if (sendBytes > 0)
        ok = setsockopt(static_cast<SocketHandle>(handle_), SOL_SOCKET, SO_SNDBUF,
                        reinterpret_cast<const char*>(&sendBytes),
                        int(sizeof(sendBytes))) == 0 && ok;
    return ok;
}

bool UdpSocket::Send(const Address& to, const uint8_t* data, size_t size) {
    if (!IsOpen() || !data || size == 0 || size > 65507) return false;
    sockaddr_in sa = ToSockaddr(to);
#ifdef _WIN32
    int n = sendto(static_cast<SocketHandle>(handle_),
                   reinterpret_cast<const char*>(data), int(size), 0,
                   reinterpret_cast<const sockaddr*>(&sa),
                   int(sizeof(sa)));
    return n == int(size);
#else
    ssize_t n = sendto(static_cast<SocketHandle>(handle_), data, size, 0,
                       reinterpret_cast<const sockaddr*>(&sa), sizeof(sa));
    return n == ssize_t(size);
#endif
}

int UdpSocket::Recv(Address& from, uint8_t* buf, size_t cap) {
    if (!IsOpen() || !buf || cap == 0) return -1;
    sockaddr_in sa{};
#ifdef _WIN32
    int len = int(sizeof(sa));
    int n = recvfrom(static_cast<SocketHandle>(handle_),
                     reinterpret_cast<char*>(buf), int(cap), 0,
                     reinterpret_cast<sockaddr*>(&sa), &len);
    if (n == SOCKET_ERROR) return WouldBlock(LastError()) ? 0 : -1;
#else
    socklen_t len = sizeof(sa);
    ssize_t n = recvfrom(static_cast<SocketHandle>(handle_), buf, cap, 0,
                         reinterpret_cast<sockaddr*>(&sa), &len);
    if (n < 0) return WouldBlock(LastError()) ? 0 : -1;
#endif
    from = FromSockaddr(sa);
    return int(n);
}

} // namespace ne::net
