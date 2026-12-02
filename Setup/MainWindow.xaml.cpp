// ClearTaskbarSetup.exe - the WinUI 3 (Fluent) setup window.
//
// It writes the same HKCU\Software\ClearTaskbar values tap.cpp reads and then hands off to
// ClearTaskbar.exe, which is the piece that actually touches the shell. It leaves a short log in
// %TEMP%\ClearTaskbarSetup.log so a failure can be diagnosed without a debugger.

#include "pch.h"
#include "MainWindow.xaml.h"

#if __has_include("MainWindow.g.cpp")
#include "MainWindow.g.cpp"
#endif
#if __has_include("MainWindow.xaml.g.hpp")
#include "MainWindow.xaml.g.hpp"
#endif

using namespace winrt;
using namespace Microsoft::UI;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace Microsoft::UI::Xaml::Media;

namespace winrt::ClearTaskbarSetup::implementation
{
    namespace
    {
        const wchar_t* kCfgKey = L"Software\\ClearTaskbar";
        const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
        const wchar_t* kRunValue = L"ClearTaskbar";

        const DWORD kPreviewClear = 0;
        const DWORD kPreviewGray = 1;

        void Log(const char* fmt, ...)
        {
            char buf[600];
            va_list a;
            va_start(a, fmt);
            vsnprintf(buf, sizeof(buf), fmt, a);
            va_end(a);

            wchar_t path[MAX_PATH];
            if (!GetTempPathW(MAX_PATH, path)) return;
            if (wcscat_s(path, MAX_PATH, L"ClearTaskbarSetup.log") != 0) return;
            HANDLE f = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                   OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (f == INVALID_HANDLE_VALUE) return;
            DWORD w;
            WriteFile(f, buf, (DWORD)lstrlenA(buf), &w, nullptr);
            WriteFile(f, "\r\n", 2, &w, nullptr);
            CloseHandle(f);
        }

        DWORD ReadDword(const wchar_t* name, DWORD fallback)
        {
            DWORD value = 0, size = sizeof(value), type = 0;
            if (RegGetValueW(HKEY_CURRENT_USER, kCfgKey, name, RRF_RT_REG_DWORD, &type, &value, &size) != ERROR_SUCCESS)
                return fallback;
            return value;
        }

        bool WriteDword(const wchar_t* name, DWORD value)
        {
            HKEY key = nullptr;
            if (RegCreateKeyExW(HKEY_CURRENT_USER, kCfgKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
                return false;
            const LONG rc = RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
            RegCloseKey(key);
            return rc == ERROR_SUCCESS;
        }

        std::wstring ModuleDir()
        {
            wchar_t path[MAX_PATH] = {};
            const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
            std::wstring dir(path, n);
            const size_t slash = dir.find_last_of(L'\\');
            if (slash != std::wstring::npos) dir.resize(slash + 1);
            return dir;
        }

        bool RunAtLogin()
        {
            wchar_t value[MAX_PATH + 32] = {};
            DWORD size = sizeof(value), type = 0;
            return RegGetValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, RRF_RT_REG_SZ, &type, value, &size) == ERROR_SUCCESS;
        }

        bool SetRunAtLogin(bool on)
        {
            if (!on)
            {
                const LONG rc = RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunValue);
                return rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND;
            }

            const std::wstring command = L"\"" + ModuleDir() + L"ClearTaskbar.exe\" --startup";
            HKEY key = nullptr;
            if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
                return false;
            const LONG rc = RegSetValueExW(key, kRunValue, 0, REG_SZ,
                                           reinterpret_cast<const BYTE*>(command.c_str()),
                                           static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
            RegCloseKey(key);
            return rc == ERROR_SUCCESS;
        }

        // Applies what was just written, without a console window.
        void ApplyNow()
        {
            const std::wstring exe = ModuleDir() + L"ClearTaskbar.exe";
            STARTUPINFOW si = { sizeof(si) };
            PROCESS_INFORMATION pi = {};
            std::wstring cmdline = L"\"" + exe + L"\" --startup";
            if (CreateProcessW(exe.c_str(), cmdline.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                               nullptr, nullptr, &si, &pi))
            {
                WaitForSingleObject(pi.hProcess, 25000);
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
            }
            else
            {
                Log("ClearTaskbar.exe did not start (%lu)", GetLastError());
            }
        }

        DWORD RgbOf(Windows::UI::Color const& c)
        {
            return (static_cast<DWORD>(c.R) << 16) | (static_cast<DWORD>(c.G) << 8) | c.B;
        }

        Windows::UI::Color ColorOf(DWORD rgb)
        {
            Windows::UI::Color c;
            c.A = 255;
            c.R = static_cast<uint8_t>((rgb >> 16) & 0xFF);
            c.G = static_cast<uint8_t>((rgb >> 8) & 0xFF);
            c.B = static_cast<uint8_t>(rgb & 0xFF);
            return c;
        }
    }

    MainWindow::MainWindow()
    {
        Log("---- setup start");
        InitializeComponent();

        // Dark mode: force the caption/title bar to dark.
        try
        {
            if (auto tb = AppWindow().TitleBar())
                tb.PreferredTheme(Microsoft::UI::Windowing::TitleBarTheme::Dark);
        }
        catch (...)
        {
            Log("title bar theme unavailable");
        }

        try
        {
            SystemBackdrop(MicaBackdrop{});
        }
        catch (...)
        {
            Log("mica backdrop unavailable");
        }

        // Roughly fitting size for the cards above; the ScrollViewer handles the rest.
        try
        {
            this->AppWindow().Resize({ 560, 760 });
        }
        catch (...)
        {
            Log("window resize unavailable");
        }

        // --- state from the registry -----------------------------------------------------
        const DWORD savedColour = ReadDword(L"TaskbarColor", 0x000000) & 0xFFFFFF;
        const DWORD savedOpacity = ReadDword(L"TaskbarOpacity", 0);
        const bool savedSeparatorRemoved = ReadDword(L"RemoveSeparator", 1) != 0;
        const DWORD savedPreview = ReadDword(L"PreviewMode", kPreviewGray);

        TaskbarClear().IsChecked(savedOpacity == 0);
        TaskbarColour().IsChecked(savedOpacity > 0);

        Colour().Color(ColorOf(savedColour));
        Opacity().Value(savedOpacity == 0 ? 60 : savedOpacity);
        OpacityLabel().Text(L"Opacity: " + std::to_wstring(static_cast<int>(Opacity().Value())) + L"%");
        ColourBox().Visibility(savedOpacity > 0 ? Visibility::Visible : Visibility::Collapsed);

        Separator().IsOn(savedSeparatorRemoved);

        PreviewClear().IsChecked(savedPreview == kPreviewClear);
        PreviewGray().IsChecked(savedPreview != kPreviewClear);

        Startup().IsOn(RunAtLogin());

        Log("window shown: #%06X at %lu%%, separator %s, preview %lu", (unsigned)savedColour,
            (unsigned)savedOpacity, savedSeparatorRemoved ? "removed" : "kept", (unsigned)savedPreview);
    }

    void MainWindow::OnTaskbarModeChanged(IInspectable const&, RoutedEventArgs const&)
    {
        if (!ColourBox()) return;
        const bool solid = TaskbarColour().IsChecked().GetBoolean();
        ColourBox().Visibility(solid ? Visibility::Visible : Visibility::Collapsed);
    }

    void MainWindow::OnOpacityChanged(IInspectable const&, Primitives::RangeBaseValueChangedEventArgs const&)
    {
        if (!OpacityLabel()) return;
        OpacityLabel().Text(L"Opacity: " + std::to_wstring(static_cast<int>(Opacity().Value())) + L"%");
    }

    void MainWindow::OnStartupToggled(IInspectable const&, RoutedEventArgs const&)
    {
        if (!Startup()) return;
        const bool on = Startup().IsOn();
        Log("startup: %s", SetRunAtLogin(on) ? (on ? "on" : "off") : "FAILED");
    }

    void MainWindow::OnApply(IInspectable const&, RoutedEventArgs const&)
    {
        const bool solid = TaskbarColour().IsChecked().GetBoolean();
        const DWORD rgb = RgbOf(Colour().Color());
        const DWORD alpha = solid ? static_cast<DWORD>(Opacity().Value()) : 0;

        WriteDword(L"TaskbarColor", rgb);
        WriteDword(L"TaskbarOpacity", alpha);
        WriteDword(L"RemoveSeparator", Separator().IsOn() ? 1u : 0u);
        WriteDword(L"PreviewMode", PreviewClear().IsChecked().GetBoolean() ? kPreviewClear : kPreviewGray);
        Log("apply: #%06X at %lu%%, separator %s, preview %lu", (unsigned)rgb, (unsigned)alpha,
            Separator().IsOn() ? "removed" : "kept", (unsigned)ReadDword(L"PreviewMode", 99));

        ApplyNow();
        Close();
    }

    void MainWindow::OnCancel(IInspectable const&, RoutedEventArgs const&)
    {
        Log("setup: cancelled");
        Close();
    }
}
