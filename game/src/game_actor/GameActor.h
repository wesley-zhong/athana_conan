//
// Created by zhongweiqi on 2026/9/23.
//

#ifndef ATHENA_GAMEACTOR_H
#define ATHENA_GAMEACTOR_H
#include <functional>
#include <vector>

#include "core/actor/ActorSystem.h"

enum ActorType
{
    LOGIC = 0,
    IO = 1,
    DB = 2,
    ACTOR_TYPE_COUNT
};

class GameActor
{
public:
    static void initActors(ActorType actorType, int count);

    // 把任务投递到 actorType 按 hashCode 选出的 actor。返回 false 表示任务被丢弃
    // （该类型 actor 未初始化，或 actor 已停止运行）；此时 func 不会被调用。
    // 停机后 actors 里的指针全部失效，stopAll() 之后不要再调用
    static bool execute(ActorType actorType, int hashCode, std::function<void()> func);

    // 玩家归属消息的分片键：同一 playerId 恒定映射到同一个 LOGIC actor，Player 对象因此
    // 只被一个 actor 线程访问。取低 32 位，与 PlayerMgr 的查表键（uint32 pid）一致。
    // 未归属消息（握手/心跳等，playerId=0）统一落到同一分片
    static int playerHashCode(int64_t playerId);

    // 停止并销毁全部 actor（等各自信箱清空）。停机顺序上必须先停网络（不再有新消息
    // 进 actor 信箱）再调这里；之后 actors 清空，execute 一律返回 false
    static void stopActors();

private:
    static std::vector<std::vector<core::actor::Actor*>> actors;
};


#endif //ATHENA_GAMEACTOR_H
