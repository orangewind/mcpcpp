#include <iostream>
#include <string>
#include <csignal>

#include "event_system.h"
#include "net/tcp_listener.h"
#include "net/tcp_socket.h"

using namespace mcp;
using namespace mcp::net;

static EventSystem* g_es = nullptr;

#ifndef _WIN32
void signalHandler(int) {
    if (g_es) {
        std::cout << "[server] stopping event loop...\n";
        g_es->stop();
    }
}
#endif

int main(int argc, char* argv[]) {
    uint16_t port = 12345;
    if (argc > 1) {
        port = static_cast<uint16_t>(std::stoi(argv[1]));
    }

    EventSystem es;
    g_es = &es;

    if (!es.init()) {
        std::cerr << "[server] EventSystem init failed\n";
        return 1;
    }

#ifndef _WIN32
    std::signal(SIGINT,  signalHandler);
    std::signal(SIGTERM, signalHandler);
#endif

    TcpListener listener(es);

    // listener 错误回调
    listener.onError([](const SocketPtr& /*sock*/, int err, const std::string& msg) {
        std::cerr << "[server] listener error (" << err << "): " << msg << std::endl;
    });

    // 接受新连接
    listener.onNewConnection([&es](const TcpSocketPtr& conn) {
        std::cout << "[server] new connection, fd=" << conn->fd() << "\n";

        conn->onError([](const SocketPtr& s, int err, const std::string& msg) {
            std::cerr << "[server] conn error fd=" << s->fd()
                      << " err=" << err << " msg=" << msg << std::endl;
        });

        conn->onClose([](const SocketPtr& s) {
            std::cout << "[server] connection closed, fd=" << s->fd() << "\n";
        });

        // Echo 逻辑：读到多少就回显多少
        conn->onRead([conn](const SocketPtr& /*s*/) {
            Buffer& buf = conn->inputBuffer();
            if (buf.readableBytes() == 0) return;

            std::string data = buf.retrieveAllAsString();
            std::cout << "[server] recv from fd=" << conn->fd()
                      << " data: " << data;
            conn->send(data);
        });
    });

    if (!listener.listen("0.0.0.0", port)) {
        std::cerr << "[server] listen failed on port " << port << std::endl;
        return 1;
    }

    if (!listener.start()) {
        std::cerr << "[server] start listener failed\n";
        return 1;
    }

    std::cout << "[server] listening on port " << port << ", press Ctrl+C to stop\n";

    // 启动事件循环（前台阻塞）
    es.start(/*run_in_background=*/false);

    std::cout << "[server] event loop exited\n";
    return 0;
}