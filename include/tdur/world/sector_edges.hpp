#pragma once
#include "tdur/assets/bank_archive.hpp"
#include "tdur/world/sector_window.hpp"
#include <cctype>
#include <deque>
#include <filesystem>
#include <map>
#include <stdexcept>

namespace tdur::world {
// Sector borders in Hawai are not identical, including land meeting sea
// floor. Take the higher source sample at each common point. Consult all
// incident sectors even at staggered T junctions, never the load order.
class SectorEdges {
    struct Strip {
        std::array<float, 257> west, east, north, south;
        explicit Strip(const assets::TerrainHeightmap& tile) {
            if (tile.samples_x() != 257 || tile.samples_z() != 257 ||
                tile.spacing() != 3 || !grid_aligned(tile.instance_transform()))
                throw std::runtime_error("Unsupported sector grid");
            for (unsigned i = 0; i <= 256; ++i) {
                west[i] = tile.height(0, i);
                east[i] = tile.height(256, i);
                north[i] = tile.height(i, 0);
                south[i] = tile.height(i, 256);
            }
        }
        float at(int x, int z) const {
            if (x == 0)
                return west[z];
            if (x == 256)
                return east[z];
            if (z == 0)
                return north[x];
            if (z == 256)
                return south[x];
            throw std::logic_error("Expected a sector border");
        }
    };
    std::filesystem::path root_;
    std::string level_;
    std::map<SectorKey, std::optional<Strip>> cache_;
    std::deque<SectorKey> order_;

    static std::span<const std::byte> member(const assets::BankArchive& bank,
                                             const std::string& name) {
        auto lower = [](unsigned char c) { return char(std::tolower(c)); };
        for (size_t i = 0; i < bank.entries().size(); ++i)
            if (std::ranges::equal(bank.entries()[i].name, name, {}, lower,
                                   lower)) {
                auto data = bank.stored_bytes(i);
                if (!data)
                    throw std::runtime_error(data.error().detail);
                return *data;
            }
        throw std::runtime_error("Missing " + name);
    }
    void remember(SectorKey key, std::optional<Strip> value) {
        if (cache_.size() >= 288) {
            cache_.erase(order_.front());
            order_.pop_front();
        }
        order_.push_back(key);
        cache_.emplace(key, std::move(value));
    }
    void fetch(SectorKey key) {
        if (cache_.contains(key))
            return;
        auto where = locate_sector_705190({}, key.coordinate());
        if (!where)
            throw std::runtime_error(where.error());
        const auto path = root_ / sector_bank_path(*where, level_);
        if (!std::filesystem::is_regular_file(path)) {
            remember(key, {});
            return;
        }
        const auto bank = assets::BankArchive::read_file(path);
        if (!bank)
            throw std::runtime_error(where->name + ": " + bank.error().detail);
        auto parsed = assets::TerrainHeightmap::parse(
            member(*bank, where->name + ".3DD"),
            member(*bank, where->name + ".3DG"));
        if (!parsed)
            throw std::runtime_error(where->name + ": " +
                                     parsed.error().detail);
        remember(key, Strip(*parsed));
    }

  public:
    SectorEdges(std::filesystem::path root, std::string level)
        : root_(std::move(root)), level_(std::move(level)) {}
    std::vector<float> joined(SectorKey key,
                              const assets::TerrainHeightmap& tile) {
        const Strip edge(tile);
        if (!cache_.contains(key))
            remember(key, edge);
        std::vector<float> result(tile.heights().begin(), tile.heights().end());
        for (int r = std::max(0, key.row - 1); r <= std::min(71, key.row + 1);
             ++r)
            for (int c = std::max(0, key.column - 1);
                 c <= std::min(87, key.column + 1); ++c) {
                SectorKey other{r, c};
                if (other == key)
                    continue;
                const int dx = int(other.x() - key.x()) / 3;
                const int dz = int(other.z() - key.z()) / 3;
                if (std::abs(dx) > 256)
                    continue;
                fetch(other);
                const auto& strip = cache_.at(other);
                if (!strip)
                    continue;
                for (int z = std::max(0, dz); z <= std::min(256, dz + 256); ++z)
                    for (int x = std::max(0, dx); x <= std::min(256, dx + 256);
                         ++x) {
                        auto& h = result[z * 257 + x];
                        h = std::max(h, strip->at(x - dx, z - dz));
                    }
            }
        return result;
    }
};
} // namespace tdur::world
