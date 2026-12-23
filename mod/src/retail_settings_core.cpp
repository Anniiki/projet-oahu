#include "tdur/mod/retail_settings.hpp"

#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <initializer_list>

namespace tdur::mod::retail_settings {
namespace {

bool TwoLetters(const LanguageCode& code) noexcept {
    return code[0] >= 'a' && code[0] <= 'z' && code[1] >= 'a' &&
           code[1] <= 'z' && code[2] == '\0';
}

bool InList(const LanguageCode& code,
            std::initializer_list<std::string_view> list) noexcept {
    if (!TwoLetters(code))
        return false;
    const std::string_view text(code.data(), 2);
    return std::find(list.begin(), list.end(), text) != list.end();
}

} // namespace

bool KnownLanguageCode(const LanguageCode& code) noexcept {
    return InList(code, {"us", "gb", "fr", "it", "ge", "sp", "ja", "ko", "ch",
                         "ru", "po"});
}

bool RequestableLanguage(const LanguageCode& code) noexcept {
    return InList(code, {"fr", "us", "ge", "it", "sp", "ja", "ko", "ch"});
}

Setting ParseLanguageSetting(const wchar_t* value, DWORD length,
                             DWORD last_error, LanguageCode& code) noexcept {
    if (length == 0)
        return last_error == ERROR_ENVVAR_NOT_FOUND ? Setting::absent
                                                    : Setting::invalid;
    if (!value || length != 2 || std::wcslen(value) != 2)
        return Setting::invalid;
    LanguageCode parsed{};
    for (std::size_t i = 0; i < 2; ++i) {
        if (value[i] < L'a' || value[i] > L'z')
            return Setting::invalid;
        parsed[i] = static_cast<char>(value[i]);
    }
    if (!RequestableLanguage(parsed))
        return Setting::invalid;
    code = parsed;
    return Setting::present;
}

const char* OutcomeName(Outcome outcome) noexcept {
    switch (outcome) {
    case Outcome::applied:
        return "applied";
    case Outcome::already:
        return "already";
    case Outcome::unreadable:
        return "unreadable";
    case Outcome::refused_before:
        return "refused-before";
    case Outcome::failed_restored:
        return "failed-restored";
    case Outcome::failed_incomplete:
        return "failed-incomplete";
    }
    return "unknown";
}

LanguageResult ApplyDefaultLanguage(Memory& memory,
                                    const LanguageCode& code) noexcept {
    LanguageResult result;
    if (!RequestableLanguage(code)) {
        result.outcome = Outcome::refused_before;
        return result;
    }
    if (!memory.Read(DefaultLanguageVa, result.before.data(),
                     result.before.size())) {
        result.before = {};
        result.outcome = Outcome::unreadable;
        return result;
    }
    if (!KnownLanguageCode(result.before)) {
        result.outcome = Outcome::refused_before;
        return result;
    }
    if (result.before == code) {
        result.outcome = Outcome::already;
        return result;
    }
    LanguageCode after{};
    if (memory.Write(DefaultLanguageVa, code.data(), code.size()) &&
        memory.Read(DefaultLanguageVa, after.data(), after.size()) &&
        after == code) {
        result.outcome = Outcome::applied;
        return result;
    }
    // Failed: unchanged is as good as restored; otherwise the value before
    // is written back and read again.
    const auto holds = [&](const LanguageCode& expected) {
        LanguageCode now{};
        return memory.Read(DefaultLanguageVa, now.data(), now.size()) &&
               now == expected;
    };
    result.outcome =
        holds(result.before) ||
                (memory.Write(DefaultLanguageVa, result.before.data(),
                              result.before.size()) &&
                 holds(result.before))
            ? Outcome::failed_restored
            : Outcome::failed_incomplete;
    return result;
}

std::string_view LanguageText(const LanguageCode& code) noexcept {
    return TwoLetters(code) ? std::string_view(code.data(), 2)
                            : std::string_view("?");
}

// --- graphics preferences ----------------------------------------------

bool ValidGraphics(const GraphicsValues& values) noexcept {
    return values.antialias >= 0 && values.antialias <= 2 && values.hdri <= 1 &&
           values.quality >= 0 && values.quality <= 2 &&
           (values.brightness == KeepBrightness ||
            (values.brightness >= 0 && values.brightness <= 10));
}

namespace {

// One field "<name><digit>" at `text`; the digit must be within [0, top].
bool Field(std::wstring_view& text, std::wstring_view name, int top,
           int& value) noexcept {
    if (!text.starts_with(name) || text.size() < name.size() + 1)
        return false;
    const wchar_t digit = text[name.size()];
    if (digit < L'0' || digit > L'0' + top)
        return false;
    value = digit - L'0';
    text.remove_prefix(name.size() + 1);
    return true;
}

bool ReadGraphics(Memory& memory, GraphicsValues& values) noexcept {
    return memory.Read(PrefAntialiasVa, &values.antialias,
                       sizeof(values.antialias)) &&
           memory.Read(PrefHdrVa, &values.hdri, sizeof(values.hdri)) &&
           memory.Read(PrefQualityVa, &values.quality, sizeof(values.quality));
}

bool WriteGraphics(Memory& memory, const GraphicsValues& values) noexcept {
    // Every field is attempted, so that a restoration is as complete as it
    // can be.
    const bool antialias = memory.Write(PrefAntialiasVa, &values.antialias,
                                        sizeof(values.antialias));
    const bool hdri =
        memory.Write(PrefHdrVa, &values.hdri, sizeof(values.hdri));
    const bool quality =
        memory.Write(PrefQualityVa, &values.quality, sizeof(values.quality));
    return antialias && hdri && quality;
}

bool Holds(Memory& memory, const GraphicsValues& expected) noexcept {
    GraphicsValues now{};
    return ReadGraphics(memory, now) && now == expected;
}

// The three preferences of `values`, without the brightness.
GraphicsValues Prefs(const GraphicsValues& values) noexcept {
    return {values.antialias, values.hdri, values.quality};
}

} // namespace

Setting ParseGraphicsSetting(const wchar_t* value, DWORD length,
                             DWORD last_error,
                             GraphicsValues& values) noexcept {
    if (length == 0)
        return last_error == ERROR_ENVVAR_NOT_FOUND ? Setting::absent
                                                    : Setting::invalid;
    if (!value || length > 16 || std::wcslen(value) != length)
        return Setting::invalid;
    std::wstring_view text(value, length);
    const auto comma = [&text]() noexcept {
        if (!text.starts_with(L","))
            return false;
        text.remove_prefix(1);
        return true;
    };
    int antialias = 0, hdri = 0, quality = 0;
    if (!Field(text, L"aa", 2, antialias) || !comma() ||
        !Field(text, L"hdri", 1, hdri) || !comma() ||
        !Field(text, L"q", 2, quality))
        return Setting::invalid;
    // ",b<n>", the brightness level 0 to 10, optional.
    int brightness = KeepBrightness;
    if (!text.empty()) {
        if (!comma() || !text.starts_with(L"b"))
            return Setting::invalid;
        text.remove_prefix(1);
        if (text == L"10")
            brightness = 10;
        else if (text.size() == 1 && text[0] >= L'0' && text[0] <= L'9')
            brightness = text[0] - L'0';
        else
            return Setting::invalid;
    }
    values = {antialias, static_cast<std::uint8_t>(hdri), quality, brightness};
    return Setting::present;
}

GraphicsResult ApplyGraphics(Memory& memory,
                             const GraphicsValues& asked) noexcept {
    GraphicsResult result;
    if (!ValidGraphics(asked)) {
        result.outcome = Outcome::refused_before;
        return result;
    }
    const GraphicsValues values = Prefs(asked);
    if (!ValidGraphics(values)) {
        result.outcome = Outcome::refused_before;
        return result;
    }
    if (!ReadGraphics(memory, result.before)) {
        result.before = {};
        result.outcome = Outcome::unreadable;
        return result;
    }
    if (!ValidGraphics(result.before)) {
        result.outcome = Outcome::refused_before;
        return result;
    }
    if (result.before == values) {
        result.outcome = Outcome::already;
        return result;
    }
    if (WriteGraphics(memory, values) && Holds(memory, values)) {
        result.outcome = Outcome::applied;
        return result;
    }
    result.outcome =
        Holds(memory, result.before) || (WriteGraphics(memory, result.before) &&
                                         Holds(memory, result.before))
            ? Outcome::failed_restored
            : Outcome::failed_incomplete;
    return result;
}

std::string_view FormatGraphics(const GraphicsValues& values,
                                std::array<char, 48>& buffer) noexcept {
    const int length =
        values.brightness == KeepBrightness
            ? std::snprintf(buffer.data(), buffer.size(), "aa%ld,hdri%u,q%ld",
                            static_cast<long>(values.antialias),
                            static_cast<unsigned>(values.hdri),
                            static_cast<long>(values.quality))
            : std::snprintf(buffer.data(), buffer.size(),
                            "aa%ld,hdri%u,q%ld,b%ld",
                            static_cast<long>(values.antialias),
                            static_cast<unsigned>(values.hdri),
                            static_cast<long>(values.quality),
                            static_cast<long>(values.brightness));
    if (length < 0 || static_cast<std::size_t>(length) >= buffer.size())
        return "?";
    return std::string_view(buffer.data(), static_cast<std::size_t>(length));
}

GraphicsValues StartupGraphics(const GraphicsValues* asked,
                               std::int32_t ini_antialias,
                               std::uint8_t ini_hdri) noexcept {
    return asked ? Prefs(*asked) : GraphicsValues{ini_antialias, ini_hdri, 2};
}

bool FreeRideGate::Tick() noexcept {
    if (closed_)
        return false;
    if (++frames_ < period)
        return false;
    frames_ = 0;
    ++reads_;
    return true;
}

bool FreeRideGate::Observe(bool readable, std::uint32_t mode) noexcept {
    return !closed_ && readable && mode == free_ride;
}

// --- graphics applied to the profile and to the renderer --------------

ProfileGraphicsResult
ApplyProfileGraphics(Memory& memory, std::uint32_t player_data,
                     const GraphicsValues& values) noexcept {
    ProfileGraphicsResult result;
    result.global = player_data == LocalPlayerDataVa;
    if (!result.global || !ValidGraphics(values)) {
        result.prefs.outcome = Outcome::refused_before;
        return result;
    }
    result.prefs = ApplyGraphics(memory, values);
    if (values.brightness == KeepBrightness)
        return result;
    result.brightness_asked = true;
    float before = 0.0f;
    if (!memory.Read(BrightnessVa, &before, sizeof(before))) {
        result.brightness = Outcome::unreadable;
        return result;
    }
    result.brightness_before = before;
    // The game bounds it to [0, 1]; anything else (or not a number) is not
    // a value this rule knows, never overwritten.
    if (!(before >= 0.0f && before <= 1.0f)) {
        result.brightness = Outcome::refused_before;
        return result;
    }
    const float wanted = static_cast<float>(values.brightness) / 10.0f;
    if (before == wanted) {
        result.brightness = Outcome::already;
        return result;
    }
    float now = 0.0f;
    if (memory.Write(BrightnessVa, &wanted, sizeof(wanted)) &&
        memory.Read(BrightnessVa, &now, sizeof(now)) && now == wanted) {
        result.brightness = Outcome::applied;
        return result;
    }
    const bool restored =
        (memory.Read(BrightnessVa, &now, sizeof(now)) && now == before) ||
        (memory.Write(BrightnessVa, &before, sizeof(before)) &&
         memory.Read(BrightnessVa, &now, sizeof(now)) && now == before);
    result.brightness =
        restored ? Outcome::failed_restored : Outcome::failed_incomplete;
    return result;
}

RendererCall DecideRendererCall(bool open, std::uint32_t return_address,
                                std::int32_t antialias, std::uint8_t hdr,
                                const GraphicsValues& values) noexcept {
    if (!open || !ValidGraphics(values))
        return RendererCall::closed;
    if (return_address == FallbackReturnVa ||
        return_address == FallbackSmallReturnVa)
        return RendererCall::fallback;
    // 0x00995140 tests the byte against zero (setne): any non-zero is on.
    const bool hdr_on = hdr != 0;
    if (antialias == values.antialias && hdr_on == (values.hdri != 0))
        return RendererCall::same;
    return RendererCall::rewrite;
}

const char* RendererCallName(RendererCall call) noexcept {
    switch (call) {
    case RendererCall::closed:
        return "closed";
    case RendererCall::fallback:
        return "fallback";
    case RendererCall::same:
        return "same";
    case RendererCall::rewrite:
        return "rewrite";
    }
    return "unknown";
}

} // namespace tdur::mod::retail_settings
