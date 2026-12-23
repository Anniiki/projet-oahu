#include "tdur/ui/vmf_static_scene.hpp"

#include "vmf_property_math.hpp"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <limits>
#include <map>

namespace tdur::ui {
namespace {

using assets::VmfDisplayEventKind;
using assets::VmfFillKind;

constexpr std::uint32_t SpriteType = 39;
constexpr std::uint32_t ShapeType = 2;
constexpr std::uint32_t TextType = 37;
constexpr float Gutter = 40.0f; // twips: SWF edit-text border (declared)
constexpr float EmUnits = 1024.0f;
constexpr int MaxDepth = 64;

std::string Lower(std::string_view s) {
    std::string out(s);
    for (auto& c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

float F(const VmfTransform& t, std::size_t i) {
    return std::bit_cast<float>(t.matrix_bits[i]);
}

struct Entry {
    std::uint16_t character{};
    VmfTransform local;
    std::string name;
    bool mask{};
};

struct Builder {
    const assets::VmfMovie& movie;
    const assets::VmfDisplayData& display;
    const assets::VmfVisuals& visuals;
    const VmfSceneRequest& request;
    const VmfStaticScene& scene_api;
    VmfScene out;
    std::map<std::uint32_t, std::size_t> sprite_by_id;
    std::optional<VmfSceneError> error;

    template <class T>
    const T* Lookup(const std::vector<std::pair<std::string, T>>& items,
                    const std::string& path) const {
        for (const auto& [key, value] : items)
            if (key == path)
                return &value;
        return nullptr;
    }

    void Fail(std::string detail) {
        if (!error)
            error = VmfSceneError{std::move(detail)};
    }

    std::optional<std::uint16_t> Frame(std::size_t sprite,
                                       const VmfFrameChoice& choice) {
        const auto count = movie.sprites()[sprite].frame_count;
        if (!choice.label.empty()) {
            const auto frame = scene_api.label_frame(sprite, choice.label);
            if (!frame)
                Fail("frame label not found: " + choice.label);
            return frame;
        }
        const std::uint16_t index = choice.index.value_or(0);
        if (index >= count) {
            Fail("frame index outside the sprite");
            return std::nullopt;
        }
        return index;
    }

    // Replays the sprite's place/remove events up to and including frame.
    std::optional<std::map<std::uint16_t, Entry>> List(std::size_t sprite,
                                                       std::uint16_t frame) {
        std::map<std::uint16_t, Entry> list;
        const auto& s = movie.sprites()[sprite];
        for (std::size_t f = 0; f <= frame; ++f) {
            const auto events = display.events_for_frame(s.first_frame + f);
            if (!events) {
                Fail("display events unavailable for a frame");
                return std::nullopt;
            }
            for (const auto& event : *events) {
                if (event.kind == VmfDisplayEventKind::remove) {
                    list.erase(display.removals()[event.item_index].depth);
                    continue;
                }
                const auto& p = display.placements()[event.item_index];
                const bool move = (p.flags & 1u) != 0;
                auto found = list.find(p.depth);
                if (move && found == list.end()) {
                    Fail("placement modifies an empty depth");
                    return std::nullopt;
                }
                if (!move && !p.character_id) {
                    Fail("new placement without a character");
                    return std::nullopt;
                }
                Entry entry = move ? found->second : Entry{};
                if (p.character_id)
                    entry.character = *p.character_id;
                if (p.matrix_bits)
                    entry.local.matrix_bits = *p.matrix_bits;
                if (p.color_words)
                    entry.local.color_words = *p.color_words;
                if (p.flags & 0x20u)
                    entry.name = p.name;
                if (p.clip_depth)
                    entry.mask = true;
                list[p.depth] = std::move(entry);
            }
        }
        return list;
    }

    std::array<float, 2> Map(const VmfTransform& t, float x, float y) const {
        const float sx = F(t, 0) * x + F(t, 3) * y + F(t, 4);
        const float sy = F(t, 2) * x + F(t, 1) * y + F(t, 5);
        return request.map ? request.map(sx, sy) : std::array<float, 2>{sx, sy};
    }

    // Colour transform words: multiply /256, add /255 (8.8, signed16).
    static std::array<float, 4> Mul(const VmfTransform& t) {
        std::array<float, 4> m{};
        for (std::size_t i = 0; i < 4; ++i)
            m[i] = float(std::int16_t(t.color_words[i])) / 256.0f;
        return m;
    }
    static std::array<float, 4> Add(const VmfTransform& t) {
        std::array<float, 4> a{};
        for (std::size_t i = 0; i < 4; ++i)
            a[i] = float(std::int16_t(t.color_words[4 + i])) / 255.0f;
        return a;
    }

    void Grow(VmfSceneInstance& instance, float x, float y) {
        if (!instance.drew) {
            instance.bounds = {x, y, x, y};
            instance.drew = true;
            return;
        }
        instance.bounds[0] = std::min(instance.bounds[0], x);
        instance.bounds[1] = std::min(instance.bounds[1], y);
        instance.bounds[2] = std::max(instance.bounds[2], x);
        instance.bounds[3] = std::max(instance.bounds[3], y);
    }

    void Batch(VmfSceneBatch batch, std::uint32_t first) {
        batch.first_vertex = first;
        batch.vertex_count = std::uint32_t(out.vertices.size()) - first;
        if (batch.vertex_count == 0)
            return;
        auto& b = out.batches;
        if (!b.empty() && b.back().texture == batch.texture &&
            b.back().image_id == batch.image_id &&
            b.back().substitute == batch.substitute &&
            b.back().clamp == batch.clamp && b.back().point == batch.point &&
            b.back().luminance_alpha == batch.luminance_alpha &&
            b.back().first_vertex + b.back().vertex_count == first) {
            b.back().vertex_count += batch.vertex_count;
            return;
        }
        b.push_back(std::move(batch));
    }

    void Shape(const assets::VmfShape& shape, const VmfTransform& t,
               const std::string* substitute, VmfSceneInstance& instance,
               bool emit) {
        for (const auto& group : shape.groups) {
            const auto& fill = shape.fills[group.fill_index - 1];
            VmfSceneBatch batch;
            std::array<float, 4> mul = Mul(t), add = Add(t);
            float iw = 1, ih = 1;
            std::array<float, 6> inverse{};
            if (fill.kind == VmfFillKind::solid) {
                for (std::size_t i = 0; i < 4; ++i) {
                    const float c = float(fill.rgba[i]) / 255.0f;
                    mul[i] = std::clamp(c * mul[i] + add[i], 0.0f, 1.0f);
                }
                add = {0, 0, 0, 0};
            } else {
                const auto* image = visuals.image(fill.bitmap_id);
                if (!image || !image->width || !image->height) {
                    ++out.placeholder_fills;
                    continue;
                }
                iw = float(image->width);
                ih = float(image->height);
                // Inverse of x = a*u + c*v + tx, y = b*u + d*v + ty.
                const float a = fill.matrix[0], d = fill.matrix[1];
                const float b = fill.matrix[2], c = fill.matrix[3];
                const float det = a * d - b * c;
                if (!(std::abs(det) > 0.0f) || !std::isfinite(det)) {
                    Fail("bitmap fill matrix is singular");
                    return;
                }
                inverse = {d / det, -c / det,       -b / det,
                           a / det, fill.matrix[4], fill.matrix[5]};
                batch.texture = substitute ? VmfSceneTexture::substitute
                                           : VmfSceneTexture::film_image;
                batch.image_id = fill.bitmap_id;
                if (substitute)
                    batch.substitute = *substitute;
                batch.clamp = fill.raw_type == 0x41 || fill.raw_type == 0x43;
                batch.point = fill.raw_type == 0x42 || fill.raw_type == 0x43;
            }
            const auto first = std::uint32_t(out.vertices.size());
            for (const auto& v : group.vertices) {
                const float x = v.x, y = v.y;
                const auto p = Map(t, x, y);
                Grow(instance, p[0], p[1]);
                if (!emit)
                    continue;
                VmfSceneVertex vertex;
                vertex.x = p[0];
                vertex.y = p[1];
                if (fill.kind == VmfFillKind::bitmap) {
                    const float dx = x - inverse[4], dy = y - inverse[5];
                    vertex.u = (inverse[0] * dx + inverse[1] * dy) / iw;
                    vertex.v = (inverse[2] * dx + inverse[3] * dy) / ih;
                }
                vertex.multiply = mul;
                vertex.add = add;
                out.vertices.push_back(vertex);
            }
            if (emit)
                Batch(std::move(batch), first);
        }
    }

    // Line groups (tag 9): one quad per segment, the stored width centred
    // on the segment, no joins or caps (declared).
    void Lines(const assets::VmfShape& shape, const VmfTransform& t,
               VmfSceneInstance& instance, bool emit) {
        for (const auto& line : shape.lines) {
            std::array<float, 4> mul = Mul(t), add = Add(t);
            for (std::size_t i = 0; i < 4; ++i) {
                const float c = float(line.rgba[i]) / 255.0f;
                mul[i] = std::clamp(c * mul[i] + add[i], 0.0f, 1.0f);
            }
            const auto first = std::uint32_t(out.vertices.size());
            const float half = float(line.width) / 2.0f;
            for (std::size_t i = 0; i + 1 < line.points.size(); ++i) {
                const float x0 = line.points[i].x, y0 = line.points[i].y;
                const float x1 = line.points[i + 1].x;
                const float y1 = line.points[i + 1].y;
                const float dx = x1 - x0, dy = y1 - y0;
                const float length = std::sqrt(dx * dx + dy * dy);
                if (!(length > 0.0f))
                    continue;
                const float nx = -dy / length * half, ny = dx / length * half;
                const std::array<std::array<float, 2>, 4> c{
                    {{x0 + nx, y0 + ny},
                     {x1 + nx, y1 + ny},
                     {x1 - nx, y1 - ny},
                     {x0 - nx, y0 - ny}}};
                constexpr std::array<int, 6> order{0, 1, 2, 0, 2, 3};
                for (const int k : order) {
                    const auto p = Map(t, c[k][0], c[k][1]);
                    Grow(instance, p[0], p[1]);
                    if (!emit)
                        continue;
                    VmfSceneVertex vertex;
                    vertex.x = p[0];
                    vertex.y = p[1];
                    vertex.multiply = mul;
                    out.vertices.push_back(vertex);
                }
            }
            if (emit)
                Batch(VmfSceneBatch{}, first);
        }
    }

    void Text(const assets::VmfEditText& text, const VmfTransform& t,
              VmfSceneInstance& instance, bool emit) {
        const auto* font = visuals.font(text.font_id);
        if (!font) {
            Fail("edit text names a missing font");
            return;
        }
        std::string value;
        if (const auto* given = Lookup(request.texts, Lower(text.variable)))
            value = *given;
        else
            value = text.initial;
        const float scale = float(text.height) / EmUnits;
        float pen = text.bounds.x_min + Gutter;
        const float baseline =
            text.bounds.y_min + Gutter + float(font->ascent) * scale;
        std::array<float, 4> mul = Mul(t), add = Add(t);
        for (std::size_t i = 0; i < 4; ++i) {
            const float c = float(text.rgba[i]) / 255.0f;
            mul[i] = std::clamp(c * mul[i] + add[i], 0.0f, 1.0f);
        }
        const auto first = std::uint32_t(out.vertices.size());
        for (const char c : value) {
            const auto* glyph =
                assets::vmf_ascii_glyph(*font, static_cast<unsigned char>(c));
            if (!glyph) {
                ++out.missing_glyphs;
                continue;
            }
            const float x0 = pen + glyph->first.x * scale;
            const float y0 = baseline + glyph->first.y * scale;
            const float x1 = pen + glyph->second.x * scale;
            const float y1 = baseline + glyph->second.y * scale;
            const std::array<std::array<float, 4>, 4> corners{{
                {x0, y0, glyph->first.u, glyph->first.v},
                {x1, y0, glyph->second.u, glyph->first.v},
                {x1, y1, glyph->second.u, glyph->second.v},
                {x0, y1, glyph->first.u, glyph->second.v},
            }};
            constexpr std::array<int, 6> order{0, 1, 2, 0, 2, 3};
            for (const int k : order) {
                const auto p = Map(t, corners[k][0], corners[k][1]);
                Grow(instance, p[0], p[1]);
                if (!emit)
                    continue;
                VmfSceneVertex vertex;
                vertex.x = p[0];
                vertex.y = p[1];
                vertex.u = corners[k][2];
                vertex.v = corners[k][3];
                vertex.multiply = mul;
                vertex.add = {0, 0, 0, 0};
                out.vertices.push_back(vertex);
            }
            pen += float(glyph->advance) * scale;
        }
        if (emit) {
            VmfSceneBatch batch;
            batch.texture = VmfSceneTexture::film_image;
            batch.image_id = font->atlas_image_id;
            batch.clamp = true;
            batch.luminance_alpha = true;
            Batch(std::move(batch), first);
        }
    }

    void HostQuad(const VmfHostQuad& quad, std::size_t instance_index,
                  bool emit) {
        const auto& instance = out.instances[instance_index];
        if (!instance.drew || !emit)
            return;
        const auto b = instance.bounds;
        std::array<float, 4> mul{1, 1, 1, 1};
        const auto& alpha_path = quad.alpha_path;
        for (const auto& other : out.instances)
            if (!alpha_path.empty() && other.path == alpha_path)
                mul[3] = std::clamp(Mul(other.composed)[3], 0.0f, 1.0f);
        const auto first = std::uint32_t(out.vertices.size());
        const std::array<std::array<float, 4>, 4> corners{{
            {b[0], b[1], 0, 0},
            {b[2], b[1], quad.u_max, 0},
            {b[2], b[3], quad.u_max, quad.v_max},
            {b[0], b[3], 0, quad.v_max},
        }};
        constexpr std::array<int, 6> order{0, 1, 2, 0, 2, 3};
        for (const int k : order) {
            VmfSceneVertex vertex;
            vertex.x = corners[k][0];
            vertex.y = corners[k][1];
            vertex.u = corners[k][2];
            vertex.v = corners[k][3];
            vertex.multiply = mul;
            out.vertices.push_back(vertex);
        }
        VmfSceneBatch batch;
        batch.texture = VmfSceneTexture::substitute;
        batch.substitute = quad.texture;
        batch.clamp = true;
        Batch(std::move(batch), first);
    }

    void Instance(std::uint16_t character, const std::string& path,
                  const VmfTransform& composed, const std::string* substitute,
                  bool emit, int level) {
        if (level > MaxDepth) {
            Fail("sprite nesting deeper than the limit");
            return;
        }
        const auto record = movie.definition(character);
        if (!record) {
            Fail("placement names a missing character");
            return;
        }
        const auto type = movie.records()[*record].type;
        const auto index = out.instances.size();
        out.instances.push_back(
            {path, character, type, 0, composed, {}, false});
        const bool hidden = std::ranges::any_of(
            request.hidden, [&](const std::string& h) { return h == path; });
        if (hidden)
            emit = false;
        const VmfHostQuad* host = nullptr;
        for (const auto& quad : request.host_quads)
            if (quad.path == path)
                host = &quad;
        const auto& sub = request.subtree;
        const bool emit_here =
            emit && !host &&
            (sub.empty() || path == sub || path.starts_with(sub + "/"));
        if (const auto* s = Lookup(request.substitutions, path))
            substitute = s;
        if (type == ShapeType) {
            const auto* shape = visuals.shape(character);
            if (!shape) {
                Fail("shape not decoded");
                return;
            }
            Shape(*shape, composed, substitute, out.instances[index],
                  emit_here);
            Lines(*shape, composed, out.instances[index], emit_here);
        } else if (type == TextType) {
            const auto* text = visuals.text(character);
            if (!text) {
                Fail("edit text not decoded");
                return;
            }
            Text(*text, composed, out.instances[index], emit_here);
        } else if (type == SpriteType) {
            const auto found = sprite_by_id.find(character);
            if (found == sprite_by_id.end()) {
                Fail("sprite character without a sprite");
                return;
            }
            Sprite(found->second, path, composed, substitute, emit && !host,
                   level + 1, index);
        }
        // Other definitions (buttons, sounds, morphs) are not drawn here.
        if (host)
            HostQuad(*host, index, emit);
    }

    void Sprite(std::size_t sprite, const std::string& path,
                const VmfTransform& composed, const std::string* substitute,
                bool emit, int level, std::optional<std::size_t> owner) {
        VmfFrameChoice choice;
        if (const auto* c = Lookup(request.frames, path))
            choice = *c;
        else if (path.empty())
            choice = request.root_frame;
        const auto frame = Frame(sprite, choice);
        if (!frame)
            return;
        if (owner)
            out.instances[*owner].frame = *frame;
        const auto list = List(sprite, *frame);
        if (!list)
            return;
        for (const auto& [depth, entry] : *list) {
            if (entry.mask) {
                ++out.masks_ignored;
                continue;
            }
            const std::string child =
                path + "/" +
                Lower(entry.name.empty() ? "#" + std::to_string(depth)
                                         : entry.name);
            // Outside the requested subtree and not one of its ancestors:
            // nothing below can be drawn, the branch is not walked.
            const auto& sub = request.subtree;
            if (!sub.empty() && child != sub && !child.starts_with(sub + "/") &&
                !sub.starts_with(child + "/"))
                continue;
            VmfTransform local = entry.local;
            if (const auto* r = Lookup(request.rotations, child))
                detail::set_vmf_property_rotation(local, *r);
            if (const auto* p = Lookup(request.positions, child)) {
                local.matrix_bits[4] = std::bit_cast<std::uint32_t>((*p)[0]);
                local.matrix_bits[5] = std::bit_cast<std::uint32_t>((*p)[1]);
            }
            const auto c = compose_vmf_transform(composed, local);
            Instance(entry.character, child, c, substitute, emit, level);
            if (error)
                return;
        }
        if (owner) {
            auto& self = out.instances[*owner];
            for (std::size_t i = *owner + 1; i < out.instances.size(); ++i) {
                const auto& other = out.instances[i];
                if (!other.drew || !other.path.starts_with(self.path + "/"))
                    continue;
                Grow(self, other.bounds[0], other.bounds[1]);
                Grow(self, other.bounds[2], other.bounds[3]);
            }
        }
    }
};

} // namespace

VmfStaticScene::VmfStaticScene(const assets::VmfMovie& movie,
                               const assets::VmfDisplayData& display,
                               const assets::VmfVisuals& visuals)
    : movie_(movie), display_(display), visuals_(visuals) {}

std::optional<std::uint16_t>
VmfStaticScene::label_frame(std::size_t sprite_index,
                            std::string_view label) const {
    for (const auto& l : movie_.labels()) {
        if (l.parent_sprite_index != sprite_index)
            continue;
        const auto bytes = movie_.bytes(l.text);
        if (!bytes)
            continue;
        std::string text;
        for (const auto b : *bytes) {
            if (b == std::byte{})
                break;
            text.push_back(static_cast<char>(b));
        }
        if (text == label)
            return l.frame_index;
    }
    return std::nullopt;
}

std::expected<VmfScene, VmfSceneError>
VmfStaticScene::evaluate(const VmfSceneRequest& request) const {
    // Paths compare without case: every key is lowered once here.
    VmfSceneRequest lowered = request;
    for (auto& item : lowered.frames)
        item.first = Lower(item.first);
    for (auto& item : lowered.rotations)
        item.first = Lower(item.first);
    for (auto& item : lowered.positions)
        item.first = Lower(item.first);
    for (auto& item : lowered.texts)
        item.first = Lower(item.first);
    for (auto& item : lowered.substitutions)
        item.first = Lower(item.first);
    for (auto& quad : lowered.host_quads) {
        quad.path = Lower(quad.path);
        quad.alpha_path = Lower(quad.alpha_path);
    }
    for (auto& hidden : lowered.hidden)
        hidden = Lower(hidden);
    lowered.subtree = Lower(lowered.subtree);
    Builder builder{movie_, display_, visuals_, lowered, *this, {}, {}, {}};
    std::optional<std::size_t> root;
    for (std::size_t i = 0; i < movie_.sprites().size(); ++i) {
        builder.sprite_by_id[movie_.sprites()[i].character_id] = i;
        if (movie_.sprites()[i].character_id == 0)
            root = i;
    }
    if (!root)
        return std::unexpected(VmfSceneError{"film without a root sprite"});
    VmfTransform identity;
    builder.Sprite(*root, "", identity, nullptr, true, 0, std::nullopt);
    if (builder.error)
        return std::unexpected(*builder.error);
    return std::move(builder.out);
}

} // namespace tdur::ui
