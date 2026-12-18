// winsock2.h must come before windows.h (pulled in transitively below),
// otherwise winsock.h/winsock2.h collide with redefinition errors on MSVC
#if defined(_WIN32)
#include <ws2tcpip.h>
#endif

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>
#include "sol/sol.hpp"
#include <csignal>
#include "log/XLog.h"
#include "utils/Snowflake.h"
#include "dal/Dal.hpp"

#if defined(_WIN32)

#else

#include <unistd.h>

#endif

#include <filesystem>
#include "transport/AthenaTcpServer.h"

#include "network/GameServerNetWorkHandler.h"
#include "dao/RoleDAO.h"
#include "dao/RoleCacheDAO.h"
#include "common/AthenaConfig.h"
#include "discovery/Discovery.h"
#include "cfg/Cfg.h"

static std::atomic<bool> g_running(true);
static std::condition_variable g_cv;
static std::mutex g_mutex;

void handleSignal(int signum)
{
    // 信号处理函数里不写日志（spdlog 不是异步信号安全的）：只置原子标志并唤醒主线程
    g_running = false;
    g_cv.notify_all(); // 唤醒主线程，由主线程完成停机与日志
}

// dao 自测：写一条 Mongo 记录再读回，Redis 同理。只在 server.dao-self-test = true 时执行
static void runDaoSelfTest()
{
    // only for test -- begin
    RoleDO roleDo;
    roleDo.name = "kkkk_name_2";
    roleDo._id = 99999;
    RoleDAO roleDao;
    bool ret = roleDao.update(roleDo);
    INFO_LOG("ROLE DO ID ={} updated ret ={}", roleDo._id, ret);
    int64 userId = 99999;
    std::optional<RoleDO> pRoleDO = roleDao.find_one(userId);
    if (pRoleDO)
    {
        const RoleDO& foundRole = pRoleDO.value();
        INFO_LOG(" role id ={} name ={}", foundRole._id, foundRole.name);
    }

    // redis cache demo (mirrors the mongo DAO demo above)
    RoleDO cacheDo;
    cacheDo._id = 99999;
    cacheDo.name = "redis_kkkk11";
    RoleCacheDAO roleCache;
    bool cacheRet = roleCache.update(cacheDo._id, cacheDo);
    INFO_LOG("REDIS DO id={} update ret={}", cacheDo._id, cacheRet);
    std::optional<RoleDO> cachedRole = roleCache.find_one(99999);
    if (cachedRole)
    {
        INFO_LOG("redis cache role id={} name={}", cachedRole->_id, cachedRole->name);
    }
    else
    {
        ERR_LOG("redis cache role 99999 miss");
    }
    // only for test -- end
}

int main(int argc, char** argv)
{
    std::signal(SIGTERM, handleSignal);
    std::signal(SIGINT, handleSignal);
    core::xLogInitLog(core::LogLevel::LL_INFO, "../logs/game.log");

    std::filesystem::path cur_path = std::filesystem::current_path();
    INFO_LOG("+++  cur path: {}", cur_path.string());
    bool success = core::AthenaConfig::instance().load("config/game.toml");
    if (!success)
    {
        ERR_LOG("config ={} load failed", cur_path.string() + "/config/game.toml");
        return -1;
    }

    success = Cfg::init("game-data-gen/bytes/");
    if (!success)
    {
        ERR_LOG(" XXXXXXXXXXXXXX game data init failed ");
        return -2;
    }
    // cfg read test
    //cfg::herodata::HeroData* hero_data =  Cfg::Tables->TbHeroData.get(1001);

    success = Discovery::initWithConf(core::AthenaConfig::instance());
    if (!success)
    {
        ERR_LOG("initWithConf  faild");
        return -2;
    }
    //init
    success = core::Snowflake::init(core::AthenaConfig::instance().get("server", "worker-id", 0));
    if (!success)
    {
        ERR_LOG("Snowflake init failed");
        return -3;
    }
    INFO_LOG("Snowflake init ok");

    // connect db
    std::string redisIp = core::AthenaConfig::instance().get("redis", "ip", "localhost");
    int redisPort = core::AthenaConfig::instance().get("redis", "port", 6379);
    std::string redisUser = core::AthenaConfig::instance().get("redis", "username", "");
    std::string redisPassword = core::AthenaConfig::instance().get("redis", "password", "");
    success = dal::Cache::init(redisIp, redisPort, "", redisUser, redisPassword);
    if (!success)
    {
        ERR_LOG("Redis init failed, addr={}:{}", redisIp, redisPort);
        return -4;
    }
    INFO_LOG("Redis init ok, addr={}:{}", redisIp, redisPort);

    //    dal::DB::init(ip,3306,"gm_tool", "root","MyUN#FoyT!EtLnh7");
    //    dal::MysqlResult db_result;
    //    dal::DB::execute(&db_result, "select * from  user");

    std::string mongDBAddr = core::AthenaConfig::instance().get("mongodb", "ip", "localhost:27017");
    std::string userName = core::AthenaConfig::instance().get("mongodb", "username", "admin");
    std::string password = core::AthenaConfig::instance().get("mongodb", "password", "admin");

    success = dal::MongoDB::init(mongDBAddr, userName, password);
    if (!success)
    {
        ERR_LOG("MongoDB init failed, addr={}, user={}", mongDBAddr, userName);
        return -5;
    }
    INFO_LOG("MongoDB init ok, addr={}", mongDBAddr);

    int serverPort = core::AthenaConfig::instance().get("server", "tcp-port", 0);
    INFO_LOG("#### bind server port:{}", serverPort);

    GameServerNetWorkHandler::initAllMsgRegister();
    // init all functions call
    auto& config = core::AthenaConfig::instance();
    GameServerNetWorkHandler::startLogicThread(config.get("server", "io-thread", 1),
                                               config.get("server", "logic-thread", 2),
                                               config.get("server", "db-thread", 1));

    //start server
    transport::AthenaTcpServer tcp_server;
    tcp_server.setChannelIdleTime(config.get("server", "idle-read-time", 10000),
                                  config.get("server", "idle-write-time", 0));
    tcp_server.setChannelBuffSize((size_t) config.get<int>("server", "recv-buff-size", 0),
                                  (size_t) config.get<int>("server", "send-buff-size", 0));
    tcp_server.onNewConnection = GameServerNetWorkHandler::onNewConnect;
    tcp_server.onRead = GameServerNetWorkHandler::onMsg;
    tcp_server.onClosed = GameServerNetWorkHandler::onClosed;
    tcp_server.onEventTrigger = GameServerNetWorkHandler::onEventTrigger;

    if (!tcp_server.bind(serverPort).start(config.get("server", "event-loop-num", 1)))
    {
        ERR_LOG("tcp server start failed, port ={}", serverPort);
        // 启动到这一步已经拉起 actor 线程，失败退出前必须收掉，否则 ActorSystem 单例在
        // main 返回后的静态析构里才停线程，届时日志等单例可能已析构
        GameServerNetWorkHandler::stopLogicThread();
        return -6;
    }

    // dao 自测代码（每次启动会写一条 Mongo + Redis 记录），默认关闭
    if (config.get("server", "dao-self-test", false))
    {
        runDaoSelfTest();
    }

    INFO_LOG("==========================  wait release");
    std::this_thread::sleep_for(std::chrono::seconds(5));


    // 💡 主线程阻塞等待，无限期休眠（CPU 占用≈0）
    {
        std::unique_lock<std::mutex> lock(g_mutex);
        g_cv.wait(lock, [] { return !g_running.load(); });
    }

    INFO_LOG("service stopping...");
    // 停机顺序：先停网络（不再有新消息进 actor 信箱，在途连接全部关闭）→ 再停 actor
    // （等信箱里剩余任务跑完）→ ActorSystem 析构时已是空表
    tcp_server.stop();
    GameServerNetWorkHandler::stopLogicThread();

    INFO_LOG("service exited");
    return 0;
}
