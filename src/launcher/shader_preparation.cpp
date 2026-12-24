#include "shader_preparation.hpp"
#include "tdur/render/d3d9sm2/cache.hpp"
#include <atomic>
#include <chrono>
#include <future>
#include <windows.h>

#include <shlobj.h>
#include <wrl/client.h>

namespace tdur::launcher {
namespace {
struct Apartment {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ~Apartment() {
        if (SUCCEEDED(hr))
            CoUninitialize();
    }
};
struct Progress {
    Microsoft::WRL::ComPtr<IProgressDialog> window;
    ~Progress() {
        if (window)
            window->StopProgressDialog();
    }
};
} // namespace
bool pump_preparation_messages() noexcept {
    MSG msg{};
    // Bound a burst so even a busy queue leaves time to poll cancellation.
    for (unsigned i = 0; i < 64 && PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE);
         ++i) {
        if (msg.message == WM_QUIT) {
            PostQuitMessage(static_cast<int>(msg.wParam));
            return false;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return true;
}

static bool show_progress(HWND owner, Apartment& apartment,
                          Progress& progress) {
    if (FAILED(apartment.hr) ||
        FAILED(CoCreateInstance(CLSID_ProgressDialog, nullptr,
                                CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&progress.window))))
        return false;
    auto* ui = progress.window.Get();
    const bool fr = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_FRENCH;
    ui->SetTitle(L"Projet Oʻahu");
    ui->SetLine(1,
                fr ? L"Préparation du rendu D3D12 direct"
                   : L"Preparing direct D3D12 rendering",
                FALSE, nullptr);
    ui->SetLine(2,
                fr ? L"Annuler pour utiliser le rendu habituel."
                   : L"Cancel to use the usual renderer.",
                FALSE, nullptr);
    if (FAILED(ui->StartProgressDialog(
            owner, nullptr, PROGDLG_MODAL | PROGDLG_NOTIME, nullptr)))
        return false;
    return true;
}

bool prepare_direct_renderer(const std::filesystem::path& game,
                             void* parent) noexcept try {
    namespace sm = tdur::render::d3d9sm2;
    sm::CacheJob job;
    job.game = game;
    job.cache = sm::player_cache_root();
    job.retail = true;
    job.jobs = 8;
    job.indexed = true;
    job.fxc = true; // Windows compiler, no development kit on the player PC.
    if (job.cache.empty())
        return false;
    // The command-line path never instantiates a COM progress dialog.
    if (!parent)
        return bool(sm::prepare_cache(job));
    auto owner = static_cast<HWND>(parent);
    if (!IsWindow(owner) ||
        GetWindowThreadProcessId(owner, nullptr) != GetCurrentThreadId())
        return false;
    Apartment apartment;
    Progress progress;
    std::stop_source stop;
    job.stop = stop.get_token();
    std::atomic<size_t> count{}, total{1};
    job.progress = [&](size_t n, size_t size) {
        total = size;
        count = n;
    };
    auto result = std::async(std::launch::async, [&] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        return sm::prepare_cache(job);
    });
    using namespace std::chrono;
    const auto show_at = steady_clock::now() + milliseconds(150);
    while (result.wait_for(milliseconds(0)) != std::future_status::ready) {
        if (!pump_preparation_messages() || !IsWindow(owner)) {
            stop.request_stop();
            return false;
        }
        if (!progress.window && steady_clock::now() >= show_at &&
            !show_progress(owner, apartment, progress)) {
            stop.request_stop();
            return false;
        }
        if (auto* ui = progress.window.Get()) {
            ui->SetProgress64(count.load(), total.load());
            if (ui->HasUserCancelled())
                stop.request_stop();
        }
        MsgWaitForMultipleObjectsEx(0, nullptr, 16, QS_ALLINPUT,
                                    MWMO_INPUTAVAILABLE);
    }
    return result.get() && !stop.stop_requested();
} catch (...) {
    return false;
}
} // namespace tdur::launcher
