#pragma once

#include "protocol.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include <functional>
#include <string>

namespace rdt {

void startup_wsa();

// 只使用 socket、bind、sendto、recvfrom、select、closesocket。
class UdpSocket {
public:
    UdpSocket();
    ~UdpSocket();

    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;

    bool bind_port(uint16_t port, std::wstring& error);
    bool set_peer(const std::string& host, uint16_t port, std::wstring& error);
    void set_drop_percent(int percent);
    void set_drop_log(std::function<void(const std::wstring&)> log);
    void set_accept_all(bool accept);

    bool send_segment(const Segment& segment);
    // 超时返回 false，且 error 为空。套接字错误时 error 非空。
    bool recv_segment(Segment& segment, int timeout_ms, std::wstring& error);

private:
    SOCKET socket_ = INVALID_SOCKET;
    sockaddr_in peer_{};
    bool peer_ready_ = false;
    bool accept_all_ = false;
    bool dropped_hole_ = false;
    int drop_percent_ = 0;
    uint32_t rng_ = 0x6d2b79f5u;
    std::function<void(const std::wstring&)> drop_log_;

    bool should_drop();
};

}
