#include "tdur/launcher/updater.hpp"

#include "tdur/launcher/json.hpp"

#include <windows.h>

#include <algorithm>
#include <format>
#include <set>
#include <system_error>
#include <utility>

namespace tdur::launcher {
namespace fs = std::filesystem;
namespace {

void note(const UpdaterConfig& config, std::string_view text) {
    if (config.log != nullptr)
        config.log->line(text);
}

bool cancelled(const UpdaterConfig& config) {
    return config.cancel != nullptr && config.cancel->load();
}

// Sleeps in short steps; false when a stop was requested meanwhile.
bool wait_unless_cancelled(const UpdaterConfig& config, int milliseconds) {
    for (int waited = 0; waited < milliseconds; waited += 50) {
        if (cancelled(config))
            return false;
        Sleep(static_cast<DWORD>(std::min(50, milliseconds - waited)));
    }
    return !cancelled(config);
}

bool is_redirect(unsigned status) {
    return status == 301 || status == 302 || status == 303 || status == 307 ||
           status == 308;
}

fs::path child(const fs::path& folder, std::string_view relative) {
    // Manifest paths use '/', which std::filesystem accepts on Windows.
    return (folder / widen(relative)).make_preferred();
}

std::string marker_text(const Manifest& manifest, const Sha256& envelope) {
    return std::format(
        "{{\n  \"schema\": 1,\n  \"version\": \"{}\",\n"
        "  \"sequence\": {},\n  \"envelope_sha256\": \"{}\"\n}}\n",
        to_string(manifest.version), manifest.sequence, to_hex(envelope));
}

struct Marker {
    Version version;
    std::uint64_t sequence = 0;
    Sha256 envelope_sha256;
};

std::optional<Marker> read_marker(const fs::path& folder) {
    std::string text;
    std::string error;
    if (!read_small_file(child(folder, kMarkerFileName), 4096, text, error))
        return std::nullopt;
    const auto parsed = json::parse(text, {4096, 2});
    if (!parsed.value || parsed.value->kind != json::Value::Kind::object ||
        parsed.value->members.size() != 4)
        return std::nullopt;
    const auto& root = *parsed.value;
    const auto* schema = json::find(root, "schema");
    const auto* version = json::find(root, "version");
    const auto* sequence = json::find(root, "sequence");
    const auto* envelope = json::find(root, "envelope_sha256");
    if (!schema || !version || !sequence || !envelope ||
        json::as_unsigned(*schema) != std::optional<std::uint64_t>(1))
        return std::nullopt;
    const auto version_text = json::as_string(*version);
    const auto parsed_version =
        version_text ? parse_version(*version_text) : std::nullopt;
    const auto sequence_value = json::as_unsigned(*sequence);
    const auto envelope_text = json::as_string(*envelope);
    const auto digest =
        envelope_text ? parse_sha256(*envelope_text) : std::nullopt;
    if (!parsed_version || !sequence_value || !digest)
        return std::nullopt;
    return Marker{*parsed_version, *sequence_value, *digest};
}

// The folder holds exactly the expected files, their parent folders and
// nothing else; no reparse point anywhere.
bool tree_matches(const fs::path& folder,
                  const std::vector<std::string>& expected,
                  std::string& error) {
    std::vector<TreeEntry> entries;
    if (!list_tree(folder, entries, error))
        return false;
    std::set<std::string> wanted;
    std::set<std::string> folders;
    for (const auto& path : expected) {
        const auto lowered = ascii_lower(path);
        wanted.insert(lowered);
        for (auto slash = lowered.find('/'); slash != std::string::npos;
             slash = lowered.find('/', slash + 1))
            folders.insert(lowered.substr(0, slash));
    }
    std::set<std::string> found;
    for (const auto& entry : entries) {
        const auto lowered = ascii_lower(entry.path);
        if (entry.reparse_point) {
            error = "link found: " + entry.path;
            return false;
        }
        if (entry.directory) {
            if (!folders.contains(lowered)) {
                error = "unexpected folder: " + entry.path;
                return false;
            }
            continue;
        }
        if (!wanted.contains(lowered)) {
#if defined(TDUR_LAUNCHER_FIXTURE)
            if (mutant_active("accept-extra-file"))
                continue;
#endif
            error = "unexpected file: " + entry.path;
            return false;
        }
        found.insert(lowered);
    }
    if (found != wanted) {
        error = "missing file in " + narrow(folder.wstring());
        return false;
    }
    return true;
}

// An unpacked package: every listed file present as a regular file and no
// link anywhere. Other files (desktop.ini...) are ignored: only the listed
// files are copied.
bool package_usable(const fs::path& package, const Manifest& manifest,
                    std::string& error) {
    std::vector<TreeEntry> entries;
    if (!list_tree(package, entries, error))
        return false;
    for (const auto& entry : entries) {
        if (entry.reparse_point) {
            error = "link found in the package: " + entry.path;
            return false;
        }
    }
    for (const auto& file : manifest.files) {
        if (!is_plain_file((package / widen(file.path)).make_preferred())) {
            error = "missing file in the package: " + file.path;
            return false;
        }
    }
    return true;
}

// Staging folders are named <version>-<sequence>-<process>.partiel; one
// whose process is still alive belongs to an update in progress.
bool staging_in_use(const fs::path& entry) {
    const std::wstring name = entry.filename().wstring();
    constexpr std::wstring_view suffix = L".partiel";
    if (!name.ends_with(suffix))
        return false;
    const auto stem = name.substr(0, name.size() - suffix.size());
    const auto dash = stem.rfind(L'-');
    if (dash == std::wstring::npos)
        return false;
    DWORD process = 0;
    for (const wchar_t c : stem.substr(dash + 1)) {
        if (c < L'0' || c > L'9' || process > 100000000)
            return false;
        process = process * 10 + static_cast<DWORD>(c - L'0');
    }
    if (process == 0 || process == GetCurrentProcessId())
        return false;
    const HANDLE handle = OpenProcess(SYNCHRONIZE, FALSE, process);
    if (handle == nullptr)
        return false;
    const bool alive = WaitForSingleObject(handle, 0) == WAIT_TIMEOUT;
    CloseHandle(handle);
    return alive;
}

bool make_parents(const fs::path& base, std::string_view relative,
                  std::string& error) {
    fs::path folder = base;
    std::size_t start = 0;
    for (auto slash = relative.find('/'); slash != std::string_view::npos;
         slash = relative.find('/', start)) {
        folder /= widen(relative.substr(start, slash - start));
        if (!ensure_plain_directory(folder, error))
            return false;
        start = slash + 1;
    }
    return true;
}

struct Step {
    bool ok = true;
    ApplyStatus status = ApplyStatus::applied;
    std::string detail;
};

ApplyStatus status_of(FetchStatus status) {
    switch (status) {
    case FetchStatus::network_error:
    case FetchStatus::http_error:
        return ApplyStatus::network_error;
    case FetchStatus::aborted:
        return ApplyStatus::local_error;
    case FetchStatus::ok:
    case FetchStatus::refused:
    case FetchStatus::too_large:
        break;
    }
    return ApplyStatus::refused;
}

// on_bytes receives the bytes of this file kept so far; a retry starts it
// again from zero.
Step download_file(const UpdaterConfig& config, const Manifest& manifest,
                   const ManifestFile& file, const fs::path& destination,
                   const std::function<void(std::uint64_t)>& on_bytes) {
    const auto url =
        parse_url(manifest.base_url + file.asset, config.channel.url_mode);
    if (!url)
        return {false, ApplyStatus::refused,
                "invalid address for " + file.asset};
    FileWriter writer(destination);
    if (!writer.ok())
        return {false, ApplyStatus::local_error, writer.error()};
    std::optional<Sha256Hasher> hasher;
    hasher.emplace();
    std::uint64_t limit = file.size;
#if defined(TDUR_LAUNCHER_FIXTURE)
    if (mutant_active("skip-size"))
        limit = kMaxFileBytes;
#endif
    // A retry restarts the file; if it cannot be emptied, the download stops
    // rather than checking a stream that is not the whole file on disk.
    bool truncate_failed = false;
    std::uint64_t kept = 0;
    const auto fetched = fetch(
        config, *url, limit,
        [&](std::span<const std::uint8_t> chunk) {
            if (truncate_failed || !writer.write(chunk))
                return false;
            hasher->update(chunk);
            kept += chunk.size();
            on_bytes(kept);
            return true;
        },
        [&] {
            if (!writer.truncate())
                truncate_failed = true;
            hasher.emplace();
            kept = 0;
            on_bytes(0);
        });
    if (fetched.status != FetchStatus::ok && cancelled(config))
        return {false, ApplyStatus::cancelled, file.asset + ": cancelled"};
    if (fetched.status != FetchStatus::ok)
        return {false, status_of(fetched.status),
                file.asset + ": " + fetched.detail};
    if (!writer.finish())
        return {false, ApplyStatus::local_error, writer.error()};
    bool size_ok = fetched.bytes == file.size;
    bool hash_ok = hasher->finish() == file.sha256;
#if defined(TDUR_LAUNCHER_FIXTURE)
    if (mutant_active("skip-size"))
        size_ok = true;
    if (mutant_active("skip-hash"))
        hash_ok = true;
#endif
    if (!size_ok)
        return {false, ApplyStatus::refused,
                file.asset + ": size differs from the manifest"};
    if (!hash_ok)
        return {false, ApplyStatus::refused,
                file.asset + ": SHA-256 differs from the manifest"};
    return {};
}

} // namespace

VerifiedEnvelope open_envelope(const UpdaterConfig& config,
                               std::string_view text) {
    VerifiedEnvelope out;
    const auto parsed = parse_envelope(text);
    if (parsed.status != EnvelopeStatus::ok) {
        out.detail = std::string(describe(parsed.status));
        return out;
    }
    const auto verified = verify_envelope(
        parsed.envelope, config.keys, config.channel.name, *config.verifier);
    if (verified != EnvelopeStatus::ok) {
        out.detail = std::string(describe(verified));
        return out;
    }
    auto read = read_manifest(parsed.envelope.payload, config.channel);
    if (!read.manifest) {
        out.detail = read.error;
        return out;
    }
    out.manifest = std::move(read.manifest);
    return out;
}

fs::path state_file(const fs::path& root) {
    return root / L"etat" / L"courant.json";
}
fs::path programme_folder(const fs::path& root) { return root / L"programme"; }
fs::path version_folder(const fs::path& root, const Version& version) {
    return programme_folder(root) / widen(to_string(version));
}
fs::path staging_folder(const fs::path& root) {
    return root / L"etat" / L"attente";
}
fs::path health_folder(const fs::path& root) {
    return root / L"etat" / L"sante";
}
fs::path log_folder(const fs::path& root) {
    return root / L"etat" / L"journaux";
}

bool load_state(const fs::path& root, InstallState& state, std::string& error) {
    std::string text;
    if (!read_small_file(state_file(root), 64 * 1024, text, error))
        return false;
    auto read = read_state(text);
    if (!read.state) {
        error = read.error;
        return false;
    }
    state = std::move(*read.state);
    return true;
}

bool save_state(const fs::path& root, const InstallState& state,
                std::string& error) {
    return write_file_atomically(state_file(root), write_state(state), error);
}

FetchOutcome fetch(const UpdaterConfig& config, const Url& start,
                   std::uint64_t max_bytes, const ByteSink& sink,
                   const std::function<void()>& reset) {
    FetchOutcome outcome;
    int delay = config.retry.first_delay_ms;
    long long waited_ms = 0;
    for (int attempt = 1; attempt <= config.retry.attempts; ++attempt) {
        Url url = start;
        bool retry = false;
        for (int hop = 0;; ++hop) {
            reset();
            std::uint64_t received = 0;
            bool too_large = false;
            const ByteSink counting = [&](std::span<const std::uint8_t> chunk) {
                if (cancelled(config))
                    return false;
                received += chunk.size();
                if (received > max_bytes) {
                    too_large = true;
                    return false;
                }
                return sink(chunk);
            };
            HttpResult http;
            std::string error;
            const bool ok = config.transport->get(url, counting, http, error);
            if (cancelled(config)) {
                outcome.status = FetchStatus::aborted;
                outcome.detail = "cancelled";
                return outcome;
            }
            if (too_large) {
                outcome.status = FetchStatus::too_large;
                outcome.detail = "too-large: more than " +
                                 std::to_string(max_bytes) + " bytes";
                return outcome;
            }
            if (!ok) {
                if (http.aborted) {
                    outcome.status = FetchStatus::aborted;
                    outcome.detail = error;
                    return outcome;
                }
                outcome.status = FetchStatus::network_error;
                outcome.detail = error;
                retry = true;
                break;
            }
            if (is_redirect(http.status)) {
                bool limited = hop >= config.max_redirects;
#if defined(TDUR_LAUNCHER_FIXTURE)
                if (mutant_active("unbounded-redirects"))
                    limited = false;
#endif
                if (limited) {
                    outcome.status = FetchStatus::refused;
                    outcome.detail = "redirect-refused: too many redirects";
                    return outcome;
                }
                const auto next = resolve_redirect(url, http.location,
                                                   config.channel.url_mode);
                if (!next) {
                    outcome.status = FetchStatus::refused;
                    outcome.detail = "redirect-refused: " + http.location;
                    return outcome;
                }
                note(config, "redirect to " + next->host);
                url = *next;
                continue;
            }
            outcome.http_status = http.status;
            if (http.status == 200) {
                outcome.status = FetchStatus::ok;
                outcome.bytes = received;
                outcome.detail.clear();
                return outcome;
            }
            outcome.status = FetchStatus::http_error;
            outcome.detail = "http " + std::to_string(http.status);
            if (http.status == 429 ||
                (http.status >= 500 && http.status <= 599)) {
                if (http.retry_after_seconds >
                    config.retry.max_retry_after_seconds)
                    return outcome;
                if (http.retry_after_seconds > 0)
                    delay = std::max(
                        delay,
                        static_cast<int>(http.retry_after_seconds) * 1000);
                retry = true;
                break;
            }
            return outcome;
        }
        if (!retry || attempt == config.retry.attempts ||
            waited_ms + delay > config.retry.max_total_wait_ms)
            return outcome;
        note(config, "retrying after " + outcome.detail);
        if (!wait_unless_cancelled(config, delay)) {
            outcome.status = FetchStatus::aborted;
            outcome.detail = "cancelled";
            return outcome;
        }
        waited_ms += delay;
        delay *= 3;
    }
    return outcome;
}

std::string_view describe(CheckStatus status) {
    switch (status) {
    case CheckStatus::up_to_date:
        return "up-to-date";
    case CheckStatus::update_available:
        return "update-available";
    case CheckStatus::revoked_downgrade:
        return "revoked-downgrade";
    case CheckStatus::refused_previously:
        return "refused-previously";
    case CheckStatus::older_ignored:
        return "older-ignored";
    case CheckStatus::network_error:
        return "network-error";
    case CheckStatus::refused:
        return "refused";
    case CheckStatus::local_error:
        return "local-error";
    }
    return "unknown";
}

std::string_view describe(ApplyStatus status) {
    switch (status) {
    case ApplyStatus::applied:
        return "applied";
    case ApplyStatus::nothing_to_apply:
        return "nothing-to-apply";
    case ApplyStatus::network_error:
        return "network-error";
    case ApplyStatus::refused:
        return "refused";
    case ApplyStatus::local_error:
        return "local-error";
    case ApplyStatus::cancelled:
        return "cancelled";
    }
    return "unknown";
}

CheckOutcome check_for_update(const UpdaterConfig& config) {
    CheckOutcome out;
    if (!load_state(config.root, out.state, out.detail)) {
        out.status = CheckStatus::local_error;
        return out;
    }
    if (out.state.channel != config.channel.name) {
        out.status = CheckStatus::local_error;
        out.detail = "installation follows channel " + out.state.channel;
        return out;
    }
    const auto url =
        parse_url(config.channel.envelope_url, config.channel.url_mode);
    if (!url) {
        out.status = CheckStatus::local_error;
        out.detail = "invalid channel address";
        return out;
    }
    std::string text;
    const auto fetched = fetch(
        config, *url, kMaxEnvelopeBytes,
        [&](std::span<const std::uint8_t> chunk) {
            text.append(reinterpret_cast<const char*>(chunk.data()),
                        chunk.size());
            return true;
        },
        [&] { text.clear(); });
    if (fetched.status != FetchStatus::ok) {
        out.status = fetched.status == FetchStatus::network_error ||
                             fetched.status == FetchStatus::http_error
                         ? CheckStatus::network_error
                         : CheckStatus::refused;
        out.detail = fetched.detail;
        note(config, "check failed: " + out.detail);
        return out;
    }
    auto opened = open_envelope(config, text);
    if (!opened.manifest) {
        out.status = CheckStatus::refused;
        out.detail = opened.detail;
        note(config, "check refused: " + out.detail);
        return out;
    }
    const Manifest& manifest = *opened.manifest;
    const auto offer = classify_offer(manifest, out.state);
    if (offer != Offer::older_ignored &&
        manifest.sequence > out.state.highest_sequence) {
        // Remember the newest verified sequence: older ones become replays.
        std::string error;
        const auto lock = RootMutex::acquire(config.root, 5000, error);
        if (lock) {
            InstallState fresh;
            if (load_state(config.root, fresh, error) &&
                manifest.sequence > fresh.highest_sequence) {
                fresh.highest_sequence = manifest.sequence;
                fresh.highest_version = manifest.version;
                if (save_state(config.root, fresh, error))
                    out.state = fresh;
            }
        }
        if (!error.empty())
            note(config, "highest sequence not recorded: " + error);
    }
    switch (offer) {
    case Offer::up_to_date:
        out.status = CheckStatus::up_to_date;
        break;
    case Offer::update:
        out.status = CheckStatus::update_available;
        break;
    case Offer::revoked_downgrade:
        out.status = CheckStatus::revoked_downgrade;
        break;
    case Offer::refused_previously:
        out.status = CheckStatus::refused_previously;
        break;
    case Offer::older_ignored:
        out.status = CheckStatus::older_ignored;
        break;
    }
    out.detail = std::string(describe(offer));
    note(config, std::format("check: {} {} (sequence {})", out.detail,
                             to_string(manifest.version), manifest.sequence));
    out.manifest = std::move(opened.manifest);
    out.envelope_text = std::move(text);
    return out;
}

FolderCheck verify_version_folder(const UpdaterConfig& config,
                                  const Version& version,
                                  std::uint64_t expected_sequence) {
    FolderCheck out;
    const fs::path folder = version_folder(config.root, version);
    if (!is_plain_directory(folder)) {
        out.detail = "missing version folder " + to_string(version);
        return out;
    }
    std::string text;
    std::string error;
    if (!read_small_file(child(folder, kEnvelopeFileName), kMaxEnvelopeBytes,
                         text, error)) {
        out.detail = error;
        return out;
    }
    auto opened = open_envelope(config, text);
    if (!opened.manifest) {
        out.detail = opened.detail;
        return out;
    }
    const Manifest& manifest = *opened.manifest;
    if (manifest.version != version ||
        (expected_sequence != 0 && manifest.sequence != expected_sequence)) {
        out.detail = "envelope does not describe version " + to_string(version);
        return out;
    }
    const auto marker = read_marker(folder);
    if (!marker || marker->version != version ||
        marker->sequence != manifest.sequence ||
        marker->envelope_sha256 != sha256_of(text)) {
        out.detail = "marker does not match version " + to_string(version);
        return out;
    }
    std::vector<std::string> expected;
    for (const auto& file : manifest.files)
        expected.push_back(file.path);
    expected.emplace_back(kEnvelopeFileName);
    expected.emplace_back(kMarkerFileName);
    if (!tree_matches(folder, expected, error)) {
        out.detail = error;
        return out;
    }
    for (const auto& file : manifest.files) {
        FileDigest digest;
        if (!hash_file(child(folder, file.path), digest, error)) {
            out.detail = error;
            return out;
        }
        if (digest.size != file.size || digest.sha256 != file.sha256) {
            out.detail = "file differs from its manifest: " + file.path;
            return out;
        }
    }
    out.ok = true;
    out.manifest = std::move(opened.manifest);
    return out;
}

ApplyOutcome apply_update(const UpdaterConfig& config,
                          const CheckOutcome& check) {
    ApplyOutcome out;
    if ((check.status != CheckStatus::update_available &&
         check.status != CheckStatus::revoked_downgrade) ||
        !check.manifest) {
        out.status = ApplyStatus::nothing_to_apply;
        out.detail = std::string(describe(check.status));
        return out;
    }
    const Manifest& next = *check.manifest;
    out.version = next.version;
    std::string error;
    const auto stop = [&](ApplyStatus status, std::string detail) {
        out.status = status;
        out.detail = std::move(detail);
        return out;
    };
    // The download runs without the installation lock: the bootstrap and the
    // game stay usable. Only the final check, the rename and the switch of
    // the pointer hold it.
    InstallState state;
    if (!ensure_private_root(config.root, error) ||
        !load_state(config.root, state, error))
        return stop(ApplyStatus::local_error, error);
    // A version on trial is confirmed or rolled back by the bootstrap first:
    // otherwise an unconfirmed version would become the previous one.
    if (state.state == SlotState::trial)
        return stop(ApplyStatus::nothing_to_apply, "a version is on trial");
    const auto offer = classify_offer(next, state);
    if (offer != Offer::update && offer != Offer::revoked_downgrade)
        return stop(ApplyStatus::nothing_to_apply,
                    "installation changed: " + std::string(describe(offer)));
    const bool revokes_current = offer == Offer::revoked_downgrade;
    if (!ensure_plain_directory(config.root / L"etat", error) ||
        !ensure_plain_directory(staging_folder(config.root), error) ||
        !ensure_plain_directory(programme_folder(config.root), error))
        return stop(ApplyStatus::local_error, error);
    // Local copies come only from a current version that verifies entirely.
    std::vector<InstalledFile> installed;
    const auto current =
        verify_version_folder(config, state.current, state.current_sequence);
    if (current.ok) {
        for (const auto& file : current.manifest->files)
            installed.push_back({file.path, file.size, file.sha256});
    } else {
        note(config, "current version does not verify, nothing copied "
                     "locally: " +
                         current.detail);
    }
    const auto plan = make_plan(next, installed);
    const fs::path stage =
        staging_folder(config.root) /
        widen(std::format("{}-{}-{}.partiel", to_string(next.version),
                          next.sequence, GetCurrentProcessId()));
    if (!remove_tree(stage, error) || !ensure_plain_directory(stage, error))
        return stop(ApplyStatus::local_error, error);
    const auto fail = [&](ApplyStatus status, std::string detail) {
        std::string ignored;
        remove_tree(stage, ignored);
#if defined(TDUR_LAUNCHER_FIXTURE)
        // Test weakness: the pointer switched although the files did not
        // verify.
        if (mutant_active("flip-before-verify"))
            save_state(config.root,
                       state_after_apply(state, next.version, next.sequence,
                                         revokes_current),
                       ignored);
#endif
        note(config, "update not applied: " + detail);
        return stop(status, std::move(detail));
    };
    const fs::path current_folder = version_folder(config.root, state.current);
    // Progress counts every file of the new version, downloaded or copied.
    std::uint64_t total = 0;
    for (const auto& file : next.files)
        total += file.size;
    std::uint64_t done = 0;
    const auto report = [&](std::uint64_t now_done) {
        if (config.progress)
            config.progress(now_done, total);
    };
    report(0);
    for (const auto& entry : plan.entries) {
        if (cancelled(config))
            return fail(ApplyStatus::cancelled, "cancelled");
        const auto& file = next.files[entry.manifest_index];
        if (!make_parents(stage, file.path, error))
            return fail(ApplyStatus::local_error, error);
        const fs::path target = child(stage, file.path);
        fs::path partial = target;
        partial += L".part";
        if (entry.download) {
            const auto step =
                download_file(config, next, file, partial,
                              [&](std::uint64_t kept) { report(done + kept); });
            if (!step.ok)
                return fail(step.status, step.detail);
            out.downloaded_bytes += file.size;
        } else {
            if (!copy_verified(child(current_folder, entry.local_path), partial,
                               {file.size, file.sha256}, error))
                return fail(ApplyStatus::local_error, error);
            ++out.local_copies;
        }
        if (!rename_new(partial, target, error))
            return fail(ApplyStatus::local_error, error);
        done += file.size;
        report(done);
    }
    std::vector<std::string> expected;
    for (const auto& file : next.files)
        expected.push_back(file.path);
    if (!tree_matches(stage, expected, error))
        return fail(ApplyStatus::refused, error);
    const Sha256 envelope_digest = sha256_of(check.envelope_text);
    if (!write_new_file(child(stage, kEnvelopeFileName), check.envelope_text,
                        error) ||
        !write_new_file(child(stage, kMarkerFileName),
                        marker_text(next, envelope_digest), error))
        return fail(ApplyStatus::local_error, error);

    const auto lock = RootMutex::acquire(config.root, 30000, error);
    if (!lock)
        return fail(ApplyStatus::local_error, error);
    InstallState fresh;
    if (!load_state(config.root, fresh, error))
        return fail(ApplyStatus::local_error, error);
    if (fresh.state != state.state || fresh.current != state.current ||
        fresh.current_sequence != state.current_sequence ||
        classify_offer(next, fresh) != offer)
        return fail(ApplyStatus::nothing_to_apply,
                    "installation changed during the download");
    const fs::path destination = version_folder(config.root, next.version);
    if (path_exists(destination)) {
        const auto marker = read_marker(destination);
        const bool same_release =
            marker && marker->envelope_sha256 == envelope_digest &&
            verify_version_folder(config, next.version, next.sequence).ok;
        if (same_release) {
            std::string ignored;
            remove_tree(stage, ignored);
        } else if (marker && next.version != fresh.current &&
                   is_plain_directory(destination)) {
            // Another release of this version, ours by its marker and not
            // running: the previous version that a withdrawal brings back,
            // or an earlier refused trial. It is put aside, then replaced.
            if (!retire_folder(destination, error) ||
                !rename_new(stage, destination, error))
                return fail(ApplyStatus::local_error, error);
        } else {
            return fail(ApplyStatus::refused,
                        "version folder " + to_string(next.version) +
                            " exists and is not this release");
        }
    } else if (!rename_new(stage, destination, error)) {
        return fail(ApplyStatus::local_error, error);
    }
    const InstallState next_state =
        state_after_apply(fresh, next.version, next.sequence, revokes_current);
    if (!save_state(config.root, next_state, error))
        return stop(ApplyStatus::local_error, error);
    note(config, std::format("update applied: {} on trial, {} bytes "
                             "downloaded, {} local copies",
                             to_string(next.version), out.downloaded_bytes,
                             out.local_copies));
    apply_retention(config, next_state);
    return stop(ApplyStatus::applied, "on-trial");
}

namespace {

// The bootstrap at the top of the root, target of the shortcuts: a copy of
// the installed version's, checked against its manifest, put in place in
// one rename.
bool place_root_bootstrap(const fs::path& root, const Manifest& manifest,
                          std::string& error) {
    const auto entry = std::find_if(
        manifest.files.begin(), manifest.files.end(),
        [](const ManifestFile& file) { return file.role == "bootstrap"; });
    if (entry == manifest.files.end()) {
        error = "no bootstrap in the release";
        return false;
    }
    const FileDigest wanted{entry->size, entry->sha256};
    const fs::path target = root / widen(kBootstrapFileName);
    if (is_plain_file(target)) {
        FileDigest found;
        std::string ignored;
        if (hash_file(target, found, ignored) && found.size == wanted.size &&
            found.sha256 == wanted.sha256)
            return true;
    }
    // Staged in the state folder: the top of the root only ever holds the
    // state folder, the program folder and the bootstrap, the entries the
    // player mode admits there.
    fs::path partial = root / L"etat" / widen(kBootstrapFileName);
    partial += L".part";
    DeleteFileW(partial.c_str());
    if (!copy_verified(
            child(version_folder(root, manifest.version), entry->path), partial,
            wanted, error))
        return false;
    if (!MoveFileExW(partial.c_str(), target.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        error = "cannot place the bootstrap: error " +
                std::to_string(GetLastError());
        DeleteFileW(partial.c_str());
        return false;
    }
    return true;
}

} // namespace

InstallOutcome install_from_folder(const UpdaterConfig& config,
                                   const fs::path& package) {
    InstallOutcome out;
    std::string error;
    const auto stop = [&](std::string detail) {
        out.detail = std::move(detail);
        return out;
    };
    if (!ensure_private_root(config.root, error))
        return stop(error);
    const auto lock = RootMutex::acquire(config.root, 30000, error);
    if (!lock)
        return stop(error);
    if (path_exists(state_file(config.root)))
        return stop("already installed");
    std::string text;
    if (!read_small_file(child(package, kEnvelopeFileName), kMaxEnvelopeBytes,
                         text, error))
        return stop(error);
    auto opened = open_envelope(config, text);
    if (!opened.manifest)
        return stop(opened.detail);
    const Manifest& manifest = *opened.manifest;
    if (!package_usable(package, manifest, error))
        return stop(error);
    if (!ensure_plain_directory(config.root / L"etat", error) ||
        !ensure_plain_directory(staging_folder(config.root), error) ||
        !ensure_plain_directory(programme_folder(config.root), error))
        return stop(error);
    const fs::path destination = version_folder(config.root, manifest.version);
    const Sha256 envelope_digest = sha256_of(text);
    if (path_exists(destination)) {
        // An installation interrupted between the rename and the pointer:
        // the folder is taken back when it is exactly this release.
        const auto marker = read_marker(destination);
        if (!marker || marker->envelope_sha256 != envelope_digest ||
            !verify_version_folder(config, manifest.version, manifest.sequence)
                 .ok)
            return stop("unexpected version folder " +
                        to_string(manifest.version));
    } else {
        const fs::path stage =
            staging_folder(config.root) /
            widen(std::format("{}-{}-{}.partiel", to_string(manifest.version),
                              manifest.sequence, GetCurrentProcessId()));
        if (!remove_tree(stage, error) || !ensure_plain_directory(stage, error))
            return stop(error);
        const auto fail = [&](std::string detail) {
            std::string ignored;
            remove_tree(stage, ignored);
            return stop(std::move(detail));
        };
        for (const auto& file : manifest.files) {
            if (!make_parents(stage, file.path, error))
                return fail(error);
            const fs::path target = child(stage, file.path);
            fs::path partial = target;
            partial += L".part";
            if (!copy_verified(child(package, file.path), partial,
                               {file.size, file.sha256}, error) ||
                !rename_new(partial, target, error))
                return fail(error);
        }
        if (!write_new_file(child(stage, kEnvelopeFileName), text, error) ||
            !write_new_file(child(stage, kMarkerFileName),
                            marker_text(manifest, envelope_digest), error) ||
            !rename_new(stage, destination, error))
            return fail(error);
    }
    // Before the pointer: an installation interrupted here is taken back.
    if (!place_root_bootstrap(config.root, manifest, error))
        return stop(error);
    InstallState state;
    state.channel = config.channel.name;
    state.current = manifest.version;
    state.current_sequence = manifest.sequence;
    state.highest_sequence = manifest.sequence;
    state.highest_version = manifest.version;
    state.state = SlotState::confirmed;
    if (!save_state(config.root, state, error))
        return stop(error);
    note(config, "installed " + to_string(manifest.version));
    out.ok = true;
    return out;
}

namespace {

std::vector<fs::path> children_of(const fs::path& folder) {
    std::vector<fs::path> out;
    std::error_code code;
    fs::directory_iterator it(folder, code);
    const fs::directory_iterator end;
    while (!code && it != end) {
        out.push_back(it->path());
        it.increment(code);
    }
    return out;
}

} // namespace

void apply_retention(const UpdaterConfig& config, const InstallState& state) {
    for (const auto& path : children_of(programme_folder(config.root))) {
        const std::wstring wide_name = path.filename().wstring();
        const auto name = narrow(wide_name);
        std::string error;
        if (wide_name.find(kRetiredMark) != std::wstring::npos) {
            // A folder put aside whose deletion was interrupted.
            if (is_plain_directory(path) && !remove_tree(path, error))
                note(config, "retired folder kept: " + error);
            continue;
        }
        const auto version = parse_version(name);
        if (!version || *version == state.current ||
            (state.previous && *version == *state.previous))
            continue;
        if (!is_plain_directory(path) || !read_marker(path))
            continue;
        if (retire_folder(path, error))
            note(config, "removed old version " + name);
        else
            note(config, "old version kept: " + error);
    }
    for (const auto& path : children_of(staging_folder(config.root))) {
        if (staging_in_use(path))
            continue;
        std::string error;
        if (!remove_tree(path, error))
            note(config, "staging entry kept: " + error);
    }
}

} // namespace tdur::launcher
