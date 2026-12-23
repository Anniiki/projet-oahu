#pragma once
#include "native_hud.hpp"
#include "native_obstacles.hpp"
#include "native_scenery.hpp"
#include "native_sun.hpp"
#include "tdur/world/contact_field.hpp"
#include "tdur/world/sector_edges.hpp"
#include "tdur/world/terrain_field.hpp"
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace tdur::client {

// Opt-in inventory, no shader selection inferred from the family.
struct MaterialSample {
    world::MaterialIdentity id;
    std::optional<assets::Texture2DBKey> texture;
    uint32_t first, count;
};
inline void sample_material(std::vector<MaterialSample>& list,
                            const world::ZoneAssembly& zone,
                            const world::ZoneDraw& draw) {
    if (!draw.material)
        return;
    MaterialSample s{*draw.material, {}, draw.first_index, draw.index_count};
    if (draw.texture)
        s.texture = zone.textures()[*draw.texture].key;
    list.push_back(s);
}
inline void report_materials(std::ostream& out,
                             std::span<const MaterialSample> items) {
    auto hex = [&](const auto& data) {
        constexpr char digits[] = "0123456789abcdef";
        out << '"';
        for (auto byte : data) {
            const auto v = std::to_integer<unsigned>(byte);
            out << digits[v >> 4] << digits[v & 15];
        }
        out << '"';
    };
    out << "[";
    bool comma = false;
    for (const auto& item : items) {
        if (comma)
            out << ",";
        comma = true;
        out << "{\"mat\":";
        hex(item.id.key);
        out << ",\"par_family\":";
        if (item.id.family)
            hex(*item.id.family);
        else
            out << "null";
        out << ",\"layers\":" << item.id.layer_count << ",\"state_20\":";
        hex(item.id.render_state);
        out << ",\"first_texture\":";
        if (item.texture)
            hex(*item.texture);
        else
            out << "null";
        out << ",\"indices\":[" << item.first << "," << item.count << "]}";
    }
    out << "]";
}
struct StreamOptions {
    std::filesystem::path root;
    std::string level;
    float radius;
    std::uint32_t step, texture_size;
    bool roads, common, minimap, deterministic;
};

// The worker owns a second queue on the same D3D12 device. Only complete
// batches, after both upload fences, become visible to the drawing thread.
class NativeStream final : public d3d12::MeshOverlay {
    using Key = world::SectorKey;
    using Matrix = std::array<float, 16>;
    struct Page {
        world::TerrainField ground;
        world::ContactField contacts;
        std::unique_ptr<d3d12::MeshViewer> mesh;
        std::vector<d3d12::MeshDraw> draws;
        std::vector<Matrix> transforms;
        std::vector<MaterialSample> materials;
        std::string name;
        std::shared_ptr<HudRoadMap> roads;
        std::size_t textures{}, bytes{}, placed{}, unmatched{}, limited{},
            paired{};
        Refusals issues;
    };
    using Pages = std::map<Key, std::unique_ptr<Page>>;
    using Clock = std::chrono::steady_clock;
    d3d12::NativeDevice& scene_;
    StreamOptions options_;
    d3d12::NativeDevice uploader_;
    BankCache common_;
    world::SectorEdges edges_;
    Pages resident_;
    std::vector<Page*> visible_;
    d3d12::MeshOverlay* hud_{};
    d3d12::MeshOverlay* menu_{};
    std::optional<std::array<double, 2>> centre_;
    std::size_t loaded_{}, evicted_{}, absent_{}, peak_{}, crossings_{},
        bytes_{}, peak_bytes_{}, waits_{};
    double max_wait_ms_{};
    std::optional<Key> last_key_;

    std::optional<Matrix> rear_;
    std::vector<d3d12::MeshDraw> scratch_;
    static void reproject(std::span<d3d12::MeshDraw> dest, const Page* p,
                          const Matrix& vp) {
        for (std::size_t d = 0; d < p->draws.size(); ++d) {
            Matrix result{};
            for (int i = 0; i < 4; ++i)
                for (int j = 0; j < 4; ++j) {
                    double sum = 0;
                    for (int k = 0; k < 4; ++k)
                        sum +=
                            double(p->transforms[d][4 * i + k]) * vp[4 * k + j];
                    result[4 * i + j] = float(sum);
                }
            dest[d].transform = result;
        }
    }
    std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<Key> jobs_;
    std::optional<Key> working_;
    Pages ready_, retired_;
    std::exception_ptr error_;
    bool stop_{};
    assets::StaticPack objects_;
    Scenery scenery_;
    Refusals shape_issues_;
    void load_contacts(Page& page, BankCache& banks,
                       const world::SectorLocation& location, ZoneLoad& load,
                       Scenery::Page& decor, std::vector<uint8_t>& covered) {
        using Source = world::Source;
        const auto level = "Level/" + options_.level + "/";
        auto bank =
            banks.open(world::sector_bank_path(location, options_.level));
        auto& contacts = page.contacts;
        auto& errors = load.refusals;
        const auto append = [&](const assets::BankArchive& archive,
                                const std::string& name,
                                const assets::Placement& frame, Source source) {
            auto raw = Member(archive, name);
            if (!raw)
                return;
            auto pack = assets::read_fixed_shapes(*raw);
            if (!pack) {
                ++errors["fixed shapes: " + pack.error()];
                return;
            }
            if (pack->unsupported)
                errors["unknown fixed shapes"] += uint32_t(pack->unsupported);
            for (const auto& shape : pack->shapes)
                contacts.add(shape, frame, source);
        };
        // Sector rigid bodies already contain the within-area translation.
        assets::Placement area;
        area.origin = {float(location.coordinate.area_x * 6144), 0,
                       float(location.coordinate.area_y * 6144)};
        append(*bank, location.name + ".shk", area, Source::sector);
        if (options_.roads)
            append(*bank, location.name + "-R.shk", area, Source::road);
        for (auto suffix : {"-A.pmi", "-F.pmi", "-O.pmi", "-V.pmi"}) {
            auto bytes = Member(*bank, location.name + suffix);
            if (!bytes)
                continue;
            auto places = assets::read_pmi(*bytes);
            if (!places) {
                ++errors["placements: " + places.error()];
                continue;
            }
            for (auto& place : *places) {
                const bool drawn =
                    options_.common && decor.place(scenery_, place);
                auto it = objects_.library.find(place.key);
                if (it == objects_.library.end())
                    continue;
                const auto base = location.origin();
                for (int i = 0; i < 3; i++)
                    place.frame.origin[i] += base[i];
                const size_t start = contacts.size();
                for (auto& shape : it->second)
                    contacts.add(shape, place.frame, Source::instance);
                if (drawn) {
                    covered.resize(start);
                    covered.resize(contacts.size(), 1);
                }
            }
        }
        auto spots = Member(*banks.open(level + options_.level + "Spt.bnk"),
                            location.name + ".spt");
        if (!spots)
            return;
        auto list = assets::read_sector_spots(*spots);
        if (!list) {
            ++errors["spots: " + list.error()];
            return;
        }
        for (const auto& spot : *list) {
            auto relative = level + "Spots/" + spot.bank + ".bnk";
            if (!std::filesystem::is_regular_file(banks.root() / relative)) {
                ++errors["spot bank absent: " + spot.bank];
                continue;
            }
            auto archive = banks.open(relative);
            const auto start = contacts.size();
            for (const auto& entry : archive->entries())
                if (Lower(entry.name).ends_with(".shk"))
                    append(*archive, entry.name, spot.frame, Source::spot);
            if (options_.common &&
                draw_spot(load, spot, archive, bank,
                          banks.open(level + "CommonWorld.bnk"))) {
                covered.resize(start);
                covered.resize(contacts.size(), 1);
            }
        }
    }
    std::jthread worker_;

    std::unique_ptr<Page> load(Key key) {
        auto location = world::locate_sector_705190({}, key.coordinate());
        if (!location)
            throw std::runtime_error(location.error());
        BankCache banks =
            common_; // local cache never retains a departed sector
        ZoneLoad load;
        LoadSectors(load, banks, {*location}, options_.level, options_.step,
                    options_.roads, options_.common);
        if (load.maps.empty())
            return {};
        auto page = std::make_unique<Page>();
        page->name = location->name;
        Scenery::Page decor;
        std::vector<uint8_t> covered;
        load_contacts(*page, banks, *location, load, decor, covered);
        page->placed = decor.placed;
        page->unmatched = decor.unmatched;
        page->limited = decor.limited;
        const auto& tile = load.maps.front();
        if (!world::grid_aligned(tile.instance_transform()) ||
            (tile.samples_x() - 1) * tile.spacing() != 768 ||
            (tile.samples_z() - 1) * tile.spacing() != 768)
            throw std::runtime_error(location->name +
                                     ": unexpected grid geometry");
        const auto heights = edges_.joined(key, tile);
        auto added = page->ground.add_grid(location->origin(), tile.spacing(),
                                           tile.samples_x(), tile.samples_z(),
                                           heights, options_.step);
        if (!added)
            throw std::runtime_error(location->name + ": " + added.error());
        if (options_.minimap)
            page->roads =
                std::make_shared<HudRoadMap>(RoadTriangles(load.zone));
        auto vertices = ZoneVertices(load.zone);
        // LoadSectors emits the one terrain grid first in row-major order.
        std::size_t n = 0;
        for (unsigned z = 0; z <= 256; z += options_.step)
            for (unsigned x = 0; x <= 256; x += options_.step)
                vertices.at(n++).position[1] = heights[z * 257 + x];
        std::vector<uint32_t> indices(load.zone.indices().begin(),
                                      load.zone.indices().end());
        const auto first = uint32_t(indices.size());
        DrawObstacles(page->contacts, location->origin(), vertices, indices,
                      covered);
        const auto endObstacles = uint32_t(indices.size());
        std::vector<world::ZoneTexture> used(load.zone.textures().begin(),
                                             load.zone.textures().end());
        const auto batches =
            decor.append(scenery_, vertices, indices, used, load.refusals);
        page->paired = decor.paired;
        for (const auto& draw : load.zone.draws()) {
            if (draw.texture)
                continue;
            ++load.refusals[load.zone.parts()[draw.part].label + ": " +
                            material_miss(draw.miss)];
        }
        auto textures = DecodeTextures(used, options_.texture_size,
                                       load.zone.textures().size());
        std::optional<GroundShade> shade;
        std::optional<uint32_t> shade_slot;
        d3d12::MeshTextureLevel level;
        const auto oMap = location->origin();
        size_t mip_count = 0;
        for (const auto& texture : textures.gpu)
            mip_count += texture.levels.size();
        if (textures.gpu.size() < d3d12::MeshViewer::MaxTextures &&
            mip_count < d3d12::MeshViewer::MaxTotalMipLevels &&
            textures.bytes + 768 * 768 * 4 <=
                d3d12::MeshViewer::MaxTextureBytes) {
            shade.emplace();
            auto range = std::span(indices);
            for (const auto& src : load.zone.draws()) {
                if (load.zone.parts()[src.part].label.starts_with("spot "))
                    shade->project(
                        page->ground, oMap, vertices,
                        range.subspan(src.first_index, src.index_count),
                        src.world, true);
            }
            const auto pose = world::translation(oMap[0], oMap[1], oMap[2]);
            for (const auto& batch : batches)
                if (batch.detail != d3d12::MeshDraw::Detail::close)
                    shade->project(
                        page->ground, oMap, vertices,
                        range.subspan(batch.first_index, batch.index_count),
                        pose, false);
            if (shade->limited())
                ++load.refusals["shadow pixel budget"];
            level = shade->level();
            textures.bytes += level.pixels.size();
            shade_slot = uint32_t(textures.gpu.size());
            textures.gpu.push_back({std::span(&level, 1)});
        } else
            ++load.refusals["shadow texture budget"];
        page->bytes = vertices.size() * sizeof(d3d12::MeshVertex) +
                      indices.size() * sizeof(uint32_t) +
                      size_t(textures.bytes);
        page->textures = textures.gpu.size();
        page->issues = std::move(load.refusals);
        page->mesh = std::make_unique<d3d12::MeshViewer>(uploader_);
        page->mesh->upload(vertices, indices);
        page->mesh->upload_textures(textures.gpu);
        for (const auto& src : load.zone.draws()) {
            sample_material(page->materials, load.zone, src);
            d3d12::MeshDraw draw{src.first_index, src.index_count};
            if (src.texture) {
                draw.texture_index = *src.texture;
                draw.sampler = Sampler(src.sampler);
            }
            draw.surface = d3d12::MeshSurface::daylight;
            Matrix m;
            std::ranges::copy(src.world, m.begin());
            if (load.zone.parts()[src.part].label.ends_with(" terrain")) {
                const auto o = location->origin();
                m = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, o[0], o[1], o[2], 1};
            }
            local_light(draw, m);
            const auto& label = load.zone.parts()[src.part].label;
            if (shade_slot && (label.ends_with(" terrain") ||
                               label.ends_with(" road network"))) {
                draw.shade_map = shade_slot;
                draw.map_x = {m[0], m[4], m[8], m[12] - oMap[0]};
                draw.map_z = {m[2], m[6], m[10], m[14] - oMap[2]};
            }
            page->transforms.push_back(m);
            page->draws.push_back(draw);
        }
        if (first < endObstacles) {
            d3d12::MeshDraw extra{first, endObstacles - first};
            const auto o = location->origin();
            extra.surface = d3d12::MeshSurface::daylight;
            extra.transform[12] = o[0];
            extra.transform[13] = o[1];
            extra.transform[14] = o[2];
            page->transforms.push_back(extra.transform);
            page->draws.push_back(extra);
        }
        for (auto draw : batches) {
            const auto o = location->origin();
            page->transforms.push_back(world::translation(o[0], o[1], o[2]));
            page->draws.push_back(draw);
        }
        page->mesh->prepare_sampler_layout(page->draws);
        return page;
    }
    void run() noexcept {
        try {
            for (;;) {
                Pages discard;
                std::unique_lock lock(mutex_);
                changed_.wait(lock, [&] {
                    return stop_ || !jobs_.empty() || !retired_.empty();
                });
                if (stop_)
                    return;
                discard.swap(retired_);
                if (jobs_.empty())
                    continue;
                const auto key = jobs_.front();
                jobs_.pop_front();
                working_ = key;
                lock.unlock();
                discard.clear();
                auto page = load(key);
                lock.lock();
                ready_.emplace(key, std::move(page));
                working_.reset();
                lock.unlock();
                changed_.notify_all();
            }
        } catch (...) {
            std::lock_guard lock(mutex_);
            error_ = std::current_exception();
            changed_.notify_all();
        }
    }

    void collect() {
        if (error_)
            std::rethrow_exception(error_);
        for (const auto& [key, p] : ready_) {
            if (p) {
                ++loaded_;
                bytes_ += p->bytes;
            } else
                ++absent_;
        }
        resident_.merge(ready_);
        peak_ = std::max(peak_, resident_.size());
        peak_bytes_ = std::max(peak_bytes_, bytes_);
    }

  public:
    NativeStream(d3d12::NativeDevice& device, StreamOptions options)
        : scene_(device), options_(std::move(options)), common_(options_.root),
          edges_(options_.root, options_.level) {
        // A 256-cell stride cannot represent a staggered half edge.
        options_.step = std::min(options_.step, 128u);
        uploader_.initializeUploadQueue(*scene_.device());
        auto root = "Level/" + options_.level + "/";
        common_.open(root + options_.level + "Spt.bnk");
        auto commonBank = common_.open(root + "CommonWorld.bnk");
        auto library = Member(*commonBank, "Library.3DD");
        auto bodies = Member(*commonBank, "Library.dhk");
        if (library && bodies) {
            auto sceneData = assets::Scene3DD::parse(*library);
            if (sceneData && options_.common)
                scenery_.load(commonBank, *sceneData, shape_issues_);
            auto parsed = assets::read_fixed_shapes(*bodies, true);
            if (!sceneData)
                ++shape_issues_["common pivots: " + sceneData.error().detail];
            else if (!parsed)
                ++shape_issues_["common shapes: " + parsed.error()];
            else {
                for (const auto& node : sceneData->nodes()) {
                    const auto& m = node.stored_transform;
                    parsed->localize(node.instance_key, {m[12], m[13], m[14]});
                }
                objects_ = std::move(*parsed);
            }
        } else
            ++shape_issues_["missing collision library"];
        worker_ = std::jthread([this] { run(); });
    }
    ~NativeStream() override {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
        }
        changed_.notify_all();
        worker_.join();
    }
    // Called at physical ticks, including before placement on a reset.
    // In accelerated replays wait for the requested disc. In real time
    // normal prefetch has at least 256 m of lead over visibility. Only
    // wait on a miss very near the player, never substitute flat ground.
    bool follow(double x, double z, double vx, double vz, bool reset = false) {
        if (!reset && centre_ &&
            std::hypot(x - (*centre_)[0], z - (*centre_)[1]) < 32)
            return true;
        const auto wanted = world::sector_window(x, z, vx, vz, options_.radius);
        if (wanted.empty())
            return false;
        if (last_key_ && *last_key_ != wanted.front().key)
            ++crossings_;
        last_key_ = wanted.front().key;
        centre_ = std::array{x, z};
        rear_.reset();
        visible_.clear();
        std::unique_lock lock(mutex_);
        collect();
        for (auto it = resident_.begin(); it != resident_.end();) {
            if (it->first.distance(x, z) > options_.radius + 768) {
                if (it->second) {
                    bytes_ -= it->second->bytes;
                    ++evicted_;
                }
                retired_.insert(resident_.extract(it++));
            } else
                ++it;
        }
        jobs_.clear();
        for (const auto& r : wanted)
            if (!resident_.contains(r.key) && working_ != r.key)
                jobs_.push_back(r.key);
        changed_.notify_all();
        const double needed = options_.deterministic
                                  ? options_.radius + 768
                                  : (reset ? options_.radius : 64);
        const auto enough = [&] {
            return error_ || std::ranges::all_of(wanted, [&](const auto& r) {
                       return r.distance > needed ||
                              resident_.contains(r.key) ||
                              ready_.contains(r.key);
                   });
        };
        if (!enough()) {
            const auto start = Clock::now();
            changed_.wait(lock, enough);
            if (!reset) {
                ++waits_;
                max_wait_ms_ = std::max(
                    max_wait_ms_, std::chrono::duration<double, std::milli>(
                                      Clock::now() - start)
                                      .count());
            }
        }
        collect();
        return true;
    }
    void surface(double x, double z, double ceiling,
                 std::optional<physics::GroundContact>& top) const {
        for (auto& [key, p] : resident_)
            if (p && key.distance(x, z) < 128)
                p->contacts.surface(x, z, ceiling, top);
    }
    void contact(world::Bumper ball, world::Hit& hit) const {
        for (auto& [key, p] : resident_)
            if (p && key.distance(ball.centre[0], ball.centre[2]) < 128)
                p->contacts.contact(ball, hit);
    }
    std::optional<world::GroundSample> sample(double x, double z) const {
        // Stable key order at closed shared edges, independent of IO order.
        for (const auto& [key, p] : resident_)
            if (p)
                if (auto s = p->ground.sample(x, z))
                    return s;
        return {};
    }
    std::size_t tile_count() const {
        return std::ranges::count_if(
            resident_, [](const auto& v) { return bool(v.second); });
    }
    void prepare(const Matrix& vp, NativeHud* hud, d3d12::MeshOverlay* overlay,
                 d3d12::MeshOverlay* menu = nullptr) {
        {
            std::lock_guard lock(mutex_);
            collect();
        }
        rear_.reset();
        visible_.clear();
        std::vector<std::shared_ptr<HudRoadMap>> maps;
        for (auto& [key, p] : resident_) {
            if (!p ||
                key.distance((*centre_)[0], (*centre_)[1]) > options_.radius)
                continue;
            visible_.push_back(p.get());
            if (p->roads)
                maps.push_back(p->roads);
            reproject(p->draws, p.get(), vp);
        }
        if (hud)
            hud->set_roads(std::move(maps));
        hud_ = overlay;
        menu_ = menu;
    }
    void reflect(const Matrix& vp) { rear_ = vp; }
    void record_reflection() override {
        if (!rear_)
            return;
        for (auto* p : visible_) {
            scratch_ = p->draws;
            reproject(scratch_, p, *rear_);
            p->mesh->record_prepared(scene_, scratch_, true, true);
        }
    }
    void record_world(ID3D12GraphicsCommandList*, uint32_t, uint32_t) override {
        for (auto* p : visible_)
            p->mesh->record_prepared(scene_, p->draws, true);
    }
    void record(ID3D12GraphicsCommandList* commands, std::uint32_t width,
                std::uint32_t height) override {
        if (hud_)
            hud_->record(commands, width, height);
        if (menu_)
            menu_->record(commands, width, height);
    }
    void report_samples(std::ostream& out) const {
        for (auto* page : visible_) {
            out << ",";
            Quoted(out, page->name);
            out << ":";
            report_materials(out, page->materials);
        }
    }
    void report(std::ostream& out) const {
        std::size_t draws = 0, textures = 0, refusals = 0;
        size_t placed = 0, unmatched = 0, limited = 0, paired = 0;
        Refusals reasons = shape_issues_;
        for (const auto& issue : shape_issues_)
            refusals += issue.second;
        std::array<size_t, 4> count{};
        for (auto* p : visible_) {
            for (size_t i = 0; i < count.size(); ++i)
                count[i] += p->contacts.count(world::Source(i));
            placed += p->placed;
            paired += p->paired;
            unmatched += p->unmatched;
            limited += p->limited;
            draws += p->draws.size();
            textures += p->textures;
            for (const auto& [reason, n] : p->issues) {
                reasons[reason] += n;
                refusals += n;
            }
        }
        out << ",\"stream\":{\"terrain_step\":" << options_.step
            << ",\"shapes_sector_road_spot_pmi\":[" << count[0] << ","
            << count[1] << "," << count[2] << "," << count[3] << "]"
            << ",\"scenery_placed_unmatched_limited\":[" << placed << ","
            << unmatched << "," << limited << "]"
            << ",\"scenery_pairs\":" << paired;
        out << ",\"loaded\":" << loaded_ << ",\"evicted\":" << evicted_
            << ",\"crossings\":" << crossings_ << ",\"absent\":" << absent_
            << ",\"visible\":" << visible_.size() << ",\"peak_slots\":" << peak_
            << ",\"peak_payload_bytes\":" << peak_bytes_
            << ",\"waits\":" << waits_ << ",\"max_wait_ms\":" << max_wait_ms_
            << ",\"draws\":" << draws << ",\"textures\":" << textures
            << ",\"refusals\":" << refusals << ",\"resource_issues\":{";
        bool comma = false;
        for (const auto& [reason, n] : reasons) {
            if (comma)
                out << ",";
            Quoted(out, reason);
            out << ":" << n;
            comma = true;
        }
        out << "}}";
    }
};
} // namespace tdur::client
