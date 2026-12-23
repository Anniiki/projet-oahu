// Traffic population data: AIConfig reader on a synthetic text
// written below (no game data), refusals, weighted picks and the bank
// stems of traffic vehicles from a synthetic car table and its texts.

#include "tdur/assets/traffic_config.hpp"

#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace tdur::assets;

int checks = 0;
int failures = 0;

#define CHECK(condition)                                                       \
    do {                                                                       \
        ++checks;                                                              \
        if (!(condition)) {                                                    \
            ++failures;                                                        \
            std::printf("FAIL line %d: %s\n", __LINE__, #condition);           \
        }                                                                      \
    } while (false)

std::vector<std::byte> bytes(std::string_view text) {
    std::vector<std::byte> out;
    for (const char c : text)
        out.push_back(std::byte(static_cast<unsigned char>(c)));
    return out;
}

constexpr std::string_view kConfig =
    "<?xml version=\"1.0\" encoding=\"ISO-8859-1\"?>\r\n"
    "<ROOTCHECK/>\r\n";

constexpr std::string_view kGood =
    "<?xml version=\"1.0\" encoding=\"ISO-8859-1\"?>\r\n"
    "<AICONFIG version=\"3\">\r\n"
    "<VEHICLE_REPARTITION nb_zones=\"2\">\r\n"
    "<ZONE nb_traffic_per_lane_kilometer=\"0.00\">\r\n"
    "<VEHICLE database_id=\"11\" frequency=\"0.000\"/>\r\n"
    "<VEHICLE database_id=\"12\" frequency=\"0.500\"/>\r\n"
    "</ZONE>\r\n"
    "<ZONE nb_traffic_per_lane_kilometer=\"2.50\">\r\n"
    "<VEHICLE database_id=\"11\" frequency=\"0.250\"/>\r\n"
    "<VEHICLE database_id=\"12\" frequency=\"0.750\"/>\r\n"
    "<VEHICLE database_id=\"13\" frequency=\"0.000\"/>\r\n"
    "</ZONE>\r\n"
    "</VEHICLE_REPARTITION>\r\n"
    "<VEHICLE_PHYSICS>\r\n"
    "<VEHICLE database_id=\"11\" braking=\"0.2\"/>\r\n"
    "</VEHICLE_PHYSICS>\r\n"
    "<SPEED_DISTRIB>\r\n"
    "<POINT val=\"0.90\" freq=\"0.40\"/>\r\n"
    "<POINT val=\"1.10\" freq=\"0.60\"/>\r\n"
    "</SPEED_DISTRIB>\r\n"
    "<SECDIST_DISTRIB>\r\n"
    "<POINT val=\"0.00\" freq=\"0.00\"/>\r\n"
    "</SECDIST_DISTRIB>\r\n"
    "<!-- comment -->\r\n"
    "<Other><Max>30</Max></Other>\r\n"
    "</AICONFIG>\r\n";

void test_parse() {
    auto data = bytes(kGood);
    data.push_back(std::byte(0));
    data.push_back(std::byte(0));
    const auto config = TrafficConfig::parse(data);
    CHECK(config.has_value());
    if (!config) {
        std::printf("refused: %s\n", config.error().detail.c_str());
        return;
    }
    CHECK(config->version() == 3);
    CHECK(config->zones().size() == 2);
    CHECK(config->zones()[0].traffic_per_lane_km == 0.0);
    CHECK(config->zones()[1].traffic_per_lane_km == 2.5);
    CHECK(config->zones()[1].vehicles.size() == 3);
    CHECK(config->zones()[1].vehicles[1].database_id == 12 &&
          config->zones()[1].vehicles[1].frequency == 0.75);
    CHECK(config->speed_distribution().size() == 2 &&
          config->speed_distribution()[1].value == 1.1);
    CHECK(config->safety_distance_distribution().size() == 1);
    // VEHICLE_PHYSICS, its VEHICLE, Other and Max.
    CHECK(config->other_elements() == 4);

    const auto& zone = config->zones()[1];
    CHECK(pick_weighted(std::span(zone.vehicles), 0.0) == 0u);
    CHECK(pick_weighted(std::span(zone.vehicles), 0.2499) == 0u);
    CHECK(pick_weighted(std::span(zone.vehicles), 0.25) == 1u);
    CHECK(pick_weighted(std::span(zone.vehicles), 0.999) == 1u);
    CHECK(!pick_weighted(std::span(zone.vehicles), 1.0));
    CHECK(pick_weighted(std::span(config->zones()[0].vehicles), 0.5) == 1u);
    const std::vector<TrafficVehicleSlot> none{{1, 0.0}, {2, 0.0}};
    CHECK(!pick_weighted(std::span(none), 0.5));
    CHECK(pick_weighted(config->speed_distribution(), 0.5) == 1u);
}

bool refused(std::string_view text, TrafficConfigErrorCode code) {
    const auto data = bytes(text);
    const auto result = TrafficConfig::parse(data);
    if (result)
        return false;
    if (result.error().code != code)
        std::printf("code %d: %s\n", int(result.error().code),
                    result.error().detail.c_str());
    return result.error().code == code;
}

void test_refusals() {
    CHECK(refused(kConfig, TrafficConfigErrorCode::missing_element));
    const std::string good(kGood);
    const auto replaced = [&](std::string_view from, std::string_view to) {
        auto copy = good;
        const auto at = copy.find(from);
        copy.replace(at, from.size(), to);
        return copy;
    };
    CHECK(refused(replaced("nb_zones=\"2\"", "nb_zones=\"3\""),
                  TrafficConfigErrorCode::count_mismatch));
    CHECK(refused(replaced("nb_zones=\"2\"", "zones=\"2\""),
                  TrafficConfigErrorCode::missing_element));
    CHECK(refused(replaced("frequency=\"0.500\"", "frequency=\"-0.5\""),
                  TrafficConfigErrorCode::invalid_value));
    CHECK(refused(replaced("frequency=\"0.500\"", "frequency=\"0,5\""),
                  TrafficConfigErrorCode::invalid_value));
    CHECK(refused(replaced("database_id=\"12\"", "database_id=\"x\""),
                  TrafficConfigErrorCode::invalid_value));
    CHECK(refused(replaced("</SPEED_DISTRIB>", "</SPEED>"),
                  TrafficConfigErrorCode::malformed));
    CHECK(refused(replaced("<Other>", "<Other a=\"1\" a=\"2\">"),
                  TrafficConfigErrorCode::malformed));
    CHECK(refused(replaced("<VEHICLE_PHYSICS>", "<VEHICLE_PHYSICS x=1>"),
                  TrafficConfigErrorCode::malformed));
    CHECK(refused(good + "<AICONFIG version=\"3\"/>",
                  TrafficConfigErrorCode::malformed));
    CHECK(refused(good.substr(0, good.size() / 2),
                  TrafficConfigErrorCode::malformed));
    CHECK(refused(replaced("<ZONE nb_traffic", "<AREA nb_traffic"),
                  TrafficConfigErrorCode::malformed));
    CHECK(refused(replaced("<!-- comment -->", "<!-- comment"),
                  TrafficConfigErrorCode::malformed));
    CHECK(refused(replaced("30", "3\x01"), TrafficConfigErrorCode::malformed));
    // Every truncation is refused.
    std::size_t refusals = 0;
    for (std::size_t n = 0; n < good.size(); ++n) {
        const auto data = bytes(std::string_view(good).substr(0, n));
        if (!TrafficConfig::parse(data))
            ++refusals;
    }
    // Cuts inside the final CR LF after the root still parse.
    CHECK(refusals + 2 == good.size());
    TrafficConfigLimits small;
    small.max_zones = 1;
    CHECK(!TrafficConfig::parse(bytes(kGood), small));
}

void test_model_names() {
    const auto table_bytes = bytes("{TDU_CarPhysicsData} 1\n"
                                   "{REF} x\n{Car_Model} u\n{Car_Version} u\n"
                                   "{ID_Car} i\n"
                                   "// items: 4\n"
                                   "1;9001;9101;11;\n"
                                   "2;9001;9102;12;\n"
                                   "3;9002;9101;13;\n"
                                   "4;9002;9101;13;\n");
    const auto table = DatabaseTable::parse_plaintext(table_bytes);
    const auto text_bytes = bytes("{Small} 9001\n{Van} 9002\n"
                                  "{1} 9101\n{2} 9102\n");
    const auto texts = DatabaseStrings::parse(text_bytes);
    CHECK(table && texts);
    if (!table || !texts)
        return;
    const std::vector<std::uint32_t> ids{12, 11};
    const auto names = traffic_model_names(*table, *texts, ids);
    CHECK(names && names->size() == 2);
    if (names) {
        CHECK((*names)[0].database_id == 12 &&
              (*names)[0].bank_stem == "Small2");
        CHECK((*names)[1].bank_stem == "Small1");
    }
    const std::vector<std::uint32_t> twice{13};
    CHECK(!traffic_model_names(*table, *texts, twice));
    const std::vector<std::uint32_t> absent{99};
    CHECK(!traffic_model_names(*table, *texts, absent));
    const auto slash = bytes("{Sm/all} 9001\n{1} 9101\n{2} 9102\n");
    const auto bad_texts = DatabaseStrings::parse(slash);
    CHECK(bad_texts.has_value());
    if (bad_texts)
        CHECK(!traffic_model_names(*table, *bad_texts, ids));
}

} // namespace

int main() {
    test_parse();
    test_refusals();
    test_model_names();
    std::printf("traffic_config: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
