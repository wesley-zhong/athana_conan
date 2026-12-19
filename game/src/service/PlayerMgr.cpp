//
// Created by zhongweiqi on 2025/10/28.
//

#include "service/PlayerMgr.h"

#include "common/ObjectPool.hpp"

bool PlayerMgr::addPlayer(Player *player) {
    std::lock_guard<std::mutex> lk(mutex_);
    // insert 不覆盖已有条目：并发登录同一 pid 时后到者能据此发现重复
    return players.insert({player->getPid(), player}).second;
}

Player *PlayerMgr::removePlayer(uint32 playerId) {
    std::lock_guard<std::mutex> lk(mutex_);
    auto it = players.find(playerId);
    if (it == players.end())
    {
        return nullptr;
    }
    Player *player = it->second;
    players.erase(it);
    return player;
}


Player *PlayerMgr::newPlayer(uint32 playerId,uint64 sid, transport::Channel *channel) {
    return core::ObjPool::AcquirePtr<Player>(playerId, sid, channel);
}
