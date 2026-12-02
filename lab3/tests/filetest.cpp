#include "receiver.h"
#include "sender.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>

namespace {

std::string read_file(const std::wstring& path)
{
    std::ifstream in(std::filesystem::path(path), std::ios::binary);
    if (!in)
    {
        return {};
    }
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

bool write_file(const std::wstring& path, const std::string& bytes)
{
    std::ofstream out(std::filesystem::path(path), std::ios::binary);
    if (!out)
    {
        return false;
    }
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(out);
}

}  // namespace

int wmain(int argc, wchar_t** argv)
{
    std::wcout.imbue(std::locale(""));
    std::wcout << std::unitbuf;
    if (argc < 5)
    {
        std::wcout << L"用法: rdt_filetest <路由器地址> <路由器端口> <接收端口> <文件> [输出文件]\n";
        return 2;
    }
    const std::string router = rdt::wide_to_utf8(argv[1]);
    const auto router_port = static_cast<uint16_t>(std::wcstoul(argv[2], nullptr, 10));
    const auto server_port = static_cast<uint16_t>(std::wcstoul(argv[3], nullptr, 10));
    const std::wstring input_path = argv[4];
    const std::wstring output_path = argc >= 6 ? argv[5] : input_path + L".recv";

    const std::string message = read_file(input_path);
    if (message.empty())
    {
        std::wcout << L"读文件失败: " << input_path << L"\n";
        return 1;
    }
    std::wcout << L"文件 " << input_path << L"  " << message.size() << L" 字节\n";

    std::string received;
    received.reserve(message.size());
    bool closed = false;
    std::uint64_t shown = 0;
    rdt::ReliableReceiver receiver({[](const std::wstring&) {}, [](const std::wstring& line) { std::wcout << L"[接收] " << line << L"\n"; },
                                    [&](const std::string& chunk) {
                                        received.append(chunk);
                                        if (received.size() - shown >= 256 * 1024)
                                        {
                                            shown = received.size();
                                            std::wcout << L"已按序交付 " << shown << L" 字节\n";
                                        }
                                    },
                                    [&] { closed = true; }});
    receiver.set_drop_percent(0);
    std::wstring error;
    if (!receiver.listen(server_port, error))
    {
        std::wcout << error << L"\n";
        return 1;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    rdt::ReliableSender sender({[](const std::wstring&) {}, [](const std::wstring& line) { std::wcout << L"[发送] " << line << L"\n"; }});
    sender.set_drop_percent(0);
    sender.set_payload_limit(8192);
    const auto started = std::chrono::steady_clock::now();
    if (!sender.connect(router, router_port, error))
    {
        std::wcout << L"连接失败: " << error << L"\n";
        receiver.stop();
        return 1;
    }
    if (!sender.send(message, error) || !sender.close(error))
    {
        std::wcout << L"传输失败: " << error << L"\n";
        receiver.stop();
        return 1;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!closed && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    const rdt::Stats sent = sender.stats();
    const rdt::Stats got = receiver.stats();
    const bool same = closed && received == message;
    std::wcout << L"用时 " << elapsed << L" ms\n";
    std::wcout << L"发送数据段: " << sent.data_sent << L"  重传: " << sent.retransmitted << L"  收到选择确认: " << sent.sack_received << L"\n";
    std::wcout << L"发出选择确认: " << got.sack_sent << L"  校验和丢弃: " << (sent.checksum_dropped + got.checksum_dropped) << L"\n";
    std::wcout << L"接收 " << received.size() << L" / " << message.size() << L"  关闭=" << closed << L"\n";
    if (same)
    {
        write_file(output_path, received);
        std::wcout << L"PASS 已写入 " << output_path << L"\n";
    }
    else
    {
        std::wcout << L"FAIL\n";
    }
    receiver.stop();
    return same ? 0 : 1;
}
