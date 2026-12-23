#pragma once

// Installation state and update decisions, including the
// current version pointer etat\courant.json,
// the trial of a new version started by the bootstrap, the offer made by a
// verified manifest and the files an update downloads or copies locally.

#include "tdur/launcher/basics.hpp"
#include "tdur/launcher/manifest.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tdur::launcher {

enum class SlotState { confirmed, trial };

struct RefusedRelease {
    Version version;
    std::uint64_t sequence = 0;
    std::string reason;
};

inline constexpr std::size_t kMaxRefusedReleases = 16;

struct InstallState {
    std::string channel;
    Version current;
    std::uint64_t current_sequence = 0;
    std::optional<Version> previous;
    std::uint64_t previous_sequence = 0;
    SlotState state = SlotState::confirmed;
    std::uint32_t trial_starts = 0;
    std::uint32_t trial_inconclusive = 0;
    // Highest sequence of a verified manifest and the version it named:
    // an older sequence, or the same sequence for another version, is a
    // replay.
    std::uint64_t highest_sequence = 0;
    Version highest_version;
    std::vector<RefusedRelease> refused;
};

struct StateRead {
    std::optional<InstallState> state;
    std::string error;
};

StateRead read_state(std::string_view text);
std::string write_state(const InstallState& state);

// The new version goes on trial. Normally the current version becomes the
// previous one; when the new release withdraws the current version, that
// version is refused instead and never becomes a target of a rollback.
InstallState state_after_apply(const InstallState& state, const Version& next,
                               std::uint64_t sequence, bool revokes_current);
InstallState state_after_confirm(const InstallState& state);
// Back to the previous version; the failed one is refused at its sequence.
// Requires a previous version.
InstallState state_after_rollback(const InstallState& state,
                                  std::string_view reason);
bool is_refused(const InstallState& state, const Version& version,
                std::uint64_t sequence);

// Trial of a version that has just been switched on.
enum class TrialObservation {
    health_written,
    exited_with_error,
    exited_without_health,
    timed_out,
    failed_to_start,
};
enum class TrialDecision { confirm, keep_trial, rollback };
inline constexpr std::uint32_t kMaxInconclusiveTrials = 3;

TrialDecision decide_trial(TrialObservation observation,
                           std::uint32_t inconclusive_so_far);
std::string_view describe(TrialObservation observation);

// Starts of a trial that never reached a decision (the machine froze, the
// session closed): after two of them, the bootstrap goes back without
// starting the version again.
inline constexpr std::uint32_t kMaxInterruptedTrials = 2;
bool trial_interrupted(const InstallState& state);

// What a verified manifest offers to this installation.
enum class Offer {
    up_to_date,
    update,
    revoked_downgrade,
    refused_previously,
    older_ignored,
};
Offer classify_offer(const Manifest& manifest, const InstallState& state);
std::string_view describe(Offer offer);

struct InstalledFile {
    std::string path;
    std::uint64_t size = 0;
    Sha256 sha256;
};

struct PlanEntry {
    std::size_t manifest_index = 0;
    bool download = true;
    std::string local_path; // in the current version folder
};

struct UpdatePlan {
    std::vector<PlanEntry> entries;
    std::uint64_t download_bytes = 0;
    std::size_t local_copies = 0;
};

// A file whose size and digest equal a file of the current version is copied
// locally instead of being downloaded.
UpdatePlan make_plan(const Manifest& next,
                     std::span<const InstalledFile> installed);

} // namespace tdur::launcher
