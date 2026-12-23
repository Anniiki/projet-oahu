#include "tdur/render/d3d12/mesh_viewer.hpp"

#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <string_view>

namespace tdur::render::d3d12 {
namespace {
constexpr uint64_t MaxBytes = 256ULL * 1024 * 1024;
static_assert(sizeof(MeshVertex) == 48);
static_assert(offsetof(MeshVertex, color) == 12);
static_assert(offsetof(MeshVertex, texcoord) == 28);
static_assert(offsetof(MeshVertex, placement) == 36);

uint64_t ImageBytes(uint32_t width, uint32_t height) {
    const uint64_t bytes = uint64_t(width) * height * 4;
    if (!width || !height || width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
        height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION || bytes > MaxBytes) {
        throw std::invalid_argument(
            "Mesh viewer target exceeds bounded RGBA8 dimensions");
    }
    return bytes;
}

ComPtr<ID3DBlob> Compile(std::string_view source, const char* target) {
    ComPtr<ID3DBlob> bytes;
    ComPtr<ID3DBlob> errors;
    const auto status = D3DCompile(
        source.data(), source.size(), "TDU-Recompilation-mesh-resource-viewer",
        nullptr, nullptr, "main", target,
        D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS, 0,
        &bytes, &errors);
    if (FAILED(status) && errors) {
        throw std::runtime_error(
            std::string(static_cast<const char*>(errors->GetBufferPointer()),
                        errors->GetBufferSize()));
    }
    Check(status, "Compile mesh-resource shader");
    return bytes;
}

ComPtr<ID3D12Resource> Surface(ID3D12Device* device, uint32_t width,
                               uint32_t height, bool depth) {
    D3D12_RESOURCE_DESC description{};
    description.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    description.Width = width;
    description.Height = height;
    description.DepthOrArraySize = 1;
    description.MipLevels = 1;
    description.Format =
        depth ? DXGI_FORMAT_D32_FLOAT_S8X24_UINT : DXGI_FORMAT_R8G8B8A8_UNORM;
    description.SampleDesc.Count = 1;
    description.Flags = depth ? D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL
                              : D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_CLEAR_VALUE clear{};
    clear.Format = description.Format;
    if (depth) {
        clear.DepthStencil.Depth = 1;
    } else {
        clear.Color[3] = 1;
    }
    ComPtr<ID3D12Resource> resource;
    Check(device->CreateCommittedResource(
              &heap, D3D12_HEAP_FLAG_NONE, &description,
              depth ? D3D12_RESOURCE_STATE_DEPTH_WRITE
                    : D3D12_RESOURCE_STATE_RENDER_TARGET,
              &clear, IID_PPV_ARGS(&resource)),
          "Create mesh viewer surface");
    return resource;
}

ComPtr<ID3D12DescriptorHeap> Heap(ID3D12Device* device,
                                  D3D12_DESCRIPTOR_HEAP_TYPE type,
                                  uint32_t count = 1, bool visible = false) {
    D3D12_DESCRIPTOR_HEAP_DESC description{};
    description.Type = type;
    description.NumDescriptors = count;
    description.Flags = visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE
                                : D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    ComPtr<ID3D12DescriptorHeap> result;
    Check(device->CreateDescriptorHeap(&description, IID_PPV_ARGS(&result)),
          "Create mesh descriptor heap");
    return result;
}

D3D12_FILTER_TYPE Filter(MeshTextureFilter value) {
    switch (value) {
    case MeshTextureFilter::point:
        return D3D12_FILTER_TYPE_POINT;
    case MeshTextureFilter::linear:
        return D3D12_FILTER_TYPE_LINEAR;
    }
    throw std::invalid_argument("Unknown mesh texture filter");
}

D3D12_TEXTURE_ADDRESS_MODE Address(MeshAddressMode value) {
    switch (value) {
    case MeshAddressMode::wrap:
        return D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    case MeshAddressMode::clamp:
        return D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    case MeshAddressMode::mirror:
        return D3D12_TEXTURE_ADDRESS_MODE_MIRROR;
    case MeshAddressMode::border:
        return D3D12_TEXTURE_ADDRESS_MODE_BORDER;
    }
    throw std::invalid_argument("Unknown mesh texture address mode");
}

D3D12_SAMPLER_DESC SamplerDescription(const MeshSampler& sampler) {
    auto mip = D3D12_FILTER_TYPE_POINT;
    switch (sampler.mip_filter) {
    case MeshMipFilter::none:
    case MeshMipFilter::point:
        break;
    case MeshMipFilter::linear:
        mip = D3D12_FILTER_TYPE_LINEAR;
        break;
    default:
        throw std::invalid_argument("Unknown mesh mip filter");
    }
    D3D12_SAMPLER_DESC description{};
    description.Filter = D3D12_ENCODE_BASIC_FILTER(
        Filter(sampler.min_filter), Filter(sampler.mag_filter), mip,
        D3D12_FILTER_REDUCTION_TYPE_STANDARD);
    description.AddressU = Address(sampler.address_u);
    description.AddressV = Address(sampler.address_v);
    description.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    for (size_t i = 0; i < sampler.border_rgba.size(); ++i) {
        const auto value = sampler.border_rgba[i];
        if (!std::isfinite(value) || value < 0 || value > 1) {
            throw std::invalid_argument(
                "Mesh sampler border must be finite RGBA in [0,1]");
        }
        description.BorderColor[i] = value;
    }
    description.MaxAnisotropy = 1;
    description.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    // NONE is an explicit base-level-only policy, not a substituted unknown
    // filter. An SRV's mip count bounds POINT/LINEAR to uploaded levels.
    description.MaxLOD =
        sampler.mip_filter == MeshMipFilter::none ? 0.0f : D3D12_FLOAT32_MAX;
    return description;
}

D3D12_CPU_DESCRIPTOR_HANDLE CpuHandle(ID3D12DescriptorHeap* heap,
                                      uint32_t index, uint32_t increment) {
    auto handle = heap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += SIZE_T(index) * increment;
    return handle;
}

D3D12_GPU_DESCRIPTOR_HANDLE GpuHandle(ID3D12DescriptorHeap* heap,
                                      uint32_t index, uint32_t increment) {
    auto handle = heap->GetGPUDescriptorHandleForHeapStart();
    handle.ptr += UINT64(index) * increment;
    return handle;
}

void NullTexture(ID3D12Device* device, ID3D12DescriptorHeap* heap) {
    D3D12_SHADER_RESOURCE_VIEW_DESC description{};
    description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    description.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    description.Shader4ComponentMapping =
        D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    description.Texture2D.MipLevels = 1;
    device->CreateShaderResourceView(
        nullptr, &description, heap->GetCPUDescriptorHandleForHeapStart());
}

class DefaultSamplerHeapFactory final : public MeshSamplerHeapFactory {
  public:
    HRESULT create(ID3D12Device* device,
                   const D3D12_DESCRIPTOR_HEAP_DESC& description,
                   ID3D12DescriptorHeap** heap) noexcept override {
        return device->CreateDescriptorHeap(&description, IID_PPV_ARGS(heap));
    }
};
} // namespace

struct MeshViewer::Impl {
    NativeDevice& native;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> pipeline, transparent, mask, reflected,
        reflectedGlass;
    ComPtr<ID3D12DescriptorHeap> rtvHeap;
    ComPtr<ID3D12DescriptorHeap> dsvHeap;
    ComPtr<ID3D12DescriptorHeap> srvHeap;
    std::vector<ComPtr<ID3D12Resource>> textures;
    uint32_t srvIncrement{};
    uint32_t samplerIncrement{};
    ComPtr<ID3D12Resource> vertexBuffer;
    ComPtr<ID3D12Resource> indexBuffer;
    ComPtr<ID3D12Resource> depth, offscreen;
    D3D12_VERTEX_BUFFER_VIEW vertices{};
    D3D12_INDEX_BUFFER_VIEW indices{};
    uint32_t indexCount{};

    struct PreparedSamplers {
        ComPtr<ID3D12DescriptorHeap> heap;
        std::unique_ptr<uint32_t[]> perDraw;
        std::array<MeshSampler, MeshViewer::MaxSamplers> unique{};
        uint32_t drawCount{}, samplerCount{}, capacity{};
    };
    static constexpr uint32_t NoTexture = MeshViewer::MaxSamplers;
    std::unique_ptr<PreparedSamplers> samplerCache =
        std::make_unique<PreparedSamplers>();
    std::unique_ptr<PreparedSamplers> samplerWorkspace =
        std::make_unique<PreparedSamplers>();
    std::shared_ptr<MeshSamplerHeapFactory> samplerHeapFactory;
    MeshSamplerCacheMetrics samplerMetrics;
    bool hasSamplerLayout{}, preparingSamplerLayout{};
    MeshOverlay* overlay{};

    Impl(NativeDevice& owner, std::shared_ptr<MeshSamplerHeapFactory> factory)
        : native(owner), samplerHeapFactory(std::move(factory)) {
        auto* device = native.device();
        if (!device || !samplerHeapFactory) {
            throw std::invalid_argument("MeshViewer needs initialized "
                                        "NativeDevice and sampler factory");
        }
        rtvHeap = Heap(device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        dsvHeap = Heap(device, D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
        srvHeap = Heap(device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1, true);
        NullTexture(device, srvHeap.Get());
        srvIncrement = device->GetDescriptorHandleIncrementSize(
            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        samplerIncrement = device->GetDescriptorHandleIncrementSize(
            D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
        std::array<D3D12_DESCRIPTOR_RANGE, 3> ranges{};
        ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
        std::array<D3D12_ROOT_PARAMETER, 4> parameters{};
        ranges[2].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        ranges[2].BaseShaderRegister = 1;
        parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        parameters[0].Constants.Num32BitValues = 32;
        parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        for (size_t i = 0; i < ranges.size(); ++i) {
            ranges[i].NumDescriptors = 1;
            ranges[i].OffsetInDescriptorsFromTableStart =
                D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
            parameters[i + 1].ParameterType =
                D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            parameters[i + 1].DescriptorTable = {1, &ranges[i]};
            parameters[i + 1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        }
        D3D12_ROOT_SIGNATURE_DESC description{};
        description.NumParameters = UINT(parameters.size());
        description.pParameters = parameters.data();
        description.Flags =
            D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
        ComPtr<ID3DBlob> signature;
        ComPtr<ID3DBlob> errors;
        Check(D3D12SerializeRootSignature(&description,
                                          D3D_ROOT_SIGNATURE_VERSION_1,
                                          &signature, &errors),
              "Serialize mesh root signature");
        Check(device->CreateRootSignature(0, signature->GetBufferPointer(),
                                          signature->GetBufferSize(),
                                          IID_PPV_ARGS(&root)),
              "Create mesh root signature");
        const auto vertex = Compile(R"(
cbuffer Inspection : register(b0) { row_major float4x4 transform; float4 options; float4 illumination; float4 mapX; float4 mapZ; };
struct Output { float4 position : SV_Position; float4 color : COLOR0; float3 local : TEXCOORD0; float2 uv : TEXCOORD1; nointerpolation float distanceZ : TEXCOORD2; };
Output main(float3 position : POSITION, float4 color : COLOR0, float2 uv : TEXCOORD0, float3 anchor : TEXCOORD1) {
    Output output;
    output.position = mul(float4(position, 1), transform);
    output.color = color;
    output.local = position;
    if(options.z==1){
        output.local=output.position.xyz;
        output.position=float4(position.xy,0.999999,1);
    }
    output.distanceZ = mul(float4(anchor,1),transform).w;
    output.uv = uv;
    return output;
})",
                                    "vs_5_0");
        const auto pixel = Compile(R"(
cbuffer Inspection : register(b0) { row_major float4x4 transform; float4 options; float4 illumination; float4 mapX; float4 mapZ; };
Texture2D<float4> source : register(t0);
Texture2D<float4> castMap : register(t1);
SamplerState sourceSampler : register(s0);
float hashCell(float2 p) {
    float3 v = frac(float3(p.xyx)*float3(.1031,.11369,.13787));
    v += dot(v,v.yzx + 19.19);
    return frac((v.x+v.y)*v.z);
}
float noise2(float2 p) {
    float2 i=floor(p), f=frac(p);
    f=f*f*(3-2*f);
    return lerp(lerp(hashCell(i),hashCell(i+float2(1,0)),f.x),
                lerp(hashCell(i+float2(0,1)),hashCell(i+1),f.x),f.y);
}
static const float3 horizonTint = float3(.81,.90,.96);
float3 daylightSky(float3 ray) {
    float3 sun=normalize(illumination.xyz);
    float glow=saturate(dot(ray,sun));
    float h=saturate(ray.y);
    float3 sky=lerp(horizonTint,float3(.055,.32,.67),
                    1-exp2(-4.3*h));
    sky+=float3(.38,.28,.18)*pow(glow,12);
    float2 p=ray.xz*(2.5 / max(.06,h))+float2(3.4,1.7);
    float n=.5*noise2(p)+.265*noise2(p*2.15)+.15*noise2(p*4.3)
            +.085*noise2(p*8.6);
    float cloud=smoothstep(.47,.67,n)*smoothstep(.035,.18,h);
    sky=lerp(sky,lerp(float3(.74,.82,.91),float3(1,.994,.96),
                      saturate((.79-n)*4+glow*.48)),cloud);
    sky+=float3(1,.9,.72)*(pow(glow,220)*.55+smoothstep(.99976,.99988,glow));
    return lerp(horizonTint,sky,smoothstep(0,.035,h));
}

float4 main(float4 position : SV_Position, float4 color : COLOR0, float3 local : TEXCOORD0, float2 uv : TEXCOORD1, nointerpolation float distanceZ : TEXCOORD2) : SV_Target {
    if(options.z==1)return float4(daylightSky(normalize(local)),1);
    if(options.z==6){
        float2 delta=uv*2-1;
        float falloff=saturate(1-dot(delta,delta));
        return float4(.025,.037,.052,.65*saturate(falloff*2.15));
    }
    if(options.z==5){
        float depth=position.w;
        float2 p=local.xz*(6.2831853/512);
        float ripple=sin(dot(p,float2(87,264)))+.45*sin(dot(p,float2(251,-81)));
        float glint=pow(saturate(ripple*.68),8)*exp2(-depth*.011);
        float3 water=lerp(float3(.018,.47,.54),float3(.025,.25,.45),saturate(depth*.005));
        water+=float3(.56,.74,.72)*glint;
        // The ocean is a horizontal plane. At car height even a 200 m
        // fade fits in just a few pixels. Also taper by the grazing angle.
        float3 eyeRow=transform._m03_m13_m23;
        float3 rightRow=transform._m00_m10_m20;
        float3 upRow=transform._m01_m11_m21;
        float4 projected=mul(float4(local,1),transform);
        float3 ray=eyeRow*projected.w
            +rightRow*(projected.x/max(dot(rightRow,rightRow),1e-8))
            +upRow*(projected.y/max(dot(upRow,upRow),1e-8));
        float elevation=abs(ray.y)*rsqrt(max(dot(ray,ray),1e-8));
        float visible=exp2(-depth*.0016)*smoothstep(0,.043,elevation);
        return float4(lerp(horizonTint,water,visible),1);
    }
    if (options.y > 0.5) {
        color *= source.Sample(sourceSampler, uv);
    }
    if(options.z>=2){
        float3 n=cross(ddx(local),ddy(local));
        n*=rsqrt(max(dot(n,n),1e-20));
        float3 sun=normalize(illumination.xyz);
        float diffuse=abs(dot(n,sun));
        float3 ambient=float3(.26098,.26127,.26221)+float3(.18,.22,.29)*(.64+.36*abs(n.y));
        float3 lit=color.rgb*(ambient+diffuse*float3(.96809,.96856,.82286));
        if(illumination.w>0){
            float4 pointLocal=float4(local,1);
            float2 tile=float2(dot(pointLocal,mapX),dot(pointLocal,mapZ));
            float2 px=tile-.5;
            int2 cell=int2(floor(px));
            float2 f=frac(px);
            float a=lerp(castMap.Load(int3(cell,0)).r,castMap.Load(int3(cell+int2(1,0),0)).r,f.x);
            float b=lerp(castMap.Load(int3(cell+int2(0,1),0)).r,castMap.Load(int3(cell+1,0)).r,f.x);
            float contact=lerp(a,b,f.y)*(1-smoothstep(115.0,210.0,position.w));
            lit*=lerp(float3(1,1,1),float3(.48,.55,.65),contact);
        }
        if(options.z==7) {
            float3 tint=lerp(float3(.085,.18,.26),float3(.64,.83,.94),abs(n.y));
            return float4(lerp(tint,color.rgb,.18),.37);
        }
        if(options.z==4) {
            // Mip coverage of narrow leaves. Keep the fully transparent cut.
            clip(color.a-.24);
            if(options.w>0) {
                // Screen-door crossfade with complementary samples. No
                // order-dependent blending or frame-number noise.
                float blend=smoothstep(85.0,165.0,distanceZ);
                float threshold=frac(52.982 * frac(dot(floor(position.xy),
                                                       float2(.06711,.005837))));
                if(options.w==1 && threshold < blend) discard;
                if(options.w==2 && threshold >= blend) discard;
            }
            lit=color.rgb*(float3(.65,.71,.76)+diffuse*float3(.49,.43,.33));
            // Lift only very dark masked texels, not untextured models.
            if(options.y>.5 && color.a<.99)
                lit=max(lit,float3(.065,.105,.04));
        }
        if(options.z==3) {
            // Recover a local eye ray from the three projection columns.
            float4 c=mul(float4(local,1),transform);
            float3 x=transform._m00_m10_m20;
            float3 y=transform._m01_m11_m21;
            float3 z=transform._m03_m13_m23;
            float3 v=x*c.x/max(dot(x,x),1e-8)+y*c.y/max(dot(y,y),1e-8)+z*c.w;
            v*=rsqrt(max(dot(v,v),1e-8));
            float3 r=reflect(v,n);
            float shine=pow(saturate(dot(r,sun)),80);
            float grazing=pow(1-saturate(abs(dot(n,v))),4);
            float3 env=lerp(float3(.15,.16,.13),float3(.86,.91,.98),smoothstep(-.06,.05,r.y));
            env=lerp(env,float3(.14,.41,.76),saturate(r.y*1.6));
            float localLight=lerp(1,.6+.4*diffuse,.65);
            lit=lerp(lit,env*1.13750*localLight,.095+.34*grazing);
            lit+=float3(1.31373,1.29412,1.27451)*shine*.77;
        }
        float mist=1-exp2(-max(0,position.w-75)*.0023);
        return float4(lerp(lit,horizonTint,mist),color.a);
    }
    float shade = 1;
    if (options.x > 0.5) {
        float3 normal = cross(ddx(local), ddy(local));
        float lengthSquared = dot(normal, normal);
        if (lengthSquared > 1e-20) {
            normal *= rsqrt(lengthSquared);
            shade = 0.25 + 0.75 * abs(dot(normal, normalize(float3(0.4, 0.8, -0.5))));
        }
    }
    return float4(color.rgb * shade, color.a);
})",
                                   "ps_5_0");
        const D3D12_INPUT_ELEMENT_DESC inputs[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,
             D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12,
             D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 28,
             D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 1, DXGI_FORMAT_R32G32B32_FLOAT, 0, 36,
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
        blend.SrcBlend = D3D12_BLEND_ONE;
        blend.DestBlend = D3D12_BLEND_ZERO;
        blend.BlendOp = D3D12_BLEND_OP_ADD;
        blend.SrcBlendAlpha = D3D12_BLEND_ONE;
        blend.DestBlendAlpha = D3D12_BLEND_ZERO;
        blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        blend.LogicOp = D3D12_LOGIC_OP_NOOP;
        blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        auto& depthState = pso.DepthStencilState;
        depthState.DepthEnable = TRUE;
        depthState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        depthState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
        depthState.StencilReadMask = D3D12_DEFAULT_STENCIL_READ_MASK;
        depthState.StencilWriteMask = D3D12_DEFAULT_STENCIL_WRITE_MASK;
        depthState.FrontFace = {D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP,
                                D3D12_STENCIL_OP_KEEP,
                                D3D12_COMPARISON_FUNC_ALWAYS};
        depthState.BackFace = depthState.FrontFace;
        pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pso.NumRenderTargets = 1;
        pso.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        pso.DSVFormat = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
        pso.SampleDesc.Count = 1;
        Check(
            device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&pipeline)),
            "Create depth-tested mesh pipeline");
        blend.BlendEnable = TRUE;
        blend.SrcBlend = D3D12_BLEND_SRC_ALPHA;
        blend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
        blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
        depthState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        Check(device->CreateGraphicsPipelineState(&pso,
                                                  IID_PPV_ARGS(&transparent)),
              "Create translucent mesh pipeline");
        // Test the exact mirror triangles against the completed main image.
        blend.BlendEnable = FALSE;
        blend.RenderTargetWriteMask = 0;
        depthState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
        depthState.StencilEnable = TRUE;
        depthState.FrontFace.StencilPassOp = D3D12_STENCIL_OP_REPLACE;
        depthState.BackFace = depthState.FrontFace;
        Check(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&mask)),
              "Create mirror mask");
        blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        depthState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
        depthState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        depthState.FrontFace.StencilPassOp = D3D12_STENCIL_OP_KEEP;
        depthState.FrontFace.StencilFunc = D3D12_COMPARISON_FUNC_EQUAL;
        depthState.BackFace = depthState.FrontFace;
        Check(
            device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&reflected)),
            "Create mirror pipeline");
        blend.BlendEnable = TRUE;
        depthState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        Check(device->CreateGraphicsPipelineState(
                  &pso, IID_PPV_ARGS(&reflectedGlass)),
              "Create mirror glass pipeline");
    }

    void requireReady(std::span<const MeshDraw> draws) const {
        if (native.recording() || native.faulted()) {
            throw std::logic_error(
                "Mesh viewer requires its own healthy idle command list");
        }
        validateDraws(draws);
    }

    void validateDraws(std::span<const MeshDraw> draws) const {
        if (!indexCount) {
            throw std::logic_error("Upload a mesh before drawing");
        }
        if (draws.size() > MeshViewer::MaxDraws) {
            throw std::invalid_argument("Mesh batch exceeds draw budget");
        }
        bool mirror = false;
        for (const auto& draw : draws) {
            if (draw.layer == MeshLayer::mirror_mask) {
                const auto& v = draw.mirror;
                if (mirror || translucent(draw) ||
                    !(v.left >= -1 && v.top >= -1 && v.right <= 2 &&
                      v.bottom <= 2 && v.left < v.right && v.top < v.bottom &&
                      v.left < 1 && v.top < 1 && v.right > 0 && v.bottom > 0 &&
                      v.right - v.left <= 1 && v.bottom - v.top <= 1))
                    throw std::invalid_argument("Invalid mirror mask");
                mirror = true;
            }
            if (!draw.index_count || draw.index_count % 3 ||
                draw.first_index % 3 ||
                uint64_t(draw.first_index) + draw.index_count > indexCount) {
                throw std::invalid_argument(
                    "Mesh draw range outside uploaded triangle list");
            }
            if (static_cast<unsigned>(draw.surface) >
                static_cast<unsigned>(MeshSurface::glass))
                throw std::invalid_argument("Unknown mesh surface");
            const auto& sun = draw.sun;
            const auto length = std::hypot(sun[0], sun[1], sun[2]);
            if (!(length > 1e-5f && length < 1e5f))
                throw std::invalid_argument("Invalid light direction");
            for (const auto value : draw.transform) {
                if (!std::isfinite(value)) {
                    throw std::invalid_argument(
                        "Mesh transform must be finite");
                }
            }
            if (draw.texture_index && *draw.texture_index >= textures.size()) {
                throw std::invalid_argument("Mesh texture index not uploaded");
            }
            if (draw.shade_map && (*draw.shade_map >= textures.size() ||
                                   draw.surface != MeshSurface::daylight))
                throw std::invalid_argument("Invalid shadow receiver");
            (void)SamplerDescription(draw.sampler);
        }
    }

    const PreparedSamplers& prepareSamplers(std::span<const MeshDraw> draws) {
        if (preparingSamplerLayout) {
            throw std::logic_error("Reentrant mesh sampler preparation");
        }
        struct Preparing {
            bool& flag;
            explicit Preparing(bool& value) : flag(value) { flag = true; }
            ~Preparing() { flag = false; }
        } preparing(preparingSamplerLayout);
        ++samplerMetrics.lookups;
        bool same = hasSamplerLayout && draws.size() == samplerCache->drawCount;
        for (size_t i = 0; same && i < draws.size(); ++i) {
            const auto slot = samplerCache->perDraw[i];
            same = draws[i].texture_index
                       ? slot != NoTexture &&
                             draws[i].sampler == samplerCache->unique[slot]
                       : slot == NoTexture;
        }
        if (same) {
            ++samplerMetrics.hits;
            return *samplerCache;
        }
        ++samplerMetrics.misses;
        auto& result = *samplerWorkspace;
        result.heap.Reset();
        uint32_t uniqueCount = 0;
        // Cardinality is checked using fixed storage before any allocation,
        // heap creation or command recording. A hit already proves the same
        // previously bounded unique set, after requireReady validated all
        // draws.
        for (const auto& draw : draws) {
            if (draw.texture_index) {
                const auto end = result.unique.begin() + uniqueCount;
                const auto found =
                    std::find(result.unique.begin(), end, draw.sampler);
                if (found == end) {
                    if (uniqueCount == MeshViewer::MaxSamplers) {
                        throw std::invalid_argument(
                            "Mesh batch exceeds distinct sampler budget");
                    }
                    result.unique[uniqueCount++] = draw.sampler;
                }
            }
        }
        result.samplerCount = uniqueCount;
        if (!result.samplerCount) {
            result.unique[0] = {};
            result.samplerCount = 1; // Keep the original fallback/binding.
        }
        if (draws.size() > result.capacity) {
            auto storage = std::make_unique<uint32_t[]>(draws.size());
            result.perDraw = std::move(storage);
            result.capacity = uint32_t(draws.size());
            ++samplerMetrics.index_storage_allocations;
        }
        result.drawCount = uint32_t(draws.size());
        for (size_t i = 0; i < draws.size(); ++i) {
            result.perDraw[i] =
                draws[i].texture_index
                    ? uint32_t(std::find(result.unique.begin(),
                                         result.unique.begin() + uniqueCount,
                                         draws[i].sampler) -
                               result.unique.begin())
                    : NoTexture;
        }
        auto* device = native.device();
        D3D12_DESCRIPTOR_HEAP_DESC request{};
        request.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
        request.NumDescriptors = result.samplerCount;
        request.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        ComPtr<ID3D12DescriptorHeap> heap;
        ++samplerMetrics.heap_creation_attempts;
        const auto status =
            samplerHeapFactory->create(device, request, heap.GetAddressOf());
        Check(status, "Create cached mesh sampler heap");
        if (status != S_OK || !heap) {
            throw std::runtime_error("Sampler factory returned no S_OK heap");
        }
        const auto actual = heap->GetDesc();
        // D3D12 can report the single-node mask as 1 after creation with
        // NodeMask=0. This normalization was measured on hardware and WARP.
        const bool compatibleNode =
            actual.NodeMask == request.NodeMask ||
            (request.NodeMask == 0 && actual.NodeMask == 1 &&
             device->GetNodeCount() == 1);
        if (actual.Type != request.Type ||
            actual.NumDescriptors != request.NumDescriptors ||
            actual.Flags != request.Flags || !compatibleNode) {
            throw std::invalid_argument(
                "Sampler factory returned incompatible heap");
        }
        ComPtr<IUnknown> heapIdentity, currentIdentity;
        Check(heap.As(&heapIdentity), "Query sampler heap identity");
        if (hasSamplerLayout) {
            Check(samplerCache->heap.As(&currentIdentity),
                  "Query current sampler heap identity");
            if (heapIdentity.Get() == currentIdentity.Get()) {
                throw std::invalid_argument(
                    "Sampler factory reused the immutable current heap");
            }
        }
        ComPtr<ID3D12Device> heapDevice;
        ComPtr<IUnknown> heapDeviceIdentity, expectedIdentity;
        Check(heap->GetDevice(IID_PPV_ARGS(&heapDevice)),
              "Query sampler heap device");
        Check(heapDevice.As(&heapDeviceIdentity),
              "Query sampler device identity");
        Check(device->QueryInterface(IID_PPV_ARGS(&expectedIdentity)),
              "Query expected sampler device identity");
        if (heapDeviceIdentity.Get() != expectedIdentity.Get()) {
            throw std::invalid_argument(
                "Sampler factory returned another device's heap");
        }
        ++samplerMetrics.heap_creations;
        for (uint32_t i = 0; i < result.samplerCount; ++i) {
            const auto description = SamplerDescription(result.unique[i]);
            device->CreateSampler(&description,
                                  CpuHandle(heap.Get(), i, samplerIncrement));
            ++samplerMetrics.sampler_writes;
        }
        result.heap = std::move(heap);
        samplerCache.swap(samplerWorkspace);
        hasSamplerLayout = true;
        ++samplerMetrics.generation;
        // Only GPU tickets retain old published heaps. Workspace is not a
        // second GPU cache; its bounded CPU arrays can be reused on a miss.
        samplerWorkspace->heap.Reset();
        return *samplerCache;
    }

    void ensureDepth(uint32_t width, uint32_t height) {
        if (!depth || depth->GetDesc().Width != width ||
            depth->GetDesc().Height != height) {
            depth = Surface(native.device(), width, height, true);
            native.device()->CreateDepthStencilView(
                depth.Get(), nullptr,
                dsvHeap->GetCPUDescriptorHandleForHeapStart());
        }
    }

    void draw(ID3D12GraphicsCommandList* commands, ID3D12Resource* target,
              uint32_t width, uint32_t height, std::span<const MeshDraw> draws,
              const PreparedSamplers& samplers, bool lighting) {
        // Command lists do not own these objects. Retain the complete batch
        // before recording any command that references them, including heaps.
        native.retain(target);
        native.retain(depth.Get());
        native.retain(rtvHeap.Get());
        native.retain(dsvHeap.Get());
        const auto rtv = rtvHeap->GetCPUDescriptorHandleForHeapStart();
        const auto dsv = dsvHeap->GetCPUDescriptorHandleForHeapStart();
        native.device()->CreateRenderTargetView(target, nullptr, rtv);
        const float background[] = {0, 0, 0, 1};
        commands->ClearRenderTargetView(rtv, background, 0, nullptr);
        commands->ClearDepthStencilView(
            dsv, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1, 0, 0,
                                        nullptr);
        commands->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
        const D3D12_VIEWPORT viewport{0, 0, float(width), float(height), 0, 1};
        const D3D12_RECT scissor{0, 0, LONG(width), LONG(height)};
        commands->RSSetViewports(1, &viewport);
        commands->RSSetScissorRects(1, &scissor);
        recordBatch(native, commands, draws, samplers, lighting);
        if (overlay)
            overlay->record_world(commands, width, height);
        if (std::ranges::any_of(draws, translucent))
            recordBatch(native, commands, draws, samplers, lighting, true);
        auto glass =
            std::ranges::find(draws, MeshLayer::mirror_mask, &MeshDraw::layer);
        if (glass != draws.end()) {
            commands->OMSetStencilRef(1);
            recordBatch(native, commands, draws, samplers, lighting, false,
                        MeshLayer::mirror_mask);
            const auto v = glass->mirror;
            const float w = float(width), h = float(height);
            // Fractional viewport extents can drop the last pixel row.
            // Round outward before clipping. Stencil keeps the exact edge.
            const float x = std::floor(v.left * w), y = std::floor(v.top * h);
            const float right = std::ceil(v.right * w),
                        bottom = std::ceil(v.bottom * h);
            const D3D12_VIEWPORT rear{x, y, right - x, bottom - y, 0, 1};
            const D3D12_RECT clip{
                LONG(std::max(x, 0.f)), LONG(std::max(y, 0.f)),
                LONG(std::min(right, w)), LONG(std::min(bottom, h))};
            commands->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1, 0,
                                            1, &clip);
            commands->RSSetViewports(1, &rear);
            commands->RSSetScissorRects(1, &clip);
            recordBatch(native, commands, draws, samplers, lighting, false,
                        MeshLayer::reflection);
            if (overlay)
                overlay->record_reflection();
            if (std::ranges::any_of(draws, translucent))
                recordBatch(native, commands, draws, samplers, lighting, true,
                            MeshLayer::reflection);
            commands->OMSetStencilRef(0);
            commands->RSSetViewports(1, &viewport);
            commands->RSSetScissorRects(1, &scissor);
        }
        if (overlay) {
            overlay->record(commands, width, height);
        }
    }

    static bool translucent(const MeshDraw& draw) {
        return draw.surface == MeshSurface::shadow ||
               draw.surface == MeshSurface::glass;
    }
    void recordBatch(NativeDevice& scene, ID3D12GraphicsCommandList* commands,
                     std::span<const MeshDraw> draws,
                     const PreparedSamplers& samplers, bool lighting,
                     bool blended = false, MeshLayer layer = MeshLayer::main,
                     bool prepared = false) const {
        scene.retain(vertexBuffer.Get());
        scene.retain(indexBuffer.Get());
        scene.retain(root.Get());
        auto* pass = layer == MeshLayer::mirror_mask ? mask.Get()
                     : layer == MeshLayer::reflection
                         ? (blended ? reflectedGlass.Get() : reflected.Get())
                     : blended ? transparent.Get()
                               : pipeline.Get();
        scene.retain(pass);
        scene.retain(srvHeap.Get());
        scene.retain(samplers.heap.Get());
        for (const auto& texture : textures) {
            scene.retain(texture.Get());
        }
        commands->SetGraphicsRootSignature(root.Get());
        ID3D12DescriptorHeap* heaps[] = {srvHeap.Get(), samplers.heap.Get()};
        commands->SetDescriptorHeaps(UINT(std::size(heaps)), heaps);
        commands->SetPipelineState(pass);
        commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        commands->IASetVertexBuffers(0, 1, &vertices);
        commands->IASetIndexBuffer(&indices);
        size_t ordinal = 0;
        for (const auto& draw : draws) {
            if (draw.layer != (prepared ? MeshLayer::main : layer) ||
                translucent(draw) != blended) {
                ++ordinal;
                continue;
            }
            std::array<float, 32> constants{};
            std::copy(draw.transform.begin(), draw.transform.end(),
                      constants.begin());
            constants[16] = lighting ? 1.0f : 0.0f;
            constants[17] = draw.texture_index ? 1.0f : 0.0f;
            constants[18] = float(draw.surface);
            constants[19] = float(draw.detail);
            std::ranges::copy(draw.sun, constants.begin() + 20);
            if (draw.shade_map) {
                constants[23] = 1;
                std::ranges::copy(draw.map_x, constants.begin() + 24);
                std::ranges::copy(draw.map_z, constants.begin() + 28);
            }
            commands->SetGraphicsRootDescriptorTable(
                3, GpuHandle(srvHeap.Get(),
                             draw.shade_map ? *draw.shade_map + 1 : 0,
                             srvIncrement));
            commands->SetGraphicsRoot32BitConstants(0, UINT(constants.size()),
                                                    constants.data(), 0);
            const uint32_t textureSlot =
                draw.texture_index ? *draw.texture_index + 1 : 0;
            commands->SetGraphicsRootDescriptorTable(
                1, GpuHandle(srvHeap.Get(), textureSlot, srvIncrement));
            commands->SetGraphicsRootDescriptorTable(
                2, GpuHandle(samplers.heap.Get(),
                             samplers.perDraw[ordinal] == NoTexture
                                 ? 0
                                 : samplers.perDraw[ordinal],
                             samplerIncrement));
            commands->DrawIndexedInstanced(draw.index_count, 1,
                                           draw.first_index, 0, 0);
            ++ordinal;
        }
    }

    uint64_t submitPresent(std::span<const MeshDraw> draws, bool lighting) {
        requireReady(draws);
        const auto& samplers = prepareSamplers(draws);
        if (!native.swapchain()) {
            throw std::logic_error(
                "Mesh presentation needs caller-owned swapchain");
        }
        // One owner, no concurrent Present/resize: beginFrame only waits for
        // an allocator fence and cannot change this swapchain's image index.
        auto* target = native.backbuffer();
        const auto description = target->GetDesc();
        ImageBytes(uint32_t(description.Width), description.Height);
        ensureDepth(uint32_t(description.Width), description.Height);
        auto* commands = native.beginFrame();
        native.retain(target);
        Transition(commands, target, D3D12_RESOURCE_STATE_PRESENT,
                   D3D12_RESOURCE_STATE_RENDER_TARGET);
        draw(commands, target, uint32_t(description.Width), description.Height,
             draws, samplers, lighting);
        Transition(commands, target, D3D12_RESOURCE_STATE_RENDER_TARGET,
                   D3D12_RESOURCE_STATE_PRESENT);
        return native.submit();
    }
};

MeshViewer::MeshViewer(NativeDevice& native)
    : MeshViewer(native, std::make_shared<DefaultSamplerHeapFactory>()) {}

MeshViewer::MeshViewer(NativeDevice& native,
                       std::shared_ptr<MeshSamplerHeapFactory> factory)
    : impl_(std::make_unique<Impl>(native, std::move(factory))) {}
MeshViewer::~MeshViewer() = default;

void MeshViewer::upload(std::span<const MeshVertex> vertices,
                        std::span<const uint32_t> triangleIndices) {
    const uint64_t vertexBytes = vertices.size_bytes();
    const uint64_t indexBytes = triangleIndices.size_bytes();
    if (!vertexBytes || !indexBytes || triangleIndices.size() % 3 ||
        vertexBytes > UINT_MAX || indexBytes > UINT_MAX ||
        vertexBytes + indexBytes > MaxBytes) {
        throw std::invalid_argument(
            "Mesh buffers exceed bounded triangle-list layout");
    }
    for (const auto& vertex : vertices) {
        for (const auto value : vertex.position) {
            if (!std::isfinite(value)) {
                throw std::invalid_argument("Mesh position must be finite");
            }
        }
        for (float value : vertex.placement)
            if (!std::isfinite(value))
                throw std::invalid_argument("Mesh placement must be finite");
        for (const auto value : vertex.color) {
            if (!std::isfinite(value)) {
                throw std::invalid_argument("Mesh color must be finite");
            }
        }
        for (const auto value : vertex.texcoord) {
            if (!std::isfinite(value)) {
                throw std::invalid_argument("Mesh UV must be finite");
            }
        }
    }
    for (const auto index : triangleIndices) {
        if (index >= vertices.size()) {
            throw std::invalid_argument("Mesh index outside vertex buffer");
        }
    }
    auto& state = *impl_;
    if (state.native.recording()) {
        throw std::logic_error("Mesh upload requires an idle command list");
    }
    state.native.waitForIdle();
    auto* device = state.native.device();
    auto vertexBuffer =
        CreateBuffer(device, vertexBytes, D3D12_HEAP_TYPE_DEFAULT);
    auto indexBuffer =
        CreateBuffer(device, indexBytes, D3D12_HEAP_TYPE_DEFAULT);
    auto upload =
        CreateBuffer(device, vertexBytes + indexBytes, D3D12_HEAP_TYPE_UPLOAD);
    std::byte* mapped = nullptr;
    const D3D12_RANGE noRead{0, 0};
    Check(upload->Map(0, &noRead, reinterpret_cast<void**>(&mapped)),
          "Map mesh upload");
    std::memcpy(mapped, vertices.data(), size_t(vertexBytes));
    std::memcpy(mapped + vertexBytes, triangleIndices.data(),
                size_t(indexBytes));
    const D3D12_RANGE written{0, SIZE_T(vertexBytes + indexBytes)};
    upload->Unmap(0, &written);
    auto* commands = state.native.beginFrame();
    state.native.retain(vertexBuffer.Get());
    state.native.retain(indexBuffer.Get());
    state.native.retain(upload.Get());
    Transition(commands, vertexBuffer.Get(), D3D12_RESOURCE_STATE_GENERIC_READ,
               D3D12_RESOURCE_STATE_COPY_DEST);
    Transition(commands, indexBuffer.Get(), D3D12_RESOURCE_STATE_GENERIC_READ,
               D3D12_RESOURCE_STATE_COPY_DEST);
    commands->CopyBufferRegion(vertexBuffer.Get(), 0, upload.Get(), 0,
                               vertexBytes);
    commands->CopyBufferRegion(indexBuffer.Get(), 0, upload.Get(), vertexBytes,
                               indexBytes);
    Transition(commands, vertexBuffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
               D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
    Transition(commands, indexBuffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
               D3D12_RESOURCE_STATE_INDEX_BUFFER);
    state.native.wait(state.native.submit());
    state.vertexBuffer = std::move(vertexBuffer);
    state.indexBuffer = std::move(indexBuffer);
    state.vertices = {state.vertexBuffer->GetGPUVirtualAddress(),
                      UINT(vertexBytes), sizeof(MeshVertex)};
    state.indices = {state.indexBuffer->GetGPUVirtualAddress(),
                     UINT(indexBytes), DXGI_FORMAT_R32_UINT};
    state.indexCount = uint32_t(triangleIndices.size());
}

void MeshViewer::upload_textures(std::span<const MeshTexture> sources) {
    auto& state = *impl_;
    if (state.native.recording()) {
        throw std::logic_error(
            "Mesh texture upload needs an idle command list");
    }
    if (sources.size() > MaxTextures) {
        throw std::invalid_argument("Mesh texture collection exceeds budget");
    }
    struct Plan {
        D3D12_RESOURCE_DESC description{};
        std::array<D3D12_PLACED_SUBRESOURCE_FOOTPRINT, MaxMipLevelsPerTexture>
            footprints{};
        UINT64 allocation{};
    };
    std::vector<Plan> plans;
    plans.reserve(sources.size());
    uint64_t totalBytes = 0;
    uint64_t totalUploadBytes = 0;
    uint64_t totalLevels = 0;
    auto* device = state.native.device();
    for (const auto& source : sources) {
        if (source.levels.empty() ||
            source.levels.size() > MaxMipLevelsPerTexture ||
            totalLevels + source.levels.size() > MaxTotalMipLevels) {
            throw std::invalid_argument(
                "Mesh texture mip count exceeds budget");
        }
        totalLevels += source.levels.size();
        auto width = source.levels.front().width;
        auto height = source.levels.front().height;
        (void)ImageBytes(width, height);
        uint32_t maximumLevels = 0;
        for (auto dimension = std::max(width, height); dimension;
             dimension >>= 1) {
            ++maximumLevels;
        }
        if (source.levels.size() > maximumLevels) {
            throw std::invalid_argument(
                "Mesh texture repeats its terminal mip");
        }
        for (const auto& level : source.levels) {
            if (level.width != width || level.height != height) {
                throw std::invalid_argument(
                    "Mesh texture mip dimensions are not consecutive halves");
            }
            const auto bytes = ImageBytes(width, height);
            if (level.pixels.size() != bytes ||
                bytes > MaxTextureBytes - totalBytes) {
                throw std::invalid_argument(
                    "Mesh texture RGBA8 bytes differ or exceed budget");
            }
            totalBytes += bytes;
            width = std::max(1U, width / 2);
            height = std::max(1U, height / 2);
        }
        Plan plan;
        auto& description = plan.description;
        description.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        description.Width = source.levels.front().width;
        description.Height = source.levels.front().height;
        description.DepthOrArraySize = 1;
        description.MipLevels = UINT16(source.levels.size());
        description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        description.SampleDesc.Count = 1;
        device->GetCopyableFootprints(
            &description, 0, UINT(source.levels.size()), 0,
            plan.footprints.data(), nullptr, nullptr, &plan.allocation);
        if (!plan.allocation ||
            plan.allocation > MaxTextureUploadBytes - totalUploadBytes) {
            throw std::invalid_argument(
                "Mesh padded texture upload exceeds byte budget");
        }
        totalUploadBytes += plan.allocation;
        for (size_t i = 0; i < source.levels.size(); ++i) {
            const auto& level = source.levels[i];
            const auto& footprint = plan.footprints[i];
            const uint64_t rowBytes = uint64_t(level.width) * 4;
            const auto end =
                footprint.Offset +
                uint64_t(level.height - 1) * footprint.Footprint.RowPitch +
                rowBytes;
            if (footprint.Footprint.Width != level.width ||
                footprint.Footprint.Height != level.height ||
                footprint.Footprint.Depth != 1 ||
                footprint.Footprint.Format != description.Format ||
                footprint.Footprint.RowPitch < rowBytes ||
                end > plan.allocation) {
                throw std::runtime_error("Unexpected RGBA8 copy footprint");
            }
        }
        plans.push_back(plan);
    }
    // No validation below this point; old resources/descriptors remain owned
    // until all temporary uploads have completed on the queue's explicit fence.
    state.native.waitForIdle();
    auto srvHeap = Heap(device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                        uint32_t(sources.size()) + 1, true);
    NullTexture(device, srvHeap.Get());
    std::vector<ComPtr<ID3D12Resource>> textures;
    std::vector<ComPtr<ID3D12Resource>> uploads;
    textures.reserve(sources.size());
    uploads.reserve(sources.size());
    for (size_t i = 0; i < sources.size(); ++i) {
        const auto& plan = plans[i];
        const auto& source = sources[i];
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        ComPtr<ID3D12Resource> texture;
        Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE,
                                              &plan.description,
                                              D3D12_RESOURCE_STATE_COPY_DEST,
                                              nullptr, IID_PPV_ARGS(&texture)),
              "Create mesh sampled texture with mips");
        auto upload =
            CreateBuffer(device, plan.allocation, D3D12_HEAP_TYPE_UPLOAD);
        std::byte* mapped = nullptr;
        const D3D12_RANGE noRead{0, 0};
        Check(upload->Map(0, &noRead, reinterpret_cast<void**>(&mapped)),
              "Map mesh texture mip upload");
        for (size_t mip = 0; mip < source.levels.size(); ++mip) {
            const auto& level = source.levels[mip];
            const auto& footprint = plan.footprints[mip];
            for (uint32_t row = 0; row < level.height; ++row) {
                std::memcpy(mapped + footprint.Offset +
                                uint64_t(row) * footprint.Footprint.RowPitch,
                            level.pixels.data() +
                                uint64_t(row) * level.width * 4,
                            size_t(level.width) * 4);
            }
        }
        const D3D12_RANGE written{0, SIZE_T(plan.allocation)};
        upload->Unmap(0, &written);
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format = plan.description.Format;
        view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        view.Texture2D.MipLevels = plan.description.MipLevels;
        device->CreateShaderResourceView(
            texture.Get(), &view,
            CpuHandle(srvHeap.Get(), uint32_t(i) + 1, state.srvIncrement));
        textures.push_back(std::move(texture));
        uploads.push_back(std::move(upload));
    }
    if (!sources.empty()) {
        auto* commands = state.native.beginFrame();
        for (size_t i = 0; i < sources.size(); ++i) {
            state.native.retain(textures[i].Get());
            state.native.retain(uploads[i].Get());
        }
        for (size_t i = 0; i < sources.size(); ++i) {
            for (uint32_t mip = 0; mip < sources[i].levels.size(); ++mip) {
                D3D12_TEXTURE_COPY_LOCATION destination{};
                destination.pResource = textures[i].Get();
                destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                destination.SubresourceIndex = mip;
                D3D12_TEXTURE_COPY_LOCATION source{};
                source.pResource = uploads[i].Get();
                source.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                source.PlacedFootprint = plans[i].footprints[mip];
                commands->CopyTextureRegion(&destination, 0, 0, 0, &source,
                                            nullptr);
            }
            Transition(commands, textures[i].Get(),
                       D3D12_RESOURCE_STATE_COPY_DEST,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }
        state.native.wait(state.native.submit());
    }
    state.textures = std::move(textures);
    state.srvHeap = std::move(srvHeap);
}

void MeshViewer::prepare_sampler_layout(std::span<const MeshDraw> draws) {
    impl_->requireReady(draws);
    (void)impl_->prepareSamplers(draws);
}

void MeshViewer::record_prepared(NativeDevice& scene,
                                 std::span<const MeshDraw> draws, bool lighting,
                                 bool reflection) const {
    const auto& state = *impl_;
    if (!scene.recording() || scene.faulted() ||
        scene.device() != state.native.device())
        throw std::logic_error(
            "Prepared mesh needs an open pass on its device");
    state.validateDraws(draws);
    const auto& layout = *state.samplerCache;
    if (!state.hasSamplerLayout || draws.size() != layout.drawCount)
        throw std::logic_error("Missing prepared mesh layout");
    for (size_t i = 0; i < draws.size(); ++i) {
        const auto slot = layout.perDraw[i];
        if (draws[i].texture_index ? slot == Impl::NoTexture ||
                                         draws[i].sampler != layout.unique[slot]
                                   : slot != Impl::NoTexture)
            throw std::logic_error("Changed prepared mesh layout");
    }
    if (std::ranges::any_of(draws, Impl::translucent))
        throw std::invalid_argument("Prepared world batches must be opaque");
    state.recordBatch(scene, scene.commands(), draws, layout, lighting, false,
                      reflection ? MeshLayer::reflection : MeshLayer::main,
                      true);
}

void MeshViewer::set_overlay(MeshOverlay* overlay) noexcept {
    impl_->overlay = overlay;
}

MeshSamplerCacheMetrics MeshViewer::sampler_cache_metrics() const noexcept {
    auto result = impl_->samplerMetrics;
    const auto& cache = *impl_->samplerCache;
    if (impl_->hasSamplerLayout) {
        result.cached_draw_count = cache.drawCount;
        result.cached_sampler_count = cache.samplerCount;
    }
    result.cached_index_capacity = cache.capacity;
    result.workspace_index_capacity = impl_->samplerWorkspace->capacity;
    return result;
}

MeshReadback MeshViewer::render_readback(uint32_t width, uint32_t height,
                                         std::span<const float, 16> transform,
                                         bool inspectionLighting) {
    MeshDraw draw{0, impl_->indexCount, {}};
    std::copy(transform.begin(), transform.end(), draw.transform.begin());
    return render_readback(width, height, std::span(&draw, 1),
                           inspectionLighting);
}

void MeshViewer::render_offscreen_async(uint32_t width, uint32_t height,
                                        std::span<const MeshDraw> draws,
                                        bool inspectionLighting) {
    (void)ImageBytes(width, height);
    auto& state = *impl_;
    state.requireReady(draws);
    const auto& samplers = state.prepareSamplers(draws);
    state.ensureDepth(width, height);
    auto& target = state.offscreen;
    if (!target || target->GetDesc().Width != width ||
        target->GetDesc().Height != height)
        target = Surface(state.native.device(), width, height, false);
    auto* commands = state.native.beginFrame();
    state.draw(commands, target.Get(), width, height, draws, samplers,
               inspectionLighting);
    (void)state.native.submit();
}

MeshReadback MeshViewer::render_readback(uint32_t width, uint32_t height,
                                         std::span<const MeshDraw> draws,
                                         bool inspectionLighting) {
    const auto bytes = ImageBytes(width, height);
    auto& state = *impl_;
    state.requireReady(draws);
    const auto& samplers = state.prepareSamplers(draws);
    state.ensureDepth(width, height);
    auto* device = state.native.device();
    auto target = Surface(device, width, height, false);
    const auto description = target->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT64 allocation = 0;
    device->GetCopyableFootprints(&description, 0, 1, 0, &footprint, nullptr,
                                  nullptr, &allocation);
    auto readback = CreateBuffer(device, allocation, D3D12_HEAP_TYPE_READBACK);
    auto* commands = state.native.beginFrame();
    state.native.retain(readback.Get());
    state.draw(commands, target.Get(), width, height, draws, samplers,
               inspectionLighting);
    Transition(commands, target.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
               D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION source{};
    source.pResource = target.Get();
    source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION destination{};
    destination.pResource = readback.Get();
    destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    destination.PlacedFootprint = footprint;
    commands->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    state.native.wait(state.native.submit());
    MeshReadback result{width, height, std::vector<std::byte>(size_t(bytes))};
    std::byte* mapped = nullptr;
    const D3D12_RANGE readRange{SIZE_T(footprint.Offset), SIZE_T(allocation)};
    Check(readback->Map(0, &readRange, reinterpret_cast<void**>(&mapped)),
          "Map rendered mesh pixels");
    for (uint32_t row = 0; row < height; ++row) {
        std::memcpy(result.pixels.data() + uint64_t(row) * width * 4,
                    mapped + footprint.Offset +
                        uint64_t(row) * footprint.Footprint.RowPitch,
                    size_t(width) * 4);
    }
    const D3D12_RANGE noWrite{0, 0};
    readback->Unmap(0, &noWrite);
    return result;
}

void MeshViewer::present(std::span<const float, 16> transform,
                         bool inspectionLighting, bool vsync) {
    MeshDraw draw{0, impl_->indexCount, {}};
    std::copy(transform.begin(), transform.end(), draw.transform.begin());
    present(std::span(&draw, 1), inspectionLighting, vsync);
}

void MeshViewer::present(std::span<const MeshDraw> draws,
                         bool inspectionLighting, bool vsync) {
    const auto fence = impl_->submitPresent(draws, inspectionLighting);
    impl_->native.wait(fence);
    impl_->native.present(vsync);
}

uint64_t MeshViewer::present_async(std::span<const float, 16> transform,
                                   bool inspectionLighting, bool vsync) {
    MeshDraw draw{0, impl_->indexCount, {}};
    std::copy(transform.begin(), transform.end(), draw.transform.begin());
    return present_async(std::span(&draw, 1), inspectionLighting, vsync);
}

uint64_t MeshViewer::present_async(std::span<const MeshDraw> draws,
                                   bool inspectionLighting, bool vsync) {
    const auto fence = impl_->submitPresent(draws, inspectionLighting);
    impl_->native.present(vsync);
    return fence;
}

} // namespace tdur::render::d3d12
