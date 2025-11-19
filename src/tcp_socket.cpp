#include "net/tcp_socket.h"

#include <cassert>
#include <cstring>
#include <cstdio>

#ifdef _WIN32
#  include <winsock2.h>
#  include <ws2tcpip.h>
#else
#  include <unistd.h>
#  include <sys/types.h>
#  include <sys/socket.h>
#  include <netinet/tcp.h>
#  include <netdb.h>
#  include <errno.h>
#  include <sys/uio.h>
#endif

namespace mcp::net {

// ===== Buffer 实现 =====

Buffer::Buffer(size_t initialCap)
    : buf_(initialCap),
      r_(0),
      w_(0) {}

void Buffer::retrieve(size_t n) {
    if (n >= readableBytes()) {
        retrieveAll();
    } else {
        r_ += n;
    }
}

void Buffer::retrieveAll() {
    r_ = w_ = 0;
}

std::string Buffer::retrieveAllAsString() {
    std::string s(peek(), readableBytes());
    retrieveAll();
    return s;
}

void Buffer::append(const void* data, size_t len) {
    ensureWritable(len);
    std::memcpy(buf_.data() + w_, data, len);
    w_ += len;
}

void Buffer::ensureWritable(size_t len) {
    if (writableBytes() >= len) return;
    makeSpace(len);
}

void Buffer::makeSpace(size_t len) {
    if (writableBytes() + r_ >= len) {
        // 把现有可读数据移动到前面
        size_t readable = readableBytes();
        if (readable > 0) {
            std::memmove(buf_.data(), buf_.data() + r_, readable);
        }
        r_ = 0;
        w_ = readable;
    } else {
        buf_.resize(w_ + len);
    }
}

ssize_t Buffer::readFd(int fd) {
#ifdef _WIN32
    char extrabuf[65536];
    WSABUF vec[2];

    size_t writable = writableBytes();
    vec[0].buf = buf_.data() + w_;
    vec[0].len = static_cast<ULONG>(writable);
    vec[1].buf = extrabuf;
    vec[1].len = static_cast<ULONG>(sizeof(extrabuf));

    DWORD bytesReceived = 0;
    DWORD flags = 0;
    int iovcnt = writable > 0 ? 2 : 1;
    int ret = ::WSARecv(fd, vec, iovcnt, &bytesReceived, &flags, nullptr, nullptr);
    if (ret == SOCKET_ERROR) {
        int e = WSAGetLastError();
        if (e == WSAEWOULDBLOCK || e == WSAEINTR) {
            return -1;
        }
        return -1;
    }
    ssize_t n = static_cast<ssize_t>(bytesReceived);
    if (n == 0) return 0;
    if (static_cast<size_t>(n) <= writable) {
        w_ += n;
    } else {
        w_ = buf_.size();
        append(extrabuf, static_cast<size_t>(n) - writable);
    }
    return n;
#else
    char extrabuf[65536];
    struct iovec vec[2];

    size_t writable = writableBytes();
    vec[0].iov_base = buf_.data() + w_;
    vec[0].iov_len  = writable;
    vec[1].iov_base = extrabuf;
    vec[1].iov_len  = sizeof(extrabuf);

    int iovcnt = writable > 0 ? 2 : 1;
    ssize_t n = ::readv(fd, vec, iovcnt);
    if (n < 0) {
        return -1;
    } else if (static_cast<size_t>(n) <= writable) {
        w_ += static_cast<size_t>(n);
    } else {
        w_ = buf_.size();
        append(extrabuf, static_cast<size_t>(n) - writable);
    }
    return n;
#endif
}

// ===== 辅助函数 =====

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

} // namespace

// ===== TcpSocket 实现 =====

TcpSocket::TcpSocket(mcp::EventSystem& es, int fd, const TcpSocketOptions& opts)
    : Socket(es, fd, opts),
      inBuf_(4096),
      tcpOpts_(opts) {
    if (fd_ >= 0) {
        state_ = State::Connected;
        setTcpOptions(tcpOpts_);
    } else {
        state_ = State::Connecting;
    }
}

TcpSocket::~TcpSocket() {
    close();
}

int TcpSocket::createNonblockingTcpSocket(int family) {
    int fd = static_cast<int>(::socket(family, SOCK_STREAM, 0));
    if (fd < 0) return -1;
    Socket::setNonBlocking(fd);
    Socket::setCloseOnExec(fd);
    return fd;
}

TcpSocketPtr TcpSocket::adopt(mcp::EventSystem& es, int fd, const TcpSocketOptions& opts) {
    auto sp = std::shared_ptr<TcpSocket>(new TcpSocket(es, fd, opts));
    sp->setTcpOptions(opts);
    // adopt 的连接视为已连接
    sp->state_ = State::Connected;
    sp->selfHold_ = sp;
    sp->enableRead();
    return sp;
}

TcpSocketPtr TcpSocket::connect(mcp::EventSystem& es,
                                const std::string& host,
                                uint16_t port,
                                int connectTimeoutMs,
                                const TcpSocketOptions& opts) {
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

        int ret = ::connect(fd, ai->ai_addr, static_cast<socklen_t>(ai->ai_addrlen));
        if (ret == 0) {
            // 立即连接成功
            break;
        } else {
#ifdef _WIN32
            int err = WSAGetLastError();
            if (err == WSAEWOULDBLOCK || err == WSAEINPROGRESS || err == WSAEALREADY) {
                // 正在连接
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

    auto sp = std::shared_ptr<TcpSocket>(new TcpSocket(es, fd, opts));
    sp->selfHold_ = sp;
    sp->setTcpOptions(opts);

    // 检查是否已经连上
    int soerr = 0;
    socklen_t slen = sizeof(soerr);
    if (::getsockopt(fd, SOL_SOCKET, SO_ERROR,
                     reinterpret_cast<char*>(&soerr), &slen) != 0) {
#ifdef _WIN32
        soerr = WSAGetLastError();
#else
        soerr = errno;
#endif
    }

    if (soerr == 0) {
        sp->state_ = State::Connected;
        sp->enableRead();
        return sp;
    }

    // 还在连接：注册 WRITE 事件完成连接
    sp->state_ = State::Connecting;

    std::weak_ptr<TcpSocket> weak = sp;
    sp->evWriteId_ = es.addEvent(
        fd,
        mcp::EventType::WRITE,
        [weak](int /*fd*/, short /*events*/, void* /*arg*/) {
            auto sp2 = weak.lock();
            if (!sp2) return;
            sp2->handleConnectWritable();
        },
        sp.get(),
        0
    );

    if (connectTimeoutMs > 0) {
        sp->evConnTimeoutId_ = es.addEvent(
            -1,
            mcp::EventType::TIMEOUT,
            [weak](int /*fd*/, short /*events*/, void* /*arg*/) {
                auto sp2 = weak.lock();
                if (!sp2) return;
                sp2->handleConnectTimeout();
            },
            sp.get(),
            connectTimeoutMs
        );
    }

    return sp;
}

void TcpSocket::setTcpOptions(const TcpSocketOptions& opts) {
    if (fd_ < 0) return;

    if (opts.tcpNoDelay) {
        int val = 1;
        ::setsockopt(fd_, IPPROTO_TCP, TCP_NODELAY,
                     reinterpret_cast<const char*>(&val),
                     static_cast<socklen_t>(sizeof(val)));
    }

    if (opts.keepAlive) {
        int on = 1;
        ::setsockopt(fd_, SOL_SOCKET, SO_KEEPALIVE,
                     reinterpret_cast<const char*>(&on),
                     static_cast<socklen_t>(sizeof(on)));
#ifndef _WIN32
        if (opts.keepAliveIdleSec > 0) {
#  ifdef TCP_KEEPIDLE
            ::setsockopt(fd_, IPPROTO_TCP, TCP_KEEPIDLE,
                         &opts.keepAliveIdleSec, sizeof(int));
#  endif
        }
        if (opts.keepAliveIntvlSec > 0) {
#  ifdef TCP_KEEPINTVL
            ::setsockopt(fd_, IPPROTO_TCP, TCP_KEEPINTVL,
                         &opts.keepAliveIntvlSec, sizeof(int));
#  endif
        }
        if (opts.keepAliveCnt > 0) {
#  ifdef TCP_KEEPCNT
            ::setsockopt(fd_, IPPROTO_TCP, TCP_KEEPCNT,
                         &opts.keepAliveCnt, sizeof(int));
#  endif
        }
#endif
    }
}

void TcpSocket::handleConnectWritable() {
    if (state_ != State::Connecting) return;

    int err = 0;
    socklen_t len = sizeof(err);
    if (::getsockopt(fd_, SOL_SOCKET, SO_ERROR,
                     reinterpret_cast<char*>(&err), &len) != 0) {
#ifdef _WIN32
        err = WSAGetLastError();
#else
        err = errno;
#endif
    }

    // 取消连接超时事件
    if (evConnTimeoutId_ != 0) {
        es_.removeEvent(evConnTimeoutId_);
        evConnTimeoutId_ = 0;
    }

    // 取消连接用的 WRITE 事件
    if (evWriteId_ != 0) {
        es_.removeEvent(evWriteId_);
        evWriteId_ = 0;
    }

    if (err != 0) {
        notifyError(err, "connect");
        close();
        return;
    }

    // 已连接
    transitionTo(State::Connected);
    enableRead();
}

void TcpSocket::handleConnectTimeout() {
    if (state_ != State::Connecting) return;
#ifdef _WIN32
    int err = WSAETIMEDOUT;
#else
    int err = ETIMEDOUT;
#endif
    notifyError(err, "connect-timeout");
    close();
}

void TcpSocket::handleReadable() {
    if (state_ != State::Connected) return;

    while (true) {
        ssize_t n = inBuf_.readFd(fd_);
        if (n > 0) {
            // 仅负责把数据读入 Buffer
            continue;
        } else if (n == 0) {
            // 对端关闭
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
            // 真实错误
#ifdef _WIN32
            notifyError(WSAGetLastError(), "read");
#else
            notifyError(errno, "read");
#endif
            close();
            return;
        }
    }
}

void TcpSocket::handleWritable() {
    if (state_ != State::Connected) return;

    while (outBufSize_ > 0) {
        const char* base = outBuf_.data() + outBufSent_;
        size_t len = outBuf_.size() - outBufSent_;

#ifdef _WIN32
        int n = ::send(fd_, base, static_cast<int>(len), 0);
        if (n > 0) {
            outBufSent_ += static_cast<size_t>(n);
            outBufSize_ = outBuf_.size() - outBufSent_;
            if (outBufSize_ == 0) {
                outBuf_.clear();
                outBuf_.shrink_to_fit();
                outBufSent_ = 0;
                disableWrite();
                break;
            }
            continue;
        } else if (n == 0) {
            break;
        } else {
            int e = WSAGetLastError();
            if (e == WSAEWOULDBLOCK) break;
            if (e == WSAEINTR) continue;
            notifyError(e, "send");
            close();
            return;
        }
#else
        ssize_t n = ::send(fd_, base, len, 0);
        if (n > 0) {
            outBufSent_ += static_cast<size_t>(n);
            outBufSize_ = outBuf_.size() - outBufSent_;
            if (outBufSize_ == 0) {
                outBuf_.clear();
                outBuf_.shrink_to_fit();
                outBufSent_ = 0;
                disableWrite();
                break;
            }
            continue;
        } else if (n == 0) {
            break;
        } else {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            if (errno == EINTR) continue;
            notifyError(errno, "send");
            close();
            return;
        }
#endif
    }
}

bool TcpSocket::send(const void* data, size_t len) {
    if (state_ != State::Connected) return false;
    if (len == 0) return true;

    const char* p = static_cast<const char*>(data);

    // 如果没有待发数据，先尝试直接发送
    if (outBufSize_ == 0) {
#ifdef _WIN32
        int n = ::send(fd_, p, static_cast<int>(len), 0);
        if (n >= 0) {
            size_t sent = static_cast<size_t>(n);
            if (sent == len) {
                // 全部发送成功
                return true;
            } else {
                outBuf_.assign(p + sent, p + len);
                outBufSent_ = 0;
                outBufSize_ = outBuf_.size();
                enableWrite();
                return true;
            }
        } else {
            int e = WSAGetLastError();
            if (e != WSAEWOULDBLOCK && e != WSAEINTR) {
                notifyError(e, "send");
                close();
                return false;
            }
            // would block: 全部入队
            outBuf_.assign(p, p + len);
            outBufSent_ = 0;
            outBufSize_ = outBuf_.size();
            enableWrite();
            return true;
        }
#else
        ssize_t n = ::send(fd_, p, len, 0);
        if (n >= 0) {
            size_t sent = static_cast<size_t>(n);
            if (sent == len) {
                return true;
            } else {
                outBuf_.assign(p + sent, p + len);
                outBufSent_ = 0;
                outBufSize_ = outBuf_.size();
                enableWrite();
                return true;
            }
        } else {
            if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                notifyError(errno, "send");
                close();
                return false;
            }
            outBuf_.assign(p, p + len);
            outBufSent_ = 0;
            outBufSize_ = outBuf_.size();
            enableWrite();
            return true;
        }
#endif
    } else {
        // 已经有排队数据：直接追加
        outBuf_.insert(outBuf_.end(), p, p + len);
        outBufSize_ = outBuf_.size() - outBufSent_;
        enableWrite();
        return true;
    }
}

void TcpSocket::shutdownWrite() {
    if (fd_ < 0) return;
#ifdef _WIN32
    ::shutdown(fd_, SD_SEND);
#else
    ::shutdown(fd_, SHUT_WR);
#endif
}

void TcpSocket::close() {
    if (state_ == State::Closed) return;
    state_ = State::Closing;

    if (evConnTimeoutId_ != 0) {
        es_.removeEvent(evConnTimeoutId_);
        evConnTimeoutId_ = 0;
    }

    Socket::close();  // 会关闭 fd、移除读写事件、调用 onClose
    state_ = State::Closed;
}

} // namespace mcp::net