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

struct Packet {
    Type type = Type::Data;
    std::vector<uint8_t> payload;
    bool acked = false;
    bool fast = false;
    int retries = 0;
    Clock::time_point sent{};
};

enum class Phase { Idle, Connecting, Open, Done, Failed };

uint32_t read_mask(const Segment& segment)
{
    if (segment.payload.size() < 4)
    {
        return 0;
    }
    return (static_cast<uint32_t>(segment.payload[0]) << 24) | (static_cast<uint32_t>(segment.payload[1]) << 16) |
           (static_cast<uint32_t>(segment.payload[2]) << 8) | segment.payload[3];
}

}  // namespace

struct ReliableSender::Impl {
    SenderHandlers handlers;
    int drop_percent = 0;
    std::size_t payload_limit = kDefaultPayload;
    uint32_t window_size = kWindow;
    std::mutex mu;
    std::condition_variable cv;
    std::thread worker;
    bool running = true;
    bool start_session = false;
    bool close_requested = false;
    std::string host;
    uint16_t port = 0;
    Phase phase = Phase::Idle;
    std::wstring error;
    std::vector<uint8_t> pending;
    bool transfer_active = false;
    Clock::time_point transfer_start{};
    uint64_t transfer_bytes = 0;
    Stats stats{};

    void log(const std::wstring& line)
    {
        if (handlers.log)
        {
            handlers.log(line);
        }
    }

    void status(const std::wstring& line)
    {
        if (handlers.status)
        {
            handlers.status(line);
        }
    }

    void finish(Phase next, const std::wstring& message)
    {
        std::wstring done_status = L"连接已关闭";
        {
            std::lock_guard<std::mutex> lock(mu);
            phase = next;
            error = message;
            close_requested = false;
            pending.clear();
            transfer_active = false;
            if (next == Phase::Done && stats.data_bytes > 0)
            {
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
        cv.notify_all();
    }

    void session()
    {
        std::string host_copy;
        uint16_t port_copy = 0;
        int drop = 0;
        uint32_t win = kWindow;
        {
            std::lock_guard<std::mutex> lock(mu);
            host_copy = host;
            port_copy = port;
            drop = drop_percent;
            win = window_size;
            transfer_active = false;
            transfer_bytes = 0;
            stats = {};
        }

        UdpSocket udp;
        udp.set_drop_percent(drop);
        udp.set_drop_log([this](const std::wstring& line) { log(line); });
        std::wstring error_text;
        if (!udp.bind_port(0, error_text) || !udp.set_peer(host_copy, port_copy, error_text))
        {
            finish(Phase::Failed, error_text);
            return;
        }

        std::map<uint32_t, Packet> flight;
        uint32_t send_base = kInitialSeq;
        uint32_t next_seq = kInitialSeq;
        bool fin_sent = false;
        uint32_t fin_seq = 0;

        auto slide = [&] {
            while (flight.count(send_base) != 0 && flight[send_base].acked)
            {
                flight.erase(send_base);
                ++send_base;
            }
        };

        auto transmit = [&](Type type, uint32_t seq, std::vector<uint8_t> payload, bool retransmission) {
            Segment segment;
            segment.type = type;
            segment.seq = seq;
            segment.payload = payload;
            udp.send_segment(segment);
            Packet& packet = flight[seq];
            packet.type = type;
            packet.payload = std::move(payload);
            packet.sent = Clock::now();
            if (retransmission)
            {
                ++packet.retries;
                ++stats.retransmitted;
            }
            else
            {
                packet.retries = 0;
                packet.fast = false;
                packet.acked = false;
                if (type == Type::Data)
                {
                    ++stats.data_sent;
                }
            }
            wchar_t text[160];
            swprintf_s(text, retransmission ? L"重传 %s seq=%u  发送窗口 [%u, %u)" : L"发送 %s seq=%u  发送窗口 [%u, %u)",
                       type_name(type), seq, send_base, send_base + win);
            log(text);
        };

        auto fail_retries = [&](uint32_t seq) {
            Segment reset;
            reset.type = Type::Rst;
            reset.seq = seq;
            udp.send_segment(reset);
            wchar_t text[96];
            swprintf_s(text, L"seq=%u 重传次数用尽，发送 RST", seq);
            finish(Phase::Failed, text);
        };

        transmit(Type::Syn, kInitialSeq, {}, false);
        next_seq = kInitialSeq + 1;
        status(L"正在建立连接");

        while (running)
        {
            Segment incoming;
            std::wstring recv_error;
            if (udp.recv_segment(incoming, 50, recv_error))
            {
                if (incoming.type == Type::Rst)
                {
                    finish(Phase::Failed, L"对端复位连接");
                    return;
                }
                if (incoming.type == Type::SynAck && incoming.seq == kInitialSeq)
                {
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
                        phase = Phase::Open;
                    }
                    status(L"已连接，发送窗口大小 " + std::to_wstring(win));
                    cv.notify_all();
                }
                else if (incoming.type == Type::Sack)
                {
                    ++stats.sack_received;
                    const uint32_t sack_base = incoming.seq;
                    const uint32_t mask = read_mask(incoming);
                    for (auto& item : flight)
                    {
                        if (item.first < sack_base)
                        {
                            item.second.acked = true;
                        }
                    }
                    for (uint32_t bit = 0; bit < kMaxWindow; ++bit)
                    {
                        if ((mask & (1u << bit)) == 0)
                        {
                            continue;
                        }
                        const auto found = flight.find(sack_base + bit);
                        if (found != flight.end())
                        {
                            found->second.acked = true;
                        }
                    }
                    slide();
                    uint32_t highest = sack_base;
                    for (const auto& item : flight)
                    {
                        if (item.second.acked && item.first >= highest)
                        {
                            highest = item.first + 1;
                        }
                    }
                    wchar_t text[160];
                    swprintf_s(text, L"收到 SACK 左沿=%u 掩码=0x%X  发送窗口 [%u, %u)", sack_base, mask, send_base, send_base + win);
                    log(text);
                    for (auto& item : flight)
                    {
                        if (item.second.acked || item.second.fast || item.first >= highest)
                        {
                            continue;
                        }
                        item.second.fast = true;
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
                    ++stats.checksum_dropped;
                    log(L"丢弃校验和错误的段");
                }
                else
                {
                    finish(Phase::Failed, recv_error);
                    return;
                }
            }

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
                    fail_retries(seq);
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
                    transfer_active = false;
                    wchar_t summary[180];
                    swprintf_s(summary, L"传输完成：%llu 字节，用时 %.3f s，平均吞吐率 %.2f KB/s (%.2f Mbps)",
                               static_cast<unsigned long long>(stats.data_bytes),
                               static_cast<double>(stats.elapsed_ms) / 1000.0, kbps, mbps);
                    log(summary);
                    status(summary);
                    cv.notify_all();
                }
            }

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
            impl_->session();
        }
    });
}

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

void ReliableSender::set_drop_percent(int percent)
{
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->drop_percent = percent;
}

void ReliableSender::set_payload_limit(std::size_t limit)
{
    if (limit == 0 || limit > kMaxPayload)
    {
        limit = kDefaultPayload;
    }
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->payload_limit = limit;
}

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

uint32_t ReliableSender::window_size() const
{
    std::lock_guard<std::mutex> lock(impl_->mu);
    return impl_->window_size;
}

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
        impl_->start_session = true;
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

bool ReliableSender::close(std::wstring& error)
{
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        if (impl_->phase != Phase::Open)
        {
            error = impl_->phase == Phase::Done ? L"" : L"当前没有可关闭的连接";
            return impl_->phase == Phase::Done;
        }
        impl_->close_requested = true;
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

Stats ReliableSender::stats() const
{
    std::lock_guard<std::mutex> lock(impl_->mu);
    return impl_->stats;
}

}
