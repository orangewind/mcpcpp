#include <iostream>
#include <string>
#include <thread>
#include <chrono>

#include "event_system.h"
#include "net/tcp_socket.h"

using namespace mcp;
using namespace mcp::net;

int main(int argc, char* argv[]) {
    std::string host = "127.0.0.1";
    uint16_t port = 12345;
    std::string payload = "hello from client\n";

    if (argc > 1) host = argv[1];
    if (argc > 2) port = static_cast<uint16_t>(std::stoi(argv[2]));
    if (argc > 3) payload = argv[3];

    EventSystem es;
    if (!es.init()) {
        std::cerr << "[client] EventSystem init failed\n";
        return 1;
    }

    TcpSocketOptions opts;
    opts.tcpNoDelay = true;

    auto conn = TcpSocket::connect(es, host, port, /*connectTimeoutMs=*/3000, opts);
    if (!conn) {
        std::cerr << "[client] connect() returned null\n";
        return 1;
    }

    conn->onError([](const SocketPtr& s, int err, const std::string& msg) {
        std::cerr << "[client] error fd=" << s->fd()
                  << " err=" << err << " msg=" << msg << std::endl;
    });

    conn->onClose([&es](const SocketPtr& s) {
        std::cout << "[client] connection closed, fd=" << s->fd() << "\n";
        // 连接关闭后停止事件循环
        es.stop();
    });

    // 收到服务器回显后打印并关闭连接
    conn->onRead([&es, conn](const SocketPtr& /*s*/) {
        Buffer& buf = conn->inputBuffer();
        if (buf.readableBytes() == 0) return;
        std::string data = buf.retrieveAllAsString();
        std::cout << "[client] recv echo: " << data << std::endl;

        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        conn->close();
    });

    // 连接建立后发送数据（如果还在 connecting 内部会排队）
    if (!conn->send(payload)) {
        std::cerr << "[client] send failed\n";
        return 1;
    }
    std::cout << "[client] sent: " << payload;

    // 使用 EventSystem::start() 启动事件循环
    es.start(/*run_in_background=*/false);

    std::cout << "[client] event loop exited\n";
    return 0;
}