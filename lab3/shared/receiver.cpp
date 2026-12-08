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

std::vector<uint8_t> mask_bytes(uint32_t mask)
{
    return {static_cast<uint8_t>(mask >> 24), static_cast<uint8_t>(mask >> 16), static_cast<uint8_t>(mask >> 8), static_cast<uint8_t>(mask)};
}

}  // namespace

struct ReliableReceiver::Impl {
    ReceiverHandlers handlers;
    int drop_percent = 0;
    uint32_t window_size = kWindow;
    std::mutex mu;
    std::thread worker;
    bool running = false;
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

    void loop(uint16_t port)
    {
        uint32_t win = kWindow;
        int drop = 0;
        {
            std::lock_guard<std::mutex> lock(mu);
            win = window_size;
            drop = drop_percent;
        }
        UdpSocket udp;
        udp.set_accept_all(true);
        udp.set_drop_percent(drop);
        udp.set_drop_log([this](const std::wstring& line) { log(line); });
        std::wstring error;
        if (!udp.bind_port(port, error))
        {
            log(error);
            status(error);
            return;
        }
        status(L"正在等待连接");

        uint32_t rcv_base = 0;
        bool connected = false;
        std::map<uint32_t, std::vector<uint8_t>> buffer;
        std::optional<uint32_t> fin_seq;
        std::optional<uint32_t> acked_fin;
        bool has_data = false;
        std::chrono::steady_clock::time_point transfer_start{};
        uint64_t received_bytes = 0;

        auto send_sack = [&] {
            uint32_t mask = 0;
            for (uint32_t bit = 0; bit < win; ++bit)
            {
                if (buffer.count(rcv_base + bit) != 0)
                {
                    mask |= 1u << bit;
                }
            }
            Segment sack;
            sack.type = Type::Sack;
            sack.seq = rcv_base;
            sack.payload = mask_bytes(mask);
            udp.send_segment(sack);
            ++stats.sack_sent;
            wchar_t text[160];
            swprintf_s(text, L"发送 SACK 左沿=%u 掩码=0x%X  接收窗口 [%u, %u)", rcv_base, mask, rcv_base, rcv_base + win);
            log(text);
        };

        auto deliver = [&] {
            while (buffer.count(rcv_base) != 0)
            {
                const std::vector<uint8_t>& chunk = buffer[rcv_base];
                received_bytes += chunk.size();
                if (handlers.on_data)
                {
                    handlers.on_data(std::string(reinterpret_cast<const char*>(chunk.data()), chunk.size()));
                }
                buffer.erase(rcv_base);
                ++rcv_base;
            }
        };

        auto finish_fin = [&](uint32_t seq) {
            Segment ack;
            ack.type = Type::FinAck;
            ack.seq = seq;
            udp.send_segment(ack);
            wchar_t text[180];
            swprintf_s(text, L"按序收到 FIN seq=%u，发送 FINACK", seq);
            log(text);
            std::wstring done_status = L"连接已关闭，继续等待";
            if (has_data)
            {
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
                handlers.on_closed();
            }
            acked_fin = seq;
            connected = false;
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
            if (!udp.recv_segment(segment, 100, recv_error))
            {
                if (!recv_error.empty() && recv_error.find(L"校验和") != std::wstring::npos)
                {
                    ++stats.checksum_dropped;
                    log(L"丢弃校验和错误的段");
                }
                continue;
            }
            if (segment.type == Type::Rst)
            {
                log(L"收到 RST，放弃当前连接");
                connected = false;
                buffer.clear();
                fin_seq.reset();
                status(L"对端复位，继续等待");
                continue;
            }
            if (segment.type == Type::Fin && acked_fin.has_value() && segment.seq == *acked_fin)
            {
                Segment ack;
                ack.type = Type::FinAck;
                ack.seq = segment.seq;
                udp.send_segment(ack);
                log(L"重复 FIN，再次发送 FINACK");
                continue;
            }
            if (segment.type == Type::Syn)
            {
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
                continue;
            }
            if (segment.type == Type::Ack)
            {
                log(L"收到握手 ACK");
                continue;
            }
            if (segment.type == Type::Data)
            {
                if (!has_data)
                {
                    has_data = true;
                    transfer_start = std::chrono::steady_clock::now();
                }
                const bool inside = segment.seq >= rcv_base && segment.seq < rcv_base + win;
                if (inside && buffer.count(segment.seq) == 0)
                {
                    buffer.emplace(segment.seq, segment.payload);
                }
                wchar_t text[140];
                swprintf_s(text, inside ? L"收到 DATA seq=%u len=%u" : L"收到窗口外 DATA seq=%u，丢弃负载", segment.seq,
                           static_cast<unsigned>(segment.payload.size()));
                log(text);
                deliver();
                if (fin_seq.has_value() && *fin_seq == rcv_base)
                {
                    finish_fin(*fin_seq);
                    continue;
                }
                send_sack();
                continue;
            }
            if (segment.type == Type::Fin)
            {
                if (segment.seq < rcv_base)
                {
                    Segment ack;
                    ack.type = Type::FinAck;
                    ack.seq = segment.seq;
                    udp.send_segment(ack);
                    log(L"重复 FIN，再次发送 FINACK");
                }
                else if (segment.seq < rcv_base + win)
                {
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

ReliableReceiver::ReliableReceiver(ReceiverHandlers handlers) : impl_(new Impl)
{
    impl_->handlers = std::move(handlers);
}

ReliableReceiver::~ReliableReceiver()
{
    stop();
    delete impl_;
}

void ReliableReceiver::set_drop_percent(int percent)
{
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->drop_percent = percent;
}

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

uint32_t ReliableReceiver::window_size() const
{
    std::lock_guard<std::mutex> lock(impl_->mu);
    return impl_->window_size;
}

bool ReliableReceiver::listen(uint16_t port, std::wstring& error)
{
    stop();
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        impl_->running = true;
        impl_->stats = {};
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

Stats ReliableReceiver::stats() const
{
    std::lock_guard<std::mutex> lock(impl_->mu);
    return impl_->stats;
}

}
