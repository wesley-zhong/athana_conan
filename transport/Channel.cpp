//
// Created by zhongweiqi on 2025/10/23.
//

#include "Channel.h"
#include <sstream>
#include "log/XLog.h"
#include "EventLoop.h"
#include "common/ObjectPool.hpp"

namespace transport
{
    Channel::Channel(EventLoop* event_loop, uv_tcp_t* tcp,
                     size_t recvBuffSize, size_t sendBuffSize, ProtoMode protoMode)
                     : _eventLoop(event_loop), client(tcp),
                     last_recv_time(0), last_send_time(0),
                     userData(nullptr),
                     id(generateId()), proto_mode(protoMode)
    {
        // 收发 ring 分开设容，容量可配（传 0 取 DEFAULT_BUFF_SIZE=64K，内部向上取 2 的幂：
        // 实际分配 128K，可用 128K-1）。缓冲上限就是这条连接能收发的最大帧长：
        // 入站帧整帧 > 可用容量时 ring 写满也凑不出完整帧，uv_alloc_cb 按“ring 满”关连接；
        // 出站帧 > 可用容量时被 eventLoopWrite 拒绝——业务有大帧时按实际最大帧长配置
        // recv-buff-size/send-buff-size（配置检查见 checkBuffSize）
        recv_buffer = new core::ByteBuffer(clampBuffSize(recvBuffSize));
        send_buff = new core::ByteBuffer(clampBuffSize(sendBuffSize));
        heartbeat_timer.data = this;
        addr_ = computeAddr();
    }

    Channel::~Channel()
    {
        delete recv_buffer;
        delete send_buff;
        // 兜底：正常路径 uv_tcp_t 在 closeTcpCb 里就释放了，client 已置空。
        // 非空说明这个 Channel 没走完 close 序列（如 loop 停机兜底时注册表里还挂着
        // 未关闭的连接）：doRun 收尾已用 uv_walk 关闭全部残留句柄且不带回调，
        // 此后不会再有 libuv 回调引用这块内存，这里直接释放
        delete client;
    }

    // next_id 从 1 起发（先自增再取），0 永不发出去，保留为“无效 id”哨兵。
    // fetch_add 放任回绕：进程生命周期内建立 2^32 条连接才会重号，届时老连接
    // 早已回收；如需严格不重，这里换成 (n % max) + 1 之类的策略即可
    uint32 Channel::generateId()
    {
        return next_id.fetch_add(1, std::memory_order_relaxed) + 1;
    }

    std::string Channel::computeAddr()
    {
        // client 的 Channel 在 connect 完成前构造：未连接的 socket 上 getpeername/getsockname
        // 均失败且不写出参，addr 必须零初始化并检查返回值，否则拿栈上残留值判 family
        struct sockaddr_storage addr{};
        int addr_len = sizeof(addr);
        std::string right = "unconnected";
        if (uv_tcp_getpeername(client, (struct sockaddr*)&addr, &addr_len) == 0)
        {
            right = getAddrString(addr);
        }
        addr_len = sizeof(addr);
        std::string left = "unconnected";
        if (uv_tcp_getsockname(client, (struct sockaddr*)&addr, &addr_len) == 0)
        {
            left = getAddrString(addr);
        }
        return "[L:/" + left + " - R:/" + right + "]";
    }

    void Channel::refreshAddr()
    {
        addr_ = computeAddr();
    }

    void Channel::onRead(uv_stream_t* stream, ssize_t nread, const uv_buf_t* buf)
    {
        if (nread > 0)
        {
            // ring 满时 uv_alloc_cb 走 dummy 1 字节路径并已 close()：
            // 这 1 字节不属于 ring，推进索引会被拒绝
            if (isClosed())
            {
                return;
            }
            if (!recv_buffer->advanceWriteIndex(nread))
            {
                // 理论不可达（nread ≤ alloc 给出的连续写窗口），防御性关闭
                ERR_LOG("advanceWriteIndex failed from {}, close it", this->getAddr());
                this->close();
                return;
            }
            last_recv_time = nowTime();
            return;
        }
        if (nread < 0)
        {
            if (nread == UV_EOF)
            {
                INFO_LOG(" client ={} closed ", this->getAddr());
            }
            else
            {
                ERR_LOG("read error, nread = {} addr = {}", nread, this->getAddr());
            }
            this->close();
        }
    }

    void Channel::sendMsg(int msgId, std::shared_ptr<google::protobuf::Message> msg, int64_t playerId)
    {
        // 通过注册表拿到 shared_ptr，任务持有期间 channel 保证存活
        std::shared_ptr<Channel> self = _eventLoop->channelPtr(this);
        if (self == nullptr || isClosed())
        {
            return;
        }
        _eventLoop->executeOnEventLoop([self, msgId, msg, playerId]()
        {
            self->eventLoopWrite(msgId, msg, playerId);
        });
    }

    void Channel::sendRawMsg(int msgId, const char* data, int len, int64_t playerId)
    {
        if (data == nullptr || len <= 0)
        {
            return;
        }
        // body 按值捕获进任务，跨线程投递期间数据保持存活
        std::string body(data, (size_t)len);
        sendRawMsg(msgId, std::move(body), playerId);
    }

    void Channel::sendRawMsg(int msgId, std::string body, int64_t playerId)
    {
        std::shared_ptr<Channel> self = _eventLoop->channelPtr(this);
        if (self == nullptr || isClosed())
        {
            return;
        }
        _eventLoop->executeOnEventLoop([self, msgId, body = std::move(body), playerId]()
        {
            self->eventLoopRawWrite(msgId, body, playerId);
        });
    }

    void Channel::initPackTime()
    {
        last_recv_time = last_send_time = nowTime();
    }

    void Channel::close()
    {
        if (closed_.exchange(true, std::memory_order_acq_rel))
        {
            return;
        }
        std::shared_ptr<Channel> self = _eventLoop->channelPtr(this);
        if (self == nullptr)
        {
            return;
        }
        _eventLoop->executeOnEventLoop([self]()
        {
            self->closeInLoop();
        });
    }

    void Channel::closeInLoop()
    {
        uv_read_stop((uv_stream_t*)client);
        // close 回调完成后由 onHandleClosed 解除 EventLoop 的注册持有；
        // 在途 uv_write 会被 libuv 以 UV_ECANCELED 取消，回调先于 tcp close 回调执行
        // libuv 调用 close_cb 之前已把句柄摘出 handle_queue，此后不再访问它，
        // 所以回调里可以释放 uv_tcp_t（否则每个连接泄漏一个句柄）
        uv_close((uv_handle_t*)client, closeTcpCb);
        if (timer_inited_)
        {
            uv_close((uv_handle_t*)getTimer(), closeTimerCb);
        }
        else
        {
            // 定时器从未初始化，不会有 close 回调替它报到，这里直接标记完成
            timer_closed_ = true;
        }
        _eventLoop->onClosed(this);
    }

    void Channel::closeTcpCb(uv_handle_t* handle)
    {
        // handle->data 必须在释放句柄内存之前取出
        Channel* channel = static_cast<Channel*>(handle->data);
        // libuv 调用 close_cb 之前已把句柄摘出 handle_queue，之后不再访问它，
        // 所以可以在这里释放 uv_tcp_t（原先没有任何地方释放，每个连接泄漏一个句柄）。
        // 置空 client 后 ~Channel 的兜底 delete 不会重复释放
        // uv_tcp_t 以 uv_stream_t/uv_handle_t 作为首成员，句柄指针即 tcp 指针，
        // 这里的下行转换与 libuv 自己 close_cb 里惯用的写法一致
        delete reinterpret_cast<uv_tcp_t*>(handle);
        channel->client = nullptr;
        // 报到可能触发 releaseChannel，最后一个 shared_ptr 由此析构 Channel，之后不能再碰 channel
        channel->onHandleClosed(false);
    }

    void Channel::closeTimerCb(uv_handle_t* handle)
    {
        static_cast<Channel*>(handle->data)->onHandleClosed(true);
    }

    // timer=true 表示定时器句柄关闭完成，否则是 tcp 句柄
    void Channel::onHandleClosed(bool timer)
    {
        if (timer)
        {
            timer_closed_ = true;
        }
        else
        {
            tcp_closed_ = true;
        }
        if (tcp_closed_ && timer_closed_)
        {
            _eventLoop->releaseChannel(this);
        }
    }

    void Channel::eventLoopWrite(int msgId, const std::shared_ptr<google::protobuf::Message>& msg, int64_t playerId)
    {
        if (closed_)
        {
            return;
        }
        bool needCallSend = send_buff->storage().readableBytes() == 0;

        int64 bodyLen = (int64)msg->ByteSizeLong();
        // 帧长 = 头 + body：INNER 20B 头（msgLen+msgId+playerId(8B)+magicNum），
        // CLIENT 12B 头（msgLen+msgId+magicNum），len 字段均不含自身 4B
        int headerLen = proto_mode == ProtoMode::INNER ? INNER_HEADER_LEN : CLIENT_HEADER_LEN;
        int lenOverhead = proto_mode == ProtoMode::INNER ? INNER_LEN_OVERHEAD : CLIENT_LEN_OVERHEAD;
        int64 frameLen = bodyLen + headerLen;
        if (frameLen > MAX_PACKET_SIZE)
        {
            ERR_LOG(" msgId = {} frame too large frameLen ={}, drop it", msgId, frameLen);
            return;
        }
        // the whole frame must fit into send buff, a partial frame would desync the stream
        if (send_buff->storage().writableBytes() < (size_t)frameLen)
        {
            ERR_LOG("send buff full, msgId ={} frameLen ={}, drop it", msgId, frameLen);
            return;
        }
        char* packBuf = getEventPackBuff((int32)bodyLen);
        if (packBuf == nullptr)
        {
            ERR_LOG(" msgId = {} alloc pack buff failed, drop it", msgId);
            return;
        }
        if (!msg->SerializeToArray(packBuf, (int32)bodyLen))
        {
            ERR_LOG(" msgId = {} serialize failed", msgId);
            return;
        }
        int32 len = (int32)bodyLen;
        send_buff->writeInt32(len + lenOverhead);
        send_buff->writeInt32(msgId);
        if (proto_mode == ProtoMode::INNER)
        {
            // playerId 按 8 字节补码原样写入，对端 Decoder 按位读回，64 位 id 不截断
            send_buff->writeInt64((uint64) playerId);
        }
        // 两种帧头都以魔数收尾：INNER 紧跟 playerId（@+16），CLIENT 紧跟 msgId（@+8）
        send_buff->writeInt32(MAGIC_NUM);
        send_buff->writeBytes(packBuf, len);
        last_send_time = nowTime();

        // do send
        if (needCallSend)
        {
            doUvSend();
        }
    }

    void Channel::eventLoopRawWrite(int msgId, const std::string& body, int64_t playerId)
    {
        if (closed_)
        {
            return;
        }
        bool needCallSend = send_buff->storage().readableBytes() == 0;

        int64 bodyLen = (int64)body.size();
        // 帧长 = 头 + body：INNER 20B 头（msgLen+msgId+playerId(8B)+magicNum），
        // CLIENT 12B 头（msgLen+msgId+magicNum），len 字段均不含自身 4B
        int headerLen = proto_mode == ProtoMode::INNER ? INNER_HEADER_LEN : CLIENT_HEADER_LEN;
        int lenOverhead = proto_mode == ProtoMode::INNER ? INNER_LEN_OVERHEAD : CLIENT_LEN_OVERHEAD;
        int64 frameLen = bodyLen + headerLen;
        if (frameLen > MAX_PACKET_SIZE)
        {
            ERR_LOG(" msgId = {} frame too large frameLen ={}, drop it", msgId, frameLen);
            return;
        }
        if (send_buff->storage().writableBytes() < (size_t)frameLen)
        {
            ERR_LOG("send buff full, msgId ={} frameLen ={}, drop it", msgId, frameLen);
            return;
        }
        int32 len = (int32)bodyLen;
        send_buff->writeInt32(len + lenOverhead);
        send_buff->writeInt32(msgId);
        if (proto_mode == ProtoMode::INNER)
        {
            send_buff->writeInt64((uint64) playerId);
        }
        // 两种帧头都以魔数收尾：INNER 紧跟 playerId（@+16），CLIENT 紧跟 msgId（@+8）
        send_buff->writeInt32(MAGIC_NUM);
        // writeBytes 参数已是 const char*，body.data() 直接传入
        send_buff->writeBytes(body.data(), len);
        last_send_time = nowTime();

        if (needCallSend)
        {
            doUvSend();
        }
    }

    void Channel::doUvSend()
    {
        if (closed_)
        {
            return;
        }
        size_t needSendLen = 0;
        const uint8_t* sendPtr = send_buff->storage().linearReadablePtr(&needSendLen);
        if (needSendLen == 0)
        {
            return;
        }
        auto* req = new uv_write_t;
        uv_buf_t buf = uv_buf_init((char*)sendPtr, (unsigned)needSendLen);

        WritePack* write_pack = core::ObjPool::GetPool<WritePack>().acquirePtr();
        write_pack->_channel = this;
        write_pack->sendSize = (int32)needSendLen;
        req->data = write_pack;
        int ret = uv_write(req, (uv_stream_t*)client, &buf, 1,
                           [](uv_write_t* req1, int status)
                           {
                               auto* write_pack = (WritePack*)req1->data;
                               Channel* channel = write_pack->_channel;

                               if (status < 0)
                               {
                                   // 在途写被关闭取消时不再重复 close
                                   ERR_LOG("write failed: {}, addr: {}", uv_strerror(status), channel->getAddr());
                                   if (status != UV_ECANCELED)
                                   {
                                       channel->close();
                                   }
                               }
                               else
                               {
                                   // 只有成功时才推进索引并继续发送；推进失败（理论不可达，
                                   // sendSize 即刚发出的连续可读长度）说明流已错位，关连接
                                   if (!channel->send_buff->storage().advanceReadIndex(write_pack->sendSize))
                                   {
                                       ERR_LOG("advanceReadIndex failed, addr: {}", channel->getAddr());
                                       channel->close();
                                   }
                                   else
                                   {
                                       channel->doUvSend();
                                   }
                               }

                               core::ObjPool::GetPool<WritePack>().release(write_pack);
                               delete req1;
                           });
        if (ret != 0)
        {
            // uv_write 同步失败时不会触发回调，这里手动回收
            ERR_LOG("uv_write failed: {}, addr: {}", uv_strerror(ret), getAddr());
            core::ObjPool::GetPool<WritePack>().release(write_pack);
            delete req;
            close();
        }
    }


    std::string Channel::getAddrString(const struct sockaddr_storage& addr)
    {
        std::ostringstream ss;

        char ip[INET6_ADDRSTRLEN] = {0};
        int port = 0;

        // 提取 IP 和端口
        if (addr.ss_family == AF_INET)
        {
            struct sockaddr_in* addr4 = (struct sockaddr_in*)&addr;
            uv_ip4_name(addr4, ip, sizeof(ip));
            port = core::Endian::fromNetwork16(addr4->sin_port);
            ss << ip << ":" << port;
        }
        else if (addr.ss_family == AF_INET6)
        {
            struct sockaddr_in6* addr6 = (struct sockaddr_in6*)&addr;
            uv_ip6_name(addr6, ip, sizeof(ip));
            port = core::Endian::fromNetwork16(addr6->sin6_port);
            ss << ip << ":" << port;
        }
        else
        {
            // getAddrString 只处理 v4/v6；这里带出 family 值方便定位（如 AF_UNSPEC=0，
            // 说明调用方在未连接/取地址失败时把未初始化的 storage 传了进来）
            ERR_LOG("getAddrString unknown address family ={}", (int) addr.ss_family);
        }
        return ss.str();
    }

    uint64_t Channel::nowTime()
    {
        return uv_now(event_loop()->uv_loop());
    }


    char* Channel::getEventPackBuff(int needLen)
    {
        return _eventLoop->getPacketBuff(needLen);
    }
} // namespace transport
