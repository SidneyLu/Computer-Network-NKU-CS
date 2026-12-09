#include "sender.h"

#include "udp_socket.h"

#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>

namespace rdt {
namespace {

using Clock = std::chrono::steady_clock;

// 发送端未确认段表中的条目状态
struct Packet {
    Type type = Type::Data;               // 段类型（SYN / DATA / FIN）
    std::vector<uint8_t> payload;         // 段负载字节（用于重传）
    bool acked = false;                   // 是否已被 SACK 或控制段确认
    bool fast = false;                    // 是否已触发过一次快速选择重传
    int retries = 0;                      // 累计重传次数
    Clock::time_point sent{};             // 最近一次发送时间戳（用于 RTO 计时）
};

// 发送端连接生命周期状态
enum class Phase { Idle, Connecting, Open, Done, Failed };

}  // namespace

struct ReliableSender::Impl {
    SenderHandlers handlers;              // 上层回调（日志、状态栏）
    int drop_percent = 0;                 // 模拟发送丢包率（0~80%）
    std::size_t payload_limit = kDefaultPayload;  // 单段最大负载字节数（默认 32，文件模式 8192）
    uint32_t window_size = kWindow;       // 发送窗口大小（1~256，默认 4）
    std::mutex mu;                        // 保护共享状态与 pending 队列的互斥锁
    std::condition_variable cv;           // 用于阻塞 connect、wait_idle、close 与工作线程唤醒
    std::thread worker;                   // 发送端后台协议线程
    bool running = true;                  // 工作线程存活标志
    bool start_session = false;           // 触发新一轮连接会话的信号标志
    bool close_requested = false;         // 上层请求关闭连接的标志
    std::string host;                     // 目标主机 IPv4 字符串
    uint16_t port = 0;                    // 目标端口号
    Phase phase = Phase::Idle;            // 当前连接阶段
    std::wstring error;                   // 最近一次失败原因
    std::vector<uint8_t> pending;         // 待发送的应用层字节缓冲区
    bool transfer_active = false;         // 当前是否有正在计时的发送批次
    Clock::time_point transfer_start{};   // 本批次传输开始时间
    uint64_t transfer_bytes = 0;          // 本批次累计入队字节数
    Stats stats{};                        // 发送端统计计数

    // 触发日志回调
    void log(const std::wstring& line)
    {
        if (handlers.log)
        {
            handlers.log(line);
        }
    }

    // 触发状态栏回调
    void status(const std::wstring& line)
    {
        if (handlers.status)
        {
            handlers.status(line);
        }
    }

    // 结束当前会话并更新最终状态与通知等待线程
    void finish(Phase next, const std::wstring& message)
    {
        std::wstring done_status = L"连接已关闭";
        {
            std::lock_guard<std::mutex> lock(mu);
            phase = next;                 // 切换到 Done 或 Failed 阶段
            error = message;              // 记录错误信息
            close_requested = false;      // 清除关闭请求标志
            pending.clear();              // 清空未发完的待发送队列
            transfer_active = false;      // 终止当前批次计时
            if (next == Phase::Done && stats.data_bytes > 0)
            {
                // 若本轮曾完成数据发送，在关闭状态中也保留用时和平均吞吐率摘要
                const double sec = stats.elapsed_ms > 0 ? static_cast<double>(stats.elapsed_ms) / 1000.0 : 0.001;
                const double kbps = (static_cast<double>(stats.data_bytes) / 1024.0) / sec;
                const double mbps = (static_cast<double>(stats.data_bytes) * 8.0) / sec / 1000000.0;
                wchar_t buf[180];
                swprintf_s(buf, L"连接已关闭（传输 %llu 字节，用时 %.3f s，平均吞吐率 %.2f KB/s / %.2f Mbps）",
                           static_cast<unsigned long long>(stats.data_bytes),
                           static_cast<double>(stats.elapsed_ms) / 1000.0, kbps, mbps);
                done_status = buf;
            }
        }
        if (!message.empty())
        {
            log(message);
        }
        status(next == Phase::Done ? done_status : message);
        cv.notify_all();                  // 唤醒可能在 connect / wait_idle / close 中等待的线程
    }

    // 单次完整连接会话：三次握手 -> 流水线与选择重传 -> 挥手关闭
    void session()
    {
        std::string host_copy;
        uint16_t port_copy = 0;
        int drop = 0;
        uint32_t win = kWindow;
        {
            std::lock_guard<std::mutex> lock(mu);
            host_copy = host;             // 快照目标地址
            port_copy = port;             // 快照目标端口
            drop = drop_percent;          // 快照模拟丢包率
            win = window_size;            // 快照本轮发送窗口大小
            transfer_active = false;
            transfer_bytes = 0;
            stats = {};                   // 重置本轮会话统计
        }

        UdpSocket udp;
        udp.set_drop_percent(drop);       // 配置模拟丢包
        udp.set_drop_log([this](const std::wstring& line) { log(line); });
        std::wstring error_text;
        // 绑定本地临时端口并设置对端地址
        if (!udp.bind_port(0, error_text) || !udp.set_peer(host_copy, port_copy, error_text))
        {
            finish(Phase::Failed, error_text);
            return;
        }

        std::map<uint32_t, Packet> flight;// 未确认段表（序号 -> 段状态）
        uint32_t send_base = kInitialSeq; // 发送窗口左沿（最老未确认序号）
        uint32_t next_seq = kInitialSeq;  // 下一个待分配序号
        bool fin_sent = false;            // 是否已发出 FIN 段
        uint32_t fin_seq = 0;             // FIN 段所占序号

        // 从 send_base 起连续移除已确认的段，推动发送窗口左沿前进
        auto slide = [&] {
            while (flight.count(send_base) != 0 && flight[send_base].acked)
            {
                flight.erase(send_base);
                ++send_base;
            }
        };

        // 构造段、发出 UDP 数据报并在 flight 中登记/更新发送时间与重传计数
        auto transmit = [&](Type type, uint32_t seq, std::vector<uint8_t> payload, bool retransmission) {
            Segment segment;
            segment.type = type;
            segment.seq = seq;
            segment.payload = payload;
            udp.send_segment(segment);    // 经 UdpSocket 发送（可能触发模拟丢包）
            Packet& packet = flight[seq];
            packet.type = type;
            packet.payload = std::move(payload);
            packet.sent = Clock::now();   // 记录本次发送时刻
            if (retransmission)
            {
                ++packet.retries;         // 递增该段重传次数
                ++stats.retransmitted;    // 递增全局重传次数
            }
            else
            {
                packet.retries = 0;
                packet.fast = false;
                packet.acked = false;
                if (type == Type::Data)
                {
                    ++stats.data_sent;    // 仅首次发送 DATA 时计入 data_sent
                }
            }
            wchar_t text[160];
            swprintf_s(text, retransmission ? L"重传 %s seq=%u  发送窗口 [%u, %u)" : L"发送 %s seq=%u  发送窗口 [%u, %u)",
                       type_name(type), seq, send_base, send_base + win);
            log(text);
        };

        // 重传次数耗尽时向对端发送 RST 并终止会话
        auto fail_retries = [&](uint32_t seq) {
            Segment reset;
            reset.type = Type::Rst;
            reset.seq = seq;
            udp.send_segment(reset);
            wchar_t text[96];
            swprintf_s(text, L"seq=%u 重传次数用尽，发送 RST", seq);
            finish(Phase::Failed, text);
        };

        // 发送首个 SYN 段发起连接建立
        transmit(Type::Syn, kInitialSeq, {}, false);
        next_seq = kInitialSeq + 1;
        status(L"正在建立连接");

        while (running)
        {
            Segment incoming;
            std::wstring recv_error;
            // 每次最多等待 50 ms 接收对端控制段，以便及时检查重传定时器与新数据
            if (udp.recv_segment(incoming, 50, recv_error))
            {
                if (incoming.type == Type::Rst)
                {
                    finish(Phase::Failed, L"对端复位连接");
                    return;
                }
                if (incoming.type == Type::SynAck && incoming.seq == kInitialSeq)
                {
                    // 收到匹配的 SYNACK：确认 SYN、滑动窗口并回送握手 ACK
                    if (flight.count(kInitialSeq) != 0)
                    {
                        flight[kInitialSeq].acked = true;
                    }
                    slide();
                    Segment ack;
                    ack.type = Type::Ack;
                    ack.seq = kInitialSeq;
                    udp.send_segment(ack);
                    log(L"收到 SYNACK，发送 ACK，连接已建立");
                    {
                        std::lock_guard<std::mutex> lock(mu);
                        phase = Phase::Open;  // 标记连接已就绪
                    }
                    status(L"已连接，发送窗口大小 " + std::to_wstring(win));
                    cv.notify_all();          // 唤醒 connect() 等待线程
                }
                else if (incoming.type == Type::Sack)
                {
                    ++stats.sack_received;
                    const uint32_t sack_base = incoming.seq;       // 接收端期望的下一个按序序号
                    for (auto& item : flight)
                    {
                        // 序号小于 sack_base 的段均已被接收端按序交付
                        if (item.first < sack_base)
                        {
                            item.second.acked = true;
                        }
                    }
                    for (std::size_t byte_idx = 0; byte_idx < incoming.payload.size(); ++byte_idx)
                    {
                        const uint8_t byte = incoming.payload[byte_idx];
                        if (byte == 0)
                        {
                            continue;
                        }
                        for (uint32_t b = 0; b < 8; ++b)
                        {
                            if ((byte & (1u << b)) == 0)
                            {
                                continue;
                            }
                            const uint32_t offset = static_cast<uint32_t>(byte_idx * 8 + b);
                            if (offset >= kMaxWindow)
                            {
                                break;
                            }
                            // 将位图指明已缓存的失序序号标记为已确认
                            const auto found = flight.find(sack_base + offset);
                            if (found != flight.end())
                            {
                                found->second.acked = true;
                            }
                        }
                    }
                    slide();              // 推进发送窗口左沿
                    // 计算当前已确认的最高序号上界，用于识别窗口内的空洞
                    uint32_t highest = sack_base;
                    for (const auto& item : flight)
                    {
                        if (item.second.acked && item.first >= highest)
                        {
                            highest = item.first + 1;
                        }
                    }
                    const std::wstring mask_text = format_sack_mask(incoming.payload);
                    wchar_t text[192];
                    swprintf_s(text, L"收到 SACK 左沿=%u 掩码=%ls  发送窗口 [%u, %u)", sack_base, mask_text.c_str(), send_base, send_base + win);
                    log(text);
                    // 选择重传：仅对尚未确认、未触发过快速重传且序号低于 highest 的空洞段重传一次
                    for (auto& item : flight)
                    {
                        if (item.second.acked || item.second.fast || item.first >= highest)
                        {
                            continue;
                        }
                        item.second.fast = true;  // 标记已快速重传，避免后续 SACK 重复触发
                        item.second.sent = Clock::now();
                        ++item.second.retries;
                        ++stats.retransmitted;
                        Segment again;
                        again.type = item.second.type;
                        again.seq = item.first;
                        again.payload = item.second.payload;
                        udp.send_segment(again);
                        swprintf_s(text, L"选择重传 %s seq=%u", type_name(item.second.type), item.first);
                        log(text);
                        if (item.second.retries > kMaxRetries)
                        {
                            fail_retries(item.first);
                            return;
                        }
                    }
                }
                else if (incoming.type == Type::FinAck)
                {
                    // 收到 FINACK：标记 FIN 已确认并滑动窗口
                    const auto found = flight.find(incoming.seq);
                    if (found != flight.end())
                    {
                        found->second.acked = true;
                    }
                    slide();
                    wchar_t text[80];
                    swprintf_s(text, L"收到 FINACK seq=%u", incoming.seq);
                    log(text);
                }
            }
            else if (!recv_error.empty())
            {
                if (recv_error.find(L"校验和") != std::wstring::npos)
                {
                    ++stats.checksum_dropped;  // 校验和错误只丢弃计数，不改变窗口与状态
                    log(L"丢弃校验和错误的段");
                }
                else
                {
                    finish(Phase::Failed, recv_error);
                    return;
                }
            }

            // 扫描未确认段表，找出距上次发送已超过 RTO（400 ms）的段
            const auto now = Clock::now();
            std::vector<uint32_t> due;
            for (const auto& item : flight)
            {
                if (item.second.acked)
                {
                    continue;
                }
                const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - item.second.sent).count();
                if (elapsed >= kRtoMs)
                {
                    due.push_back(item.first);
                }
            }
            for (uint32_t seq : due)
            {
                Packet& packet = flight[seq];
                if (packet.retries >= kMaxRetries)
                {
                    fail_retries(seq);    // 超过最大重传次数，复位退出
                    return;
                }
                packet.sent = Clock::now();
                ++packet.retries;
                ++stats.retransmitted;
                Segment again;
                again.type = packet.type;
                again.seq = seq;
                again.payload = packet.payload;
                udp.send_segment(again);
                wchar_t text[120];
                swprintf_s(text, L"超时重传 %s seq=%u 第 %d 次", type_name(packet.type), seq, packet.retries);
                log(text);
            }

            // 若发送窗口未满且 pending 仍有数据，持续切分并流水线发送 DATA 段
            bool closing = false;
            {
                std::lock_guard<std::mutex> lock(mu);
                closing = close_requested;
                while (!fin_sent && next_seq < send_base + win && !pending.empty())
                {
                    const std::size_t limit = payload_limit == 0 || payload_limit > kMaxPayload ? kDefaultPayload : payload_limit;
                    const std::size_t size = pending.size() < limit ? pending.size() : limit;
                    std::vector<uint8_t> chunk(pending.begin(), pending.begin() + static_cast<std::ptrdiff_t>(size));
                    pending.erase(pending.begin(), pending.begin() + static_cast<std::ptrdiff_t>(size));
                    const uint32_t seq = next_seq++;
                    flight[seq] = {};
                    // 先占住序号，真正发送放到锁外会让窗口计算和 pending 交错。这里持锁发送，日志回调不得再调用发送接口。
                    Segment segment;
                    segment.type = Type::Data;
                    segment.seq = seq;
                    segment.payload = std::move(chunk);
                    Packet& packet = flight[seq];
                    packet.type = Type::Data;
                    packet.payload = segment.payload;
                    packet.sent = Clock::now();
                    ++stats.data_sent;
                    udp.send_segment(segment);
                    wchar_t text[160];
                    swprintf_s(text, L"发送 DATA seq=%u len=%u  发送窗口 [%u, %u)", seq, static_cast<unsigned>(packet.payload.size()), send_base,
                               send_base + win);
                    log(text);
                }
            }

            // 检查当前批次数据是否全部确认完毕，若是则计算传输时间与平均吞吐率
            {
                std::lock_guard<std::mutex> lock(mu);
                if (transfer_active && pending.empty() && flight.empty())
                {
                    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - transfer_start).count();
                    stats.data_bytes = transfer_bytes;
                    stats.elapsed_ms = static_cast<uint64_t>(ms);
                    const double sec = ms > 0 ? static_cast<double>(ms) / 1000.0 : 0.001;
                    const double kbps = (static_cast<double>(transfer_bytes) / 1024.0) / sec;
                    const double mbps = (static_cast<double>(transfer_bytes) * 8.0) / sec / 1000000.0;
                    transfer_active = false;  // 本批次计时结束
                    wchar_t summary[180];
                    swprintf_s(summary, L"传输完成：%llu 字节，用时 %.3f s，平均吞吐率 %.2f KB/s (%.2f Mbps)",
                               static_cast<unsigned long long>(stats.data_bytes),
                               static_cast<double>(stats.elapsed_ms) / 1000.0, kbps, mbps);
                    log(summary);
                    status(summary);
                    cv.notify_all();      // 唤醒 wait_idle() 等待线程
                }
            }

            // 若上层已请求关闭且全部数据均已确认，发送 FIN 段
            if (closing && !fin_sent)
            {
                bool pending_empty = false;
                {
                    std::lock_guard<std::mutex> lock(mu);
                    pending_empty = pending.empty();
                }
                if (pending_empty && send_base == next_seq)
                {
                    fin_seq = next_seq++;
                    transmit(Type::Fin, fin_seq, {}, false);
                    fin_sent = true;
                    status(L"数据已确认，正在关闭连接");
                }
            }

            // 当 FIN 已被 FINACK 确认时，正常结束本次会话
            if (fin_sent && (send_base > fin_seq || (flight.count(fin_seq) != 0 && flight[fin_seq].acked)))
            {
                finish(Phase::Done, L"");
                log(L"FIN 已确认，发送端关闭");
                return;
            }
        }
        finish(Phase::Failed, L"发送端已停止");
    }
};

// 构造发送端对象并启动后台工作线程等待会话请求
ReliableSender::ReliableSender(SenderHandlers handlers) : impl_(new Impl)
{
    impl_->handlers = std::move(handlers);
    impl_->worker = std::thread([this] {
        while (impl_->running)
        {
            {
                std::unique_lock<std::mutex> lock(impl_->mu);
                impl_->cv.wait(lock, [this] { return !impl_->running || impl_->start_session; });
                if (!impl_->running)
                {
                    return;
                }
                impl_->start_session = false;
            }
            impl_->session();             // 执行一次完整的连接会话
        }
    });
}

// 析构时停止后台线程并释放实现对象
ReliableSender::~ReliableSender()
{
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        impl_->running = false;
        impl_->phase = Phase::Failed;
    }
    impl_->cv.notify_all();
    if (impl_->worker.joinable())
    {
        impl_->worker.join();
    }
    delete impl_;
}

// 设置发送端模拟丢包率
void ReliableSender::set_drop_percent(int percent)
{
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->drop_percent = percent;
}

// 设置单段最大负载字节数（越界时回退到默认 32 字节）
void ReliableSender::set_payload_limit(std::size_t limit)
{
    if (limit == 0 || limit > kMaxPayload)
    {
        limit = kDefaultPayload;
    }
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->payload_limit = limit;
}

// 设置发送窗口大小（钳位在 [1, kMaxWindow]）
void ReliableSender::set_window_size(uint32_t window)
{
    if (window == 0)
    {
        window = 1;
    }
    if (window > kMaxWindow)
    {
        window = kMaxWindow;
    }
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->window_size = window;
}

// 获取当前配置的发送窗口大小
uint32_t ReliableSender::window_size() const
{
    std::lock_guard<std::mutex> lock(impl_->mu);
    return impl_->window_size;
}

// 发起面向连接的三次握手并阻塞等待结果
bool ReliableSender::connect(const std::string& host, uint16_t port, std::wstring& error)
{
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        if (impl_->phase == Phase::Connecting || impl_->phase == Phase::Open)
        {
            error = L"连接已经在进行";
            return false;
        }
        impl_->host = host;
        impl_->port = port;
        impl_->phase = Phase::Connecting;
        impl_->close_requested = false;
        impl_->pending.clear();
        impl_->error.clear();
        impl_->start_session = true;      // 唤醒工作线程进入 session()
    }
    impl_->cv.notify_all();
    std::unique_lock<std::mutex> lock(impl_->mu);
    impl_->cv.wait(lock, [this] {
        return impl_->phase == Phase::Open || impl_->phase == Phase::Failed || impl_->phase == Phase::Done || !impl_->running;
    });
    if (impl_->phase != Phase::Open)
    {
        error = impl_->error.empty() ? L"连接失败" : impl_->error;
        return false;
    }
    error.clear();
    return true;
}

// 将待发送字节追加到发送队列（若当前无活动批次则开启计时）
bool ReliableSender::send(const std::string& bytes, std::wstring& error)
{
    std::lock_guard<std::mutex> lock(impl_->mu);
    if (impl_->phase != Phase::Open)
    {
        error = L"尚未连接";
        return false;
    }
    if (!impl_->transfer_active)
    {
        impl_->transfer_active = true;
        impl_->transfer_start = Clock::now();
        impl_->transfer_bytes = 0;
    }
    impl_->transfer_bytes += bytes.size();
    impl_->pending.insert(impl_->pending.end(), bytes.begin(), bytes.end());
    error.clear();
    return true;
}

// 阻塞等待当前已入队的所有数据被接收端确认（不关闭连接）
bool ReliableSender::wait_idle(std::wstring& error)
{
    std::unique_lock<std::mutex> lock(impl_->mu);
    impl_->cv.wait(lock, [this] {
        return !impl_->transfer_active || impl_->phase != Phase::Open || !impl_->running;
    });
    if (impl_->phase != Phase::Open)
    {
        error = impl_->error.empty() ? L"连接已断开" : impl_->error;
        return false;
    }
    error.clear();
    return true;
}

// 请求关闭连接并阻塞等待 FIN/FINACK 完成
bool ReliableSender::close(std::wstring& error)
{
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        if (impl_->phase != Phase::Open)
        {
            error = impl_->phase == Phase::Done ? L"" : L"当前没有可关闭的连接";
            return impl_->phase == Phase::Done;
        }
        impl_->close_requested = true;    // 通知 session() 在数据发完后发送 FIN
    }
    std::unique_lock<std::mutex> lock(impl_->mu);
    impl_->cv.wait(lock, [this] { return impl_->phase == Phase::Done || impl_->phase == Phase::Failed || !impl_->running; });
    if (impl_->phase != Phase::Done)
    {
        error = impl_->error.empty() ? L"关闭失败" : impl_->error;
        return false;
    }
    error.clear();
    return true;
}

// 线程安全地读取当前统计信息快照
Stats ReliableSender::stats() const
{
    std::lock_guard<std::mutex> lock(impl_->mu);
    return impl_->stats;
}

}
