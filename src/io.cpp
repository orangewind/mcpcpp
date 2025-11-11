#include "io.h"

#include <event2/util.h>

#include <cerrno>
#include <cstring>
#include <string>
#include <system_error>

#ifdef _WIN32
#  include <winsock2.h>
#  include <ws2tcpip.h>
#else
#  include <fcntl.h>
#  include <netinet/in.h>
#  include <netinet/tcp.h>
#  include <sys/socket.h>
#  include <sys/types.h>
#  include <sys/uio.h>
#  include <netdb.h>
#  include <unistd.h>
#endif

namespace mcp::io {

// ===== Buffer =====

ssize_t Buffer::readFd(int fd) {
    char extrabuf[65536];
    struct iovec vec[2];

    const size_t writable = writableBytes();
    vec[0].iov_base = (void*)(buf_.data() + w_);
    vec[0].iov_len = writable;
    vec[1].iov_base = extrabuf;
    vec[1].iov_len = sizeof(extrabuf);

    const int iovcnt = writable > 0 ? 2 : 1;
    ssize_t n = ::readv(fd, vec, iovcnt);
    if (n < 0) {
        return -1;
    } else if (static_cast<size_t>(n) <= writable) {
        w_ += n;
    } else {
        w_ = buf_.size();
        append(extrabuf, static_cast<size_t>(n) - writable);
    }
    return n;
}

ssize_t Buffer::writeFd(int fd) {
    const size_t nread = readableBytes();
    if (nread == 0) return 0;
    ssize_t n = ::send(fd, peek(), nread, 0);
    if (n > 0) {
        retrieve(static_cast<size_t>(n));
    }
    return n;
}

// ===== Helpers =====
static std::string errnoMsg(int err) {
#ifdef _WIN32
    char buf[256];
    strerror_s(buf, sizeof(buf), err);
    return std::string(buf);
#else
    return std::string(std::strerror(err));
#endif
}

static bool setNonBlocking(int fd) {
    return evutil_make_socket_nonblocking(fd) == 0;
}

static bool setCloseOnExec(int fd) {
    return evutil_make_socket_closeonexec(fd) == 0;
}

static void closeSocket(int fd) {
    evutil_closesocket(fd);
}

static bool setTcpNoDelay(int fd, bool on) {
    int val = on ? 1 : 0;
    return ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (char*)&val, sizeof(val)) == 0;
}

#ifndef _WIN32
static bool setReusePort(int fd, bool on) {
#ifdef SO_REUSEPORT
    int val = on ? 1 : 0;
    return ::setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &val, sizeof(val)) == 0;
#else
    (void)fd; (void)on;
    return true;
#endif
}
#endif

// ===== TcpConnection =====

TcpConnection::TcpConnection(IoService& io, int fd, const TcpConnectionOptions& opts)
    : io_(io), fd_(fd), options_(opts) {
    if (fd_ >= 0) {
        state_ = State::Connected;
    } else {
        state_ = State::Connecting;
    }
}

TcpConnectionPtr TcpConnection::adopt(IoService& io, int fd, const TcpConnectionOptions& opts) {
    auto sp = std::shared_ptr<TcpConnection>(new TcpConnection(io, fd, opts));
    sp->selfHold_ = sp;
    sp->setSocketOptions(opts);
    sp->start();
    return sp;
}

static int createNonblockingTcpSocket(int family) {
    int fd = static_cast<int>(::socket(family, SOCK_STREAM, 0));
    if (fd < 0) return -1;
    if (!setNonBlocking(fd)) { closeSocket(fd); return -1; }
    setCloseOnExec(fd);
    return fd;
}

TcpConnectionPtr TcpConnection::connect(IoService& io,
                                        const std::string& host,
                                        uint16_t port,
                                        int connectTimeoutMs,
                                        const TcpConnectionOptions& opts) {
    addrinfo hints{};
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_UNSPEC;
#ifdef AI_ADDRCONFIG
    hints.ai_flags = AI_ADDRCONFIG;
#endif

    char portStr[16];
    std::snprintf(portStr, sizeof(portStr), "%u", static_cast<unsigned>(port));

    addrinfo* res = nullptr;
    int gai = ::getaddrinfo(host.c_str(), portStr, &hints, &res);
    if (gai != 0) {
        return nullptr;
    }

    int fd = -1;
    for (addrinfo* ai = res; ai; ai = ai->ai_next) {
        fd = createNonblockingTcpSocket(ai->ai_family);
        if (fd < 0) continue;

        if (::connect(fd, ai->ai_addr, static_cast<socklen_t>(ai->ai_addrlen)) == 0) {
            // Connected immediately
            break;
        } else {
#ifdef _WIN32
            int err = WSAGetLastError();
            if (err == WSAEWOULDBLOCK || err == WSAEINPROGRESS || err == WSAEALREADY) {
                // In progress
                break;
            }
#else
            if (errno == EINPROGRESS || errno == EALREADY) {
                break;
            }
#endif
            closeSocket(fd);
            fd = -1;
            continue;
        }
    }
    ::freeaddrinfo(res);
    if (fd < 0) {
        return nullptr;
    }

    auto sp = std::shared_ptr<TcpConnection>(new TcpConnection(io, fd, opts));
    sp->selfHold_ = sp;
    sp->setSocketOptions(opts);

    // Still connecting?
    int soerr = 0;
    socklen_t slen = sizeof(soerr);
    if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, (char*)&soerr, &slen) != 0) soerr = errno;
    if (soerr == 0) {
        sp->state_ = State::Connected;
        sp->start();
        return sp;
    }

    // Register WRITE to complete connect
    sp->state_ = State::Connecting;
    sp->evWriteId_ = io.eventSystem().addEvent(
        fd,
        mcp::EventType::WRITE,
        [weak = std::weak_ptr<TcpConnection>(sp)](int fd, short events, void* arg) {
            auto sp2 = weak.lock();
            if (!sp2) return;
            sp2->handleConnectWritable(events);
        },
        sp.get(),
        0
    );

    if (connectTimeoutMs > 0) {
        sp->evConnTimeoutId_ = io.eventSystem().addEvent(
            -1,
            mcp::EventType::TIMEOUT,
            [weak = std::weak_ptr<TcpConnection>(sp)](int, short, void*) {
                auto sp2 = weak.lock();
                if (!sp2) return;
                sp2->handleConnectTimeout(0);
            },
            sp.get(),
            connectTimeoutMs
        );
    }

    return sp;
}

TcpConnection::~TcpConnection() {
    // Ensure resources are released
    close();
}

void TcpConnection::setSocketOptions(const TcpConnectionOptions& opts) {
    if (fd_ < 0) return;
    if (opts.tcpNoDelay) setTcpNoDelay(fd_, true);
    if (opts.keepAlive) {
        int on = 1;
        ::setsockopt(fd_, SOL_SOCKET, SO_KEEPALIVE, (char*)&on, sizeof(on));
#ifndef _WIN32
        if (opts.keepAliveIdleSec > 0) {
#ifdef TCP_KEEPIDLE
            ::setsockopt(fd_, IPPROTO_TCP, TCP_KEEPIDLE, &opts.keepAliveIdleSec, sizeof(int));
#endif
        }
        if (opts.keepAliveIntvlSec > 0) {
#ifdef TCP_KEEPINTVL
            ::setsockopt(fd_, IPPROTO_TCP, TCP_KEEPINTVL, &opts.keepAliveIntvlSec, sizeof(int));
#endif
        }
        if (opts.keepAliveCnt > 0) {
#ifdef TCP_KEEPCNT
            ::setsockopt(fd_, IPPROTO_TCP, TCP_KEEPCNT, &opts.keepAliveCnt, sizeof(int));
#endif
        }
#endif
    }
}

void TcpConnection::start() {
    if (fd_ < 0) return;

    // Register READ persistently
    enableRead();

    // If there is pending data to send (unlikely at start), ensure WRITE is enabled
    if (outBufSize_ > 0) enableWrite();
}

void TcpConnection::enableRead() {
    if (evReadId_ != 0 || fd_ < 0) return;
    evReadId_ = io_.eventSystem().addEvent(
        fd_,
        mcp::EventType::READ,
        [weak = std::weak_ptr<TcpConnection>(shared_from_this())](int fd, short events, void* arg) {
            auto sp = weak.lock();
            if (!sp) return;
            sp->handleReadable(events);
        },
        this,
        0
    );
}

void TcpConnection::disableRead() {
    if (evReadId_ != 0) {
        io_.eventSystem().removeEvent(evReadId_);
        evReadId_ = 0;
    }
}

void TcpConnection::enableWrite() {
    if (evWriteId_ != 0 || fd_ < 0) return;
    evWriteId_ = io_.eventSystem().addEvent(
        fd_,
        mcp::EventType::WRITE,
        [weak = std::weak_ptr<TcpConnection>(shared_from_this())](int fd, short events, void* arg) {
            auto sp = weak.lock();
            if (!sp) return;
            sp->handleWritable(events);
        },
        this,
        0
    );
}

void TcpConnection::disableWrite() {
    if (evWriteId_ != 0) {
        io_.eventSystem().removeEvent(evWriteId_);
        evWriteId_ = 0;
    }
}

void TcpConnection::handleConnectWritable(short) {
    if (state_ != State::Connecting) return;
    int err = 0;
    socklen_t len = sizeof(err);
    if (::getsockopt(fd_, SOL_SOCKET, SO_ERROR, (char*)&err, &len) != 0) {
#ifdef _WIN32
        err = WSAGetLastError();
#else
        err = errno;
#endif
    }
    // Cancel timeout watcher
    if (evConnTimeoutId_ != 0) {
        io_.eventSystem().removeEvent(evConnTimeoutId_);
        evConnTimeoutId_ = 0;
    }

    if (err != 0) {
        notifyError(err, "connect");
        close();
        return;
    }

    // Connected
    transitionTo(State::Connected);
    // From now on use regular WRITE readiness only when out buffer pending
    if (evWriteId_ != 0) {
        io_.eventSystem().removeEvent(evWriteId_);
        evWriteId_ = 0;
    }
    start();
}

void TcpConnection::handleConnectTimeout(short) {
    if (state_ != State::Connecting) return;
#ifdef _WIN32
    int err = WSAETIMEDOUT;
#else
    int err = ETIMEDOUT;
#endif
    notifyError(err, "connect-timeout");
    close();
}

void TcpConnection::handleReadable(short) {
    if (state_ != State::Connected) return;

    while (true) {
        ssize_t n = inBuf_.readFd(fd_);
        if (n > 0) {
            if (onRead_) onRead_(shared_from_this(), inBuf_);
            continue;
        } else if (n == 0) {
            // Peer closed
            close();
            return;
        } else {
#ifdef _WIN32
            int e = WSAGetLastError();
            if (e == WSAEWOULDBLOCK || e == WSAEINTR) break;
#else
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            if (errno == EINTR) continue;
#endif
            notifyError(errno, "read");
            close();
            return;
        }
    }
}

void TcpConnection::handleWritable(short) {
    if (state_ != State::Connected) return;
    while (outBufSize_ > 0) {
        const char* base = outBuf_.data() + outBufSent_;
        size_t len = outBuf_.size() - outBufSent_;
        ssize_t n = ::send(fd_, base, len, 0);
        if (n > 0) {
            outBufSent_ += static_cast<size_t>(n);
            outBufSize_ = outBuf_.size() - outBufSent_;
            if (outBufSize_ == 0) {
                // all sent
                outBuf_.clear();
                outBuf_.shrink_to_fit();
                outBufSent_ = 0;
                disableWrite();
                if (onWritable_) onWritable_(shared_from_this());
                break;
            }
            continue;
        } else if (n == 0) {
            // nothing sent; treat as wouldblock
            break;
        } else {
#ifdef _WIN32
            int e = WSAGetLastError();
            if (e == WSAEWOULDBLOCK) break;
            if (e == WSAEINTR) continue;
            notifyError(e, "send");
#else
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            if (errno == EINTR) continue;
            notifyError(errno, "send");
#endif
            close();
            return;
        }
    }
}

bool TcpConnection::send(const void* data, size_t len) {
    if (state_ != State::Connected) return false;
    if (len == 0) return true;

    // Fast path: try direct write if nothing pending
    if (outBufSize_ == 0) {
        ssize_t n = ::send(fd_, data, len, 0);
        if (n >= 0) {
            size_t sent = static_cast<size_t>(n);
            if (sent == len) {
                // All sent, notify writable for upstream to continue producing
                if (onWritable_) onWritable_(shared_from_this());
                return true;
            } else {
                // Queue the rest
                const char* p = static_cast<const char*>(data);
                outBuf_.assign(p + sent, p + len);
                outBufSent_ = 0;
                outBufSize_ = outBuf_.size();
                enableWrite();
                return true;
            }
        } else {
#ifdef _WIN32
            int e = WSAGetLastError();
            if (e != WSAEWOULDBLOCK && e != WSAEINTR) {
                notifyError(e, "send");
                close();
                return false;
            }
#else
            if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                notifyError(errno, "send");
                close();
                return false;
            }
#endif
            // would block: queue all
            const char* p = static_cast<const char*>(data);
            outBuf_.assign(p, p + len);
            outBufSent_ = 0;
            outBufSize_ = outBuf_.size();
            enableWrite();
            return true;
        }
    } else {
        // Already queued: append
        const char* p = static_cast<const char*>(data);
        outBuf_.insert(outBuf_.end(), p, p + len);
        outBufSize_ = outBuf_.size() - outBufSent_;
        enableWrite();
        return true;
    }
}

void TcpConnection::shutdownWrite() {
    if (fd_ >= 0) {
#ifdef _WIN32
        ::shutdown(fd_, SD_SEND);
#else
        ::shutdown(fd_, SHUT_WR);
#endif
    }
}

void TcpConnection::notifyError(int err, const char* where) {
    if (onError_) {
        onError_(shared_from_this(), err, std::string(where) + ": " + errnoMsg(err));
    }
}

void TcpConnection::notifyCloseOnce() {
    if (onClose_) {
        auto cb = std::move(onClose_);
        // Ensure only called once
        onClose_ = nullptr;
        cb(shared_from_this());
    }
}

void TcpConnection::transitionTo(State s) {
    state_ = s;
}

void TcpConnection::close() {
    if (state_ == State::Closed) return;
    state_ = State::Closing;

    if (evReadId_ != 0) { io_.eventSystem().removeEvent(evReadId_); evReadId_ = 0; }
    if (evWriteId_ != 0) { io_.eventSystem().removeEvent(evWriteId_); evWriteId_ = 0; }
    if (evConnTimeoutId_ != 0) { io_.eventSystem().removeEvent(evConnTimeoutId_); evConnTimeoutId_ = 0; }

    if (fd_ >= 0) {
        closeSocket(fd_);
        fd_ = -1;
    }

    state_ = State::Closed;
    notifyCloseOnce();

    // release self-hold
    selfHold_.reset();
}

// ===== TcpListener =====

TcpListener::TcpListener(IoService& io) : io_(io) {}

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
    if (gai != 0) return false;

    int fd = -1;
    for (addrinfo* ai = res; ai; ai = ai->ai_next) {
        fd = static_cast<int>(::socket(ai->ai_family, SOCK_STREAM, 0));
        if (fd < 0) continue;

        int one = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (char*)&one, sizeof(one));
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

    evAcceptId_ = io_.eventSystem().addEvent(
        listenFd_,
        mcp::EventType::READ,
        [this](int, short events, void* arg) {
            this->handleAccept(events);
        },
        this,
        0
    );
    return evAcceptId_ != 0;
}

void TcpListener::stop() {
    if (evAcceptId_ != 0) {
        io_.eventSystem().removeEvent(evAcceptId_);
        evAcceptId_ = 0;
    }
}

void TcpListener::handleAccept(short) {
    while (true) {
        sockaddr_storage ss{};
        socklen_t slen = sizeof(ss);
        int cfd = static_cast<int>(::accept(listenFd_, (sockaddr*)&ss, &slen));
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

        auto conn = TcpConnection::adopt(io_, cfd);
        if (onNewConn_) {
            onNewConn_(conn);
        } else {
            // No consumer: close immediately to avoid leak
            conn->close();
        }
    }
}

} // namespace mcp::io