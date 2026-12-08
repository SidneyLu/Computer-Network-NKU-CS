#pragma once

#include "MainWindow.g.h"
#include "sender.h"

#include <atomic>
#include <thread>

namespace winrt::RdtSender::implementation
{
    struct MainWindow : MainWindowT<MainWindow>
    {
        MainWindow();
        ~MainWindow();

        void Connect_Click(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void Send_Click(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void Pick_Click(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void SendFile_Click(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void Filetest_Click(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void Close_Click(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);

    private:
        void build_ui();
        void post(std::function<void()> action);
        void append_log(const std::wstring& line);
        void set_status(const std::wstring& text);
        void join_task();
        int drop_percent();
        int window_size();
        void pick_file();
        HWND window_handle();

        Microsoft::UI::Xaml::Controls::TextBox host_box_{nullptr};
        Microsoft::UI::Xaml::Controls::TextBox port_box_{nullptr};
        Microsoft::UI::Xaml::Controls::TextBox drop_box_{nullptr};
        Microsoft::UI::Xaml::Controls::TextBox window_box_{nullptr};
        Microsoft::UI::Xaml::Controls::TextBox message_box_{nullptr};
        Microsoft::UI::Xaml::Controls::Button connect_button_{nullptr};
        Microsoft::UI::Xaml::Controls::Button send_button_{nullptr};
        Microsoft::UI::Xaml::Controls::Button pick_button_{nullptr};
        Microsoft::UI::Xaml::Controls::Button send_file_button_{nullptr};
        Microsoft::UI::Xaml::Controls::Button filetest_button_{nullptr};
        Microsoft::UI::Xaml::Controls::Button close_button_{nullptr};
        Microsoft::UI::Xaml::Controls::TextBlock file_label_{nullptr};
        std::wstring file_path_;
        Microsoft::UI::Xaml::Controls::TextBlock status_text_{nullptr};
        Microsoft::UI::Xaml::Controls::ListView log_list_{nullptr};
        winrt::Windows::Foundation::Collections::IObservableVector<winrt::hstring> logs_;
        std::atomic<bool> open_{true};
        std::thread task_;
        rdt::ReliableSender sender_;
    };
}

namespace winrt::RdtSender::factory_implementation
{
    struct MainWindow : MainWindowT<MainWindow, implementation::MainWindow>
    {
    };
}
