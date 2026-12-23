// Read-only HUD inspector. --corpus decodes the visual
// definitions (vmf_shapes) of every PC film of FrontEnd/<res>; --car prints
// the gauge layout evaluated by VmfStaticScene with the MngHud values of
// hud_gauges, and the minimap frame of hud.vmf. Nothing is written.
#include "tdur/assets/bank_archive.hpp"
#include "tdur/assets/vmf_display_data.hpp"
#include "tdur/assets/vmf_movie.hpp"
#include "tdur/assets/vmf_shapes.hpp"
#include "tdur/ui/hud_gauges.hpp"
#include "tdur/ui/vmf_static_scene.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using namespace tdur;

namespace {

std::string Lower(std::string s) {
    for (auto& c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

void Quoted(std::ostream& out, std::string_view text) {
    out << '"';
    for (const char c : text) {
        if (c == '"' || c == '\\')
            out << '\\' << c;
        else if (static_cast<unsigned char>(c) < 0x20 ||
                 static_cast<unsigned char>(c) > 0x7e)
            out << "\\u00" << std::hex << std::setw(2) << std::setfill('0')
                << unsigned(static_cast<unsigned char>(c)) << std::dec
                << std::setfill(' ');
        else
            out << c;
    }
    out << '"';
}

std::optional<std::span<const std::byte>>
Member(const assets::BankArchive& bank, std::string_view name) {
    for (std::size_t i = 0; i < bank.entries().size(); ++i)
        if (Lower(bank.entries()[i].name) == Lower(std::string(name))) {
            const auto bytes = bank.stored_bytes(i);
            if (bytes)
                return *bytes;
        }
    return std::nullopt;
}

struct Film {
    std::unique_ptr<assets::VmfMovie> movie;
    std::unique_ptr<assets::VmfDisplayData> display;
    std::unique_ptr<assets::VmfVisuals> visuals;
    std::string error;
};

Film Open(std::span<const std::byte> bytes) {
    Film film;
    auto movie = assets::VmfMovie::parse(bytes, assets::VmfProfile::pc_2_8);
    if (!movie) {
        film.error = "movie: " + std::string(movie.error().detail);
        return film;
    }
    film.movie = std::make_unique<assets::VmfMovie>(std::move(*movie));
    auto display = assets::VmfDisplayData::decode(*film.movie);
    if (!display) {
        film.error = "placements: " + std::string(display.error().detail);
        return film;
    }
    film.display =
        std::make_unique<assets::VmfDisplayData>(std::move(*display));
    auto visuals = assets::VmfVisuals::decode(*film.movie);
    if (!visuals) {
        film.error = "visuals at " +
                     std::to_string(visuals.error().record_offset) + ": " +
                     visuals.error().detail;
        return film;
    }
    film.visuals = std::make_unique<assets::VmfVisuals>(std::move(*visuals));
    return film;
}

int Corpus(const std::filesystem::path& folder) {
    std::vector<std::filesystem::path> banks;
    for (const auto& entry : std::filesystem::directory_iterator(folder))
        if (entry.is_regular_file() &&
            Lower(entry.path().extension().string()) == ".bnk")
            banks.push_back(entry.path());
    std::ranges::sort(banks);
    std::size_t films = 0, refused = 0, shapes = 0, triangles = 0;
    std::size_t solid = 0, bitmap = 0, placeholder = 0, fonts = 0;
    std::size_t glyphs = 0, texts = 0, images = 0, groups = 0;
    std::map<std::uint32_t, std::size_t> fill_types;
    std::cout << "{\"films\":[";
    bool first = true;
    for (const auto& path : banks) {
        auto bank = assets::BankArchive::read_file(path);
        if (!bank)
            continue;
        for (std::size_t i = 0; i < bank->entries().size(); ++i) {
            const auto& name = bank->entries()[i].name;
            if (!Lower(name).ends_with(".vmf"))
                continue;
            const auto bytes = bank->stored_bytes(i);
            if (!bytes)
                continue;
            ++films;
            const auto film = Open(*bytes);
            std::cout << (first ? "" : ",") << "\n{\"bank\":";
            first = false;
            Quoted(std::cout, path.filename().string());
            std::cout << ",\"film\":";
            Quoted(std::cout, name);
            if (!film.visuals) {
                ++refused;
                std::cout << ",\"refused\":";
                Quoted(std::cout, film.error);
                std::cout << '}';
                continue;
            }
            const auto& v = *film.visuals;
            std::size_t g = 0;
            for (const auto& s : v.shapes()) {
                g += s.groups.size();
                for (const auto& f : s.fills) {
                    ++fill_types[f.raw_type];
                    if (f.kind == assets::VmfFillKind::solid)
                        ++solid;
                    else if (f.bitmap_id == 0xFFFF)
                        ++placeholder;
                    else
                        ++bitmap;
                }
            }
            std::size_t gl = 0;
            for (const auto& f : v.fonts())
                gl += f.glyphs.size();
            shapes += v.shapes().size();
            triangles += v.triangle_count();
            groups += g;
            fonts += v.fonts().size();
            glyphs += gl;
            texts += v.texts().size();
            images += v.images().size();
            std::cout << ",\"shapes\":" << v.shapes().size()
                      << ",\"groups\":" << g
                      << ",\"triangles\":" << v.triangle_count()
                      << ",\"fonts\":" << v.fonts().size()
                      << ",\"glyphs\":" << gl
                      << ",\"texts\":" << v.texts().size()
                      << ",\"images\":" << v.images().size() << '}';
        }
    }
    std::cout << "\n],\"total\":{\"films\":" << films
              << ",\"refused\":" << refused << ",\"shapes\":" << shapes
              << ",\"groups\":" << groups << ",\"triangles\":" << triangles
              << ",\"solid_fills\":" << solid << ",\"bitmap_fills\":" << bitmap
              << ",\"placeholder_fills\":" << placeholder
              << ",\"fill_types\":{";
    bool f = true;
    for (const auto& [type, count] : fill_types) {
        std::cout << (f ? "" : ",") << "\"" << type << "\":" << count;
        f = false;
    }
    std::cout << "},\"fonts\":" << fonts << ",\"glyphs\":" << glyphs
              << ",\"texts\":" << texts << ",\"images\":" << images << "}}\n";
    return refused == 0 ? 0 : 3;
}

void Layout(const char* label, const Film& film,
            const ui::VmfSceneRequest& request) {
    std::cout << ",\"" << label << "\":";
    const ui::VmfStaticScene scene(*film.movie, *film.display, *film.visuals);
    const auto result = scene.evaluate(request);
    if (!result) {
        std::cout << "{\"refused\":";
        Quoted(std::cout, result.error().detail);
        std::cout << '}';
        return;
    }
    std::set<std::uint32_t> ids;
    std::set<std::string> substitutes;
    for (const auto& b : result->batches) {
        if (b.texture != ui::VmfSceneTexture::none && b.image_id)
            ids.insert(b.image_id);
        if (b.texture == ui::VmfSceneTexture::substitute)
            substitutes.insert(b.substitute);
    }
    std::cout << "{\"vertices\":" << result->vertices.size()
              << ",\"batches\":" << result->batches.size()
              << ",\"masks_ignored\":" << result->masks_ignored
              << ",\"placeholder_fills\":" << result->placeholder_fills
              << ",\"missing_glyphs\":" << result->missing_glyphs
              << ",\"film_images\":[";
    bool first = true;
    for (const auto id : ids) {
        std::cout << (first ? "" : ",") << id;
        first = false;
    }
    std::cout << "],\"substitutes\":[";
    first = true;
    for (const auto& s : substitutes) {
        std::cout << (first ? "" : ",");
        Quoted(std::cout, s);
        first = false;
    }
    std::cout << "],\"instances\":[";
    first = true;
    std::cout << std::fixed << std::setprecision(1);
    for (const auto& i : result->instances) {
        if (!i.drew)
            continue;
        std::cout << (first ? "" : ",") << "\n{\"path\":";
        first = false;
        Quoted(std::cout, i.path);
        std::cout << ",\"character\":" << i.character_id
                  << ",\"type\":" << i.record_type << ",\"frame\":" << i.frame
                  << ",\"bounds\":[" << i.bounds[0] << ',' << i.bounds[1] << ','
                  << i.bounds[2] << ',' << i.bounds[3] << "]}";
    }
    std::cout << std::defaultfloat << "\n]}";
}

template <class T> T Number(std::string_view text) {
    T value{};
    const auto [end, error] =
        std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size())
        throw std::invalid_argument("invalid number");
    return value;
}

int Car(const std::filesystem::path& root, const std::string& res,
        const std::string& car, const ui::HudGaugeValues& values,
        std::uint32_t width, std::uint32_t height) {
    const auto folder = root / "FrontEnd" / res;
    auto gauges = assets::BankArchive::read_file(folder / "GAUGES.bnk");
    if (!gauges) {
        std::cerr << "GAUGES.bnk: " << gauges.error().detail << '\n';
        return 2;
    }
    auto bank_path = folder / "Gauges" / (car + ".bnk");
    const bool fallback = !std::filesystem::exists(bank_path);
    if (fallback)
        bank_path = folder / "Gauges" / "Hud01.bnk";
    auto car_bank = assets::BankArchive::read_file(bank_path);
    if (!car_bank) {
        std::cerr << bank_path.filename().string() << ": "
                  << car_bank.error().detail << '\n';
        return 2;
    }
    const auto ini_bytes = Member(*car_bank, "hud.ini");
    if (!ini_bytes) {
        std::cerr << "no hud.ini\n";
        return 2;
    }
    const auto ini = ui::parse_hud_ini(std::string_view(
        reinterpret_cast<const char*>(ini_bytes->data()), ini_bytes->size()));
    if (!ini) {
        std::cerr << "hud.ini: " << ini.error().detail << '\n';
        return 2;
    }
    const auto vmf = Member(*gauges, "GAUGES.vmf");
    if (!vmf)
        return 2;
    const auto film = Open(*vmf);
    if (!film.visuals) {
        std::cerr << "GAUGES.vmf: " << film.error << '\n';
        return 2;
    }
    ui::HudGaugeTexts texts;
    const auto request = ui::gauge_scene_request(*ini, values, width, height,
                                                 width > 640, &texts);
    std::cout << "{\"gauge_bank\":";
    Quoted(std::cout, bank_path.filename().string());
    std::cout << ",\"fallback\":" << (fallback ? "true" : "false")
              << ",\"style\":";
    Quoted(std::cout, ini->style);
    if (ini->exterior_rpm) {
        const auto& r = *ini->exterior_rpm;
        std::cout << ",\"exterior_rpm\":[" << r.value_min << ',' << r.value_max
                  << ',' << r.angle_min << ',' << r.angle_max << ','
                  << r.value_mid << ',' << r.angle_mid << ']';
    }
    std::cout << ",\"car_textures\":{";
    bool first = true;
    for (const char* name : {"NEEDLE.2db", "EXT_RPM.2db", "INT_RPM.2db"}) {
        std::cout << (first ? "" : ",") << '"' << name
                  << "\":" << (Member(*car_bank, name) ? "true" : "false");
        first = false;
    }
    std::cout << "},\"texts\":{\"speed\":";
    Quoted(std::cout, texts.speed);
    std::cout << ",\"gear\":";
    Quoted(std::cout, texts.gear);
    std::cout << ",\"km\":";
    Quoted(std::cout, texts.kilometres + "." + texts.tenths);
    std::cout << ",\"needle\":";
    if (texts.needle)
        std::cout << *texts.needle;
    else
        std::cout << "null";
    std::cout << "},\"size\":[" << width << ',' << height << "]";
    Layout("gauge", film, request);
    auto hud = assets::BankArchive::read_file(folder / "hud.bnk");
    if (hud) {
        if (const auto hud_vmf = Member(*hud, "hud.vmf")) {
            const auto map = Open(*hud_vmf);
            if (map.visuals)
                Layout("minimap", map,
                       ui::minimap_scene_request(width, height));
        }
    }
    std::cout << "}\n";
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    try {
        std::filesystem::path root;
        std::string res = "HiRes", car;
        bool corpus = false;
        ui::HudGaugeValues values;
        std::uint32_t width = 1280, height = 720;
        for (int i = 1; i < argc; ++i) {
            const std::string_view a = argv[i];
            const auto next = [&]() -> std::string_view {
                if (i + 1 >= argc)
                    throw std::invalid_argument("missing value");
                return argv[++i];
            };
            if (a == "--bank-root")
                root = std::string(next());
            else if (a == "--res")
                res = std::string(next());
            else if (a == "--corpus")
                corpus = true;
            else if (a == "--car")
                car = std::string(next());
            else if (a == "--rpm")
                values.engine_rpm = Number<float>(next());
            else if (a == "--speed-kmh")
                values.speed_mps = Number<float>(next()) / 3.6f;
            else if (a == "--gear")
                values.gear = Number<std::int32_t>(next());
            else if (a == "--km")
                values.odometer_km = Number<float>(next());
            else if (a == "--width")
                width = Number<std::uint32_t>(next());
            else if (a == "--height")
                height = Number<std::uint32_t>(next());
            else
                throw std::invalid_argument("unknown argument");
        }
        if (root.empty() || (!corpus && car.empty()) || !width || !height) {
            std::cerr << "Usage: tdur_inspect_hud --bank-root <Euro/Bnk> "
                         "[--res HiRes] (--corpus | --car TT_Cpe_QS [--rpm n]"
                         " [--speed-kmh n] [--gear n] [--km n] [--width n]"
                         " [--height n])\n";
            return 2;
        }
        if (corpus)
            return Corpus(root / "FrontEnd" / res);
        return Car(root, res, car, values, width, height);
    } catch (const std::exception& error) {
        std::cerr << "tdur_inspect_hud: " << error.what() << '\n';
        return 2;
    }
}
