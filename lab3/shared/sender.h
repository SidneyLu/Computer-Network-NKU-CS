#pragma once

#include "protocol.h"

#include <functional>
#include <string>

namespace rdt {

struct SenderHandlers {
    std::function<void(const std::wstring&)> log;
    std::function<void(const std::wstring&)> status;
};

// 发送端。数据只向外发，控制段双向。connect、send、close 可在界面线程调用。
class ReliableSender {
public:
    explicit ReliableSender(SenderHandlers handlers = {});
    ~ReliableSender();

    ReliableSender(const ReliableSender&) = delete;
    ReliableSender& operator=(const ReliableSender&) = delete;

    void set_drop_percent(int percent);
    void set_payload_limit(std::size_t limit);
    void set_window_size(uint32_t window);
    uint32_t window_size() const;
    bool connect(const std::string& host, uint16_t port, std::wstring& error);
    bool send(const std::string& bytes, std::wstring& error);
    bool wait_idle(std::wstring& error);
    bool close(std::wstring& error);
    Stats stats() const;

private:
    struct Impl;
    Impl* impl_;
};

}
