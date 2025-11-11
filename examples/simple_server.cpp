#include "event_system.h"
#include "io.h"

#include <iostream>
#include <string>

int main(int argc, char** argv) {
    std::string host = "127.0.0.1";
    uint16_t port = 9000;
    if (argc >= 2) host = argv[1];
    if (argc >= 3) port = static_cast<uint16_t>(std::stoi(argv[2]));

    // 1) 初始化事件系统
    mcp::EventSystem es(/*enableThreadSupport*/true);
    if (!es.init()) {
        std::cerr << "EventSystem init failed\n";
        return 1;
    }
    mcp::io::IoService io(es);

    // 2) 创建监听器
    mcp::io::TcpListener listener(io);
    if (!listener.listen(host, port)) {
        std::cerr << "Listen failed on " << host << ":" << port << "\n";
        return 1;
    }

    listener.onError([](const mcp::io::TcpConnectionPtr&, int err, const std::string& msg){
        std::cerr << "[listener] error " << err << " " << msg << "\n";
    });

    // 3) 处理新连接：简单 echo
    listener.onNewConnection([](const mcp::io::TcpConnectionPtr& conn){
        std::cout << "[server] new connection, fd=" << conn->fd() << "\n";

        conn->onRead([](const mcp::io::TcpConnectionPtr& c, mcp::io::Buffer& in){
            // 读到什么就回显什么
            auto data = in.retrieveAllAsString();
            std::cout << "[server] recv: " << data << std::endl;
            // 回显
            c->send(data);
        });

        conn->onClose([](const mcp::io::TcpConnectionPtr&){
            std::cout << "[server] connection closed\n";
        });

        conn->onError([](const mcp::io::TcpConnectionPtr&, int err, const std::string& msg){
            std::cerr << "[server] error " << err << " " << msg << "\n";
        });
    });

    if (!listener.start()) {
        std::cerr << "Start accepting failed\n";
        return 1;
    }

    std::cout << "[server] listening on " << host << ":" << port << "\n";
    // 4) 进入事件循环（前台运行）
    es.start(false);
    return 0;
}