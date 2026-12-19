//
// Created by zhongweiqi on 2025/10/28.
//

#ifndef ATHENA_PLAYERMGR_H
#define ATHENA_PLAYERMGR_H
#include <mutex>
#include <unordered_map>

#include "common/BaseType.h"
#include "objs/Player.h"
#include "transport/Channel.h"


class PlayerMgr
{
public:
    PlayerMgr()
    {
    }

    ~PlayerMgr()
    {
    }

    Player* newPlayer(uint32_t pid, uint64 sid, transport::Channel* channel);

    // 登记玩家。同一 pid 重复登记时不覆盖已有条目（std::map::insert 语义），
    // 返回 false 表示表里已有一个同 pid 的 Player，调用方自行处理（通常是回收新对象）
    bool addPlayer(Player* player);

    // 摘除玩家，返回被摘除的 Player（已出表，调用方负责归还对象池）；表里没有则返回 nullptr
    Player* removePlayer(uint32 playerId);

    // 任意线程：按 pid 查表。注意返回的裸指针出锁后可能被别的线程摘除并回收，
    // 调用方须保证该玩家归属当前线程（见 GameActor::playerHashCode），或持有额外引用
    Player* getPlayer(uint32 playerId)
    {
        std::lock_guard<std::mutex> lk(mutex_);
        auto it = players.find(playerId);
        if (it == players.end())
        {
            return nullptr;
        }
        return it->second;
    }

private:
    // 表本身可能被多个 LOGIC actor 线程及网络线程并发访问（跨分片消息、停机清理等），
    // 容器的读写都在锁内；锁只保护容器的结构，不保护 Player 对象本身（那由 actor 分片保证）
    std::mutex mutex_;
    std::unordered_map<uint32, Player*> players;
};


#endif //ATHENA_PLAYERMGR_H
