#pragma once

// Thin loader of the DirectX Shader Compiler (dxcompiler.dll and dxil.dll)
// found on the workstation, for local compilation of translated programs.
// Windows only. New platform code; nothing of DXC is redistributed.

#include <cstddef>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tdur::render::d3d9sm2 {

// Newest "Windows Kits/10/bin/<version>/x64" holding both DLLs, if any.
[[nodiscard]] std::optional<std::filesystem::path> find_windows_kit_dxc();

// True when a DXIL container carries a non-zero validation digest, which
// D3D12 requires outside of its experimental mode.
[[nodiscard]] bool dxil_container_signed(std::span<const std::byte> blob);

// System32 only, compiled for the equivalent shader model 5.1 profile.
class FxcCompiler {
  public:
    static std::expected<FxcCompiler, std::string> load();
    std::expected<std::vector<std::byte>, std::string>
    compile(std::string_view hlsl, std::string_view target,
            std::span<const std::pair<std::string, std::string>> defines = {})
        const;

  private:
    explicit FxcCompiler(void* proc) : compile_(proc) {}
    void* compile_;
};
class DxcCompiler {
  public:
    // Loads dxil.dll then dxcompiler.dll from `directory` (process lifetime).
    [[nodiscard]] static std::expected<DxcCompiler, std::string>
    load(const std::filesystem::path& directory);

    // Compiles `main` of `hlsl` for `target` ("vs_6_0", "ps_6_0") with HLSL
    // 2018 rules. Thread-safe: each call creates its own compiler object.
    [[nodiscard]] std::expected<std::vector<std::byte>, std::string>
    compile(std::string_view hlsl, std::string_view target,
            std::span<const std::pair<std::string, std::string>> defines = {})
        const;

    [[nodiscard]] const std::filesystem::path& directory() const {
        return directory_;
    }

  private:
    DxcCompiler(std::filesystem::path directory, void* create_instance)
        : directory_(std::move(directory)), create_instance_(create_instance) {}

    std::filesystem::path directory_;
    void* create_instance_ = nullptr;
};

} // namespace tdur::render::d3d9sm2
