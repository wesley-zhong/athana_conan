//
// Created by zhongweiqi on 2026/9/23.
//

#include "RouterActor.h"
#include "log/XLog.h"


std::vector<std::vector<core::actor::Actor*>> RouterActor::actors(ACTOR_TYPE_COUNT);

static const char* actorTypeName(RouterActorType actorType)
{
    switch (actorType)
    {
    case LOGIC: return "logic";
    case IO: return "io";
    case DB: return "db";
    default: return "unknown";
    }
}


void RouterActor::initActors(RouterActorType actorType, int count)
{
    auto& sys = core::actor::ActorSystem::instance();
    for (int i = 0; i < count; ++i)
    {
        if (core::actor::Actor* a = sys.spawn<core::actor::Actor>(
            std::string(actorTypeName(actorType)) + "-" + std::to_string(i)))
        {
            actors[(int)actorType].push_back(a);
        }
    }
}


bool RouterActor::execute(RouterActorType actorType, int hashCode, std::function<void()> func)
{
    auto& bucket = actors[(int)actorType];
    if (bucket.empty())
    {
        ERR_LOG("actor type [{}] not initialized, drop task", actorTypeName(actorType));
        return false;
    }
    return bucket[static_cast<size_t>(hashCode) % bucket.size()]->execute(std::move(func));
}

void RouterActor::stopActors()
{
    // 先清空本地指针表（ActorSystem::stopAll 之后这些指针全部失效），再停机：
    // stopAll 内部按 actor 逐个 stop，等信箱清空后线程才退出
    for (auto& bucket : actors)
    {
        bucket.clear();
    }
    core::actor::ActorSystem::instance().stopAll();
}
