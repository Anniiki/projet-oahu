#pragma once

// Standalone settings policy over a supplied Memory interface.
// The tests use synthetic data. See docs/evidence/retail_video_defaults.md.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace tdur::mod::retail_settings {

// Default language of the configuration object (0x01140360 + 0x24), chosen
// from the Windows region by 0x0098E6A0 and copied into an empty player
// language by 0x00898B40.
inline constexpr std::uint32_t DefaultLanguageVa = 0x01140384;

// Fixed scalars of the audited image. Read fills exactly `size` bytes or
// fails; Write writes exactly `size` bytes or fails, never partly on purpose.
class Memory {
  public:
    virtual ~Memory() = default;
    virtual bool Read(std::uint32_t va, void* output,
                      std::size_t size) noexcept = 0;
    virtual bool Write(std::uint32_t va, const void* input,
                       std::size_t size) noexcept = 0;
};

// A language code as the game compares it: two lowercase letters and NUL.
using LanguageCode = std::array<char, 3>;

// Codes of the game's table (docs/evidence/vmf_menu_finalizers.md): us, gb,
// fr, it, ge, sp, ja, ko, ch, ru, po.
[[nodiscard]] bool KnownLanguageCode(const LanguageCode& code) noexcept;
// Codes the launcher may ask: those with a text bank DB_<code>.bnk in the
// PC copies (CH, FR, GE, IT, JA, KO, SP, US); never gb, ru or po.
[[nodiscard]] bool RequestableLanguage(const LanguageCode& code) noexcept;

// TDUR_APPLY_LANGUAGE: absent (length 0 with ERROR_ENVVAR_NOT_FOUND) asks
// nothing; one of the requestable codes asks it; anything else is invalid.
enum class Setting : std::uint8_t { absent, present, invalid };
[[nodiscard]] Setting ParseLanguageSetting(const wchar_t* value, DWORD length,
                                           DWORD last_error,
                                           LanguageCode& code) noexcept;

enum class Outcome : std::uint8_t {
    applied,           // written and read back
    already,           // the value was already the requested one
    unreadable,        // the value before could not be read
    refused_before,    // the value before is not one the game can hold
    failed_restored,   // the write failed; the value before is back
    failed_incomplete, // the write failed and the restoration too
};
[[nodiscard]] const char* OutcomeName(Outcome) noexcept;

struct LanguageResult {
    Outcome outcome = Outcome::unreadable;
    LanguageCode before{};
};

// Safety net of the language: writes the three bytes of `code` to the
// default language when it holds another known code. `code` must be
// requestable (checked again here).
[[nodiscard]] LanguageResult
ApplyDefaultLanguage(Memory& memory, const LanguageCode& code) noexcept;

// "fr", or "?" for a code that is not two lowercase letters and NUL.
[[nodiscard]] std::string_view LanguageText(const LanguageCode& code) noexcept;

// --- graphics preferences ----------------------------------------------

// The three preferences of LocalPlayerData + 0x15D18, 0x15D1C, 0x15D20
// (docs/evidence/retail_video_defaults.md): antialiasing (32 bits, 0 none,
// 1 for 2x, 2 for 4x as the INI callbacks map them), HDR (one byte) and
// quality (32 bits, 0 to 2, setter 0x00993B50). Nine bytes in all.
inline constexpr std::uint32_t PrefAntialiasVa = 0x01161E7C;
inline constexpr std::uint32_t PrefHdrVa = 0x01161E80;
inline constexpr std::uint32_t PrefQualityVa = 0x01161E84;

// The brightness of the profile, LocalPlayerData + 0x58, a float
// read right after the profile load by 0x00898FE9, bounded to [0, 1], times
// ten and passed to the device object 0x00FAC8D0 (the probable LUMINOSITE of
// OPTIONS > VIDEO: the consumer 0x00509E70 is in the encrypted area and is
// not read). Never written unless a level is asked.
inline constexpr std::uint32_t LocalPlayerDataVa = 0x0114C164;
inline constexpr std::uint32_t BrightnessVa = 0x0114C1BC;
inline constexpr std::int32_t KeepBrightness = -1;

struct GraphicsValues {
    std::int32_t antialias{};
    std::uint8_t hdri{};
    std::int32_t quality{};
    // 0 to 10 (tenths of the profile's float), or KeepBrightness.
    std::int32_t brightness = KeepBrightness;
    friend bool operator==(const GraphicsValues&,
                           const GraphicsValues&) = default;
};
[[nodiscard]] bool ValidGraphics(const GraphicsValues& values) noexcept;

// TDUR_APPLY_GRAPHICS: "aa<n>,hdri<n>,q<n>", the exact values to write
// (antialiasing 0 to 2, HDRI 0 or 1, quality 0 to 2), optionally followed
// by ",b<n>", the brightness level 0 to 10; absent asks nothing;
// anything else is invalid.
[[nodiscard]] Setting ParseGraphicsSetting(const wchar_t* value, DWORD length,
                                           DWORD last_error,
                                           GraphicsValues& values) noexcept;

struct GraphicsResult {
    Outcome outcome = Outcome::unreadable;
    GraphicsValues before{};
};

// Writes the nine bytes when the preferences differ from `values`, higher
// or lower; nothing when they are already equal. The brightness is not one
// of them (ApplyProfileGraphics writes it). The values before must be
// within the ranges the game uses, otherwise nothing is written. Each field
// is read back; on failure the three values before are written back.
[[nodiscard]] GraphicsResult
ApplyGraphics(Memory& memory, const GraphicsValues& values) noexcept;

// "aa2,hdri1,q2", with ",b<n>" when a brightness is asked (the values of
// the field may be outside the ranges).
[[nodiscard]] std::string_view
FormatGraphics(const GraphicsValues& values,
               std::array<char, 48>& buffer) noexcept;

// The values written at startup: those of TDUR_APPLY_GRAPHICS when it is
// set (`asked`), otherwise the maximum policy of TDUR_RETAIL_MAX_GRAPHICS:
// the antialiasing and HDRI requests of the INI and quality 2.
[[nodiscard]] GraphicsValues StartupGraphics(const GraphicsValues* asked,
                                             std::int32_t ini_antialias,
                                             std::uint8_t ini_hdri) noexcept;

// The first entry into free ride (game mode 1) of the session: one read of
// the mode every `period` presented frames until then; once it was seen,
// the gate closes for the session, so that a choice made afterwards in the
// game's menu is never overwritten. Callers serialize one instance.
class FreeRideGate {
  public:
    static constexpr std::uint32_t period = 30;
    static constexpr std::uint32_t free_ride = 1;
    // At each presented frame: true when the mode must be read now.
    [[nodiscard]] bool Tick() noexcept;
    // The result of that read: true when the preferences must be written
    // now (the first readable mode 1). The gate then stays open until
    // Close, which the caller makes after its single attempt.
    [[nodiscard]] bool Observe(bool readable, std::uint32_t mode) noexcept;
    void Close() noexcept { closed_ = true; }
    [[nodiscard]] bool closed() const noexcept { return closed_; }
    [[nodiscard]] std::uint64_t reads() const noexcept { return reads_; }

  private:
    std::uint32_t frames_{};
    std::uint64_t reads_{};
    bool closed_{};
};

// --- graphics applied to the profile and to the renderer --------------
// Synthetic policy for the requested graphics values, including profiles.
// A trial showed that writing the preferences at the
// first free ride leaves the renderer's antialiasing and HDR at 0 until the
// game exits: the preferences must be right before the game applies them.

// Right after the profile load 0x00898EF0 filled LocalPlayerData (return of
// its call 0x00897D50, at 0x00898F6B), before the game reads the brightness
// (0x00898FE9) and passes the quality to its setter 0x00993B50
// (0x0089902D): the three preferences and, when asked, the brightness.
// `player_data` is EDI there; only the global LocalPlayerData is changed.
struct ProfileGraphicsResult {
    bool global = false; // player_data == LocalPlayerDataVa
    GraphicsResult prefs;
    bool brightness_asked = false;
    Outcome brightness = Outcome::already;
    float brightness_before = 0.0f;
};
[[nodiscard]] ProfileGraphicsResult
ApplyProfileGraphics(Memory& memory, std::uint32_t player_data,
                     const GraphicsValues& values) noexcept;

// The renderer's apply 0x00995140 (EAX height, EDX width; stack: renderer,
// refresh, antialiasing index, HDR byte; ret 10h). Its two fallback calls
// of 0x0074DCA0 (returns 0x0074DDD5 and 0x0074DDF2, antialiasing and HDR
// 0 after a failure) are never changed.
inline constexpr std::uint32_t RendererApplyVa = 0x00995140;
inline constexpr std::uint32_t FallbackReturnVa = 0x0074DDD5;
inline constexpr std::uint32_t FallbackSmallReturnVa = 0x0074DDF2;
enum class RendererCall : std::uint8_t {
    closed,   // after the first free ride, or nothing asked: untouched
    fallback, // a fallback call of 0x0074DCA0: untouched
    same,     // the call already asks the launcher's values
    rewrite,  // antialiasing and HDR replaced by the launcher's
};
[[nodiscard]] RendererCall
DecideRendererCall(bool open, std::uint32_t return_address,
                   std::int32_t antialias, std::uint8_t hdr,
                   const GraphicsValues& values) noexcept;
[[nodiscard]] const char* RendererCallName(RendererCall) noexcept;

} // namespace tdur::mod::retail_settings
