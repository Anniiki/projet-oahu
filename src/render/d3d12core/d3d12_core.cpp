// Shared D3D12 core of the D3D9 device on D3D12. New platform code
// written for the project; see docs/evidence/d3d12_core.md.

#include "tdur/render/d3d12core/d3d12_core.hpp"

#include "tdur/render/present_wait.hpp"

#include <bcrypt.h>
#include <d3d12sdklayers.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <new>
#include <system_error>
#include <unordered_set>
#include <utility>

namespace tdur::render::d3d12core {

namespace {

CoreError fail(HRESULT result, const char* step) { return {result, step}; }

D3D12_RESOURCE_DESC buffer_desc(std::uint64_t bytes) {
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = bytes;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return desc;
}

CoreResult<ComPtr<ID3D12Resource>> upload_buffer(ID3D12Device* device,
                                                 std::uint64_t bytes) {
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    const auto desc = buffer_desc(bytes);
    ComPtr<ID3D12Resource> buffer;
    const HRESULT hr = device->CreateCommittedResource(
        &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ,
        nullptr, IID_PPV_ARGS(&buffer));
    if (FAILED(hr)) {
        return std::unexpected(fail(hr, "CreateCommittedResource(upload)"));
    }
    return buffer;
}

CoreResult<std::byte*> map_whole(ID3D12Resource* buffer) {
    void* data = nullptr;
    const D3D12_RANGE none{0, 0}; // the CPU reads nothing back
    const HRESULT hr = buffer->Map(0, &none, &data);
    if (FAILED(hr)) {
        return std::unexpected(fail(hr, "Map(upload)"));
    }
    return static_cast<std::byte*>(data);
}

bool read_file(const std::filesystem::path& path, std::vector<std::byte>& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    in.seekg(0, std::ios::end);
    const auto size = in.tellg();
    if (size < 0) {
        return false;
    }
    in.seekg(0, std::ios::beg);
    out.resize(static_cast<std::size_t>(size));
    return static_cast<bool>(in.read(reinterpret_cast<char*>(out.data()),
                                     static_cast<std::streamsize>(out.size())));
}

// Through a temporary file renamed over the old one.
CoreResult<bool> replace_file(const std::filesystem::path& path,
                              std::span<const std::byte> bytes) {
    std::error_code error;
    (void)std::filesystem::create_directories(path.parent_path(), error);
    auto temporary = path;
    temporary += L".tmp";
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        if (out) {
            out.write(reinterpret_cast<const char*>(bytes.data()),
                      static_cast<std::streamsize>(bytes.size()));
        }
        out.close(); // a full disk may only show here
        if (!out) {
            (void)std::filesystem::remove(temporary, error);
            return std::unexpected(
                fail(E_FAIL, "pipeline cache temporary write"));
        }
    }
    if (MoveFileExW(temporary.c_str(), path.c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == 0) {
        const HRESULT hr = HRESULT_FROM_WIN32(GetLastError());
        (void)std::filesystem::remove(temporary, error);
        return std::unexpected(fail(hr, "pipeline cache rename"));
    }
    return true;
}

std::filesystem::path key_list_path(std::filesystem::path file) {
    file += L".keys";
    return file;
}

} // namespace

std::string describe(const CoreError& error) {
    char code[32];
    std::snprintf(code, sizeof(code), " (HRESULT 0x%08lX)",
                  static_cast<unsigned long>(error.result));
    return std::string(error.step) + code;
}

std::optional<Sha256> program_sha256(std::span<const std::uint32_t> tokens) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM,
                                    nullptr, 0) != 0) {
        return std::nullopt;
    }
    Sha256 digest{};
    const auto status = BCryptHash(
        algorithm, nullptr, 0,
        reinterpret_cast<PUCHAR>(const_cast<std::uint32_t*>(tokens.data())),
        static_cast<ULONG>(tokens.size_bytes()), digest.data(),
        static_cast<ULONG>(digest.size()));
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (status != 0) {
        return std::nullopt;
    }
    return digest;
}

// Device ---------------------------------------------------------------------

CoreResult<std::unique_ptr<CoreDevice>>
CoreDevice::create(const DeviceOptions& options) {
    std::unique_ptr<CoreDevice> core(new CoreDevice());
    UINT factory_flags = 0;
    if (options.debug_layer) {
        ComPtr<ID3D12Debug> debug;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
            debug->EnableDebugLayer();
            factory_flags |= DXGI_CREATE_FACTORY_DEBUG;
        }
    }
    HRESULT hr =
        CreateDXGIFactory2(factory_flags, IID_PPV_ARGS(&core->factory_));
    if (FAILED(hr) && factory_flags != 0) {
        hr = CreateDXGIFactory2(0, IID_PPV_ARGS(&core->factory_));
    }
    if (FAILED(hr)) {
        return std::unexpected(fail(hr, "CreateDXGIFactory2"));
    }
    if (options.warp) {
        hr = core->factory_->EnumWarpAdapter(
            IID_PPV_ARGS(&core->adapter_object_));
        if (FAILED(hr)) {
            return std::unexpected(fail(hr, "EnumWarpAdapter"));
        }
        hr = D3D12CreateDevice(core->adapter_object_.Get(),
                               D3D_FEATURE_LEVEL_11_0,
                               IID_PPV_ARGS(&core->device_));
        if (FAILED(hr)) {
            return std::unexpected(fail(hr, "D3D12CreateDevice(WARP)"));
        }
    } else {
        ComPtr<IDXGIFactory6> factory6;
        core->factory_.As(&factory6);
        for (UINT index = 0;; ++index) {
            ComPtr<IDXGIAdapter1> candidate;
            if (factory6) {
                hr = factory6->EnumAdapterByGpuPreference(
                    index, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                    IID_PPV_ARGS(&candidate));
            } else {
                hr = core->factory_->EnumAdapters1(index, &candidate);
            }
            if (hr == DXGI_ERROR_NOT_FOUND) {
                break;
            }
            if (FAILED(hr)) {
                return std::unexpected(fail(hr, "EnumAdapters"));
            }
            DXGI_ADAPTER_DESC1 desc{};
            candidate->GetDesc1(&desc);
            if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) {
                continue;
            }
            if (SUCCEEDED(D3D12CreateDevice(candidate.Get(),
                                            D3D_FEATURE_LEVEL_11_0,
                                            IID_PPV_ARGS(&core->device_)))) {
                core->adapter_object_ = candidate;
                break;
            }
        }
        if (!core->device_) {
            return std::unexpected(
                fail(DXGI_ERROR_NOT_FOUND, "D3D12CreateDevice(hardware)"));
        }
    }
    core->adapter_object_->GetDesc1(&core->adapter_);
    LARGE_INTEGER umd{};
    if (SUCCEEDED(core->adapter_object_->CheckInterfaceSupport(
            __uuidof(IDXGIDevice), &umd))) {
        core->driver_version_ = static_cast<std::uint64_t>(umd.QuadPart);
    }
    if (options.debug_layer) {
        core->device_.As(&core->info_queue_);
    }
    ComPtr<IDXGIFactory5> factory5;
    if (SUCCEEDED(core->factory_.As(&factory5))) {
        BOOL allow = FALSE;
        if (SUCCEEDED(factory5->CheckFeatureSupport(
                DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow, sizeof(allow)))) {
            core->tearing_ = allow != FALSE;
        }
    }
    D3D12_COMMAND_QUEUE_DESC queue{};
    queue.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    hr = core->device_->CreateCommandQueue(&queue, IID_PPV_ARGS(&core->queue_));
    if (FAILED(hr)) {
        return std::unexpected(fail(hr, "CreateCommandQueue"));
    }
    hr = core->device_->CreateFence(0, D3D12_FENCE_FLAG_NONE,
                                    IID_PPV_ARGS(&core->fence_));
    if (FAILED(hr)) {
        return std::unexpected(fail(hr, "CreateFence"));
    }
    core->event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (core->event_ == nullptr) {
        return std::unexpected(
            fail(HRESULT_FROM_WIN32(GetLastError()), "CreateEventW"));
    }
    return core;
}

CoreDevice::~CoreDevice() {
    if (queue_ && fence_ && last_signal_ > fence_->GetCompletedValue()) {
        (void)wait(last_signal_, 5000);
    }
    if (event_ != nullptr) {
        CloseHandle(event_);
    }
}

std::uint64_t CoreDevice::debug_errors() const {
    if (!info_queue_) {
        return 0;
    }
    std::uint64_t errors = 0;
    const auto count = info_queue_->GetNumStoredMessages();
    for (UINT64 i = 0; i < count; ++i) {
        SIZE_T size = 0;
        if (FAILED(info_queue_->GetMessage(i, nullptr, &size)) || size == 0) {
            continue;
        }
        std::vector<std::byte> storage(size);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
        if (SUCCEEDED(info_queue_->GetMessage(i, message, &size)) &&
            (message->Severity == D3D12_MESSAGE_SEVERITY_ERROR ||
             message->Severity == D3D12_MESSAGE_SEVERITY_CORRUPTION)) {
            ++errors;
        }
    }
    return errors;
}

void CoreDevice::print_debug_messages() const {
    if (!info_queue_) {
        return;
    }
    const auto count = info_queue_->GetNumStoredMessages();
    for (UINT64 i = 0; i < count; ++i) {
        SIZE_T size = 0;
        if (FAILED(info_queue_->GetMessage(i, nullptr, &size)) || size == 0) {
            continue;
        }
        std::vector<std::byte> storage(size);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
        if (SUCCEEDED(info_queue_->GetMessage(i, message, &size)) &&
            message->Severity <= D3D12_MESSAGE_SEVERITY_WARNING) {
            std::fprintf(stderr, "  D3D12 [%d] %s\n",
                         static_cast<int>(message->Severity),
                         message->pDescription);
        }
    }
}

PsoCacheIdentity
CoreDevice::cache_identity(std::uint32_t translator_version,
                           std::uint32_t root_signature_version) const {
    PsoCacheIdentity id;
    id.vendor_id = adapter_.VendorId;
    id.device_id = adapter_.DeviceId;
    id.subsystem_id = adapter_.SubSysId;
    id.revision = adapter_.Revision;
    id.driver_version = driver_version_;
    id.pointer_bits = static_cast<std::uint32_t>(sizeof(void*) * 8);
    id.translator_version = translator_version;
    id.root_signature_version = root_signature_version;
    return id;
}

CoreResult<std::uint64_t> CoreDevice::signal() {
    const auto value = last_signal_ + 1;
    const HRESULT hr = queue_->Signal(fence_.Get(), value);
    if (FAILED(hr)) {
        return std::unexpected(fail(hr, "ID3D12CommandQueue::Signal"));
    }
    last_signal_ = value;
    return value;
}

std::uint64_t CoreDevice::completed() const {
    return fence_->GetCompletedValue();
}

CoreResult<void> CoreDevice::wait(std::uint64_t value, DWORD milliseconds) {
    if (fence_->GetCompletedValue() >= value) {
        return {};
    }
    if (value > last_signal_) {
        return std::unexpected(
            fail(E_INVALIDARG, "wait for a fence value never signalled"));
    }
    ++waits_;
    HRESULT hr = fence_->SetEventOnCompletion(value, event_);
    if (FAILED(hr)) {
        return std::unexpected(fail(hr, "SetEventOnCompletion"));
    }
    const DWORD result = WaitForSingleObject(event_, milliseconds);
    if (result == WAIT_TIMEOUT) {
        return std::unexpected(
            fail(HRESULT_FROM_WIN32(WAIT_TIMEOUT), "fence wait timed out"));
    }
    if (result != WAIT_OBJECT_0) {
        return std::unexpected(
            fail(HRESULT_FROM_WIN32(GetLastError()), "WaitForSingleObject"));
    }
    hr = device_->GetDeviceRemovedReason();
    if (FAILED(hr)) {
        return std::unexpected(fail(hr, "device removed"));
    }
    return {};
}

CoreResult<void> CoreDevice::wait_idle() {
    auto value = signal();
    if (!value) {
        return std::unexpected(value.error());
    }
    return wait(*value);
}

// Root signature --------------------------------------------------------------

CoreResult<RootSignature> create_d3d9_root_signature(ID3D12Device* device) {
    D3D12_FEATURE_DATA_ROOT_SIGNATURE feature{};
    feature.HighestVersion = D3D_ROOT_SIGNATURE_VERSION_1_1;
    if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_ROOT_SIGNATURE,
                                           &feature, sizeof(feature)))) {
        feature.HighestVersion = D3D_ROOT_SIGNATURE_VERSION_1_0;
    }
    const D3D12_ROOT_SIGNATURE_FLAGS flags =
        D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT |
        D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS |
        D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS;
    D3D12_VERSIONED_ROOT_SIGNATURE_DESC versioned{};
    ComPtr<ID3DBlob> blob;
    ComPtr<ID3DBlob> errors;
    HRESULT hr = E_FAIL;
    if (feature.HighestVersion >= D3D_ROOT_SIGNATURE_VERSION_1_1) {
        // Descriptors volatile (as in 1.0): unused D3D9 samplers may hold
        // stale descriptors. Root buffers keep the 1.1 default (data static
        // while set at execute): ring memory is never rewritten in flight.
        std::array<D3D12_DESCRIPTOR_RANGE1, 2> ranges{};
        ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        ranges[0].NumDescriptors = kPixelSamplerCount;
        ranges[0].Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;
        ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
        ranges[1].NumDescriptors = kPixelSamplerCount;
        ranges[1].Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;
        std::array<D3D12_ROOT_PARAMETER1, 5> params{};
        for (UINT i = 0; i < 3; ++i) {
            params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[i].Descriptor.ShaderRegister = i;
        }
        params[kRootVertexConstants].ShaderVisibility =
            D3D12_SHADER_VISIBILITY_VERTEX;
        params[kRootPixelConstants].ShaderVisibility =
            D3D12_SHADER_VISIBILITY_PIXEL;
        params[kRootFixedState].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        for (UINT i = 0; i < 2; ++i) {
            auto& p = params[kRootPixelTextures + i];
            p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            p.DescriptorTable.NumDescriptorRanges = 1;
            p.DescriptorTable.pDescriptorRanges = &ranges[i];
            p.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        }
        versioned.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
        versioned.Desc_1_1.NumParameters = static_cast<UINT>(params.size());
        versioned.Desc_1_1.pParameters = params.data();
        versioned.Desc_1_1.Flags = flags;
        hr = D3D12SerializeVersionedRootSignature(&versioned, &blob, &errors);
    } else {
        std::array<D3D12_DESCRIPTOR_RANGE, 2> ranges{};
        ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        ranges[0].NumDescriptors = kPixelSamplerCount;
        ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
        ranges[1].NumDescriptors = kPixelSamplerCount;
        std::array<D3D12_ROOT_PARAMETER, 5> params{};
        for (UINT i = 0; i < 3; ++i) {
            params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[i].Descriptor.ShaderRegister = i;
        }
        params[kRootVertexConstants].ShaderVisibility =
            D3D12_SHADER_VISIBILITY_VERTEX;
        params[kRootPixelConstants].ShaderVisibility =
            D3D12_SHADER_VISIBILITY_PIXEL;
        params[kRootFixedState].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        for (UINT i = 0; i < 2; ++i) {
            auto& p = params[kRootPixelTextures + i];
            p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            p.DescriptorTable.NumDescriptorRanges = 1;
            p.DescriptorTable.pDescriptorRanges = &ranges[i];
            p.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        }
        versioned.Version = D3D_ROOT_SIGNATURE_VERSION_1_0;
        versioned.Desc_1_0.NumParameters = static_cast<UINT>(params.size());
        versioned.Desc_1_0.pParameters = params.data();
        versioned.Desc_1_0.Flags = flags;
        hr = D3D12SerializeVersionedRootSignature(&versioned, &blob, &errors);
    }
    if (FAILED(hr)) {
        if (errors) {
            std::fprintf(stderr, "%.*s\n",
                         static_cast<int>(errors->GetBufferSize()),
                         static_cast<const char*>(errors->GetBufferPointer()));
        }
        return std::unexpected(
            fail(hr, "D3D12SerializeVersionedRootSignature"));
    }
    RootSignature result;
    result.version = feature.HighestVersion >= D3D_ROOT_SIGNATURE_VERSION_1_1
                         ? 0x11U
                         : 0x10U;
    hr = device->CreateRootSignature(0, blob->GetBufferPointer(),
                                     blob->GetBufferSize(),
                                     IID_PPV_ARGS(&result.object));
    if (FAILED(hr)) {
        return std::unexpected(fail(hr, "CreateRootSignature"));
    }
    return result;
}

// Command ring ----------------------------------------------------------------

CoreResult<std::unique_ptr<CommandRing>>
CommandRing::create(ID3D12Device* device, std::uint32_t count) {
    std::unique_ptr<CommandRing> ring(new CommandRing());
    count = std::max<std::uint32_t>(count, 1);
    ring->allocators_.resize(count);
    ring->fences_.assign(count, 0);
    for (auto& allocator : ring->allocators_) {
        const HRESULT hr = device->CreateCommandAllocator(
            D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator));
        if (FAILED(hr)) {
            return std::unexpected(fail(hr, "CreateCommandAllocator"));
        }
    }
    const HRESULT hr = device->CreateCommandList(
        0, D3D12_COMMAND_LIST_TYPE_DIRECT, ring->allocators_[0].Get(), nullptr,
        IID_PPV_ARGS(&ring->list_));
    if (FAILED(hr)) {
        return std::unexpected(fail(hr, "CreateCommandList"));
    }
    ring->list_->Close();
    return ring;
}

CoreResult<ID3D12GraphicsCommandList*> CommandRing::begin(CoreDevice& device) {
    if (recording_) {
        return std::unexpected(fail(E_UNEXPECTED, "command list recording"));
    }
    current_ = next_;
    next_ = (next_ + 1) % static_cast<std::uint32_t>(allocators_.size());
    if (auto waited = device.wait(fences_[current_]); !waited) {
        return std::unexpected(waited.error());
    }
    auto* allocator = allocators_[current_].Get();
    HRESULT hr = allocator->Reset();
    if (FAILED(hr)) {
        return std::unexpected(fail(hr, "ID3D12CommandAllocator::Reset"));
    }
    hr = list_->Reset(allocator, nullptr);
    if (FAILED(hr)) {
        return std::unexpected(fail(hr, "ID3D12GraphicsCommandList::Reset"));
    }
    recording_ = true;
    return list_.Get();
}

CoreResult<std::uint64_t> CommandRing::submit(CoreDevice& device) {
    if (!recording_) {
        return std::unexpected(fail(E_UNEXPECTED, "no command list recorded"));
    }
    recording_ = false;
    const HRESULT hr = list_->Close();
    if (FAILED(hr)) {
        return std::unexpected(fail(hr, "ID3D12GraphicsCommandList::Close"));
    }
    ID3D12CommandList* lists[] = {list_.Get()};
    device.queue()->ExecuteCommandLists(1, lists);
    auto fence = device.signal();
    if (fence) {
        fences_[current_] = *fence;
    }
    return fence;
}

// Upload ring -----------------------------------------------------------------

CoreResult<std::unique_ptr<UploadRing>>
UploadRing::create(ID3D12Device* device, std::uint64_t capacity) {
    capacity = align_up(std::max<std::uint64_t>(capacity, 65536), 65536);
    std::unique_ptr<UploadRing> ring(new UploadRing(capacity));
    auto buffer = upload_buffer(device, capacity);
    if (!buffer) {
        return std::unexpected(buffer.error());
    }
    ring->buffer_ = std::move(*buffer);
    auto mapped = map_whole(ring->buffer_.Get());
    if (!mapped) {
        return std::unexpected(mapped.error());
    }
    ring->mapped_ = *mapped;
    ring->base_ = ring->buffer_->GetGPUVirtualAddress();
    return ring;
}

UploadRing::~UploadRing() {
    if (buffer_ && mapped_ != nullptr) {
        buffer_->Unmap(0, nullptr);
    }
}

std::optional<UploadSpan> UploadRing::allocate(std::uint64_t size,
                                               std::uint64_t alignment) {
    const auto offset = ring_.allocate(size, alignment);
    if (!offset) {
        return std::nullopt;
    }
    return UploadSpan{mapped_ + static_cast<std::size_t>(*offset),
                      base_ + *offset, *offset};
}

CoreResult<UploadSpan> UploadRing::allocate_waiting(CoreDevice& device,
                                                    std::uint64_t size,
                                                    std::uint64_t alignment) {
    // The fence is only read when the ring looks full: this runs several
    // times per draw.
    if (auto span = allocate(size, alignment)) {
        return *span;
    }
    ring_.retire(device.completed());
    if (auto span = allocate(size, alignment)) {
        return *span;
    }
    const auto fence = ring_.fence_to_wait(size, alignment);
    if (!fence) {
        return std::unexpected(
            fail(E_OUTOFMEMORY, "upload ring full of unsubmitted data"));
    }
    ++waits_;
    if (auto waited = device.wait(*fence); !waited) {
        return std::unexpected(waited.error());
    }
    ring_.retire(device.completed());
    if (auto span = allocate(size, alignment)) {
        return *span;
    }
    return std::unexpected(fail(E_UNEXPECTED, "upload ring after wait"));
}

CoreResult<D3D12_GPU_VIRTUAL_ADDRESS>
UploadRing::upload_constants(CoreDevice& device, ConstantShadow& shadow,
                             std::uint32_t used) {
    used = std::min(used, shadow.registers());
    if (used == 0) {
        return D3D12_GPU_VIRTUAL_ADDRESS{0};
    }
    if (!shadow.needs_upload(used, ring_.batch())) {
        ++reuses_;
        return shadow.last_address();
    }
    const auto bytes = shadow.bytes(used);
    auto span = allocate_waiting(
        device,
        align_up(bytes.size(), D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT),
        D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
    if (!span) {
        return std::unexpected(span.error());
    }
    std::memcpy(span->cpu, bytes.data(), bytes.size());
    // allocate_waiting may retire spans, never close one: the batch is the
    // one of this allocation.
    shadow.mark_uploaded(used, span->gpu, ring_.batch());
    ++uploads_;
    return span->gpu;
}

// Dynamic buffers -------------------------------------------------------------

CoreResult<std::unique_ptr<DynamicBuffer>>
DynamicBuffer::create(ID3D12Device* device, std::uint32_t bytes,
                      std::uint32_t max_versions) {
    if (bytes == 0) {
        return std::unexpected(fail(E_INVALIDARG, "dynamic buffer of 0 bytes"));
    }
    std::unique_ptr<DynamicBuffer> buffer(
        new DynamicBuffer(device, bytes, max_versions));
    if (auto added = buffer->add_version(); !added) {
        return std::unexpected(added.error());
    }
    return buffer;
}

DynamicBuffer::~DynamicBuffer() {
    for (std::size_t i = 0; i < buffers_.size(); ++i) {
        if (buffers_[i] && mapped_[i] != nullptr) {
            buffers_[i]->Unmap(0, nullptr);
        }
    }
}

CoreResult<void> DynamicBuffer::add_version() {
    auto buffer = upload_buffer(device_.Get(), bytes_);
    if (!buffer) {
        return std::unexpected(buffer.error());
    }
    auto mapped = map_whole(buffer->Get());
    if (!mapped) {
        return std::unexpected(mapped.error());
    }
    buffers_.push_back(std::move(*buffer));
    mapped_.push_back(*mapped);
    return {};
}

CoreResult<DynamicBuffer::Locked> DynamicBuffer::lock(std::uint32_t d3d9_flags,
                                                      bool dynamic_usage,
                                                      std::uint64_t completed) {
    if (faulted_) {
        return std::unexpected(fail(E_OUTOFMEMORY, "dynamic buffer faulted"));
    }
    Locked locked;
    locked.decision = versions_.lock(
        lock_kind_from_d3d9_flags(d3d9_flags, dynamic_usage), completed);
    const auto& d = locked.decision;
    if (d.action == LockAction::wait) {
        return locked;
    }
    if (d.created) {
        // DynamicVersions counted the version: a failed allocation leaves
        // the buffer unusable, reported to the caller as a device error.
        if (auto added = add_version(); !added) {
            faulted_ = true;
            return std::unexpected(added.error());
        }
    }
    if (d.version >= mapped_.size()) {
        return std::unexpected(fail(E_UNEXPECTED, "dynamic buffer version"));
    }
    if (d.action == LockAction::rename) {
        ++renames_;
    } else if (d.action == LockAction::rename_and_copy) {
        ++renames_;
        ++copies_;
        // Upload memory is write-combined: this read is slow, and only taken
        // by a lock without flag on a buffer the GPU still reads.
        std::memcpy(mapped_[d.version], mapped_[d.previous], bytes_);
    }
    locked.data = mapped_[d.version];
    return locked;
}

CoreResult<DynamicBuffer::Locked>
DynamicBuffer::lock_waiting(CoreDevice& device, std::uint32_t d3d9_flags,
                            bool dynamic_usage) {
    for (int attempt = 0; attempt < 2; ++attempt) {
        auto locked = lock(d3d9_flags, dynamic_usage, device.completed());
        if (!locked || locked->decision.action != LockAction::wait) {
            return locked;
        }
        if (auto waited = device.wait(locked->decision.wait_fence); !waited) {
            return std::unexpected(waited.error());
        }
    }
    return std::unexpected(fail(E_UNEXPECTED, "dynamic buffer after wait"));
}

D3D12_GPU_VIRTUAL_ADDRESS DynamicBuffer::gpu_address() const {
    const auto v = versions_.current();
    return faulted_ || v >= buffers_.size()
               ? 0
               : buffers_[v]->GetGPUVirtualAddress();
}

// Pipeline cache --------------------------------------------------------------

const char* pso_cache_state_name(PsoCacheState state) {
    switch (state) {
    case PsoCacheState::loaded:
        return "loaded";
    case PsoCacheState::absent:
        return "absent";
    case PsoCacheState::file_refused:
        return "file refused";
    case PsoCacheState::driver_refused:
        return "driver refused";
    case PsoCacheState::unsupported:
        return "unsupported";
    }
    return "unknown";
}

CoreResult<std::unique_ptr<PsoCache>>
PsoCache::open(ID3D12Device* device, const std::filesystem::path& file,
               const PsoCacheIdentity& identity) {
    if (!cache_location_allowed(file.parent_path())) {
        return std::unexpected(
            fail(E_ACCESSDENIED, "pipeline cache inside a Git work tree"));
    }
    std::unique_ptr<PsoCache> cache(new PsoCache());
    cache->file_ = file;
    cache->identity_ = identity;
    cache->device_ = device;
    // A missing or refused list only means nothing to build ahead.
    // Nor is an oversized one read: 2048 keys take less than 400 KiB.
    constexpr std::uintmax_t kLargestKeyList = 1U << 20;
    std::error_code sized;
    const auto list_file = key_list_path(file);
    if (std::vector<std::byte> list;
        std::filesystem::file_size(list_file, sized) <= kLargestKeyList &&
        !sized && read_file(list_file, list)) {
        if (auto keys = decode_key_list(list)) {
            cache->listed_ = std::move(*keys);
        }
    }
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&cache->device1_)))) {
        cache->state_ = PsoCacheState::unsupported;
        cache->detail_ = "no ID3D12Device1";
        return cache;
    }
    std::vector<std::byte> file_bytes;
    std::span<const std::byte> payload;
    cache->state_ = PsoCacheState::absent;
    if (read_file(file, file_bytes)) {
        auto decoded = decode_cache_file(identity, file_bytes);
        if (decoded) {
            cache->blob_.assign(decoded->begin(), decoded->end());
            payload = cache->blob_;
            cache->state_ = PsoCacheState::loaded;
        } else {
            cache->state_ = PsoCacheState::file_refused;
            cache->detail_ = cache_file_refusal_name(decoded.error());
        }
    }
    HRESULT hr = cache->device1_->CreatePipelineLibrary(
        payload.data(), payload.size(), IID_PPV_ARGS(&cache->library_));
    if ((hr == D3D12_ERROR_DRIVER_VERSION_MISMATCH ||
         hr == D3D12_ERROR_ADAPTER_NOT_FOUND || hr == E_INVALIDARG) &&
        !payload.empty()) {
        cache->state_ = PsoCacheState::driver_refused;
        cache->detail_ = describe(fail(hr, "CreatePipelineLibrary"));
        cache->blob_.clear();
        hr = cache->device1_->CreatePipelineLibrary(
            nullptr, 0, IID_PPV_ARGS(&cache->library_));
    }
    if (FAILED(hr)) {
        cache->library_.Reset();
        cache->blob_.clear();
        cache->state_ = PsoCacheState::unsupported;
        cache->detail_ = describe(fail(hr, "CreatePipelineLibrary"));
    }
    return cache;
}

PsoCache::~PsoCache() {
    stop_warm_up();
    slots_.clear();
    library_.Reset(); // before blob_, which it reads
}

PsoCacheStats PsoCache::stats() const {
    const std::scoped_lock lock(mutex_);
    return stats_;
}

HRESULT PsoCache::build(const PsoName& name,
                        const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc,
                        Slot& slot) {
    ComPtr<ID3D12PipelineState> pipeline;
    PsoCacheStats added;
    HRESULT hr = E_OUTOFMEMORY;
    try {
        const auto text = pso_name_text(name);
        if (library_ && SUCCEEDED(library_->LoadGraphicsPipeline(
                            text.c_str(), &desc, IID_PPV_ARGS(&pipeline)))) {
            hr = S_OK;
            ++added.library_hits;
        } else {
            hr = device_->CreateGraphicsPipelineState(&desc,
                                                      IID_PPV_ARGS(&pipeline));
            if (SUCCEEDED(hr)) {
                ++added.created;
            }
            if (SUCCEEDED(hr) && library_) {
                if (SUCCEEDED(library_->StorePipeline(text.c_str(),
                                                      pipeline.Get()))) {
                    ++added.stored;
                } else {
                    ++added.store_failures;
                }
            }
        }
    } catch (const std::bad_alloc&) {
        // The slot must be filed all the same: a draw may wait for it.
    }
    {
        const std::scoped_lock lock(mutex_);
        slot.pipeline = std::move(pipeline);
        slot.done = true;
        stats_.library_hits += added.library_hits;
        stats_.created += added.created;
        stats_.stored += added.stored;
        stats_.store_failures += added.store_failures;
        dirty_ = dirty_ || added.stored != 0;
    }
    built_.notify_all();
    return hr;
}

CoreResult<ID3D12PipelineState*>
PsoCache::get(const PsoKey& key,
              const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc) {
    const auto name = pso_name(key);
    Slot* slot = nullptr;
    {
        std::unique_lock lock(mutex_);
        const auto [it, fresh] = slots_.try_emplace(name);
        slot = &it->second;
        if (!fresh) {
            built_.wait(lock, [&] { return slot->done; });
        }
        if (slot->pipeline) {
            ++stats_.memory_hits;
        } else {
            slot->done = false; // new, or refused before: tried here
        }
    }
    if (!slot->pipeline) {
        if (const HRESULT hr = build(name, desc, *slot); FAILED(hr)) {
            return std::unexpected(fail(hr, "CreateGraphicsPipelineState"));
        }
    }
    if (!slot->used) {
        slot->used = true;
        used_.push_back(encode_pso_key(key));
    }
    return slot->pipeline.Get();
}

void PsoCache::warm_up(ID3D12RootSignature* root_signature,
                       PsoProgramLoader loader) {
    stop_warm_up();
    warm_ = {};
    warm_.listed = listed_.size();
    if (listed_.empty() || !loader) {
        warm_.finished = true;
        return;
    }
    try {
        warm_thread_ = std::jthread(
            [this, root = ComPtr<ID3D12RootSignature>(root_signature),
             load = std::move(loader)](const std::stop_token& stop) {
                (void)SetThreadPriority(GetCurrentThread(),
                                        THREAD_PRIORITY_BELOW_NORMAL);
                run_warm_up(stop, root.Get(), load);
            });
    } catch (const std::system_error&) {
        warm_.finished = true; // no thread: the draws build, as before
    }
}

void PsoCache::run_warm_up(const std::stop_token& stop,
                           ID3D12RootSignature* root_signature,
                           const PsoProgramLoader& loader) {
    LARGE_INTEGER frequency{};
    LARGE_INTEGER start{};
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&start);
    const auto count = [&](std::size_t PsoWarmUp::* field) {
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        const std::scoped_lock lock(mutex_);
        ++(warm_.*field);
        warm_.us = static_cast<std::uint64_t>((now.QuadPart - start.QuadPart) *
                                              1000000 / frequency.QuadPart);
    };
    for (const auto& bytes : listed_) {
        if (stop.stop_requested()) {
            return;
        }
        try {
            const auto key = decode_pso_key(bytes);
            const auto programs = key ? loader(*key) : std::nullopt;
            if (!programs) {
                count(&PsoWarmUp::skipped);
                continue;
            }
            std::vector<D3D12_INPUT_ELEMENT_DESC> elements;
            D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
            fill_pipeline_desc(key->state, root_signature, programs->vertex,
                               programs->pixel, elements, desc);
            if (!programs->geometry.empty()) {
                desc.GS = {programs->geometry.data(),
                           programs->geometry.size()};
            }
            const auto name = pso_name(*key);
            Slot* slot = nullptr;
            {
                const std::scoped_lock lock(mutex_);
                const auto [it, fresh] = slots_.try_emplace(name);
                slot = fresh ? &it->second : nullptr;
            }
            if (slot == nullptr) {
                count(&PsoWarmUp::skipped);
                continue;
            }
            const HRESULT hr = build(name, desc, *slot);
            count(SUCCEEDED(hr) ? &PsoWarmUp::ready : &PsoWarmUp::failed);
            if (hr == E_OUTOFMEMORY ||
                device_->GetDeviceRemovedReason() != S_OK) {
                break; // the draws keep what is left
            }
        } catch (...) {
            break; // memory is short, or a loader threw: same answer
        }
    }
    const std::scoped_lock lock(mutex_);
    warm_.finished = true;
}

void PsoCache::stop_warm_up() {
    if (warm_thread_.joinable()) {
        warm_thread_.request_stop();
        warm_thread_.join();
    }
}

PsoWarmUp PsoCache::warm_up_state() const {
    const std::scoped_lock lock(mutex_);
    return warm_;
}

CoreResult<bool> PsoCache::save() {
    stop_warm_up(); // the library must not grow while it is written
    auto library = save_library();
    auto keys = save_keys();
    if (!library) {
        return library;
    }
    if (!keys) {
        return keys;
    }
    return *library || *keys;
}

CoreResult<bool> PsoCache::save_library() {
    if (!library_ || !dirty_) {
        return false;
    }
    const auto size = library_->GetSerializedSize();
    std::vector<std::byte> payload(size);
    const HRESULT hr = library_->Serialize(payload.data(), payload.size());
    if (FAILED(hr)) {
        return std::unexpected(fail(hr, "ID3D12PipelineLibrary::Serialize"));
    }
    auto written = replace_file(file_, encode_cache_file(identity_, payload));
    if (written) {
        dirty_ = false;
    }
    return written;
}

// The keys of this session first, then the older ones while there is room.
CoreResult<bool> PsoCache::save_keys() {
    auto keys = used_;
    std::unordered_set<std::uint64_t> seen;
    for (const auto& key : keys) {
        seen.insert(fnv1a64(key, 0));
    }
    for (const auto& key : listed_) {
        if (keys.size() < kMaxListedKeys &&
            seen.insert(fnv1a64(key, 0)).second) {
            keys.push_back(key);
        }
    }
    if (keys == listed_) {
        return false;
    }
    auto written = replace_file(key_list_path(file_), encode_key_list(keys));
    if (written) {
        listed_ = std::move(keys);
    }
    return written;
}

const char* usage_semantic_name(std::uint8_t usage) {
    // Same table as the SM2 translator (D3DDECLUSAGE order).
    static constexpr const char* kNames[] = {
        "POSITION", "BLENDWEIGHT", "BLENDINDICES", "NORMAL",     "PSIZE",
        "TEXCOORD", "TANGENT",     "BINORMAL",     "TESSFACTOR", "POSITIONT",
        "COLOR",    "FOG",         "DEPTH",        "SAMPLE"};
    return usage < std::size(kNames) ? kNames[usage] : nullptr;
}

void fill_pipeline_desc(const PipelineState& state,
                        ID3D12RootSignature* root_signature,
                        std::span<const std::byte> vertex_dxil,
                        std::span<const std::byte> pixel_dxil,
                        std::vector<D3D12_INPUT_ELEMENT_DESC>& elements,
                        D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc) {
    elements.clear();
    for (const auto& e : state.elements) {
        D3D12_INPUT_ELEMENT_DESC element{};
        const char* name = usage_semantic_name(e.usage);
        element.SemanticName = name != nullptr ? name : "TEXCOORD";
        element.SemanticIndex = e.usage_index;
        element.Format = static_cast<DXGI_FORMAT>(e.format);
        element.InputSlot = e.stream;
        element.AlignedByteOffset = e.offset;
        element.InputSlotClass =
            e.per_instance != 0 ? D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA
                                : D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
        element.InstanceDataStepRate = e.per_instance != 0 ? 1U : 0U;
        elements.push_back(element);
    }
    desc = {};
    desc.pRootSignature = root_signature;
    desc.VS = {vertex_dxil.data(), vertex_dxil.size()};
    desc.PS = {pixel_dxil.data(), pixel_dxil.size()};
    auto& blend = desc.BlendState.RenderTarget[0];
    blend.BlendEnable = state.blend_enable != 0;
    blend.SrcBlend = static_cast<D3D12_BLEND>(state.src_blend);
    blend.DestBlend = static_cast<D3D12_BLEND>(state.dest_blend);
    blend.BlendOp = static_cast<D3D12_BLEND_OP>(state.blend_op);
    blend.SrcBlendAlpha = static_cast<D3D12_BLEND>(state.src_blend_alpha);
    blend.DestBlendAlpha = static_cast<D3D12_BLEND>(state.dest_blend_alpha);
    blend.BlendOpAlpha = static_cast<D3D12_BLEND_OP>(state.blend_op_alpha);
    blend.LogicOp = D3D12_LOGIC_OP_NOOP;
    blend.RenderTargetWriteMask = state.write_mask;
    desc.BlendState.AlphaToCoverageEnable = state.alpha_to_coverage != 0;
    for (UINT i = 1; i < 8; ++i) {
        desc.BlendState.RenderTarget[i] = blend;
    }
    desc.SampleMask = UINT_MAX;
    auto& raster = desc.RasterizerState;
    raster.FillMode = static_cast<D3D12_FILL_MODE>(state.fill_mode);
    raster.CullMode = static_cast<D3D12_CULL_MODE>(state.cull_mode);
    raster.FrontCounterClockwise = state.front_ccw != 0;
    raster.DepthBias = state.depth_bias;
    raster.SlopeScaledDepthBias = state.slope_scaled_depth_bias;
    raster.DepthClipEnable = TRUE;
    raster.MultisampleEnable = state.sample_count > 1;
    auto& depth = desc.DepthStencilState;
    depth.DepthEnable = state.depth_enable != 0;
    depth.DepthWriteMask = state.depth_write != 0 ? D3D12_DEPTH_WRITE_MASK_ALL
                                                  : D3D12_DEPTH_WRITE_MASK_ZERO;
    depth.DepthFunc = static_cast<D3D12_COMPARISON_FUNC>(state.depth_func);
    depth.StencilEnable = state.stencil_enable != 0;
    depth.StencilReadMask = state.stencil_read_mask;
    depth.StencilWriteMask = state.stencil_write_mask;
    const auto face = [](const std::array<std::uint8_t, 4>& s) {
        D3D12_DEPTH_STENCILOP_DESC op{};
        op.StencilFailOp = static_cast<D3D12_STENCIL_OP>(s[0]);
        op.StencilDepthFailOp = static_cast<D3D12_STENCIL_OP>(s[1]);
        op.StencilPassOp = static_cast<D3D12_STENCIL_OP>(s[2]);
        op.StencilFunc = static_cast<D3D12_COMPARISON_FUNC>(s[3]);
        return op;
    };
    depth.FrontFace = face(state.stencil_front);
    depth.BackFace = face(state.stencil_back);
    desc.InputLayout = {elements.data(), static_cast<UINT>(elements.size())};
    desc.PrimitiveTopologyType =
        static_cast<D3D12_PRIMITIVE_TOPOLOGY_TYPE>(state.topology_type);
    desc.NumRenderTargets = std::min<UINT>(state.render_target_count, 4);
    for (UINT i = 0; i < desc.NumRenderTargets; ++i) {
        desc.RTVFormats[i] =
            static_cast<DXGI_FORMAT>(state.render_target_formats[i]);
    }
    desc.DSVFormat = static_cast<DXGI_FORMAT>(state.depth_format);
    desc.SampleDesc.Count = std::max<UINT>(state.sample_count, 1);
    desc.SampleDesc.Quality = state.sample_quality;
}

// Swap chain ------------------------------------------------------------------

CoreResult<std::unique_ptr<DirectSwapChain>>
DirectSwapChain::create(CoreDevice& device, HWND window,
                        const SwapChainOptions& options) {
    std::unique_ptr<DirectSwapChain> chain(new DirectSwapChain());
    chain->tearing_ = options.allow_tearing && device.tearing_supported();
    chain->flags_ = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT |
                    (chain->tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0U);
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = options.width;
    desc.Height = options.height;
    desc.Format = options.format;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    chain->count_ = std::clamp(options.buffer_count, 2U, kMaxBuffers);
    desc.BufferCount = chain->count_;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    desc.Flags = chain->flags_;
    ComPtr<IDXGISwapChain1> swap1;
    HRESULT hr = device.factory()->CreateSwapChainForHwnd(
        device.queue(), window, &desc, nullptr, nullptr, &swap1);
    if (FAILED(hr)) {
        return std::unexpected(fail(hr, "CreateSwapChainForHwnd"));
    }
    // The game handles Alt+Enter itself through D3D9.
    device.factory()->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER);
    hr = swap1.As(&chain->swap_);
    if (FAILED(hr)) {
        return std::unexpected(fail(hr, "IDXGISwapChain3"));
    }
    hr = chain->swap_->SetMaximumFrameLatency(
        std::max<std::uint32_t>(options.max_latency, 1));
    if (FAILED(hr)) {
        return std::unexpected(fail(hr, "SetMaximumFrameLatency"));
    }
    chain->latency_ = chain->swap_->GetFrameLatencyWaitableObject();
    if (chain->latency_ == nullptr) {
        return std::unexpected(fail(E_FAIL, "GetFrameLatencyWaitableObject"));
    }
    if (auto acquired = chain->acquire(); !acquired) {
        return std::unexpected(acquired.error());
    }
    return chain;
}

DirectSwapChain::~DirectSwapChain() {
    for (auto& b : buffers_) {
        b.Reset();
    }
    if (latency_ != nullptr) {
        CloseHandle(latency_);
    }
}

CoreResult<void> DirectSwapChain::acquire() {
    for (UINT i = 0; i < count_; ++i) {
        const HRESULT hr = swap_->GetBuffer(i, IID_PPV_ARGS(&buffers_[i]));
        if (FAILED(hr)) {
            return std::unexpected(fail(hr, "IDXGISwapChain::GetBuffer"));
        }
    }
    return {};
}

DWORD DirectSwapChain::wait_frame(DWORD milliseconds) {
    return WaitForSingleObjectEx(latency_, milliseconds, TRUE);
}

CoreResult<HRESULT> DirectSwapChain::present(std::uint32_t sync_interval) {
    const UINT flags =
        sync_interval == 0 && tearing_ ? DXGI_PRESENT_ALLOW_TEARING : 0U;
    // Full-frame path for DXGI capture. The direct device has no runtime
    // D3D9 presentation. Never present twice, including on an error.
    const DXGI_PRESENT_PARAMETERS full_frame{};
    HRESULT hr{};
    {
        const PresentWait wait;
        hr = swap_->Present1(sync_interval, flags, &full_frame);
    }
    if (FAILED(hr)) {
        return std::unexpected(fail(hr, "IDXGISwapChain1::Present1"));
    }
    return hr;
}

CoreResult<void> DirectSwapChain::resize(std::uint32_t width,
                                         std::uint32_t height) {
    for (auto& b : buffers_) {
        b.Reset();
    }
    const HRESULT hr = swap_->ResizeBuffers(count_, width, height,
                                            DXGI_FORMAT_UNKNOWN, flags_);
    if (FAILED(hr)) {
        return std::unexpected(fail(hr, "IDXGISwapChain::ResizeBuffers"));
    }
    return acquire();
}

std::uint32_t DirectSwapChain::current_index() const {
    return swap_->GetCurrentBackBufferIndex();
}

} // namespace tdur::render::d3d12core
