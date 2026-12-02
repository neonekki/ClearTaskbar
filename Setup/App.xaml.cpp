#include "pch.h"
#include "App.xaml.h"
#include "MainWindow.xaml.h"

#if __has_include("App.xaml.g.cpp")
#include "App.xaml.g.cpp"
#endif
#if __has_include("App.xaml.g.hpp")
#include "App.xaml.g.hpp"
#endif

using namespace winrt;
using namespace Microsoft::UI::Xaml;

namespace winrt::ClearTaskbarSetup::implementation
{
    App::App()
    {
        RequestedTheme(ApplicationTheme::Dark);
        UnhandledException([](IInspectable const&, UnhandledExceptionEventArgs const& e)
        {
            wchar_t path[MAX_PATH] = {};
            if (!GetTempPathW(MAX_PATH, path)) return;
            if (wcscat_s(path, MAX_PATH, L"ClearTaskbarSetup.log") != 0) return;
            HANDLE f = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                   OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (f == INVALID_HANDLE_VALUE) return;
            char buf[600];
            const int n = sprintf_s(buf, "unhandled hr=0x%08X %ls\r\n", (unsigned)e.Exception().value,
                                    e.Message().c_str());
            DWORD written = 0;
            if (n > 0) WriteFile(f, buf, (DWORD)n, &written, nullptr);
            CloseHandle(f);
        });
    }

    void App::OnLaunched(LaunchActivatedEventArgs const&)
    {
        window = make<MainWindow>();
        window.Activate();
    }
}

