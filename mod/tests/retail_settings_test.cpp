// Settings applied by the mod, on a synthetic memory. No game image,
// no device: every rule of the core runs on fake pages with failures
// injected where a write or a read back can fail.
#include "tdur/mod/retail_settings.hpp"

#include <array>
#include <cstring>
#include <iostream>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace {
namespace rs = tdur::mod::retail_settings;
int failures = 0;
void check(bool condition, const char* what, int line) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL line " << line << ": " << what << '\n';
    }
}
#define CHECK(x) check((x), #x, __LINE__)

// Byte pages of the audited image, with failures that can be injected.
class FakeMemory final : public rs::Memory {
  public:
    std::map<std::uint32_t, std::uint8_t> bytes;
    bool readable = true;
    int writes_before_failure = -1; // -1: never fails
    bool write_garbles = false;     // the write lands but reads back wrong
    std::vector<std::pair<std::uint32_t, std::size_t>> writes;

    bool Read(std::uint32_t va, void* output,
              std::size_t size) noexcept override {
        if (!readable)
            return false;
        auto* out = static_cast<std::uint8_t*>(output);
        for (std::size_t i = 0; i < size; ++i) {
            const auto found = bytes.find(va + static_cast<std::uint32_t>(i));
            if (found == bytes.end())
                return false;
            out[i] = found->second;
        }
        return true;
    }
    bool Write(std::uint32_t va, const void* input,
               std::size_t size) noexcept override {
        if (writes_before_failure == 0)
            return false;
        if (writes_before_failure > 0)
            --writes_before_failure;
        writes.emplace_back(va, size);
        const auto* in = static_cast<const std::uint8_t*>(input);
        for (std::size_t i = 0; i < size; ++i)
            bytes[va + static_cast<std::uint32_t>(i)] =
                write_garbles ? std::uint8_t{'#'} : in[i];
        return true;
    }
    void Put(std::uint32_t va, std::string_view text, std::size_t size) {
        for (std::size_t i = 0; i < size; ++i)
            bytes[va + static_cast<std::uint32_t>(i)] =
                i < text.size() ? static_cast<std::uint8_t>(text[i]) : 0;
    }
    std::string Text(std::uint32_t va, std::size_t size) {
        std::string text;
        for (std::size_t i = 0; i < size; ++i)
            text +=
                static_cast<char>(bytes[va + static_cast<std::uint32_t>(i)]);
        return text;
    }
};

const rs::LanguageCode fr{'f', 'r', '\0'};
const rs::LanguageCode us{'u', 's', '\0'};

void language_codes() {
    CHECK(rs::KnownLanguageCode(us) && rs::KnownLanguageCode(fr));
    for (const char* code :
         {"gb", "it", "ge", "sp", "ja", "ko", "ch", "ru", "po"})
        CHECK(rs::KnownLanguageCode({code[0], code[1], '\0'}));
    CHECK(!rs::KnownLanguageCode({'d', 'e', '\0'}) &&
          !rs::KnownLanguageCode({'F', 'R', '\0'}) &&
          !rs::KnownLanguageCode({'f', 'r', 'x'}));
    // Requestable: a text bank in the PC copies; never gb, ru, po.
    for (const char* code : {"fr", "us", "ge", "it", "sp", "ja", "ko", "ch"})
        CHECK(rs::RequestableLanguage({code[0], code[1], '\0'}));
    for (const char* code : {"gb", "ru", "po", "de", "en", "es"})
        CHECK(!rs::RequestableLanguage({code[0], code[1], '\0'}));
    CHECK(rs::LanguageText(fr) == "fr" &&
          rs::LanguageText({'f', 'r', 'x'}) == "?" &&
          rs::LanguageText({'\0', '\0', '\0'}) == "?");
}

void language_setting() {
    rs::LanguageCode code{};
    CHECK(rs::ParseLanguageSetting(nullptr, 0, ERROR_ENVVAR_NOT_FOUND, code) ==
          rs::Setting::absent);
    CHECK(rs::ParseLanguageSetting(L"fr", 2, 0, code) == rs::Setting::present &&
          code == fr);
    CHECK(rs::ParseLanguageSetting(L"ko", 2, 0, code) == rs::Setting::present &&
          code == rs::LanguageCode({'k', 'o', '\0'}));
    for (const wchar_t* text : {L"FR", L"de", L"gb", L"ru", L"fra", L"f", L""})
        CHECK(rs::ParseLanguageSetting(
                  text, static_cast<DWORD>(std::wstring_view(text).size()), 0,
                  code) == rs::Setting::invalid);
    CHECK(rs::ParseLanguageSetting(nullptr, 0, ERROR_INVALID_DATA, code) ==
          rs::Setting::invalid);
    CHECK(rs::ParseLanguageSetting(L"fr", 3, 0, code) == rs::Setting::invalid);
}

void language_net() {
    // The game chose us from the Windows region: written fr, read back.
    FakeMemory memory;
    memory.Put(rs::DefaultLanguageVa, "us", 4);
    memory.bytes[rs::DefaultLanguageVa + 3] = 0x5A; // untouched neighbour
    auto result = rs::ApplyDefaultLanguage(memory, fr);
    CHECK(result.outcome == rs::Outcome::applied && result.before == us);
    CHECK(memory.Text(rs::DefaultLanguageVa, 3) == std::string("fr\0", 3));
    CHECK(memory.bytes[rs::DefaultLanguageVa + 3] == 0x5A);
    CHECK(memory.writes.size() == 1 && memory.writes[0].second == 3);
    // Already the requested code: nothing written.
    memory.writes.clear();
    result = rs::ApplyDefaultLanguage(memory, fr);
    CHECK(result.outcome == rs::Outcome::already && memory.writes.empty());
    // A value before that the game cannot hold is never overwritten.
    FakeMemory odd;
    odd.Put(rs::DefaultLanguageVa, "zz", 3);
    CHECK(rs::ApplyDefaultLanguage(odd, fr).outcome ==
              rs::Outcome::refused_before &&
          odd.writes.empty());
    FakeMemory garbage;
    garbage.Put(rs::DefaultLanguageVa, "u\x01", 3);
    CHECK(rs::ApplyDefaultLanguage(garbage, fr).outcome ==
              rs::Outcome::refused_before &&
          garbage.writes.empty());
    // Unreadable: nothing written.
    FakeMemory closed;
    closed.readable = false;
    CHECK(rs::ApplyDefaultLanguage(closed, fr).outcome ==
              rs::Outcome::unreadable &&
          closed.writes.empty());
    // A code the launcher may not ask is refused by the core too.
    FakeMemory fine;
    fine.Put(rs::DefaultLanguageVa, "us", 3);
    CHECK(rs::ApplyDefaultLanguage(fine, {'r', 'u', '\0'}).outcome ==
              rs::Outcome::refused_before &&
          fine.writes.empty());
    // The write fails: the value before is restored and read back.
    FakeMemory failing;
    failing.Put(rs::DefaultLanguageVa, "us", 3);
    failing.write_garbles = true;
    result = rs::ApplyDefaultLanguage(failing, fr);
    CHECK(result.outcome == rs::Outcome::failed_incomplete);
    FakeMemory refused;
    refused.Put(rs::DefaultLanguageVa, "us", 3);
    refused.writes_before_failure = 0;
    result = rs::ApplyDefaultLanguage(refused, fr);
    CHECK(result.outcome == rs::Outcome::failed_restored &&
          refused.Text(rs::DefaultLanguageVa, 3) == std::string("us\0", 3));
    // The first write lands garbled, the restoration succeeds.
    FakeMemory once;
    once.Put(rs::DefaultLanguageVa, "us", 3);
    once.writes_before_failure = 1;
    struct Garbling final : public rs::Memory {
        FakeMemory& inner;
        bool first = true;
        explicit Garbling(FakeMemory& memory) : inner(memory) {}
        bool Read(std::uint32_t va, void* output,
                  std::size_t size) noexcept override {
            return inner.Read(va, output, size);
        }
        bool Write(std::uint32_t va, const void* input,
                   std::size_t size) noexcept override {
            inner.write_garbles = first;
            first = false;
            inner.writes_before_failure = -1;
            return inner.Write(va, input, size);
        }
    } garbling(once);
    result = rs::ApplyDefaultLanguage(garbling, fr);
    CHECK(result.outcome == rs::Outcome::failed_restored &&
          once.Text(rs::DefaultLanguageVa, 3) == std::string("us\0", 3));
    CHECK(std::string_view(rs::OutcomeName(rs::Outcome::applied)) ==
              "applied" &&
          std::string_view(rs::OutcomeName(rs::Outcome::failed_incomplete)) ==
              "failed-incomplete");
}

// --- graphics preferences ----------------------------------------------

// Values in a call, never in braces: CHECK is a macro.
rs::GraphicsValues G(std::int32_t antialias, std::uint8_t hdri,
                     std::int32_t quality) {
    return {antialias, hdri, quality};
}

void PutGraphics(FakeMemory& memory, const rs::GraphicsValues& values) {
    for (std::size_t i = 0; i < 4; ++i) {
        memory.bytes[rs::PrefAntialiasVa + static_cast<std::uint32_t>(i)] =
            static_cast<std::uint8_t>(
                static_cast<std::uint32_t>(values.antialias) >> (8 * i));
        memory.bytes[rs::PrefQualityVa + static_cast<std::uint32_t>(i)] =
            static_cast<std::uint8_t>(
                static_cast<std::uint32_t>(values.quality) >> (8 * i));
    }
    memory.bytes[rs::PrefHdrVa] = values.hdri;
    // Neighbours of the HDR byte, never written.
    for (std::uint32_t i = 1; i < 4; ++i)
        memory.bytes[rs::PrefHdrVa + i] = 0xA5;
}

rs::GraphicsValues GetGraphics(FakeMemory& memory) {
    rs::GraphicsValues values{};
    CHECK(memory.Read(rs::PrefAntialiasVa, &values.antialias, 4) &&
          memory.Read(rs::PrefHdrVa, &values.hdri, 1) &&
          memory.Read(rs::PrefQualityVa, &values.quality, 4));
    return values;
}

void graphics_setting() {
    rs::GraphicsValues values{};
    CHECK(rs::ParseGraphicsSetting(nullptr, 0, ERROR_ENVVAR_NOT_FOUND,
                                   values) == rs::Setting::absent);
    CHECK(rs::ParseGraphicsSetting(L"aa2,hdri1,q2", 12, 0, values) ==
              rs::Setting::present &&
          values == G(2, 1, 2));
    CHECK(rs::ParseGraphicsSetting(L"aa0,hdri0,q0", 12, 0, values) ==
              rs::Setting::present &&
          values == G(0, 0, 0));
    for (const wchar_t* text :
         {L"aa3,hdri1,q2", L"aa2,hdri2,q2", L"aa2,hdri1,q3", L"aa2,hdri1",
          L"aa2,hdri1,q2,", L"AA2,HDRI1,Q2", L"aa2;hdri1;q2", L"aa-1,hdri1,q2",
          L"hdri1,aa2,q2", L"", L"aa2, hdri1,q2"})
        CHECK(rs::ParseGraphicsSetting(
                  text, static_cast<DWORD>(std::wstring_view(text).size()), 0,
                  values) == rs::Setting::invalid);
    CHECK(rs::ParseGraphicsSetting(nullptr, 0, ERROR_INVALID_DATA, values) ==
          rs::Setting::invalid);
    std::array<char, 48> buffer{};
    CHECK(rs::FormatGraphics({2, 1, 2}, buffer) == "aa2,hdri1,q2");
    CHECK(rs::FormatGraphics({-1, 7, 9}, buffer) == "aa-1,hdri7,q9");
    // At startup the asked values win over the maximum; without them, the
    // INI requests and quality 2.
    const rs::GraphicsValues lower{0, 0, 2};
    CHECK(rs::StartupGraphics(&lower, 2, 1) == lower);
    CHECK(rs::StartupGraphics(nullptr, 2, 1) == G(2, 1, 2));
    CHECK(rs::StartupGraphics(nullptr, 1, 0) == G(1, 0, 2));
}

void graphics_write() {
    // A fresh profile after the profile clear: AA 0, HDR 0, quality 2.
    FakeMemory memory;
    PutGraphics(memory, {0, 0, 2});
    auto result = rs::ApplyGraphics(memory, {2, 1, 2});
    CHECK(result.outcome == rs::Outcome::applied &&
          result.before == G(0, 0, 2));
    CHECK(GetGraphics(memory) == G(2, 1, 2));
    CHECK(memory.bytes[rs::PrefHdrVa + 1] == 0xA5 &&
          memory.bytes[rs::PrefHdrVa + 3] == 0xA5);
    // Already the requested values: nothing written.
    memory.writes.clear();
    result = rs::ApplyGraphics(memory, {2, 1, 2});
    CHECK(result.outcome == rs::Outcome::already && memory.writes.empty());
    // Lower values are written too (4x to none, HDRI to 0).
    result = rs::ApplyGraphics(memory, {0, 0, 2});
    CHECK(result.outcome == rs::Outcome::applied &&
          GetGraphics(memory) == G(0, 0, 2));
    // Values before outside the game's ranges are never overwritten.
    FakeMemory odd;
    PutGraphics(odd, {5, 0, 2});
    CHECK(rs::ApplyGraphics(odd, {2, 1, 2}).outcome ==
              rs::Outcome::refused_before &&
          odd.writes.empty());
    FakeMemory odd_hdr;
    PutGraphics(odd_hdr, {0, 3, 2});
    CHECK(rs::ApplyGraphics(odd_hdr, {2, 1, 2}).outcome ==
          rs::Outcome::refused_before);
    // Asked values outside the ranges are refused by the core too.
    FakeMemory fine;
    PutGraphics(fine, {0, 0, 2});
    CHECK(rs::ApplyGraphics(fine, {3, 1, 2}).outcome ==
              rs::Outcome::refused_before &&
          fine.writes.empty());
    FakeMemory closed;
    closed.readable = false;
    CHECK(rs::ApplyGraphics(closed, {2, 1, 2}).outcome ==
              rs::Outcome::unreadable &&
          closed.writes.empty());
    // The second field fails: the three values before are written back.
    FakeMemory partial;
    PutGraphics(partial, {0, 0, 2});
    partial.writes_before_failure = 1;
    struct Partial final : public rs::Memory {
        FakeMemory& inner;
        int calls = 0;
        explicit Partial(FakeMemory& memory) : inner(memory) {}
        bool Read(std::uint32_t va, void* output,
                  std::size_t size) noexcept override {
            return inner.Read(va, output, size);
        }
        bool Write(std::uint32_t va, const void* input,
                   std::size_t size) noexcept override {
            ++calls;
            if (calls == 2)
                return false; // the HDR byte of the first attempt
            inner.writes_before_failure = -1;
            return inner.Write(va, input, size);
        }
    } failing(partial);
    result = rs::ApplyGraphics(failing, {2, 1, 2});
    CHECK(result.outcome == rs::Outcome::failed_restored &&
          GetGraphics(partial) == G(0, 0, 2));
    // Every write garbles: the values before cannot come back.
    FakeMemory garbled;
    PutGraphics(garbled, {0, 0, 2});
    garbled.write_garbles = true;
    CHECK(rs::ApplyGraphics(garbled, {2, 1, 2}).outcome ==
          rs::Outcome::failed_incomplete);
}

// Simulated session: menus, character choice and intro, then the first
// free ride, then the map and free ride again. One read every 30 frames,
// one attempt at the first free ride, nothing afterwards.
void free_ride_gate() {
    rs::FreeRideGate gate;
    struct Segment {
        std::uint32_t mode;
        std::uint32_t frames;
        bool readable;
    };
    const Segment session[] = {{24, 400, true}, {26, 300, true},
                               {0, 45, false},  {1, 100, true},
                               {2, 200, true},  {1, 600, true}};
    std::uint32_t attempts = 0, reads = 0, frame = 0, first_free = 0;
    for (const auto& segment : session)
        for (std::uint32_t i = 0; i < segment.frames; ++i) {
            ++frame;
            if (!gate.Tick())
                continue;
            ++reads;
            if (gate.Observe(segment.readable, segment.mode)) {
                ++attempts;
                first_free = frame;
                gate.Close();
            }
        }
    CHECK(attempts == 1);
    // Free ride starts at frame 746; the next read is at frame 750.
    CHECK(first_free == 750);
    CHECK(reads == 25 && gate.reads() == 25 && gate.closed());
    // Closed: no read, no attempt, whatever the mode.
    for (int i = 0; i < 300; ++i)
        CHECK(!gate.Tick() && !gate.Observe(true, 1));
    // Never mode 1: reads go on, nothing is attempted.
    rs::FreeRideGate menus;
    for (int i = 0; i < 3000; ++i)
        if (menus.Tick())
            CHECK(!menus.Observe(true, 24) && !menus.Observe(false, 1));
    CHECK(menus.reads() == 100 && !menus.closed());
}

// --- graphics applied to the profile and to the renderer --------------

rs::GraphicsValues GB(std::int32_t antialias, std::uint8_t hdri,
                      std::int32_t quality, std::int32_t brightness) {
    return {antialias, hdri, quality, brightness};
}

void PutFloat(FakeMemory& memory, std::uint32_t va, float value) {
    std::uint8_t bytes[4]{};
    std::memcpy(bytes, &value, 4);
    for (std::uint32_t i = 0; i < 4; ++i)
        memory.bytes[va + i] = bytes[i];
}

float GetFloat(FakeMemory& memory, std::uint32_t va) {
    float value = -9.0f;
    CHECK(memory.Read(va, &value, 4));
    return value;
}

void brightness_setting() {
    rs::GraphicsValues values{};
    CHECK(rs::ParseGraphicsSetting(L"aa2,hdri1,q2,b10", 16, 0, values) ==
              rs::Setting::present &&
          values == GB(2, 1, 2, 10));
    CHECK(rs::ParseGraphicsSetting(L"aa2,hdri1,q1,b0", 15, 0, values) ==
              rs::Setting::present &&
          values == GB(2, 1, 1, 0));
    CHECK(rs::ParseGraphicsSetting(L"aa2,hdri1,q2,b7", 15, 0, values) ==
              rs::Setting::present &&
          values == GB(2, 1, 2, 7));
    // Without ",b<n>": the brightness is kept.
    CHECK(rs::ParseGraphicsSetting(L"aa2,hdri1,q2", 12, 0, values) ==
              rs::Setting::present &&
          values.brightness == rs::KeepBrightness);
    for (const wchar_t* text :
         {L"aa2,hdri1,q2,b11", L"aa2,hdri1,q2,b", L"aa2,hdri1,q2,b-1",
          L"aa2,hdri1,q2,b01", L"aa2,hdri1,q2,B5", L"aa2,hdri1,q2,b5,",
          L"aa2,hdri1,q2,x5", L"aa2,hdri1,q2b5"})
        CHECK(rs::ParseGraphicsSetting(
                  text, static_cast<DWORD>(std::wstring_view(text).size()), 0,
                  values) == rs::Setting::invalid);
    std::array<char, 48> buffer{};
    CHECK(rs::FormatGraphics(GB(2, 1, 2, 10), buffer) == "aa2,hdri1,q2,b10");
    CHECK(rs::ValidGraphics(GB(2, 1, 2, 0)) &&
          rs::ValidGraphics(GB(2, 1, 2, 10)) &&
          !rs::ValidGraphics(GB(2, 1, 2, 11)) &&
          !rs::ValidGraphics(GB(2, 1, 2, -2)));
    // The startup write never carries the brightness.
    const auto asked = GB(1, 0, 1, 6);
    CHECK(rs::StartupGraphics(&asked, 2, 1) == G(1, 0, 1));
}

void profile_graphics() {
    // A saved profile with antialiasing off, HDR off, detail 1
    // and a brightness of 0.5.
    FakeMemory memory;
    PutGraphics(memory, {0, 0, 1});
    PutFloat(memory, rs::BrightnessVa, 0.5f);
    auto result =
        rs::ApplyProfileGraphics(memory, rs::LocalPlayerDataVa, G(2, 1, 2));
    CHECK(result.global && result.prefs.outcome == rs::Outcome::applied &&
          result.prefs.before == G(0, 0, 1) && !result.brightness_asked);
    CHECK(GetGraphics(memory) == G(2, 1, 2) &&
          GetFloat(memory, rs::BrightnessVa) == 0.5f);
    // The brightness asked is written as tenths.
    result =
        rs::ApplyProfileGraphics(memory, rs::LocalPlayerDataVa, GB(2, 1, 2, 7));
    CHECK(result.prefs.outcome == rs::Outcome::already &&
          result.brightness_asked &&
          result.brightness == rs::Outcome::applied &&
          result.brightness_before == 0.5f &&
          GetFloat(memory, rs::BrightnessVa) == 0.7f);
    result =
        rs::ApplyProfileGraphics(memory, rs::LocalPlayerDataVa, GB(2, 1, 2, 7));
    CHECK(result.brightness == rs::Outcome::already);
    // A lower choice of the launcher is written too.
    result =
        rs::ApplyProfileGraphics(memory, rs::LocalPlayerDataVa, GB(1, 0, 0, 0));
    CHECK(result.prefs.outcome == rs::Outcome::applied &&
          GetGraphics(memory) == G(1, 0, 0) &&
          GetFloat(memory, rs::BrightnessVa) == 0.0f);
    // Another player's data: nothing read nor written.
    FakeMemory other;
    PutGraphics(other, {0, 0, 1});
    result = rs::ApplyProfileGraphics(other, rs::LocalPlayerDataVa + 0x2E0,
                                      G(2, 1, 2));
    CHECK(!result.global && other.writes.empty() &&
          GetGraphics(other) == G(0, 0, 1));
    // A brightness outside [0, 1] is never overwritten.
    FakeMemory odd;
    PutGraphics(odd, {0, 0, 1});
    PutFloat(odd, rs::BrightnessVa, 3.0f);
    result =
        rs::ApplyProfileGraphics(odd, rs::LocalPlayerDataVa, GB(2, 1, 2, 5));
    CHECK(result.prefs.outcome == rs::Outcome::applied &&
          result.brightness == rs::Outcome::refused_before &&
          GetFloat(odd, rs::BrightnessVa) == 3.0f);
    // The brightness write garbles: refused and reported.
    FakeMemory garbled;
    PutGraphics(garbled, {2, 1, 2});
    PutFloat(garbled, rs::BrightnessVa, 0.5f);
    garbled.write_garbles = true;
    result = rs::ApplyProfileGraphics(garbled, rs::LocalPlayerDataVa,
                                      GB(2, 1, 2, 9));
    CHECK(result.prefs.outcome == rs::Outcome::already &&
          result.brightness == rs::Outcome::failed_incomplete);
    // Unreadable brightness.
    FakeMemory missing;
    PutGraphics(missing, {0, 0, 1});
    result = rs::ApplyProfileGraphics(missing, rs::LocalPlayerDataVa,
                                      GB(2, 1, 2, 5));
    CHECK(result.prefs.outcome == rs::Outcome::applied &&
          result.brightness == rs::Outcome::unreadable);
}

void renderer_calls() {
    const auto asked = G(2, 1, 2);
    // The profile's values on their way to the renderer: replaced.
    CHECK(rs::DecideRendererCall(true, 0x006C70C5, 0, 0, asked) ==
          rs::RendererCall::rewrite);
    CHECK(rs::DecideRendererCall(true, 0x0074DDAD, 2, 0, asked) ==
          rs::RendererCall::rewrite);
    // Already the launcher's (any non-zero HDR byte is on).
    CHECK(rs::DecideRendererCall(true, 0x0074DDAD, 2, 1, asked) ==
          rs::RendererCall::same);
    CHECK(rs::DecideRendererCall(true, 0x0074DDAD, 2, 0x55, asked) ==
          rs::RendererCall::same);
    // The two fallbacks of 0x0074DCA0 are never touched.
    CHECK(rs::DecideRendererCall(true, rs::FallbackReturnVa, 0, 0, asked) ==
          rs::RendererCall::fallback);
    CHECK(rs::DecideRendererCall(true, rs::FallbackSmallReturnVa, 0, 0,
                                 asked) == rs::RendererCall::fallback);
    // After the first free ride, or with invalid values: closed.
    CHECK(rs::DecideRendererCall(false, 0x006C70C5, 0, 0, asked) ==
          rs::RendererCall::closed);
    CHECK(rs::DecideRendererCall(true, 0x006C70C5, 0, 0, G(3, 1, 2)) ==
          rs::RendererCall::closed);
    // A lower launcher choice is given too.
    CHECK(rs::DecideRendererCall(true, 0x006C70C5, 2, 1, G(0, 0, 2)) ==
          rs::RendererCall::rewrite);
    CHECK(std::string_view(rs::RendererCallName(rs::RendererCall::rewrite)) ==
          "rewrite");
}

} // namespace

int main() {
    language_codes();
    language_setting();
    language_net();
    graphics_setting();
    graphics_write();
    free_ride_gate();
    brightness_setting();
    profile_graphics();
    renderer_calls();
    if (failures)
        std::cerr << failures << " failure(s)\n";
    else
        std::cout << "retail settings checks passed\n";
    return failures ? 1 : 0;
}
