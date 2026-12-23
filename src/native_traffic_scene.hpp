// Traffic of the native driving client: the level road graph
// (RI15/DI15 members of the level bank), the population data of
// DataBase/AIConfig.xml, the traffic banks named by TDU_CarPhysicsData,
// the lane graph and the cars (new policy, tdur/game/traffic_flow.hpp).
// Everything is read from the player's copy, opened read-only. Choices of
// this client, declared in docs/evidence/native_traffic.md: the zone of
// the vehicle mix and density is a parameter (the link of a road to a
// zone is not established), the cars are drawn with their lowest vertex on
// the lane height, the models are assumed to face +Z like the TT.
#pragma once

#include "native_zone_scene.hpp"
#include "tdur/assets/database.hpp"
#include "tdur/assets/road_network_ia.hpp"
#include "tdur/assets/traffic_config.hpp"
#include "tdur/game/car_physics_catalog.hpp"
#include "tdur/game/traffic_flow.hpp"
#include "tdur/world/traffic_lanes.hpp"

#include <chrono>
#include <fstream>
#include <limits>

namespace tdur::client {

struct TrafficModel {
    std::uint32_t database_id{};
    std::string stem;
    double frequency{};
    DrawRange draws;
    std::array<float, 3> low{}, high{}; // model-frame bounds
};

struct TrafficSetup {
    std::filesystem::path game_dir;
    std::string level;
    std::array<float, 3> focus{};
    float radius{};
    std::size_t zone{1};
    std::size_t cap{};
    double base_speed{50.0 / 3.6};
    std::uint64_t seed{0x4e34};
};

struct TrafficScene {
    std::optional<assets::RoadMapIA> map;
    std::optional<assets::RoadDetailIA> detail;
    assets::RoadNetworkCheck check;
    std::optional<world::TrafficLanes> lanes;
    std::optional<assets::TrafficConfig> config;
    std::vector<TrafficModel> models;
    std::vector<std::string> missing_banks;
    Refusals refusals; // refusals added while the models were loaded
    std::string text_bank;
    double density{};
    std::size_t wanted{};
    std::size_t count{};
    double load_ms{};
    std::optional<game::TrafficFlow> flow;
};

inline std::vector<std::byte> ReadPlainFile(const std::filesystem::path& p) {
    std::ifstream stream(p, std::ios::binary | std::ios::ate);
    if (!stream)
        throw std::runtime_error("Cannot open " + p.string());
    const auto size = stream.tellg();
    if (size < 0 || size > 16 * 1024 * 1024)
        throw std::runtime_error("Unexpected size of " + p.string());
    std::vector<std::byte> bytes(static_cast<std::size_t>(size));
    stream.seekg(0);
    if (!bytes.empty() &&
        !stream.read(reinterpret_cast<char*>(bytes.data()),
                     static_cast<std::streamsize>(bytes.size())))
        throw std::runtime_error("Incomplete read of " + p.string());
    return bytes;
}

// Bounds of a draw range in the model frame (vertex times draw matrix).
inline void ModelBounds(const world::ZoneAssembly& zone, DrawRange range,
                        std::array<float, 3>& low, std::array<float, 3>& high) {
    low = {std::numeric_limits<float>::max(), std::numeric_limits<float>::max(),
           std::numeric_limits<float>::max()};
    high = {-low[0], -low[1], -low[2]};
    for (auto d = range.first; d < range.end; ++d) {
        const auto& draw = zone.draws()[d];
        const auto& m = draw.world;
        for (std::uint32_t i = 0; i < draw.index_count; ++i) {
            const auto& p =
                zone.vertices()[zone.indices()[draw.first_index + i]].position;
            for (std::size_t c = 0; c < 3; ++c) {
                const float v =
                    p[0] * m[c] + p[1] * m[4 + c] + p[2] * m[8 + c] + m[12 + c];
                low[c] = std::min(low[c], v);
                high[c] = std::max(high[c], v);
            }
        }
    }
}

// Loads the road graph, the population data and the zone's models (into
// the zone assembly), then creates the cars.
inline std::unique_ptr<TrafficScene>
LoadTraffic(ZoneLoad& load, BankCache& banks, const TrafficSetup& setup) {
    const auto start = std::chrono::steady_clock::now();
    if (setup.game_dir.empty())
        throw std::runtime_error("--traffic needs --game-dir (the traffic "
                                 "data are decoded with the copy's "
                                 "resource constant)");
    auto scene = std::make_unique<TrafficScene>();
    const auto level_bank =
        banks.open("Level/" + setup.level + "/" + setup.level + ".bnk");
    const auto map_bytes = Member(*level_bank, setup.level + "_ROAD_MAP.IA");
    const auto detail_bytes =
        Member(*level_bank, setup.level + "_ROAD_DETAIL.IA");
    if (!map_bytes || !detail_bytes)
        throw std::runtime_error("The level bank has no road network");
    auto map = assets::RoadMapIA::parse(*map_bytes);
    if (!map)
        throw std::runtime_error("RoadMapIA: " + map.error().detail);
    auto detail = assets::RoadDetailIA::parse(*detail_bytes);
    if (!detail)
        throw std::runtime_error("RoadDetailIA: " + detail.error().detail);
    scene->map = std::move(*map);
    scene->detail = std::move(*detail);
    const auto check = assets::check_road_network(*scene->map, *scene->detail);
    if (!check)
        throw std::runtime_error("Road network: " + check.error().detail);
    scene->check = *check;
    world::TrafficLaneOptions lane_options;
    lane_options.centre_x = setup.focus[0];
    lane_options.centre_z = setup.focus[2];
    lane_options.radius = setup.radius;
    auto lanes =
        world::TrafficLanes::build(*scene->map, *scene->detail, lane_options);
    if (!lanes)
        throw std::runtime_error("Traffic lanes: " + lanes.error());
    scene->lanes = std::move(*lanes);

    // Population data, decoded like the .db tables.
    const auto key = game::read_database_asset_key_window_b99f38(
        setup.game_dir / "TestDriveUnlimited.exe");
    if (!key)
        throw std::runtime_error("Resource constant: " + key.error());
    const auto database = setup.game_dir / "Euro" / "Bnk" / "DataBase";
    const auto stored = ReadPlainFile(database / "AIConfig.xml");
    const auto decoded = assets::decode_database_resource(stored, *key);
    if (!decoded)
        throw std::runtime_error("AIConfig.xml: " + decoded.error().detail);
    auto config = assets::TrafficConfig::parse(*decoded);
    if (!config)
        throw std::runtime_error("TrafficConfig: " + config.error().detail);
    scene->config = std::move(*config);
    if (setup.zone >= scene->config->zones().size())
        throw std::runtime_error("--traffic-zone is outside the zones read");
    const auto& zone = scene->config->zones()[setup.zone];
    scene->density = zone.traffic_per_lane_km;

    // Bank stems of the zone's vehicles from the car table and its texts.
    const auto db = banks.open("DataBase/DB.bnk");
    const auto cars_bytes = Member(*db, "TDU_CarPhysicsData.db");
    if (!cars_bytes)
        throw std::runtime_error("DB.bnk has no TDU_CarPhysicsData.db");
    const auto cars = assets::DatabaseTable::parse_asset(*cars_bytes, *key);
    if (!cars)
        throw std::runtime_error("TDU_CarPhysicsData: " + cars.error().detail);
    std::optional<assets::DatabaseStrings> texts;
    for (const char* code : {"US", "FR", "GE", "IT", "SP"}) {
        const std::string bank = std::string("DataBase/DB_") + code + ".bnk";
        std::error_code missing;
        if (!std::filesystem::is_regular_file(banks.root() / bank, missing))
            continue;
        const auto text_bank = banks.open(bank);
        const auto bytes = Member(*text_bank, "TDU_CarPhysicsData." +
                                                  Lower(std::string(code)));
        if (!bytes)
            continue;
        auto parsed = assets::DatabaseStrings::parse(*bytes);
        if (!parsed)
            continue;
        texts = std::move(*parsed);
        scene->text_bank = bank;
        break;
    }
    if (!texts)
        throw std::runtime_error("No text bank of TDU_CarPhysicsData");
    std::vector<std::uint32_t> ids;
    std::vector<double> frequencies;
    for (const auto& slot : zone.vehicles)
        if (slot.frequency > 0) {
            ids.push_back(slot.database_id);
            frequencies.push_back(slot.frequency);
        }
    const auto names = assets::traffic_model_names(*cars, *texts, ids);
    if (!names)
        throw std::runtime_error("Traffic models: " + names.error());
    const auto refusals_before = load.refusals;
    for (std::size_t i = 0; i < names->size(); ++i) {
        const auto& name = (*names)[i];
        const auto path = "Vehicules/Traffic/" + name.bank_stem + ".bnk";
        std::error_code missing;
        if (!std::filesystem::is_regular_file(banks.root() / path, missing)) {
            scene->missing_banks.push_back(name.bank_stem);
            continue;
        }
        const auto vehicle = LoadVehicle(load, banks, path, {}, false,
                                         world::translation(0, 0, 0), false);
        TrafficModel model;
        model.database_id = name.database_id;
        model.stem = name.bank_stem;
        model.frequency = frequencies[i];
        model.draws = vehicle.body;
        ModelBounds(load.zone, model.draws, model.low, model.high);
        scene->models.push_back(std::move(model));
    }
    if (scene->models.empty())
        throw std::runtime_error("No traffic bank of the zone in the copy");
    for (const auto& [reason, count] : load.refusals) {
        const auto found = refusals_before.find(reason);
        const auto before = found == refusals_before.end() ? 0 : found->second;
        if (count > before)
            scene->refusals[reason] = count - before;
    }

    std::vector<game::TrafficModelChoice> choices;
    for (const auto& model : scene->models)
        choices.push_back(
            {model.frequency,
             std::clamp(double(model.high[2] - model.low[2]), 1.0, 30.0)});
    std::vector<std::array<double, 2>> factors;
    for (const auto& point : scene->config->speed_distribution())
        factors.push_back({point.value, point.frequency});
    scene->wanted = game::wanted_traffic_count(
        scene->density, scene->lanes->road_lane_length(),
        std::numeric_limits<std::size_t>::max());
    scene->count = std::min(scene->wanted, setup.cap);
    game::TrafficFlowParams params;
    params.base_speed = setup.base_speed;
    params.centre_x = setup.focus[0];
    params.centre_z = setup.focus[2];
    params.area_radius = std::max(50.0, double(setup.radius) - 50.0);
    params.seed = setup.seed;
    game::TrafficObstacle player;
    player.position = {setup.focus[0], setup.focus[1], setup.focus[2]};
    auto flow = game::TrafficFlow::create(*scene->lanes, params, choices,
                                          factors, scene->count, player);
    if (!flow)
        throw std::runtime_error("Traffic flow: " + flow.error());
    scene->flow = std::move(*flow);
    scene->load_ms = std::chrono::duration<double, std::milli>(
                         std::chrono::steady_clock::now() - start)
                         .count();
    return scene;
}

} // namespace tdur::client
