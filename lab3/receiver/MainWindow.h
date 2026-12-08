#pragma once

#include "MainWindow.g.h"
#include "receiver.h"

#include <atomic>
#include <cstdint>
#include <string>

namespace winrt::RdtReceiver::implementation
{
    struct MainWindow : MainWindowT<MainWindow>
    {
        MainWindow();
        ~MainWindow();

        void Listen_Click(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void Stop_Click(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void Save_Click(winrt::Windows::Foundation::IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);

    private:
        void build_ui();
        void post(std::function<void()> action);
        void append_log(const std::wstring& line);
        void set_status(const std::wstring& text);
        void clear_received();
        void present_received();
        void save_received();
        HWND window_handle();

        Microsoft::UI::Xaml::Controls::TextBox port_box_{nullptr};
        Microsoft::UI::Xaml::Controls::TextBox drop_box_{nullptr};
        Microsoft::UI::Xaml::Controls::TextBox window_box_{nullptr};
        Microsoft::UI::Xaml::Controls::Button listen_button_{nullptr};
        Microsoft::UI::Xaml::Controls::Button stop_button_{nullptr};
        Microsoft::UI::Xaml::Controls::Button save_button_{nullptr};
        Microsoft::UI::Xaml::Controls::TextBlock status_text_{nullptr};
        Microsoft::UI::Xaml::Controls::TextBlock received_text_{nullptr};
        Microsoft::UI::Xaml::Controls::Image preview_{nullptr};
        Microsoft::UI::Xaml::Controls::ListView log_list_{nullptr};
        winrt::Windows::Foundation::Collections::IObservableVector<winrt::hstring> logs_;
        std::atomic<bool> open_{true};
        std::string received_bytes_;
        std::uint64_t shown_bytes_ = 0;
        std::wstring save_name_;
        std::string save_body_;
        rdt::ReliableReceiver receiver_;
    };
}

namespace winrt::RdtReceiver::factory_implementation
{
    struct MainWindow : MainWindowT<MainWindow, implementation::MainWindow>
    {
    };
}
