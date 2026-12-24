// Read-only compatibility measurement. No device, execution or output blob.
#include "tdur/render/d3d9sm2/program_index.hpp"
#include "tdur/render/d3d9sm2/sm2_hlsl.hpp"
#include <atomic>
#include <bit>
#include <chrono>
#include <d3dcompiler.h>
#include <iostream>
#include <thread>
#include <windows.h>
#include <wrl/client.h>

namespace {
namespace sm = tdur::render::d3d9sm2;
struct Source {
    std::string hlsl;
    bool vertex;
    std::string error;
};

std::string compile(const Source& source, decltype(&D3DCompile) compiler) {
    Microsoft::WRL::ComPtr<ID3DBlob> code, log;
    auto hr = compiler(source.hlsl.data(), source.hlsl.size(), "local", nullptr,
                       nullptr, "main", source.vertex ? "vs_5_1" : "ps_5_1",
                       D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &log);
    if (SUCCEEDED(hr) && code && code->GetBufferSize())
        return {};
    if (!log)
        return "no diagnostic";
    std::string_view text(static_cast<const char*>(log->GetBufferPointer()),
                          log->GetBufferSize());
    auto pos = text.find("error ");
    if (pos == text.npos)
        return "unknown diagnostic";
    text.remove_prefix(pos);
    return std::string(text.substr(0, text.find_first_of("\r\n\0", 0, 3)));
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 2)
        return 2;
    const std::filesystem::path file = argv[1];
    sm::ProgramIndex index;
    const bool loose = std::filesystem::is_directory(file);
    if (!loose && !index.open(file, sm::kTranslatorVersion))
        return 2;
    std::ifstream in(file, std::ios::binary);
    std::vector<Source> items;
    size_t vertices = 0, bytes = 0;
    auto entries = index.entries();
    if (loose) {
        for (const auto& item : std::filesystem::directory_iterator(file)) {
            const auto leaf = item.path().filename().string();
            if (!leaf.ends_with(".hlsl"))
                continue;
            if (entries.size() >= 4470 || item.file_size() > 1024 * 1024)
                return 2;
            entries[leaf].size = static_cast<uint32_t>(item.file_size());
        }
    }
    auto read = [&](const std::string& key, std::vector<std::byte>& data) {
        if (!loose)
            return index.read(in, key, data);
        std::ifstream input(file / key, std::ios::binary | std::ios::ate);
        auto n = input.tellg();
        if (n <= 0 || n > 1024 * 1024)
            return false;
        input.seekg(0);
        data.resize(static_cast<size_t>(n));
        return bool(input.read(reinterpret_cast<char*>(data.data()),
                               static_cast<std::streamsize>(n)));
    };
    for (const auto& [name, range] : entries) {
        if (!name.ends_with(".hlsl"))
            continue;
        std::vector<std::byte> source, metadata;
        if (name.size() != 69 || range.size > 1024 * 1024 ||
            (bytes += range.size) > 256 * 1024 * 1024 || !read(name, source) ||
            !read(name.substr(0, 64) + ".meta", metadata))
            return 2;
        std::string_view meta(reinterpret_cast<const char*>(metadata.data()),
                              metadata.size());
        const bool vertex = meta.contains("\ntarget=vs_6_0\n");
        if (vertex == meta.contains("\ntarget=ps_6_0\n"))
            return 2;
        vertices += vertex;
        items.push_back(
            {std::string(reinterpret_cast<const char*>(source.data()),
                         source.size()),
             vertex,
             {}});
    }
    if (items.size() != 4470 || vertices == 0 || vertices == items.size())
        return 2;
    HMODULE lib = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr,
                                 LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!lib)
        return 2;
    auto compiler =
        std::bit_cast<decltype(&D3DCompile)>(GetProcAddress(lib, "D3DCompile"));
    if (!compiler)
        return 2;
    std::atomic_size_t next{};
    auto begin = std::chrono::steady_clock::now();
    std::vector<std::jthread> workers;
    for (int i = 0; i < 6; ++i)
        workers.emplace_back([&] {
            while (true) {
                auto n = next.fetch_add(1);
                if (n >= items.size())
                    break;
                items[n].error = compile(items[n], compiler);
            }
        });
    workers.clear();
    auto elapsed =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - begin);
    FreeLibrary(lib);
    std::map<std::string, size_t> diag;
    size_t vs = 0, ps = 0;
    for (const auto& item : items)
        if (!item.error.empty()) {
            ++diag[item.error];
            ++(item.vertex ? vs : ps);
        }
    std::cout << "base=" << items.size() << " vs=" << vertices
              << " ps=" << items.size() - vertices << " failed_vs=" << vs
              << " failed_ps=" << ps << " seconds=" << elapsed.count() << '\n';
    for (const auto& [reason, count] : diag)
        std::cout << count << " " << reason << '\n';
    return 0;
}
