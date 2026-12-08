#pragma once

#include "protocol.h"

#include <functional>
#include <string>

namespace rdt {

struct ReceiverHandlers {
    std::function<void(const std::wstring&)> log;
    std::function<void(const std::wstring&)> status;
    std::function<void(const std::string&)> on_data;
    std::function<void()> on_closed;
};

// 接收端。按序交付字节，用选择确认告诉发送端窗口里哪些序号已经缓存。
class ReliableReceiver {
public:
    explicit ReliableReceiver(ReceiverHandlers handlers = {});
    ~ReliableReceiver();

    ReliableReceiver(const ReliableReceiver&) = delete;
    ReliableReceiver& operator=(const ReliableReceiver&) = delete;

    void set_drop_percent(int percent);
    void set_window_size(uint32_t window);
    uint32_t window_size() const;
    bool listen(uint16_t port, std::wstring& error);
    void stop();
    Stats stats() const;

private:
    struct Impl;
    Impl* impl_;
};

}
