// Copied from the Baffa 2+ emulator (https://github.com/abaffa/baffa-2_emulator), GPL v2.
// Used here by the Super Serial Card (slot 2): the SSC 6551 talks to this modem.
// net.h - minimal portable TCP layer (Winsock 2 / POSIX sockets).
// Sockets are carried as intptr_t with -1 meaning "none" (INVALID_SOCKET == ~0 on Windows).
#pragma once
#include <cstdint>
#include <cstring>
#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX                  // keep windows.h from defining min()/max() macros
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #ifdef _MSC_VER
  #pragma comment(lib, "ws2_32.lib")   // Winsock: links even in hand-made .vcxproj
  #endif
  using net_sock = SOCKET;
  #define NET_SEND_FLAGS 0
#else
  #include <cerrno>
  #include <csignal>
  #include <fcntl.h>
  #include <netdb.h>
  #include <netinet/in.h>
  #include <netinet/tcp.h>
  #include <sys/select.h>
  #include <sys/socket.h>
  #include <unistd.h>
  using net_sock = int;
  #ifdef MSG_NOSIGNAL
    #define NET_SEND_FLAGS MSG_NOSIGNAL
  #else
    #define NET_SEND_FLAGS 0          // macOS: SIGPIPE ignored in netInit()
  #endif
#endif

namespace net {

constexpr intptr_t NONE = -1;
inline net_sock S(intptr_t s) { return static_cast<net_sock>(s); }

inline void init() {
    static bool done = [] {
#ifdef _WIN32
        WSADATA w; WSAStartup(MAKEWORD(2, 2), &w);
#else
        std::signal(SIGPIPE, SIG_IGN);
#endif
        return true;
    }();
    (void)done;
}

inline void close(intptr_t s) {
    if (s == NONE) return;
#ifdef _WIN32
    closesocket(S(s));
#else
    ::close(S(s));
#endif
}

inline void nonBlocking(intptr_t s) {
#ifdef _WIN32
    u_long one = 1; ioctlsocket(S(s), FIONBIO, &one);
#else
    fcntl(S(s), F_SETFL, fcntl(S(s), F_GETFL) | O_NONBLOCK);
#endif
}

inline bool wouldBlock() {
#ifdef _WIN32
    const int e = WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS;
#endif
}

inline void setInt(intptr_t s, int level, int opt, int v) {
    setsockopt(S(s), level, opt, reinterpret_cast<const char*>(&v), sizeof v);
}

// Blocking-with-timeout connect. Returns NONE on failure.
inline intptr_t connectTo(const std::string& host, const std::string& port, int timeoutSec) {
    addrinfo hints{}, *res = nullptr;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0) return NONE;
    intptr_t out = NONE;
    for (addrinfo* r = res; r && out == NONE; r = r->ai_next) {
        net_sock fd = socket(r->ai_family, r->ai_socktype, r->ai_protocol);
#ifdef _WIN32
        if (fd == INVALID_SOCKET) continue;
#else
        if (fd < 0) continue;
#endif
        nonBlocking(intptr_t(fd));
        if (::connect(fd, r->ai_addr, int(r->ai_addrlen)) == 0) { out = intptr_t(fd); break; }
        fd_set w, x; FD_ZERO(&w); FD_ZERO(&x); FD_SET(fd, &w); FD_SET(fd, &x);
        timeval tv{timeoutSec, 0};
        int err = 0;
#ifdef _WIN32
        int len = sizeof err;
#else
        socklen_t len = sizeof err;
#endif
        if (select(int(fd) + 1, nullptr, &w, &x, &tv) == 1 && FD_ISSET(fd, &w) &&
            getsockopt(fd, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &len) == 0 && err == 0)
            out = intptr_t(fd);
        else
            close(intptr_t(fd));
    }
    freeaddrinfo(res);
    return out;
}

inline intptr_t listenOn(int port) {
    net_sock s = socket(AF_INET, SOCK_STREAM, 0);
    setInt(intptr_t(s), SOL_SOCKET, SO_REUSEADDR, 1);
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons(uint16_t(port));
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || ::listen(s, 1) != 0) {
        close(intptr_t(s)); return NONE;
    }
    nonBlocking(intptr_t(s));
    return intptr_t(s);
}

inline intptr_t acceptOne(intptr_t ls) {
    net_sock s = accept(S(ls), nullptr, nullptr);
#ifdef _WIN32
    if (s == INVALID_SOCKET) return NONE;
#else
    if (s < 0) return NONE;
#endif
    nonBlocking(intptr_t(s));
    return intptr_t(s);
}

// >0 bytes, 0 = nothing yet, -1 = closed or error
inline int recvSome(intptr_t s, uint8_t* buf, int len) {
    const int n = int(::recv(S(s), reinterpret_cast<char*>(buf), len, 0));
    if (n > 0) return n;
    if (n < 0 && wouldBlock()) return 0;
    return -1;
}

inline bool sendAll(intptr_t s, const uint8_t* p, int len) {
    return ::send(S(s), reinterpret_cast<const char*>(p), len, NET_SEND_FLAGS) == len;
}

} // namespace net
