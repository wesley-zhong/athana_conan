//
// Created by zhongweiqi on 2026/9/23.
//

#ifndef ATHENA_ROUTERACTOR_H
#define ATHENA_ROUTERACTOR_H
#include <functional>
#include <vector>

#include "core/actor/ActorSystem.h"

enum RouterActorType
{
    LOGIC = 0,
    IO = 1,
    DB = 2,
    ACTOR_TYPE_COUNT
};

class RouterActor
{
public:
    static void initActors(RouterActorType actorType, int count);

    // 把任务投递到 actorType 按 hashCode 选出的 actor。返回 false 表示任务被丢弃
    // （该类型 actor 未初始化，或 actor 已停止运行）；此时 func 不会被调用。
    // 停机后 actors 里的指针全部失效，stopActors() 之后不要再调用
    static bool execute(RouterActorType actorType, int hashCode, std::function<void()> func);

    // 停止并销毁全部 actor（等各自信箱清空）。须先停网络再调这里；之后 execute 一律返回 false
    static void stopActors();

private:
    static std::vector<std::vector<core::actor::Actor*>> actors;
};


#endif //ATHENA_ROUTERACTOR_H
