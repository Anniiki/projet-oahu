#include "tdur/launcher/system_preferences.hpp"

#include "tdur/launcher/platform.hpp"

#include <windows.h>

#include <roapi.h>
#include <windows.foundation.collections.h>
#include <windows.foundation.h>
#include <windows.system.userprofile.h>
#include <winstring.h>
#include <wrl/client.h>
#include <wrl/wrappers/corewrappers.h>

#include <algorithm>
#include <array>
#include <cwctype>

namespace tdur::launcher {
namespace fs = std::filesystem;
namespace {

using Microsoft::WRL::ComPtr;

// The game's text banks, in their order (DB_<CODE>.bnk).
constexpr std::string_view kGameCodes[] = {"fr", "us", "ge", "it",
                                           "sp", "ja", "ko", "ch"};

std::vector<std::string> user_ui_languages() {
    std::vector<std::string> languages;
    ULONG count = 0;
    ULONG size = 0;
    if (!GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, nullptr,
                                     &size) ||
        size == 0)
        return languages;
    std::wstring buffer(size, L'\0');
    if (!GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, buffer.data(),
                                     &size))
        return languages;
    for (std::size_t start = 0; start < buffer.size();) {
        const auto end = buffer.find(L'\0', start);
        if (end == std::wstring::npos || end == start)
            break;
        languages.push_back(
            narrow(std::wstring_view(buffer).substr(start, end - start)));
        start = end + 1;
    }
    return languages;
}

} // namespace

std::vector<std::string> preferred_languages() {
    std::vector<std::string> languages;
    // Windows.System.UserProfile.GlobalizationPreferences.Languages: the
    // list Windows shows as the language of applications.
    const HRESULT initialized = RoInitialize(RO_INIT_MULTITHREADED);
    {
        ComPtr<
            ABI::Windows::System::UserProfile::IGlobalizationPreferencesStatics>
            statics;
        const Microsoft::WRL::Wrappers::HStringReference name(
            RuntimeClass_Windows_System_UserProfile_GlobalizationPreferences);
        ComPtr<ABI::Windows::Foundation::Collections::IVectorView<HSTRING>>
            list;
        unsigned count = 0;
        if (SUCCEEDED(::Windows::Foundation::GetActivationFactory(
                name.Get(), statics.GetAddressOf())) &&
            SUCCEEDED(statics->get_Languages(&list)) &&
            SUCCEEDED(list->get_Size(&count))) {
            for (unsigned i = 0; i < count && i < 32; ++i) {
                HSTRING item = nullptr;
                if (FAILED(list->GetAt(i, &item)))
                    continue;
                UINT32 length = 0;
                const wchar_t* text = WindowsGetStringRawBuffer(item, &length);
                if (text != nullptr && length > 0 && length < 85)
                    languages.push_back(
                        narrow(std::wstring_view(text, length)));
                WindowsDeleteString(item);
            }
        }
    }
    if (SUCCEEDED(initialized))
        RoUninitialize();
    return languages.empty() ? user_ui_languages() : languages;
}

std::string display_language() {
    std::array<wchar_t, LOCALE_NAME_MAX_LENGTH> name{};
    const LANGID language = GetUserDefaultUILanguage();
    if (LCIDToLocaleName(MAKELCID(language, SORT_DEFAULT), name.data(),
                         static_cast<int>(name.size()), 0) == 0)
        return {};
    return narrow(name.data());
}

std::string game_code_of(std::string_view tag) {
    std::string primary;
    for (const char c : tag) {
        if (c == '-' || c == '_')
            break;
        primary.push_back(static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c));
    }
    if (primary == "fr")
        return "fr";
    if (primary == "en")
        return "us";
    if (primary == "de")
        return "ge";
    if (primary == "it")
        return "it";
    if (primary == "es")
        return "sp";
    if (primary == "ja")
        return "ja";
    if (primary == "ko")
        return "ko";
    if (primary == "zh")
        return "ch";
    return {};
}

std::vector<std::string> game_languages_in(const fs::path& game) {
    std::vector<std::string> found;
    const fs::path banks = game / L"Euro" / L"Bnk" / L"DataBase";
    for (const auto code : kGameCodes) {
        std::wstring name = L"DB_";
        for (const char c : code)
            name.push_back(static_cast<wchar_t>(std::towupper(c)));
        name += L".bnk";
        if (is_plain_file(banks / name))
            found.emplace_back(code);
    }
    return found;
}

std::string default_game_language(std::span<const std::string> preferred,
                                  std::string_view display,
                                  std::span<const std::string> available) {
    const auto held = [&](std::string_view code) {
        return !code.empty() && std::find(available.begin(), available.end(),
                                          code) != available.end();
    };
    for (const auto& tag : preferred) {
        if (const auto code = game_code_of(tag); held(code))
            return code;
    }
    if (const auto code = game_code_of(display); held(code))
        return code;
    if (held("us") || available.empty())
        return "us";
    return available.front();
}

std::optional<Screen> screen_of_window(void* window) {
    const HMONITOR monitor =
        window != nullptr
            ? MonitorFromWindow(static_cast<HWND>(window),
                                MONITOR_DEFAULTTOPRIMARY)
            : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (monitor == nullptr || !GetMonitorInfoW(monitor, &info))
        return std::nullopt;
    Screen screen;
    screen.device = info.szDevice;
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (!EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode))
        return std::nullopt;
    screen.desktop = {mode.dmPelsWidth, mode.dmPelsHeight,
                      mode.dmDisplayFrequency};
    for (DWORD index = 0; index < 4096; ++index) {
        DEVMODEW listed{};
        listed.dmSize = sizeof(listed);
        if (!EnumDisplaySettingsW(info.szDevice, index, &listed))
            break;
        if (listed.dmBitsPerPel == 32)
            screen.modes.push_back({listed.dmPelsWidth, listed.dmPelsHeight,
                                    listed.dmDisplayFrequency});
    }
    return screen;
}

bool admitted_size(unsigned width, unsigned height) {
    return width >= kMinScreenWidth && width <= kMaxScreenWidth &&
           height >= kMinScreenHeight && height <= kMaxScreenHeight;
}

std::vector<ScreenMode> usable_modes(std::span<const ScreenMode> modes,
                                     const ScreenMode& desktop) {
    std::vector<ScreenMode> usable;
    for (const auto& mode : modes) {
        const unsigned gap = mode.refresh_hz > desktop.refresh_hz
                                 ? mode.refresh_hz - desktop.refresh_hz
                                 : desktop.refresh_hz - mode.refresh_hz;
        if (gap > 1 || mode.width > desktop.width ||
            mode.height > desktop.height ||
            !admitted_size(mode.width, mode.height))
            continue;
        const bool listed =
            std::any_of(usable.begin(), usable.end(), [&](const auto& seen) {
                return seen.width == mode.width && seen.height == mode.height;
            });
        if (!listed)
            usable.push_back({mode.width, mode.height, desktop.refresh_hz});
    }
    std::sort(usable.begin(), usable.end(),
              [](const ScreenMode& a, const ScreenMode& b) {
                  const auto area_a = std::uint64_t{a.width} * a.height;
                  const auto area_b = std::uint64_t{b.width} * b.height;
                  return area_a != area_b ? area_a > area_b : a.width > b.width;
              });
    return usable;
}

std::optional<ScreenMode> screen_size_of(const ScreenMode& desktop,
                                         std::span<const ScreenMode> usable) {
    if (admitted_size(desktop.width, desktop.height))
        return desktop;
    if (!usable.empty())
        return usable.front();
    return std::nullopt;
}

} // namespace tdur::launcher
