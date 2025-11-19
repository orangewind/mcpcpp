#include "net/socket.h"

#include <cstring>
#include <string>

#ifdef _WIN32
#  include <winsock2.h>
#  include <ws2tcpip.h>
#else
#  include <unistd.h>
#  include <fcntl.h>
#  include <sys/socket.h>
#  include <netinet/in.h>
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

} // namespace

Socket::Socket(mcp::EventSystem& es, int fd, const SocketOptions& opts)
    : es_(es),
      fd_(fd),
      options_(opts) {
    if (fd_ >= 0) {
        applyOptions(options_);
        // 注意：不能在构造函数中 shared_from_this()
        // selfHold_ = std::static_pointer_cast<Socket>(shared_from_this());
    }
}

Socket::~Socket() {
    close();
}

bool Socket::setNonBlocking(int fd) {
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

bool Socket::setCloseOnExec(int fd) {
#ifdef _WIN32
    (void)fd;
    // Windows 没有 FD_CLOEXEC 等价物，但进程模型不同，可忽略
    return true;
#else
    int flags = ::fcntl(fd, F_GETFD, 0);
    if (flags < 0) return false;
    if (::fcntl(fd, F_SETFD, flags | FD_CLOEXEC) < 0) return false;
    return true;
#endif
}

void Socket::applyOptions(const SocketOptions& opts) {
    if (fd_ < 0) return;

    if (opts.nonBlocking) {
        setNonBlocking(fd_);
    }
    if (opts.closeOnExec) {
        setCloseOnExec(fd_);
    }

    if (opts.recvBufSize > 0) {
        ::setsockopt(fd_, SOL_SOCKET, SO_RCVBUF,
                     reinterpret_cast<const char*>(&opts.recvBufSize),
                     static_cast<socklen_t>(sizeof(opts.recvBufSize)));
    }
    if (opts.sendBufSize > 0) {
        ::setsockopt(fd_, SOL_SOCKET, SO_SNDBUF,
                     reinterpret_cast<const char*>(&opts.sendBufSize),
                     static_cast<socklen_t>(sizeof(opts.sendBufSize)));
    }

    if (opts.reuseAddr) {
        int on = 1;
        ::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR,
                     reinterpret_cast<const char*>(&on),
                     static_cast<socklen_t>(sizeof(on)));
    }

#ifndef _WIN32
#  ifdef SO_REUSEPORT
    if (opts.reusePort) {
        int on = 1;
        ::setsockopt(fd_, SOL_SOCKET, SO_REUSEPORT,
                     &on,
                     static_cast<socklen_t>(sizeof(on)));
    }
#  else
    (void)opts.reusePort;
#  endif
#else
    (void)opts.reusePort;
#endif
}

void Socket::enableRead() {
    if (fd_ < 0 || evReadId_ != 0) return;

    std::weak_ptr<Socket> weak = shared_from_this();
    evReadId_ = es_.addEvent(
        fd_,
        mcp::EventType::READ,
        [weak](int /*fd*/, short /*events*/, void* /*arg*/) {
            auto sp = weak.lock();
            if (!sp) return;

            // 先让子类把数据读进来
            sp->handleReadable();

            // 然后再回调上层逻辑
            if (sp->onRead_) {
                sp->onRead_(sp);
            }
        },
        this,
        0
    );
}

void Socket::disableRead() {
    if (evReadId_ != 0) {
        es_.removeEvent(evReadId_);
        evReadId_ = 0;
    }
}

void Socket::enableWrite() {
    if (fd_ < 0 || evWriteId_ != 0) return;

    std::weak_ptr<Socket> weak = shared_from_this();
    evWriteId_ = es_.addEvent(
        fd_,
        mcp::EventType::WRITE,
        [weak](int /*fd*/, short /*events*/, void* /*arg*/) {
            auto sp = weak.lock();
            if (!sp) return;

            // 先让子类 flush 已有缓冲
            sp->handleWritable();

            // 如有需要，通知上层“可写”
            if (sp->onWritable_) {
                sp->onWritable_(sp);
            }
        },
        this,
        0
    );
}

void Socket::disableWrite() {
    if (evWriteId_ != 0) {
        es_.removeEvent(evWriteId_);
        evWriteId_ = 0;
    }
}

void Socket::notifyError(int err, const char* where) {
    if (onError_) {
        onError_(shared_from_this(), err,
                 std::string(where) + ": " + errnoMsg(err));
    }
}

void Socket::notifyCloseOnce() {
    if (onClose_) {
        auto cb = std::move(onClose_);
        onClose_ = nullptr;
        cb(shared_from_this());
    }
}

void Socket::close() {
    if (fd_ < 0) return;

    // 先注销事件
    if (evReadId_ != 0) {
        es_.removeEvent(evReadId_);
        evReadId_ = 0;
    }
    if (evWriteId_ != 0) {
        es_.removeEvent(evWriteId_);
        evWriteId_ = 0;
    }

    // 关闭 fd
    closeSocket(fd_);
    fd_ = -1;

    // 通知关闭
    notifyCloseOnce();

    // 释放自保
    selfHold_.reset();
}

} // namespace mcp::net