// socket.h - minimal non-blocking UDP socket (IPv4), Winsock2 / POSIX.
//
// Windows: link ws2_32 (parent: add `ws2_32` to target_link_libraries
// under WIN32 in CMakeLists). No exceptions, no threads; poll Recv()
// from the game loop. RAII: destructor closes. Move-only.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace ne::net {

// IPv4 endpoint. `ipv4` is HOST byte order: 127.0.0.1 == 0x7F000001,
// 0.0.0.0 == 0 (any / invalid as a destination).
struct Address {
    uint32_t ipv4 = 0;
    uint16_t port = 0;

    bool operator==(const Address& o) const { return ipv4 == o.ipv4 && port == o.port; }
    bool operator!=(const Address& o) const { return !(*this == o); }
    bool IsValid() const { return ipv4 != 0 && port != 0; }
    std::string ToString() const; // "192.168.1.5:27960"

    static Address Loopback(uint16_t port) { return {0x7F000001u, port}; }
    static Address Broadcast(uint16_t port) { return {0xFFFFFFFFu, port}; }
    static Address Any(uint16_t port) { return {0u, port}; }

    // Accepts a dotted quad ("192.168.1.5"), "localhost", "" / "0.0.0.0"
    // (any), or a hostname resolved via getaddrinfo (first IPv4 result;
    // may block briefly on DNS - call at connect time, not per frame).
    static bool Parse(const std::string& host, uint16_t port, Address& out);
};

class UdpSocket {
public:
    UdpSocket() = default;
    ~UdpSocket();
    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;
    UdpSocket(UdpSocket&& o) noexcept;
    UdpSocket& operator=(UdpSocket&& o) noexcept;

    // Bind to INADDR_ANY:`port` (0 = ephemeral, see LocalPort()).
    // Non-blocking, SO_REUSEADDR. Reopening an open socket closes it first.
    bool Open(uint16_t port, std::string& error, bool enableBroadcast = false);
    void Close();
    bool IsOpen() const { return handle_ != kInvalid; }
    uint16_t LocalPort() const; // 0 if closed

    bool SetBroadcast(bool enable);
    // Best-effort kernel buffer sizing (bytes); false if closed/rejected.
    bool SetBuffers(int recvBytes, int sendBytes);

    // False on error (oversize, closed, unreachable route...). UDP send
    // success only means the datagram left this machine.
    bool Send(const Address& to, const uint8_t* data, size_t size);

    // Non-blocking receive. Returns bytes read (>0), 0 when no datagram
    // is waiting (would-block, incl. Windows ICMP port-unreachable
    // noise), -1 on a real error. Datagrams larger than `cap` are
    // truncated by the OS; callers should treat them as malformed.
    int Recv(Address& from, uint8_t* buf, size_t cap);

private:
    // SOCKET on Windows is UINT_PTR, fd on POSIX is int; store wide.
    static constexpr uintptr_t kInvalid = ~uintptr_t(0);
    uintptr_t handle_ = kInvalid;
};

} // namespace ne::net
