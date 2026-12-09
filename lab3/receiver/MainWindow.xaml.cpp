#include "pch.h"
#include "MainWindow.h"
#if __has_include("MainWindow.g.cpp")
#include "MainWindow.g.cpp"
#endif

#include "file_message.h"

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.Pickers.h>
#include <winrt/Microsoft.UI.Xaml.Media.Imaging.h>
#include <microsoft.ui.xaml.window.h>
#include <shobjidl.h>

#include <cwchar>
#include <filesystem>
#include <fstream>

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace Microsoft::UI::Xaml::Automation;
using namespace Microsoft::UI::Xaml::Media;

namespace winrt::RdtReceiver::implementation
{
    MainWindow::MainWindow()
        : logs_(single_threaded_observable_vector<hstring>()),
          receiver_({[this](const std::wstring& line) { post([this, line] { append_log(line); }); },
                     [this](const std::wstring& line) {
                         post([this, line] {
                             if (line.rfind(L"已连接", 0) == 0)
                             {
                                 clear_received();
                             }
                             set_status(line);
                         });
                     },
                     [this](const std::string& chunk) {
                         post([this, chunk] {
                             received_bytes_ += chunk;
                             if (received_bytes_.size() - shown_bytes_ >= 256 * 1024)
                             {
                                 shown_bytes_ = received_bytes_.size();
                                 set_status(L"已收到 " + std::to_wstring(shown_bytes_) + L" 字节");
                             }
                         });
                     },
                     [this] { post([this] { present_received(); }); }})
    {
        build_ui();
        Closed([this](auto&&, auto&&) {
            open_.store(false);
            receiver_.stop();
        });
    }

    MainWindow::~MainWindow()
    {
        open_.store(false);
        receiver_.stop();
    }

    void MainWindow::build_ui()
    {
        Title(L"可靠传输接收端");
        AppWindow().Resize({980, 720});

        Grid root;
        root.Padding(ThicknessHelper::FromUniformLength(20));
        root.RowSpacing(12);
        for (int i = 0; i < 4; ++i)
        {
            RowDefinition row;
            row.Height(GridLengthHelper::Auto());
            root.RowDefinitions().Append(row);
        }
        RowDefinition logs;
        logs.Height(GridLength{1, GridUnitType::Star});
        root.RowDefinitions().Append(logs);

        TextBlock title;
        title.Text(L"可靠传输接收端");
        title.FontSize(22);
        title.FontFamily(FontFamily{L"Microsoft YaHei UI"});
        root.Children().Append(title);

        StackPanel bar;
        bar.Orientation(Orientation::Horizontal);
        bar.Spacing(8);
        Grid::SetRow(bar, 1);
        TextBlock port_label;
        port_label.Text(L"端口");
        port_label.VerticalAlignment(VerticalAlignment::Center);
        port_label.FontFamily(FontFamily{L"Microsoft YaHei UI"});
        port_box_ = TextBox();
        port_box_.Text(L"9103");
        port_box_.Width(80);
        AutomationProperties::SetAutomationId(port_box_, L"PortBox");
        TextBlock drop_label;
        drop_label.Text(L"丢包%");
        drop_label.VerticalAlignment(VerticalAlignment::Center);
        drop_label.FontFamily(FontFamily{L"Microsoft YaHei UI"});
        drop_box_ = TextBox();
        drop_box_.Text(L"0");
        drop_box_.Width(54);
        AutomationProperties::SetAutomationId(drop_box_, L"DropBox");
        TextBlock window_label;
        window_label.Text(L"窗口");
        window_label.VerticalAlignment(VerticalAlignment::Center);
        window_label.FontFamily(FontFamily{L"Microsoft YaHei UI"});
        window_box_ = TextBox();
        window_box_.Text(L"4");
        window_box_.Width(54);
        AutomationProperties::SetAutomationId(window_box_, L"WindowBox");
        listen_button_ = Button();
        listen_button_.Content(box_value(L"开始等待"));
        listen_button_.Click({this, &MainWindow::Listen_Click});
        AutomationProperties::SetAutomationId(listen_button_, L"ListenButton");
        stop_button_ = Button();
        stop_button_.Content(box_value(L"停止"));
        stop_button_.IsEnabled(false);
        stop_button_.Click({this, &MainWindow::Stop_Click});
        AutomationProperties::SetAutomationId(stop_button_, L"StopButton");
        save_button_ = Button();
        save_button_.Content(box_value(L"保存"));
        save_button_.IsEnabled(false);
        save_button_.Click({this, &MainWindow::Save_Click});
        AutomationProperties::SetAutomationId(save_button_, L"SaveButton");
        bar.Children().Append(port_label);
        bar.Children().Append(port_box_);
        bar.Children().Append(drop_label);
        bar.Children().Append(drop_box_);
        bar.Children().Append(window_label);
        bar.Children().Append(window_box_);
        bar.Children().Append(listen_button_);
        bar.Children().Append(stop_button_);
        bar.Children().Append(save_button_);
        root.Children().Append(bar);

        StackPanel received_panel;
        received_panel.Spacing(8);
        Grid::SetRow(received_panel, 2);
        ScrollViewer viewer;
        viewer.MaxHeight(140);
        received_text_ = TextBlock();
        received_text_.Text(L"（尚未收到数据）");
        received_text_.TextWrapping(TextWrapping::Wrap);
        received_text_.FontFamily(FontFamily{L"Microsoft YaHei UI"});
        AutomationProperties::SetAutomationId(received_text_, L"ReceivedText");
        viewer.Content(received_text_);
        preview_ = Image();
        preview_.MaxHeight(240);
        preview_.Stretch(Stretch::Uniform);
        preview_.HorizontalAlignment(HorizontalAlignment::Left);
        AutomationProperties::SetAutomationId(preview_, L"PreviewImage");
        received_panel.Children().Append(viewer);
        received_panel.Children().Append(preview_);
        root.Children().Append(received_panel);

        status_text_ = TextBlock();
        status_text_.Text(L"未监听。可设置接收窗口大小（1-" + std::to_wstring(rdt::kMaxWindow) + L"）。");
        status_text_.TextWrapping(TextWrapping::Wrap);
        status_text_.FontFamily(FontFamily{L"Microsoft YaHei UI"});
        AutomationProperties::SetAutomationId(status_text_, L"StatusText");
        Grid::SetRow(status_text_, 3);
        root.Children().Append(status_text_);

        log_list_ = ListView();
        log_list_.ItemsSource(logs_);
        log_list_.FontFamily(FontFamily{L"Microsoft YaHei UI"});
        AutomationProperties::SetAutomationId(log_list_, L"LogList");
        Grid::SetRow(log_list_, 4);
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

    void MainWindow::Listen_Click(IInspectable const&, RoutedEventArgs const&)
    {
        const std::wstring drop_text = drop_box_.Text().c_str();
        wchar_t* end = nullptr;
        const unsigned long drop = std::wcstoul(drop_text.c_str(), &end, 10);
        if (end == drop_text.c_str() || *end != L'\0' || drop > 80)
        {
            set_status(L"丢包率需要是 0 到 80 的整数");
            return;
        }
        const unsigned long port = std::wcstoul(port_box_.Text().c_str(), &end, 10);
        if (end == port_box_.Text().c_str() || *end != L'\0' || port == 0 || port > 65535)
        {
            set_status(L"端口需要是 1 到 65535 的整数");
            return;
        }
        const std::wstring win_text = window_box_.Text().c_str();
        const unsigned long win = std::wcstoul(win_text.c_str(), &end, 10);
        if (end == win_text.c_str() || *end != L'\0' || win == 0 || win > rdt::kMaxWindow)
        {
            set_status(L"接收窗口需要是 1 到 " + std::to_wstring(rdt::kMaxWindow) + L" 的整数");
            return;
        }
        receiver_.set_drop_percent(static_cast<int>(drop));
        receiver_.set_window_size(static_cast<uint32_t>(win));
        std::wstring error;
        if (!receiver_.listen(static_cast<uint16_t>(port), error))
        {
            set_status(error);
            return;
        }
        clear_received();
        logs_.Clear();
        listen_button_.IsEnabled(false);
        stop_button_.IsEnabled(true);
        port_box_.IsEnabled(false);
        drop_box_.IsEnabled(false);
        window_box_.IsEnabled(false);
    }

    void MainWindow::Stop_Click(IInspectable const&, RoutedEventArgs const&)
    {
        receiver_.stop();
        listen_button_.IsEnabled(true);
        stop_button_.IsEnabled(false);
        port_box_.IsEnabled(true);
        drop_box_.IsEnabled(true);
        window_box_.IsEnabled(true);
        set_status(L"已停止等待");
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

    void MainWindow::clear_received()
    {
        received_bytes_.clear();
        shown_bytes_ = 0;
        save_name_.clear();
        save_body_.clear();
        received_text_.Text(L"（尚未收到数据）");
        preview_.Source(nullptr);
        save_button_.IsEnabled(false);
    }

    void MainWindow::present_received()
    {
        const rdt::FramedFile file = rdt::parse_file(received_bytes_);
        save_body_ = file.body;
        save_name_ = file.framed ? file.name : L"received.txt";
        save_button_.IsEnabled(!save_body_.empty() || file.framed);
        append_log(L"字节流已按序交付并关闭");
        if (file.framed && rdt::is_image_name(save_name_))
        {
            wchar_t directory[MAX_PATH] = {};
            GetTempPathW(MAX_PATH, directory);
            const std::wstring preview_path = std::wstring(directory) + L"rdt-preview-" + save_name_;
            std::ofstream output(std::filesystem::path(preview_path), std::ios::binary);
            output.write(save_body_.data(), static_cast<std::streamsize>(save_body_.size()));
            output.close();
            std::wstring uri = L"file:///" + preview_path;
            for (wchar_t& ch : uri)
            {
                if (ch == L'\\')
                {
                    ch = L'/';
                }
            }
            Microsoft::UI::Xaml::Media::Imaging::BitmapImage bitmap;
            bitmap.UriSource(Windows::Foundation::Uri(uri));
            preview_.Source(bitmap);
            received_text_.Text(L"已收到图片 " + save_name_ + L"，" + std::to_wstring(save_body_.size()) + L" 字节");
            return;
        }
        preview_.Source(nullptr);
        std::wstring text = rdt::utf8_to_wide(file.body);
        if (text.size() > 4000)
        {
            text.resize(4000);
            text += L"\n……";
        }
        if (file.framed)
        {
            received_text_.Text(L"已收到 " + save_name_ + L"，" + std::to_wstring(save_body_.size()) + L" 字节\n" + text);
        }
        else if (text.empty())
        {
            received_text_.Text(L"（没有可显示的文本）");
        }
        else
        {
            received_text_.Text(text);
        }
    }

    void MainWindow::Save_Click(IInspectable const&, RoutedEventArgs const&)
    {
        save_received();
    }

    void MainWindow::save_received()
    {
        if (save_body_.empty() && save_name_.empty())
        {
            set_status(L"还没有可保存的数据");
            return;
        }
        auto lifetime = get_strong();
        try
        {
            Windows::Storage::Pickers::FileSavePicker picker;
            picker.as<::IInitializeWithWindow>()->Initialize(window_handle());
            picker.SuggestedStartLocation(Windows::Storage::Pickers::PickerLocationId::Desktop);
            std::wstring extension = std::filesystem::path(save_name_).extension().wstring();
            if (extension.empty())
            {
                extension = L".txt";
            }
            auto choices = single_threaded_vector<hstring>();
            choices.Append(extension);
            picker.FileTypeChoices().Insert(L"接收文件", choices);
            picker.SuggestedFileName(std::filesystem::path(save_name_).stem().wstring());
            picker.PickSaveFileAsync().Completed([this, lifetime](auto const& operation, Windows::Foundation::AsyncStatus status) {
                if (status != Windows::Foundation::AsyncStatus::Completed)
                {
                    return;
                }
                auto file = operation.GetResults();
                if (!file)
                {
                    return;
                }
                const std::wstring path = file.Path().c_str();
                const std::string body = save_body_;
                std::ofstream output(std::filesystem::path(path), std::ios::binary);
                output.write(body.data(), static_cast<std::streamsize>(body.size()));
                const bool ok = static_cast<bool>(output);
                post([this, ok, path] { set_status(ok ? L"已保存 " + path : L"保存失败"); });
            });
        }
        catch (winrt::hresult_error const& error)
        {
            set_status(error.message().c_str());
        }
    }
}
