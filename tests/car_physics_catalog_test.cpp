// Catalog of the cars' physical data on synthetic tables, texts,
// banks-free curve decoding and a synthetic executable window: selection by
// file name and ID_Car, refused rows, the sixteen-byte window reader.
#include "fixtures/car_physics_fixture.hpp"
#include "tdur/game/car_physics_catalog.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace tdur;
namespace fx = tdur::fixtures;
namespace fs = std::filesystem;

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

assets::DatabaseTable table_of(const std::string& text) {
    const auto bytes = fx::car_bytes(text);
    auto table = assets::DatabaseTable::parse_plaintext(bytes);
    if (!table)
        throw std::runtime_error("fixture refused: " + table.error().detail);
    return std::move(*table);
}

assets::DatabaseStrings strings_of(const std::string& text) {
    const auto bytes = fx::car_bytes(text);
    auto strings = assets::DatabaseStrings::parse(bytes);
    if (!strings)
        throw std::runtime_error("texts refused");
    return std::move(*strings);
}

game::CarPhysicsCatalog catalog_of() {
    const auto cars = table_of(fx::car_table({
        {},
        {{"REF", "900002"}, {"Car_File_Name", "7002"}, {"ID_Car", "502"}},
        {{"REF", "900003"},
         {"Car_File_Name", "7002"},
         {"ID_Car", "503"},
         {"Camera", "-1"},
         {"Default_Rims", "910009"}},
        {{"REF", "900004"}, {"Car_File_Name", "7004"}, {"Width", "x"}},
        {{"REF", "900005"}, {"Car_File_Name", "7999"}, {"ID_Car", "505"}},
    }));
    const auto rims =
        table_of(fx::rims_table({{"910001", {245, 40, 19, 275, 35, 19}}}));
    const auto texts = strings_of("// cars\r\n{Synth_A} 7001\r\n"
                                  "{Synth_B} 7002\r\n{Synth_D} 7004\r\n");
    auto catalog = game::CarPhysicsCatalog::from_tables(cars, rims, texts,
                                                        fx::SyntheticKey);
    if (!catalog)
        throw std::runtime_error(catalog.error());
    return std::move(*catalog);
}

void selection() {
    const auto catalog = catalog_of();
    check(catalog.entries().size() == 4 && catalog.refused_rows() == 1,
          "a malformed row is counted, the others kept");
    const auto a = catalog.find("synth_a", std::nullopt);
    check(a && (*a)->row == 0 && (*a)->file_name == "Synth_A" &&
              (*a)->chassis.car_id == 501 && (*a)->drivetrain.weight_kg == 1250,
          "unique name found, case ignored");
    check(a && (*a)->camera == 901u,
          "camera from named column, distinct from car id");
    check(a && (*a)->rims && (*a)->rims->front.largeur == 245 &&
              (*a)->rims->rear.hauteur == 35,
          "Default_Rims joined to TDU_Rims");
    const auto ambiguous = catalog.find("Synth_B", std::nullopt);
    check(!ambiguous && ambiguous.error().find("502 503") != std::string::npos,
          "a name on two rows asks for an ID_Car");
    const auto by_id = catalog.find("Synth_B", 503);
    check(by_id && (*by_id)->row == 2 && !(*by_id)->rims,
          "ID_Car selects the row; an absent rims REF leaves no rims");
    check(by_id && !(*by_id)->camera,
          "negative camera does not fall back to car id");
    check(!catalog.find("Synth_B", 999), "an ID_Car of another name refused");
    check(!catalog.find("Synth_D", std::nullopt), "the refused row is absent");
    check(catalog.named("Synth_B").size() == 2 && catalog.named("").empty(),
          "named rows");
    const auto unresolved = std::ranges::count_if(
        catalog.entries(), [](const auto& e) { return e.file_name.empty(); });
    check(unresolved == 1, "a token without text keeps an empty name");
    const auto rims =
        table_of(fx::rims_table({{"910001", {245, 40, 19, 275, 35, 19}}}));
    const auto texts = strings_of("{x} 1\n");
    check(!game::CarPhysicsCatalog::from_tables(rims, rims, texts),
          "a rims table as the cars refused");
}

void key_window() {
    const fs::path file =
        fs::temp_directory_path() / "tdur_car_physics_key_window.bin";
    {
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        for (int i = 0; i < 64; ++i)
            out.put(static_cast<char>(i));
    }
    const auto key = game::read_key_window(file, 64, 16);
    check(key && (*key)[0] == 0x13121110u && (*key)[3] == 0x1f1e1d1cu,
          "sixteen little-endian bytes at the offset");
    check(!game::read_key_window(file, 65, 16), "another size refused");
    check(!game::read_key_window(file, 64, 49),
          "a window past the end refused");
    check(!game::read_key_window(file / "absent", 64, 0),
          "an absent file refused");
    check(!game::read_database_asset_key_window_b99f38(file),
          "a 64-byte file is not the audited executable");
    std::error_code ignored;
    fs::remove(file, ignored);
}

void curve_through_catalog() {
    const auto cars = table_of(fx::car_table({{}}));
    const auto rims = table_of(fx::rims_table({}));
    const auto texts = strings_of("{Synth_A} 7001\n");
    const auto without =
        game::CarPhysicsCatalog::from_tables(cars, rims, texts);
    check(without && without->entries().size() == 1 &&
              !without->entries()[0].rims,
          "catalog without rims rows");
    const auto stored = fx::encode_resource(
        fx::curve_plaintext(fx::synthetic_curve(), 20), fx::SyntheticKey);
    auto bank = assets::BankArchive::parse(fx::bank_of(
        {{"Synth_A", ".3dd", fx::Bytes(32)}, {"Synth_A", ".btrq", stored}}));
    check(bank.has_value(), "synthetic vehicle bank parsed");
    if (!bank || !without)
        return;
    check(!without->torque_curve(*bank, "Synth_A"), "no constant, no curve");
    const auto keyed = game::CarPhysicsCatalog::from_tables(cars, rims, texts,
                                                            fx::SyntheticKey);
    check(keyed.has_value(), "catalog with the synthetic constant");
    if (!keyed)
        return;
    const auto curve = keyed->torque_curve(*bank, "synth_a");
    check(curve && curve->points.size() == 7 &&
              curve->points[3].torque_nm == 300.0f &&
              curve->trailing_bytes == 20,
          "the bank's .btrq decoded, member name case ignored");
    check(!keyed->torque_curve(*bank, "Synth_B"), "absent member refused");
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 2) {
            const std::filesystem::path root(argv[1]);
            auto db = game::CarPhysicsCatalog::load(
                root / "TestDriveUnlimited.exe", root / "Euro/Bnk");
            if (!db)
                return 2;
            size_t assigned = 0, distinct = 0;
            for (auto& row : db->entries()) {
                if (!row.camera)
                    continue;
                assigned++;
                distinct += *row.camera != row.chassis.car_id;
                if (*row.camera == 118 || *row.camera == 266 ||
                    row.file_name == "TT_Cpe_QS")
                    std::cout << row.file_name << " " << row.chassis.car_id
                              << " camera " << *row.camera << "\n";
            }
            std::cout << assigned << " assigned, " << distinct
                      << " different from ID_Car\n";
            const auto tt = db->find("TT_Cpe_QS", 236);
            return tt && (*tt)->camera == 236u ? 0 : 3;
        }
        selection();
        key_window();
        curve_through_catalog();
    } catch (const std::exception& error) {
        std::cerr << "FAIL exception " << error.what() << '\n';
        ++failures;
    }
    std::cout << checks - failures << '/' << checks << " checks passed\n";
    return failures == 0 ? 0 : 1;
}
