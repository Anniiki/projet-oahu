#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>

namespace tdur::render::d3d9sm2 {
enum class CacheError {
    none,
    input,
    folder,
    space,
    compiler,
    write,
    incomplete,
    cancelled,
    busy
};
struct CacheJob {
    std::filesystem::path game, cache;
    std::optional<std::filesystem::path> dxc_dir;
    unsigned jobs = 4;
    bool shadows = true;
    bool compile = true;
    bool retail = false;
    bool indexed = false;
    bool fxc = false;
    bool refresh = false; // force verification even on an unchanged index
    std::stop_token stop;
    // Serialized notifications, possibly from worker threads.
    std::function<void(size_t, size_t)> progress;
    std::optional<uintmax_t> space_limit;
};
struct CacheResult {
    CacheError error{};
    std::string message;
    size_t done{}, total{}, reused{}, generated{};
    bool fast = false;
    explicit operator bool() const { return error == CacheError::none; }
};
std::filesystem::path player_cache_root();
CacheResult prepare_cache(const CacheJob& job);
} // namespace tdur::render::d3d9sm2
