#pragma once
#include "tdur/game/chase_camera.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <span>
#include <vector>

namespace tdur::game {

struct VehicleView {
    CameraPose local;
    double fov{};
    uint32_t set{};
    uint32_t type{};
};

// PC MC 1.66 A, 8E3550 and 8D2B60. Only the fixed 100013 version.
// The first descriptor borrows runtime cameras, not file records.
class VehicleViews {
    std::map<std::pair<uint32_t, uint32_t>, VehicleView> views_;

  public:
    static std::expected<VehicleViews, std::string>
    parse(std::span<const std::byte> bytes) {
        if (bytes.size() < 16 || bytes.size() > 8 * 1024 * 1024)
            return std::unexpected("camera file size");
        auto word = [&](size_t at) {
            uint32_t result = 0;
            for (unsigned i = 0; i < 4; i++)
                result |= std::to_integer<uint32_t>(bytes[at + i]) << (i * 8);
            return result;
        };
        auto real = [&](size_t at) {
            return double(std::bit_cast<float>(word(at)));
        };
        if (word(0) > 64 || word(4) != 8)
            return std::unexpected("camera header");
        const size_t table = 16 + 4 * word(0);
        if (table > bytes.size() || word(table - 4) != table)
            return std::unexpected("camera table");
        const size_t sets = word(table - 8);
        if (sets < 2 || sets > 4096 || sets > (bytes.size() - table) / 12)
            return std::unexpected("camera sets");
        const size_t slots = table + sets * 12;
        if (word(table) != 9997 || word(table + 4) != 12 || word(table + 8))
            return std::unexpected("runtime cameras");
        size_t count = 0;
        std::set<uint32_t> seen{9997};
        for (size_t i = 1; i < sets; ++i) {
            if (!seen.insert(word(table + 12 * i)).second)
                return std::unexpected("repeated camera group");
            const auto n = word(table + 12 * i + 4);
            if (n > 64 || word(table + 12 * i + 8))
                return std::unexpected("camera indices");
            count += n;
        }
        constexpr size_t stride = 632;
        if (!count || bytes.size() - slots != count * (stride + 4))
            return std::unexpected("camera record lengths");
        size_t offset = slots + count * 4;
        for (size_t k = slots; k < offset; k += 4)
            if (word(k))
                return std::unexpected("nonzero camera pointer");
        VehicleViews result;
        for (size_t i = 1; i < sets; ++i) {
            const auto set = word(table + 12 * i);
            for (size_t j = 0; j < word(table + 12 * i + 4);
                 ++j, offset += stride) {
                const auto type = word(offset + 192);
                if (word(offset + 184) != 100013 || word(offset + 188) != set)
                    return std::unexpected("camera identity");
                if (type != 23 && type != 24 && type != 43 && type != 44)
                    continue;
                VehicleView view{{}, real(offset + 4), set, type};
                double distance = 0;
                for (size_t axis = 0; axis < 3; ++axis) {
                    const double a = real(offset + 404 + axis * 4),
                                 b = real(offset + 420 + axis * 4);
                    if (!(std::abs(a) < 20 && std::abs(b) < 50))
                        return std::unexpected("camera vector");
                    view.local.eye[axis] = a;
                    view.local.target[axis] = b;
                    if (axis != 1)
                        distance += (b - a) * (b - a);
                }
                if (!(view.fov > .1 && view.fov < 3 && distance > .0001))
                    return std::unexpected("camera direction or angle");
                if (!result.views_.emplace(std::pair{set, type}, view).second)
                    return std::unexpected("duplicate camera");
            }
        }
        return result;
    }
    static std::expected<VehicleViews, std::string>
    load(const std::filesystem::path& path) {
        std::ifstream input(path, std::ios::binary | std::ios::ate);
        const auto size = input.tellg();
        if (size <= 0 || size > 8 * 1024 * 1024)
            return std::unexpected("cameras unavailable");
        std::vector<std::byte> file(static_cast<size_t>(size));
        if (!input.seekg(0).read(reinterpret_cast<char*>(file.data()),
                                 std::streamsize(file.size())))
            return std::unexpected("camera short read");
        return parse(file);
    }
    std::optional<VehicleView> find(uint32_t set, uint32_t type) const {
        auto it = views_.find({set, type});
        if (it == views_.end())
            return {};
        return it->second;
    }
    size_t size() const { return views_.size(); }
};

// Keep the two exterior rigs and bumper. Insert only available local
// views between bumper and the first chase view.
struct MountedViews {
    std::array<std::optional<VehicleView>, 4> slots{};
    int active = -1;
    double sign = 1;
    CameraInput input;
    void select(const VehicleViews& views, uint32_t set, double model_sign) {
        slots = {views.find(set, 23), views.find(set, 24), views.find(set, 43),
                 views.find(set, 44)};
        sign = model_sign;
        active = -1;
        input = {};
    }
    bool cycle(ChaseView current) {
        if (current != ChaseView::bumper)
            return false;
        for (int i = active + 1; i < 2; ++i)
            if (slots[i]) {
                active = i;
                return true;
            }
        active = -1;
        return false;
    }
    const VehicleView* selected() const {
        if (active < 0 || active > 1 || !slots[active])
            return nullptr;
        return &*slots[active + (input.rear_view && slots[active + 2] ? 2 : 0)];
    }
    CameraPose transform(const std::array<float, 16>& m) const {
        const auto* current = selected();
        if (!current)
            return {};
        const auto& view = *current;
        auto local = view.local;
        const double turn = std::clamp(input.look_horizontal, -1., 1.) * 1.4;
        const auto x = local.target[0] - local.eye[0],
                   z = local.target[2] - local.eye[2];
        local.target[0] =
            local.eye[0] + x * std::cos(turn) + z * std::sin(turn);
        local.target[2] =
            local.eye[2] + z * std::cos(turn) - x * std::sin(turn);
        if (input.rear_view && view.type < 40) {
            local.target[0] = 2 * local.eye[0] - local.target[0];
            local.target[2] = 2 * local.eye[2] - local.target[2];
        }
        const auto apply = [&](CameraVector p) {
            CameraVector world{};
            for (int i = 0; i < 3; i++)
                world[i] = m[12 + i] + sign * p[0] * m[i] + p[1] * m[4 + i] +
                           sign * p[2] * m[8 + i];
            return world;
        };
        return {apply(local.eye), apply(local.target)};
    }
};
} // namespace tdur::game
