// GPU trial of the shared D3D12 core, on WARP (--warp) or on the
// first hardware adapter (--hardware, exit code 77 when there is none).
// Never touches the game. Builds in Win32 and x64; in x64 with
// TDUR_D3D12CORE_DXC it also runs programs translated by the SM2 translator and
// compiled by the DXC of the workstation (section skipped without DXC).
//
// Sections: root signature; 240 frames of dynamic vertex buffer (DISCARD then
// NOOVERWRITE) and constants through a small upload ring, every frame read
// back; deterministic versions of a dynamic buffer; pipeline cache written,
// reloaded by a second device, refused on identity, checksum and Git
// location; direct swap chain with three buffers and latency object.

#include "tdur/render/d3d12core/d3d12_core.hpp"

#include <d3dcompiler.h>

#if TDUR_D3D12CORE_DXC
#include "fixtures/d3d9sm2_programs.hpp"
#include "tdur/render/d3d9sm2/dxc_compiler.hpp"
#include "tdur/render/d3d9sm2/sm2_hlsl.hpp"
#include "tdur/render/d3d9sm2/sm2_program.hpp"
#endif

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace core = tdur::render::d3d12core;
using core::ComPtr;

std::size_t checks = 0;
std::size_t failures = 0;

void check(bool passed, std::string_view description) {
    ++checks;
    if (!passed) {
        ++failures;
        std::cerr << "FAIL: " << description << '\n';
    }
}

template <class T> T need(core::CoreResult<T> result, const char* what) {
    if (!result) {
        throw std::runtime_error(std::string(what) + ": " +
                                 core::describe(result.error()));
    }
    return std::move(*result);
}

void need(core::CoreResult<void> result, const char* what) {
    if (!result) {
        throw std::runtime_error(std::string(what) + ": " +
                                 core::describe(result.error()));
    }
}

void need_hr(HRESULT hr, const char* what) {
    if (FAILED(hr)) {
        char text[96];
        std::snprintf(text, sizeof(text), "%s (HRESULT 0x%08lX)", what,
                      static_cast<unsigned long>(hr));
        throw std::runtime_error(text);
    }
}

constexpr UINT kWidth = 64;
constexpr UINT kHeight = 64;
constexpr UINT kPitch = kWidth * 4; // 256, the D3D12 row pitch alignment
constexpr UINT kImageBytes = kPitch * kHeight;

struct Vertex {
    float x, y, z, w;
    float u, v;
};
static_assert(sizeof(Vertex) == 24);

void transition(ID3D12GraphicsCommandList* list, ID3D12Resource* resource,
                D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = after;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    list->ResourceBarrier(1, &barrier);
}

ComPtr<ID3D12Resource> texture_2d(ID3D12Device* device, UINT width, UINT height,
                                  D3D12_RESOURCE_FLAGS flags,
                                  D3D12_RESOURCE_STATES state,
                                  const D3D12_CLEAR_VALUE* clear) {
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Flags = flags;
    ComPtr<ID3D12Resource> texture;
    need_hr(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                            state, clear,
                                            IID_PPV_ARGS(&texture)),
            "CreateCommittedResource(texture)");
    return texture;
}

ComPtr<ID3D12Resource> readback_buffer(ID3D12Device* device, UINT64 bytes) {
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = bytes;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ComPtr<ID3D12Resource> buffer;
    need_hr(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                            D3D12_RESOURCE_STATE_COPY_DEST,
                                            nullptr, IID_PPV_ARGS(&buffer)),
            "CreateCommittedResource(readback)");
    return buffer;
}

// Render target, its descriptor heaps and a readback buffer of `images`
// slots, plus the shader-visible tables t0-t15 and s0-s15.
struct Bench {
    ComPtr<ID3D12Resource> target;
    ComPtr<ID3D12Resource> readback;
    ComPtr<ID3D12DescriptorHeap> rtv_heap;
    ComPtr<ID3D12DescriptorHeap> srv_heap;
    ComPtr<ID3D12DescriptorHeap> sampler_heap;
    std::vector<ComPtr<ID3D12Resource>> textures;
    UINT srv_step = 0;

    Bench(ID3D12Device* device, UINT images) {
        D3D12_CLEAR_VALUE clear{};
        clear.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        target = texture_2d(device, kWidth, kHeight,
                            D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                            D3D12_RESOURCE_STATE_RENDER_TARGET, &clear);
        readback = readback_buffer(device, UINT64{kImageBytes} * images);
        D3D12_DESCRIPTOR_HEAP_DESC rtv{};
        rtv.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        rtv.NumDescriptors = 1;
        need_hr(device->CreateDescriptorHeap(&rtv, IID_PPV_ARGS(&rtv_heap)),
                "CreateDescriptorHeap(RTV)");
        device->CreateRenderTargetView(
            target.Get(), nullptr,
            rtv_heap->GetCPUDescriptorHandleForHeapStart());
        D3D12_DESCRIPTOR_HEAP_DESC srv{};
        srv.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        srv.NumDescriptors = core::kPixelSamplerCount;
        srv.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        need_hr(device->CreateDescriptorHeap(&srv, IID_PPV_ARGS(&srv_heap)),
                "CreateDescriptorHeap(SRV)");
        srv_step = device->GetDescriptorHandleIncrementSize(
            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        D3D12_SHADER_RESOURCE_VIEW_DESC null_view{};
        null_view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        null_view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        null_view.Shader4ComponentMapping =
            D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        null_view.Texture2D.MipLevels = 1;
        auto handle = srv_heap->GetCPUDescriptorHandleForHeapStart();
        for (UINT i = 0; i < core::kPixelSamplerCount; ++i) {
            device->CreateShaderResourceView(nullptr, &null_view, handle);
            handle.ptr += srv_step;
        }
        D3D12_DESCRIPTOR_HEAP_DESC samplers{};
        samplers.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
        samplers.NumDescriptors = core::kPixelSamplerCount;
        samplers.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        need_hr(device->CreateDescriptorHeap(&samplers,
                                             IID_PPV_ARGS(&sampler_heap)),
                "CreateDescriptorHeap(sampler)");
        D3D12_SAMPLER_DESC point{};
        point.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
        point.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        point.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        point.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        point.MaxLOD = D3D12_FLOAT32_MAX;
        auto sampler = sampler_heap->GetCPUDescriptorHandleForHeapStart();
        const UINT sampler_step = device->GetDescriptorHandleIncrementSize(
            D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
        for (UINT i = 0; i < core::kPixelSamplerCount; ++i) {
            device->CreateSampler(&point, sampler);
            sampler.ptr += sampler_step;
        }
    }

    // Texture at t0 filled from `texels` (RGBA8) through the upload ring,
    // copy recorded on `list`.
    void set_texture(core::CoreDevice& device, core::UploadRing& ring,
                     ID3D12GraphicsCommandList* list, UINT width, UINT height,
                     const std::vector<std::uint32_t>& texels) {
        auto* d3d = device.device();
        auto texture = texture_2d(d3d, width, height, D3D12_RESOURCE_FLAG_NONE,
                                  D3D12_RESOURCE_STATE_COPY_DEST, nullptr);
        const auto desc = texture->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        UINT rows = 0;
        UINT64 row_bytes = 0;
        UINT64 total = 0;
        d3d->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, &rows,
                                   &row_bytes, &total);
        auto span =
            need(ring.allocate_waiting(device, total,
                                       D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT),
                 "texture upload span");
        for (UINT y = 0; y < rows; ++y) {
            std::memcpy(span.cpu +
                            std::size_t{y} * footprint.Footprint.RowPitch,
                        texels.data() + std::size_t{y} * width, width * 4);
        }
        footprint.Offset = span.offset;
        D3D12_TEXTURE_COPY_LOCATION source{};
        source.pResource = ring.resource();
        source.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        source.PlacedFootprint = footprint;
        D3D12_TEXTURE_COPY_LOCATION destination{};
        destination.pResource = texture.Get();
        destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
        transition(list, texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        view.Texture2D.MipLevels = 1;
        d3d->CreateShaderResourceView(
            texture.Get(), &view,
            srv_heap->GetCPUDescriptorHandleForHeapStart());
        textures.push_back(texture);
    }

    void bind(ID3D12GraphicsCommandList* list, ID3D12RootSignature* root) {
        list->SetGraphicsRootSignature(root);
        ID3D12DescriptorHeap* heaps[] = {srv_heap.Get(), sampler_heap.Get()};
        list->SetDescriptorHeaps(2, heaps);
        list->SetGraphicsRootDescriptorTable(
            core::kRootPixelTextures,
            srv_heap->GetGPUDescriptorHandleForHeapStart());
        list->SetGraphicsRootDescriptorTable(
            core::kRootPixelSamplers,
            sampler_heap->GetGPUDescriptorHandleForHeapStart());
        const auto rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
        list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        const D3D12_VIEWPORT viewport{0, 0, kWidth, kHeight, 0, 1};
        const D3D12_RECT scissor{0, 0, kWidth, kHeight};
        list->RSSetViewports(1, &viewport);
        list->RSSetScissorRects(1, &scissor);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    }

    void clear(ID3D12GraphicsCommandList* list) {
        const float black[4] = {0, 0, 0, 0};
        list->ClearRenderTargetView(
            rtv_heap->GetCPUDescriptorHandleForHeapStart(), black, 0, nullptr);
    }

    void copy_out(ID3D12GraphicsCommandList* list, UINT slot) {
        transition(list, target.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                   D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION source{};
        source.pResource = target.Get();
        source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        D3D12_TEXTURE_COPY_LOCATION destination{};
        destination.pResource = readback.Get();
        destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        destination.PlacedFootprint.Offset = UINT64{kImageBytes} * slot;
        destination.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM,
                                                 kWidth, kHeight, 1, kPitch};
        list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
        transition(list, target.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE,
                   D3D12_RESOURCE_STATE_RENDER_TARGET);
    }

    std::vector<std::uint32_t> image(UINT slot) {
        std::vector<std::uint32_t> pixels(kWidth * kHeight);
        const D3D12_RANGE range{std::size_t{kImageBytes} * slot,
                                std::size_t{kImageBytes} * (slot + 1)};
        void* data = nullptr;
        need_hr(readback->Map(0, &range, &data), "Map(readback)");
        std::memcpy(pixels.data(),
                    static_cast<const std::byte*>(data) + range.Begin,
                    kImageBytes);
        const D3D12_RANGE none{0, 0};
        readback->Unmap(0, &none);
        return pixels;
    }
};

std::uint32_t rgba(std::uint32_t r, std::uint32_t g, std::uint32_t b,
                   std::uint32_t a) {
    return r | (g << 8) | (b << 16) | (a << 24);
}

bool near_pixel(std::uint32_t got, std::uint32_t want, int tolerance = 1) {
    for (int shift = 0; shift < 32; shift += 8) {
        const int a = static_cast<int>((got >> shift) & 0xff);
        const int b = static_cast<int>((want >> shift) & 0xff);
        if (std::abs(a - b) > tolerance) {
            return false;
        }
    }
    return true;
}

ComPtr<ID3DBlob> compile_fxc(const char* source, const char* target) {
    ComPtr<ID3DBlob> code;
    ComPtr<ID3DBlob> errors;
    const HRESULT hr = D3DCompile(
        source, std::strlen(source), "d3d12core_gpu_test", nullptr, nullptr,
        "main", target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
    if (FAILED(hr)) {
        if (errors) {
            std::cerr << static_cast<const char*>(errors->GetBufferPointer());
        }
        need_hr(hr, "D3DCompile");
    }
    return code;
}

// Same binding contract as the SM2 translator: b0 vertex constants, b1 pixel
// constants, b2 fixed state, t0 and s0.
constexpr const char* kVertexSource = R"(
cbuffer d3d9_vs_constants : register(b0) { float4 c[1]; };
struct vs_in { float4 pos : POSITION0; float4 tex : TEXCOORD0; };
struct vs_out { float4 pos : SV_Position; float4 tex : TEXCOORD0; };
vs_out main(vs_in i) {
    vs_out o;
    o.pos = float4(i.pos.xy * c[0].xy + c[0].zw, 0.5, 1.0);
    o.tex = i.tex;
    return o;
}
)";

constexpr const char* kPixelSource = R"(
cbuffer d3d9_ps_constants : register(b1) { float4 c[1]; };
cbuffer d3d9_fixed_state : register(b2) { float4 d3d9_half_pixel; };
Texture2D<float4> d3d9_t0 : register(t0);
SamplerState d3d9_s0 : register(s0);
float4 main(float4 pos : SV_Position, float4 tex : TEXCOORD0) : SV_Target {
    return d3d9_t0.Sample(d3d9_s0, tex.xy) * c[0] + d3d9_half_pixel.w;
}
)";

core::PipelineState simple_state() {
    core::PipelineState state;
    state.elements.push_back(
        {0, 0, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, 0});
    state.elements.push_back({5, 0, 0, DXGI_FORMAT_R32G32_FLOAT, 16, 0, 0});
    state.render_target_formats[0] =
        static_cast<std::uint16_t>(DXGI_FORMAT_R8G8B8A8_UNORM);
    return state;
}

core::Sha256 digest_of(ID3DBlob* blob) {
    const auto* words =
        static_cast<const std::uint32_t*>(blob->GetBufferPointer());
    auto digest =
        core::program_sha256(std::span(words, blob->GetBufferSize() / 4));
    if (!digest) {
        throw std::runtime_error("program_sha256");
    }
    return *digest;
}

std::filesystem::path work_folder(const char* name) {
    std::error_code error;
    auto folder = std::filesystem::temp_directory_path(error) /
                  ("tdur-d3d12core-" + std::to_string(GetCurrentProcessId()) +
                   "-" + name);
    std::filesystem::remove_all(folder, error);
    std::filesystem::create_directories(folder, error);
    return folder;
}

void quad(Vertex* out, float x0, float y0, float x1, float y1, float u0 = 0,
          float v0 = 0, float u1 = 1, float v1 = 1) {
    const Vertex a{x0, y0, 0.5F, 1, u0, v0};
    const Vertex b{x1, y0, 0.5F, 1, u1, v0};
    const Vertex c{x0, y1, 0.5F, 1, u0, v1};
    const Vertex d{x1, y1, 0.5F, 1, u1, v1};
    out[0] = a;
    out[1] = b;
    out[2] = c;
    out[3] = c;
    out[4] = b;
    out[5] = d;
}

void root_signature(core::CoreDevice& device) {
    auto root = need(core::create_d3d9_root_signature(device.device()),
                     "root signature");
    check(root.object != nullptr, "root signature of the SM2 contract");
    check(root.version == 0x11 || root.version == 0x10,
          "root signature version 1.1 or 1.0");
    std::cout << "root signature version " << std::hex << root.version
              << std::dec << '\n';
}

void dynamic_versions(core::CoreDevice& device) {
    auto vb = need(core::DynamicBuffer::create(device.device(), 4096, 4),
                   "dynamic buffer");
    auto l1 = need(vb->lock(core::kD3dLockDiscard, true, device.completed()),
                   "lock 1");
    check(l1.decision.action == core::LockAction::in_place && l1.data,
          "DISCARD on a fresh buffer writes in place");
    vb->mark_used(device.pending());
    auto l2 = need(vb->lock(core::kD3dLockDiscard, true, device.completed()),
                   "lock 2");
    check(l2.decision.action == core::LockAction::rename &&
              l2.decision.created && l2.data != l1.data,
          "DISCARD while the next fence is pending renames to new memory");
    for (int i = 0; i < 4096; ++i) {
        l2.data[i] = std::byte{static_cast<unsigned char>(i * 31 + 7)};
    }
    const auto address = vb->gpu_address();
    vb->mark_used(device.pending());
    auto l3 = need(vb->lock(0, true, device.completed()), "lock 3");
    bool same = l3.decision.action == core::LockAction::rename_and_copy;
    for (int i = 0; same && i < 4096; ++i) {
        same = l3.data[i] == std::byte{static_cast<unsigned char>(i * 31 + 7)};
    }
    check(same && vb->gpu_address() != address,
          "lock without flag on a busy buffer copies into another version");
    vb->mark_used(device.pending());
    need(device.wait_idle(), "wait idle");
    auto l4 = need(vb->lock(core::kD3dLockDiscard, true, device.completed()),
                   "lock 4");
    check(l4.decision.action == core::LockAction::in_place &&
              vb->versions().version_count() == 3 && vb->copies() == 1 &&
              !vb->faulted(),
          "after the fence, DISCARD reuses the idle current version");
}

// 240 frames: per frame DISCARD and quad A, NOOVERWRITE and quad B, pixel
// constants changed per draw, vertex constants unchanged (reused within the
// batch, uploaded again in the next one since the ring recycles closed
// batches), 40 KiB of filler
// per frame through a 64 KiB ring so that the ring wraps (and waits when the
// previous frame is still running); every frame copied out and checked.
void frames(core::CoreDevice& device, const core::RootSignature& root,
            core::PsoCache& cache, ID3DBlob* vs, ID3DBlob* ps) {
    constexpr UINT kFrames = 240;
    auto* d3d = device.device();
    Bench bench(d3d, kFrames);
    auto commands = need(core::CommandRing::create(d3d, 3), "command ring");
    auto ring = need(core::UploadRing::create(d3d, 64 * 1024), "upload ring");
    auto vb = need(core::DynamicBuffer::create(d3d, 4096, 8), "vertex buffer");
    core::ConstantShadow vs_constants(256);
    core::ConstantShadow ps_constants(224);

    core::PsoKey key;
    key.translator_version =
        0; // hand-written programs, not from the SM2 translator
    key.vertex.sha256 = digest_of(vs);
    key.pixel.sha256 = digest_of(ps);
    key.state = simple_state();
    std::vector<D3D12_INPUT_ELEMENT_DESC> elements;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    core::fill_pipeline_desc(
        key.state, root.object.Get(),
        {static_cast<const std::byte*>(vs->GetBufferPointer()),
         vs->GetBufferSize()},
        {static_cast<const std::byte*>(ps->GetBufferPointer()),
         ps->GetBufferSize()},
        elements, desc);
    auto* pso = need(cache.get(key, desc), "pipeline");

    auto colour_a = [](UINT f) {
        return std::array<std::uint32_t, 4>{(f * 7) % 256, (f * 13) % 256,
                                            (f * 29) % 256, 255};
    };
    auto colour_b = [](UINT f) {
        return std::array<std::uint32_t, 4>{(f * 11 + 50) % 256,
                                            (f * 3 + 100) % 256,
                                            (f * 17 + 150) % 256, 255};
    };
    auto to_float = [](const std::array<std::uint32_t, 4>& c) {
        return std::array<float, 4>{c[0] / 255.0F, c[1] / 255.0F, c[2] / 255.0F,
                                    c[3] / 255.0F};
    };
    std::uint64_t renames_seen = 0;
    bool noover_in_place = true;
    bool same_vs_address = true;
    for (UINT f = 0; f < kFrames; ++f) {
        auto* list = need(commands->begin(device), "begin");
        ring->retire(device.completed());
        if (f == 0) {
            bench.set_texture(device, *ring, list, 1, 1,
                              {rgba(255, 255, 255, 255)});
        }
        auto lock_a =
            need(vb->lock_waiting(device, core::kD3dLockDiscard, true),
                 "lock DISCARD");
        if (lock_a.decision.action == core::LockAction::rename) {
            ++renames_seen;
        }
        quad(reinterpret_cast<Vertex*>(lock_a.data), -1, 1, 0, -1);
        const float scale[4] = {1, 1, 0, 0};
        check(vs_constants.set(0, scale, 1), "vertex constants");
        const auto ca = to_float(colour_a(f));
        check(ps_constants.set(0, ca.data(), 1), "pixel constants A");
        const auto vs_address = need(
            ring->upload_constants(device, vs_constants, 1), "vs constants");
        const auto ps_address_a = need(
            ring->upload_constants(device, ps_constants, 1), "ps constants A");
        auto fixed = need(ring->allocate_waiting(device, 256, 256), "fixed");
        std::memset(fixed.cpu, 0, 256);
        (void)need(ring->allocate_waiting(device, 40 * 1024, 256), "filler");

        bench.bind(list, root.object.Get());
        list->SetPipelineState(pso);
        bench.clear(list);
        list->SetGraphicsRootConstantBufferView(core::kRootVertexConstants,
                                                vs_address);
        list->SetGraphicsRootConstantBufferView(core::kRootPixelConstants,
                                                ps_address_a);
        list->SetGraphicsRootConstantBufferView(core::kRootFixedState,
                                                fixed.gpu);
        const D3D12_VERTEX_BUFFER_VIEW view{vb->gpu_address(), vb->size(),
                                            sizeof(Vertex)};
        list->IASetVertexBuffers(0, 1, &view);
        list->DrawInstanced(6, 1, 0, 0);
        vb->mark_used(device.pending());

        auto lock_b =
            need(vb->lock(core::kD3dLockNoOverwrite, true, device.completed()),
                 "lock NOOVERWRITE");
        noover_in_place =
            noover_in_place &&
            lock_b.decision.action == core::LockAction::in_place &&
            lock_b.data == lock_a.data;
        quad(reinterpret_cast<Vertex*>(lock_b.data) + 6, 0, 1, 1, -1);
        const auto cb = to_float(colour_b(f));
        check(ps_constants.set(0, cb.data(), 1), "pixel constants B");
        // Same vertex constants in the same batch: the address is reused.
        const auto vs_again = need(
            ring->upload_constants(device, vs_constants, 1), "vs constants B");
        same_vs_address = same_vs_address && vs_again == vs_address;
        const auto ps_address_b = need(
            ring->upload_constants(device, ps_constants, 1), "ps constants B");
        list->SetGraphicsRootConstantBufferView(core::kRootPixelConstants,
                                                ps_address_b);
        list->DrawInstanced(6, 1, 6, 0);
        vb->mark_used(device.pending());
        bench.copy_out(list, f);
        ring->close(device.pending());
        (void)need(commands->submit(device), "submit");
    }
    need(device.wait_idle(), "wait idle");
    UINT good = 0;
    int printed = 0;
    for (UINT f = 0; f < kFrames; ++f) {
        const auto pixels = bench.image(f);
        const auto a = colour_a(f);
        const auto b = colour_b(f);
        const bool left =
            near_pixel(pixels[32 * kWidth + 16], rgba(a[0], a[1], a[2], a[3]));
        const bool right =
            near_pixel(pixels[32 * kWidth + 48], rgba(b[0], b[1], b[2], b[3]));
        if (left && right) {
            ++good;
        } else if (printed++ < 4) {
            std::fprintf(stderr, "  frame %u: left %08x right %08x\n", f,
                         pixels[32 * kWidth + 16], pixels[32 * kWidth + 48]);
        }
    }
    std::cout << "frames: " << good << "/" << kFrames << " exact, ring wraps "
              << ring->logic().wraps() << ", ring waits " << ring->waits()
              << ", constant uploads " << ring->constant_uploads()
              << ", reuses " << ring->constant_reuses() << ", vb versions "
              << vb->versions().version_count() << ", renames " << vb->renames()
              << ", CPU fence waits " << device.cpu_waits() << '\n';
    check(good == kFrames, "every frame shows quad A and quad B colours");
    check(noover_in_place, "NOOVERWRITE always writes the current version");
    check(ring->logic().wraps() > 0, "upload ring wrapped under pressure");
    check(same_vs_address && ring->constant_reuses() == kFrames,
          "unchanged vertex constants reused within the batch");
    check(ring->constant_uploads() == 3 * kFrames,
          "vertex constants uploaded once per batch, pixel ones per draw");
    check(vb->versions().version_count() <= 8, "versions bounded by 8");
    (void)renames_seen;
}

void pso_cache(bool warp, ID3DBlob* vs, ID3DBlob* ps) {
    const auto folder = work_folder(warp ? "pso-warp" : "pso-hardware");
    const auto file = folder / "pipelines.bin";
    core::PsoKey key;
    key.vertex.sha256 = digest_of(vs);
    key.pixel.sha256 = digest_of(ps);
    key.state = simple_state();
    auto pass = [&](bool alter_identity, const char* label,
                    core::PsoCacheState& state, core::PsoCacheStats& stats,
                    std::string& detail) {
        auto device = need(core::CoreDevice::create({warp, false}), label);
        auto root =
            need(core::create_d3d9_root_signature(device->device()), label);
        auto identity = device->cache_identity(2, root.version);
        if (alter_identity) {
            identity.driver_version ^= 1;
        }
        auto cache =
            need(core::PsoCache::open(device->device(), file, identity), label);
        state = cache->state();
        std::vector<D3D12_INPUT_ELEMENT_DESC> elements;
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        core::fill_pipeline_desc(
            key.state, root.object.Get(),
            {static_cast<const std::byte*>(vs->GetBufferPointer()),
             vs->GetBufferSize()},
            {static_cast<const std::byte*>(ps->GetBufferPointer()),
             ps->GetBufferSize()},
            elements, desc);
        auto* first = need(cache->get(key, desc), label);
        auto* again = need(cache->get(key, desc), label);
        check(first == again, "second request served from memory");
        (void)need(cache->save(), label);
        stats = cache->stats();
        detail = cache->detail();
        std::cout << label << ": state " << core::pso_cache_state_name(state)
                  << (cache->detail().empty() ? "" : " (") << cache->detail()
                  << (cache->detail().empty() ? "" : ")") << ", created "
                  << stats.created << ", library hits " << stats.library_hits
                  << ", stored " << stats.stored << '\n';
    };
    core::PsoCacheState state{};
    core::PsoCacheStats stats{};
    std::string first_detail;
    pass(false, "pipeline cache, first run", state, stats, first_detail);
    if (state == core::PsoCacheState::unsupported) {
        std::cout << "pipeline libraries unsupported on this adapter\n";
        check(stats.created == 1, "pipeline created without library");
        return;
    }
    check(state == core::PsoCacheState::absent, "first run starts empty");
    check(stats.created == 1 && stats.stored == 1 && stats.memory_hits == 1,
          "first run creates and stores one pipeline");
    check(std::filesystem::exists(file), "cache file written");
    pass(false, "pipeline cache, second device", state, stats, first_detail);
    check(state == core::PsoCacheState::loaded && stats.library_hits == 1 &&
              stats.created == 0,
          "second device loads the pipeline from the file");
    // Payload altered: refused by its checksum.
    {
        std::fstream io(file, std::ios::binary | std::ios::in | std::ios::out);
        io.seekp(-1, std::ios::end);
        io.put('Z');
    }
    std::string detail;
    pass(false, "pipeline cache, altered file", state, stats, detail);
    check(state == core::PsoCacheState::file_refused && detail == "checksum",
          "altered file refused by its checksum");
    pass(true, "pipeline cache, other driver identity", state, stats, detail);
    check(state == core::PsoCacheState::file_refused && detail == "identity" &&
              stats.created == 1,
          "file of another identity refused, pipeline created again");
    std::error_code error;
    std::filesystem::create_directories(folder / "repo" / ".git", error);
    auto device = need(core::CoreDevice::create({warp, false}), "device");
    auto refused = core::PsoCache::open(
        device->device(), folder / "repo" / "cache" / "pipelines.bin",
        device->cache_identity(2, 0x11));
    check(!refused && refused.error().result == E_ACCESSDENIED,
          "cache inside a Git work tree refused");
    std::filesystem::remove_all(folder, error);
}

std::vector<std::byte> bytes_of(ID3DBlob* blob) {
    const auto* data = static_cast<const std::byte*>(blob->GetBufferPointer());
    return {data, data + blob->GetBufferSize()};
}

// Pipelines of an earlier session built ahead of the draws, without
// the library of the driver.
void warm_up(bool warp, ID3DBlob* vs, ID3DBlob* ps) {
    const auto folder = work_folder(warp ? "warm-warp" : "warm-hardware");
    const auto file = folder / "pipelines.bin";
    auto device = need(core::CoreDevice::create({warp, false}), "warm device");
    auto root =
        need(core::create_d3d9_root_signature(device->device()), "warm root");
    const auto identity = device->cache_identity(2, root.version);
    const auto open = [&] {
        return need(core::PsoCache::open(device->device(), file, identity),
                    "warm cache");
    };
    core::PsoKey a;
    a.vertex.sha256 = digest_of(vs);
    a.pixel.sha256 = digest_of(ps);
    a.state = simple_state();
    auto b = a;
    b.state.cull_mode = 2;
    auto c = a;
    c.pixel.sha256[0] ^= 1; // a program the source does not have
    const auto vertex = bytes_of(vs);
    const auto pixel = bytes_of(ps);
    const auto get = [&](core::PsoCache& cache, const core::PsoKey& key) {
        std::vector<D3D12_INPUT_ELEMENT_DESC> elements;
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        core::fill_pipeline_desc(key.state, root.object.Get(), vertex, pixel,
                                 elements, desc);
        return need(cache.get(key, desc), "warm pipeline");
    };
    const auto load =
        [&](const core::PsoKey& key) -> std::optional<core::PsoPrograms> {
        if (key.pixel.sha256 != a.pixel.sha256) {
            return std::nullopt;
        }
        return core::PsoPrograms{vertex, pixel, {}};
    };
    const auto finished = [](core::PsoCache& cache) {
        for (int i = 0; i < 2000 && !cache.warm_up_state().finished; ++i) {
            Sleep(5);
        }
        return cache.warm_up_state();
    };
    {
        auto cache = open();
        cache->warm_up(root.object.Get(), load);
        check(cache->warm_up_state().finished &&
                  cache->warm_up_state().listed == 0,
              "nothing to build ahead without a list");
        (void)get(*cache, a);
        (void)get(*cache, b);
        (void)get(*cache, c);
        (void)get(*cache, a);
        check(need(cache->save(), "warm save"), "list written");
        check(!need(cache->save(), "warm save again"), "nothing new to write");
    }
    std::error_code error;
    std::filesystem::remove(file, error);
    {
        auto cache = open();
        check(cache->state() == core::PsoCacheState::absent ||
                  cache->state() == core::PsoCacheState::unsupported,
              "library of the driver gone");
        cache->warm_up(root.object.Get(), load);
        const auto w = finished(*cache);
        check(w.finished && w.listed == 3 && w.ready == 2 && w.skipped == 1 &&
                  w.failed == 0,
              "two pipelines built ahead, the third waits for its programs");
        const auto before = cache->stats();
        (void)get(*cache, b);
        (void)get(*cache, a);
        const auto after = cache->stats();
        check(before.created == 2 && after.created == 2 &&
                  after.memory_hits == before.memory_hits + 2,
              "the draws find them ready");
        (void)get(*cache, c);
        check(cache->stats().created == 3, "the third built by its draw");
        (void)need(cache->save(), "warm save of the second session");
    }
    std::filesystem::remove(file, error);
    {
        // The order of the last session: b, a, c. The loader holds b back:
        // the draw of a goes its way, then the one of b waits for the thread
        // or takes its place; either way each pipeline is built once.
        std::vector<core::PsoName> order;
        std::atomic<bool> hold{true};
        auto cache = open();
        cache->warm_up(root.object.Get(), [&](const core::PsoKey& key) {
            order.push_back(core::pso_name(key));
            for (int i = 0; i < 5000 && hold; ++i) {
                Sleep(1); // bounded: a failed check must not hang the test
            }
            return load(key);
        });
        auto* own = get(*cache, a);
        check(own != nullptr && cache->stats().created == 1,
              "a draw does not wait for the pipeline of another");
        hold = false;
        auto* shared = get(*cache, b);
        const auto w = finished(*cache);
        check(shared == get(*cache, b) && cache->stats().created == 2 &&
                  w.ready + w.skipped == 3 && w.failed == 0,
              "a pipeline asked for while it is built is built once");
        check(order.size() == 3 && order[0] == core::pso_name(b) &&
                  order[1] == core::pso_name(a) &&
                  order[2] == core::pso_name(c),
              "list in the order of the last session");
    }
    {
        // Closing during the warm-up waits for one pipeline at most.
        std::atomic<int> loads{0};
        auto cache = open();
        cache->warm_up(root.object.Get(), [&](const core::PsoKey& key) {
            ++loads;
            Sleep(200);
            return load(key);
        });
        while (loads == 0) {
            Sleep(1);
        }
        cache.reset();
        check(loads < 3, "warm-up ended with its cache");
    }
    std::filesystem::remove_all(folder, error);
}

void swap_chain(core::CoreDevice& device, const core::RootSignature&) {
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW cls{};
    cls.hInstance = instance;
    cls.lpfnWndProc = DefWindowProcW;
    cls.lpszClassName = L"TDUR_D3D12_Core_Test";
    RegisterClassW(&cls);
    // Never shown: no window appears on the desktop.
    const HWND window = CreateWindowExW(0, cls.lpszClassName,
                                        L"TDU-Recompilation D3D12 core test",
                                        WS_OVERLAPPEDWINDOW, 0, 0, 160, 120,
                                        nullptr, nullptr, instance, nullptr);
    if (window == nullptr) {
        throw std::runtime_error("CreateWindowExW");
    }
    {
        core::SwapChainOptions options;
        options.width = 160;
        options.height = 120;
        auto chain =
            need(core::DirectSwapChain::create(device, window, options),
                 "swap chain");
        DXGI_SWAP_CHAIN_DESC1 desc{};
        chain->object()->GetDesc1(&desc);
        UINT latency = 0;
        chain->object()->GetMaximumFrameLatency(&latency);
        check(desc.BufferCount == 3 &&
                  desc.SwapEffect == DXGI_SWAP_EFFECT_FLIP_DISCARD &&
                  (desc.Flags &
                   DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) != 0,
              "three flip buffers with a latency object");
        check(latency == 1, "maximum frame latency 1");
        auto commands =
            need(core::CommandRing::create(device.device(), 3), "commands");
        D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
        heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        heap_desc.NumDescriptors = core::DirectSwapChain::kBufferCount;
        ComPtr<ID3D12DescriptorHeap> heap;
        need_hr(device.device()->CreateDescriptorHeap(&heap_desc,
                                                      IID_PPV_ARGS(&heap)),
                "RTV heap");
        const UINT step = device.device()->GetDescriptorHandleIncrementSize(
            D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        int timeouts = 0;
        int occluded = 0;
        bool presents_ok = true;
        UINT start_count = 0;
        check(SUCCEEDED(chain->object()->GetLastPresentCount(&start_count)),
              "DXGI count before full-frame presentation");
        UINT shown = 0;
        std::array<bool, 3> seen{};
        for (int frame = 0; frame < 12; ++frame) {
            if (chain->wait_frame(500) == WAIT_TIMEOUT) {
                ++timeouts;
            }
            const auto index = chain->current_index();
            seen[index % 3] = true;
            auto* buffer = chain->buffer(index);
            auto rtv = heap->GetCPUDescriptorHandleForHeapStart();
            rtv.ptr += std::size_t{step} * index;
            device.device()->CreateRenderTargetView(buffer, nullptr, rtv);
            auto* list = need(commands->begin(device), "begin");
            transition(list, buffer, D3D12_RESOURCE_STATE_PRESENT,
                       D3D12_RESOURCE_STATE_RENDER_TARGET);
            const float colour[4] = {0.1F * static_cast<float>(frame), 0.2F,
                                     0.3F, 1};
            list->ClearRenderTargetView(rtv, colour, 0, nullptr);
            transition(list, buffer, D3D12_RESOURCE_STATE_RENDER_TARGET,
                       D3D12_RESOURCE_STATE_PRESENT);
            (void)need(commands->submit(device), "submit");
            auto presented = chain->present(0);
            if (!presented) {
                presents_ok = false;
                std::cerr << core::describe(presented.error()) << '\n';
            } else if (*presented == DXGI_STATUS_OCCLUDED) {
                ++occluded;
            } else if (*presented == S_OK) {
                ++shown;
            }
        }
        UINT end_count = 0;
        check(SUCCEEDED(chain->object()->GetLastPresentCount(&end_count)) &&
                  shown && end_count - start_count == shown,
              "one DXGI presentation per accepted frame");
        need(device.wait_idle(), "idle before resize");
        need(chain->resize(200, 150), "resize");
        chain->object()->GetDesc1(&desc);
        check(desc.Width == 200 && desc.Height == 150 && desc.BufferCount == 3,
              "resize keeps three buffers");
        check(presents_ok, "12 presents without failure");
        std::cout << "swap chain: tearing " << (chain->tearing() ? "yes" : "no")
                  << ", latency waits timed out " << timeouts
                  << "/12, occluded presents " << occluded
                  << ", buffer indices seen " << seen[0] + seen[1] + seen[2]
                  << "/3\n";
        need(device.wait_idle(), "idle");
    }
    DestroyWindow(window);
}

#if TDUR_D3D12CORE_DXC
namespace sm2 = tdur::render::d3d9sm2;
namespace fx = tdur::test::sm2;

struct Compiled {
    std::vector<std::byte> base;
    std::vector<std::byte> variant;
    sm2::Translation translation;
    core::Sha256 sha{};
};

Compiled compile_sm2(const sm2::DxcCompiler& dxc, const fx::Tokens& tokens,
                     const char* variant_macro,
                     const std::filesystem::path& cache_root,
                     core::ProgramVariant variant) {
    Compiled c;
    auto program = sm2::parse_program(tokens);
    if (!program) {
        throw std::runtime_error("parse " + program.error().detail);
    }
    auto t = sm2::translate_to_hlsl(*program);
    if (!t) {
        throw std::runtime_error("translate " + t.error().detail);
    }
    c.translation = *t;
    auto sha = core::program_sha256(tokens);
    if (!sha) {
        throw std::runtime_error("sha");
    }
    c.sha = *sha;
    auto write =
        [&](core::ProgramVariant v,
            const std::vector<std::pair<std::string, std::string>>& defines) {
            auto blob = dxc.compile(t->hlsl, t->target, defines);
            if (!blob) {
                throw std::runtime_error("DXC: " + blob.error());
            }
            // Stored and reloaded through the SM2 cache layout.
            const auto path = core::dxil_cache_path(
                cache_root, sm2::kTranslatorVersion, {c.sha, v});
            std::error_code error;
            std::filesystem::create_directories(path.parent_path(), error);
            {
                std::ofstream out(path, std::ios::binary);
                out.write(reinterpret_cast<const char*>(blob->data()),
                          static_cast<std::streamsize>(blob->size()));
            }
            std::ifstream in(path, std::ios::binary);
            std::vector<char> bytes((std::istreambuf_iterator<char>(in)),
                                    std::istreambuf_iterator<char>());
            std::vector<std::byte> back(bytes.size());
            std::memcpy(back.data(), bytes.data(), bytes.size());
            check(core::dxil_container_valid(back),
                  "DXIL read back from the SM2 layout is a signed container");
            return back;
        };
    c.base = write(core::ProgramVariant::base, {});
    c.variant = write(variant, {{variant_macro, "1"}});
    return c;
}

// Programs of the SM2 fixtures through translation, DXC, the root signature
// and a pipeline, then executed: D3D9 formulas, half-pixel rule, alpha test
// and user clip planes.
void sm2_chain(core::CoreDevice& device, const core::RootSignature& root) {
    const auto directory = sm2::find_windows_kit_dxc();
    if (!directory) {
        std::cout << "SM2 chain: SKIP, no DXC in the Windows Kits\n";
        return;
    }
    auto dxc = sm2::DxcCompiler::load(*directory);
    if (!dxc) {
        check(false, "DXC loads");
        return;
    }
    const auto folder = work_folder("sm2");
    const auto cache_root = folder / "dxil";
    auto vs = compile_sm2(*dxc, fx::vertex_transform_vs20(), "D3D9_CLIP_PLANES",
                          cache_root, core::ProgramVariant::clip);
    auto ps = compile_sm2(*dxc, fx::textured_ps20(), "D3D9_ALPHA_TEST",
                          cache_root, core::ProgramVariant::alpha);
    check(vs.translation.constants_used == 5 &&
              ps.translation.constants_used == 1,
          "constants used by the fixtures (c0-c4, c0)");

    auto* d3d = device.device();
    auto cache =
        need(core::PsoCache::open(
                 d3d, folder / "pipelines.bin",
                 device.cache_identity(sm2::kTranslatorVersion, root.version)),
             "SM2 pipeline cache");
    core::PipelineState state = simple_state();
    // vs_2_0 fixture: v0 POSITION0, v1 TEXCOORD0, declared float4.
    std::array<std::array<ID3D12PipelineState*, 2>, 2> pso{};
    bool linked = true;
    for (int v = 0; v < 2; ++v) {
        for (int p = 0; p < 2; ++p) {
            core::PsoKey key;
            key.translator_version = sm2::kTranslatorVersion;
            key.vertex = {vs.sha, v != 0 ? core::ProgramVariant::clip
                                         : core::ProgramVariant::base};
            key.pixel = {ps.sha, p != 0 ? core::ProgramVariant::alpha
                                        : core::ProgramVariant::base};
            key.state = state;
            std::vector<D3D12_INPUT_ELEMENT_DESC> elements;
            D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
            core::fill_pipeline_desc(
                state, root.object.Get(), v != 0 ? vs.variant : vs.base,
                p != 0 ? ps.variant : ps.base, elements, desc);
            auto made = cache->get(key, desc);
            if (!made) {
                linked = false;
                std::cerr << "  pipeline vs" << v << " ps" << p << ": "
                          << core::describe(made.error()) << '\n';
                continue;
            }
            pso[v][p] = *made;
        }
    }
    check(linked, "SM2 pairs link in a D3D12 pipeline: base, clip-plane "
                  "and alpha-test variants (4 pipelines)");
    if (!linked) {
        return;
    }

    auto commands = need(core::CommandRing::create(d3d, 3), "commands");
    auto ring = need(core::UploadRing::create(d3d, 1 << 20), "ring");
    auto vb = need(core::DynamicBuffer::create(d3d, 4096, 4), "vb");
    constexpr UINT kDraws = 8;
    Bench bench(d3d, kDraws);
    core::ConstantShadow vsc(256);
    core::ConstantShadow psc(224);
    const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    check(vsc.set(0, identity, 4), "c0-c3 identity");

    // Texture of the half-pixel trial: texel (x, y) = (4x, 4y, 0, 255).
    std::vector<std::uint32_t> ramp(kWidth * kHeight);
    for (UINT y = 0; y < kHeight; ++y) {
        for (UINT x = 0; x < kWidth; ++x) {
            ramp[y * kWidth + x] = rgba(4 * x, 4 * y, 0, 255);
        }
    }

    struct Draw {
        int vs_variant;
        int ps_variant;
        std::array<float, 4> colour;     // c4 of the vertex program
        std::array<float, 4> tint;       // c0 of the pixel program
        std::array<float, 2> half_pixel; // FixedState
        std::uint32_t alpha_func;        // FixedState
        float alpha_ref;
        std::uint32_t clip_mask;
        bool d3d9_screen_quad; // -0.5 .. 63.5 in pixels
        bool ramp_texture;
    };
    const auto hp = core::d3d9_half_pixel_offset(kWidth, kHeight);
    const std::array<float, 2> opposite{-hp[0], -hp[1]};
    const Draw draws[kDraws] = {
        // 0: D3D9 formula, 1x1 texture (200, 100, 50, 255).
        {0,
         0,
         {0.8F, 0.6F, 0.4F, 0.5F},
         {0.5F, 1, 0.75F, 1},
         hp,
         0,
         0,
         0,
         false,
         false},
        // 1, 2: texel to pixel mapping, core sign then the opposite sign.
        {0, 0, {1, 1, 1, 1}, {1, 1, 1, 1}, hp, 0, 0, 0, true, true},
        {0, 0, {1, 1, 1, 1}, {1, 1, 1, 1}, opposite, 0, 0, 0, true, true},
        // 3, 4, 5: alpha test NEVER, ALWAYS, GREATER 255 on alpha 255.
        {0, 1, {1, 1, 1, 1}, {1, 1, 1, 1}, hp, 1, 0, 0, false, false},
        {0, 1, {1, 1, 1, 1}, {1, 1, 1, 1}, hp, 8, 0, 0, false, false},
        {0, 1, {1, 1, 1, 1}, {1, 1, 1, 1}, hp, 5, 255, 0, false, false},
        // 6, 7: clip plane x >= 0 enabled, then the same variant disabled.
        {1, 0, {1, 1, 1, 1}, {1, 1, 1, 1}, hp, 0, 0, 1, false, false},
        {1, 0, {1, 1, 1, 1}, {1, 1, 1, 1}, hp, 0, 0, 0, false, false},
    };
    for (UINT i = 0; i < kDraws; ++i) {
        const auto& d = draws[i];
        auto* list = need(commands->begin(device), "begin");
        ring->retire(device.completed());
        if (i == 1 || i == 3) {
            // t0 is rewritten on the CPU: no earlier draw may still read it.
            need(device.wait_idle(), "idle before a new texture");
        }
        if (i == 0) {
            bench.set_texture(device, *ring, list, 1, 1,
                              {rgba(200, 100, 50, 255)});
        } else if (i == 1) {
            bench.set_texture(device, *ring, list, kWidth, kHeight, ramp);
        } else if (i == 3) {
            bench.set_texture(device, *ring, list, 1, 1,
                              {rgba(200, 100, 50, 255)});
        }
        auto locked =
            need(vb->lock_waiting(device, core::kD3dLockDiscard, true), "lock");
        auto* vertices = reinterpret_cast<Vertex*>(locked.data);
        if (d.d3d9_screen_quad) {
            const float dx = 1.0F / kWidth; // half a pixel in clip units
            const float dy = 1.0F / kHeight;
            quad(vertices, -1 - dx, 1 + dy, 1 - dx, -1 + dy);
        } else {
            quad(vertices, -1, 1, 1, -1);
        }
        check(vsc.set(4, d.colour.data(), 1), "c4");
        check(psc.set(0, d.tint.data(), 1), "ps c0");
        const auto vs_address = need(
            ring->upload_constants(device, vsc, vs.translation.constants_used),
            "vs constants");
        const auto ps_address = need(
            ring->upload_constants(device, psc, ps.translation.constants_used),
            "ps constants");
        sm2::FixedState fixed{};
        fixed.half_pixel = {d.half_pixel[0], d.half_pixel[1], 0, 0};
        fixed.clip_planes[0] = {1, 0, 0, 0};
        fixed.clip_mask = d.clip_mask;
        fixed.alpha_func = d.alpha_func;
        fixed.alpha_ref = d.alpha_ref;
        auto fixed_span =
            need(ring->allocate_waiting(device, 256, 256), "fixed state");
        std::memcpy(fixed_span.cpu, &fixed, sizeof(fixed));

        bench.bind(list, root.object.Get());
        list->SetPipelineState(pso[d.vs_variant][d.ps_variant]);
        bench.clear(list);
        list->SetGraphicsRootConstantBufferView(core::kRootVertexConstants,
                                                vs_address);
        list->SetGraphicsRootConstantBufferView(core::kRootPixelConstants,
                                                ps_address);
        list->SetGraphicsRootConstantBufferView(core::kRootFixedState,
                                                fixed_span.gpu);
        const D3D12_VERTEX_BUFFER_VIEW view{vb->gpu_address(), vb->size(),
                                            sizeof(Vertex)};
        list->IASetVertexBuffers(0, 1, &view);
        list->DrawInstanced(6, 1, 0, 0);
        vb->mark_used(device.pending());
        bench.copy_out(list, i);
        ring->close(device.pending());
        (void)need(commands->submit(device), "submit");
    }
    need(device.wait_idle(), "idle");

    // 0: r0 = tex * c0; r0.rgb = sat(r0 * v0) with v0 = c4 * 1.0:
    // (200/255 * 0.5 * 0.8, 100/255 * 0.6, 50/255 * 0.75 * 0.4, 1).
    const auto formula = bench.image(0);
    check(near_pixel(formula[32 * kWidth + 32], rgba(80, 60, 15, 255)),
          "vs_2_0 + ps_2_0 fixtures execute the D3D9 formulas");
    std::fprintf(stdout, "SM2 formula pixel %08x (want ff0f3c50)\n",
                 formula[32 * kWidth + 32]);
    auto exact = [&](UINT slot) {
        const auto pixels = bench.image(slot);
        UINT count = 0;
        for (UINT y = 0; y < kHeight; ++y) {
            for (UINT x = 0; x < kWidth; ++x) {
                count += pixels[y * kWidth + x] == ramp[y * kWidth + x];
            }
        }
        return count;
    };
    const auto core_sign = exact(1);
    const auto opposite_sign = exact(2);
    std::cout << "half pixel: (" << hp[0] * kWidth << "/W, " << hp[1] * kHeight
              << "/H) maps " << core_sign
              << "/4096 pixels to their texel, opposite sign " << opposite_sign
              << "/4096\n";
    check(core_sign == kWidth * kHeight,
          "D3D9 screen quad with the core half-pixel offset maps each pixel "
          "to its texel");
    check(opposite_sign < kWidth * kHeight / 2,
          "the opposite sign shifts the mapping by one texel");
    const auto never = bench.image(3);
    const auto always = bench.image(4);
    const auto greater = bench.image(5);
    const auto drawn = rgba(200, 100, 50, 255);
    check(never[32 * kWidth + 32] == 0, "alpha test NEVER discards");
    check(near_pixel(always[32 * kWidth + 32], drawn),
          "alpha test ALWAYS keeps");
    check(greater[32 * kWidth + 32] == 0,
          "alpha test GREATER 255 discards alpha 255");
    const auto clipped = bench.image(6);
    const auto unclipped = bench.image(7);
    check(clipped[32 * kWidth + 16] == 0 &&
              near_pixel(clipped[32 * kWidth + 48], drawn),
          "user clip plane x >= 0 keeps the right half only");
    check(near_pixel(unclipped[32 * kWidth + 16], drawn) &&
              near_pixel(unclipped[32 * kWidth + 48], drawn),
          "clip variant with CLIPPLANEENABLE 0 draws everything");
    std::error_code error;
    std::filesystem::remove_all(folder, error);
}
#endif

} // namespace

int main(int argc, char** argv) {
    bool warp = false;
    bool hardware = false;
    bool debug = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        warp = warp || a == "--warp";
        hardware = hardware || a == "--hardware";
        debug = debug || a == "--debug";
    }
    if (warp == hardware) {
        std::cerr << "usage: d3d12core_gpu_test --warp|--hardware [--debug]\n";
        return 2;
    }
    try {
        auto created = core::CoreDevice::create({warp, debug});
        if (!created) {
            if (hardware && created.error().result == DXGI_ERROR_NOT_FOUND) {
                std::cout << "SKIP: no hardware D3D12 adapter\n";
                return 77;
            }
            std::cerr << "FAIL: " << core::describe(created.error()) << '\n';
            return 1;
        }
        auto& device = **created;
        char name[128] = {};
        WideCharToMultiByte(CP_UTF8, 0, device.adapter().Description, -1, name,
                            static_cast<int>(sizeof(name) - 1), nullptr,
                            nullptr);
        std::cout << "adapter: " << name << ", driver 0x" << std::hex
                  << device.driver_version() << std::dec << ", "
                  << sizeof(void*) * 8 << "-bit process, debug layer "
                  << (device.debug_layer_active() ? "on" : "off") << '\n';
        auto vs = compile_fxc(kVertexSource, "vs_5_1");
        auto ps = compile_fxc(kPixelSource, "ps_5_1");
        root_signature(device);
        auto root = need(core::create_d3d9_root_signature(device.device()),
                         "root signature");
        dynamic_versions(device);
        {
            const auto folder = work_folder(warp ? "frames-warp" : "frames-hw");
            auto cache = need(
                core::PsoCache::open(device.device(), folder / "pipelines.bin",
                                     device.cache_identity(0, root.version)),
                "frame pipeline cache");
            frames(device, root, *cache, vs.Get(), ps.Get());
            std::error_code error;
            std::filesystem::remove_all(folder, error);
        }
        pso_cache(warp, vs.Get(), ps.Get());
        warm_up(warp, vs.Get(), ps.Get());
        swap_chain(device, root);
#if TDUR_D3D12CORE_DXC
        sm2_chain(device, root);
#endif
        const auto errors = device.debug_errors();
        if (device.debug_layer_active()) {
            if (errors != 0) {
                device.print_debug_messages();
            }
            check(errors == 0, "no error from the D3D12 debug layer");
        }
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    std::cout << checks << " checks, " << failures << " failures\n";
    return failures == 0 ? 0 : 1;
}
