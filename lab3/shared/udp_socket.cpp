#include "udp_socket.h"

#include <cstdio>

namespace rdt {
namespace {

std::wstring last_wsa_error(const wchar_t* what)
{
    wchar_t text[160];
    swprintf_s(text, L"%s 失败，错误 %d", what, WSAGetLastError());
    return text;
}

}  // namespace

void startup_wsa()
{
    static bool ready = false;
    if (ready)
    {
        return;
    }
    WSADATA data{};
    WSAStartup(MAKEWORD(2, 2), &data);
    ready = true;
}

UdpSocket::UdpSocket()
{
    startup_wsa();
    socket_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
}

UdpSocket::~UdpSocket()
{
    if (socket_ != INVALID_SOCKET)
    {
        closesocket(socket_);
    }
}

bool UdpSocket::bind_port(uint16_t port, std::wstring& error)
{
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    local.sin_port = htons(port);
    if (bind(socket_, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == SOCKET_ERROR)
    {
        error = last_wsa_error(L"bind");
        return false;
    }
    error.clear();
    return true;
}

bool UdpSocket::set_peer(const std::string& host, uint16_t port, std::wstring& error)
{
    peer_ = {};
    peer_.sin_family = AF_INET;
    peer_.sin_port = htons(port);
    if (inet_pton(AF_INET, host.c_str(), &peer_.sin_addr) != 1)
    {
        error = L"地址需要是 IPv4，例如 127.0.0.1";
        return false;
    }
    peer_ready_ = true;
    error.clear();
    return true;
}

void UdpSocket::set_drop_percent(int percent)
{
    if (percent < 0)
    {
        percent = 0;
    }
    if (percent > 80)
    {
        percent = 80;
    }
    drop_percent_ = percent;
}

void UdpSocket::set_drop_log(std::function<void(const std::wstring&)> log)
{
    drop_log_ = std::move(log);
}

void UdpSocket::set_accept_all(bool accept)
{
    accept_all_ = accept;
}

bool UdpSocket::should_drop()
{
    if (drop_percent_ <= 0)
    {
        return false;
    }
    rng_ = rng_ * 1664525u + 1013904223u;
    return static_cast<int>(rng_ % 100u) < drop_percent_;
}

bool UdpSocket::send_segment(const Segment& segment)
{
    if (!peer_ready_ || socket_ == INVALID_SOCKET)
    {
        return false;
    }
    // 打开丢包率时，第一次发送序号 4 的数据段必定丢掉，用来观察选择重传。
    if (drop_percent_ > 0 && !dropped_hole_ && segment.type == Type::Data && segment.seq == kInitialSeq + 3)
    {
        dropped_hole_ = true;
        if (drop_log_)
        {
            drop_log_(L"模拟丢弃 DATA seq=4，制造一个窗口空洞");
        }
        return true;
    }
    if (should_drop())
    {
        if (drop_log_)
        {
            wchar_t text[96];
            swprintf_s(text, L"模拟丢弃 %s seq=%u", type_name(segment.type), segment.seq);
            drop_log_(text);
        }
        return true;
    }
    const std::vector<uint8_t> bytes = encode(segment);
    const int sent = sendto(socket_, reinterpret_cast<const char*>(bytes.data()), static_cast<int>(bytes.size()), 0,
                             reinterpret_cast<sockaddr*>(&peer_), sizeof(peer_));
    return sent == static_cast<int>(bytes.size());
}

bool UdpSocket::recv_segment(Segment& segment, int timeout_ms, std::wstring& error)
{
    fd_set set;
    FD_ZERO(&set);
    FD_SET(socket_, &set);
    timeval wait{};
    wait.tv_sec = timeout_ms / 1000;
    wait.tv_usec = (timeout_ms % 1000) * 1000;
    const int ready = select(0, &set, nullptr, nullptr, &wait);
    if (ready == 0)
    {
        error.clear();
        return false;
    }
    if (ready == SOCKET_ERROR)
    {
        error = last_wsa_error(L"select");
        return false;
    }
    uint8_t buffer[kHeaderSize + kMaxPayload];
    sockaddr_in from{};
    int from_len = sizeof(from);
    const int got = recvfrom(socket_, reinterpret_cast<char*>(buffer), sizeof(buffer), 0, reinterpret_cast<sockaddr*>(&from), &from_len);
    if (got == SOCKET_ERROR)
    {
        error = last_wsa_error(L"recvfrom");
        return false;
    }
    if (!peer_ready_ || accept_all_)
    {
        peer_ = from;
        peer_ready_ = true;
    }
    else if (from.sin_addr.s_addr != peer_.sin_addr.s_addr || from.sin_port != peer_.sin_port)
    {
        error.clear();
        return false;
    }
    if (!decode(buffer, static_cast<std::size_t>(got), segment))
    {
        error = L"校验和或段格式错误";
        return false;
    }
    error.clear();
    return true;
}

}
