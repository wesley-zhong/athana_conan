#ifndef GAME_PLAYER_HPP_
#define GAME_PLAYER_HPP_
#include "common/ObjectPool.hpp"
#include "log/XLog.h"
#include "transport/Channel.h"
#include "transport/EventLoop.h"
// 不 include module/Module.h：Player 只用 ModuleContainer*（可前向声明），
// 反向包含会与 Module.h → objs/Player.h 构成循环，导致 Module 模板体里
// Player 是不完整类型。需要完整 BaseModule 的地方（如 Player.cpp）自己引 RoleModule.h
#include "module/ModuleContainer.h"
#include "actor/Actor.h"

class Player : public core::ObjPool::PoolObjClass<Player>
{
    /* data */
public:
    Player(/* args */)
    {
    };

    Player(uint32_t pid, uint64 sid, transport::Channel* channel)
    {
        this->pid = pid;
        this->sid = sid;
        setChannel(channel);
    }

    Player(const Player& player)
    {
        this->pid = player.pid;
        this->channel = player.channel;
    }

    Player(Player&& player)
    {
        this->pid = player.pid;
        this->channel = player.channel;
        this->sid = player.sid;
        player.channel = nullptr;
        player.pid = 0;
        player.sid = 0;
    }

    ~Player()
    {
        INFO_LOG("------ CALL  ~Player");
    };

    void sendMsg(int msgId, std::shared_ptr<google::protobuf::Message> msg);

    uint32_t getPid()
    {
        return pid;
    }

    uint64_t getSid() const
    {
        return sid;
    }

    // 创建本 Player 的全部模块。幂等：已经建过（或上次建了一部分）就先清掉再按当前
    // 模块清单重建，重复调用不会叠加模块。模块在 recycle 时释放（见 release），
    // 所以 Player 每次从对象池取出复用都要重新调用一次
    void initModules();

    // 归还对象池之前的收尾：释放模块并断开对连接的持有。
    // Player 是池对象，析构要到下一次 acquire 才发生，不能把清理寄托在析构函数上；
    // 模块的 owner 指针绑定了本对象，离开本局后必须销毁。池取出时对象被原地重建
    // （成员回到初始值），这里只需处理跨局会泄漏的资源
    void release()
    {
        moduleContainer->clear();
        channel.reset();
    }

    void loadDataFormDB();

    // call on logic thread
    void onLogin();

    void onLogout();

    void saveDataToDB();

    void setPid(uint32_t id)
    {
        this->pid = id;
    }

    void setChannel(transport::Channel* ch)
    {
        // 转为 shared_ptr 持有：连接关闭后 channel 会被回收，
        // Player 作为长生命周期对象不能持有裸指针
        if (ch != nullptr && ch->event_loop() != nullptr)
        {
            this->channel = ch->event_loop()->channelPtr(ch);
        }
        else
        {
            this->channel = nullptr;
        }
    }

    transport::Channel* getChannel()
    {
        return this->channel.get();
    }

    void setHashCode(uint32_t code)
    {
        this->hashCode = code;
    }

    uint32_t getHashCode() const
    {
        return this->hashCode;
    }

    void execute(std::function<void()> func) const
    {
        actor_->execute(func);
    }

private:
    uint32_t hashCode = 0;
    uint32_t pid = 0;
    uint64  sid= 0;// session id
    std::shared_ptr<transport::Channel> channel;
    ModuleContainer* moduleContainer = new ModuleContainer();
    core::actor::Actor*  actor_ = nullptr;
};

#endif
