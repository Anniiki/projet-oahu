#include "tdur/render/d3d12/hud_overlay.hpp"

#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace tdur::render::d3d12 {
namespace {

static_assert(sizeof(HudVertex) == 48);

ComPtr<ID3DBlob> Compile(std::string_view source, const char* entry,
                         const char* target) {
    ComPtr<ID3DBlob> bytes;
    ComPtr<ID3DBlob> errors;
    const auto status = D3DCompile(
        source.data(), source.size(), "TDU-Recompilation-hud", nullptr, nullptr,
        entry, target,
        D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS, 0,
        &bytes, &errors);
    if (FAILED(status) && errors) {
        throw std::runtime_error(
            std::string(static_cast<const char*>(errors->GetBufferPointer()),
                        errors->GetBufferSize()));
    }
    Check(status, "Compile HUD overlay shader");
    return bytes;
}

constexpr std::string_view Shader = R"(
cbuffer Frame : register(b0) { float4 frame; };
Texture2D<float4> source : register(t0);
SamplerState linearClamp : register(s0);
SamplerState linearWrap : register(s1);
SamplerState pointClamp : register(s2);
SamplerState pointWrap : register(s3);
struct Input { float2 position : POSITION; float2 uv : TEXCOORD0; float4 multiply : COLOR0; float4 add : COLOR1; };
struct Output { float4 position : SV_Position; float2 uv : TEXCOORD0; float4 multiply : COLOR0; float4 add : COLOR1; };
Output vs(Input input) {
    Output output;
    output.position = float4(input.position.x / frame.x * 2 - 1,
                             1 - input.position.y / frame.y * 2, 0, 1);
    output.uv = input.uv;
    output.multiply = input.multiply;
    output.add = input.add;
    return output;
}
float4 ps(Output input) : SV_Target {
    float4 texel = float4(1, 1, 1, 1);
    if (frame.z > 0.5) {
        float mode = frame.w >= 3.5 ? frame.w - 4 : frame.w;
        if (mode < 0.5) texel = source.SampleLevel(linearClamp, input.uv, 0);
        else if (mode < 1.5) texel = source.SampleLevel(linearWrap, input.uv, 0);
        else if (mode < 2.5) texel = source.SampleLevel(pointClamp, input.uv, 0);
        else texel = source.SampleLevel(pointWrap, input.uv, 0);
        if (frame.w >= 3.5) texel = float4(1, 1, 1, texel.r);
    }
    return saturate(texel * input.multiply + input.add);
}
)";

ComPtr<ID3D12DescriptorHeap> SrvHeap(ID3D12Device* device, uint32_t count) {
    D3D12_DESCRIPTOR_HEAP_DESC description{};
    description.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    description.NumDescriptors = count;
    description.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ComPtr<ID3D12DescriptorHeap> heap;
    Check(device->CreateDescriptorHeap(&description, IID_PPV_ARGS(&heap)),
          "Create HUD texture heap");
    return heap;
}

D3D12_STATIC_SAMPLER_DESC Sampler(uint32_t reg, bool point, bool wrap) {
    D3D12_STATIC_SAMPLER_DESC s{};
    s.Filter = point ? D3D12_FILTER_MIN_MAG_MIP_POINT
                     : D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    const auto mode = wrap ? D3D12_TEXTURE_ADDRESS_MODE_WRAP
                           : D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    s.AddressU = mode;
    s.AddressV = mode;
    s.AddressW = mode;
    s.MaxLOD = D3D12_FLOAT32_MAX;
    s.ShaderRegister = reg;
    s.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    return s;
}

} // namespace

struct HudOverlay::Impl {
    NativeDevice& native;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> pipeline;
    ComPtr<ID3D12DescriptorHeap> heap;
    std::vector<ComPtr<ID3D12Resource>> textures;
    ComPtr<ID3D12Resource> ring;
    std::byte* mapped{};
    uint32_t increment{};
    std::vector<HudVertex> vertices;
    std::vector<HudDraw> draws;

    explicit Impl(NativeDevice& owner) : native(owner) {
        auto* device = native.device();
        if (!device)
            throw std::invalid_argument("HUD overlay needs a NativeDevice");
        increment = device->GetDescriptorHandleIncrementSize(
            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        D3D12_DESCRIPTOR_RANGE range{};
        range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        range.NumDescriptors = 1;
        std::array<D3D12_ROOT_PARAMETER, 2> parameters{};
        parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        parameters[0].Constants.Num32BitValues = 4;
        parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        parameters[1].ParameterType =
            D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        parameters[1].DescriptorTable = {1, &range};
        parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        const std::array<D3D12_STATIC_SAMPLER_DESC, 4> samplers{
            Sampler(0, false, false), Sampler(1, false, true),
            Sampler(2, true, false), Sampler(3, true, true)};
        D3D12_ROOT_SIGNATURE_DESC description{};
        description.NumParameters = UINT(parameters.size());
        description.pParameters = parameters.data();
        description.NumStaticSamplers = UINT(samplers.size());
        description.pStaticSamplers = samplers.data();
        description.Flags =
            D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
        ComPtr<ID3DBlob> signature;
        ComPtr<ID3DBlob> errors;
        Check(D3D12SerializeRootSignature(&description,
                                          D3D_ROOT_SIGNATURE_VERSION_1,
                                          &signature, &errors),
              "Serialize HUD root signature");
        Check(device->CreateRootSignature(0, signature->GetBufferPointer(),
                                          signature->GetBufferSize(),
                                          IID_PPV_ARGS(&root)),
              "Create HUD root signature");
        const auto vertex = Compile(Shader, "vs", "vs_5_0");
        const auto pixel = Compile(Shader, "ps", "ps_5_0");
        const D3D12_INPUT_ELEMENT_DESC inputs[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0,
             D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8,
             D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16,
             D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"COLOR", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32,
             D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
        pso.pRootSignature = root.Get();
        pso.VS = {vertex->GetBufferPointer(), vertex->GetBufferSize()};
        pso.PS = {pixel->GetBufferPointer(), pixel->GetBufferSize()};
        pso.InputLayout = {inputs, UINT(std::size(inputs))};
        pso.SampleMask = UINT_MAX;
        pso.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pso.RasterizerState.DepthClipEnable = TRUE;
        auto& blend = pso.BlendState.RenderTarget[0];
        blend.BlendEnable = TRUE;
        blend.SrcBlend = D3D12_BLEND_SRC_ALPHA;
        blend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
        blend.BlendOp = D3D12_BLEND_OP_ADD;
        blend.SrcBlendAlpha = D3D12_BLEND_ONE;
        blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
        blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        blend.LogicOp = D3D12_LOGIC_OP_NOOP;
        blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        auto& depth = pso.DepthStencilState;
        depth.DepthEnable = FALSE;
        depth.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        depth.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        depth.FrontFace = {D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP,
                           D3D12_STENCIL_OP_KEEP, D3D12_COMPARISON_FUNC_ALWAYS};
        depth.BackFace = depth.FrontFace;
        pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pso.NumRenderTargets = 1;
        pso.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        pso.DSVFormat = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
        pso.SampleDesc.Count = 1;
        Check(
            device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&pipeline)),
            "Create HUD overlay pipeline");
        heap = SrvHeap(device, 1);
        NullView(device, 0);
        const uint64_t bytes = uint64_t(NativeDevice::FrameCount) *
                               MaxVertices * sizeof(HudVertex);
        ring = CreateBuffer(device, bytes, D3D12_HEAP_TYPE_UPLOAD);
        const D3D12_RANGE noRead{0, 0};
        Check(ring->Map(0, &noRead, reinterpret_cast<void**>(&mapped)),
              "Map HUD vertex ring");
    }

    // Slot 0: a null SRV (reads 0); plain draws never sample it (frame.z=0).
    void NullView(ID3D12Device* device, uint32_t slot) {
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        view.Texture2D.MipLevels = 1;
        auto handle = heap->GetCPUDescriptorHandleForHeapStart();
        handle.ptr += SIZE_T(slot) * increment;
        device->CreateShaderResourceView(nullptr, &view, handle);
    }
};

HudOverlay::HudOverlay(NativeDevice& device)
    : impl_(std::make_unique<Impl>(device)) {}

HudOverlay::~HudOverlay() = default;

void HudOverlay::upload_textures(std::span<const HudImage> images) {
    auto& state = *impl_;
    if (state.native.recording())
        throw std::logic_error("HUD texture upload needs an idle device");
    if (images.size() > MaxTextures)
        throw std::invalid_argument("HUD texture collection over budget");
    auto* device = state.native.device();
    for (const auto& image : images) {
        if (!image.width || !image.height || image.width > 4096 ||
            image.height > 4096 ||
            image.pixels.size() != size_t(image.width) * image.height * 4)
            throw std::invalid_argument("HUD texture size is not RGBA8");
    }
    state.native.waitForIdle();
    auto heap = SrvHeap(device, uint32_t(images.size()) + 1);
    state.heap = heap;
    state.NullView(device, 0);
    std::vector<ComPtr<ID3D12Resource>> textures;
    std::vector<ComPtr<ID3D12Resource>> uploads;
    std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints;
    for (size_t i = 0; i < images.size(); ++i) {
        const auto& image = images[i];
        D3D12_RESOURCE_DESC description{};
        description.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        description.Width = image.width;
        description.Height = image.height;
        description.DepthOrArraySize = 1;
        description.MipLevels = 1;
        description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        description.SampleDesc.Count = 1;
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        UINT64 allocation = 0;
        device->GetCopyableFootprints(&description, 0, 1, 0, &footprint,
                                      nullptr, nullptr, &allocation);
        D3D12_HEAP_PROPERTIES properties{};
        properties.Type = D3D12_HEAP_TYPE_DEFAULT;
        ComPtr<ID3D12Resource> texture;
        Check(device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE,
                                              &description,
                                              D3D12_RESOURCE_STATE_COPY_DEST,
                                              nullptr, IID_PPV_ARGS(&texture)),
              "Create HUD texture");
        auto upload = CreateBuffer(device, allocation, D3D12_HEAP_TYPE_UPLOAD);
        std::byte* target = nullptr;
        const D3D12_RANGE noRead{0, 0};
        Check(upload->Map(0, &noRead, reinterpret_cast<void**>(&target)),
              "Map HUD texture upload");
        for (uint32_t row = 0; row < image.height; ++row)
            std::memcpy(target + footprint.Offset +
                            uint64_t(row) * footprint.Footprint.RowPitch,
                        image.pixels.data() + uint64_t(row) * image.width * 4,
                        size_t(image.width) * 4);
        const D3D12_RANGE written{0, SIZE_T(allocation)};
        upload->Unmap(0, &written);
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        view.Texture2D.MipLevels = 1;
        auto handle = heap->GetCPUDescriptorHandleForHeapStart();
        handle.ptr += SIZE_T(i + 1) * state.increment;
        device->CreateShaderResourceView(texture.Get(), &view, handle);
        textures.push_back(std::move(texture));
        uploads.push_back(std::move(upload));
        footprints.push_back(footprint);
    }
    if (!images.empty()) {
        auto* commands = state.native.beginFrame();
        for (size_t i = 0; i < images.size(); ++i) {
            state.native.retain(textures[i].Get());
            state.native.retain(uploads[i].Get());
            D3D12_TEXTURE_COPY_LOCATION destination{};
            destination.pResource = textures[i].Get();
            destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            D3D12_TEXTURE_COPY_LOCATION source{};
            source.pResource = uploads[i].Get();
            source.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            source.PlacedFootprint = footprints[i];
            commands->CopyTextureRegion(&destination, 0, 0, 0, &source,
                                        nullptr);
            Transition(commands, textures[i].Get(),
                       D3D12_RESOURCE_STATE_COPY_DEST,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }
        state.native.wait(state.native.submit());
    }
    state.textures = std::move(textures);
}

void HudOverlay::set_frame(std::span<const HudVertex> vertices,
                           std::span<const HudDraw> draws) {
    auto& state = *impl_;
    if (vertices.size() > MaxVertices || draws.size() > MaxDraws)
        throw std::invalid_argument("HUD frame over budget");
    for (const auto& draw : draws) {
        if (draw.vertex_count % 3 ||
            uint64_t(draw.first_vertex) + draw.vertex_count > vertices.size())
            throw std::invalid_argument("HUD draw outside its vertices");
        if (draw.texture && *draw.texture >= state.textures.size())
            throw std::invalid_argument("HUD draw names no texture");
    }
    for (const auto& v : vertices) {
        if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.u) ||
            !std::isfinite(v.v))
            throw std::invalid_argument("HUD vertex is not finite");
    }
    state.vertices.assign(vertices.begin(), vertices.end());
    state.draws.assign(draws.begin(), draws.end());
}

void HudOverlay::record(ID3D12GraphicsCommandList* commands, uint32_t width,
                        uint32_t height) {
    auto& state = *impl_;
    if (state.draws.empty() || !width || !height)
        return;
    const uint64_t segment =
        uint64_t(state.native.frameIndex()) * MaxVertices * sizeof(HudVertex);
    std::memcpy(state.mapped + segment, state.vertices.data(),
                state.vertices.size() * sizeof(HudVertex));
    state.native.retain(state.root.Get());
    state.native.retain(state.pipeline.Get());
    state.native.retain(state.heap.Get());
    state.native.retain(state.ring.Get());
    for (const auto& texture : state.textures)
        state.native.retain(texture.Get());
    const D3D12_VIEWPORT viewport{0, 0, float(width), float(height), 0, 1};
    const D3D12_RECT scissor{0, 0, LONG(width), LONG(height)};
    commands->RSSetViewports(1, &viewport);
    commands->RSSetScissorRects(1, &scissor);
    commands->SetGraphicsRootSignature(state.root.Get());
    ID3D12DescriptorHeap* heaps[] = {state.heap.Get()};
    commands->SetDescriptorHeaps(1, heaps);
    commands->SetPipelineState(state.pipeline.Get());
    commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    D3D12_VERTEX_BUFFER_VIEW view{};
    view.BufferLocation = state.ring->GetGPUVirtualAddress() + segment;
    view.SizeInBytes = UINT(state.vertices.size() * sizeof(HudVertex));
    view.StrideInBytes = sizeof(HudVertex);
    commands->IASetVertexBuffers(0, 1, &view);
    const auto base = state.heap->GetGPUDescriptorHandleForHeapStart();
    for (const auto& draw : state.draws) {
        if (!draw.vertex_count)
            continue;
        const float mode = float((draw.point ? 2 : 0) + (draw.clamp ? 0 : 1) +
                                 (draw.luminance_alpha ? 4 : 0));
        const std::array<float, 4> constants{float(width), float(height),
                                             draw.texture ? 1.0f : 0.0f, mode};
        commands->SetGraphicsRoot32BitConstants(0, 4, constants.data(), 0);
        auto handle = base;
        handle.ptr +=
            UINT64(draw.texture ? *draw.texture + 1 : 0) * state.increment;
        commands->SetGraphicsRootDescriptorTable(1, handle);
        commands->DrawInstanced(draw.vertex_count, 1, draw.first_vertex, 0);
    }
}

} // namespace tdur::render::d3d12
