#include "ui_window.hpp"

#include "tdur/launcher/command_line.hpp"
#include "tdur/launcher/game_folder.hpp"
#include "tdur/launcher/install_root.hpp"
#include "tdur/launcher/platform.hpp"
#include "tdur/launcher/player.hpp"
#include "tdur/launcher/presence_session.hpp"
#include "tdur/launcher/system_preferences.hpp"

#include <windows.h>

#include <objbase.h>

#include <d2d1.h>
#include <dwrite.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <xinput.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <exception>
#include <format>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace tdur::launcher {
namespace {

using Microsoft::WRL::ComPtr;

constexpr wchar_t kClassName[] = L"ProjetOahuLauncher";
constexpr wchar_t kTitle[] = L"Projet Oʻahu";
constexpr UINT kUpdateDownloading = WM_APP + 1;
constexpr UINT kUpdateDone = WM_APP + 2;
constexpr UINT kUpdateProgress = WM_APP + 3;
constexpr UINT kPlayerChecked = WM_APP + 4;
constexpr UINT kPrepared = WM_APP + 5;
constexpr UINT kUninstalled = WM_APP + 6;
// The search of the game folder on the disks ended.
constexpr UINT kGameFolderSearched = WM_APP + 8;
constexpr UINT_PTR kPadTimer = 1;
constexpr UINT_PTR kHealthTimer = 2;
constexpr UINT_PTR kRestartTimer = 3;
constexpr UINT_PTR kSessionTimer = 4;
constexpr UINT_PTR kTrialWatchTimer = 5; // a trial under way

// Discord application ID from the build settings.
// An empty value disables presence and leaves the option greyed out.
#if !defined(TDUR_DISCORD_APPLICATION_ID)
#define TDUR_DISCORD_APPLICATION_ID ""
#endif
constexpr std::string_view kDiscordApplicationId = TDUR_DISCORD_APPLICATION_ID;
constexpr std::string_view kDiscordCapability = "launcher-discord";

// Unix time in milliseconds.
std::uint64_t unix_ms_now() {
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const std::uint64_t ticks =
        (std::uint64_t{now.dwHighDateTime} << 32) | now.dwLowDateTime;
    return (ticks - 116444736000000000ull) / 10000;
}

constexpr float kRailWidth = 220.0f;
constexpr float kHelpWidth = 320.0f;
constexpr float kRowHeight = 58.0f;
constexpr float kRowGap = 6.0f;
constexpr float kPlayHeight = 84.0f;
constexpr float kTop = 104.0f;
constexpr float kBottom = 56.0f; // room for the hints
constexpr float kSpinnerWidth = 250.0f;
constexpr int kDefaultWidth = 1280;
constexpr int kDefaultHeight = 760;
constexpr int kMinimumWidth = 1100;
constexpr int kMinimumHeight = 620;

constexpr UINT32 kBackground = 0x0E141B;
constexpr UINT32 kRail = 0x121B24;
constexpr UINT32 kPanel = 0x172230;
constexpr UINT32 kFocusFill = 0x1E2C3C;
constexpr UINT32 kText = 0xE9EEF2;
constexpr UINT32 kDim = 0x93A3B3;
constexpr UINT32 kGreyed = 0x5C6B7A;
constexpr UINT32 kAccent = 0x2BB5A8;

constexpr Text kChecking{"Vérification de la copie du jeu.",
                         "Checking the game copy."};
constexpr Text kDirect2dUnavailable{
    "Direct2D n'est pas disponible : le lanceur ne peut pas afficher sa "
    "fenêtre.",
    "Direct2D is unavailable: the launcher cannot draw its window."};
constexpr Text kPlayerWithoutPlay{
    "Le mode joueur de cette version ne sait pas encore lancer le jeu depuis "
    "le lanceur.",
    "The player mode of this version cannot start the game from the launcher "
    "yet."};
constexpr Text kPlayerNotAnswering{
    "Le mode joueur ne répond pas ; il sera interrogé de nouveau à votre "
    "retour dans le lanceur.",
    "The player mode does not answer; it is asked again when you come back "
    "to the launcher."};
constexpr Text kPlayNotStarted{
    "Le mode joueur n'a pas démarré ; le détail est dans le journal du "
    "lanceur.",
    "The player mode did not start; details are in the launcher's log."};
constexpr Text kCopyToRedo{
    "La copie du jeu est à refaire : « Préparer le jeu » la refait, votre "
    "progression est gardée.",
    "The game copy must be made again: Prepare the game makes it again, your "
    "progress is kept."};
constexpr Text kPrepareCancelled{
    "Préparation annulée : « Préparer le jeu » la reprend.",
    "Preparation cancelled: Prepare the game starts it again."};
constexpr Text kProgressHelp{
    "Votre progression est le profil de Projet Oʻahu, dans le dossier joueur "
    "de l'installation. Vos sauvegardes d'origine, dans Documents, ne sont "
    "jamais touchées.",
    "Your progress is the profile of Projet Oʻahu, in the joueur folder of "
    "the installation. Your original saves, in Documents, are never "
    "touched."};
constexpr Text kFrozen{
    "Le jeu tourne : ce réglage revient à sa fermeture.",
    "The game is running: this setting comes back when it closes."};
constexpr Text kSessionStillRunning{
    "Une session de jeu se termine encore : Jouer revient à sa fin.",
    "A game session is still ending: Play comes back at its end."};
constexpr Text kHints{
    "A ou Entrée : choisir    B ou Échap : retour    LB/RB ou Tab : pages    "
    "Start : jouer",
    "A or Enter: select    B or Esc: back    LB/RB or Tab: pages    Start: "
    "play"};

enum class HitKind { page, row, previous_choice, next_choice };

struct HitBox {
    D2D1_RECT_F rect;
    HitKind kind;
    std::size_t index;
};

// The user's languages in their order: Windows' preferred languages (the
// language of applications), then the display language. With Windows in
// English and applications in French, French comes first.
std::vector<std::string> user_languages() {
    auto languages = preferred_languages();
    if (auto display = display_language(); !display.empty())
        languages.push_back(std::move(display));
    return languages;
}

bool contains(const D2D1_RECT_F& rect, float x, float y) {
    return x >= rect.left && x < rect.right && y >= rect.top && y < rect.bottom;
}

std::string hresult_text(const char* what, HRESULT result) {
    return std::format("{} (0x{:08x})", what, static_cast<unsigned>(result));
}

// Work area of the monitor of a window, or of the main monitor.
RECT work_area(HWND window) {
    const HMONITOR monitor =
        window != nullptr
            ? MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST)
            : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (monitor == nullptr || !GetMonitorInfoW(monitor, &info))
        return RECT{0, 0, kDefaultWidth, kDefaultHeight};
    return info.rcWork;
}

class LauncherWindow {
  public:
    explicit LauncherWindow(WindowContext context)
        : context_(std::move(context)), capabilities_(context_.capabilities) {}
    ~LauncherWindow() {
        closing_ = true;
        if (worker_.joinable())
            worker_.join();
        if (player_worker_.joinable())
            player_worker_.join();
        if (prepare_worker_.joinable())
            prepare_worker_.join();
        if (removal_worker_.joinable())
            removal_worker_.join();
        if (search_worker_.joinable())
            search_worker_.join();
        end_session(true);
    }
    LauncherWindow(const LauncherWindow&) = delete;
    LauncherWindow& operator=(const LauncherWindow&) = delete;
    int run();
    bool render_to_png(const PreviewRequest& request, std::string& error);

  private:
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam,
                                      LPARAM lparam);
    LRESULT handle(UINT message, WPARAM wparam, LPARAM lparam);
    bool open_window(const std::wstring& class_name);
    int run_uninstall(const std::wstring& class_name);
    bool create_resources();
    bool create_brush();
    bool ensure_target();
    void paint();
    HRESULT draw_frame();
    void draw_row(const Row& row, std::size_t index, float left, float right,
                  float top, float height);
    void draw_help(const std::vector<Row>& rows, D2D1_RECT_F area);
    void draw_text(std::string_view text, IDWriteTextFormat* format,
                   D2D1_RECT_F rect, UINT32 rgb);
    void fill(D2D1_RECT_F rect, UINT32 rgb);
    void outline(D2D1_RECT_F rect, UINT32 rgb, float width);
    void input(Input value);
    void carry_out(const Effect& effect);
    void click(float x, float y);
    void start_update(bool apply);
    bool wait_until_confirmed();
    void finish_update();
    void start_player_check();
    void finish_player_check();
    void start_session();
    void start_prepare();
    void finish_prepare();
    void follow_running_session();
    void poll_session();
    void end_session(bool closing);
    void show_last_session(const PlayerReport& report);
    LaunchSettled settle_launches(bool player_ended);
    void log(std::string_view text) const;
    // The Discord status of a session: wanted with the build's
    // application and the preference on; started once the game process is
    // known, stopped at the end of the session.
    bool presence_wanted() const;
    void start_presence(const GameProcess& game,
                        const std::filesystem::path& documents);
    void declare_launcher_capabilities();
    void find_local_choices();
    // The game folder: the known one at once, the search of the
    // disks on a worker, never on this thread; shown on the gameplay page;
    // asked to the player in the folder dialog of Windows.
    void find_known_game_folder_now();
    void start_game_folder_search();
    void finish_game_folder_search();
    void show_game_folder(std::string_view refused_fr = {},
                          std::string_view refused_en = {});
    std::size_t read_game_languages();
    std::optional<std::filesystem::path> ask_game_folder();
    void measure_screen();
    void start_uninstall();
    void start_removal();
    void finish_removal();
    void show_uninstall_result(UninstallPhase phase, OwnedText text);
    void poll_pad();
    void write_health();
    void keep_unreadable_options(const std::string& reason);
    void save_options();
    std::string notes_for(const std::string& english,
                          const std::string& french) const;
    float scale() const {
        return hwnd_ != nullptr
                   ? static_cast<float>(GetDpiForWindow(hwnd_)) / 96.0f
                   : 1.0f;
    }
    void invalidate() {
        if (hwnd_ != nullptr)
            InvalidateRect(hwnd_, nullptr, FALSE);
    }

    WindowContext context_;
    HWND hwnd_ = nullptr;
    std::optional<std::filesystem::path> game_folder_;
    GameFolderSource game_folder_source_ = GameFolderSource::none;
    std::string game_folder_fr_;
    std::string game_folder_en_;
    std::thread search_worker_;
    std::optional<GameFolderSearch> search_result_; // under mutex_
    bool searching_ = false;
    // The folder given to the player mode's preparation under way; refused,
    // the next preparation asks the player for a folder first.
    std::optional<std::filesystem::path> prepared_with_;
    bool ask_game_folder_next_ = false;
    ComPtr<ID2D1Factory> d2d_;
    ComPtr<IDWriteFactory> dwrite_;
    ComPtr<IDWriteTextFormat> title_format_;
    ComPtr<IDWriteTextFormat> body_format_;
    ComPtr<IDWriteTextFormat> small_format_;
    // One line each, cut with an ellipsis rather than spilling over.
    ComPtr<IDWriteTextFormat> label_format_;
    ComPtr<IDWriteTextFormat> reason_format_;
    ComPtr<IDWriteTextFormat> value_format_;
    ComPtr<IDWriteInlineObject> ellipsis_;
    // Rows scroll so that the focused one stays visible.
    float scroll_ = 0.0f;
    float visible_top_ = 0.0f;
    float visible_bottom_ = 0.0f;
    // The window's target, or a bitmap's for a preview; target_ draws.
    ComPtr<ID2D1HwndRenderTarget> hwnd_target_;
    ComPtr<ID2D1RenderTarget> target_;
    ComPtr<ID2D1SolidColorBrush> brush_;
    UiState state_;
    OptionValues values_;
    std::filesystem::path options_file_;
    bool options_writable_ = true;
    std::vector<HitBox> hits_;
    bool painted_ = false;
    bool health_written_ = false;
    bool check_after_health_ = false;
    // The player mode: its capabilities, the reason why Play is greyed, the
    // check running in the background and the session started from here.
    Capabilities capabilities_;
    std::string play_reason_fr_;
    std::string play_reason_en_;
    std::string last_session_fr_;
    std::string last_session_en_;
    // The texts of a preview of the trial page.
    OwnedText preview_welcome_;
    OwnedText preview_stage_;
    // The uninstall page: the removal of stage two and what it ended with.
    std::thread removal_worker_;
    std::optional<UninstallOutcome> removal_result_;
    std::string uninstall_fr_;
    std::string uninstall_en_;
    std::thread player_worker_;
    std::optional<PlayerCheck> player_result_;
    bool player_retry_ = false;
    std::thread prepare_worker_;
    std::optional<PlayerReport> prepare_result_;
    HANDLE session_process_ = nullptr;
    std::filesystem::path session_report_;
    // The Discord status of the session under way: started once, from the
    // game process the session names; the start of the session in Unix
    // milliseconds; the launcher closing at Play waits for the end of the
    // session without its window.
    PresenceSession presence_;
    bool presence_tried_ = false;
    std::uint64_t session_start_ms_ = 0;
    bool close_after_session_ = false;
    bool play_after_update_ = false;
    bool updating_ = false;
    bool updates_after_session_ = false;
    std::thread worker_;
    std::atomic<bool> closing_{false};
    std::atomic<std::uint64_t> progress_done_{0};
    std::atomic<std::uint64_t> progress_total_{0};
    std::atomic<ULONGLONG> progress_posted_at_{0};
    std::mutex mutex_;
    std::optional<CheckOutcome> check_result_;
    std::optional<ApplyOutcome> apply_result_;
    bool automatic_updates_ = true;
    bool restart_after_close_ = false;
    std::optional<DWORD> pad_index_;
    ULONGLONG pad_scan_at_ = 0;
    WORD pad_buttons_ = 0;
    std::optional<Input> pad_held_;
    ULONGLONG pad_repeat_at_ = 0;
};

std::string LauncherWindow::notes_for(const std::string& english,
                                      const std::string& french) const {
    return state_.language == Language::french && !french.empty() ? french
                                                                  : english;
}

bool LauncherWindow::create_resources() {
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
                                 d2d_.GetAddressOf())))
        return false;
    if (FAILED(DWriteCreateFactory(
            DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf()))))
        return false;
    const auto format = [&](float size, DWRITE_FONT_WEIGHT weight,
                            ComPtr<IDWriteTextFormat>& out) {
        return SUCCEEDED(dwrite_->CreateTextFormat(
            L"Segoe UI", nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, size, L"", out.GetAddressOf()));
    };
    if (!format(26.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, title_format_) ||
        !format(16.0f, DWRITE_FONT_WEIGHT_NORMAL, body_format_) ||
        !format(13.0f, DWRITE_FONT_WEIGHT_NORMAL, small_format_) ||
        !format(16.0f, DWRITE_FONT_WEIGHT_NORMAL, label_format_) ||
        !format(13.0f, DWRITE_FONT_WEIGHT_NORMAL, reason_format_) ||
        !format(16.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, value_format_))
        return false;
    value_format_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    for (auto* single :
         {label_format_.Get(), reason_format_.Get(), value_format_.Get()}) {
        single->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        if (SUCCEEDED(dwrite_->CreateEllipsisTrimmingSign(
                single, ellipsis_.ReleaseAndGetAddressOf())))
            single->SetTrimming(&trimming, ellipsis_.Get());
    }
    return true;
}

bool LauncherWindow::create_brush() {
    return SUCCEEDED(target_->CreateSolidColorBrush(D2D1::ColorF(kText),
                                                    brush_.GetAddressOf()));
}

bool LauncherWindow::ensure_target() {
    if (target_)
        return true;
    if (hwnd_ == nullptr)
        return false;
    RECT client{};
    GetClientRect(hwnd_, &client);
    const auto dpi = static_cast<float>(GetDpiForWindow(hwnd_));
    const auto properties = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(), dpi, dpi);
    const auto window = D2D1::HwndRenderTargetProperties(
        hwnd_, D2D1::SizeU(static_cast<UINT32>(client.right - client.left),
                           static_cast<UINT32>(client.bottom - client.top)));
    if (FAILED(d2d_->CreateHwndRenderTarget(properties, window,
                                            hwnd_target_.GetAddressOf())))
        return false;
    target_ = hwnd_target_;
    if (!create_brush()) {
        target_.Reset();
        hwnd_target_.Reset();
        return false;
    }
    return true;
}

void LauncherWindow::draw_text(std::string_view text, IDWriteTextFormat* format,
                               D2D1_RECT_F rect, UINT32 rgb) {
    if (text.empty())
        return;
    const std::wstring wide = widen(text);
    brush_->SetColor(D2D1::ColorF(rgb));
    target_->DrawText(wide.c_str(), static_cast<UINT32>(wide.size()), format,
                      rect, brush_.Get());
}

void LauncherWindow::fill(D2D1_RECT_F rect, UINT32 rgb) {
    brush_->SetColor(D2D1::ColorF(rgb));
    target_->FillRectangle(rect, brush_.Get());
}

void LauncherWindow::outline(D2D1_RECT_F rect, UINT32 rgb, float width) {
    brush_->SetColor(D2D1::ColorF(rgb));
    target_->DrawRectangle(rect, brush_.Get(), width);
}

void LauncherWindow::draw_row(const Row& row, std::size_t index, float left,
                              float right, float top, float height) {
    const auto language = state_.language;
    const bool focused = !state_.rail_focus && index == state_.focus;
    const D2D1_RECT_F rect{left, top, right, top + height};
    // Only the visible part of a row answers a click.
    const auto clipped = [&](D2D1_RECT_F area) {
        area.top = std::max(area.top, visible_top_);
        area.bottom = std::min(area.bottom, visible_bottom_);
        return area;
    };
    if (const auto visible = clipped(rect); visible.bottom > visible.top)
        hits_.push_back({visible, HitKind::row, index});
    if (row.kind == RowKind::play) {
        const bool enabled = state_.play_available && !state_.game_running;
        fill(rect, enabled ? kAccent : kPanel);
        if (focused)
            outline({left - 3, top - 3, right + 3, top + height + 3}, kText,
                    2.0f);
        draw_text(play_label(state_).in(language), title_format_.Get(),
                  {left + 24, top + 14, right - 24, top + 50},
                  enabled ? kBackground : kGreyed);
        // Greyed: why. Enabled: how the last session ended (the trial page
        // shows the last trial on a row of its own), or why the game is to
        // be prepared again.
        const bool explain = !enabled || (state_.prepare_needed &&
                                          !state_.play_reason.fr.empty());
        draw_text(explain         ? state_.play_reason.in(language)
                  : state_.trials ? std::string_view()
                                  : state_.last_session.in(language),
                  reason_format_.Get(),
                  {left + 24, top + 54, right - 24, top + height - 4},
                  enabled ? kBackground : kDim);
        return;
    }
    fill(rect, focused ? kFocusFill : kPanel);
    if (focused)
        outline(rect, kAccent, 2.0f);
    if (row.kind != RowKind::option) {
        const bool wraps = row.kind == RowKind::text;
        draw_text(row.label.in(language),
                  wraps ? body_format_.Get() : label_format_.Get(),
                  {left + 18, top + 17, right - 18, top + height - 4},
                  row.enabled ? kText : kGreyed);
        return;
    }
    const OptionSpec& option = *row.option;
    const auto status =
        option_state(option, state_.target, capabilities_, values_);
    const bool frozen = state_.game_running && !option.launcher_preference;
    const bool enabled = status.enabled && !frozen;
    const float spinner = right - kSpinnerWidth;
    draw_text(option.label.in(language), label_format_.Get(),
              {left + 18, top + 8, spinner - 12, top + 32},
              enabled ? kText : kGreyed);
    const std::string_view reason = !status.enabled ? status.reason.in(language)
                                    : frozen        ? kFrozen.in(language)
                                                    : std::string_view();
    draw_text(reason, reason_format_.Get(),
              {left + 18, top + 33, right - 18, top + height - 4}, kGreyed);
    const auto choices = choices_of(option, capabilities_);
    const auto current = effective_value(option, values_, capabilities_);
    std::string_view label = current;
    for (const auto& choice : choices) {
        if (choice.value == current)
            label = choice.label.in(language);
    }
    // The value sits between its two arrows, at the right of the row.
    draw_text(label, value_format_.Get(),
              {spinner + 30, top + 8, right - 30, top + 32},
              enabled ? kText : kGreyed);
    if (enabled && choices.size() > 1) {
        const D2D1_RECT_F previous{spinner, top, spinner + 30, top + 40};
        const D2D1_RECT_F next{right - 30, top, right, top + 40};
        draw_text("\xE2\x80\xB9", value_format_.Get(),
                  {previous.left, top + 7, previous.right, top + 33}, kAccent);
        draw_text("\xE2\x80\xBA", value_format_.Get(),
                  {next.left, top + 7, next.right, top + 33}, kAccent);
        if (const auto area = clipped(previous); area.bottom > area.top)
            hits_.push_back({area, HitKind::previous_choice, index});
        if (const auto area = clipped(next); area.bottom > area.top)
            hits_.push_back({area, HitKind::next_choice, index});
    }
}

void LauncherWindow::draw_help(const std::vector<Row>& rows, D2D1_RECT_F area) {
    fill(area, kPanel);
    const auto language = state_.language;
    const D2D1_RECT_F inner{area.left + 18, area.top + 16, area.right - 18,
                            area.bottom - 16};
    // The uninstall page explains its choice only.
    if (state_.page == Page::uninstall) {
        if (state_.focus < rows.size() &&
            rows[state_.focus].kind == RowKind::purge_progress)
            draw_text(kProgressHelp.in(language), body_format_.Get(), inner,
                      kDim);
        return;
    }
    if (state_.rail_focus || rows.empty() || state_.focus >= rows.size()) {
        draw_text(
            notes_for(context_.installed_notes_en, context_.installed_notes_fr),
            body_format_.Get(), inner, kDim);
        return;
    }
    const Row& row = rows[state_.focus];
    if (row.kind == RowKind::option) {
        const auto& option = *row.option;
        draw_text(option.label.in(language), body_format_.Get(),
                  {inner.left, inner.top, inner.right, inner.top + 28}, kText);
        draw_text(option.help.in(language), body_format_.Get(),
                  {inner.left, inner.top + 36, inner.right, inner.bottom},
                  kDim);
        return;
    }
    // Notes of an available update, else those of the installed version.
    draw_text(!state_.update.notes.empty()
                  ? state_.update.notes
                  : notes_for(context_.installed_notes_en,
                              context_.installed_notes_fr),
              body_format_.Get(), inner, kDim);
}

void LauncherWindow::paint() {
    if (!ensure_target())
        return;
    const HRESULT drawn = draw_frame();
    if (SUCCEEDED(drawn))
        painted_ = true;
    if (drawn == static_cast<HRESULT>(D2DERR_RECREATE_TARGET)) {
        brush_.Reset();
        target_.Reset();
        hwnd_target_.Reset();
    }
}

HRESULT LauncherWindow::draw_frame() {
    target_->BeginDraw();
    target_->SetTransform(D2D1::Matrix3x2F::Identity());
    target_->Clear(D2D1::ColorF(kBackground));
    hits_.clear();
    const auto size = target_->GetSize();
    const auto language = state_.language;
    fill({0, 0, kRailWidth, size.height}, kRail);
    draw_text("Projet O\xCA\xBB"
              "ahu",
              title_format_.Get(), {24, 24, kRailWidth - 8, 70}, kText);
    float y = kTop;
    // The uninstall page stands alone: no other page is offered.
    const bool uninstalling = state_.page == Page::uninstall;
    for (std::size_t i = 0; !uninstalling && i < std::size(kPages); ++i) {
        const D2D1_RECT_F rect{12, y, kRailWidth - 12, y + 44};
        const bool current = kPages[i] == state_.page;
        if (current) {
            fill(rect, kPanel);
            fill({12, y + 8, 16, y + 36}, kAccent);
            if (state_.rail_focus)
                outline(rect, kAccent, 2.0f);
        }
        draw_text(page_title(kPages[i]).in(language), body_format_.Get(),
                  {28, y + 11, rect.right - 8, y + 40}, current ? kText : kDim);
        hits_.push_back({rect, HitKind::page, i});
        y += 48;
    }
    const float left = kRailWidth + 28;
    const float right = size.width - kHelpWidth - 28;
    draw_text(page_title(state_.page).in(language), title_format_.Get(),
              {left, 22, right, 64}, kText);
    if (!uninstalling)
        draw_text(update_line(state_), small_format_.Get(),
                  {left, 64, size.width - 24, 90}, kDim);
    const auto rows = rows_of(state_);
    visible_top_ = kTop;
    visible_bottom_ = std::max(kTop + kRowHeight, size.height - kBottom);
    const float visible = visible_bottom_ - visible_top_;
    std::vector<float> heights;
    float total = 0.0f;
    float focus_top = 0.0f;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        float height = kRowHeight;
        if (rows[i].kind == RowKind::play)
            height = kPlayHeight;
        else if (rows[i].kind == RowKind::text && uninstalling)
            height = 3 * kRowHeight; // its choices stay in view below
        else if (rows[i].kind == RowKind::text && state_.trials &&
                 state_.page == Page::home)
            // The stage of a trial on one row, its welcome below in what is
            // left.
            height = i + 1 < rows.size()
                         ? kRowHeight
                         : std::max(kRowHeight, visible - total);
        else if (rows[i].kind == RowKind::text)
            height = std::max(kRowHeight, visible);
        if (i == state_.focus)
            focus_top = total;
        heights.push_back(height);
        total += height + kRowGap;
    }
    // The focused row stays entirely visible; nothing scrolls past the end.
    if (state_.focus < heights.size()) {
        const float focus_bottom = focus_top + heights[state_.focus];
        if (focus_top < scroll_)
            scroll_ = focus_top;
        else if (focus_bottom > scroll_ + visible)
            scroll_ = focus_bottom - visible;
    }
    scroll_ = std::clamp(scroll_, 0.0f, std::max(0.0f, total - visible));
    target_->PushAxisAlignedClip(
        {left - 4, visible_top_ - 4, right + 4, visible_bottom_},
        D2D1_ANTIALIAS_MODE_ALIASED);
    y = kTop - scroll_;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (y + heights[i] > visible_top_ - 4 && y < visible_bottom_)
            draw_row(rows[i], i, left, right, y, heights[i]);
        y += heights[i] + kRowGap;
    }
    if (state_.page == Page::news) {
        draw_text(
            notes_for(context_.installed_notes_en, context_.installed_notes_fr),
            body_format_.Get(),
            {left + 18, kTop + 44 - scroll_, right - 18, visible_bottom_ - 12},
            kText);
    }
    target_->PopAxisAlignedClip();
    draw_help(rows, {size.width - kHelpWidth - 8, kTop, size.width - 16,
                     visible_bottom_});
    draw_text(kHints.in(language), small_format_.Get(),
              {left, size.height - 40, size.width - 24, size.height - 12},
              kDim);
    return target_->EndDraw();
}

// An options file this version cannot read is never written over: it is
// renamed aside, and the defaults apply until the player changes a setting.
void LauncherWindow::keep_unreadable_options(const std::string& reason) {
    SYSTEMTIME now{};
    GetSystemTime(&now);
    const auto aside = options_file_.parent_path() /
                       widen(std::format("options-illisible-{:04}{:02}{:02}-"
                                         "{:02}{:02}{:02}.json",
                                         now.wYear, now.wMonth, now.wDay,
                                         now.wHour, now.wMinute, now.wSecond));
    const bool moved = MoveFileExW(options_file_.c_str(), aside.c_str(),
                                   MOVEFILE_WRITE_THROUGH) != FALSE;
    if (context_.updater.log != nullptr)
        context_.updater.log->line(
            "options unreadable (" + reason + "): " +
            (moved ? "kept as " + narrow(aside.filename().wstring())
                   : std::string("left in place, not saved")));
    options_writable_ = moved;
}

void LauncherWindow::save_options() {
    if (!options_writable_)
        return;
    std::string error;
    if (!write_file_atomically(options_file_, values_.write(), error) &&
        context_.updater.log != nullptr)
        context_.updater.log->line("options not saved: " + error);
}

void LauncherWindow::carry_out(const Effect& effect) {
    switch (effect.kind) {
    case EffectKind::option_changed:
        save_options();
        if (effect.option_id == "launcher.language")
            state_.language = choose_language(effect.value, user_languages());
        if (effect.option_id == "launcher.install_updates") {
            automatic_updates_ = effect.value == "automatic";
            state_.ask_before_update = !automatic_updates_;
        }
        // The Discord status off: cleared at once; on again: shown from the
        // next tick of a session under way.
        if (effect.option_id == "launcher.discord_status") {
            if (effect.value != "on")
                presence_.stop();
            presence_tried_ = false;
        }
        break;
    case EffectKind::check_updates:
        start_update(false);
        break;
    case EffectKind::apply_update:
        start_update(true);
        break;
    case EffectKind::open_logs: {
        const auto folder = log_folder(context_.root);
        ShellExecuteW(hwnd_, L"open", folder.c_str(), nullptr, nullptr,
                      SW_SHOWNORMAL);
        break;
    }
    case EffectKind::quit:
        if (hwnd_ != nullptr)
            DestroyWindow(hwnd_);
        break;
    case EffectKind::play:
        start_session();
        break;
    case EffectKind::uninstall:
        start_uninstall();
        break;
    case EffectKind::choose_game_folder:
        if (const auto chosen = ask_game_folder()) {
            // The new folder's languages: read again, the folder kept.
            find_local_choices();
            log("game folder chosen: " + narrow(chosen->wstring()));
        }
        break;
    case EffectKind::none:
        break;
    }
}

void LauncherWindow::input(Input value) {
    carry_out(handle_input(state_, value, values_, capabilities_));
    invalidate();
}

void LauncherWindow::click(float x, float y) {
    for (auto it = hits_.rbegin(); it != hits_.rend(); ++it) {
        if (!contains(it->rect, x, y))
            continue;
        switch (it->kind) {
        case HitKind::page:
            state_.page = kPages[it->index];
            state_.focus = 0;
            state_.rail_focus = false;
            invalidate();
            return;
        case HitKind::row: {
            // A click on an option shows its explanation; only the arrows
            // change it.
            state_.rail_focus = false;
            state_.focus = it->index;
            const auto rows = rows_of(state_);
            if (it->index < rows.size() &&
                rows[it->index].kind == RowKind::option)
                invalidate();
            else
                input(Input::activate);
            return;
        }
        case HitKind::previous_choice:
        case HitKind::next_choice:
            state_.rail_focus = false;
            state_.focus = it->index;
            carry_out(step_option(state_,
                                  it->kind == HitKind::next_choice ? 1 : -1,
                                  values_, capabilities_));
            invalidate();
            return;
        }
    }
}

void LauncherWindow::start_update(bool apply) {
    if (worker_.joinable() || closing_)
        return;
    // Never during a game or while the player prepares the game: the
    // updates are looked for once it ends.
    if (state_.game_running || state_.preparing) {
        updates_after_session_ = true;
        return;
    }
    updating_ = true;
    // The explanation of a rollback stays on screen during the check.
    if (state_.update.phase != UpdatePhase::rolled_back)
        state_.update.phase = UpdatePhase::checking;
    invalidate();
    const bool automatic = automatic_updates_;
    worker_ = std::thread([this, apply, automatic] {
        CheckOutcome check;
        std::optional<ApplyOutcome> applied;
        try {
            check = check_for_update(context_.updater);
            const bool offered =
                check.status == CheckStatus::update_available ||
                check.status == CheckStatus::revoked_downgrade;
            // A game started meanwhile, from here or elsewhere, holds the
            // update back.
            if (offered && (apply || automatic) && wait_until_confirmed() &&
                !session_running(context_.root)) {
                {
                    const std::lock_guard lock(mutex_);
                    check_result_ = check;
                }
                PostMessageW(hwnd_, kUpdateDownloading, 0, 0);
                applied = apply_update(context_.updater, check);
            }
        } catch (const std::exception& error) {
            check.status = CheckStatus::local_error;
            check.detail = error.what();
            if (applied)
                applied->status = ApplyStatus::local_error;
            if (context_.updater.log != nullptr)
                context_.updater.log->line(std::string("update stopped: ") +
                                           error.what());
        }
        {
            const std::lock_guard lock(mutex_);
            check_result_ = std::move(check);
            apply_result_ = std::move(applied);
        }
        PostMessageW(hwnd_, kUpdateDone, 0, 0);
    });
}

// No update is applied while the installed version is on trial: the
// bootstrap confirms it once this window has written its health file, a few
// seconds after opening. Runs on the update worker.
bool LauncherWindow::wait_until_confirmed() {
    for (int attempt = 0; attempt < 240 && !closing_; ++attempt) {
        InstallState state;
        std::string error;
        if (load_state(context_.root, state, error) &&
            state.state == SlotState::confirmed)
            return true;
        Sleep(500);
    }
    return false;
}

void LauncherWindow::finish_update() {
    if (worker_.joinable())
        worker_.join();
    updating_ = false;
    std::optional<CheckOutcome> check;
    std::optional<ApplyOutcome> applied;
    {
        const std::lock_guard lock(mutex_);
        check = std::move(check_result_);
        applied = std::move(apply_result_);
        check_result_.reset();
        apply_result_.reset();
    }
    if (!check)
        return;
    auto& update = state_.update;
    // Only a release on offer replaces the version and notes shown: never a
    // refused, older or current one.
    const bool offered = check->status == CheckStatus::update_available ||
                         check->status == CheckStatus::revoked_downgrade;
    if (check->manifest && offered) {
        update.available = to_string(check->manifest->version);
        update.notes =
            notes_for(check->manifest->notes_en, check->manifest->notes_fr);
    }
    switch (check->status) {
    case CheckStatus::update_available:
    case CheckStatus::revoked_downgrade:
        update.phase = UpdatePhase::available;
        break;
    case CheckStatus::network_error:
        update.phase = UpdatePhase::offline;
        break;
    case CheckStatus::refused:
        update.phase = UpdatePhase::refused;
        break;
    case CheckStatus::local_error:
        update.phase = UpdatePhase::failed;
        break;
    case CheckStatus::up_to_date:
    case CheckStatus::refused_previously:
    case CheckStatus::older_ignored:
        // After a rollback, the explanation stays until a newer release.
        update.phase = context_.rolled_back_from ? UpdatePhase::rolled_back
                                                 : UpdatePhase::up_to_date;
        break;
    }
    if (applied) {
        switch (applied->status) {
        case ApplyStatus::applied:
            update.phase = UpdatePhase::applied;
            restart_after_close_ = true;
            SetTimer(hwnd_, kRestartTimer, 1500, nullptr);
            break;
        case ApplyStatus::nothing_to_apply:
            update.phase = UpdatePhase::up_to_date;
            break;
        case ApplyStatus::network_error:
            update.phase = UpdatePhase::offline;
            break;
        case ApplyStatus::refused:
            update.phase = UpdatePhase::refused;
            break;
        case ApplyStatus::local_error:
            update.phase = UpdatePhase::failed;
            break;
        case ApplyStatus::cancelled:
            update.phase = UpdatePhase::cancelled;
            break;
        }
    }
    invalidate();
    // Play pressed during the update: the session starts now, unless the
    // launcher restarts into a new version.
    if (play_after_update_ && !restart_after_close_)
        start_session();
}

// The player program of the installed version says whether a session can
// start, and with which capabilities of the mod. Runs in the background and
// stops when the window closes.
void LauncherWindow::start_player_check() {
    if (player_worker_.joinable() || closing_)
        return;
    const auto root = context_.root;
    const auto folder = version_folder(context_.root, context_.installed);
    player_worker_ = std::thread([this, root, folder] {
        PlayerCheck checked;
        try {
            checked = check_player(root, folder, false, 60000, &closing_);
        } catch (const std::exception& error) {
            checked.reason = "player-not-started";
            checked.message = error.what();
        }
        {
            const std::lock_guard lock(mutex_);
            player_result_ = std::move(checked);
        }
        PostMessageW(hwnd_, kPlayerChecked, 0, 0);
    });
}

void LauncherWindow::finish_player_check() {
    if (player_worker_.joinable())
        player_worker_.join();
    std::optional<PlayerCheck> checked;
    {
        const std::lock_guard lock(mutex_);
        checked = std::move(player_result_);
        player_result_.reset();
    }
    if (!checked || checked->reason == "cancelled")
        return;
    capabilities_.names = checked->capabilities;
    declare_launcher_capabilities();
    state_.play_available = checked->can_play;
    state_.prepare_needed = false;
    player_retry_ = false;
    switch (play_gate(checked->can_play, checked->reason, checked->code)) {
    case PlayGate::play:
        state_.play_reason = {};
        break;
    case PlayGate::prepare:
        // The game copy and the profile come first: Play prepares them.
        state_.prepare_needed = true;
        state_.play_available = true;
        state_.play_reason = {};
        break;
    case PlayGate::repair:
        // The copy of the game is to be made again: Play makes it again.
        state_.prepare_needed = true;
        state_.play_available = true;
        state_.play_reason = kCopyToRedo;
        break;
    case PlayGate::no_player:
        // This release carries no player mode yet.
        state_.play_reason = context_.play_reason;
        break;
    case PlayGate::without_play:
        state_.play_reason = kPlayerWithoutPlay;
        break;
    case PlayGate::refused:
        // The player's own words, in French; their code in English.
        play_reason_fr_ = "Jouer n'est pas possible : " + checked->message;
        play_reason_en_ = "Play is not possible (" + checked->code + ").";
        state_.play_reason = {play_reason_fr_, play_reason_en_};
        break;
    case PlayGate::retry:
        // Busy, not answering, no report: asked again when the player
        // comes back to the launcher.
        state_.play_reason = kPlayerNotAnswering;
        player_retry_ = true;
        break;
    }
    if (!checked->can_play && context_.updater.log != nullptr)
        context_.updater.log->line("player check: " + checked->reason + " " +
                                   checked->code + " " + checked->message);
    invalidate();
}


void LauncherWindow::log(std::string_view text) const {
    if (context_.updater.log != nullptr)
        context_.updater.log->line(text);
}

bool LauncherWindow::presence_wanted() const {
    const auto* status = find_option("launcher.discord_status");
    return !kDiscordApplicationId.empty() && status != nullptr &&
           values_.value(*status) == "on";
}

void LauncherWindow::start_presence(const GameProcess& game,
                                    const std::filesystem::path& documents) {
    if (presence_.started() || !presence_wanted())
        return;
    PresenceSession::Settings settings;
    settings.client_id = std::string(kDiscordApplicationId);
    settings.game = game;
    settings.state_file = documents / widen(kGameStateFileName);
    settings.language = state_.language == Language::french
                            ? presence::Language::french
                            : presence::Language::english;
    settings.start_ms = session_start_ms_;
    const Logger* logger = context_.updater.log;
    if (presence_.start(std::move(settings), [logger](std::string_view line) {
            if (logger != nullptr)
                logger->line(line);
        }))
        log("presence: following the game process " + std::to_string(game.pid));
}

// The Discord status is offered only by a build that has its application.
void LauncherWindow::declare_launcher_capabilities() {
    if (!kDiscordApplicationId.empty() &&
        !capabilities_.has(kDiscordCapability))
        capabilities_.names.emplace_back(kDiscordCapability);
}

// Starts a session with the options shown. By default the launcher then
// closes, as the game takes the screen; otherwise it stays, its game options
// greyed, until the session ends. Never during an update.
void LauncherWindow::start_session() {
    if (closing_ || state_.game_running || !state_.play_available)
        return;
    if (updating_) {
        play_after_update_ = true; // "Updating, then playing"
        invalidate();
        return;
    }
    play_after_update_ = false;
    if (state_.prepare_needed) {
        start_prepare();
        return;
    }
    std::string error;
    // A session that ended while the launcher was closed: its options become
    // the last launch's if it ended normally. The player answered its check
    // since; a session still running keeps them, and Play waits for it,
    // never writing over what it holds.
    if (settle_launches(true) == LaunchSettled::waiting) {
        state_.play_reason = kSessionStillRunning;
        invalidate();
        return;
    }
    // The screen as it is now.
    measure_screen();
    const auto options = write_play_options(context_.root, Target::retail_166a,
                                            values_, capabilities_, error);
    const auto* close_on_play = find_option("launcher.close_on_play");
    const bool close =
        values_.value(*close_on_play) == "on" &&
        option_state(*close_on_play, Target::retail_166a, capabilities_)
            .enabled;
    PlayStart started;
    if (options)
        started = start_play(context_.root,
                             version_folder(context_.root, context_.installed),
                             *options, false);
    else
        started.error = error;
    if (!started.process) {
        if (context_.updater.log != nullptr)
            context_.updater.log->line("session not started: " + started.error);
        state_.play_available = false;
        state_.play_reason = kPlayNotStarted;
        player_retry_ = true;
        invalidate();
        return;
    }
    if (context_.updater.log != nullptr)
        context_.updater.log->line("session started, report " +
                                   narrow(started.report.wstring()));
    // The options of this launch: the next one counts its changes from them
    // once this session ended normally.
    const auto retained =
        retained_options(Target::retail_166a, values_, capabilities_);
    if (!hold_launched_options(context_.root, Target::retail_166a, *options,
                               retained, started.report, error) &&
        context_.updater.log != nullptr)
        context_.updater.log->line("launched options not held: " + error);
    if (close && !presence_wanted()) {
        close_child(*started.process);
        DestroyWindow(hwnd_);
        return;
    }
    if (close) {
        // The window goes as it always did; the launcher stays without it
        // until the session ends to maintain Discord presence,
        // then closes.
        ShowWindow(hwnd_, SW_HIDE);
        close_after_session_ = true;
        log("window closed: the launcher follows the session for the Discord "
            "status");
    }
    session_process_ = static_cast<HANDLE>(started.process->process);
    session_report_ = started.report;
    session_start_ms_ = unix_ms_now();
    presence_tried_ = false;
    state_.game_running = true;
    SetTimer(hwnd_, kSessionTimer, 1000, nullptr);
    invalidate();
}

// The player mode prepares the game copy and the profile, with its own
// progress window; the launcher waits, then asks the player again.
void LauncherWindow::start_prepare() {
    if (prepare_worker_.joinable() || closing_)
        return;
    // The game folder, asked first when the launcher knows none, or when the
    // player mode refused the one it was given: the player mode then copies
    // it without its own question. Cancelled, the player mode asks
    // itself, as before.
    std::optional<std::filesystem::path> game = game_folder_;
    if (!game_folder_ || ask_game_folder_next_) {
        if (ask_game_folder()) {
            find_local_choices();
            game = game_folder_;
        } else if (ask_game_folder_next_) {
            game.reset();
        }
        ask_game_folder_next_ = false;
    }
    prepared_with_ = game;
    state_.preparing = true;
    state_.play_available = false;
    state_.play_reason = {}; // no earlier reason under the running button
    invalidate();
    const auto root = context_.root;
    const auto folder = version_folder(context_.root, context_.installed);
    const auto places = context_.places;
    const auto version = to_string(context_.installed);
    prepare_worker_ = std::thread([this, root, folder, places, version, game] {
        PlayerReport report;
        try {
            report = prepare_game(root, folder, false, &closing_, game);
            // The Windows entry tells the size of the new game copy.
            std::string ignored;
            if (report.result == "ok" && places)
                refresh_uninstall_entry(*places, root, version, true, ignored);
        } catch (const std::exception& error) {
            report.result = "refused";
            report.code = "player-not-started";
            report.message = error.what();
        }
        {
            const std::lock_guard lock(mutex_);
            prepare_result_ = std::move(report);
        }
        PostMessageW(hwnd_, kPrepared, 0, 0);
    });
}

void LauncherWindow::finish_prepare() {
    if (prepare_worker_.joinable())
        prepare_worker_.join();
    std::optional<PlayerReport> report;
    {
        const std::lock_guard lock(mutex_);
        report = std::move(prepare_result_);
        prepare_result_.reset();
    }
    state_.preparing = false;
    const auto given = std::exchange(prepared_with_, std::nullopt);
    // The launcher closing stopped the wait: nothing more to show.
    if (!report || closing_)
        return;
    // The folder given refused: no longer kept, asked at the next Play.
    if (report->result == "refused" && given) {
        std::string error;
        if (!forget_game_folder(context_.root, error))
            log("game folder not forgotten: " + error);
        ask_game_folder_next_ = true;
        log("game folder refused by the player mode: " +
            narrow(given->wstring()));
    }
    const auto end = prepare_end(report->result);
    if (end == PrepareEnd::check_again) {
        state_.prepare_needed = false;
        state_.play_reason = kChecking;
        // The new copy of the game: its languages are read again.
        find_local_choices();
        start_player_check();
    } else if (end == PrepareEnd::offer_again) {
        // Closed in the player's own window: Play offers it again.
        state_.play_available = true;
        state_.play_reason = kPrepareCancelled;
        if (context_.updater.log != nullptr)
            context_.updater.log->line("game preparation cancelled by the "
                                       "player: " +
                                       report->code);
    } else {
        // Play offers the preparation again, with what went wrong.
        state_.play_available = true;
        const auto& code = report->code;
        const std::string why =
            !report->message.empty()       ? report->message
            : code == "player-missing"     ? "le mode joueur manque"
            : code == "player-not-started" ? "le mode joueur n'a pas démarré"
            : code == "player-no-report"   ? "le mode joueur n'a rien rapporté"
                                           : "raison " + code;
        play_reason_fr_ = "La préparation du jeu n'a pas abouti : " + why;
        play_reason_en_ =
            "Preparing the game did not finish (" + report->code + ").";
        state_.play_reason = {play_reason_fr_, play_reason_en_};
        if (context_.updater.log != nullptr)
            context_.updater.log->line("game preparation: " + report->result +
                                       " " + report->code + " " +
                                       report->message);
    }
    invalidate();
    // Updates held back during the preparation are looked for now.
    if (updates_after_session_ && !state_.game_running) {
        updates_after_session_ = false;
        start_update(false);
    }
}

// A session of this installation runs, started here or elsewhere: the game
// options are greyed and no update is looked for until it ends.
void LauncherWindow::follow_running_session() {
    state_.game_running = true;
    SetTimer(hwnd_, kSessionTimer, 1000, nullptr);
    invalidate();
}

void LauncherWindow::poll_session() {
    const bool ended =
        session_process_ != nullptr
            ? WaitForSingleObject(session_process_, 0) == WAIT_OBJECT_0
            : !session_running(context_.root);
    if (ended) {
        end_session(false);
        return;
    }
    // The Discord status, once the player wrote its live record of the
    // session started here: the game process, its private Documents.
    if (session_process_ != nullptr && !presence_tried_ && presence_wanted()) {
        std::string error;
        if (const auto live = read_live_session(session_report_, error)) {
            presence_tried_ = true;
            if (!live->ended)
                start_presence(live->game, live->documents);
        }
    }
}

// The session ended, or the window closes while it goes on (the session
// keeps running: the player mode owns it).
void LauncherWindow::end_session(bool closing) {
    if (hwnd_ != nullptr)
        KillTimer(hwnd_, kSessionTimer);
    // The Discord status ends with the session: cleared, its pipe closed.
    presence_.stop();
    presence_tried_ = false;
    const bool own = session_process_ != nullptr;
    if (own) {
        CloseHandle(session_process_);
        session_process_ = nullptr;
    }
    if (closing)
        return;
    state_.game_running = false;
    // The report of this session itself; for a session started elsewhere,
    // the report written last.
    if (own)
        show_last_session(finish_session(session_report_));
    else if (const auto last = last_session(context_.root))
        show_last_session(*last);
    // The player's live record of the session goes with it.
    if (own && !session_report_.empty())
        DeleteFileW(live_session_path(session_report_).c_str());
    session_report_.clear();
    // A session followed from elsewhere ends with its game: its player may
    // still be writing the report, which the next Play then reads.
    settle_launches(own);
    invalidate();
    // Closing at Play, the launcher waited for the end of the session
    // without its window, for the Discord status: it closes now, unless it
    // was shown again meanwhile.
    if (close_after_session_) {
        close_after_session_ = false;
        if (!IsWindowVisible(hwnd_)) {
            DestroyWindow(hwnd_);
            return;
        }
    }
    if (updates_after_session_) {
        updates_after_session_ = false;
        start_update(false);
    }
}

// The line under Play: how the last session ended, with the player's own
// reason for a refusal and, for an unusual end, the folder of the
// installation where the player mode keeps the record of the session: short
// enough for the line.
void LauncherWindow::show_last_session(const PlayerReport& report) {
    std::string folder;
    if (!report.session.empty())
        folder = "joueur\\sessions\\" + report.session;
    auto line =
        session_line(report.result, report.code, report.message, folder);
    last_session_fr_ = std::move(line.fr);
    last_session_en_ = std::move(line.en);
    state_.last_session = {last_session_fr_, last_session_en_};
}

// The options a session held become the last launch's when it ended
// normally (player.hpp); the line in the log says which.
LaunchSettled LauncherWindow::settle_launches(bool player_ended) {
    std::string error;
    const auto settled = settle_launched_options(
        context_.root, Target::retail_166a, player_ended, error);
    if (context_.updater.log == nullptr || settled == LaunchSettled::nothing)
        return settled;
    context_.updater.log->line(
        settled == LaunchSettled::recorded ? "last launch recorded"
        : settled == LaunchSettled::dropped
            ? "last launch kept: the session did not end normally"
        : settled == LaunchSettled::failed
            ? "last launch not written: tried again at the next Play"
            : "last launch waits for the session's report");
    if (!error.empty())
        context_.updater.log->line("last launch: " + error);
    return settled;
}

// What this computer offers, read once the window is open: the languages
// of the game copy and the one the player prefers, the real modes of the
// main screen.
void LauncherWindow::find_local_choices() {
    find_known_game_folder_now();
    const auto languages = read_game_languages();
    measure_screen();
    if (context_.updater.log != nullptr)
        context_.updater.log->line(
            std::format("local choices: {} game languages, screen {}",
                        languages, capabilities_.screen_size));
}

// The player mode's copy of the game once prepared, else the player's game
// folder (game_folder.hpp): both hold the same text banks.
std::size_t LauncherWindow::read_game_languages() {
    std::filesystem::path game = context_.root / L"jeu";
    if (!is_plain_directory(game / L"Euro") && game_folder_)
        game = *game_folder_;
    const auto available = game_languages_in(game);
    if (const auto* option = find_option("gameplay.language")) {
        auto& offered = capabilities_.choices[std::string(option->id)];
        offered.clear();
        for (const auto& choice : option->choices) {
            if (std::find(available.begin(), available.end(), choice.value) !=
                available.end())
                offered.push_back({std::string(choice.value),
                                   std::string(choice.label.fr),
                                   std::string(choice.label.en)});
        }
        capabilities_.defaults[std::string(option->id)] = default_game_language(
            preferred_languages(), display_language(), available);
    }
    return available.size();
}

// The folder chosen, registered or found before, at once; without one, the
// search of the disks on a worker (a sleeping disk never holds the window).
void LauncherWindow::find_known_game_folder_now() {
    const auto known = find_known_game_folder(context_.root);
    game_folder_ = known.folder;
    game_folder_source_ = known.source;
    log("game folder: " + std::string(describe(known.source)) +
        (known.folder ? " " + narrow(known.folder->wstring()) : std::string()));
    if (!game_folder_)
        start_game_folder_search();
    show_game_folder();
}

void LauncherWindow::start_game_folder_search() {
    if (search_worker_.joinable() || closing_)
        return;
    searching_ = true;
    const auto root = context_.root;
    search_worker_ = std::thread([this, root] {
        GameFolderSearch result;
        try {
            result = search_this_computer(root);
        } catch (const std::exception&) {
            result = {};
        }
        {
            const std::lock_guard lock(mutex_);
            search_result_ = std::move(result);
        }
        PostMessageW(hwnd_, kGameFolderSearched, 0, 0);
    });
}

void LauncherWindow::finish_game_folder_search() {
    if (search_worker_.joinable())
        search_worker_.join();
    std::optional<GameFolderSearch> result;
    {
        const std::lock_guard lock(mutex_);
        result = std::move(search_result_);
        search_result_.reset();
    }
    searching_ = false;
    if (!result || closing_)
        return;
    std::string detail = std::string(describe(result->source));
    if (result->folder)
        detail += " " + narrow(result->folder->wstring());
    if (result->source == GameFolderSource::several)
        detail += std::format(" ({} copies)", result->found.size());
    log("game folder search: " + detail);
    // A folder chosen meanwhile stays.
    if (!game_folder_ && result->folder) {
        std::string error;
        if (!keep_game_folder(context_.root, *result->folder, false, error))
            log("game folder not kept: " + error);
        game_folder_ = result->folder;
        game_folder_source_ = GameFolderSource::found;
        log(std::format("local choices: {} game languages",
                        read_game_languages()));
    } else if (!game_folder_) {
        game_folder_source_ = result->source;
    }
    show_game_folder();
}

void LauncherWindow::show_game_folder(std::string_view refused_fr,
                                      std::string_view refused_en) {
    std::string fr;
    std::string en;
    if (game_folder_) {
        const auto path = narrow(game_folder_->wstring());
        fr = "Dossier du jeu : " + path + " (changer)";
        en = "Game folder: " + path + " (change)";
    } else if (searching_) {
        fr = "Recherche du dossier du jeu...";
        en = "Looking for the game folder...";
    } else if (game_folder_source_ == GameFolderSource::several) {
        fr = "Plusieurs copies du jeu trouvées : choisir la sienne";
        en = "Several copies of the game found: choose yours";
    } else {
        fr = "Dossier du jeu introuvable : le choisir";
        en = "Game folder not found: choose it";
    }
    // A refused choice says why, before the folder still in use.
    game_folder_fr_ =
        refused_fr.empty()
            ? fr
            : "Dossier refusé : il " + std::string(refused_fr) + ". " + fr;
    game_folder_en_ =
        refused_en.empty()
            ? en
            : "Folder refused: it " + std::string(refused_en) + ". " + en;
    state_.game_folder = {game_folder_fr_, game_folder_en_};
    invalidate();
}

// The folder dialog of Windows, owned by the window. A folder off a local
// disk, the launcher's own, or without the game is refused and said on the
// gameplay page; the folder chosen is kept in etat\, never written in the
// game's registry.
std::optional<std::filesystem::path> LauncherWindow::ask_game_folder() {
    std::optional<std::filesystem::path> chosen;
    const HRESULT initialized = CoInitializeEx(
        nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    {
        // Every COM object released before the apartment closes.
        ComPtr<IFileOpenDialog> dialog;
        if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr,
                                       CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(dialog.GetAddressOf())))) {
            DWORD flags = 0;
            dialog->GetOptions(&flags);
            dialog->SetOptions(flags | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM |
                               FOS_PATHMUSTEXIST);
            const std::wstring title =
                widen(Text{"Où est installé Test Drive Unlimited ?",
                           "Where is Test Drive Unlimited installed?"}
                          .in(state_.language));
            dialog->SetTitle(title.c_str());
            ComPtr<IShellItem> start;
            if (game_folder_ && SUCCEEDED(SHCreateItemFromParsingName(
                                    game_folder_->c_str(), nullptr,
                                    IID_PPV_ARGS(start.GetAddressOf()))))
                dialog->SetFolder(start.Get());
            ComPtr<IShellItem> item;
            PWSTR path = nullptr;
            if (SUCCEEDED(dialog->Show(hwnd_)) &&
                SUCCEEDED(dialog->GetResult(item.GetAddressOf())) &&
                SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) &&
                path != nullptr) {
                chosen = std::filesystem::path(path).lexically_normal();
                CoTaskMemFree(path);
            }
        }
    }
    if (SUCCEEDED(initialized))
        CoUninitialize();
    if (!chosen)
        return std::nullopt;
    std::string_view fr;
    std::string_view en;
    std::string error;
    if (!is_game_folder_path(*chosen)) {
        fr = "n'est pas sur un disque local";
        en = "is not on a local disk";
    } else if (folders_overlap(*chosen, context_.root)) {
        fr = "est celui de Projet Oʻahu, pas celui du jeu";
        en = "is Projet Oʻahu's, not the game's";
    } else if (!holds_game(*chosen)) {
        fr = "ne contient pas Test Drive Unlimited";
        en = "does not hold Test Drive Unlimited";
    } else if (!keep_game_folder(context_.root, *chosen, true, error)) {
        fr = "n'a pas pu être gardé";
        en = "could not be kept";
    }
    if (!fr.empty()) {
        log("game folder refused: " + narrow(chosen->wstring()) + " (" +
            std::string(en) + (error.empty() ? "" : ", " + error) + ")");
        show_game_folder(fr, en);
        return std::nullopt;
    }
    game_folder_ = *chosen;
    game_folder_source_ = GameFolderSource::chosen;
    show_game_folder();
    return chosen;
}

// The main screen, read again when Play is pressed and when the displays
// change: its size stands for "the screen's resolution", its real modes are
// the choices. Which screen the game opens on is not measured (the test
// computer's two screens are alike); the mod keeps the game's window on the
// screen nearest to it, and the player mode cannot name a screen yet.
// Unreadable, the resolution is greyed and never passed.
void LauncherWindow::measure_screen() {
    auto& offered = capabilities_.choices["display.resolution"];
    offered.clear();
    capabilities_.screen_size.clear();
    const auto screen = screen_of_window(nullptr);
    if (!screen) {
        invalidate();
        return;
    }
    const auto usable = usable_modes(screen->modes, screen->desktop);
    const auto size = screen_size_of(screen->desktop, usable);
    if (!size) {
        invalidate();
        return;
    }
    capabilities_.screen_size = std::format("{}x{}", size->width, size->height);
    offered.push_back(
        {"desktop",
         std::format("Celle de l'écran ({} x {})", size->width, size->height),
         std::format("The screen's ({} x {})", size->width, size->height)});
    for (const auto& mode : usable) {
        if (mode.width == size->width && mode.height == size->height)
            continue;
        const auto text = std::format("{} x {}", mode.width, mode.height);
        offered.push_back(
            {std::format("{}x{}", mode.width, mode.height), text, text});
    }
    invalidate();
}

void LauncherWindow::show_uninstall_result(UninstallPhase phase,
                                           OwnedText text) {
    uninstall_fr_ = std::move(text.fr);
    uninstall_en_ = std::move(text.en);
    state_.uninstall = phase;
    state_.uninstall_result = {uninstall_fr_, uninstall_en_};
    state_.focus = 1; // Close
    invalidate();
}

// Stage one: the player confirmed. A copy of the launcher outside the root
// takes the removal over in its own window, once this one has ended.
void LauncherWindow::start_uninstall() {
    if (state_.uninstall != UninstallPhase::confirm)
        return;
    const std::string root = narrow(context_.root.wstring());
    // A launcher window of this installation keeps its programs in use.
    const std::wstring lock_name = root_mutex_name(context_.root);
    const std::wstring launcher_class =
        std::wstring(kClassName) + L"-" +
        lock_name.substr(lock_name.rfind(L'-') + 1);
    UninstallOutcome refused;
    refused.stage = "busy";
    if (FindWindowW(launcher_class.c_str(), nullptr) != nullptr) {
        refused.code = "launcher-open";
        show_uninstall_result(UninstallPhase::stopped,
                              uninstall_result_text(refused, root));
        return;
    }
    if (session_running(context_.root)) {
        refused.code = "game-running";
        show_uninstall_result(UninstallPhase::stopped,
                              uninstall_result_text(refused, root));
        return;
    }
    std::string error;
    if (hand_over_uninstall(context_.root, state_.purge_progress, {}, false,
                            error)) {
        DestroyWindow(hwnd_);
        return;
    }
    refused.stage = "hand-over";
    refused.code = "hand-over";
    refused.detail = error;
    show_uninstall_result(UninstallPhase::stopped,
                          uninstall_result_text(refused, root));
}

// Stage two: the removal runs beside the window, which shows how it ended.
void LauncherWindow::start_removal() {
    if (!context_.removal || removal_worker_.joinable())
        return;
    const UninstallRequest request = *context_.removal;
    removal_worker_ = std::thread([this, request] {
        UninstallOutcome outcome;
        try {
            outcome = uninstall_installation(request);
        } catch (const std::exception& error) {
            outcome.stage = "launcher";
            outcome.code = "left";
            outcome.detail = error.what();
        }
        {
            const std::lock_guard lock(mutex_);
            removal_result_ = std::move(outcome);
        }
        PostMessageW(hwnd_, kUninstalled, 0, 0);
    });
}

void LauncherWindow::finish_removal() {
    if (removal_worker_.joinable())
        removal_worker_.join();
    std::optional<UninstallOutcome> outcome;
    {
        const std::lock_guard lock(mutex_);
        outcome = std::move(removal_result_);
        removal_result_.reset();
    }
    if (!outcome)
        return;
    show_uninstall_result(
        outcome->ok ? UninstallPhase::done : UninstallPhase::stopped,
        uninstall_result_text(*outcome, narrow(context_.root.wstring())));
}

void LauncherWindow::poll_pad() {
    if (GetForegroundWindow() != hwnd_) {
        pad_held_.reset();
        pad_buttons_ = 0;
        return;
    }
    const ULONGLONG now = GetTickCount64();
    XINPUT_STATE pad{};
    if (pad_index_ && XInputGetState(*pad_index_, &pad) != ERROR_SUCCESS)
        pad_index_.reset();
    if (!pad_index_) {
        // Probing absent controllers is slow: once a second at most.
        if (now < pad_scan_at_)
            return;
        pad_scan_at_ = now + 1000;
        for (DWORD index = 0; index < XUSER_MAX_COUNT; ++index) {
            if (XInputGetState(index, &pad) == ERROR_SUCCESS) {
                pad_index_ = index;
                break;
            }
        }
        if (!pad_index_)
            return;
    }
    const WORD buttons = pad.Gamepad.wButtons;
    const WORD pressed = static_cast<WORD>(buttons & ~pad_buttons_);
    pad_buttons_ = buttons;
    if (pressed & XINPUT_GAMEPAD_A)
        input(Input::activate);
    if (pressed & XINPUT_GAMEPAD_B)
        input(Input::back);
    if (pressed & XINPUT_GAMEPAD_LEFT_SHOULDER)
        input(Input::previous_page);
    if (pressed & XINPUT_GAMEPAD_RIGHT_SHOULDER)
        input(Input::next_page);
    if (pressed & XINPUT_GAMEPAD_START)
        input(Input::play);
    constexpr int threshold = 16000;
    const int x = pad.Gamepad.sThumbLX;
    const int y = pad.Gamepad.sThumbLY;
    std::optional<Input> direction;
    if ((buttons & XINPUT_GAMEPAD_DPAD_UP) || y > threshold)
        direction = Input::up;
    else if ((buttons & XINPUT_GAMEPAD_DPAD_DOWN) || y < -threshold)
        direction = Input::down;
    else if ((buttons & XINPUT_GAMEPAD_DPAD_LEFT) || x < -threshold)
        direction = Input::left;
    else if ((buttons & XINPUT_GAMEPAD_DPAD_RIGHT) || x > threshold)
        direction = Input::right;
    if (direction != pad_held_) {
        pad_held_ = direction;
        if (direction) {
            input(*direction);
            pad_repeat_at_ = now + 400;
        }
    } else if (direction && now >= pad_repeat_at_) {
        input(*direction);
        pad_repeat_at_ = now + 120;
    }
}

// Written once the window has run for three seconds, or when the player
// closes it sooner after it was drawn: a window that worked never counts
// against its version. The version folder was checked before the window
// opened. The bootstrap then confirms the version.
void LauncherWindow::write_health() {
    if (!context_.health_file || health_written_)
        return;
    health_written_ = true;
    JsonObject content;
    content.text("version", to_string(context_.installed));
    content.number("pid", GetCurrentProcessId());
    std::string error;
    if (!write_file_atomically(*context_.health_file, content.str(), error) &&
        context_.updater.log != nullptr)
        context_.updater.log->line("health not written: " + error);
}

LRESULT CALLBACK LauncherWindow::procedure(HWND window, UINT message,
                                           WPARAM wparam, LPARAM lparam) {
    LauncherWindow* self = nullptr;
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        self = static_cast<LauncherWindow*>(create->lpCreateParams);
        self->hwnd_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<LauncherWindow*>(
            GetWindowLongPtrW(window, GWLP_USERDATA));
    }
    if (self == nullptr)
        return DefWindowProcW(window, message, wparam, lparam);
    return self->handle(message, wparam, lparam);
}

LRESULT LauncherWindow::handle(UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_SIZE:
        if (hwnd_target_)
            hwnd_target_->Resize(D2D1::SizeU(LOWORD(lparam), HIWORD(lparam)));
        invalidate();
        return 0;
    case WM_DPICHANGED: {
        const auto* suggested = reinterpret_cast<const RECT*>(lparam);
        SetWindowPos(hwnd_, nullptr, suggested->left, suggested->top,
                     suggested->right - suggested->left,
                     suggested->bottom - suggested->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        if (target_) {
            const auto dpi = static_cast<float>(HIWORD(wparam));
            target_->SetDpi(dpi, dpi);
        }
        invalidate();
        return 0;
    }
    case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
        const float factor = scale();
        const RECT work = work_area(hwnd_);
        info->ptMinTrackSize.x = std::min(
            static_cast<LONG>(kMinimumWidth * factor), work.right - work.left);
        info->ptMinTrackSize.y = std::min(
            static_cast<LONG>(kMinimumHeight * factor), work.bottom - work.top);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_DISPLAYCHANGE:
        // A screen plugged, removed or set to another mode: the choices of
        // resolution follow.
        if (state_.page != Page::uninstall)
            measure_screen();
        return 0;
    case WM_CLOSE:
        // The removal of stage two runs to its end, its window with it.
        if (state_.uninstall == UninstallPhase::running)
            return 0;
        break;
    case WM_PAINT: {
        PAINTSTRUCT paint_info{};
        BeginPaint(hwnd_, &paint_info);
        paint();
        EndPaint(hwnd_, &paint_info);
        return 0;
    }
    case WM_KEYDOWN:
        switch (wparam) {
        case VK_UP:
            input(Input::up);
            break;
        case VK_DOWN:
            input(Input::down);
            break;
        case VK_LEFT:
            input(Input::left);
            break;
        case VK_RIGHT:
            input(Input::right);
            break;
        case VK_RETURN:
        case VK_SPACE:
            input(Input::activate);
            break;
        case VK_ESCAPE:
        case VK_BACK:
            input(Input::back);
            break;
        case VK_TAB:
            input(GetKeyState(VK_SHIFT) < 0 ? Input::previous_page
                                            : Input::next_page);
            break;
        case VK_F5:
            // The trial page looks for no update.
            if (state_.page != Page::uninstall && !state_.trials)
                start_update(false);
            break;
        default:
            break;
        }
        return 0;
    case WM_LBUTTONDOWN: {
        const float factor = scale();
        click(static_cast<float>(static_cast<short>(LOWORD(lparam))) / factor,
              static_cast<float>(static_cast<short>(HIWORD(lparam))) / factor);
        return 0;
    }
    case WM_TIMER:
        if (wparam == kPadTimer) {
            poll_pad();
        } else if (wparam == kHealthTimer) {
            KillTimer(hwnd_, kHealthTimer);
            write_health();
            // On trial, the player and the updates are asked once the
            // version is confirmed.
            start_player_check();
            if (check_after_health_)
                start_update(false);
        } else if (wparam == kRestartTimer) {
            KillTimer(hwnd_, kRestartTimer);
            DestroyWindow(hwnd_);
        } else if (wparam == kSessionTimer) {
            poll_session();
        } else if (wparam == kTrialWatchTimer) {
            // A trial under way when the window opened: checked again until
            // it ends.
            start_player_check();
        }
        return 0;
    case kUpdateDownloading: {
        const std::lock_guard lock(mutex_);
        if (check_result_ && check_result_->manifest)
            state_.update.available =
                to_string(check_result_->manifest->version);
        state_.update.phase = UpdatePhase::downloading;
        state_.update.done_bytes = 0;
        state_.update.total_bytes = 0;
        invalidate();
        return 0;
    }
    case kUpdateProgress:
        if (state_.update.phase == UpdatePhase::downloading) {
            state_.update.done_bytes = progress_done_;
            state_.update.total_bytes = progress_total_;
            invalidate();
        }
        return 0;
    case kUpdateDone:
        finish_update();
        return 0;
    case kPlayerChecked:
        finish_player_check();
        return 0;
    case kPrepared:
        finish_prepare();
        return 0;
    case kUninstalled:
        finish_removal();
        return 0;
    case kGameFolderSearched:
        finish_game_folder_search();
        return 0;
    case WM_ACTIVATE:
        // Back in the launcher: a player that did not answer is asked again.
        if (LOWORD(wparam) != WA_INACTIVE && player_retry_ &&
            !state_.game_running)
            start_player_check();
        return 0;
    case WM_MOUSEWHEEL:
        input(GET_WHEEL_DELTA_WPARAM(wparam) > 0 ? Input::up : Input::down);
        return 0;
    case WM_DESTROY:
        if (painted_)
            write_health();
        closing_ = true;
        KillTimer(hwnd_, kPadTimer);
        KillTimer(hwnd_, kHealthTimer);
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd_, message, wparam, lparam);
}

int LauncherWindow::run() {
    // One window per installation: its class is named after the root. A
    // version on trial always opens its own window, so that its health is
    // written. Each stage of an uninstallation has its own class, so that a
    // new one never only brings back the end page of the previous one.
    const bool uninstalling = context_.uninstall != UninstallPhase::none;
    const std::wstring lock_name = root_mutex_name(context_.root);
    const wchar_t* stage = L"-";
    if (context_.uninstall == UninstallPhase::confirm)
        stage = L"-desinstallation-";
    else if (uninstalling)
        stage = L"-retrait-";
    const std::wstring class_name = std::wstring(kClassName) + stage +
                                    lock_name.substr(lock_name.rfind(L'-') + 1);
    if (uninstalling)
        return run_uninstall(class_name);
    if (!context_.health_file) {
        if (const HWND existing = FindWindowW(class_name.c_str(), nullptr)) {
            // A window hidden during a trial comes back when asked for.
            if (IsIconic(existing))
                ShowWindow(existing, SW_RESTORE);
            else if (!IsWindowVisible(existing))
                ShowWindow(existing, SW_SHOW);
            SetForegroundWindow(existing);
            return 0;
        }
    }
    options_file_ = context_.root / L"etat" / L"options.json";
    std::string text;
    std::string error;
    if (path_exists(options_file_)) {
        // A file that exists but cannot be read is set aside, like one that
        // cannot be understood: it is never written over.
        if (read_small_file(options_file_, 64 * 1024, text, error)) {
            std::string unreadable;
            values_ = OptionValues::read(text, unreadable);
            if (!unreadable.empty())
                keep_unreadable_options(unreadable);
        } else {
            keep_unreadable_options(error);
        }
    }
    state_.language = choose_language(
        values_.value(*find_option("launcher.language")), user_languages());
    declare_launcher_capabilities();
    automatic_updates_ =
        values_.value(*find_option("launcher.install_updates")) == "automatic";
    state_.ask_before_update = !automatic_updates_;
    // Play waits for the player's check, which starts with the window.
    state_.play_available = false;
    state_.play_reason = kChecking;
    if (const auto last = last_session(context_.root))
        show_last_session(*last);
    state_.update.installed = to_string(context_.installed);
    state_.update.notes =
        notes_for(context_.installed_notes_en, context_.installed_notes_fr);
    if (context_.rolled_back_from) {
        state_.update.phase = UpdatePhase::rolled_back;
        state_.update.available = to_string(*context_.rolled_back_from);
    }
    if (!create_resources()) {
        const std::wstring message =
            widen(kDirect2dUnavailable.in(state_.language));
        MessageBoxW(nullptr, message.c_str(), kTitle, MB_OK | MB_ICONERROR);
        return 3;
    }
    // Progress of a download reaches the window ten times a second at most;
    // closing the window stops a download at its next block.
    context_.updater.cancel = &closing_;
    context_.updater.progress = [this](std::uint64_t done,
                                       std::uint64_t total) {
        progress_done_ = done;
        progress_total_ = total;
        const ULONGLONG now = GetTickCount64();
        if (done == total || now - progress_posted_at_.load() >= 100) {
            progress_posted_at_ = now;
            PostMessageW(hwnd_, kUpdateProgress, 0, 0);
        }
    };
    if (!open_window(class_name))
        return 3;
    find_local_choices();
    // Opened during a game of this installation: followed until it ends,
    // updates looked for afterwards (start_update defers them).
    if (session_running(context_.root))
        follow_running_session();
    const bool check =
        values_.value(*find_option("launcher.check_updates")) == "on";
    if (context_.health_file) {
        SetTimer(hwnd_, kHealthTimer, 3000, nullptr);
        check_after_health_ = check;
    } else {
        start_player_check();
        if (check)
            start_update(false);
    }
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    closing_ = true;
    if (worker_.joinable())
        worker_.join();
    if (player_worker_.joinable())
        player_worker_.join();
    if (prepare_worker_.joinable())
        prepare_worker_.join();
    if (search_worker_.joinable())
        search_worker_.join();
    end_session(true);
    if (restart_after_close_) {
        auto child = start_child(context_.bootstrap, {}, false, error);
        if (child)
            close_child(*child);
        else if (context_.updater.log != nullptr)
            context_.updater.log->line("restart failed: " + error);
    }
    return 0;
}

// The window itself, with the controller polled; false when it cannot open.
bool LauncherWindow::open_window(const std::wstring& class_name) {
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.style = CS_HREDRAW | CS_VREDRAW;
    window_class.lpfnWndProc = &LauncherWindow::procedure;
    window_class.hInstance = instance;
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window_class.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    window_class.lpszClassName = class_name.c_str();
    if (RegisterClassExW(&window_class) == 0)
        return false;
    // The first size never exceeds the work area of the main monitor.
    const float factor = static_cast<float>(GetDpiForSystem()) / 96.0f;
    const RECT work = work_area(nullptr);
    const int width = std::min(static_cast<int>(kDefaultWidth * factor),
                               static_cast<int>(work.right - work.left));
    const int height = std::min(static_cast<int>(kDefaultHeight * factor),
                                static_cast<int>(work.bottom - work.top));
    CreateWindowExW(0, class_name.c_str(), kTitle, WS_OVERLAPPEDWINDOW,
                    CW_USEDEFAULT, CW_USEDEFAULT, width, height, nullptr,
                    nullptr, instance, this);
    if (hwnd_ == nullptr)
        return false;
    ShowWindow(hwnd_, SW_SHOWNORMAL);
    UpdateWindow(hwnd_);
    SetTimer(hwnd_, kPadTimer, 16, nullptr);
    return true;
}

// The uninstall page alone: no option is written or set aside, and neither
// the player mode nor the updates are asked.
int LauncherWindow::run_uninstall(const std::wstring& class_name) {
    if (const HWND existing = FindWindowW(class_name.c_str(), nullptr)) {
        if (IsIconic(existing))
            ShowWindow(existing, SW_RESTORE);
        SetForegroundWindow(existing);
        return 0;
    }
    // The launcher's language when its options can be read as they are.
    std::string text;
    std::string error;
    if (read_small_file(context_.root / L"etat" / L"options.json", 64 * 1024,
                        text, error)) {
        std::string unreadable;
        auto stored = OptionValues::read(text, unreadable);
        if (unreadable.empty())
            values_ = std::move(stored);
    }
    state_.language = choose_language(
        values_.value(*find_option("launcher.language")), user_languages());
    state_.page = Page::uninstall;
    state_.uninstall = context_.uninstall;
    state_.focus = 0;
    if (!create_resources()) {
        const std::wstring message =
            widen(kDirect2dUnavailable.in(state_.language));
        MessageBoxW(nullptr, message.c_str(), kTitle, MB_OK | MB_ICONERROR);
        return 3;
    }
    if (!open_window(class_name))
        return 3;
    if (state_.uninstall == UninstallPhase::running)
        start_removal();
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    closing_ = true;
    if (removal_worker_.joinable())
        removal_worker_.join();
    return 0;
}

bool LauncherWindow::render_to_png(const PreviewRequest& request,
                                   std::string& error) {
    state_.page = request.page;
    state_.language = request.language;
    state_.focus = request.focus;
    state_.rail_focus = request.rail_focus;
    state_.update = request.update;
    state_.play_available = context_.play_available;
    state_.play_reason = context_.play_reason;
    state_.uninstall = request.uninstall;
    state_.purge_progress = request.purge_progress;
    uninstall_fr_ = request.uninstall_result.fr;
    uninstall_en_ = request.uninstall_result.en;
    state_.uninstall_result = {uninstall_fr_, uninstall_en_};
    state_.trials = request.trials;
    state_.game_running = request.game_running;
    preview_welcome_ = request.trial_welcome;
    preview_stage_ = request.trial_stage;
    state_.trial_welcome = {preview_welcome_.fr, preview_welcome_.en};
    state_.trial_stage = {preview_stage_.fr, preview_stage_.en};
    last_session_fr_ = request.last_session.fr;
    last_session_en_ = request.last_session.en;
    state_.last_session = {last_session_fr_, last_session_en_};
    if (!create_resources()) {
        error = "Direct2D or DirectWrite unavailable";
        return false;
    }
    ComPtr<IWICImagingFactory> wic;
    HRESULT result =
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                         IID_PPV_ARGS(wic.GetAddressOf()));
    if (FAILED(result)) {
        error = hresult_text("WIC unavailable", result);
        return false;
    }
    ComPtr<IWICBitmap> bitmap;
    result = wic->CreateBitmap(request.width, request.height,
                               GUID_WICPixelFormat32bppPBGRA,
                               WICBitmapCacheOnLoad, bitmap.GetAddressOf());
    if (FAILED(result)) {
        error = hresult_text("bitmap not created", result);
        return false;
    }
    const auto properties = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                          D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    result = d2d_->CreateWicBitmapRenderTarget(bitmap.Get(), properties,
                                               target_.GetAddressOf());
    if (FAILED(result) || !create_brush()) {
        error = hresult_text("render target not created", result);
        return false;
    }
    result = draw_frame();
    if (FAILED(result)) {
        error = hresult_text("drawing failed", result);
        return false;
    }
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppPBGRA;
    const bool written =
        SUCCEEDED(wic->CreateStream(stream.GetAddressOf())) &&
        SUCCEEDED(stream->InitializeFromFilename(request.file.c_str(),
                                                 GENERIC_WRITE)) &&
        SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr,
                                     encoder.GetAddressOf())) &&
        SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
        SUCCEEDED(encoder->CreateNewFrame(frame.GetAddressOf(), nullptr)) &&
        SUCCEEDED(frame->Initialize(nullptr)) &&
        SUCCEEDED(frame->SetSize(request.width, request.height)) &&
        SUCCEEDED(frame->SetPixelFormat(&format)) &&
        SUCCEEDED(frame->WriteSource(bitmap.Get(), nullptr)) &&
        SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
    if (!written) {
        error = "PNG not written: " + narrow(request.file.wstring());
        return false;
    }
    return true;
}

} // namespace

int run_window(WindowContext context) {
    LauncherWindow window(std::move(context));
    return window.run();
}

bool render_preview(const WindowContext& context, const PreviewRequest& request,
                    std::string& error) {
    LauncherWindow window(context);
    return window.render_to_png(request, error);
}

Language system_language() { return choose_language("auto", user_languages()); }

void show_message(std::string_view french, std::string_view english) {
    const std::wstring message =
        widen(system_language() == Language::french ? french : english);
    MessageBoxW(nullptr, message.c_str(), kTitle, MB_OK | MB_ICONERROR);
}

void show_message(const Text& text) { show_message(text.fr, text.en); }

} // namespace tdur::launcher
