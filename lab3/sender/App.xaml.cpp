#include "pch.h"
#include "App.h"
#include "MainWindow.h"

#include "protocol.h"
#include "receiver.h"
#include "sender.h"

#include <shellapi.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>

using namespace winrt;
using namespace Microsoft::UI::Xaml;

namespace
{
    void write_out(const std::wstring& text)
    {
        HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
        if (h == nullptr || h == INVALID_HANDLE_VALUE)
        {
            return;
        }
        DWORD mode = 0;
        if (GetConsoleMode(h, &mode))
        {
            DWORD written = 0;
            WriteConsoleW(h, text.c_str(), static_cast<DWORD>(text.size()), &written, nullptr);
        }
        else
        {
            const std::string utf8 = rdt::wide_to_utf8(text);
            DWORD written = 0;
            WriteFile(h, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
        }
    }

    std::string read_file_bytes(const std::wstring& path)
    {
        std::ifstream in(std::filesystem::path(path), std::ios::binary);
        if (!in)
        {
            return {};
        }
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }

    bool write_file_bytes(const std::wstring& path, const std::string& bytes)
    {
        std::ofstream out(std::filesystem::path(path), std::ios::binary);
        if (!out)
        {
            return false;
        }
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        return static_cast<bool>(out);
    }

    int run_filetest(int argc, wchar_t** argv)
    {
        HANDLE out_handle = GetStdHandle(STD_OUTPUT_HANDLE);
        if (out_handle == nullptr || out_handle == INVALID_HANDLE_VALUE)
        {
            AttachConsole(ATTACH_PARENT_PROCESS);
        }
        int offset = (argc >= 2 && std::wstring(argv[1]) == L"--filetest") ? 1 : 0;
        if (argc - offset < 5)
        {
            write_out(L"用法: rdt_sender [--filetest] <路由器地址> <路由器端口> <接收端口> <文件> [输出文件] [发送窗口] [接收窗口]\n");
            return 2;
        }
        const std::string router = rdt::wide_to_utf8(argv[1 + offset]);
        const auto router_port = static_cast<uint16_t>(std::wcstoul(argv[2 + offset], nullptr, 10));
        const auto server_port = static_cast<uint16_t>(std::wcstoul(argv[3 + offset], nullptr, 10));
        const std::wstring input_path = argv[4 + offset];
        const std::wstring output_path =
            (argc - offset >= 6 && std::wstring(argv[5 + offset]) != L"-") ? argv[5 + offset] : input_path + L".recv";
        uint32_t send_win = argc - offset >= 7 ? static_cast<uint32_t>(std::wcstoul(argv[6 + offset], nullptr, 10)) : rdt::kWindow;
        if (send_win == 0) send_win = 1;
        if (send_win > rdt::kMaxWindow) send_win = rdt::kMaxWindow;
        uint32_t recv_win = argc - offset >= 8 ? static_cast<uint32_t>(std::wcstoul(argv[7 + offset], nullptr, 10)) : send_win;
        if (recv_win == 0) recv_win = 1;
        if (recv_win > rdt::kMaxWindow) recv_win = rdt::kMaxWindow;

        const std::string message = read_file_bytes(input_path);
        if (message.empty())
        {
            write_out(L"读文件失败: " + input_path + L"\n");
            return 1;
        }
        write_out(L"文件 " + input_path + L"  " + std::to_wstring(message.size()) + L" 字节  发送窗口=" + std::to_wstring(send_win) +
                  L"  接收窗口=" + std::to_wstring(recv_win) + L"\n");

        std::string received;
        received.reserve(message.size());
        bool closed = false;
        std::uint64_t shown = 0;
        rdt::ReliableReceiver receiver(
            {[](const std::wstring&) {},
             [](const std::wstring& line) { write_out(L"[接收] " + line + L"\n"); },
             [&](const std::string& chunk) {
                 received.append(chunk);
                 if (received.size() - shown >= 512 * 1024)
                 {
                     shown = received.size();
                     write_out(L"已按序交付 " + std::to_wstring(shown) + L" 字节\n");
                 }
             },
             [&] { closed = true; }});
        receiver.set_drop_percent(0);
        receiver.set_window_size(recv_win);
        std::wstring error;
        if (!receiver.listen(server_port, error))
        {
            write_out(error + L"\n");
            return 1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));

        rdt::ReliableSender sender({[](const std::wstring&) {}, [](const std::wstring& line) { write_out(L"[发送] " + line + L"\n"); }});
        sender.set_drop_percent(0);
        sender.set_payload_limit(rdt::kMaxPayload);
        sender.set_window_size(send_win);
        const auto started = std::chrono::steady_clock::now();
        if (!sender.connect(router, router_port, error))
        {
            write_out(L"连接失败: " + error + L"\n");
            receiver.stop();
            return 1;
        }
        if (!sender.send(message, error) || !sender.close(error))
        {
            write_out(L"传输失败: " + error + L"\n");
            receiver.stop();
            return 1;
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!closed && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
        const double sec = elapsed > 0 ? static_cast<double>(elapsed) / 1000.0 : 0.001;
        const double kbps = (static_cast<double>(message.size()) / 1024.0) / sec;
        const double mbps = (static_cast<double>(message.size()) * 8.0) / sec / 1000000.0;
        const rdt::Stats sent = sender.stats();
        const rdt::Stats got = receiver.stats();
        const bool same = closed && received == message;

        wchar_t buf[256];
        swprintf_s(buf, L"用时 %lld ms (%.3f s)\n平均吞吐率: %.2f KB/s (%.2f Mbps)\n",
                   static_cast<long long>(elapsed), static_cast<double>(elapsed) / 1000.0, kbps, mbps);
        write_out(buf);
        swprintf_s(buf, L"发送数据段: %u  重传: %u  收到选择确认: %u\n发出选择确认: %u  校验和丢弃: %u\n",
                   sent.data_sent, sent.retransmitted, sent.sack_received, got.sack_sent, sent.checksum_dropped + got.checksum_dropped);
        write_out(buf);
        write_out(L"接收 " + std::to_wstring(received.size()) + L" / " + std::to_wstring(message.size()) + L"  关闭=" +
                  std::to_wstring(closed ? 1 : 0) + L"\n");
        if (same)
        {
            write_file_bytes(output_path, received);
            write_out(L"PASS 已写入 " + output_path + L"\n");
        }
        else
        {
            write_out(L"FAIL\n");
        }
        receiver.stop();
        return same ? 0 : 1;
    }
}

namespace winrt::RdtSender::implementation
{
    App::App()
    {
#if defined _DEBUG && !defined DISABLE_XAML_GENERATED_BREAK_ON_UNHANDLED_EXCEPTION
        UnhandledException([](IInspectable const&, UnhandledExceptionEventArgs const& e) {
            if (IsDebuggerPresent())
            {
                auto errorMessage = e.Message();
                __debugbreak();
            }
        });
#endif
    }

    void App::OnLaunched(LaunchActivatedEventArgs const&)
    {
        window = make<MainWindow>();
        window.Activate();
    }
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv != nullptr && ((argc >= 2 && std::wstring(argv[1]) == L"--filetest") || argc >= 5))
    {
        const int code = run_filetest(argc, argv);
        LocalFree(argv);
        return code;
    }
    if (argv != nullptr)
    {
        LocalFree(argv);
    }
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    Application::Start([](auto&&) { winrt::make<winrt::RdtSender::implementation::App>(); });
    return 0;
}
