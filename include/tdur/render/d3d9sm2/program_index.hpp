#pragma once
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace tdur::render::d3d9sm2 {
// Local little-endian Windows cache. No structure layout on disk.
class ProgramIndex {
  public:
    struct Range {
        uint64_t offset;
        uint32_t size;
        std::array<char, 64> hash{};
    };
    static constexpr uint32_t magic = 0x3150414f;
    static constexpr uint32_t max_entries = 65536;
    static constexpr uint32_t max_size = 16 * 1024 * 1024;
    static constexpr size_t name_bytes = 96;
    static constexpr uint64_t record_size =
        name_bytes + 64 + sizeof(uint64_t) + sizeof(uint32_t);
    static constexpr uint64_t header_size = 12;
    bool open(const std::filesystem::path& path, uint32_t version) {
        entries_.clear();
        std::ifstream in(path, std::ios::binary | std::ios::ate);
        if (!in)
            return false;
        auto length = static_cast<uint64_t>(in.tellg());
        in.seekg(0);
        std::array<uint32_t, 3> header{};
        if (!in.read(reinterpret_cast<char*>(header.data()), sizeof(header)) ||
            header[0] != magic || header[1] != version || !header[2] ||
            header[2] > max_entries)
            return false;
        uint64_t offset = header_size + record_size * header[2];
        if (offset > length)
            return false;
        decltype(entries_) pending;
        for (uint32_t i = 0; i < header[2]; ++i) {
            std::array<char, name_bytes> name{};
            Range r{};
            if (!in.read(name.data(), name.size()) ||
                !in.read(reinterpret_cast<char*>(&r.offset), 8) ||
                !in.read(reinterpret_cast<char*>(&r.size), 4) ||
                !in.read(r.hash.data(), 64) || !name.front() || name.back() ||
                r.offset != offset || !r.size || r.size > max_size ||
                r.size > length - offset ||
                !pending.emplace(name.data(), r).second)
                return false;
            offset += r.size;
        }
        if (offset != length)
            return false;
        entries_ = std::move(pending);
        return true;
    }
    bool read(std::ifstream& in, const std::string& name,
              std::vector<std::byte>& data) const {
        auto it = entries_.find(name);
        if (it == entries_.end())
            return false;
        in.clear();
        in.seekg(static_cast<std::streamoff>(it->second.offset));
        data.resize(it->second.size);
        return bool(
            in.read(reinterpret_cast<char*>(data.data()), it->second.size));
    }
    const auto& entries() const { return entries_; }

  private:
    std::map<std::string, Range> entries_;
};
} // namespace tdur::render::d3d9sm2
