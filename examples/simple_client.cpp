#include "event_system.h"
#include "io.h"

#include <iostream>
#include <string>
#include <chrono>
#include <thread>
#include <cerrno>

int main(int argc, char** argv) {
    std::string host = "127.0.0.1";
    uint16_t port = 9000;
    std::string message = "hello from client\n";

    if (argc >= 2) host = argv[1];
    if (argc >= 3) port = static_cast<uint16_t>(std::stoi(argv[2]));
    if (argc >= 4) message = argv[3];

    // 1) 初始化事件系统
    mcp::EventSystem es(/*enableThreadSupport*/true);
    if (!es.init()) {
        std::cerr << "EventSystem init failed\n";
        return 1;
    }
    mcp::io::IoService io(es);

    // 2) 异步连接
    auto conn = mcp::io::TcpConnection::connect(io, host, port, /*timeoutMs*/3000);
    if (!conn) {
        std::cerr << "connect start failed (DNS or socket)\n";
        return 1;
    }

    // 接收数据就打印，然后关闭并退出事件循环
    conn->onRead([&es](const mcp::io::TcpConnectionPtr& c, mcp::io::Buffer& in){
        auto data = in.retrieveAllAsString();
        std::cout << "[client] recv: " << data << std::endl;

        // 适当延迟后停止事件循环，确保 close 的回调等已处理
        es.stop();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        c->close();
    });

    conn->onWritable([](const mcp::io::TcpConnectionPtr&){
        // 可写时会被回调（比如之前因为阻塞而排队的数据已经发送完毕）
        std::cout << "[client] socket writable\n";
    });

    conn->onClose([](const mcp::io::TcpConnectionPtr&){
        std::cout << "[client] connection closed\n";
    });

    conn->onError([&es](const mcp::io::TcpConnectionPtr&, int err, const std::string& msg){
        // Ignore EBADF which can occur transiently after close() as the event loop unwinds.
        // if (err == EBADF) return;
        std::cerr << "[client] error " << err << " " << msg << "\n";
        es.stop();
    });

    // 3) 发送一条消息；若当前无法立即发送，会进入发送缓冲，等待可写事件
    conn->send(message);

    // 4) 进入事件循环（前台运行）
    es.start(false);
    return 0;
}