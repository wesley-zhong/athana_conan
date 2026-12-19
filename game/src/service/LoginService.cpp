//
// Created by zhongweiqi on 2026/2/9.
//

#include "LoginService.h"
#include "log/XLog.h"

void LoginService::onPlayerLogin(transport::Channel* channel, InnerLoginRequest* req)
{
    // proto roleId 为 int64，Player 体系用 uint32，此处收窄是有意为之
    uint32 playerId = (uint32)req->roleid();
    // 调用约定：本函数在 playerId 对应的 LOGIC 分片上执行（GameServerNetWorkHandler 按
    // playerHashCode 投递），下面的“查表 → 建号 → 入表”因此不会被另一次同 pid 登录插队
    Player* existPlayer = playerMgr->getPlayer(playerId);
    if (existPlayer != nullptr)
    {
        existPlayer->setChannel(channel);
    }
    else
    {
        existPlayer = playerMgr->newPlayer(playerId, req->sid(), channel);
        existPlayer->initModules();
        //first load data from db
        existPlayer->loadDataFormDB();
        // 入表失败或后续异常都要回收刚建的对象：模块是 initModules 里 new 出来的，
        // 只靠 recycle 不会释放（见 Player::release）
        if (!playerMgr->addPlayer(existPlayer))
        {
            // 理论不可达（同 pid 登录已串行到本分片）。防御：表里已有同 pid 对象时回收新建的，
            // 改用已有对象继续，避免两个 Player 同时对应一个 pid 而新对象永远留在池外
            ERR_LOG("player id = {} already in mgr while login, reuse the existing one", playerId);
            existPlayer->release();
            Player::recycle(existPlayer);
            existPlayer = playerMgr->getPlayer(playerId);
        }
    }
    existPlayer->onLogin();
    //return client req
    auto res = std::make_shared<InnerLoginResponse>();
    res->set_roleid(req->roleid());
    res->set_sid(req->sid());
    channel->sendMsg(INNER_TO_GAME_LOGIN_RES, res, req->roleid());

    // only for test
    //existPlayer->saveDataToDB();
}

void LoginService::onPlayerDisconnect(int64_t playerId, InnerPlayerDisconnectRequest* req)
{
    // Dispatcher 统一以 int64_t 传 playerId；Player 体系用 uint32，此处收窄是有意为之
    Player* existPlayer = playerMgr->getPlayer((uint32)playerId);
    if (existPlayer == nullptr)
    {
        INFO_LOG("player id ={} disconnected not founded", playerId);
        return;
    }
    // 本函数在 playerId 对应的 LOGIC 分片上执行，此时不会再有该玩家的其他任务在跑，
    // 先出表再登出/存档：出表后到达的新登录请求会新建 Player，不会复用正在存档的这个
    playerMgr->removePlayer((uint32)playerId);

    transport::Channel* playerChannel = existPlayer->getChannel();
    if (playerChannel == nullptr)
    {
        INFO_LOG("player id = {}   disconnected", playerId);
    }
    else
    {
        INFO_LOG("player id = {} channel ={}  disconnected", playerId, playerChannel->getAddr());
    }

    existPlayer->onLogout();

    existPlayer->saveDataToDB();
    // 存档完成后对象再无使用者：释放模块、断开对连接的持有，再归还对象池
    // （原先一直留在表里，池对象只增不减；回收前不释放的话，下一局 initModules 会再分配一套模块）
    existPlayer->release();
    Player::recycle(existPlayer);
}
