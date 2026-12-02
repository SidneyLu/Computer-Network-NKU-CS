#include "receiver.h"
#include "sender.h"

#include <chrono>
#include <iostream>
#include <thread>

namespace {

std::string sample_message()
{
    std::string text = "你好，选择确认。Reliable transfer over UDP. ";
    for (int i = 0; i < 8; ++i)
    {
        text += "0123456789abcdef";
    }
    return text;
}

void print_line(const std::wstring& line)
{
    std::wcout << line << L"\n";
}

}  // namespace

int main()
{
    std::wcout.imbue(std::locale(""));
    std::wcout << std::unitbuf;
    rdt::Segment segment;
    segment.type = rdt::Type::Data;
    segment.seq = 2;
    segment.payload = {1, 2, 3, 4};
    const std::vector<uint8_t> bytes = rdt::encode(segment);
    rdt::Segment decoded;
    if (!rdt::decode(bytes.data(), bytes.size(), decoded) || decoded.seq != 2 || decoded.payload.size() != 4)
    {
        std::wcout << L"校验和往返失败\n";
        return 1;
    }
    std::vector<uint8_t> broken = bytes;
    broken.back() ^= 0xff;
    if (rdt::decode(broken.data(), broken.size(), decoded))
    {
        std::wcout << L"损坏的段不应通过校验和\n";
        return 1;
    }
    std::wcout << L"校验和: 正确段通过，翻转一个字节后拒绝\n";

    const std::string message = sample_message();
    std::string received;
    bool closed = false;
    rdt::ReliableReceiver receiver({print_line, [](const std::wstring& line) { std::wcout << L"[接收状态] " << line << L"\n"; },
                                    [&](const std::string& chunk) { received += chunk; }, [&] { closed = true; }});
    receiver.set_drop_percent(20);
    std::wstring error;
    if (!receiver.listen(19103, error))
    {
        std::wcout << error << L"\n";
        return 1;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    rdt::ReliableSender sender({print_line, [](const std::wstring& line) { std::wcout << L"[发送状态] " << line << L"\n"; }});
    sender.set_drop_percent(20);
    if (!sender.connect("127.0.0.1", 19103, error))
    {
        std::wcout << L"连接失败: " << error << L"\n";
        return 1;
    }
    if (!sender.send(message, error) || !sender.close(error))
    {
        std::wcout << L"传输失败: " << error << L"\n";
        return 1;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!closed && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    const rdt::Stats sent = sender.stats();
    const rdt::Stats got = receiver.stats();
    std::wcout << L"发送数据段: " << sent.data_sent << L"  重传: " << sent.retransmitted << L"  收到选择确认: " << sent.sack_received << L"\n";
    std::wcout << L"发出选择确认: " << got.sack_sent << L"  校验和丢弃: " << (sent.checksum_dropped + got.checksum_dropped) << L"\n";
    if (!closed || received != message || sent.retransmitted == 0)
    {
        std::wcout << L"FAIL 关闭=" << closed << L" 字节 " << received.size() << L"/" << message.size() << L"\n";
        return 1;
    }
    std::wcout << L"接收字节与发送一致，丢包后按缺失序号重传\nPASS\n";
    receiver.stop();
    return 0;
}
