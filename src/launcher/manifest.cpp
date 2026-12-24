#include "tdur/launcher/manifest.hpp"

#include "tdur/launcher/envelope.hpp"
#include "tdur/launcher/json.hpp"

#include <algorithm>
#include <initializer_list>
#include <set>
#include <utility>

namespace tdur::launcher {
namespace {

using json::Value;

struct RoleRule {
    std::string_view role;
    std::string_view machine;
    std::string_view fixed_path;
    bool unique;
};

// The player mode reads its five program files and its own manifest.json at
// the top of the version folder, under these names.
constexpr RoleRule kRoles[] = {
    {"launcher", "x64", kLauncherFileName, true},
    {"bootstrap", "x64", kBootstrapFileName, true},
    {"player-engine", "x86", "tdur_player.exe", true},
    {"mod", "x86", "dinput8.dll", true},
    {"launch-helper", "x86", "tdur_observe_launch.exe", true},
    {"dump-helper", "x86", "tdur_dump_helper.exe", true},
    {"video-preparer", "x86", "tdur_prepare_video_config.exe", true},
    {"native-client", "x64", "tdur_drive_world.exe", true},
    {"player-manifest", "any", "manifest.json", true},
    {"document", "any", "", false},
    {"data", "any", "", false},
};

constexpr std::string_view kRetailRoles[] = {
    "player-engine",  "mod", "launch-helper", "dump-helper", "video-preparer",
    "player-manifest"};

constexpr std::uint64_t kMaxGameFileBytes = 64ull * 1024 * 1024 * 1024;
constexpr std::uint64_t kMaxSequence = 9007199254740991ull;

class Context {
  public:
    bool fail(std::string_view code, std::string_view detail) {
        if (error_.empty()) {
            error_ = code;
            error_ += ": ";
            error_ += detail;
        }
        return false;
    }
    const std::string& error() const { return error_; }

  private:
    std::string error_;
};

bool is_digit(char c) { return c >= '0' && c <= '9'; }

std::optional<std::string_view> string_of(const Value& object,
                                          std::string_view key) {
    const auto* value = json::find(object, key);
    if (value == nullptr)
        return std::nullopt;
    return json::as_string(*value);
}

std::optional<std::uint64_t> unsigned_of(const Value& object,
                                         std::string_view key) {
    const auto* value = json::find(object, key);
    if (value == nullptr)
        return std::nullopt;
    return json::as_unsigned(*value);
}

bool only_members(const Value& object,
                  std::initializer_list<std::string_view> allowed,
                  Context& context, std::string_view code,
                  std::string_view where) {
    if (object.kind != Value::Kind::object)
        return context.fail(code, std::string(where) + " is not an object");
    for (const auto& member : object.members) {
        if (std::find(allowed.begin(), allowed.end(),
                      std::string_view(member.key)) == allowed.end())
            return context.fail(code, std::string(where) +
                                          " has unknown member " + member.key);
    }
    return true;
}

// Printable ASCII, 1 to max characters.
bool is_label_text(std::string_view text, std::size_t max) {
    if (text.empty() || text.size() > max)
        return false;
    for (const char c : text) {
        if (c < 0x20 || c > 0x7E)
            return false;
    }
    return true;
}

// [a-z0-9-], 1 to max characters.
bool is_code_text(std::string_view text, std::size_t max) {
    if (text.empty() || text.size() > max)
        return false;
    for (const char c : text) {
        if (!((c >= 'a' && c <= 'z') || is_digit(c) || c == '-'))
            return false;
    }
    return true;
}

// UTF-8 (already validated by the reader) without control characters other
// than line feed and tab, 64 KiB at most.
bool is_notes_text(std::string_view text) {
    if (text.size() > 64 * 1024)
        return false;
    for (const char c : text) {
        const auto u = static_cast<unsigned char>(c);
        if ((u < 0x20 && c != '\n' && c != '\t') || u == 0x7F)
            return false;
    }
    return true;
}

bool is_issued_at(std::string_view text) {
    constexpr std::string_view pattern = "dddd-dd-ddTdd:dd:ddZ";
    if (text.size() != pattern.size())
        return false;
    for (std::size_t i = 0; i < pattern.size(); ++i) {
        if (pattern[i] == 'd') {
            if (!is_digit(text[i]))
                return false;
        } else if (text[i] != pattern[i]) {
            return false;
        }
    }
    const auto number = [&](std::size_t position, std::size_t length) {
        int value = 0;
        for (std::size_t i = position; i < position + length; ++i)
            value = value * 10 + (text[i] - '0');
        return value;
    };
    const int month = number(5, 2);
    const int day = number(8, 2);
    return month >= 1 && month <= 12 && day >= 1 && day <= 31 &&
           number(11, 2) <= 23 && number(14, 2) <= 59 && number(17, 2) <= 59;
}

bool read_header(const Value& root, const ChannelPolicy& channel, Manifest& m,
                 Context& c) {
    const auto schema = unsigned_of(root, "schema");
    if (!schema || *schema != 1)
        return c.fail("manifest-schema", "schema must be 1");
    m.schema = *schema;
    const auto product = string_of(root, "product");
    if (!product || *product != kProduct)
        return c.fail("manifest-product", "unexpected product");
    const auto name = string_of(root, "channel");
    if (!name || *name != channel.name)
        return c.fail("manifest-channel",
                      "manifest is not for channel " + channel.name);
    m.channel = *name;
    const auto sequence = unsigned_of(root, "sequence");
    if (!sequence || *sequence == 0 || *sequence > kMaxSequence)
        return c.fail("manifest-sequence",
                      "sequence must be a positive integer");
    m.sequence = *sequence;
    const auto issued = string_of(root, "issued_at");
    if (!issued || !is_issued_at(*issued))
        return c.fail("manifest-issued-at",
                      "issued_at must be YYYY-MM-DDTHH:MM:SSZ");
    m.issued_at = *issued;
    const auto version_text = string_of(root, "version");
    const auto version =
        version_text ? parse_version(*version_text) : std::nullopt;
    if (!version)
        return c.fail("manifest-version", "version must be MAJOR.MINOR.PATCH");
    m.version = *version;
    const auto tag = string_of(root, "tag");
    if (!tag || *tag != "v" + to_string(m.version))
        return c.fail("manifest-tag", "tag must be v<version>");
    m.tag = *tag;
    const auto commit = string_of(root, channel.source_commit_field);
    if (!commit || !is_lower_hex(*commit, 40))
        return c.fail("manifest-source-commit",
                      channel.source_commit_field +
                          " must be 40 lowercase hexadecimal digits");
    m.source_commit = *commit;
    const std::string expected_base = channel.download_prefix + m.tag + "/";
    const auto base = string_of(root, "base_url");
    if (!base || *base != expected_base || !parse_url(*base, channel.url_mode))
        return c.fail("manifest-base-url", "base_url must be " + expected_base);
    m.base_url = *base;
    if (const auto* notes_url = json::find(root, "notes_url")) {
        const auto value = json::as_string(*notes_url);
        if (!value || channel.notes_prefix.empty() ||
            *value != channel.notes_prefix + m.tag ||
            !parse_url(*value, channel.url_mode))
            return c.fail("manifest-notes-url",
                          "notes_url must be the release page of the tag");
        m.notes_url = *value;
    }
    return true;
}

bool read_notes(const Value& root, Manifest& m, Context& c) {
    const auto* notes = json::find(root, "notes");
    if (notes == nullptr)
        return c.fail("manifest-notes", "missing notes");
    if (!only_members(*notes, {"en", "fr"}, c, "manifest-notes", "notes"))
        return false;
    const auto english = string_of(*notes, "en");
    if (!english || english->empty() || !is_notes_text(*english))
        return c.fail("manifest-notes",
                      "notes.en must be plain text up to 64 KiB");
    m.notes_en = *english;
    if (json::find(*notes, "fr") != nullptr) {
        const auto french = string_of(*notes, "fr");
        if (!french || !is_notes_text(*french))
            return c.fail("manifest-notes",
                          "notes.fr must be plain text up to 64 KiB");
        m.notes_fr = *french;
    }
    return true;
}

bool read_files(const Value& root, Manifest& m, Context& c) {
    const auto* files = json::find(root, "files");
    if (files == nullptr || files->kind != Value::Kind::array ||
        files->items.empty() || files->items.size() > kMaxFiles)
        return c.fail("manifest-files", "files must hold 1 to " +
                                            std::to_string(kMaxFiles) +
                                            " entries");
    std::set<std::string> paths;
    std::set<std::string> assets;
    std::uint64_t total = 0;
    for (const auto& item : files->items) {
        if (!only_members(
                item, {"path", "asset", "size", "sha256", "role", "machine"}, c,
                "manifest-files", "file entry"))
            return false;
        ManifestFile file;
        const auto path = string_of(item, "path");
        if (!path || !is_safe_release_path(*path))
            return c.fail("manifest-file-path",
                          "unsafe path " + std::string(path.value_or("")));
        file.path = *path;
        const auto lowered = ascii_lower(file.path);
        if (lowered == ascii_lower(kEnvelopeFileName))
            return c.fail("manifest-file-path", "reserved path " + file.path);
        for (const auto& existing : paths) {
            if (existing.starts_with(lowered + "/") ||
                lowered.starts_with(existing + "/"))
                return c.fail("manifest-file-path",
                              "path " + file.path + " overlaps another");
        }
        if (!paths.insert(lowered).second)
            return c.fail("manifest-file-duplicate", "path " + file.path);
        const auto asset = string_of(item, "asset");
        if (!asset || !is_safe_component(*asset))
            return c.fail("manifest-file-asset",
                          "unsafe asset name for " + file.path);
        file.asset = *asset;
        if (!assets.insert(ascii_lower(file.asset)).second)
            return c.fail("manifest-file-duplicate", "asset " + file.asset);
        const auto size = unsigned_of(item, "size");
        if (!size || *size == 0 || *size > kMaxFileBytes)
            return c.fail("manifest-file-size",
                          "size of " + file.path + " out of range");
        file.size = *size;
        total += file.size;
        const auto hash = string_of(item, "sha256");
        const auto digest = hash ? parse_sha256(*hash) : std::nullopt;
        if (!digest)
            return c.fail("manifest-file-hash",
                          "sha256 of " + file.path +
                              " must be 64 lowercase hexadecimal digits");
        file.sha256 = *digest;
        const auto role = string_of(item, "role");
        const auto machine = string_of(item, "machine");
        const RoleRule* rule = nullptr;
        for (const auto& candidate : kRoles) {
            if (role && candidate.role == *role)
                rule = &candidate;
        }
        if (rule == nullptr)
            return c.fail("manifest-file-role",
                          "unknown role for " + file.path);
        if (!machine || *machine != rule->machine)
            return c.fail("manifest-file-role",
                          "role " + std::string(rule->role) +
                              " needs machine " + std::string(rule->machine));
        if (!rule->fixed_path.empty() && file.path != rule->fixed_path)
            return c.fail("manifest-file-role",
                          "role " + std::string(rule->role) + " must be at " +
                              std::string(rule->fixed_path));
        file.role = rule->role;
        file.machine = rule->machine;
        m.files.push_back(std::move(file));
    }
    if (total > kMaxTotalBytes)
        return c.fail("manifest-total-size", "release larger than 512 MiB");
    return true;
}

bool read_game(const Value& game, TargetEntry& entry, Context& c) {
    if (!only_members(game, {"editions"}, c, "manifest-targets",
                      "game of " + entry.id))
        return false;
    const auto* editions = json::find(game, "editions");
    if (editions == nullptr || editions->kind != Value::Kind::array ||
        editions->items.empty() || editions->items.size() > 8)
        return c.fail("manifest-targets",
                      "game of " + entry.id + " needs 1 to 8 editions");
    for (const auto& item : editions->items) {
        if (!only_members(item, {"label", "files"}, c, "manifest-targets",
                          "edition of " + entry.id))
            return false;
        GameEdition edition;
        const auto label = string_of(item, "label");
        if (!label || !is_label_text(*label, 64))
            return c.fail("manifest-targets",
                          "edition label of " + entry.id + " is invalid");
        edition.label = *label;
        const auto* files = json::find(item, "files");
        if (files == nullptr || files->kind != Value::Kind::array ||
            files->items.empty() || files->items.size() > 64)
            return c.fail("manifest-targets",
                          "edition of " + entry.id + " needs 1 to 64 files");
        std::set<std::string> seen;
        for (const auto& file_value : files->items) {
            if (!only_members(file_value, {"path", "size", "sha256"}, c,
                              "manifest-targets", "game file"))
                return false;
            GameFile file;
            const auto path = string_of(file_value, "path");
            const auto size = unsigned_of(file_value, "size");
            const auto hash = string_of(file_value, "sha256");
            const auto digest = hash ? parse_sha256(*hash) : std::nullopt;
            if (!path || !is_safe_relative_path(*path) || !size || *size == 0 ||
                *size > kMaxGameFileBytes || !digest ||
                !seen.insert(ascii_lower(*path)).second)
                return c.fail("manifest-targets",
                              "invalid game file in " + entry.id);
            file.path = *path;
            file.size = *size;
            file.sha256 = *digest;
            edition.files.push_back(std::move(file));
        }
        entry.editions.push_back(std::move(edition));
    }
    return true;
}

bool read_targets(const Value& root, Manifest& m, Context& c) {
    const auto* targets = json::find(root, "targets");
    if (targets == nullptr)
        return c.fail("manifest-targets", "missing targets");
    if (!only_members(*targets, {"retail-166a", "native-x64", "x360-port"}, c,
                      "manifest-targets", "targets"))
        return false;
    if (targets->members.empty())
        return c.fail("manifest-targets", "no target");
    for (const auto& member : targets->members) {
        TargetEntry entry;
        entry.id = member.key;
        const auto& value = member.value;
        if (!only_members(value, {"status", "reason", "game"}, c,
                          "manifest-targets", "target " + entry.id))
            return false;
        const auto status = string_of(value, "status");
        if (!status || (*status != "available" && *status != "unavailable" &&
                        *status != "planned"))
            return c.fail("manifest-targets",
                          "status of " + entry.id + " is invalid");
        entry.status = *status;
        if (json::find(value, "reason") != nullptr) {
            const auto reason = string_of(value, "reason");
            if (!reason || !is_code_text(*reason, 64))
                return c.fail("manifest-targets",
                              "reason of " + entry.id + " is invalid");
            entry.reason = *reason;
        }
        if (const auto* game = json::find(value, "game")) {
            if (!read_game(*game, entry, c))
                return false;
        }
        if (entry.status == "available" && entry.editions.empty())
            return c.fail("manifest-targets", "available target " + entry.id +
                                                  " lists no game edition");
        m.targets.push_back(std::move(entry));
    }
    return true;
}

bool read_extras(const Value& root, Manifest& m, Context& c) {
    if (const auto* third_party = json::find(root, "third_party")) {
        if (third_party->kind != Value::Kind::array ||
            third_party->items.size() > 32)
            return c.fail("manifest-third-party",
                          "third_party must hold up to 32 entries");
        for (const auto& item : third_party->items) {
            if (!only_members(item, {"name", "version", "license"}, c,
                              "manifest-third-party", "third_party entry"))
                return false;
            ThirdPartyEntry entry;
            const auto name = string_of(item, "name");
            const auto license = string_of(item, "license");
            if (!name || !is_label_text(*name, 64) || !license ||
                !is_label_text(*license, 64))
                return c.fail("manifest-third-party",
                              "name and license are required");
            entry.name = *name;
            entry.license = *license;
            if (json::find(item, "version") != nullptr) {
                const auto version = string_of(item, "version");
                if (!version || !is_label_text(*version, 32))
                    return c.fail("manifest-third-party", "invalid version");
                entry.version = *version;
            }
            m.third_party.push_back(std::move(entry));
        }
    }
    if (const auto* requires_value = json::find(root, "requires")) {
        if (!only_members(*requires_value, {"game_copy_refresh"}, c,
                          "manifest-requires", "requires"))
            return false;
        if (const auto* refresh =
                json::find(*requires_value, "game_copy_refresh")) {
            const auto flag = json::as_bool(*refresh);
            if (!flag)
                return c.fail("manifest-requires",
                              "game_copy_refresh must be a boolean");
            m.game_copy_refresh = *flag;
        }
    }
    if (const auto* revoked = json::find(root, "revoked")) {
        if (revoked->kind != Value::Kind::array || revoked->items.size() > 16)
            return c.fail("manifest-revoked",
                          "revoked must hold up to 16 versions");
        for (const auto& item : revoked->items) {
            const auto text = json::as_string(item);
            const auto version = text ? parse_version(*text) : std::nullopt;
            if (!version)
                return c.fail("manifest-revoked", "invalid version");
            m.revoked.push_back(*version);
        }
    }
    return true;
}

bool check_roles(const Manifest& m, Context& c) {
    const auto count = [&](std::string_view role) {
        return std::count_if(
            m.files.begin(), m.files.end(),
            [&](const ManifestFile& file) { return file.role == role; });
    };
    for (const auto& rule : kRoles) {
        if (rule.unique && count(rule.role) > 1)
            return c.fail("manifest-roles",
                          "role " + std::string(rule.role) + " is repeated");
    }
    if (count("launcher") != 1 || count("bootstrap") != 1)
        return c.fail("manifest-roles", "launcher and bootstrap are required");
    const bool retail = std::any_of(
        m.targets.begin(), m.targets.end(), [](const TargetEntry& target) {
            return target.id == "retail-166a" && target.status == "available";
        });
    if (!retail && count("native-client"))
        return c.fail("manifest-roles", "native-client needs retail-166a");
    if (retail) {
        for (const auto role : kRetailRoles) {
            if (count(role) != 1)
                return c.fail("manifest-roles",
                              "retail-166a needs role " + std::string(role));
        }
    }
    return true;
}

} // namespace

ManifestRead read_manifest(std::span<const std::uint8_t> payload,
                           const ChannelPolicy& channel) {
    ManifestRead result;
    const std::string_view text(reinterpret_cast<const char*>(payload.data()),
                                payload.size());
    // Game files of an edition sit nine levels down; 16 leaves room.
    const auto parsed = json::parse(text, {kMaxPayloadBytes, 16});
    if (!parsed.value) {
        result.error = "manifest-json: " + parsed.error;
        return result;
    }
    const Value& root = *parsed.value;
    Context context;
    Manifest manifest;
    const bool ok =
        only_members(root,
                     {"schema", "product", "channel", "sequence", "issued_at",
                      "version", "tag", channel.source_commit_field, "notes",
                      "notes_url", "base_url", "files", "targets",
                      "third_party", "requires", "revoked"},
                     context, "manifest-shape", "manifest") &&
        read_header(root, channel, manifest, context) &&
        read_notes(root, manifest, context) &&
        read_files(root, manifest, context) &&
        read_targets(root, manifest, context) &&
        read_extras(root, manifest, context) && check_roles(manifest, context);
    if (!ok) {
        result.error = context.error();
        return result;
    }
    result.manifest = std::move(manifest);
    return result;
}

} // namespace tdur::launcher
