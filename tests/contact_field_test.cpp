#include "tdur/assets/bank_archive.hpp"
#include "tdur/assets/scene_3dd.hpp"
#include "tdur/world/contact_field.hpp"
#include <cmath>
#include <cstring>
#include <iostream>

using namespace tdur;
using S = assets::StaticShape;
int main(int argc, char** argv) {
    int failures = 0;
    auto check = [&](bool ok, const char* what) {
        if (!ok) {
            std::cerr << what << '\n';
            ++failures;
        }
    };
    world::ContactField field;
    assets::Placement frame;
    frame.origin = {100, 0, 200};
    field.add({S::Kind::triangle, {0, 1, 0}, {0, 1, 5}, {5, 2, 0}}, frame,
              world::Source::road);
    field.add({S::Kind::triangle, {0, 6, 0}, {0, 6, 5}, {5, 6, 0}}, frame,
              world::Source::road);
    std::optional<physics::GroundContact> top;
    field.surface(101, 201, 2, top);
    check(top && std::abs(top->height - 1.2) < 1e-5 && top->normal[0] < 0,
          "low ramp under deck");
    field.surface(101, 201, 7, top);
    check(top && top->height == 6, "upper deck");
    top.reset();
    field.surface(104, 204, 7, top);
    check(!top, "outside triangle");
    field.add({S::Kind::box, {1, 0, 0}, {0, 2, 0}, {0, 0, 1}}, frame,
              world::Source::instance);
    world::Hit hit;
    field.contact({{101.25, 1, 200}, 0.5}, hit);
    check(hit.source == world::Source::instance && hit.impact.normal[0] == 1 &&
              hit.impact.depth == 0.25,
          "building");
    hit = {};
    field.contact({{101.45, 1, 201.45}, 0.5}, hit);
    check(!hit.impact.depth, "outside rounded corner");
    check(world::ContactField::against(
              {{0, 0, 0}, 0.6},
              {S::Kind::capsule, {0, -1, 0}, {0, 1, 0}, {}, {}, 0.2f})
                  .depth > 0.79,
          "inside pole");
    check(world::ContactField::against(
              {{1, 1, 0.2}, 0.5},
              {S::Kind::triangle, {0, 0, 0}, {4, 0, 0}, {0, 4, 0}})
                  .depth > 0.29,
          "vertical face");
    std::vector<std::byte> bytes(528);
    auto put = [&](size_t o, uint32_t v) {
        std::memcpy(bytes.data() + o, &v, 4);
    };
    put(0, 0x60000);
    put(8, 528);
    put(28, 448);
    put(32, 1);
    std::memcpy(bytes.data() + 12, ".PMIMOBA", 8);
    std::memcpy(bytes.data() + 464, "MOB.", 4);
    put(472, 64);
    put(488, 1);
    put(496, 8192);
    put(500, 0x40002000);
    put(504, 0x40004000);
    auto placements = assets::read_pmi(bytes);
    check(placements && placements->size() == 1 &&
              placements->front().frame.origin == assets::Point3{},
          "PMI origin");
    put(488, 65537);
    check(!assets::read_pmi(bytes), "missing extended record");
    check(!assets::read_sector_spots(bytes), "wrong SPT type");
    check(!assets::read_fixed_shapes(bytes), "wrong pack");
    bytes.assign(272, std::byte{});
    std::memcpy(bytes.data(), ".SPT", 4);
    put(4, 1);
    std::memcpy(bytes.data() + 16, "SPTA", 4);
    put(20, 256);
    std::memcpy(bytes.data() + 32, "12345678EPH_L1A", 15);
    put(144, 0x40000000);
    put(164, 0x40000000);
    put(184, 0x40000000);
    auto spots = assets::read_sector_spots(bytes);
    check(spots && spots->size() == 1 && spots->front().bank == "EPH_L1A" &&
              spots->front().frame.x[0] == 1,
          "spot uses bank field, removes volume scale");
    std::memcpy(bytes.data() + 40, "../", 3);
    check(assets::read_sector_spots(bytes).value().empty(), "reject spot path");
    // A single rigid body referring to a fixed motion and a box.
    constexpr size_t base = 64, data = base + 384;
    bytes.assign(data + 400, std::byte{});
    put(0, 0x10202);
    put(24, 784);
    put(base, 0x57e0e057);
    put(base + 4, 0x10c0c010);
    put(base + 12, 2);
    put(base + 16, 0x01000104);
    put(base + 20, 5);
    std::memcpy(bytes.data() + base + 64, "__classnames__", 14);
    put(base + 84, 304);
    put(base + 88, 80);
    std::memcpy(bytes.data() + base + 208, "__data__", 8);
    put(base + 228, 384);
    put(base + 232, 304);
    put(base + 236, 312);
    put(base + 240, 348);
    put(base + 248, 396);
    size_t cursor = 0;
    const auto tag = [&](size_t entry, uint32_t offset, const char* text) {
        const auto n = std::strlen(text) + 1;
        std::memcpy(bytes.data() + base + 304 + cursor, text, n);
        put(data + 348 + 12 * entry, offset);
        put(data + 356 + 12 * entry, uint32_t(cursor));
        cursor += n;
    };
    tag(0, 0, "hkPhysicsSystem");
    tag(1, 48, "hkRigidBody");
    tag(2, 144, "hkFixedRigidMotion");
    tag(3, 240, "hkBoxShape");
    put(data + 12, 1);
    put(data + 304, 8);
    put(data + 308, 32);
    auto link = [&](size_t off, uint32_t key, uint32_t value) {
        put(data + off, key);
        put(data + off + 4, 3);
        put(data + off + 8, value);
    };
    link(312, 32, 48);
    link(324, 68, 240);
    link(336, 128, 144);
    for (auto at : {160, 180, 200, 256, 260, 264})
        put(data + at, 0x3f800000);
    auto shape = assets::read_fixed_shapes(bytes);
    check(shape && shape->shapes.size() == 1 &&
              shape->shapes[0].kind == S::Kind::box &&
              shape->shapes[0].c[2] == 1,
          "fixed box through three links");
    put(data + 260, 0x7fc00000);
    check(!assets::read_fixed_shapes(bytes), "nonfinite extent rejected");
    put(data + 260, 0x3f800000);
    put(data + 308, 0xfffe);
    check(!assets::read_fixed_shapes(bytes), "absent link rejected");
    put(data + 308, 32);
    put(base + 236, 404);
    check(!assets::read_fixed_shapes(bytes), "overlapping sections rejected");
    game::CameraPose behind{};
    behind.eye = {104, 1.8, 200};
    auto shorter = world::clear_camera({97, 0, 200}, behind, field);
    check(shorter.eye[0] > 98 && shorter.eye[0] < 98.76 &&
              shorter.target[0] < 97,
          "wall along boom with clear endpoints");
    behind.eye = {104, 1.8, 212};
    check(world::clear_camera({97, 0, 212}, behind, field).eye == behind.eye,
          "clear chase unchanged");
    assets::StaticPack lib;
    lib.library[{}] = {
        {S::Kind::box, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {64, 3, -45}},
        {S::Kind::capsule, {64, 1, -45}, {64, 4, -45}, {}, {}, 0.25f}};
    lib.localize({}, {64, 1, -45});
    const auto& group = lib.library.at({});
    check(group[0].centre == assets::Point3{0, 2, 0} && group[0].a[0] == 1 &&
              group[1].a == assets::Point3{} && group[1].b[1] == 3 &&
              group[1].radius == 0.25f,
          "library relative to INS, preserve basis");
    if (argc == 2) {
        auto bank = assets::BankArchive::read_file(argv[1]);
        if (!bank)
            return 2;
        for (size_t i = 0; i < bank->entries().size(); ++i) {
            auto& name = bank->entries()[i].name;
            auto member = bank->stored_bytes(i);
            if (!member)
                continue;
            if (name.ends_with(".shk") || name == "Library.dhk") {
                auto pk =
                    assets::read_fixed_shapes(*member, name == "Library.dhk");
                if (!pk) {
                    std::cerr << name << ' ' << pk.error() << '\n';
                    ++failures;
                    continue;
                }
                std::cout << name << " shapes=" << pk->shapes.size()
                          << " keys=" << pk->library.size()
                          << " other=" << pk->unsupported << '\n';
            }
            if (name.ends_with(".3dd") || name.ends_with(".3DD")) {
                auto scene = assets::Scene3DD::parse(*member);
                std::cout << name << " instances="
                          << (scene ? scene->nodes().size() : 0) << " "
                          << (scene ? "" : scene.error().detail) << '\n';
            }
            if (name.ends_with(".pmi")) {
                auto list = assets::read_pmi(*member);
                if (!list) {
                    std::cerr << name << ' ' << list.error() << '\n';
                    ++failures;
                    continue;
                }
                std::cout << name << " instances=" << list->size() << '\n';
            }
        }
    }
    return failures ? 1 : 0;
}
