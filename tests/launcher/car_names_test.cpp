// The commercial names of the cars for the Discord status:
// synthetic tables and texts only, no name of the game. With --game <folder>
// (never in CTest), the names read from a local copy of the game, for a check
// by hand: how many, and those of the ID_Car given with --id.

#include "tdur/launcher/car_names.hpp"
#include "tdur/launcher/presence_session.hpp"

#include <cstddef>
#include <cstdio>
#include <cwchar>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace tdur::launcher;
using tdur::assets::DatabaseStrings;
using tdur::assets::DatabaseTable;

int checks = 0;
int failures = 0;

void expect(bool ok, const char* label) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL: %s\n", label);
    }
}

std::vector<std::byte> bytes(std::string_view text) {
    std::vector<std::byte> out;
    for (const char c : text)
        out.push_back(static_cast<std::byte>(c));
    return out;
}

DatabaseTable table(std::string_view text) {
    const auto data = bytes(text);
    auto parsed = DatabaseTable::parse_plaintext(data);
    if (!parsed)
        std::printf("fixture refused: %s\n", parsed.error().detail.c_str());
    return parsed ? std::move(*parsed) : DatabaseTable{};
}

DatabaseStrings texts(std::string_view text) {
    const auto data = bytes(text);
    auto parsed = DatabaseStrings::parse(data);
    if (!parsed)
        std::printf("texts refused: %s\n", parsed.error().detail.c_str());
    return parsed ? std::move(*parsed) : DatabaseStrings{};
}

// The cars: REF, Car_Brand, Model_Name, Version_Name, ID_Car.
constexpr std::string_view kCars = "{TDU_CarPhysicsData} 1\n"
                                   "{REF} x\n{Car_Brand} r 2\n"
                                   "{Model_Name} u\n{Version_Name} u\n"
                                   "{ID_Car} i\n"
                                   "// items: 8\n"
                                   "1001;501;9001;9002;10;\n"
                                   "1002;501;9003;9099;11;\n"
                                   "1003;502;9004;9002;12;\n"
                                   "1004;502;9004;9002;12;\n"
                                   "1005;501;9404;9002;13;\n"
                                   "1006;599;9005;9002;14;\n"
                                   "1007;501;9006;9555;15;\n"
                                   "1008;501;9001;9002;0;\n";
constexpr std::string_view kBrands = "{TDU_Brands} 2\n"
                                     "{REF} x\n{Manufacturer_Name} u\n"
                                     "// items: 2\n"
                                     "501;8001;\n"
                                     "502;8002;\n";
constexpr std::string_view kCarTexts = "// Cars\n"
                                       "{Model One} 9001\n"
                                       "{sport edition} 9002\n"
                                       "{Model Two} 9003\n"
                                       "{Model Three} 9004\n"
                                       "{Model Four} 9005\n"
                                       "{Model Five} 9006\n"
                                       "{??} 9099\n"
                                       "{one} 9555\n"
                                       "{two} 9555\n";
constexpr std::string_view kBrandTexts = "{Brand A} 8001\n{Brand B} 8002\n";

void test_names() {
    const auto names = CarNames::from_tables(
        table(kCars), table(kBrands), texts(kCarTexts), texts(kBrandTexts));
    expect(names.name_of(10) == "Brand A Model One sport edition",
           "names: brand, model and version");
    expect(names.name_of(11) == "Brand A Model Two",
           "names: the placeholder version left out");
    expect(!names.name_of(12), "names: an ID_Car on two rows names no car");
    expect(!names.name_of(13), "names: a model without text names no car");
    expect(names.name_of(14) == "Model Four sport edition",
           "names: an unknown brand left out");
    expect(names.name_of(15) == "Brand A Model Five",
           "names: an ambiguous version left out");
    expect(!names.name_of(0) && names.size() == 4,
           "names: ID_Car zero never named");
    // Tables without the columns: no name at all.
    const auto empty = CarNames::from_tables(
        table("{TDU_CarPhysicsData} 1\n{REF} x\n// items: 0\n"), table(kBrands),
        texts(kCarTexts), texts(kBrandTexts));
    expect(empty.size() == 0, "names: none without the columns");
    // A long name, cut on a character boundary.
    const std::string long_model(120, 'x');
    const auto long_names = CarNames::from_tables(
        table(kCars), table(kBrands),
        texts("{" + long_model + "} 9001\n{e} 9002\n"), texts(kBrandTexts));
    expect(long_names.name_of(10) && long_names.name_of(10)->size() == 96,
           "names: at most 96 bytes");
}

void test_presence_state() {
    const auto names = CarNames::from_tables(
        table(kCars), table(kBrands), texts(kCarTexts), texts(kBrandTexts));
    PublishedState state;
    state.pid = 42;
    state.mode = 1;
    state.car_id = 10;
    state.car_file = "Model_One";
    expect(presence_state(state, 42, &names).car_name ==
               "Brand A Model One sport edition",
           "presence: the commercial name");
    expect(presence_state(state, 42).car_name == "Model One",
           "presence: the file name without names");
    state.car_id = 99;
    expect(presence_state(state, 42, &names).car_name == "Model One",
           "presence: the file name for a car without a name");
    // A copy that is not a game: no names, with the reason.
    std::string error;
    const std::string_view codes[] = {"fr", "us"};
    expect(
        !CarNames::load(std::filesystem::temp_directory_path(), codes, error) &&
            !error.empty(),
        "names: none from a folder without the game");
    const std::string_view wrong[] = {"FR"};
    expect(
        !CarNames::load(std::filesystem::temp_directory_path(), wrong, error) &&
            error == "invalid language code",
        "names: a language code of lowercase letters only");
}

// --game <folder> [--id N]...: the names of a local copy, never in CTest.
int official(const std::filesystem::path& game,
             std::span<const std::uint32_t> ids) {
    for (const std::string_view code : {"fr", "us"}) {
        std::string error;
        const std::string_view codes[] = {code};
        const auto names = CarNames::load(game, codes, error);
        if (!names) {
            std::printf("%.*s: none (%s)\n", static_cast<int>(code.size()),
                        code.data(), error.c_str());
            continue;
        }
        std::printf("%.*s: %zu names\n", static_cast<int>(code.size()),
                    code.data(), names->size());
        for (const auto id : ids) {
            const auto name = names->name_of(id);
            std::printf("  ID_Car %u: %s\n", id,
                        name ? std::string(*name).c_str() : "(none)");
        }
    }
    return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc >= 3 && std::wstring_view(argv[1]) == L"--game") {
        std::vector<std::uint32_t> ids;
        for (int i = 3; i + 1 < argc; i += 2) {
            if (std::wstring_view(argv[i]) == L"--id")
                ids.push_back(static_cast<std::uint32_t>(
                    std::wcstoul(argv[i + 1], nullptr, 10)));
        }
        return official(argv[2], ids);
    }
    test_names();
    test_presence_state();
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
