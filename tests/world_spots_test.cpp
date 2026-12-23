#include "fixtures/scene_mesh_fixture.hpp"
#include "tdur/assets/bank_archive.hpp"
#include "tdur/assets/world_spots.hpp"

#include <cmath>
#include <filesystem>
#include <iostream>
#include <limits>

using namespace tdur::assets;
using namespace tdur::fixtures;

namespace {
unsigned checks = 0;
unsigned failures = 0;
void check(bool value, const char* description) {
    ++checks;
    if (!value) {
        ++failures;
        std::cerr << "FAIL " << description << '\n';
    }
}

// Synthetic spot table written for the test: three 64-byte records, the
// second with four non-text bytes before its name, as observed on PC.
Data spots() {
    Data data(16 + 16 + 3 * 64);
    scene_text(data, 0, ".SPT");
    scene_word(data, 4, 1);
    scene_word(data, 8, 7);
    scene_text(data, 16, "SPTA");
    scene_word(data, 20, 16 + 3 * 64);
    scene_text(data, 32, "RACE01");
    scene_number(data, 48, 100.0f);
    scene_number(data, 52, 2.5f);
    scene_number(data, 56, -300.0f);
    data[60] = std::byte{0x07};
    data[32 + 64] = std::byte{0x7d};
    data[33 + 64] = std::byte{0x88};
    data[34 + 64] = std::byte{0x78};
    data[35 + 64] = std::byte{0x90};
    scene_text(data, 36 + 64, "L1A_EPH_L1A");
    scene_number(data, 48 + 64, 50000.0f);
    scene_number(data, 52 + 64, 46.5f);
    scene_number(data, 56 + 64, 50400.0f);
    scene_text(data, 32 + 128, "X_EPH_L1A_TAIL");
    return data;
}
} // namespace

int main(int argc, char** argv) {
    const auto bytes = spots();
    const auto table = WorldSpots::parse(bytes);
    check(bool(table), "synthetic spot table parses");
    if (table) {
        check(table->spots().size() == 3 && table->header_word() == 7,
              "record count and header word");
        const auto& first = table->spots()[0];
        check(first.label() == "RACE01" && first.source_offset == 32,
              "plain label and record offset");
        check(first.position == std::array<float, 3>{100.0f, 2.5f, -300.0f},
              "position X, Y, Z is read as stored");
        check(first.opaque_tail[0] == std::byte{0x07},
              "record tail is kept raw");
        const auto& house = table->spots()[1];
        check(house.label().size() == 15 &&
                  house.label_ends_with("L1A_EPH_L1A") &&
                  house.name_bytes[0] == std::byte{0x7d},
              "four leading bytes stay part of the raw label");
        const auto found = table->find_suffix("EPH_L1A");
        check(found.size() == 1 && found[0] == 1,
              "suffix search keeps source order and exact endings");
    }
    auto cut = bytes;
    cut.resize(bytes.size() - 4);
    check(!WorldSpots::parse(cut), "truncated table is refused");
    auto version = bytes;
    scene_word(version, 4, 2);
    check(!WorldSpots::parse(version) &&
              WorldSpots::parse(version).error().code ==
                  WorldSpotsErrorCode::unsupported_version,
          "unknown version is refused");
    auto partial = bytes;
    scene_word(partial, 20, 16 + 2 * 64 + 8);
    check(!WorldSpots::parse(partial), "partial record table is refused");
    auto nan = bytes;
    scene_number(nan, 52, std::numeric_limits<float>::infinity());
    check(!WorldSpots::parse(nan) &&
              WorldSpots::parse(nan).error().code ==
                  WorldSpotsErrorCode::non_finite_position,
          "non-finite position is refused");
    WorldSpotsLimits limits;
    limits.max_spots = 2;
    check(!WorldSpots::parse(bytes, limits), "spot budget is enforced");
    bool truncation = true;
    for (std::size_t size = 0; size < bytes.size(); ++size)
        truncation =
            truncation && !WorldSpots::parse(std::span(bytes).first(size));
    check(truncation, "every truncation is refused");

    // Optional manual pass: HawaiSpt.bnk path, never run by CTest.
    for (int i = 1; i < argc; ++i) {
        const auto bank = BankArchive::read_file(argv[i]);
        check(bool(bank), "official spot bank opens");
        if (!bank)
            continue;
        for (std::size_t m = 0; m < bank->entries().size(); ++m) {
            if (bank->entries()[m].name != "Hawai.spt")
                continue;
            const auto table_bytes = bank->stored_bytes(m);
            const auto official = WorldSpots::parse(*table_bytes);
            check(bool(official), "official level spot table parses");
            if (official)
                std::cout << "official spots=" << official->spots().size()
                          << " eph_l1a="
                          << official->find_suffix("EPH_L1A").size()
                          << " eph_l1b="
                          << official->find_suffix("EPH_L1B").size() << '\n';
        }
    }
    std::cout << checks << " checks, " << failures << " failures\n";
    return failures ? 1 : 0;
}
