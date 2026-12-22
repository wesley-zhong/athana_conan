//
// Created by zhongweiqi on 2025/10/23.
//

#ifndef ATHENA_CHANNEL_H
#define ATHENA_CHANNEL_H
#include <atomic>
#include <memory>
#include <string>
#include "google/protobuf/message.h"
#include "uv.h"
#include "common/ByteBuffer.h"
#include "ByteUtils.h"

namespace transport {

class EventLoop;
class Channel;

// 测试探针：单元测试需要在不建连接的情况下直接调用 Channel 的私有收发路径。
// 仅当定义了 ATHENA_TRANSPORT_TESTING（测试目标专用编译定义）时才生效，生产代码不受影响
#if defined(ATHENA_TRANSPORT_TESTING)
struct ChannelTestAccess;
#define ATHENA_CHANNEL_TEST_FRIEND friend struct ChannelTestAccess;
#else
#define ATHENA_CHANNEL_TEST_FRIEND
#endif

struct WritePack {
    Channel *_channel;
    int32 sendSize;
};

// 一条连接的封装。生命周期约定：
// - 只能在 EventLoop(loop 线程) 内创建，EventLoop 通过 shared_ptr 注册表持有；
// - 跨线程(业务线程/actor 任务/PeerConn)持有必须用 EventLoop::channelPtr()/channelById()
//   返回的 shared_ptr，裸指针只允许在 loop 线程回调内使用；长期引用存 getId() 更安全；
// - close() 线程安全：仅标记关闭并入队，真正的 uv_close/通知/释放都在 loop 线程完成；
// - 析构只释放堆内存(ByteBuffer)，以及没走完 close 序列的 Channel 残留的 uv_tcp_t；
//   uv 句柄的收尾全部在 closeInLoop 的 close 回调里完成，
//   因此最后一个 shared_ptr 在任意线程释放都是安全的。
class Channel {
public:
    // 链路协议模式（构造时随连接确定，收发帧头随之不同）：
    // - INNER 服务器间链路：| 4B msgLen | 4B msgId | 8B playerId | 4B magicNum | body |
    // - CLIENT 对外客户端链路：| 4B msgLen | 4B msgId | 4B magicNum | body |（无 playerId）
    // msgLen 语义一致：除自身 4B 外的头 + body 长度，整帧 = 该值 + 4
    // 协议变更提示：INNER 头由 16B(4B playerId) 改为 20B(8B playerId)，魔数随之移到帧头尾，
    // 旧版本对端发来的帧会被魔数校验拦下并断连，各服务必须同步升级
    enum class ProtoMode { INNER, CLIENT };

    static constexpr int INNER_HEADER_LEN = 3 * sizeof(int32) + sizeof(int64);
    static constexpr int INNER_LEN_OVERHEAD = INNER_HEADER_LEN - sizeof(int32);
    static constexpr int CLIENT_HEADER_LEN = 3 * sizeof(int32);
    static constexpr int CLIENT_LEN_OVERHEAD = CLIENT_HEADER_LEN - sizeof(int32);
    // 帧头尾部魔数（INNER@+16 / CLIENT@+8）：帧流错位/对端不认识本协议时快速判定并断连
    static constexpr uint32 MAGIC_NUM = 0x41544841; // 'ATHA'
    // 协议允许的最大整帧长度（含帧头）。注意它远大于默认缓冲：一条连接实际能收发的最大帧长
    // 是 min(MAX_PACKET_SIZE, 本连接缓冲容量)，见 DEFAULT_BUFF_SIZE 与 checkBuffSize
    static constexpr int MAX_PACKET_SIZE = 4 * 1024 * 1024;
    // 能装下协议上限整帧的缓冲容量，同时是缓冲配置的上限（再大也装不下更大的帧）
    static constexpr size_t MIN_BUFF_SIZE_FOR_MAX_FRAME =
        (size_t) MAX_PACKET_SIZE + INNER_HEADER_LEN;

    // 收发缓冲默认容量（字节）。故意不取 MIN_BUFF_SIZE_FOR_MAX_FRAME：ring 是构造时一次性
    // 分配的连续内存（Windows 上 malloc 即提交），取 4M+ 意味着每条连接收发共 16MB，
    // 万级连接会直接撑爆内存/提交量。默认 64K（内部向上取 2 的幂：实际分配 128K，可用 128K-1），
    // 所以默认配置下单帧上限约 128K；业务确有大帧时按实际最大帧长配置
    // recv-buff-size/send-buff-size（协议上限 4M 需要显式调大缓冲才可用）
    static constexpr size_t DEFAULT_BUFF_SIZE = 64 * 1024;

    // 解析配置的缓冲容量：0 → DEFAULT_BUFF_SIZE；超过 MIN_BUFF_SIZE_FOR_MAX_FRAME 的钳到
    // 该值（再大也装不下更大的帧）。负数配置经 int→size_t 转换会变成超大值，同样被钳住——
    // RingByteBuf 对非法容量是抛异常，而 Channel 构造发生在 libuv 回调里，
    // 异常抛穿 C 栈是未定义行为，必须在构造前拦下
    static size_t clampBuffSize(size_t size) {
        if (size == 0) {
            return DEFAULT_BUFF_SIZE;
        }
        return size > MIN_BUFF_SIZE_FOR_MAX_FRAME ? MIN_BUFF_SIZE_FOR_MAX_FRAME : size;
    }

    // 启动期（每个 server/client 一次）检查缓冲配置：容量小于协议上限整帧时告警，
    // 提示超过容量的帧会被拒绝（recv 断连 / send 丢弃）。owner 只用于日志
    static void checkBuffSize(const char *owner, size_t recvBuffSize, size_t sendBuffSize) {
        size_t recv = clampBuffSize(recvBuffSize);
        size_t send = clampBuffSize(sendBuffSize);
        // 传 0（默认值）不告警：默认配置的单帧上限约 128K 是已知约定，每次启动都提示只是噪音；
        // 只有显式配置了偏小的值才提示（这种配置下超限帧被拒绝，容易被当成协议 bug 排查）
        if (recvBuffSize != 0 && recv < MIN_BUFF_SIZE_FOR_MAX_FRAME) {
            WARN_LOG("{} recv-buff-size ={} is smaller than the max frame ={}: an inbound frame larger "
                     "than the buff closes the connection. Set it to 0 for the default or to the real "
                     "max frame length of this service", owner, recv, MIN_BUFF_SIZE_FOR_MAX_FRAME);
        }
        if (sendBuffSize != 0 && send < MIN_BUFF_SIZE_FOR_MAX_FRAME) {
            WARN_LOG("{} send-buff-size ={} is smaller than the max frame ={}: an outbound frame larger "
                     "than the buff is dropped. Set it to 0 for the default or to the real "
                     "max frame length of this service", owner, send, MIN_BUFF_SIZE_FOR_MAX_FRAME);
        }
    }

    // 只能在 loop 线程调用（uv handle 已绑定该 loop）。recvBuffSize/sendBuffSize 传 0 取
    // DEFAULT_BUFF_SIZE；每条连接的缓冲必须 ≥ 该连接的最大帧长：recv 偏小时入站帧没收全就
    // 写满 ring，uv_alloc_cb 会按“ring 满”关连接；send 偏小时出站帧被 eventLoopWrite 丢弃。
    // protoMode 决定收发帧头格式（服务器间 INNER / 对外客户端 CLIENT），连接生命周期内不变
    Channel(EventLoop *event_loop, uv_tcp_t *client,
            size_t recvBuffSize, size_t sendBuffSize, ProtoMode protoMode);
    ~Channel();

    Channel(const Channel &) = delete;
    Channel &operator=(const Channel &) = delete;

    // 线程安全：序列化与落盘都在 loop 线程完成，msg 由 shared_ptr 延长生命周期。
    // playerId 写入 INNER 帧头（完整 8 字节，64 位 id 不截断；登录前的握手/心跳等无归属消息传 0）；
    // 客户端链路帧头无此字段，该参数被忽略（归属信息走 proto body）
    void sendMsg(int msgId, std::shared_ptr<google::protobuf::Message> msg, int64_t playerId = 0);

    // 线程安全：按帧协议原样发送裸字节（router 中转场景：不反序列化直接转发 body）
    void sendRawMsg(int msgId, const char *data, int len, int64_t playerId = 0);

    // 线程安全：同上，body 直接按值转移，避免一次拷贝
    void sendRawMsg(int msgId, std::string body, int64_t playerId = 0);

    void initPackTime();

    void onRead(uv_stream_t *client, ssize_t nread, const uv_buf_t *buf);

    EventLoop *event_loop() {
        return _eventLoop;
    }

    void setUserData(void *data) {
        this->userData = data;
    }

    void *getUserData() {
        return this->userData;
    }

    uv_timer_t *getTimer() {
        return &heartbeat_timer;
    }

    // loop 线程：uv_timer_init 成功后由 EventLoop::startHeartbeatTimer 调用。
    // closeInLoop 据此决定是否关闭定时器——未初始化的 uv_timer_t 不能传给 uv_close
    // （连接失败/未配空闲检测的连接上它从未 init）
    void markTimerInited() {
        timer_inited_ = true;
    }

    char *getEventPackBuff(int needLen);

    uint64_t nowTime();

    // 线程安全：标记关闭并入队清理；幂等
    void close();

    bool isClosed() const {
        return closed_.load(std::memory_order_acquire);
    }

    // 构造时缓存的本端/对端地址，关闭后仍可安全打印
    std::string getAddr() const {
        return addr_;
    }

    // 连接唯一 id：generateId() 生成，进程内唯一，0 保留为无效值
    uint32 getId() const {
        return id;
    }

    // 本连接的链路协议（构造时确定）：INNER 20B 头 / CLIENT 12B 头
    ProtoMode protoMode() const {
        return proto_mode;
    }

    // loop 线程：连接建立后刷新地址（出站连接构造时尚未 connect，无法取 peer）
    void refreshAddr();

    // peek next frame length without consuming:
    // -1 incomplete, -2 illegal length/bad magic(caller should close), else frame bytes = len field + 4
    int peekNextPackLen() const {
        int headerLen = proto_mode == ProtoMode::INNER ? INNER_HEADER_LEN : CLIENT_HEADER_LEN;
        auto readableBytes = (int) recv_buffer->storage().readableBytes();
        if (readableBytes < headerLen) {
            return -1;
        }
        // 头必须整体偷看：INNER 布局 msgLen@+0、msgId@+4、playerId@+8(8B)、magicNum@+16；
        // CLIENT 布局 msgLen@+0、msgId@+4、magicNum@+8（无 playerId）
        char hdr[INNER_HEADER_LEN];
        recv_buffer->storage().peek(hdr, headerLen);
        uint32 msgLen = ByteUtils::readInt32(hdr);
        if (msgLen > (uint32) (MAX_PACKET_SIZE - 4)) {
            return -2;
        }
        // 魔数在头尾（INNER@+16 / CLIENT@+8）：不匹配说明流已错位或对端不讲本协议，
        // 立即断连比黑盒错解更安全
        int magicOff = proto_mode == ProtoMode::INNER ? INNER_HEADER_LEN - 4 : 8;
        if (ByteUtils::readInt32(hdr + magicOff) != MAGIC_NUM) {
            return -2;
        }
        // 帧长必须落在本链路协议的合法区间内：不足一个头长说明是坏帧；超过本连接缓冲容量则
        // 这条连接永远收不全它（ring 写满也凑不出完整帧），两者都按非法帧直接断连，
        // 不必等到 ring 被灌满才在 uv_alloc_cb 里超时关闭
        int frameLen = (int) msgLen + 4;
        if (frameLen < headerLen || recv_buffer->storage().capacity() < (size_t) frameLen) {
            return -2;
        }
        if (msgLen > (uint32) (readableBytes - 4)) {
            return -1;
        }
        return frameLen;
    }

    int getPack(char *outPacket, int packLen) const {
        return (int) recv_buffer->readBytes(outPacket, packLen);
    }

    void doUvSend();


    core::ByteBuffer *recv_buffer;
    core::ByteBuffer *send_buff;

    EventLoop *_eventLoop;
    uint64 last_recv_time;
    uint64 last_send_time;
    uv_timer_t heartbeat_timer;
    uv_tcp_t *client;


private:
    friend class EventLoop;
    ATHENA_CHANNEL_TEST_FRIEND

    void eventLoopWrite(int msgId, const std::shared_ptr<google::protobuf::Message> &body, int64_t playerId);

    void eventLoopRawWrite(int msgId, const std::string &body, int64_t playerId);

    void closeInLoop();

    // loop 线程：tcp 句柄的 close 回调。释放 uv_tcp_t 并把 client 置空，再向 Channel 报到。
    // 静态成员：报到可能让 Channel 被析构，不能在成员函数里续用 this
    static void closeTcpCb(uv_handle_t *handle);

    // loop 线程：定时器句柄的 close 回调，只向 Channel 报到
    static void closeTimerCb(uv_handle_t *handle);

    // loop 线程：一个 uv 句柄(tcp/timer)的 close 回调完成后报到，两个都完成才解除注册表持有
    void onHandleClosed(bool timer);

    static std::string getAddrString(const struct sockaddr_storage &addr);    static uint32 generateId();

    std::string computeAddr();

    void *userData;
    std::atomic<bool> closed_{false};
    bool tcp_closed_ = false;
    bool timer_closed_ = false;
    // loop 线程：uv_timer_init 成功后置位（markTimerInited）。closeInLoop 据此决定是否
    // 关闭定时器——未初始化的 uv_timer_t 不能传给 uv_close
    // （连接失败/未配空闲检测的连接上它从未 init）
    bool timer_inited_ = false;
    std::string addr_;
    uint32 id;
    // 本连接的链路协议（构造时确定），决定收发帧头布局
    ProtoMode proto_mode;
    // inline 变量（C++17）：类内初始化的静态成员须标 inline 才能过 MSVC C2864
    inline static std::atomic<uint32> next_id{0};
};


} // namespace transport

#endif //ATHENA_CHANNEL_H
