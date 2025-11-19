#include "net/tcp_listener.h"

#include <cstring>
#include <fcntl.h>

#ifdef _WIN32
#  include <winsock2.h>
#  include <ws2tcpip.h>
#else
#  include <unistd.h>
#  include <errno.h>
#  include <sys/types.h>
#  include <sys/socket.h>
#  include <netinet/in.h>
#  include <netdb.h>
#endif

namespace mcp::net {

namespace {

std::string errnoMsg(int err) {
#ifdef _WIN32
    char buf[256];
    FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, static_cast<DWORD>(err),
                   MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                   buf, static_cast<DWORD>(sizeof(buf)), nullptr);
    return std::string(buf);
#else
    return std::string(std::strerror(err));
#endif
}

void closeSocket(int fd) {
#ifdef _WIN32
    ::closesocket(fd);
#else
    ::close(fd);
#endif
}

bool setNonBlocking(int fd) {
#ifdef _WIN32
    u_long on = 1;
    return ::ioctlsocket(fd, FIONBIO, &on) == 0;
#else
    int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0) return false;
    if (::fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) return false;
    return true;
#endif
}

bool setCloseOnExec(int fd) {
#ifdef _WIN32
    (void)fd;
    return true;
#else
    int flags = ::fcntl(fd, F_GETFD, 0);
    if (flags < 0) return false;
    if (::fcntl(fd, F_SETFD, flags | FD_CLOEXEC) < 0) return false;
    return true;
#endif
}

#ifndef _WIN32
bool setReusePort(int fd, bool on) {
#  ifdef SO_REUSEPORT
    int v = on ? 1 : 0;
    return ::setsockopt(fd, SOL_SOCKET, SO_REUSEPORT,
                        &v, static_cast<socklen_t>(sizeof(v))) == 0;
#  else
    (void)fd; (void)on;
    return true;
#  endif
}
#endif

} // namespace

TcpListener::TcpListener(mcp::EventSystem& es)
    : es_(es) {}

TcpListener::~TcpListener() {
    stop();
    if (listenFd_ >= 0) {
        closeSocket(listenFd_);
        listenFd_ = -1;
    }
}

bool TcpListener::listen(const std::string& host, uint16_t port, int backlog, bool reusePort) {
    if (listenFd_ >= 0) return true;

    addrinfo hints{};
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;
    hints.ai_family = AF_UNSPEC;

    char portStr[16];
    std::snprintf(portStr, sizeof(portStr), "%u", static_cast<unsigned>(port));

    addrinfo* res = nullptr;
    int gai = ::getaddrinfo(host.empty() ? nullptr : host.c_str(), portStr, &hints, &res);
    if (gai != 0) {
        return false;
    }

    int fd = -1;
    for (addrinfo* ai = res; ai; ai = ai->ai_next) {
        fd = static_cast<int>(::socket(ai->ai_family, SOCK_STREAM, 0));
        if (fd < 0) continue;

        int one = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR,
                     reinterpret_cast<const char*>(&one),
                     static_cast<socklen_t>(sizeof(one)));
#ifndef _WIN32
        if (reusePort) setReusePort(fd, true);
#endif

        if (::bind(fd, ai->ai_addr, static_cast<socklen_t>(ai->ai_addrlen)) == 0) {
            if (::listen(fd, backlog) == 0) {
                break;
            }
        }
        closeSocket(fd);
        fd = -1;
    }

    ::freeaddrinfo(res);

    if (fd < 0) return false;

    if (!setNonBlocking(fd)) {
        closeSocket(fd);
        return false;
    }
    setCloseOnExec(fd);
    listenFd_ = fd;
    return true;
}

bool TcpListener::start() {
    if (listenFd_ < 0 || evAcceptId_ != 0) return false;

    evAcceptId_ = es_.addEvent(
        listenFd_,
        mcp::EventType::READ,
        [this](int /*fd*/, short /*events*/, void* /*arg*/) {
            handleAccept();
        },
        this,
        0
    );
    return evAcceptId_ != 0;
}

void TcpListener::stop() {
    if (evAcceptId_ != 0) {
        es_.removeEvent(evAcceptId_);
        evAcceptId_ = 0;
    }
}

void TcpListener::handleAccept() {
    if (listenFd_ < 0) return;

    while (true) {
        sockaddr_storage ss{};
        socklen_t slen = sizeof(ss);
        int cfd = static_cast<int>(::accept(listenFd_, reinterpret_cast<sockaddr*>(&ss), &slen));
        if (cfd < 0) {
#ifdef _WIN32
            int e = WSAGetLastError();
            if (e == WSAEWOULDBLOCK) break;
            if (onError_) onError_(nullptr, e, "accept: " + errnoMsg(e));
#else
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            if (errno == EINTR) continue;
            if (onError_) onError_(nullptr, errno, std::string("accept: ") + std::strerror(errno));
#endif
            break;
        }

        if (!setNonBlocking(cfd)) {
            closeSocket(cfd);
            continue;
        }
        setCloseOnExec(cfd);

        TcpSocketOptions opts;
        auto conn = TcpSocket::adopt(es_, cfd, opts);
        if (onNewConn_) {
            onNewConn_(conn);
        } else {
            // 没有用户接收新连接，避免泄漏，直接关闭
            conn->close();
        }
    }
}

} // namespace mcp::net