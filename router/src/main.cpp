//
// Created by zhongweiqi on 2026/9/23.
//

#include <chrono>
#include <iostream>
#include <filesystem>
#include <csignal>
#include "log/XLog.h"
#include "transport/Dispatcher.h"

#include "ProtoInner.pb.h"
#include "common/AthenaConfig.h"

#include "utils/Snowflake.h"
#include "discovery/Discovery.h"
#include "network/RouterServerNetWorkHandler.h"
#include "transport/AthenaTcpServer.h"

#if defined(_WIN32)

#else
#include <unistd.h>
#endif

#include "transport/TcpClient.h"

static std::atomic<bool> g_running(true);
static std::condition_variable g_cv;
static std::mutex g_mutex;

void handleSignal(int signum)
{
    // 信号处理函数里不写日志（spdlog 不是异步信号安全的）：只置原子标志并唤醒主线程
    g_running = false;
    g_cv.notify_all(); // 唤醒主线程
}

int main(int argc, char** argv)
{
    std::signal(SIGTERM, handleSignal);
    std::signal(SIGINT, handleSignal);
    core::xLogInitLog(core::LogLevel::LL_INFO, "../logs/router.log");

    std::filesystem::path cur_path = std::filesystem::current_path();
    INFO_LOG("+++  cur path: {}", cur_path.string());
    bool success = core::AthenaConfig::instance().load("config/router.toml");
    if (!success)
    {
        ERR_LOG("config ={} load failed", cur_path.string() + "/config/router.toml");
        return -1;
    }
    auto &config = core::AthenaConfig::instance();

    // snowflake init
    success = core::Snowflake::init(config.get("server", "worker-id", 0));
    if (!success)
    {
        ERR_LOG("Snowflake init failed");
        return -2;
    }
    INFO_LOG("Snowflake init ok");


    success = Discovery::initWithConf(core::AthenaConfig::instance());
    if (!success)
    {
        ERR_LOG("initWithConf  faild");
        return -3;
    }

    int serverPort = config.get("server", "tcp-port", 0);
    INFO_LOG("#### bind server port:{}", serverPort);
    // tcp server
    RouterServerNetWorkHandler::initAllMsgRegister();
    RouterServerNetWorkHandler::startLogicThread(config.get("server", "io-thread", 1),
                                                 config.get("server", "logic-thread", 2));
    transport::AthenaTcpServer tcp_server;

    tcp_server.onNewConnection = RouterServerNetWorkHandler::onConnect;
    tcp_server.onRead = RouterServerNetWorkHandler::onMsg;
    tcp_server.onClosed = RouterServerNetWorkHandler::onClosed;
    tcp_server.onEventTrigger = RouterServerNetWorkHandler::onEventTrigger;

    tcp_server.setChannelIdleTime(config.get("server", "idle-read-time", 9000),
                                  config.get("server", "idle-write-time", 3000));
    tcp_server.setChannelBuffSize((size_t) config.get<int>("server", "recv-buff-size", 0),
                                  (size_t) config.get<int>("server", "send-buff-size", 0));
    if (!tcp_server.bind(serverPort).start(config.get("server", "event-loop-num", 2)))
    {
        ERR_LOG("tcp server start failed, port ={}", serverPort);
        // 已经拉起 actor 线程，失败退出前必须收掉（否则会拖到静态析构阶段才停）
        RouterServerNetWorkHandler::stopLogicThread();
        return -4;
    }


    // 💡 主线程阻塞等待，无限期休眠（CPU 占用≈0）
    {
        std::unique_lock<std::mutex> lock(g_mutex);
        g_cv.wait(lock, [] { return !g_running.load(); });
    }

    INFO_LOG("service stopping...");
    // 停机顺序：先停网络（不再有新消息进 actor 信箱）→ 再停 actor（等信箱剩余任务跑完）
    tcp_server.stop();
    RouterServerNetWorkHandler::stopLogicThread();

    INFO_LOG("service exited");
    return 0;
}
