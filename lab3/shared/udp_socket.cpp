#include "udp_socket.h"

#include <cstdio>

namespace rdt {
namespace {

// 格式化最近一次 Winsock 错误码为可读提示文本
std::wstring last_wsa_error(const wchar_t* what)
{
    wchar_t text[160];
    swprintf_s(text, L"%s 失败，错误 %d", what, WSAGetLastError());  // 拼接操作名与 WSAGetLastError()
    return text;
}

}  // namespace

// 全局一次性初始化 Winsock 2.2 运行库
void startup_wsa()
{
    static bool ready = false;            // 静态标志确保进程内仅初始化一次
    if (ready)
    {
        return;
    }
    WSADATA data{};
    WSAStartup(MAKEWORD(2, 2), &data);    // 启动 Winsock 2.2
    ready = true;
}

// 构造 UDP 数据报套接字
UdpSocket::UdpSocket()
{
    startup_wsa();                        // 确保 Winsock 已就绪
    socket_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);  // 创建 IPv4 UDP 套接字
}

// 析构时关闭底层套接字句柄
UdpSocket::~UdpSocket()
{
    if (socket_ != INVALID_SOCKET)
    {
        closesocket(socket_);             // 释放系统套接字资源
    }
}

// 绑定本地监听端口（port 为 0 时由系统分配临时端口）
bool UdpSocket::bind_port(uint16_t port, std::wstring& error)
{
    sockaddr_in local{};                  // 本地 IPv4 地址结构
    local.sin_family = AF_INET;           // IPv4 地址族
    local.sin_addr.s_addr = htonl(INADDR_ANY);  // 监听本机所有网卡地址
    local.sin_port = htons(port);         // 端口转为网络字节序
    if (bind(socket_, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == SOCKET_ERROR)
    {
        error = last_wsa_error(L"bind");  // 绑定失败（如端口已被占用 10048）
        return false;
    }
    error.clear();
    return true;
}

// 设置固定对端 IPv4 地址与端口
bool UdpSocket::set_peer(const std::string& host, uint16_t port, std::wstring& error)
{
    peer_ = {};                           // 清空对端地址结构
    peer_.sin_family = AF_INET;           // IPv4 地址族
    peer_.sin_port = htons(port);         // 对端端口转为网络字节序
    if (inet_pton(AF_INET, host.c_str(), &peer_.sin_addr) != 1)
    {
        error = L"地址需要是 IPv4，例如 127.0.0.1";  // 点分十进制 IP 解析失败
        return false;
    }
    peer_ready_ = true;                   // 标记对端地址已就绪
    error.clear();
    return true;
}

// 设置模拟发送丢包率（限制在 0%~80%）
void UdpSocket::set_drop_percent(int percent)
{
    if (percent < 0)
    {
        percent = 0;                      // 下限钳位为 0%
    }
    if (percent > 80)
    {
        percent = 80;                     // 上限钳位为 80%，避免完全无法通信
    }
    drop_percent_ = percent;
}

// 注册模拟丢包时的日志回调
void UdpSocket::set_drop_log(std::function<void(const std::wstring&)> log)
{
    drop_log_ = std::move(log);
}

// 设置是否接受来自任意地址的数据报（接收端开启以支持动态客户端）
void UdpSocket::set_accept_all(bool accept)
{
    accept_all_ = accept;
}

// 使用线性同余伪随机数判定当前报文是否按比例丢弃
bool UdpSocket::should_drop()
{
    if (drop_percent_ <= 0)
    {
        return false;                     // 丢包率为 0 时直接放行
    }
    rng_ = rng_ * 1664525u + 1013904223u; // LCG 状态步进
    return static_cast<int>(rng_ % 100u) < drop_percent_;  // 取模 100 判断是否命中丢包区间
}

// 编码并发送一个可靠传输段（含测试用模拟丢包逻辑）
bool UdpSocket::send_segment(const Segment& segment)
{
    if (!peer_ready_ || socket_ == INVALID_SOCKET)
    {
        return false;                     // 套接字无效或对端未设置
    }
    // 打开丢包率时，第一次发送序号 4 的数据段必定丢掉，用来观察选择重传。
    if (drop_percent_ > 0 && !dropped_hole_ && segment.type == Type::Data && segment.seq == kInitialSeq + 3)
    {
        dropped_hole_ = true;             // 标记已制造过一次窗口空洞
        if (drop_log_)
        {
            drop_log_(L"模拟丢弃 DATA seq=4，制造一个窗口空洞");
        }
        return true;                      // 对调用方返回成功，由对端 SACK 或超时发现丢包
    }
    if (should_drop())
    {
        if (drop_log_)
        {
            wchar_t text[96];
            swprintf_s(text, L"模拟丢弃 %s seq=%u", type_name(segment.type), segment.seq);
            drop_log_(text);
        }
        return true;                      // 模拟网络丢包，不实际调用 sendto
    }
    const std::vector<uint8_t> bytes = encode(segment);  // 将段编码并附加校验和
    const int sent = sendto(socket_, reinterpret_cast<const char*>(bytes.data()), static_cast<int>(bytes.size()), 0,
                             reinterpret_cast<sockaddr*>(&peer_), sizeof(peer_));  // 通过 UDP 发送
    return sent == static_cast<int>(bytes.size());       // 校验是否完整发出
}

// 带超时的接收并解码一个可靠传输段
bool UdpSocket::recv_segment(Segment& segment, int timeout_ms, std::wstring& error)
{
    fd_set set;                           // select 可读集合
    FD_ZERO(&set);                        // 清空集合
    FD_SET(socket_, &set);                // 加入当前 UDP 套接字
    timeval wait{};                       // select 超时结构体
    wait.tv_sec = timeout_ms / 1000;      // 秒部分
    wait.tv_usec = (timeout_ms % 1000) * 1000;  // 微秒部分
    const int ready = select(0, &set, nullptr, nullptr, &wait);  // 等待套接字可读或超时
    if (ready == 0)
    {
        error.clear();                    // 超时无数据不算错误
        return false;
    }
    if (ready == SOCKET_ERROR)
    {
        error = last_wsa_error(L"select");  // select 调用异常
        return false;
    }
    uint8_t buffer[kHeaderSize + kMaxPayload];  // 接收缓冲区（最大头部+负载）
    sockaddr_in from{};                   // 保存报文来源地址
    int from_len = sizeof(from);
    const int got = recvfrom(socket_, reinterpret_cast<char*>(buffer), sizeof(buffer), 0, reinterpret_cast<sockaddr*>(&from), &from_len);  // 读取 UDP 数据报
    if (got == SOCKET_ERROR)
    {
        error = last_wsa_error(L"recvfrom");  // 接收出错（如端口不可达 10054）
        return false;
    }
    if (!peer_ready_ || accept_all_)
    {
        peer_ = from;                     // 接收端记录/更新当前对端地址以便回传控制段
        peer_ready_ = true;
    }
    else if (from.sin_addr.s_addr != peer_.sin_addr.s_addr || from.sin_port != peer_.sin_port)
    {
        error.clear();                    // 非当前对端发来的无关数据报直接忽略
        return false;
    }
    if (!decode(buffer, static_cast<std::size_t>(got), segment))
    {
        error = L"校验和或段格式错误";    // 解码或校验和失败，通知上层计入丢弃统计
        return false;
    }
    error.clear();
    return true;
}

}
