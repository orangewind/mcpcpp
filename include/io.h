#pragma once

#include "event_system.h"

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include <cstdint>
#include <cstring>

namespace mcp::io {

// Simple dynamic buffer with separate read/write indices.
class Buffer {
public:
    explicit Buffer(size_t initialCap = 4096)
        : buf_(initialCap), r_(0), w_(0) {}

    size_t readableBytes() const { return w_ - r_; }
    size_t writableBytes() const { return buf_.size() - w_; }
    const char* peek() const { return buf_.data() + r_; }

    void retrieve(size_t n) {
        if (n >= readableBytes()) {
            retrieveAll();
        } else {
            r_ += n;
        }
    }

    void retrieveAll() {
        r_ = w_ = 0;
    }

    std::string retrieveAllAsString() {
        std::string s(peek(), readableBytes());
        retrieveAll();
        return s;
    }

    void append(const void* data, size_t len) {
        ensureWritable(len);
        std::memcpy(buf_.data() + w_, data, len);
        w_ += len;
    }

    void append(std::string_view sv) { append(sv.data(), sv.size()); }

    // Read into buffer from fd. Returns bytes read, 0 on EOF, -1 on error (errno set).
    // This does not loop; caller may loop until EAGAIN/EWOULDBLOCK.
    ssize_t readFd(int fd);

    // Write from buffer to fd. Returns bytes written, 0 if nothing, -1 on error.
    ssize_t writeFd(int fd);

private:
    void ensureWritable(size_t len) {
        if (writableBytes() >= len) return;
        makeSpace(len);
    }

    void makeSpace(size_t len) {
        if (writableBytes() + r_ >= len) {
            // Move readable data to front
            const size_t readable = readableBytes();
            if (readable) {
                std::memmove(buf_.data(), buf_.data() + r_, readable);
            }
            r_ = 0;
            w_ = readable;
        } else {
            buf_.resize(w_ + len);
        }
    }

    std::vector<char> buf_;
    size_t r_;
    size_t w_;
};

class TcpConnection;
class TcpListener;

// IO service holds a reference to EventSystem and is used to construct listeners and connections.
class IoService {
public:
    explicit IoService(mcp::EventSystem& es) : es_(es) {}

    mcp::EventSystem& eventSystem() { return es_; }
    struct event_base* base() const { return es_.getEventBase(); }

private:
    mcp::EventSystem& es_;
};

using TcpConnectionPtr = std::shared_ptr<TcpConnection>;

// Callbacks
using NewConnectionCallback = std::function<void(const TcpConnectionPtr& conn)>;
using ReadCallback         = std::function<void(const TcpConnectionPtr& conn, Buffer& in)>;
using WritableCallback     = std::function<void(const TcpConnectionPtr& conn)>;
using CloseCallback        = std::function<void(const TcpConnectionPtr& conn)>;
using ErrorCallback        = std::function<void(const TcpConnectionPtr& conn, int err, const std::string& msg)>;

struct TcpConnectionOptions {
    bool tcpNoDelay{true};
    bool keepAlive{false};
    int  keepAliveIdleSec{0};   // platform-specific
    int  keepAliveIntvlSec{0};  // platform-specific
    int  keepAliveCnt{0};       // platform-specific
    size_t highWatermark{0};    // 0 = disabled
    size_t lowWatermark{0};     // 0 = disabled
};

class TcpConnection : public std::enable_shared_from_this<TcpConnection> {
public:
    static TcpConnectionPtr adopt(IoService& io, int fd, const TcpConnectionOptions& opts = {});
    static TcpConnectionPtr connect(IoService& io,
                                    const std::string& host,
                                    uint16_t port,
                                    int connectTimeoutMs = 0,
                                    const TcpConnectionOptions& opts = {});

    ~TcpConnection();

    int fd() const { return fd_; }
    bool connected() const { return state_ == State::Connected; }

    // Callbacks
    void onRead(ReadCallback cb) { onRead_ = std::move(cb); }
    void onWritable(WritableCallback cb) { onWritable_ = std::move(cb); }
    void onClose(CloseCallback cb) { onClose_ = std::move(cb); }
    void onError(ErrorCallback cb) { onError_ = std::move(cb); }

    // Send data (queues and schedules write). Returns false if closed.
    bool send(const void* data, size_t len);
    bool send(std::string_view sv) { return send(sv.data(), sv.size()); }

    // Close gracefully (shutdown write) or hard close.
    void shutdownWrite();
    void close();

    // Access input/output buffers (read-only ref for input; output size for monitoring)
    Buffer& inputBuffer() { return inBuf_; }
    size_t outputPending() const { return outBufSize_; }

    // Internal: start read monitoring (automatically started on connect/adopt)
    void start();

private:
    friend class TcpListener;

    enum class State { Connecting, Connected, Closing, Closed };

    explicit TcpConnection(IoService& io, int fd, const TcpConnectionOptions& opts);

    void handleReadable(short events);
    void handleWritable(short events);
    void handleConnectWritable(short events);
    void handleConnectTimeout(short events);

    void enableRead();
    void disableRead();
    void enableWrite();
    void disableWrite();

    void setSocketOptions(const TcpConnectionOptions& opts);
    void transitionTo(State s);
    void notifyError(int err, const char* where);
    void notifyCloseOnce();

    IoService& io_;
    int fd_{-1};
    State state_{State::Connecting};

    int evReadId_{0};
    int evWriteId_{0};
    int evConnTimeoutId_{0};

    Buffer inBuf_;
    std::vector<char> outBuf_;   // contiguous send buffer
    size_t outBufSent_{0};       // bytes already sent from outBuf_
    size_t outBufSize_{0};       // cached size = outBuf_.size() - outBufSent_

    TcpConnectionOptions options_;

    // Callbacks
    ReadCallback onRead_;
    WritableCallback onWritable_;
    CloseCallback onClose_;
    ErrorCallback onError_;

    // Keep self alive while events are registered
    TcpConnectionPtr selfHold_;
};

class TcpListener {
public:
    explicit TcpListener(IoService& io);
    ~TcpListener();

    // Bind and listen on host:port. host can be empty or "0.0.0.0"/"::" for any.
    bool listen(const std::string& host, uint16_t port, int backlog = 128, bool reusePort = false);

    // Start/stop accepting
    bool start();
    void stop();

    void onNewConnection(NewConnectionCallback cb) { onNewConn_ = std::move(cb); }
    void onError(ErrorCallback cb) { onError_ = std::move(cb); }

private:
    void handleAccept(short events);

    IoService& io_;
    int listenFd_{-1};
    int evAcceptId_{0};
    NewConnectionCallback onNewConn_;
    ErrorCallback onError_;
};

} // namespace mcp::io