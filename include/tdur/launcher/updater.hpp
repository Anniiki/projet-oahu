#pragma once

// The launcher's update path: check the
// channel's signed envelope, download into the staging area, verify every
// file, rename the complete version folder into programme\, then switch the
// pointer etat\courant.json to the new version on trial. The bootstrap
// confirms or rolls back the trial (install_state.hpp).

#include "tdur/launcher/envelope.hpp"
#include "tdur/launcher/install_state.hpp"
#include "tdur/launcher/manifest.hpp"
#include "tdur/launcher/platform.hpp"

#include <atomic>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace tdur::launcher {

// Progress of apply_update, called by the thread that runs it: bytes of the
// new version's files received or copied so far, and their total.
using ProgressSink =
    std::function<void(std::uint64_t done, std::uint64_t total)>;

struct RetryPolicy {
    int attempts = 3;
    int first_delay_ms = 1000;
    std::uint64_t max_retry_after_seconds = 60;
    // Waiting between the attempts of one request never adds up to more.
    int max_total_wait_ms = 60'000;
};

struct UpdaterConfig {
    std::filesystem::path root;
    ChannelPolicy channel;
    std::span<const TrustedKey> keys;
    const SignatureVerifier* verifier = nullptr;
    HttpTransport* transport = nullptr;
    RetryPolicy retry;
    int max_redirects = 5;
    const Logger* log = nullptr;
    // Optional. A stop request is honoured between two blocks of a download
    // and during the waits between attempts, never once the switch began.
    ProgressSink progress;
    const std::atomic<bool>* cancel = nullptr;
};

// Layout of an installation root.
std::filesystem::path state_file(const std::filesystem::path& root);
std::filesystem::path programme_folder(const std::filesystem::path& root);
std::filesystem::path version_folder(const std::filesystem::path& root,
                                     const Version& version);
std::filesystem::path staging_folder(const std::filesystem::path& root);
std::filesystem::path health_folder(const std::filesystem::path& root);
std::filesystem::path log_folder(const std::filesystem::path& root);

// Parses and verifies an envelope for the configured channel, then reads its
// manifest. detail holds the stable refusal code when manifest is empty.
struct VerifiedEnvelope {
    std::optional<Manifest> manifest;
    std::string detail;
};
VerifiedEnvelope open_envelope(const UpdaterConfig& config,
                               std::string_view text);

bool load_state(const std::filesystem::path& root, InstallState& state,
                std::string& error);
bool save_state(const std::filesystem::path& root, const InstallState& state,
                std::string& error);

enum class FetchStatus {
    ok,
    network_error,
    http_error,
    refused,
    too_large,
    aborted
};
struct FetchOutcome {
    FetchStatus status = FetchStatus::network_error;
    std::string detail;
    unsigned http_status = 0;
    std::uint64_t bytes = 0;
};
// GET with checked redirects and bounded retries. reset() is called before
// every attempt and after every redirect, to drop partial data.
FetchOutcome fetch(const UpdaterConfig& config, const Url& start,
                   std::uint64_t max_bytes, const ByteSink& sink,
                   const std::function<void()>& reset);

enum class CheckStatus {
    up_to_date,
    update_available,
    revoked_downgrade,
    refused_previously,
    older_ignored,
    network_error,
    refused,
    local_error,
};
std::string_view describe(CheckStatus status);

struct CheckOutcome {
    CheckStatus status = CheckStatus::local_error;
    std::string detail;
    std::optional<Manifest> manifest;
    std::string envelope_text;
    InstallState state;
};
CheckOutcome check_for_update(const UpdaterConfig& config);

enum class ApplyStatus {
    applied,
    nothing_to_apply,
    network_error,
    refused,
    local_error,
    cancelled
};
std::string_view describe(ApplyStatus status);

struct ApplyOutcome {
    ApplyStatus status = ApplyStatus::local_error;
    std::string detail;
    std::optional<Version> version;
    std::uint64_t downloaded_bytes = 0;
    std::size_t local_copies = 0;
};
ApplyOutcome apply_update(const UpdaterConfig& config,
                          const CheckOutcome& check);

// Verifies an installed version folder: its envelope and marker, then every
// file's size and digest, and nothing else in the folder.
struct FolderCheck {
    bool ok = false;
    std::string detail;
    std::optional<Manifest> manifest;
};
FolderCheck verify_version_folder(const UpdaterConfig& config,
                                  const Version& version,
                                  std::uint64_t expected_sequence);

// First installation from an unpacked package folder: the envelope
// oahu-release.json beside the files at their paths.
struct InstallOutcome {
    bool ok = false;
    std::string detail;
};
InstallOutcome install_from_folder(const UpdaterConfig& config,
                                   const std::filesystem::path& package);

// Keeps the current and previous versions; removes older version folders
// that carry the marker, and everything left in the staging area.
void apply_retention(const UpdaterConfig& config, const InstallState& state);

} // namespace tdur::launcher
