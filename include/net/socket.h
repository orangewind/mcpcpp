#ifndef MCP_NET_SOCKET_H
#define MCP_NET_SOCKET_H

#include <functional>
#include <memory>
#include <string>
#include <cstdint>

#include "event_system.h"

namespace mcp::net {

class Socket;
using SocketPtr = std::shared_ptr<Socket>;

// 回调签名
using ReadCallback     = std::function<void(const SocketPtr& sock)>;
using WritableCallback = std::function<void(const SocketPtr& sock)>;
using CloseCallback    = std::function<void(const SocketPtr& sock)>;
using ErrorCallback    = std::function<void(const SocketPtr& sock, int err, const std::string& msg)>;

// 通用 socket 选项
struct SocketOptions {
    bool nonBlocking{true};
    bool closeOnExec{true};

    int  recvBufSize{0};   // 0 = 不设置
    int  sendBufSize{0};   // 0 = 不设置
    bool reuseAddr{false};
    bool reusePort{false}; // 需要平台支持 SO_REUSEPORT
};

// 通用 Socket 抽象，管理 fd 与 EventSystem 注册的读写事件
class Socket : public std::enable_shared_from_this<Socket> {
public:
    Socket(mcp::EventSystem& es, int fd, const SocketOptions& opts = {});
    virtual ~Socket();

    int  fd() const { return fd_; }
    bool valid() const { return fd_ >= 0; }

    // 回调注册
    void onRead(ReadCallback cb)         { onRead_ = std::move(cb); }
    void onWritable(WritableCallback cb) { onWritable_ = std::move(cb); }
    void onClose(CloseCallback cb)       { onClose_ = std::move(cb); }
    void onError(ErrorCallback cb)       { onError_ = std::move(cb); }

    // 事件控制
    void enableRead();
    void disableRead();
    void enableWrite();
    void disableWrite();

    // 主动关闭
    virtual void close();

    // 发送数据（纯虚函数，由子类实现）
    virtual bool send(const void* data, size_t len) = 0;

protected:
    virtual void handleReadable() {}
    virtual void handleWritable() {}

    void notifyError(int err, const char* where);
    void notifyCloseOnce();

    // 应用通用 socket 选项
    void applyOptions(const SocketOptions& opts);

    // 内部 fd 设置
    static bool setNonBlocking(int fd);
    static bool setCloseOnExec(int fd);

    mcp::EventSystem& es_;
    int fd_{-1};

    int evReadId_{0};
    int evWriteId_{0};

    SocketOptions options_;

    ReadCallback     onRead_;
    WritableCallback onWritable_;
    CloseCallback    onClose_;
    ErrorCallback    onError_;

    // 自保，直到 close 时释放
    SocketPtr selfHold_;
};

} // namespace mcp::net

#endif