#include "pch.h"
#include "MainWindow.h"
#if __has_include("MainWindow.g.cpp")
#include "MainWindow.g.cpp"
#endif

#include "file_message.h"

#include <winrt/Windows.Storage.Pickers.h>
#include <microsoft.ui.xaml.window.h>
#include <shobjidl.h>

#include <chrono>
#include <cwchar>
#include <filesystem>
#include <fstream>

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace Microsoft::UI::Xaml::Automation;
using namespace Microsoft::UI::Xaml::Media;

namespace winrt::RdtSender::implementation
{
    MainWindow::MainWindow()
        : logs_(single_threaded_observable_vector<hstring>()),
          sender_({[this](const std::wstring& line) { post([this, line] { append_log(line); }); },
                   [this](const std::wstring& line) { post([this, line] { set_status(line); }); }})
    {
        build_ui();
        Closed([this](auto&&, auto&&) {
            open_.store(false);
            join_task();
        });
    }

    MainWindow::~MainWindow()
    {
        open_.store(false);
        join_task();
    }

    void MainWindow::build_ui()
    {
        Title(L"可靠传输发送端");
        AppWindow().Resize({980, 720});

        Grid root;
        root.Padding(ThicknessHelper::FromUniformLength(20));
        root.RowSpacing(12);
        for (int i = 0; i < 5; ++i)
        {
            RowDefinition row;
            row.Height(GridLengthHelper::Auto());
            root.RowDefinitions().Append(row);
        }
        RowDefinition logs;
        logs.Height(GridLength{1, GridUnitType::Star});
        root.RowDefinitions().Append(logs);

        TextBlock title;
        title.Text(L"可靠传输发送端");
        title.FontSize(22);
        title.FontFamily(FontFamily{L"Microsoft YaHei UI"});
        root.Children().Append(title);

        StackPanel bar;
        bar.Orientation(Orientation::Horizontal);
        bar.Spacing(8);
        Grid::SetRow(bar, 1);
        auto label = [](const wchar_t* text) {
            TextBlock block;
            block.Text(text);
            block.VerticalAlignment(VerticalAlignment::Center);
            block.FontFamily(FontFamily{L"Microsoft YaHei UI"});
            return block;
        };
        host_box_ = TextBox();
        host_box_.Text(L"127.0.0.1");
        host_box_.Width(130);
        AutomationProperties::SetAutomationId(host_box_, L"HostBox");
        port_box_ = TextBox();
        port_box_.Text(L"9103");
        port_box_.Width(70);
        AutomationProperties::SetAutomationId(port_box_, L"PortBox");
        drop_box_ = TextBox();
        drop_box_.Text(L"20");
        drop_box_.Width(54);
        AutomationProperties::SetAutomationId(drop_box_, L"DropBox");
        window_box_ = TextBox();
        window_box_.Text(L"4");
        window_box_.Width(54);
        AutomationProperties::SetAutomationId(window_box_, L"WindowBox");
        connect_button_ = Button();
        connect_button_.Content(box_value(L"建立连接"));
        connect_button_.Click({this, &MainWindow::Connect_Click});
        AutomationProperties::SetAutomationId(connect_button_, L"ConnectButton");
        send_button_ = Button();
        send_button_.Content(box_value(L"发送"));
        send_button_.IsEnabled(false);
        send_button_.Click({this, &MainWindow::Send_Click});
        AutomationProperties::SetAutomationId(send_button_, L"SendButton");
        close_button_ = Button();
        close_button_.Content(box_value(L"关闭连接"));
        close_button_.IsEnabled(false);
        close_button_.Click({this, &MainWindow::Close_Click});
        AutomationProperties::SetAutomationId(close_button_, L"CloseButton");
        bar.Children().Append(label(L"地址"));
        bar.Children().Append(host_box_);
        bar.Children().Append(label(L"端口"));
        bar.Children().Append(port_box_);
        bar.Children().Append(label(L"丢包%"));
        bar.Children().Append(drop_box_);
        bar.Children().Append(label(L"窗口"));
        bar.Children().Append(window_box_);
        bar.Children().Append(connect_button_);
        bar.Children().Append(send_button_);
        bar.Children().Append(close_button_);
        root.Children().Append(bar);

        StackPanel file_bar;
        file_bar.Orientation(Orientation::Horizontal);
        file_bar.Spacing(8);
        Grid::SetRow(file_bar, 2);
        pick_button_ = Button();
        pick_button_.Content(box_value(L"选择文件"));
        pick_button_.Click({this, &MainWindow::Pick_Click});
        AutomationProperties::SetAutomationId(pick_button_, L"PickButton");
        send_file_button_ = Button();
        send_file_button_.Content(box_value(L"发送文件"));
        send_file_button_.IsEnabled(false);
        send_file_button_.Click({this, &MainWindow::SendFile_Click});
        AutomationProperties::SetAutomationId(send_file_button_, L"SendFileButton");
        filetest_button_ = Button();
        filetest_button_.Content(box_value(L"一键测试"));
        filetest_button_.IsEnabled(false);
        filetest_button_.Click({this, &MainWindow::Filetest_Click});
        AutomationProperties::SetAutomationId(filetest_button_, L"FiletestButton");
        file_label_ = TextBlock();
        file_label_.Text(L"未选择文件。可发送 txt、jpg、png。");
        file_label_.VerticalAlignment(VerticalAlignment::Center);
        file_label_.TextTrimming(TextTrimming::CharacterEllipsis);
        file_label_.MaxWidth(380);
        file_label_.FontFamily(FontFamily{L"Microsoft YaHei UI"});
        AutomationProperties::SetAutomationId(file_label_, L"FileLabel");
        file_bar.Children().Append(pick_button_);
        file_bar.Children().Append(send_file_button_);
        file_bar.Children().Append(filetest_button_);
        file_bar.Children().Append(file_label_);
        root.Children().Append(file_bar);

        message_box_ = TextBox();
        message_box_.Text(L"你好，选择确认。Reliable transfer over UDP. 0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
        message_box_.TextWrapping(TextWrapping::Wrap);
        message_box_.MinHeight(56);
        message_box_.FontFamily(FontFamily{L"Microsoft YaHei UI"});
        AutomationProperties::SetAutomationId(message_box_, L"MessageBox");
        Grid::SetRow(message_box_, 3);
        root.Children().Append(message_box_);

        status_text_ = TextBlock();
        status_text_.Text(L"未连接。可设置发送窗口大小（1-" + std::to_wstring(rdt::kMaxWindow) + L"）。");
        status_text_.TextWrapping(TextWrapping::Wrap);
        status_text_.FontFamily(FontFamily{L"Microsoft YaHei UI"});
        AutomationProperties::SetAutomationId(status_text_, L"StatusText");
        Grid::SetRow(status_text_, 4);
        root.Children().Append(status_text_);

        log_list_ = ListView();
        log_list_.ItemsSource(logs_);
        log_list_.FontFamily(FontFamily{L"Microsoft YaHei UI"});
        AutomationProperties::SetAutomationId(log_list_, L"LogList");
        Grid::SetRow(log_list_, 5);
        root.Children().Append(log_list_);
        Content(root);
    }

    void MainWindow::post(std::function<void()> action)
    {
        if (!open_.load())
        {
            return;
        }
        DispatcherQueue().TryEnqueue([this, action = std::move(action)] {
            if (!open_.load())
            {
                return;
            }
            action();
        });
    }

    void MainWindow::append_log(const std::wstring& line)
    {
        logs_.Append(line);
        if (logs_.Size() > 300)
        {
            logs_.RemoveAt(0);
        }
        log_list_.ScrollIntoView(log_list_.Items().GetAt(log_list_.Items().Size() - 1));
    }

    void MainWindow::set_status(const std::wstring& text)
    {
        status_text_.Text(text);
    }

    void MainWindow::join_task()
    {
        if (task_.joinable())
        {
            task_.join();
        }
    }

    int MainWindow::drop_percent()
    {
        const std::wstring text = drop_box_.Text().c_str();
        wchar_t* end = nullptr;
        const unsigned long value = std::wcstoul(text.c_str(), &end, 10);
        if (end == text.c_str() || *end != L'\0' || value > 80)
        {
            return -1;
        }
        return static_cast<int>(value);
    }

    int MainWindow::window_size()
    {
        const std::wstring text = window_box_.Text().c_str();
        wchar_t* end = nullptr;
        const unsigned long value = std::wcstoul(text.c_str(), &end, 10);
        if (end == text.c_str() || *end != L'\0' || value == 0 || value > rdt::kMaxWindow)
        {
            return -1;
        }
        return static_cast<int>(value);
    }

    void MainWindow::Connect_Click(IInspectable const&, RoutedEventArgs const&)
    {
        const int drop = drop_percent();
        if (drop < 0)
        {
            set_status(L"丢包率需要是 0 到 80 的整数");
            return;
        }
        const int win = window_size();
        if (win < 0)
        {
            set_status(L"发送窗口需要是 1 到 " + std::to_wstring(rdt::kMaxWindow) + L" 的整数");
            return;
        }
        const std::wstring host = host_box_.Text().c_str();
        wchar_t* end = nullptr;
        const unsigned long port = std::wcstoul(port_box_.Text().c_str(), &end, 10);
        if (end == port_box_.Text().c_str() || *end != L'\0' || port == 0 || port > 65535)
        {
            set_status(L"端口需要是 1 到 65535 的整数");
            return;
        }
        sender_.set_drop_percent(drop);
        sender_.set_window_size(static_cast<uint32_t>(win));
        connect_button_.IsEnabled(false);
        window_box_.IsEnabled(false);
        join_task();
        task_ = std::thread([this, host, port] {
            std::wstring error;
            const bool ok = sender_.connect(rdt::wide_to_utf8(host), static_cast<uint16_t>(port), error);
            post([this, ok, error] {
                if (!ok)
                {
                    set_status(error);
                    connect_button_.IsEnabled(true);
                    window_box_.IsEnabled(true);
                    return;
                }
                send_button_.IsEnabled(true);
                send_file_button_.IsEnabled(!file_path_.empty());
                filetest_button_.IsEnabled(!file_path_.empty());
                close_button_.IsEnabled(true);
            });
        });
    }

    void MainWindow::Send_Click(IInspectable const&, RoutedEventArgs const&)
    {
        sender_.set_payload_limit(rdt::kDefaultPayload);
        std::wstring error;
        if (!sender_.send(rdt::wide_to_utf8(message_box_.Text().c_str()), error))
        {
            set_status(error);
        }
    }

    HWND MainWindow::window_handle()
    {
        HWND hwnd = nullptr;
        if (auto native = this->try_as<::IWindowNative>())
        {
            native->get_WindowHandle(&hwnd);
        }
        return hwnd;
    }

    void MainWindow::Pick_Click(IInspectable const&, RoutedEventArgs const&)
    {
        pick_file();
    }

    void MainWindow::pick_file()
    {
        auto lifetime = get_strong();
        try
        {
            Windows::Storage::Pickers::FileOpenPicker picker;
            picker.as<::IInitializeWithWindow>()->Initialize(window_handle());
            picker.SuggestedStartLocation(Windows::Storage::Pickers::PickerLocationId::Desktop);
            picker.FileTypeFilter().Append(L".txt");
            picker.FileTypeFilter().Append(L".jpg");
            picker.FileTypeFilter().Append(L".jpeg");
            picker.FileTypeFilter().Append(L".png");
            picker.PickSingleFileAsync().Completed([this, lifetime](auto const& op, Windows::Foundation::AsyncStatus status) {
                if (status != Windows::Foundation::AsyncStatus::Completed)
                {
                    return;
                }
                auto file = op.GetResults();
                if (!file)
                {
                    return;
                }
                const std::wstring path = file.Path().c_str();
                const std::wstring name = file.Name().c_str();
                post([this, path, name] {
                    file_path_ = path;
                    file_label_.Text(name);
                    send_file_button_.IsEnabled(send_button_.IsEnabled());
                    filetest_button_.IsEnabled(send_button_.IsEnabled());
                });
            });
        }
        catch (winrt::hresult_error const& error)
        {
            set_status(error.message().c_str());
        }
    }

    void MainWindow::SendFile_Click(IInspectable const&, RoutedEventArgs const&)
    {
        if (file_path_.empty())
        {
            set_status(L"先选择 txt 或图片");
            return;
        }
        const std::wstring path = file_path_;
        send_button_.IsEnabled(false);
        send_file_button_.IsEnabled(false);
        join_task();
        task_ = std::thread([this, path] {
            std::ifstream input(std::filesystem::path(path), std::ios::binary);
            std::string body((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
            if (!input && body.empty())
            {
                post([this] {
                    set_status(L"读取文件失败");
                    send_button_.IsEnabled(true);
                    send_file_button_.IsEnabled(true);
                });
                return;
            }
            sender_.set_payload_limit(rdt::kMaxPayload);
            std::wstring error;
            const bool ok = sender_.send(rdt::frame_file(path, body), error);
            post([this, ok, error, bytes = body.size(), path] {
                send_button_.IsEnabled(true);
                send_file_button_.IsEnabled(true);
                if (!ok)
                {
                    set_status(error);
                    return;
                }
                set_status(L"已排队发送 " + std::filesystem::path(path).filename().wstring() + L"，" + std::to_wstring(bytes) + L" 字节");
            });
        });
    }

    void MainWindow::Filetest_Click(IInspectable const&, RoutedEventArgs const&)
    {
        if (file_path_.empty())
        {
            set_status(L"请先选择测试文件");
            return;
        }
        const std::wstring path = file_path_;
        send_button_.IsEnabled(false);
        send_file_button_.IsEnabled(false);
        filetest_button_.IsEnabled(false);
        close_button_.IsEnabled(false);
        pick_button_.IsEnabled(false);
        set_status(L"正在通过现有连接进行文件测试...");

        join_task();
        task_ = std::thread([this, path] {
            auto restore_ui = [this](bool still_open) {
                post([this, still_open] {
                    pick_button_.IsEnabled(true);
                    send_button_.IsEnabled(still_open);
                    send_file_button_.IsEnabled(still_open && !file_path_.empty());
                    filetest_button_.IsEnabled(still_open && !file_path_.empty());
                    close_button_.IsEnabled(still_open);
                    if (!still_open)
                    {
                        connect_button_.IsEnabled(true);
                        window_box_.IsEnabled(true);
                    }
                });
            };

            std::ifstream input(std::filesystem::path(path), std::ios::binary);
            std::string body((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
            if (!input && body.empty())
            {
                post([this] { set_status(L"读取文件失败"); });
                restore_ui(true);
                return;
            }
            const std::wstring name = std::filesystem::path(path).filename().wstring();
            post([this, name, bytes = body.size()] {
                append_log(L"开始一键测试（复用当前连接）：" + name + L"，" + std::to_wstring(bytes) + L" 字节");
            });

            sender_.set_payload_limit(rdt::kMaxPayload);
            std::wstring error;
            if (!sender_.send(rdt::frame_file(path, body), error) || !sender_.wait_idle(error))
            {
                post([this, error] {
                    append_log(L"一键测试失败: " + error);
                    set_status(L"一键测试失败: " + error);
                });
                restore_ui(false);
                return;
            }

            const rdt::Stats st = sender_.stats();
            const double sec = st.elapsed_ms > 0 ? static_cast<double>(st.elapsed_ms) / 1000.0 : 0.001;
            const double kbps = (static_cast<double>(body.size()) / 1024.0) / sec;
            const double mbps = (static_cast<double>(body.size()) * 8.0) / sec / 1000000.0;
            wchar_t summary[256];
            swprintf_s(summary,
                       L"一键测试完成：%s（%llu 字节），用时 %.3f s，平均吞吐率 %.2f KB/s (%.2f Mbps)，数据段 %u，重传 %u",
                       name.c_str(), static_cast<unsigned long long>(body.size()),
                       static_cast<double>(st.elapsed_ms) / 1000.0, kbps, mbps, st.data_sent, st.retransmitted);
            std::wstring summary_str(summary);
            post([this, summary_str] {
                append_log(summary_str);
                set_status(summary_str);
            });
            restore_ui(true);
        });
    }

    void MainWindow::Close_Click(IInspectable const&, RoutedEventArgs const&)
    {
        send_button_.IsEnabled(false);
        send_file_button_.IsEnabled(false);
        filetest_button_.IsEnabled(false);
        close_button_.IsEnabled(false);
        join_task();
        task_ = std::thread([this] {
            std::wstring error;
            const bool ok = sender_.close(error);
            post([this, ok, error] {
                connect_button_.IsEnabled(true);
                window_box_.IsEnabled(true);
                if (!ok)
                {
                    set_status(error);
                }
            });
        });
    }
}
