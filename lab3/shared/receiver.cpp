#include "receiver.h"

#include "udp_socket.h"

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
        UdpSocket udp;
        udp.set_accept_all(true);
        udp.set_drop_percent(drop_percent);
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

        auto send_sack = [&] {
            uint32_t mask = 0;
            for (uint32_t bit = 0; bit < kWindow; ++bit)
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
            swprintf_s(text, L"发送 SACK 左沿=%u 掩码=0x%X  接收窗口 [%u, %u)", rcv_base, mask, rcv_base, rcv_base + kWindow);
            log(text);
        };

        auto deliver = [&] {
            while (buffer.count(rcv_base) != 0)
            {
                const std::vector<uint8_t>& chunk = buffer[rcv_base];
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
            wchar_t text[80];
            swprintf_s(text, L"按序收到 FIN seq=%u，发送 FINACK", seq);
            log(text);
            if (handlers.on_closed)
            {
                handlers.on_closed();
            }
            acked_fin = seq;
            connected = false;
            buffer.clear();
            fin_seq.reset();
            status(L"连接已关闭，继续等待");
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
                connected = true;
                Segment reply;
                reply.type = Type::SynAck;
                reply.seq = segment.seq;
                udp.send_segment(reply);
                wchar_t text[96];
                swprintf_s(text, L"收到 SYN seq=%u，发送 SYNACK，接收窗口 [%u, %u)", segment.seq, rcv_base, rcv_base + kWindow);
                log(text);
                status(L"已连接，窗口大小 4");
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
                const bool inside = segment.seq >= rcv_base && segment.seq < rcv_base + kWindow;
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
                else if (segment.seq < rcv_base + kWindow)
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
