#include "receiver.h"

#include "udp_socket.h"

#include <chrono>
#include <cwchar>
#include <map>
#include <mutex>
#include <optional>
#include <thread>

namespace rdt {
namespace {

// 将 32 位 SACK 位掩码按大端序编码为 4 字节负载
std::vector<uint8_t> mask_bytes(uint32_t mask)
{
    return {static_cast<uint8_t>(mask >> 24), static_cast<uint8_t>(mask >> 16), static_cast<uint8_t>(mask >> 8), static_cast<uint8_t>(mask)};
}

}  // namespace

struct ReliableReceiver::Impl {
    ReceiverHandlers handlers;            // 上层回调集合（日志、状态、数据交付、关闭通知）
    int drop_percent = 0;                 // 模拟接收端回传控制段的丢包率
    uint32_t window_size = kWindow;       // 接收窗口大小（1~32，默认 4）
    std::mutex mu;                        // 保护配置与统计字段的互斥锁
    std::thread worker;                   // 后台接收与状态机线程
    bool running = false;                 // 控制接收循环继续运行的标志
    Stats stats{};                        // 接收端统计计数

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

    // 接收端主事件循环，绑定指定端口并处理握手、失序缓存与关闭
    void loop(uint16_t port)
    {
        uint32_t win = kWindow;           // 本次监听会话快照的接收窗口大小
        int drop = 0;                     // 本次监听会话快照的丢包率
        {
            std::lock_guard<std::mutex> lock(mu);
            win = window_size;
            drop = drop_percent;
        }
        UdpSocket udp;
        udp.set_accept_all(true);         // 接收端允许接收任意来源地址并自动记录对端
        udp.set_drop_percent(drop);       // 配置模拟丢包率
        udp.set_drop_log([this](const std::wstring& line) { log(line); });
        std::wstring error;
        if (!udp.bind_port(port, error))  // 绑定本地监听端口
        {
            log(error);
            status(error);
            return;
        }
        status(L"正在等待连接");

        uint32_t rcv_base = 0;            // 接收窗口左沿：下一个期待按序交付的序号
        bool connected = false;           // 是否已建立有效连接
        std::map<uint32_t, std::vector<uint8_t>> buffer;  // 失序段缓存表（序号 -> 负载）
        std::optional<uint32_t> fin_seq;  // 若 FIN 提前到达且前方有空洞，暂存其序号
        std::optional<uint32_t> acked_fin;// 记录最近一次已确认的 FIN 序号，用于处理重传 FIN
        bool has_data = false;            // 当前连接是否已收到过 DATA 段（用于计时起点）
        std::chrono::steady_clock::time_point transfer_start{};  // 首包到达时间点
        uint64_t received_bytes = 0;      // 当前连接已按序交付的总字节数

        // 构造并发送 SACK 段：seq 为接收窗口左沿，payload 为 32 位窗口缓存位掩码
        auto send_sack = [&] {
            uint32_t mask = 0;            // 第 bit 位为 1 表示 rcv_base + bit 已在缓存中
            for (uint32_t bit = 0; bit < win; ++bit)
            {
                if (buffer.count(rcv_base + bit) != 0)
                {
                    mask |= 1u << bit;    // 置位对应的失序缓存标志
                }
            }
            Segment sack;
            sack.type = Type::Sack;
            sack.seq = rcv_base;          // 左沿即期望收到的下一个按序序号
            sack.payload = mask_bytes(mask);
            udp.send_segment(sack);       // 发送 SACK 控制段
            ++stats.sack_sent;            // 累计发出的 SACK 数量
            wchar_t text[160];
            swprintf_s(text, L"发送 SACK 左沿=%u 掩码=0x%X  接收窗口 [%u, %u)", rcv_base, mask, rcv_base, rcv_base + win);
            log(text);
        };

        // 从 rcv_base 起将连续就绪的缓存段按序交付给上层并滑动窗口左沿
        auto deliver = [&] {
            while (buffer.count(rcv_base) != 0)
            {
                const std::vector<uint8_t>& chunk = buffer[rcv_base];
                received_bytes += chunk.size();  // 累计按序交付字节数
                if (handlers.on_data)
                {
                    handlers.on_data(std::string(reinterpret_cast<const char*>(chunk.data()), chunk.size()));
                }
                buffer.erase(rcv_base);   // 交付后从缓存移除
                ++rcv_base;               // 窗口左沿前移 1
            }
        };

        // 按序处理 FIN：发送 FINACK、输出接收用时与平均吞吐率并复位连接状态
        auto finish_fin = [&](uint32_t seq) {
            Segment ack;
            ack.type = Type::FinAck;
            ack.seq = seq;
            udp.send_segment(ack);        // 回送 FINACK
            wchar_t text[180];
            swprintf_s(text, L"按序收到 FIN seq=%u，发送 FINACK", seq);
            log(text);
            std::wstring done_status = L"连接已关闭，继续等待";
            if (has_data)
            {
                // 计算从收到首段 DATA 到按序关闭的总耗时
                const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - transfer_start).count();
                {
                    std::lock_guard<std::mutex> lock(mu);
                    stats.data_bytes = received_bytes;
                    stats.elapsed_ms = static_cast<uint64_t>(ms);
                }
                const double sec = ms > 0 ? static_cast<double>(ms) / 1000.0 : 0.001;
                const double kbps = (static_cast<double>(received_bytes) / 1024.0) / sec;
                const double mbps = (static_cast<double>(received_bytes) * 8.0) / sec / 1000000.0;
                swprintf_s(text, L"接收完成：%llu 字节，用时 %.3f s，平均吞吐率 %.2f KB/s (%.2f Mbps)",
                           static_cast<unsigned long long>(received_bytes), static_cast<double>(ms) / 1000.0, kbps, mbps);
                log(text);
                done_status = std::wstring(L"连接已关闭，继续等待（") + text + L"）";
            }
            if (handlers.on_closed)
            {
                handlers.on_closed();     // 通知上层字节流结束
            }
            acked_fin = seq;              // 记住已确认的 FIN 序号，防 FINACK 丢失
            connected = false;            // 退出当前已连接状态，准备接受下一轮 SYN
            buffer.clear();
            fin_seq.reset();
            has_data = false;
            received_bytes = 0;
            status(done_status);
        };

        while (running)
        {
            Segment segment;
            std::wstring recv_error;
            if (!udp.recv_segment(segment, 100, recv_error))  // 每次最多阻塞 100 ms 等待段到达
            {
                if (!recv_error.empty() && recv_error.find(L"校验和") != std::wstring::npos)
                {
                    ++stats.checksum_dropped;  // 校验和错误的段在进入状态机前直接丢弃并计数
                    log(L"丢弃校验和错误的段");
                }
                continue;
            }
            if (segment.type == Type::Rst)
            {
                // 对端发送 RST 复位连接，清空缓存并恢复等待状态
                log(L"收到 RST，放弃当前连接");
                connected = false;
                buffer.clear();
                fin_seq.reset();
                status(L"对端复位，继续等待");
                continue;
            }
            if (segment.type == Type::Fin && acked_fin.has_value() && segment.seq == *acked_fin)
            {
                // 连接已关闭后再次收到同序号 FIN（说明上次 FINACK 丢失），重发 FINACK
                Segment ack;
                ack.type = Type::FinAck;
                ack.seq = segment.seq;
                udp.send_segment(ack);
                log(L"重复 FIN，再次发送 FINACK");
                continue;
            }
            if (segment.type == Type::Syn)
            {
                // 收到 SYN：初始化接收窗口左沿为 SYN 序号加 1，清空残留状态并回复 SYNACK
                rcv_base = segment.seq + 1;
                buffer.clear();
                fin_seq.reset();
                acked_fin.reset();
                has_data = false;
                received_bytes = 0;
                connected = true;
                Segment reply;
                reply.type = Type::SynAck;
                reply.seq = segment.seq;
                udp.send_segment(reply);
                wchar_t text[96];
                swprintf_s(text, L"收到 SYN seq=%u，发送 SYNACK，接收窗口 [%u, %u)", segment.seq, rcv_base, rcv_base + win);
                log(text);
                status(L"已连接，接收窗口大小 " + std::to_wstring(win));
                continue;
            }
            if (!connected)
            {
                continue;                 // 未建立连接时忽略除 SYN/RST/重复FIN 外的段
            }
            if (segment.type == Type::Ack)
            {
                log(L"收到握手 ACK");     // 收到三次握手最后的 ACK
                continue;
            }
            if (segment.type == Type::Data)
            {
                if (!has_data)
                {
                    // 记录本连接首个 DATA 段到达时刻作为接收计时起点
                    has_data = true;
                    transfer_start = std::chrono::steady_clock::now();
                }
                // 仅缓存落入当前接收窗口 [rcv_base, rcv_base + win) 且未重复的数据段
                const bool inside = segment.seq >= rcv_base && segment.seq < rcv_base + win;
                if (inside && buffer.count(segment.seq) == 0)
                {
                    buffer.emplace(segment.seq, segment.payload);
                }
                wchar_t text[140];
                swprintf_s(text, inside ? L"收到 DATA seq=%u len=%u" : L"收到窗口外 DATA seq=%u，丢弃负载", segment.seq,
                           static_cast<unsigned>(segment.payload.size()));
                log(text);
                deliver();                // 尝试按序交付连续就绪的数据段
                if (fin_seq.has_value() && *fin_seq == rcv_base)
                {
                    // 若之前暂存的 FIN 序号已被左沿追上，立即完成关闭
                    finish_fin(*fin_seq);
                    continue;
                }
                send_sack();              // 无论段是否落入窗口内，均回复最新 SACK 反馈当前窗口状态
                continue;
            }
            if (segment.type == Type::Fin)
            {
                if (segment.seq < rcv_base)
                {
                    // 序号小于左沿说明重复 FIN，补发 FINACK
                    Segment ack;
                    ack.type = Type::FinAck;
                    ack.seq = segment.seq;
                    udp.send_segment(ack);
                    log(L"重复 FIN，再次发送 FINACK");
                }
                else if (segment.seq < rcv_base + win)
                {
                    // FIN 落在当前接收窗口内：若已无空缺则立即关闭，否则暂存等待空缺补齐
                    fin_seq = segment.seq;
                    wchar_t text[96];
                    swprintf_s(text, L"收到 FIN seq=%u，接收窗口左沿=%u", segment.seq, rcv_base);
                    log(text);
                    if (*fin_seq == rcv_base)
                    {
                        finish_fin(*fin_seq);
                    }
                }
            }
        }
    }
};

// 构造接收端对象并保存回调句柄
ReliableReceiver::ReliableReceiver(ReceiverHandlers handlers) : impl_(new Impl)
{
    impl_->handlers = std::move(handlers);
}

// 析构时停止后台监听线程并释放实现对象
ReliableReceiver::~ReliableReceiver()
{
    stop();
    delete impl_;
}

// 设置接收端回传控制段的模拟丢包率
void ReliableReceiver::set_drop_percent(int percent)
{
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->drop_percent = percent;
}

// 设置接收窗口大小（钳位在 [1, kMaxWindow]）
void ReliableReceiver::set_window_size(uint32_t window)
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

// 获取当前配置的接收窗口大小
uint32_t ReliableReceiver::window_size() const
{
    std::lock_guard<std::mutex> lock(impl_->mu);
    return impl_->window_size;
}

// 启动后台线程并在指定端口开始监听
bool ReliableReceiver::listen(uint16_t port, std::wstring& error)
{
    stop();                               // 若之前已在监听，先停止旧线程
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        impl_->running = true;
        impl_->stats = {};                // 重置统计信息
    }
    try
    {
        impl_->worker = std::thread([this, port] { impl_->loop(port); });
    }
    catch (...)
    {
        error = L"无法启动接收线程";
        return false;
    }
    error.clear();
    return true;
}

// 通知监听线程退出并等待其回收
void ReliableReceiver::stop()
{
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        impl_->running = false;
    }
    if (impl_->worker.joinable())
    {
        impl_->worker.join();
    }
}

// 线程安全地读取当前统计信息快照
Stats ReliableReceiver::stats() const
{
    std::lock_guard<std::mutex> lock(impl_->mu);
    return impl_->stats;
}

}
