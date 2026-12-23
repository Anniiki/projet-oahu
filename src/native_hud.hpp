// Native driving HUD of the x64 client: the gauge film GAUGES.vmf
// and the vehicle's gauge bank (FrontEnd/<res>/Gauges/<car>.bnk, hud.ini,
// NEEDLE, EXT_RPM) evaluated by VmfStaticScene with the MngHud values of
// hud_gauges, plus the minimap frame of hud.vmf; drawn by HudOverlay. All
// banks are opened read-only from the player's copy. See
// docs/evidence/native_hud_client.md for what is read and what is declared.
#pragma once

#include "native_zone_scene.hpp"

#include "tdur/assets/vmf_display_data.hpp"
#include "tdur/assets/vmf_movie.hpp"
#include "tdur/assets/vmf_shapes.hpp"
#include "tdur/render/d3d12/hud_overlay.hpp"
#include "tdur/ui/hud_gauges.hpp"
#include "tdur/ui/vmf_static_scene.hpp"

#include <bit>
#include <chrono>
#include <cstdio>
#include <set>

namespace tdur::client {

namespace ui = tdur::ui;

class HudFilm {
  public:
    HudFilm(std::shared_ptr<const assets::BankArchive> bank,
            assets::VmfMovie movie, assets::VmfDisplayData display,
            assets::VmfVisuals visuals, std::string name)
        : bank_(std::move(bank)), movie_(std::move(movie)),
          display_(std::move(display)), visuals_(std::move(visuals)),
          scene_(movie_, display_, visuals_), name_(std::move(name)) {}
    HudFilm(const HudFilm&) = delete;
    HudFilm& operator=(const HudFilm&) = delete;

    static std::unique_ptr<HudFilm> open(BankCache& banks,
                                         const std::string& relative,
                                         const std::string& member) {
        auto bank = banks.open(relative);
        const auto bytes = Member(*bank, member);
        if (!bytes)
            throw std::runtime_error(relative + " has no " + member);
        auto movie =
            assets::VmfMovie::parse(*bytes, assets::VmfProfile::pc_2_8);
        if (!movie)
            throw std::runtime_error(member + ": " +
                                     std::string(movie.error().detail));
        auto display = assets::VmfDisplayData::decode(*movie);
        if (!display)
            throw std::runtime_error(
                member + " placements: " + std::string(display.error().detail));
        auto visuals = assets::VmfVisuals::decode(*movie);
        if (!visuals)
            throw std::runtime_error(member +
                                     " shapes: " + visuals.error().detail);
        return std::make_unique<HudFilm>(std::move(bank), std::move(*movie),
                                         std::move(*display),
                                         std::move(*visuals), member);
    }

    const ui::VmfStaticScene& scene() const { return scene_; }
    const assets::VmfVisuals& visuals() const { return visuals_; }
    const assets::BankArchive& bank() const { return *bank_; }
    const std::string& name() const { return name_; }

  private:
    std::shared_ptr<const assets::BankArchive> bank_;
    assets::VmfMovie movie_;
    assets::VmfDisplayData display_;
    assets::VmfVisuals visuals_;
    ui::VmfStaticScene scene_;
    std::string name_;
};

struct HudFrameInput {
    float speed_mps{};   // |forward speed| of the client vehicle (declared)
    float engine_rpm{};  // client vehicle
    std::int32_t gear{}; // -1 reverse, 0 neutral, 1..n forward
    float odometer_km{}; // distance driven in this session (declared)
    // Minimap (declared policy): vehicle position and heading, top-down.
    float x{}, z{};
    float forward_x{}, forward_z{1};
};

// Road triangles of the loaded zone seen from above (x, z), for the map
// drawn by this client inside mmap_lure. Declared policy: the native map of
// 6E7000 (zoom levels, GPS layers) is not reconstructed.
class HudRoadMap {
  public:
    static constexpr float Cell = 64.0f;
    explicit HudRoadMap(std::vector<std::array<float, 6>> triangles)
        : triangles_(std::move(triangles)), stamp_(triangles_.size(), 0) {
        for (std::uint32_t i = 0; i < triangles_.size(); ++i) {
            const auto& t = triangles_[i];
            const auto [x0, x1] = std::minmax({t[0], t[2], t[4]});
            const auto [z0, z1] = std::minmax({t[1], t[3], t[5]});
            for (int cx = Key(x0); cx <= Key(x1); ++cx)
                for (int cz = Key(z0); cz <= Key(z1); ++cz)
                    grid_[{cx, cz}].push_back(i);
        }
    }
    std::size_t size() const { return triangles_.size(); }
    template <class Visit>
    void visit_near(float x, float z, float r, Visit visit) {
        ++frame_;
        for (int cx = Key(x - r); cx <= Key(x + r); ++cx)
            for (int cz = Key(z - r); cz <= Key(z + r); ++cz) {
                const auto found = grid_.find({cx, cz});
                if (found == grid_.end())
                    continue;
                for (const auto i : found->second) {
                    if (stamp_[i] == frame_)
                        continue;
                    stamp_[i] = frame_;
                    visit(triangles_[i]);
                }
            }
    }

  private:
    static int Key(float v) { return int(std::floor(v / Cell)); }
    std::vector<std::array<float, 6>> triangles_;
    std::vector<std::uint32_t> stamp_;
    std::uint32_t frame_{};
    std::map<std::pair<int, int>, std::vector<std::uint32_t>> grid_;
};

struct HudStats {
    std::uint64_t frames{};
    std::uint32_t vertices{}, draws{}, missing_textures{};
    std::uint32_t masks_ignored{}, placeholder_fills{}, missing_glyphs{};
    double last_build_us{};
    std::vector<double> build_us;
    float needle_angle{};
    std::string speed_text, gear_text, km_text;
};

// Road triangles of the zone's "road graph" parts, in world x, z
// (row-vector draw matrices of ZoneAssembly).
inline std::vector<std::array<float, 6>>
RoadTriangles(const world::ZoneAssembly& zone) {
    std::vector<std::array<float, 6>> out;
    const auto parts = zone.parts();
    const auto vertices = zone.vertices();
    const auto indices = zone.indices();
    for (const auto& draw : zone.draws()) {
        if (draw.part >= parts.size() ||
            !parts[draw.part].label.ends_with("road network"))
            continue;
        const auto& m = draw.world;
        for (std::uint32_t i = 0; i + 2 < draw.index_count; i += 3) {
            std::array<float, 6> t{};
            for (std::size_t k = 0; k < 3; ++k) {
                const auto& p =
                    vertices[indices[draw.first_index + i + k]].position;
                t[2 * k] = p[0] * m[0] + p[1] * m[4] + p[2] * m[8] + m[12];
                t[2 * k + 1] = p[0] * m[2] + p[1] * m[6] + p[2] * m[10] + m[14];
            }
            out.push_back(t);
        }
    }
    return out;
}

class NativeHud {
  public:
    // vehicle_stem: the car's gauge bank name (6EC270: <car>.bnk, else
    // Hud01.bnk). hires: width above 640 (6EC270 and 6E8B30).
    NativeHud(BankCache& banks, const std::string& vehicle_stem, bool hires,
              bool minimap)
        : hires_(hires) {
        const std::string res = hires ? "HiRes" : "LowRes";
        gauges_ = HudFilm::open(banks, "FrontEnd/" + res + "/GAUGES.bnk",
                                "GAUGES.vmf");
        const auto car = "FrontEnd/" + res + "/Gauges/" + vehicle_stem + ".bnk";
        if (std::filesystem::exists(banks.root() / car)) {
            car_bank_ = banks.open(car);
            car_bank_name_ = vehicle_stem + ".bnk";
        } else {
            car_bank_ = banks.open("FrontEnd/" + res + "/Gauges/Hud01.bnk");
            car_bank_name_ = "Hud01.bnk";
        }
        const auto ini_bytes = Member(*car_bank_, "hud.ini");
        if (!ini_bytes)
            throw std::runtime_error("Gauge bank without hud.ini");
        const std::string text(reinterpret_cast<const char*>(ini_bytes->data()),
                               ini_bytes->size());
        auto ini = ui::parse_hud_ini(text);
        if (!ini)
            throw std::runtime_error("hud.ini line " +
                                     std::to_string(ini.error().line) + ": " +
                                     ini.error().detail);
        ini_ = std::move(*ini);
        if (minimap)
            map_ =
                HudFilm::open(banks, "FrontEnd/" + res + "/hud.bnk", "hud.vmf");
        // Substituted textures of the car bank (6E5230, 6E8B30).
        for (const char* name : {"NEEDLE", "EXT_RPM", "INT_RPM"})
            AddBankTexture(*car_bank_, name, name);
        // Film images actually drawn, found by one evaluation of each film.
        CollectFilmImages(*gauges_, GaugeRequest({}, 1280, 720));
        if (map_)
            CollectFilmImages(*map_, MapRequest(1280, 720));
    }

    void set_roads(std::vector<std::shared_ptr<HudRoadMap>> roads) {
        roads_ = std::move(roads);
    }
    std::size_t road_triangles() const {
        std::size_t n = 0;
        for (const auto& map : roads_)
            n += map->size();
        return n;
    }

    const ui::HudIni& ini() const { return ini_; }
    const std::string& car_bank() const { return car_bank_name_; }
    const HudStats& stats() const { return stats_; }
    std::size_t texture_count() const { return images_.size(); }

    void upload(d3d12::HudOverlay& overlay) const {
        std::vector<d3d12::HudImage> images;
        for (const auto& image : images_)
            images.push_back({image.width, image.height, image.pixels});
        overlay.upload_textures(images);
    }

    // Builds the frame's triangles and hands them to the overlay.
    void update(d3d12::HudOverlay& overlay, const HudFrameInput& input,
                std::uint32_t width, std::uint32_t height) {
        const auto start = std::chrono::steady_clock::now();
        vertices_.clear();
        draws_.clear();
        stats_.missing_textures = 0;
        stats_.masks_ignored = stats_.placeholder_fills = 0;
        stats_.missing_glyphs = 0;
        if (map_)
            EmitMinimap(input, width, height);
        Emit(*gauges_, GaugeRequest(input, width, height));
        overlay.set_frame(vertices_, draws_);
        stats_.vertices = std::uint32_t(vertices_.size());
        stats_.draws = std::uint32_t(draws_.size());
        ++stats_.frames;
        stats_.last_build_us = std::chrono::duration<double, std::micro>(
                                   std::chrono::steady_clock::now() - start)
                                   .count();
        if (stats_.build_us.size() < (1u << 20))
            stats_.build_us.push_back(stats_.last_build_us);
    }

  private:
    struct Image {
        std::uint32_t width{}, height{};
        std::vector<std::byte> pixels;
    };

    bool AddBankTexture(const assets::BankArchive& bank,
                        const std::string& member_stem,
                        const std::string& key) {
        if (textures_.contains(key))
            return true;
        const auto bytes = Member(bank, member_stem + ".2db");
        if (!bytes)
            return false;
        const auto view = assets::Texture2DBView::parse(*bytes);
        if (!view)
            throw std::runtime_error(member_stem +
                                     ".2db: " + view.error().detail);
        auto rgba = view->decode_rgba8(0);
        if (!rgba)
            throw std::runtime_error(member_stem +
                                     ".2db decode: " + rgba.error().detail);
        textures_[key] = std::uint32_t(images_.size());
        images_.push_back({rgba->width, rgba->height, std::move(rgba->pixels)});
        return true;
    }

    static std::string FilmKey(const HudFilm& film, std::uint32_t id) {
        return film.name() + "#" + std::to_string(id);
    }

    void CollectFilmImages(const HudFilm& film,
                           const ui::VmfSceneRequest& request) {
        const auto scene = film.scene().evaluate(request);
        if (!scene)
            throw std::runtime_error(film.name() +
                                     " scene: " + scene.error().detail);
        std::set<std::uint32_t> ids;
        for (const auto& batch : scene->batches)
            if (batch.texture == ui::VmfSceneTexture::film_image ||
                batch.texture == ui::VmfSceneTexture::substitute)
                if (batch.image_id)
                    ids.insert(batch.image_id);
        for (const auto id : ids) {
            // Inventory rule of vmf_image_bindings: fla_%04u.2db, exact ID.
            char name[32]{};
            std::snprintf(name, sizeof name, "fla_%04u", unsigned(id));
            AddBankTexture(film.bank(), name, FilmKey(film, id));
        }
    }

    std::optional<std::uint32_t> Texture(const HudFilm& film,
                                         const ui::VmfSceneBatch& batch) {
        if (batch.texture == ui::VmfSceneTexture::substitute) {
            for (const auto& key :
                 {batch.substitute,
                  std::string(batch.substitute == "EXT_RPM" ? "INT_RPM" : "")})
                if (const auto f = textures_.find(key); f != textures_.end())
                    return f->second;
        }
        if (batch.image_id)
            if (const auto f = textures_.find(FilmKey(film, batch.image_id));
                f != textures_.end())
                return f->second;
        return std::nullopt;
    }

    void Emit(const HudFilm& film, const ui::VmfSceneRequest& request) {
        const auto scene = film.scene().evaluate(request);
        if (!scene)
            throw std::runtime_error(film.name() +
                                     " scene: " + scene.error().detail);
        EmitScene(film, *scene);
    }

    // Plain triangles in pixels, after clipping to the rectangle r
    // (x0, y0, x1, y1), Sutherland-Hodgman then a fan.
    void Clipped(std::vector<std::array<float, 2>> poly,
                 const std::array<float, 4>& r, std::array<float, 4> colour) {
        for (int edge = 0; edge < 4 && !poly.empty(); ++edge) {
            const auto inside = [&](const std::array<float, 2>& p) {
                switch (edge) {
                case 0:
                    return p[0] >= r[0];
                case 1:
                    return p[0] <= r[2];
                case 2:
                    return p[1] >= r[1];
                default:
                    return p[1] <= r[3];
                }
            };
            const auto cut = [&](const std::array<float, 2>& a,
                                 const std::array<float, 2>& b) {
                const std::size_t axis = edge < 2 ? 0 : 1;
                const float bound = r[edge == 0   ? 0
                                      : edge == 1 ? 2
                                      : edge == 2 ? 1
                                                  : 3];
                const float t = (bound - a[axis]) / (b[axis] - a[axis]);
                return std::array<float, 2>{a[0] + t * (b[0] - a[0]),
                                            a[1] + t * (b[1] - a[1])};
            };
            std::vector<std::array<float, 2>> out;
            for (std::size_t i = 0; i < poly.size(); ++i) {
                const auto& a = poly[i];
                const auto& b = poly[(i + 1) % poly.size()];
                if (inside(a)) {
                    out.push_back(a);
                    if (!inside(b))
                        out.push_back(cut(a, b));
                } else if (inside(b)) {
                    out.push_back(cut(a, b));
                }
            }
            poly = std::move(out);
        }
        for (std::size_t i = 1; i + 1 < poly.size(); ++i)
            for (const auto& p : {poly[0], poly[i], poly[i + 1]})
                vertices_.push_back({p[0], p[1], 0, 0, colour, {}});
    }

    static constexpr float MapHalfWidthMetres = 150.0f; // declared
    static constexpr std::array<float, 4> MapBackground{0.08f, 0.10f, 0.13f,
                                                        0.80f};
    static constexpr std::array<float, 4> MapRoad{0.80f, 0.80f, 0.76f, 1.0f};

    void EmitMinimap(const HudFrameInput& input, std::uint32_t width,
                     std::uint32_t height) {
        auto request = MapRequest(width, height);
        request.hidden.push_back("/HUD/minimap/mmap_lure");
        request.hidden.push_back("/HUD/minimap/cursor");
        const auto scene = map_->scene().evaluate(request);
        if (!scene)
            throw std::runtime_error("hud.vmf scene: " + scene.error().detail);
        const ui::VmfSceneInstance* lure = nullptr;
        const ui::VmfSceneInstance* minimap = nullptr;
        for (const auto& i : scene->instances) {
            if (i.path == "/hud/minimap/mmap_lure")
                lure = &i;
            else if (i.path == "/hud/minimap")
                minimap = &i;
        }
        if (!lure || !lure->drew) {
            EmitScene(*map_, *scene);
            return;
        }
        const auto r = lure->bounds;
        const float cx = 0.5f * (r[0] + r[2]), cy = 0.5f * (r[1] + r[3]);
        const float scale = 0.5f * (r[2] - r[0]) / MapHalfWidthMetres;
        const auto first = std::uint32_t(vertices_.size());
        Clipped({{r[0], r[1]}, {r[2], r[1]}, {r[2], r[3]}, {r[0], r[3]}}, r,
                MapBackground);
        float fx = input.forward_x, fz = input.forward_z;
        const float length = std::sqrt(fx * fx + fz * fz);
        if (length > 1e-6f && !roads_.empty() && scale > 0) {
            fx /= length;
            fz /= length;
            // Facing +Z, +X is on the left (D_RIM_*L nodes).
            const float rx = -fz, rz = fx;
            const float reach = std::max(r[2] - r[0], r[3] - r[1]) / scale;
            for (const auto& road : roads_)
                road->visit_near(
                input.x, input.z, reach, [&](const std::array<float, 6>& t) {
                    std::array<std::array<float, 2>, 3> tri{};
                    for (std::size_t k = 0; k < 3; ++k) {
                        const float dx = t[2 * k] - input.x;
                        const float dz = t[2 * k + 1] - input.z;
                        tri[k] = {cx + (dx * rx + dz * rz) * scale,
                                  cy - (dx * fx + dz * fz) * scale};
                    }
                    const auto [x0, x1] =
                        std::minmax({tri[0][0], tri[1][0], tri[2][0]});
                    const auto [y0, y1] =
                        std::minmax({tri[0][1], tri[1][1], tri[2][1]});
                    if (x1 < r[0] || x0 > r[2] || y1 < r[1] || y0 > r[3])
                        return;
                    if (x0 >= r[0] && x1 <= r[2] && y0 >= r[1] && y1 <= r[3]) {
                        for (const auto& p : tri)
                            vertices_.push_back(
                                {p[0], p[1], 0, 0, MapRoad, {}});
                        return;
                    }
                    Clipped({tri[0], tri[1], tri[2]}, r, MapRoad);
                });
        }
        draws_.push_back({first, std::uint32_t(vertices_.size()) - first,
                          std::nullopt, true, false});
        EmitScene(*map_, *scene);
        if (!minimap)
            return;
        // Film cursor at the centre of the map (declared), set as _x/_y.
        const ui::HudStageMapping mapping{ui::hud_wide_policy(width, height),
                                          float(width), float(height)};
        const auto centre = ui::hud_screen_to_stage(mapping, cx, cy);
        const auto& m = minimap->composed.matrix_bits;
        const float a = std::bit_cast<float>(m[0]);
        const float d = std::bit_cast<float>(m[1]);
        const float b = std::bit_cast<float>(m[2]);
        const float c = std::bit_cast<float>(m[3]);
        const float det = a * d - b * c;
        if (!(std::abs(det) > 0.0f))
            return;
        const float sx = centre.x - std::bit_cast<float>(m[4]);
        const float sy = centre.y - std::bit_cast<float>(m[5]);
        auto cursor = MapRequest(width, height);
        cursor.subtree = "/HUD/minimap/cursor";
        cursor.positions.push_back(
            {"/HUD/minimap/cursor",
             {(d * sx - c * sy) / det, (-b * sx + a * sy) / det}});
        Emit(*map_, cursor);
    }

    void EmitScene(const HudFilm& film, const ui::VmfScene& scene_value) {
        const auto* scene = &scene_value;
        stats_.masks_ignored += scene->masks_ignored;
        stats_.placeholder_fills += scene->placeholder_fills;
        stats_.missing_glyphs += scene->missing_glyphs;
        const auto base = std::uint32_t(vertices_.size());
        for (const auto& v : scene->vertices)
            vertices_.push_back({v.x, v.y, v.u, v.v, v.multiply, v.add});
        for (const auto& batch : scene->batches) {
            d3d12::HudDraw draw;
            draw.first_vertex = base + batch.first_vertex;
            draw.vertex_count = batch.vertex_count;
            draw.clamp = batch.clamp;
            draw.point = batch.point;
            draw.luminance_alpha = batch.luminance_alpha;
            if (batch.texture != ui::VmfSceneTexture::none) {
                draw.texture = Texture(film, batch);
                if (!draw.texture) {
                    ++stats_.missing_textures;
                    continue;
                }
            }
            draws_.push_back(draw);
        }
    }

    ui::VmfSceneRequest GaugeRequest(const HudFrameInput& input,
                                     std::uint32_t width,
                                     std::uint32_t height) {
        ui::HudGaugeTexts texts;
        auto r = ui::gauge_scene_request(
            ini_,
            {input.speed_mps, input.engine_rpm, input.gear, input.odometer_km},
            width, height, hires_, &texts);
        stats_.speed_text = texts.speed;
        stats_.gear_text = texts.gear;
        stats_.km_text = texts.kilometres + "." + texts.tenths;
        stats_.needle_angle = texts.needle.value_or(0.0f);
        return r;
    }

    static ui::VmfSceneRequest MapRequest(std::uint32_t width,
                                          std::uint32_t height) {
        return ui::minimap_scene_request(width, height);
    }

    bool hires_{};
    std::unique_ptr<HudFilm> gauges_;
    std::unique_ptr<HudFilm> map_;
    std::vector<std::shared_ptr<HudRoadMap>> roads_;
    std::shared_ptr<const assets::BankArchive> car_bank_;
    std::string car_bank_name_;
    ui::HudIni ini_;
    std::vector<Image> images_;
    std::map<std::string, std::uint32_t> textures_;
    std::vector<d3d12::HudVertex> vertices_;
    std::vector<d3d12::HudDraw> draws_;
    HudStats stats_;
};

} // namespace tdur::client
