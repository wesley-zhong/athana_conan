#ifndef DISPATCHER_H_
#define DISPATCHER_H_

#include <functional>
#include <map>
#include "google/protobuf/message.h"
#include "common/Singleton.h"
#include "common/ObjectPool.hpp"
#include "log/XLog.h"
#include "Channel.h"

namespace transport {

#define REGISTER_MSG_ID_FUN(MSGID, MSG_TYPE, FUNCTION) \
transport::Dispatcher::Instance()->registerMsgHandler<MSG_TYPE>(MSGID, std::function(FUNCTION))

struct MsgFunction {
    std::function<void *(void *, int)> parseParam; //this may be use obj pool
    std::function<void(int64_t, Channel *, void *)> invoke;
    // 归还 parseParam 取得的池化消息（不调用业务函数）：消息解析成功但最终没有 invoke 时使用
    std::function<void(void *)> discard;
};

class Dispatcher : public core::Singleton<Dispatcher> {
public:
    Dispatcher() = default;

    ~Dispatcher() {
        for (auto &kv: msgMap) {
            delete kv.second;
        }
        msgMap.clear();
    }

    template<typename T>
    void registerMsgHandler(int msgId, std::function<void(int64_t, T *)> msgFuc);

    template<typename T>
    void registerMsgHandler(int msgId, std::function<void(Channel *, T *)> msgFuc);

    // 按消息 id 查找注册的处理函数；未注册返回 nullptr（不修改 map）
    MsgFunction *findMsgFunction(int msgId) {
        auto it = msgMap.find(msgId);
        if (it != msgMap.end()) {
            return it->second;
        }
        return nullptr;
    }

private:
    // 登记处理函数；同一 msgId 重复注册时释放旧的，避免泄漏并让“后注册覆盖先注册”有日志可查。
    // 注册只应在启动阶段（单线程）完成，这里不加锁
    void putMsgFunction(int msgId, MsgFunction *msgFunction) {
        auto it = msgMap.find(msgId);
        if (it != msgMap.end()) {
            WARN_LOG("msgId = {} handler registered again, the previous one is replaced", msgId);
            delete it->second;
            it->second = msgFunction;
            return;
        }
        msgMap.emplace(msgId, msgFunction);
    }

    std::unordered_map<int, MsgFunction *> msgMap;
};

template<typename T>
void Dispatcher::registerMsgHandler(int msgId, std::function<void(int64_t, T *)> msgFuc) {
    auto *msgFunction = new MsgFunction();
    msgFunction->parseParam = [](void *body, int len) -> T * {
        if (body == nullptr || len <= 0) {
            return nullptr;
        }
        T *msg = core::ObjPool::AcquirePtr<T>();
        if (!msg->ParseFromArray(body, len)) {
            core::ObjPool::Release<T>(msg);
            return nullptr;
        }
        return msg;
    };
    msgFunction->invoke = [msgFuc](int64_t playerId, Channel *channel, void *msg) {
        msgFuc(playerId, (T *) msg);
        core::ObjPool::Release<T>((T *) msg);
    };
    msgFunction->discard = [](void *msg) {
        core::ObjPool::Release<T>((T *) msg);
    };
    putMsgFunction(msgId, msgFunction);
}

template<typename T>
void Dispatcher::registerMsgHandler(int msgId, std::function<void(Channel *, T *)> msgFuc) {
    auto *msgFunction = new MsgFunction();
    msgFunction->parseParam = [](void *body, int len) -> T * {
        if (body == nullptr || len <= 0) {
            return nullptr;
        }
        T *msg = core::ObjPool::AcquirePtr<T>();
        if (!msg->ParseFromArray(body, len)) {
            core::ObjPool::Release<T>(msg);
            return nullptr;
        }
        return msg;
    };
    msgFunction->invoke = [msgFuc](int64_t playerId, Channel *channel, void *msg) {
        msgFuc(channel, static_cast<T *>(msg));
        core::ObjPool::Release<T>(static_cast<T *>(msg));
    };
    msgFunction->discard = [](void *msg) {
        core::ObjPool::Release<T>(static_cast<T *>(msg));
    };
    putMsgFunction(msgId, msgFunction);
}


} // namespace transport

#endif
