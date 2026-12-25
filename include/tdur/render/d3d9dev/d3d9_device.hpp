#pragma once

// Our IDirect3D9 and IDirect3DDevice9 use the shared D3D12 core
// (menus first). New
// platform code written for the project from the public Direct3D 9 API; no
// game routine. Builds in Win32 (observation mod, in the game process) and
// x64 (native client, trials).
//
// Initial scope (new policy, off by default in the mod), programmable draws of
// SM2 programs whose DXIL comes from the local cache, with the
// variant chosen per draw (.alpha.dxil when ALPHATESTENABLE, .clip.dxil when
// CLIPPLANEENABLE); render targets with MSAA, depth stencil; dynamic and
// static buffers; the swap chain of the window. 3D scene: textures,
// surfaces and buffers stored by the resource layer (its format
// table, sRGB views, states per subresource, uploads in call order);
// StretchRect scaled or converting drawn with its filter; sRGB reads and
// writes; recorded state blocks; native census of 256 frames with the GPU
// time of each frame; copy of the presented image on the host's request.
// What is outside the scope is refused by name: at creation the caller
// falls back to D3D9On12; after creation the call fails (D3DERR_INVALIDCALL
// or D3DERR_NOTAVAILABLE) or the draw is skipped, and the refusal is
// counted and reported once per name through the log callback.
//
// D3D9 contracts kept from the public documentation: the lock of
// D3DCREATE_MULTITHREADED on every call that changes or reads shared state
// (reference counts and bindings included); the x87 precision and rounding
// set at creation and Reset without D3DCREATE_FPU_PRESERVE (Win32); device
// loss after a failed Reset (TestCooperativeLevel gives
// D3DERR_DEVICENOTRESET until a Reset succeeds) or after the removal of the
// D3D12 device (D3DERR_DEVICELOST, final).

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d9.h>
#include <windows.h>

#include "tdur/render/d3d12core/pso_key.hpp"

#include "tdur/render/d3d9sm2/program_index.hpp"
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace tdur::render::d3d9dev {

// Port giving the DXIL of a program variant. `tokens` are the D3D9 tokens
// the game passed to CreateVertexShader or CreatePixelShader, end token
// included; `program.sha256` is their SHA-256.
class ProgramSource {
  public:
    virtual ~ProgramSource() = default;
    [[nodiscard]] virtual std::expected<std::vector<std::byte>, std::string>
    load(const d3d12core::ProgramRef& program,
         std::span<const std::uint32_t> tokens) = 0;
};

// Reads `<root>/sm2-t<translator version>/<sha256><suffix>.dxil`, written by
// tdur_sm2_cache, and checks the container. Never writes. Indexed
// reads share a guarded stream. Legacy reads use separate streams.
class CacheProgramSource final : public ProgramSource {
  public:
    explicit CacheProgramSource(std::filesystem::path root)
        : root_(std::move(root)) {}
    [[nodiscard]] std::expected<std::vector<std::byte>, std::string>
    load(const d3d12core::ProgramRef& program,
         std::span<const std::uint32_t> tokens) override;
    [[nodiscard]] const std::filesystem::path& root() const { return root_; }

  private:
    std::filesystem::path root_;
    std::mutex guard_;
    std::ifstream stream_;
    d3d9sm2::ProgramIndex index_;
    bool checked_{}, packed_{}, valid_{};
};

// The cache folder of the current translator version exists.
[[nodiscard]] bool drive_cache_present(const std::filesystem::path& root);
[[nodiscard]] bool program_cache_present(const std::filesystem::path& root);

using RefusalLog = void (*)(const char* event, const char* detail,
                            void* context) noexcept;

struct DirectOptions {
    bool warp = false;        // software adapter (trials)
    bool debug_layer = false; // when the Graphics Tools are installed
    std::shared_ptr<ProgramSource> programs;
    // Persistent pipeline library; empty: pipelines in memory only.
    std::filesystem::path pso_cache_file;
    // New policy, off by default: the pipelines of the earlier
    // sessions are built ahead, on a thread of their own that starts after the
    // first window of presented frames. `programs` is then
    // called from that thread too, at the same time as from the owner's.
    bool warm_pipelines = false;
    std::uint32_t max_frame_latency = 2;
    std::uint32_t swap_buffers = 3;
    // Trials: the times of every frame in the journal.
    bool trace_frames = false;
    // New policy, off by default: the calls of the application are
    // queued and run on a thread of their own, at most one frame behind.
    // `overlay`, `pace` and `presented` stay on the application's thread;
    // `programs`, `capture_*` and `log` are then called from the rendering
    // thread too. Ignored with D3DCREATE_MULTITHREADED.
    bool render_thread = false;
    // Called on the rendering thread: device created or refused, first
    // refusal of each name, swap chain failures. Must not reenter D3D9.
    RefusalLog log = nullptr;
    void* log_context = nullptr;
    // Called after each presentation shown (S_OK, not occluded), on the
    // presenting thread, outside the device lock; `first` for the first one
    // since creation or the last successful Reset (the host's frame
    // policies). Must not reenter D3D9.
    void (*presented)(bool first, void* context) noexcept = nullptr;
    // Called once when a created device is destroyed, after its swap chain
    // left the window, on the thread of the last Release. Must not reenter
    // D3D9.
    void (*destroyed)(HWND window, void* context) noexcept = nullptr;
    // Copy of the presented image (trials): asked before each
    // presentation; when `capture_wanted` says yes, the image about to be
    // shown (B8G8R8A8, rows from the top, `pitch` bytes apart) is handed to
    // `capture_ready` once copied, on the presenting thread, inside the
    // device lock. Must not reenter D3D9.
    bool (*capture_wanted)(void* context) noexcept = nullptr;
    void (*capture_ready)(const std::byte* bgra, UINT width, UINT height,
                          UINT pitch, void* context) noexcept = nullptr;
    // Overlay preparation runs outside the lock. The timestamp is the
    // previous accepted DXGI entry in QPC ticks, zero after creation/reset.
    void (*overlay)(HWND, std::int64_t, void*) noexcept = nullptr;
    // The pacing callback runs after submission and before DXGI under the
    // device lock. Never reenter D3D9. Reset callbacks run outside the lock.
    // `before_reset`, then `after_reset` when Reset succeeded: the host
    // frees and makes again its own resources.
    // `references_left`: after each Release of the device that leaves
    // references; true when the host dropped the last ones, which were its
    // own: the device is then gone and Release answers 0.
    void (*pace)(HWND window, void* context) noexcept = nullptr;
    void (*before_reset)(IDirect3DDevice9* device,
                         void* context) noexcept = nullptr;
    void (*after_reset)(IDirect3DDevice9* device,
                        void* context) noexcept = nullptr;
    bool (*references_left)(IDirect3DDevice9* device, ULONG count,
                            void* context) noexcept = nullptr;
    void* context = nullptr; // of `presented` and every callback after it
    // New policies, declared, off by default: render targets get
    // their D3D12 resource at first use; MANAGED textures keep no CPU copy.
    bool defer_targets = false;
    bool managed_textures_without_copy = false;
    bool measure_methods = false; // per-call CPU timings only for profiling
};

struct DirectStats {
    std::uint64_t draws = 0;
    std::uint64_t skipped_draws = 0;
    std::uint64_t refusals = 0;
    std::uint64_t presents = 0;
    std::uint64_t presents_shown = 0; // S_OK, not occluded
    std::uint64_t flushes = 0;
    std::uint64_t pipelines_created = 0;
    std::uint64_t pipeline_cache_hits = 0;
    std::uint64_t upload_bytes = 0;
    std::uint64_t textures = 0;
    std::uint64_t shaders = 0;
    std::uint64_t variants_loaded = 0;
    // 3D scene support.
    std::uint64_t pipeline_us = 0;   // time spent creating pipelines
    std::uint64_t view_tables = 0;   // tables of views copied for draws
    std::uint64_t stretch_draws = 0; // StretchRect drawn (scaled, converting)
    std::uint64_t hazards = 0;   // sampled image bound as a target: null view
    std::uint64_t readbacks = 0; // swap chain buffers read back
    std::uint64_t census_blocks = 0; // lines d3d12-direct-census written
    std::uint64_t captures = 0;      // presented images handed to the host
    std::uint64_t method_ticks = 0;
    std::uint64_t method_calls = 0;
    std::uint64_t raw_conversions = 0; // source buffer elements, excluding UP
    std::uint64_t raw_bytes = 0;       // converted output
    std::uint64_t raw_readbacks = 0;   // GPU transfers on cache misses
    std::uint64_t msaa_standard = 0;
    std::uint64_t front_writes = 0; // static buffers written without waiting
    std::uint64_t thread_waits = 0; // for the rendering thread to be at rest
    std::uint64_t state_blocks = 0; // state blocks recorded
    std::string first_refusal;
};

// Creates our device on the window of `parameters`. `factory` is the
// IDirect3D9 the game called; the device keeps it for GetDirect3D,
// GetDeviceCaps and GetDisplayMode. On failure returns an error, `*output`
// stays null and `reason` names the refused step: the caller falls back.
HRESULT create_direct_device(IDirect3D9* factory, UINT adapter, D3DDEVTYPE type,
                             HWND focus, DWORD behavior,
                             D3DPRESENT_PARAMETERS* parameters,
                             const DirectOptions& options,
                             IDirect3DDevice9** output,
                             std::string& reason) noexcept;

// Our IDirect3D9: enumeration and caps by `inner`; CreateDevice by our
// device, else, at the first refusal, by `inner` (D3D9On12 in the mod and in
// the trials). Takes a reference on `inner`.
[[nodiscard]] IDirect3D9* create_direct3d9(IDirect3D9* inner,
                                           const DirectOptions& options);

// Statistics of a device made by create_direct_device; false otherwise.
bool direct_device_stats(IDirect3DDevice9* device, DirectStats& stats);
[[nodiscard]] bool is_direct_device(IDirect3DDevice9* device);
// Writes the pipeline library now (also done when the device is released).
HRESULT direct_device_save_pipelines(IDirect3DDevice9* device);
// Trials only, never called by the mod: the next Reset of the device fails
// right after it released its buffers, as a refused swap chain resize
// would, to exercise the lost state (D3DERR_DEVICENOTRESET).
HRESULT direct_device_fail_next_reset(IDirect3DDevice9* device);

} // namespace tdur::render::d3d9dev
