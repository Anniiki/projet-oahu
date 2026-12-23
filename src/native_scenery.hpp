#pragma once
#include "native_zone_scene.hpp"
#include "tdur/assets/static_shapes.hpp"

namespace tdur::client {

inline const char* material_miss(world::ZoneDraw::Miss miss) {
    constexpr std::array reasons{"unexpected",
                                 "missing library",
                                 "unknown material",
                                 "missing UV",
                                 "stage plan unavailable",
                                 "suppressed stage",
                                 "texture key not found",
                                 "no active layer",
                                 "texture budget",
                                 "no instance bank",
                                 "sentinel material slot",
                                 "slot outside instance bank"};
    return reasons.at(size_t(miss));
}

// Match only the exterior scene of this spot. Interior, animations and
// separate door banks need their own frames.
inline bool
draw_spot(ZoneLoad& load, const assets::SpotFrame& spot,
          const std::shared_ptr<const assets::BankArchive>& archive,
          const std::shared_ptr<const assets::BankArchive>& sector,
          const std::shared_ptr<const assets::BankArchive>& common) {
    auto refuse = [&](std::string reason) {
        ++load.refusals["spot " + spot.bank + ": " + reason];
        return false;
    };
    // The second ECD_15A archive retains the first bank's internal stem.
    auto nameKey = Lower(spot.bank);
    if (nameKey == "ecd_15a2")
        nameKey = "ecd_15a";
    const auto prefix = nameKey + "_sc_" + nameKey + "_";
    std::string stem;
    for (const auto& entry : archive->entries()) {
        const auto name = Lower(entry.name);
        if (name.starts_with(prefix) && name.ends_with(".3dd")) {
            if (!stem.empty())
                return refuse("ambiguous exterior");
            stem = name.substr(0, name.size() - 4);
        }
    }
    if (stem.empty())
        return refuse("missing exterior");
    auto raw = Member(*archive, stem + ".3dd");
    auto geom = Member(*archive, stem + ".3dg");
    auto mat = Member(*archive, stem + ".2dm");
    if (!raw || !geom || !mat)
        return refuse("incomplete exterior");
    auto scene = assets::Scene3DD::parse(*raw, {.allow_spot_roots = true});
    if (!scene)
        return refuse(scene.error().detail);
    std::vector<assets::SceneMeshSelection> picks;
    for (size_t i = 0; i < scene->nodes().size(); ++i)
        if (!scene->nodes()[i].object_entries.empty())
            picks.push_back({i, 0});
    if (picks.empty())
        return refuse("no exterior geometry");
    auto extra = load.resources(common);
    const auto& local = load.resources(sector);
    extra.insert(extra.end(), local.begin(), local.end());
    const auto& own = load.resources(archive);
    const auto materials =
        LoadMaterials(load.refusals, mat, extra, own, {.spot_exterior = true});
    if (!materials.library || !materials.bindings)
        return refuse("no material table");
    const auto& [x, y, z, o] = spot.frame;
    const assets::Scene3DDMatrix pose{x[0], x[1], x[2], 0, y[0], y[1], y[2], 0,
                                      z[0], z[1], z[2], 0, o[0], o[1], o[2], 1};
    const auto added =
        load.zone.add_scene(*scene, *geom, picks, pose, &*materials.library,
                            &*materials.bindings, "spot " + spot.bank);
    if (!added)
        return refuse(added.error());
    return load.zone.parts().back().triangles != 0 || refuse("empty mesh");
}

// The dictionary lives on the streaming side. Only the primitives actually
// placed on a page occupy its upload buffers. Keep each PMI frame local.
class Scenery {
    using Detail = d3d12::MeshDraw::Detail;
    struct Batch {
        std::optional<size_t> member;
        d3d12::MeshSampler sampler;
        Detail detail{};
        std::string_view refusal{};
        bool operator==(const Batch&) const = default;
    };
    struct Part {
        assets::SceneMeshPrimitive primitive;
        Batch batch;
        bool simple;
    };
    struct Model {
        assets::Placement axes;
        std::vector<Part> parts;
        size_t vertices{}, indices{};
        bool preferDetailed{};
    };
    std::shared_ptr<const assets::BankArchive> bank_;
    std::map<size_t, assets::Texture2DBKey> keys_;
    std::map<assets::ShapeKey, Model> models_, simple_;
    assets::SceneMesh mesh_, fallback_;

    static Batch resolve(const Material& mat, const assets::Scene3DD& scene,
                         const assets::SceneMeshInstance& instance,
                         const assets::SceneMeshPrimitive& prim) {
        auto miss = [](std::string_view reason) {
            Batch absent{};
            absent.refusal = reason;
            return absent;
        };
        if (!prim.has_texcoords)
            return miss(prim.has_diffuse ? "vertex colour (no UV)"
                                         : "missing UV");
        if (!mat.library || !mat.bindings)
            return miss("missing material table");
        auto bound = mat.library->bind_primitive(
            scene, instance.source_material_bank_index,
            prim.opaque_binding_word);
        if (!bound)
            return miss("unknown primitive binding");
        auto plan = mat.bindings->plan(bound->material_index);
        if (!plan || plan->suppressed)
            return miss(plan ? "suppressed" : "no stage plan");
        bool missing = false;
        for (size_t i = 0; i < plan->stage_count; ++i) {
            const auto& stage = plan->stages[i];
            missing |=
                stage.action == assets::MaterialTextureAction::require_fallback;
            if (stage.action == assets::MaterialTextureAction::bind_cached &&
                stage.texture_token)
                return {size_t(*stage.texture_token), Sampler(stage.sampler)};
        }
        return miss(missing ? "unresolved texture key" : "no active layer");
    }

  public:
    void load(std::shared_ptr<const assets::BankArchive> bank,
              const assets::Scene3DD& scene, Refusals& errors) {
        auto source = Member(*bank, "Library.3DG");
        if (!source) {
            ++errors["missing scenery geometry"];
            return;
        }
        std::vector<assets::SceneMeshSelection> picks, low;
        for (size_t i = 0; i < scene.nodes().size(); ++i) {
            const auto& entries = scene.nodes()[i].object_entries;
            // Host policy for dense vegetation, no assumed native LOD order.
            if (!entries.empty()) {
                const auto pick = entries.size() >= 3 ? 1u : 0u;
                picks.push_back({i, pick});
                if (pick != entries.size() - 1)
                    low.push_back({i, entries.size() - 1});
            }
        }
        auto linked = assets::SceneMesh::build_selected(scene, *source, picks);
        if (!linked) {
            ++errors["scenery: " + linked.error().detail];
            return;
        }
        bank_ = std::move(bank);
        mesh_ = std::move(*linked);
        if (!low.empty()) {
            auto simple =
                assets::SceneMesh::build_selected(scene, *source, low);
            if (simple)
                fallback_ = std::move(*simple);
            else
                ++errors["scenery fallback: " + simple.error().detail];
        }
        std::vector<assets::MaterialTextureResource> textures;
        for (size_t i = 0; i < bank_->entries().size(); ++i) {
            if (!Lower(bank_->entries()[i].name).ends_with(".2db"))
                continue;
            auto bytes = bank_->stored_bytes(i);
            if (!bytes)
                continue;
            auto view = assets::Texture2DBView::parse(*bytes);
            if (!view || view->slice_count() != 1)
                continue;
            keys_[i] = view->resource_key();
            textures.push_back({keys_[i], i});
        }
        const auto mat =
            LoadMaterials(errors, Member(*bank_, "Library.2DM"), {}, textures);
        for (const auto* mesh : {&mesh_, &fallback_})
            for (const auto& instance : mesh->instances()) {
                const auto& node = scene.nodes()[instance.source_node_index];
                auto& table = mesh == &fallback_ ? simple_ : models_;
                auto [it, inserted] = table.try_emplace(node.instance_key);
                if (!inserted) {
                    ++errors["duplicate library key"];
                    continue;
                }
                auto& model = it->second;
                // V_BAN's last entry is a two-triangle atlas proxy.
                // Keep the trunk even when there is no room for a pair.
                model.preferDetailed = KeyName(node.instance_key) == "V_BAN";
                const auto& m = instance.composed_transform;
                model.axes = {{m[0], m[1], m[2]},
                              {m[4], m[5], m[6]},
                              {m[8], m[9], m[10]},
                              {}};
                const auto& group = mesh->groups()[instance.group_index];
                for (const auto& p : group.primitives) {
                    if (!p.index_count)
                        continue;
                    model.parts.push_back({p, resolve(mat, scene, instance, p),
                                           mesh == &fallback_});
                    model.vertices += p.vertex_count;
                    model.indices += p.index_count;
                }
            }
    }
    class Page {
        struct Item {
            const Part* part;
            assets::Placement frame;
        };
        struct Group {
            Batch batch;
            std::vector<Item> items;
        };
        std::vector<Group> groups_;
        struct Selection {
            const Model* base;
            const Model* other;
            assets::Placement frame;
        };
        std::vector<Selection> selected_;
        size_t vertices_{}, indices_{};
        void emit(const Model& model, const assets::Placement& f,
                  Detail detail) {
            const assets::Placement axes{f.vector(model.axes.x),
                                         f.vector(model.axes.y),
                                         f.vector(model.axes.z), f.origin};
            for (const auto& part : model.parts) {
                auto key = part.batch;
                key.detail = detail;
                auto group = std::ranges::find(groups_, key, &Group::batch);
                if (group == groups_.end()) {
                    groups_.push_back({key, {}});
                    group = groups_.end() - 1;
                }
                group->items.push_back({&part, axes});
            }
        }

      public:
        size_t placed{}, unmatched{}, limited{}, paired{};
        bool place(const Scenery& library, const assets::PlacedItem& item) {
            auto found = library.models_.find(item.key);
            if (found == library.models_.end() || found->second.parts.empty()) {
                ++unmatched;
                return false;
            }
            const auto& detail = found->second;
            auto alt = library.simple_.find(item.key);
            const bool fits = vertices_ + detail.vertices <= 500000 &&
                              indices_ + detail.indices <= 1800000;
            const bool simplify = (!detail.preferDetailed || !fits) &&
                                  alt != library.simple_.end() &&
                                  !alt->second.parts.empty() &&
                                  alt->second.vertices < detail.vertices &&
                                  (detail.vertices > 340 ||
                                   vertices_ + detail.vertices > 375000 ||
                                   indices_ + detail.indices > 1350000);
            const auto& model = simplify ? alt->second : detail;
            if (vertices_ + model.vertices > 500000 ||
                indices_ + model.indices > 1800000) {
                ++limited;
                return false;
            }
            vertices_ += model.vertices;
            indices_ += model.indices;
            const Model* other = nullptr;
            if (alt != library.simple_.end() && !alt->second.parts.empty() &&
                alt->second.vertices < detail.vertices) {
                other = simplify ? &detail : &alt->second;
            }
            selected_.push_back({&model, other, item.frame});
            ++placed;
            return true;
        }
        std::vector<d3d12::MeshDraw>
        append(const Scenery& library, std::vector<d3d12::MeshVertex>& vertices,
               std::vector<uint32_t>& indices,
               std::vector<world::ZoneTexture>& textures, Refusals& errors) {
            // Reserve the entire original coverage before adding a second
            // representation. Prefer objects whose detailed model was lost.
            for (bool upgrade : {true, false})
                for (const auto& s : selected_) {
                    if (upgrade !=
                        (s.other && s.base->vertices < s.other->vertices))
                        continue;
                    if (s.other && vertices_ + s.other->vertices <= 500000 &&
                        indices_ + s.other->indices <= 1800000) {
                        ++paired;
                        vertices_ += s.other->vertices;
                        indices_ += s.other->indices;
                        emit(*s.base, s.frame,
                             upgrade ? Detail::distant : Detail::close);
                        emit(*s.other, s.frame,
                             upgrade ? Detail::close : Detail::distant);
                    } else {
                        emit(*s.base, s.frame, Detail::single);
                    }
                }
            std::vector<d3d12::MeshDraw> result;
            vertices.reserve(vertices.size() + vertices_);
            indices.reserve(indices.size() + indices_);
            for (const auto& group : groups_) {
                d3d12::MeshDraw draw{uint32_t(indices.size()), 0};
                draw.surface = d3d12::MeshSurface::foliage;
                draw.detail = group.batch.detail;
                if (auto id = group.batch.member) {
                    auto it =
                        std::ranges::find_if(textures, [&](const auto& t) {
                            return t.bank == library.bank_ && t.member == *id;
                        });
                    if (it != textures.end())
                        draw.texture_index = uint32_t(it - textures.begin());
                    else if (textures.size() < d3d12::MeshViewer::MaxTextures) {
                        draw.texture_index = uint32_t(textures.size());
                        textures.push_back(
                            {library.bank_, *id, library.keys_.at(*id)});
                    } else
                        errors["scenery texture budget"] +=
                            uint32_t(group.items.size());
                    draw.sampler = group.batch.sampler;
                }
                if (!group.batch.member)
                    errors["scenery: " + std::string(group.batch.refusal)] +=
                        uint32_t(group.items.size());
                const std::array<float, 4> color =
                    draw.texture_index ? std::array{1.f, 1.f, 1.f, 1.f}
                                       : std::array{.38f, .46f, .28f, 1.f};
                for (auto& item : group.items) {
                    auto& p = item.part->primitive;
                    const auto base = uint32_t(vertices.size());
                    const auto& mesh =
                        item.part->simple ? library.fallback_ : library.mesh_;
                    for (auto& v : mesh.vertices().subspan(p.first_vertex,
                                                           p.vertex_count)) {
                        auto tint = color;
                        if (p.has_diffuse)
                            for (unsigned k = 0; k < 3; ++k)
                                tint[k] =
                                    float((v.diffuse >> (16 - k * 8)) & 255U) /
                                    255.f;
                        vertices.push_back({item.frame.point(v.position), tint,
                                            v.texcoord, item.frame.origin});
                    }
                    for (auto index :
                         mesh.indices().subspan(p.first_index, p.index_count))
                        indices.push_back(base + (index - p.first_vertex));
                }
                draw.index_count = uint32_t(indices.size()) - draw.first_index;
                result.push_back(draw);
            }
            return result;
        }
    };
};
} // namespace tdur::client
