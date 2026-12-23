// Read-only corpus check. Supply the Euro/Bnk directory of a local copy.
#include "tdur/assets/bank_archive.hpp"
#include "tdur/world/sector_edges.hpp"
#include "tdur/world/terrain_field.hpp"
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <map>
#include <stdexcept>

namespace {
using namespace tdur;
using Edge = std::pair<int, int>;
std::span<const std::byte> member(const assets::BankArchive& bank,
                                  std::string name) {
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
} // namespace
int main(int argc, char** argv) {
    if (argc != 2)
        return 2;
    world::SectorEdges seams(argv[1], "Hawai");
    std::map<Edge, float> edges;
    unsigned banks = 0, comparisons = 0, misaligned = 0, errors = 0;
    float worst = 0;
    unsigned dry = 0, large = 0;
    for (int row = 0; row < 72; ++row)
        for (int col = 0; col < 88; ++col) {
            const world::SectorKey k{row, col};
            try {
                const auto where =
                    world::locate_sector_705190({}, k.coordinate()).value();
                const auto path = std::filesystem::path(argv[1]) /
                                  world::sector_bank_path(where, "Hawai");
                if (!std::filesystem::is_regular_file(path))
                    continue;
                const auto archive = assets::BankArchive::read_file(path);
                if (!archive)
                    throw std::runtime_error(archive.error().detail);
                const auto& bank = *archive;
                const auto parsed = assets::TerrainHeightmap::parse(
                    member(bank, where.name + ".3DD"),
                    member(bank, where.name + ".3DG"));
                if (!parsed)
                    throw std::runtime_error(
                        parsed.error().detail + " at " +
                        std::to_string(parsed.error().offset));
                const auto& tile = *parsed;
                auto joined = seams.joined(k, tile);
                world::TerrainField field;
                if (!world::grid_aligned(tile.instance_transform()) ||
                    where.origin()[0] != k.x() || where.origin()[2] != k.z() ||
                    tile.samples_x() != 257 || tile.samples_z() != 257 ||
                    tile.spacing() != 3 ||
                    !field.add_grid(where.origin(), tile.spacing(), 257, 257,
                                    joined, 1))
                    throw std::runtime_error("Unsupported grid");
                for (int z = 0; z <= 256; ++z)
                    for (int x = 0; x <= 256;
                         x += (z == 0 || z == 256) ? 1 : 256) {
                        const int px = int(k.x()) + 3 * x,
                                  pz = int(k.z()) + 3 * z;
                        const auto point = field.sample(px, pz).value();
                        const auto [it, first] =
                            edges.try_emplace(Edge{px, pz}, point.height);
                        if (!first) {
                            ++comparisons;
                            const float delta =
                                std::abs(point.height - it->second);
                            if (delta > worst)
                                std::printf(
                                    "new maximum %d %d heights %.4f %.4f\n", px,
                                    pz, point.height, it->second);
                            if (delta > 0.001f &&
                                std::max(point.height, it->second) > 0)
                                ++dry;
                            if (delta > 0.5f &&
                                std::max(point.height, it->second) > 0)
                                ++large;
                            worst = std::max(worst, delta);
                            if (delta > .001f)
                                ++misaligned;
                        }
                    }
                ++banks;
            } catch (const std::exception& e) {
                ++errors;
                std::fprintf(stderr, "%d,%d: %s\n", row, col, e.what());
            }
        }
    std::printf("banks=%u errors=%u shared_samples=%u gaps_over_mm=%u "
                "max_height_delta_m=%.7f\n",
                banks, errors, comparisons, misaligned, worst);
    std::printf("above_zero_mm=%u above_zero_half_m=%u\n", dry, large);
    return errors || misaligned || !banks || !comparisons ? 1 : 0;
}
