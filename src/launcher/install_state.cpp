#include "tdur/launcher/install_state.hpp"

#include "tdur/launcher/json.hpp"

#include <algorithm>
#include <initializer_list>
#include <utility>

namespace tdur::launcher {
namespace {

using json::Value;

std::optional<std::string_view> string_of(const Value& object,
                                          std::string_view key) {
    const auto* value = json::find(object, key);
    return value ? json::as_string(*value) : std::nullopt;
}

std::optional<std::uint64_t> unsigned_of(const Value& object,
                                         std::string_view key) {
    const auto* value = json::find(object, key);
    return value ? json::as_unsigned(*value) : std::nullopt;
}

bool only(const Value& object,
          std::initializer_list<std::string_view> allowed) {
    if (object.kind != Value::Kind::object)
        return false;
    for (const auto& member : object.members) {
        if (std::find(allowed.begin(), allowed.end(),
                      std::string_view(member.key)) == allowed.end())
            return false;
    }
    return true;
}

bool is_channel_name(std::string_view text) {
    if (text.empty() || text.size() > 32)
        return false;
    for (const char c : text) {
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'))
            return false;
    }
    return true;
}

bool is_reason(std::string_view text) { return is_channel_name(text); }

StateRead refuse(std::string_view detail) {
    StateRead result;
    result.error = "state-invalid: ";
    result.error += detail;
    return result;
}

} // namespace

StateRead read_state(std::string_view text) {
    const auto parsed = json::parse(text, {64 * 1024, 4});
    if (!parsed.value)
        return refuse("not JSON");
    const auto& root = *parsed.value;
    if (!only(root, {"schema", "channel", "current", "current_sequence",
                     "previous", "previous_sequence", "state", "trial_starts",
                     "trial_inconclusive", "highest_sequence",
                     "highest_version", "refused"}))
        return refuse("unexpected members");
    InstallState state;
    const auto schema = unsigned_of(root, "schema");
    if (!schema || *schema != 1)
        return refuse("schema");
    const auto channel = string_of(root, "channel");
    if (!channel || !is_channel_name(*channel))
        return refuse("channel");
    state.channel = *channel;
    const auto current_text = string_of(root, "current");
    const auto current =
        current_text ? parse_version(*current_text) : std::nullopt;
    const auto current_sequence = unsigned_of(root, "current_sequence");
    if (!current || !current_sequence || *current_sequence == 0)
        return refuse("current");
    state.current = *current;
    state.current_sequence = *current_sequence;
    const auto* previous = json::find(root, "previous");
    if (previous == nullptr)
        return refuse("previous");
    if (previous->kind != Value::Kind::null) {
        const auto previous_text = json::as_string(*previous);
        const auto version =
            previous_text ? parse_version(*previous_text) : std::nullopt;
        const auto previous_sequence = unsigned_of(root, "previous_sequence");
        if (!version || !previous_sequence || *previous_sequence == 0 ||
            *version == state.current)
            return refuse("previous");
        state.previous = *version;
        state.previous_sequence = *previous_sequence;
    } else if (json::find(root, "previous_sequence") != nullptr) {
        return refuse("previous_sequence without previous");
    }
    const auto slot = string_of(root, "state");
    if (slot && *slot == "confirmed")
        state.state = SlotState::confirmed;
    else if (slot && *slot == "trial")
        state.state = SlotState::trial;
    else
        return refuse("state");
    const auto starts = unsigned_of(root, "trial_starts");
    const auto inconclusive = unsigned_of(root, "trial_inconclusive");
    if (!starts || !inconclusive || *starts > 1000 || *inconclusive > 1000)
        return refuse("trial counters");
    state.trial_starts = static_cast<std::uint32_t>(*starts);
    state.trial_inconclusive = static_cast<std::uint32_t>(*inconclusive);
    const auto highest = unsigned_of(root, "highest_sequence");
    if (!highest || *highest < state.current_sequence)
        return refuse("highest_sequence");
    state.highest_sequence = *highest;
    const auto highest_text = string_of(root, "highest_version");
    const auto highest_version =
        highest_text ? parse_version(*highest_text) : std::nullopt;
    if (!highest_version)
        return refuse("highest_version");
    state.highest_version = *highest_version;
    const auto* refused = json::find(root, "refused");
    if (refused == nullptr || refused->kind != Value::Kind::array ||
        refused->items.size() > kMaxRefusedReleases)
        return refuse("refused");
    for (const auto& item : refused->items) {
        if (!only(item, {"version", "sequence", "reason"}))
            return refuse("refused entry");
        const auto version_text = string_of(item, "version");
        const auto version =
            version_text ? parse_version(*version_text) : std::nullopt;
        const auto sequence = unsigned_of(item, "sequence");
        const auto reason = string_of(item, "reason");
        if (!version || !sequence || !reason || !is_reason(*reason))
            return refuse("refused entry");
        state.refused.push_back({*version, *sequence, std::string(*reason)});
    }
    StateRead result;
    result.state = std::move(state);
    return result;
}

std::string write_state(const InstallState& state) {
    std::string text = "{\n  \"schema\": 1,\n  \"channel\": ";
    text += json::quote(state.channel);
    text += ",\n  \"current\": ";
    text += json::quote(to_string(state.current));
    text += ",\n  \"current_sequence\": ";
    text += std::to_string(state.current_sequence);
    text += ",\n  \"previous\": ";
    if (state.previous) {
        text += json::quote(to_string(*state.previous));
        text += ",\n  \"previous_sequence\": ";
        text += std::to_string(state.previous_sequence);
    } else {
        text += "null";
    }
    text += ",\n  \"state\": ";
    text += state.state == SlotState::trial ? "\"trial\"" : "\"confirmed\"";
    text += ",\n  \"trial_starts\": ";
    text += std::to_string(state.trial_starts);
    text += ",\n  \"trial_inconclusive\": ";
    text += std::to_string(state.trial_inconclusive);
    text += ",\n  \"highest_sequence\": ";
    text += std::to_string(state.highest_sequence);
    text += ",\n  \"highest_version\": ";
    text += json::quote(to_string(state.highest_version));
    text += ",\n  \"refused\": [";
    for (std::size_t i = 0; i < state.refused.size(); ++i) {
        const auto& entry = state.refused[i];
        text += i == 0 ? "\n    {" : ",\n    {";
        text += "\"version\": ";
        text += json::quote(to_string(entry.version));
        text += ", \"sequence\": ";
        text += std::to_string(entry.sequence);
        text += ", \"reason\": ";
        text += json::quote(entry.reason);
        text += "}";
    }
    text += state.refused.empty() ? "]\n}\n" : "\n  ]\n}\n";
    return text;
}

InstallState state_after_apply(const InstallState& state, const Version& next,
                               std::uint64_t sequence, bool revokes_current) {
    InstallState result = state;
    if (revokes_current) {
        result.previous.reset();
        result.previous_sequence = 0;
        result.refused.push_back(
            {state.current, state.current_sequence, "revoked"});
        if (result.refused.size() > kMaxRefusedReleases)
            result.refused.erase(result.refused.begin());
    } else {
        result.previous = state.current;
        result.previous_sequence = state.current_sequence;
    }
    result.current = next;
    result.current_sequence = sequence;
    result.state = SlotState::trial;
    result.trial_starts = 0;
    result.trial_inconclusive = 0;
    if (sequence >= state.highest_sequence) {
        result.highest_sequence = sequence;
        result.highest_version = next;
    }
    return result;
}

InstallState state_after_confirm(const InstallState& state) {
    InstallState result = state;
    result.state = SlotState::confirmed;
    result.trial_starts = 0;
    result.trial_inconclusive = 0;
    return result;
}

InstallState state_after_rollback(const InstallState& state,
                                  std::string_view reason) {
    InstallState result = state;
    if (!state.previous)
        return state_after_confirm(state);
    result.refused.push_back(
        {state.current, state.current_sequence, std::string(reason)});
    if (result.refused.size() > kMaxRefusedReleases)
        result.refused.erase(result.refused.begin());
    result.current = *state.previous;
    result.current_sequence = state.previous_sequence;
    result.previous.reset();
    result.previous_sequence = 0;
    result.state = SlotState::confirmed;
    result.trial_starts = 0;
    result.trial_inconclusive = 0;
    return result;
}

bool is_refused(const InstallState& state, const Version& version,
                std::uint64_t sequence) {
    return std::any_of(state.refused.begin(), state.refused.end(),
                       [&](const RefusedRelease& entry) {
                           return entry.version == version &&
                                  entry.sequence == sequence;
                       });
}

TrialDecision decide_trial(TrialObservation observation,
                           std::uint32_t inconclusive_so_far) {
#if defined(TDUR_LAUNCHER_FIXTURE)
    if (mutant_active("never-rollback"))
        return TrialDecision::confirm;
#endif
    switch (observation) {
    case TrialObservation::health_written:
        return TrialDecision::confirm;
    case TrialObservation::exited_without_health:
        return inconclusive_so_far + 1 >= kMaxInconclusiveTrials
                   ? TrialDecision::rollback
                   : TrialDecision::keep_trial;
    case TrialObservation::exited_with_error:
    case TrialObservation::timed_out:
    case TrialObservation::failed_to_start:
        return TrialDecision::rollback;
    }
    return TrialDecision::rollback;
}

bool trial_interrupted(const InstallState& state) {
    return state.state == SlotState::trial &&
           state.trial_starts >=
               state.trial_inconclusive + kMaxInterruptedTrials;
}

std::string_view describe(TrialObservation observation) {
    switch (observation) {
    case TrialObservation::health_written:
        return "health-written";
    case TrialObservation::exited_with_error:
        return "exited-with-error";
    case TrialObservation::exited_without_health:
        return "exited-without-health";
    case TrialObservation::timed_out:
        return "timed-out";
    case TrialObservation::failed_to_start:
        return "failed-to-start";
    }
    return "unknown";
}

Offer classify_offer(const Manifest& manifest, const InstallState& state) {
    // A sequence names one manifest: below the newest one seen, or equal to
    // it for another version, the manifest is a replay.
    bool replay = manifest.sequence < state.highest_sequence ||
                  (manifest.sequence == state.highest_sequence &&
                   manifest.version != state.highest_version);
#if defined(TDUR_LAUNCHER_FIXTURE)
    if (mutant_active("accept-replay"))
        replay = false;
#endif
    if (replay)
        return Offer::older_ignored;
    if (manifest.version == state.current)
        return Offer::up_to_date;
    if (manifest.version > state.current) {
        return is_refused(state, manifest.version, manifest.sequence)
                   ? Offer::refused_previously
                   : Offer::update;
    }
    const bool revokes_current =
        std::find(manifest.revoked.begin(), manifest.revoked.end(),
                  state.current) != manifest.revoked.end();
    if (!revokes_current)
        return Offer::older_ignored;
    return is_refused(state, manifest.version, manifest.sequence)
               ? Offer::refused_previously
               : Offer::revoked_downgrade;
}

std::string_view describe(Offer offer) {
    switch (offer) {
    case Offer::up_to_date:
        return "up-to-date";
    case Offer::update:
        return "update-available";
    case Offer::revoked_downgrade:
        return "revoked-downgrade";
    case Offer::refused_previously:
        return "refused-previously";
    case Offer::older_ignored:
        return "older-ignored";
    }
    return "unknown";
}

UpdatePlan make_plan(const Manifest& next,
                     std::span<const InstalledFile> installed) {
    UpdatePlan plan;
    for (std::size_t i = 0; i < next.files.size(); ++i) {
        const auto& file = next.files[i];
        PlanEntry entry;
        entry.manifest_index = i;
        for (const auto& local : installed) {
            if (local.size == file.size && local.sha256 == file.sha256) {
                entry.download = false;
                entry.local_path = local.path;
                break;
            }
        }
        if (entry.download)
            plan.download_bytes += file.size;
        else
            ++plan.local_copies;
        plan.entries.push_back(std::move(entry));
    }
    return plan;
}

} // namespace tdur::launcher
