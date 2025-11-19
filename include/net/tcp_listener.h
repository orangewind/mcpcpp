#ifndef MCP_NET_TCP_LISTENER_H
#define MCP_NET_TCP_LISTENER_H

#include <functional>
#include <string>

#include "net/tcp_socket.h"

namespace mcp::net {

using NewConnectionCallback = std::function<void(const TcpSocketPtr& conn)>;

// TCP 监听器：负责 bind/listen/accept
class TcpListener {
public:
    explicit TcpListener(mcp::EventSystem& es);
    ~TcpListener();

    // 绑定并监听，host 可以为空或 "0.0.0.0"/"::"
    bool listen(const std::string& host, uint16_t port, int backlog = 128, bool reusePort = false);

    bool start();
    void stop();

    void onNewConnection(NewConnectionCallback cb) { onNewConn_ = std::move(cb); }
    void onError(ErrorCallback cb) { onError_ = std::move(cb); }

private:
    void handleAccept();

    mcp::EventSystem& es_;
    int listenFd_{-1};
    int evAcceptId_{0};

    NewConnectionCallback onNewConn_;
    ErrorCallback onError_;
};

} // namespace mcp::net

#endif // MCP_NET_TCP_LISTENER_H