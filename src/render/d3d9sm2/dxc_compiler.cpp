// Loader of the DirectX Shader Compiler present on the workstation. New
// platform code written for the project.

#include "tdur/render/d3d9sm2/dxc_compiler.hpp"

#include <windows.h>

#include <objbase.h>
#include <unknwn.h>

#include <bit>
#include <d3dcompiler.h>
#include <dxcapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdlib>
#include <format>

namespace tdur::render::d3d9sm2 {
namespace {

using Microsoft::WRL::ComPtr;
using CreateInstance = HRESULT(WINAPI*)(REFCLSID, REFIID, LPVOID*);

std::wstring widen(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring wide(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        wide.data(), size);
    return wide;
}

std::vector<int> version_parts(const std::wstring& name) {
    std::vector<int> parts;
    int value = 0;
    bool digit = false;
    for (const auto c : name) {
        if (c >= L'0' && c <= L'9') {
            value = value * 10 + (c - L'0');
            digit = true;
        } else if (c == L'.') {
            parts.push_back(value);
            value = 0;
            digit = false;
        } else {
            return {};
        }
    }
    if (digit) {
        parts.push_back(value);
    }
    return parts;
}

} // namespace

std::optional<std::filesystem::path> find_windows_kit_dxc() {
    wchar_t* base = nullptr;
    std::size_t length = 0;
    std::filesystem::path root = L"C:\\Program Files (x86)";
    if (_wdupenv_s(&base, &length, L"ProgramFiles(x86)") == 0 && base) {
        root = base;
    }
    std::free(base);
    const auto bin = root / L"Windows Kits" / L"10" / L"bin";
    std::error_code error;
    std::optional<std::filesystem::path> best;
    std::vector<int> best_version;
    for (const auto& entry : std::filesystem::directory_iterator(bin, error)) {
        const auto version = version_parts(entry.path().filename().wstring());
        if (version.empty()) {
            continue;
        }
        const auto candidate = entry.path() / L"x64";
        if (!std::filesystem::exists(candidate / L"dxcompiler.dll", error) ||
            !std::filesystem::exists(candidate / L"dxil.dll", error)) {
            continue;
        }
        if (!best || version > best_version) {
            best = candidate;
            best_version = version;
        }
    }
    return best;
}

std::expected<FxcCompiler, std::string> FxcCompiler::load() {
    static const HMODULE lib = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr,
                                              LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!lib)
        return std::unexpected("System32 d3dcompiler_47 unavailable");
    auto proc = GetProcAddress(lib, "D3DCompile");
    if (!proc)
        return std::unexpected("D3DCompile unavailable");
    return FxcCompiler(std::bit_cast<void*>(proc));
}

std::expected<std::vector<std::byte>, std::string> FxcCompiler::compile(
    std::string_view hlsl, std::string_view target,
    std::span<const std::pair<std::string, std::string>> defines) const {
    const char* profile = target == "vs_6_0"   ? "vs_5_1"
                          : target == "ps_6_0" ? "ps_5_1"
                          : target == "gs_6_0" ? "gs_5_1"
                                               : nullptr;
    if (!profile)
        return std::unexpected("unexpected shader profile");
    std::vector<D3D_SHADER_MACRO> macros;
    for (const auto& [name, value] : defines)
        macros.push_back({name.c_str(), value.c_str()});
    macros.push_back({nullptr, nullptr});
    ComPtr<ID3DBlob> code, diag;
    const auto proc = std::bit_cast<decltype(&D3DCompile)>(compile_);
    auto hr =
        proc(hlsl.data(), hlsl.size(), "local", macros.data(), nullptr, "main",
             profile, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &diag);
    if (FAILED(hr) || !code || !code->GetBufferSize()) {
        if (diag)
            return std::unexpected(
                std::string(static_cast<const char*>(diag->GetBufferPointer()),
                            diag->GetBufferSize()));
        return std::unexpected("D3DCompile failed");
    }
    const auto* begin = static_cast<const std::byte*>(code->GetBufferPointer());
    return std::vector<std::byte>(begin, begin + code->GetBufferSize());
}

bool dxil_container_signed(std::span<const std::byte> blob) {
    if (blob.size() < 20 || blob[0] != std::byte{'D'} ||
        blob[1] != std::byte{'X'} || blob[2] != std::byte{'B'} ||
        blob[3] != std::byte{'C'}) {
        return false;
    }
    return std::ranges::any_of(blob.subspan(4, 16),
                               [](std::byte b) { return b != std::byte{0}; });
}

std::expected<DxcCompiler, std::string>
DxcCompiler::load(const std::filesystem::path& directory) {
    // dxcompiler.dll loads "dxil.dll" by name to sign its output; a module
    // already loaded under that name is reused, so load it first by path.
    const auto validator = directory / L"dxil.dll";
    if (LoadLibraryExW(validator.c_str(), nullptr,
                       LOAD_WITH_ALTERED_SEARCH_PATH) == nullptr) {
        return std::unexpected(std::format("cannot load {} (error {})",
                                           validator.string(), GetLastError()));
    }
    const auto compiler = directory / L"dxcompiler.dll";
    const auto module = LoadLibraryExW(compiler.c_str(), nullptr,
                                       LOAD_WITH_ALTERED_SEARCH_PATH);
    if (module == nullptr) {
        return std::unexpected(std::format("cannot load {} (error {})",
                                           compiler.string(), GetLastError()));
    }
    const auto create = GetProcAddress(module, "DxcCreateInstance");
    if (create == nullptr) {
        return std::unexpected("DxcCreateInstance is missing");
    }
    return DxcCompiler(directory, reinterpret_cast<void*>(create));
}

std::expected<std::vector<std::byte>, std::string> DxcCompiler::compile(
    std::string_view hlsl, std::string_view target,
    std::span<const std::pair<std::string, std::string>> defines) const {
    const auto create = reinterpret_cast<CreateInstance>(create_instance_);
    ComPtr<IDxcCompiler3> compiler;
    if (FAILED(create(CLSID_DxcCompiler, IID_PPV_ARGS(&compiler)))) {
        return std::unexpected("DxcCreateInstance(CLSID_DxcCompiler) failed");
    }
    std::vector<std::wstring> storage = {
        L"-T",   widen(target),    L"-E",
        L"main", L"-HV",           L"2018",
        L"-O3",  L"-Qstrip_debug", L"-Qstrip_reflect"};
    for (const auto& [name, value] : defines) {
        storage.push_back(L"-D");
        storage.push_back(widen(name) + L"=" + widen(value));
    }
    std::vector<LPCWSTR> arguments;
    for (const auto& a : storage) {
        arguments.push_back(a.c_str());
    }
    DxcBuffer source{};
    source.Ptr = hlsl.data();
    source.Size = hlsl.size();
    source.Encoding = DXC_CP_UTF8;
    ComPtr<IDxcResult> result;
    if (FAILED(compiler->Compile(&source, arguments.data(),
                                 static_cast<UINT32>(arguments.size()), nullptr,
                                 IID_PPV_ARGS(&result)))) {
        return std::unexpected("IDxcCompiler3::Compile failed");
    }
    HRESULT status = E_FAIL;
    result->GetStatus(&status);
    if (FAILED(status)) {
        ComPtr<IDxcBlobUtf8> errors;
        result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&errors), nullptr);
        std::string message = "compilation failed";
        if (errors && errors->GetStringLength() > 0) {
            message.assign(errors->GetStringPointer(),
                           errors->GetStringLength());
        }
        return std::unexpected(std::move(message));
    }
    ComPtr<IDxcBlob> object;
    result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&object), nullptr);
    if (!object || object->GetBufferSize() == 0) {
        return std::unexpected("compilation produced no object");
    }
    const auto* bytes =
        static_cast<const std::byte*>(object->GetBufferPointer());
    return std::vector<std::byte>(bytes, bytes + object->GetBufferSize());
}

} // namespace tdur::render::d3d9sm2
