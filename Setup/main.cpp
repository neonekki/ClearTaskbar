// ClearTaskbarSetup.exe - the WinUI 3 (Fluent) setup window.
//
// Unpackaged WinUI 3 app: the Windows App SDK bootstrapper is linked in automatically by the
// Microsoft.WindowsAppSDK targets, so this starts like a normal .exe.
//
// The UI is built in code instead of XAML - it is one small window, and that keeps the build a
// plain MSVC project with no XAML compiler step.
//
// It writes the same HKCU\Software\ClearTaskbar values tap.cpp reads and then hands off to
// ClearTaskbar.exe, which is the piece that actually touches the shell.
//
// Like the engine, it leaves a short log in %TEMP%\ClearTaskbarSetup.log so a failure can be
// diagnosed without a debugger.

#include <windows.h>
#include <unknwn.h>
#include <stdarg.h>
#include <stdio.h>
#include <string>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Text.h>
#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Controls.Primitives.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Microsoft.UI.Windowing.h>

using namespace winrt;
using namespace Microsoft::UI;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace Microsoft::UI::Xaml::Media;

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

    // Theme brushes come from XamlControlsResources; a missing key must never take the app down.
    Brush ThemeBrush(const wchar_t* key, Windows::UI::Color fallback)
    {
        try
        {
            const auto res = Application::Current().Resources();
            if (res && res.HasKey(box_value(key)))
                if (auto brush = res.Lookup(box_value(key)).try_as<Brush>())
                    return brush;
        }
        catch (...)
        {
        }
        return SolidColorBrush(fallback);
    }

    Style ThemeStyle(const wchar_t* key)
    {
        try
        {
            const auto res = Application::Current().Resources();
            if (res && res.HasKey(box_value(key)))
                return res.Lookup(box_value(key)).try_as<Style>();
        }
        catch (...)
        {
        }
        return nullptr;
    }

    Border Card(UIElement const& content)
    {
        Border card;
        card.CornerRadius(CornerRadius{ 8 });
        card.Padding(Thickness{ 20, 16, 20, 16 });
        card.Background(ThemeBrush(L"CardBackgroundFillColorDefaultBrush", Windows::UI::Color{ 24, 255, 255, 255 }));
        card.BorderThickness(Thickness{ 1 });
        card.BorderBrush(ThemeBrush(L"CardStrokeColorDefaultBrush", Windows::UI::Color{ 16, 255, 255, 255 }));
        card.Child(content);
        return card;
    }

    TextBlock Caption(std::wstring const& text)
    {
        TextBlock block;
        block.Text(text);
        block.TextWrapping(TextWrapping::Wrap);
        block.Foreground(ThemeBrush(L"TextFillColorSecondaryBrush", Windows::UI::Color{ 255, 160, 160, 160 }));
        return block;
    }

    TextBlock Heading(std::wstring const& text, double size = 15)
    {
        TextBlock block;
        block.Text(text);
        block.FontSize(size);
        block.FontWeight(Windows::UI::Text::FontWeights::SemiBold());
        return block;
    }

    struct App : ApplicationT<App>
    {
        Window m_window{ nullptr };
        RadioButton m_taskbarClear{ nullptr };
        RadioButton m_taskbarColour{ nullptr };
        StackPanel m_colourBox{ nullptr };
        TextBlock m_opacityLabel{ nullptr };
        ColorPicker m_colour{ nullptr };
        Slider m_opacity{ nullptr };
        ToggleSwitch m_separator{ nullptr };
        RadioButton m_previewClear{ nullptr };
        RadioButton m_previewGray{ nullptr };
        ToggleSwitch m_startup{ nullptr };

        App()
        {
            Log("---- setup start");
            UnhandledException({ this, &App::OnUnhandled });
        }

        void OnUnhandled(IInspectable const&, UnhandledExceptionEventArgs const& e)
        {
            Log("unhandled hr=0x%08X %ls", (unsigned)e.Exception().value, e.Message().c_str());
        }

        // Fluent control styles live in XamlControlsResources; without them the first render
        // fails, so this runs before any control is created.
        void LoadResources()
        {
            // Construct the Fluent dictionary first: its constructor reads the application's
            // theme dictionaries, so replacing Application.Resources beforehand breaks it.
            XamlControlsResources fluent;
            auto res = Resources();
            if (!res)
            {
                Resources(fluent);
                res = Resources();
            }
            else
            {
                res.MergedDictionaries().Append(fluent);
            }
            Log("resources ok: %u merged", (unsigned)res.MergedDictionaries().Size());

            // Only after the Fluent dictionary is in place: it supplies the dark theme keys.
            RequestedTheme(ApplicationTheme::Dark);
            Log("theme set");
        }

        void OnLaunched(LaunchActivatedEventArgs const&) noexcept
        {
            try
            {
                LoadResources();
                Build();
            }
            catch (hresult_error const& e)
            {
                Log("ui failed hr=0x%08X %ls", (unsigned)e.code().value, e.message().c_str());
            }
            catch (...)
            {
                Log("ui failed: unknown error");
            }
        }

        void Build()
        {
            m_window = Window{};
            m_window.Title(L"ClearTaskbar");
            try
            {
                m_window.SystemBackdrop(MicaBackdrop{});
            }
            catch (...)
            {
                Log("mica backdrop unavailable");
            }

            // --- state from the registry -------------------------------------------------
            const DWORD savedColour = ReadDword(L"TaskbarColor", 0x000000) & 0xFFFFFF;
            const DWORD savedOpacity = ReadDword(L"TaskbarOpacity", 0);
            const bool savedSeparatorRemoved = ReadDword(L"RemoveSeparator", 1) != 0;
            const DWORD savedPreview = ReadDword(L"PreviewMode", kPreviewGray);

            // --- taskbar ------------------------------------------------------------------
            m_taskbarClear = RadioButton{};
            m_taskbarClear.Content(box_value(L"Fully clear (see-through)"));
            m_taskbarClear.GroupName(L"taskbar");
            m_taskbarClear.IsChecked(savedOpacity == 0);

            m_taskbarColour = RadioButton{};
            m_taskbarColour.Content(box_value(L"Colour"));
            m_taskbarColour.GroupName(L"taskbar");
            m_taskbarColour.IsChecked(savedOpacity > 0);

            m_colour = ColorPicker{};
            m_colour.Color(ColorOf(savedColour));
            m_colour.IsAlphaEnabled(false);
            m_colour.IsColorChannelTextInputVisible(false);
            m_colour.IsHexInputVisible(true);
            m_colour.IsMoreButtonVisible(false);

            m_opacity = Slider{};
            m_opacity.Minimum(0);
            m_opacity.Maximum(100);
            m_opacity.StepFrequency(5);
            m_opacity.Value(savedOpacity == 0 ? 60 : savedOpacity);
            m_opacity.Width(300);

            m_opacityLabel = Caption(L"Opacity: " + std::to_wstring(static_cast<int>(m_opacity.Value())) + L"%");

            m_colourBox = StackPanel{};
            m_colourBox.Spacing(8);
            m_colourBox.Children().Append(m_colour);
            m_colourBox.Children().Append(m_opacityLabel);
            m_colourBox.Children().Append(m_opacity);
            m_colourBox.Visibility(savedOpacity > 0 ? Visibility::Visible : Visibility::Collapsed);

            m_separator = ToggleSwitch{};
            m_separator.Header(box_value(L"Remove the top separator line"));
            m_separator.OnContent(box_value(L"On"));
            m_separator.OffContent(box_value(L"Off"));
            m_separator.IsOn(savedSeparatorRemoved);

            StackPanel taskbarStack;
            taskbarStack.Spacing(10);
            taskbarStack.Children().Append(Heading(L"Taskbar background"));
            taskbarStack.Children().Append(m_taskbarClear);
            taskbarStack.Children().Append(m_taskbarColour);
            taskbarStack.Children().Append(m_colourBox);
            taskbarStack.Children().Append(m_separator);

            // --- hover preview ------------------------------------------------------------
            m_previewClear = RadioButton{};
            m_previewClear.Content(box_value(L"Clear (see-through)"));
            m_previewClear.GroupName(L"preview");
            m_previewClear.IsChecked(savedPreview == kPreviewClear);

            m_previewGray = RadioButton{};
            m_previewGray.Content(box_value(L"Windows default (grey)"));
            m_previewGray.GroupName(L"preview");
            m_previewGray.IsChecked(savedPreview != kPreviewClear);

            StackPanel previewStack;
            previewStack.Spacing(10);
            previewStack.Children().Append(Heading(L"Hover preview background"));
            previewStack.Children().Append(m_previewClear);
            previewStack.Children().Append(m_previewGray);
            previewStack.Children().Append(Caption(L"The window that pops up when you hover a taskbar button."));

            // --- startup ------------------------------------------------------------------
            m_startup = ToggleSwitch{};
            m_startup.Header(box_value(L"Start ClearTaskbar with Windows"));
            m_startup.OnContent(box_value(L"On"));
            m_startup.OffContent(box_value(L"Off"));
            m_startup.IsOn(RunAtLogin());
            m_startup.Toggled({ this, &App::OnStartupToggled });

            Button apply;
            apply.Content(box_value(L"Apply"));
            if (auto accent = ThemeStyle(L"AccentButtonStyle"))
                apply.Style(accent);

            Button cancel;
            cancel.Content(box_value(L"Cancel"));

            StackPanel buttons;
            buttons.Orientation(Orientation::Horizontal);
            buttons.Spacing(8);
            buttons.HorizontalAlignment(HorizontalAlignment::Right);
            buttons.Children().Append(cancel);
            buttons.Children().Append(apply);

            StackPanel root;
            root.Spacing(16);
            root.MaxWidth(560);
            root.Padding(Thickness{ 28, 24, 28, 28 });
            root.Children().Append(Heading(L"ClearTaskbar", 28));
            root.Children().Append(Caption(L"Fully clear the Windows 11 taskbar, keep or drop its top line, and choose what the hover preview shows."));
            root.Children().Append(Card(taskbarStack));
            root.Children().Append(Card(previewStack));
            root.Children().Append(m_startup);
            root.Children().Append(buttons);

            ScrollViewer scroll;
            scroll.Content(root);
            m_window.Content(scroll);

            // --- behaviour ------------------------------------------------------------------
            m_taskbarClear.Checked({ this, &App::OnClearChecked });
            m_taskbarColour.Checked({ this, &App::OnColourChecked });
            m_opacity.ValueChanged({ this, &App::OnOpacityChanged });
            apply.Click({ this, &App::OnApply });
            cancel.Click({ this, &App::OnCancel });

            m_window.Activate();
            Log("window shown");
        }

        void OnClearChecked(IInspectable const&, RoutedEventArgs const&)
        {
            m_colourBox.Visibility(Visibility::Collapsed);
        }

        void OnColourChecked(IInspectable const&, RoutedEventArgs const&)
        {
            m_colourBox.Visibility(Visibility::Visible);
        }

        void OnOpacityChanged(IInspectable const&, Primitives::RangeBaseValueChangedEventArgs const&)
        {
            m_opacityLabel.Text(L"Opacity: " + std::to_wstring(static_cast<int>(m_opacity.Value())) + L"%");
        }

        void OnStartupToggled(IInspectable const&, RoutedEventArgs const&)
        {
            const bool on = m_startup.IsOn();
            Log("startup: %s", SetRunAtLogin(on) ? (on ? "on" : "off") : "FAILED");
        }

        void OnApply(IInspectable const&, RoutedEventArgs const&)
        {
            const bool solid = m_taskbarColour.IsChecked().GetBoolean();
            const DWORD rgb = RgbOf(m_colour.Color());
            const DWORD alpha = solid ? static_cast<DWORD>(m_opacity.Value()) : 0;

            WriteDword(L"TaskbarColor", rgb);
            WriteDword(L"TaskbarOpacity", alpha);
            WriteDword(L"RemoveSeparator", m_separator.IsOn() ? 1u : 0u);
            WriteDword(L"PreviewMode", m_previewClear.IsChecked().GetBoolean() ? kPreviewClear : kPreviewGray);
            Log("apply: #%06X at %lu%%, separator %s, preview %lu", (unsigned)rgb, (unsigned)alpha,
                m_separator.IsOn() ? "removed" : "kept", (unsigned)ReadDword(L"PreviewMode", 99));

            ApplyNow();
            m_window.Close();
        }

        void OnCancel(IInspectable const&, RoutedEventArgs const&)
        {
            m_window.Close();
        }
    };
}

int __stdcall wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    init_apartment(apartment_type::single_threaded);
    Application::Start([](ApplicationInitializationCallbackParams const&) { make<App>(); });
    return 0;
}
