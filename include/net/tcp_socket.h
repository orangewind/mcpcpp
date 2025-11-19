#ifndef MCP_NET_TCP_SOCKET_H
#define MCP_NET_TCP_SOCKET_H

#include <string>
#include <vector>
#include <string_view>

#include "net/socket.h"

namespace mcp::net {

// TCP 专用选项
struct TcpSocketOptions : public SocketOptions {
    bool tcpNoDelay{true};
    bool keepAlive{false};
    int  keepAliveIdleSec{0};   // 连接在「完全空闲」多久之后，开始发送 keepalive 探测包
    int  keepAliveIntvlSec{0};  // 两次 keepalive 探测之间的间隔时间
    int  keepAliveCnt{0};       // 最多发送多少次 keepalive 探测都没收到回应，就认为连接已经断开
};

// 简单的动态缓冲，用于收发
class Buffer {
public:
    explicit Buffer(size_t initialCap = 4096);

    size_t readableBytes() const { return w_ - r_; }
    size_t writableBytes() const { return buf_.size() - w_; }
    const char* peek() const { return buf_.data() + r_; }

    void retrieve(size_t n);
    void retrieveAll();
    std::string retrieveAllAsString();

    void append(const void* data, size_t len);
    void append(std::string_view sv) { append(sv.data(), sv.size()); }

    // 从 fd 读数据，返回读到的字节数，0 = EOF，-1 = 错误（errno / WSAGetLastError）
    ssize_t readFd(int fd);

private:
    void ensureWritable(size_t len);
    void makeSpace(size_t len);

    std::vector<char> buf_;
    size_t r_;
    size_t w_;
};

// 表示一条 TCP 连接的 socket
class TcpSocket;
using TcpSocketPtr = std::shared_ptr<TcpSocket>;

class TcpSocket : public Socket {
public:
    // 接管已有的 fd（通常来自监听 accept）
    static TcpSocketPtr adopt(mcp::EventSystem& es, int fd, const TcpSocketOptions& opts = {});

    // 主动连接（客户端）
    static TcpSocketPtr connect(mcp::EventSystem& es,
                                const std::string& host,
                                uint16_t port,
                                int connectTimeoutMs = 0,
                                const TcpSocketOptions& opts = {});

    ~TcpSocket() override;

    bool connected() const { return state_ == State::Connected; }

    // 发送数据
    bool send(const void* data, size_t len) override;
    bool send(std::string_view sv) { return send(sv.data(), sv.size()); }

    // 半关闭/关闭
    void shutdownWrite();
    void close() override;

    Buffer& inputBuffer() { return inBuf_; }

protected:
    void handleReadable() override;
    void handleWritable() override;

private:
    enum class State { Connecting, Connected, Closing, Closed };

    TcpSocket(mcp::EventSystem& es, int fd, const TcpSocketOptions& opts);

    void setTcpOptions(const TcpSocketOptions& opts);
    void handleConnectWritable();
    void handleConnectTimeout();
    void transitionTo(State s) { state_ = s; }

    static int createNonblockingTcpSocket(int family);

    State state_{State::Connecting};

    int evConnTimeoutId_{0};

    Buffer inBuf_;
    std::vector<char> outBuf_;
    size_t outBufSent_{0};
    size_t outBufSize_{0};

    TcpSocketOptions tcpOpts_;
};

} // namespace mcp::net

#endif // MCP_NET_TCP_SOCKET_H