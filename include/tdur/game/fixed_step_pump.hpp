#pragma once

#include "tdur/game/fixed_step.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>

namespace tdur::game {

// Fixed-step service loop of the native client. New policy of this
// project, not a routine of the original game: it drives the existing
// FixedStepScheduler (90 Hz physics, 60 Hz logic) from display frames, with
// a per-call tick budget, and keeps the measurements of the steps held.
struct FixedStepPumpConfig {
    FixedStepConfig steps{};
    // Ticks of both domains executed by one pump call at most. Remaining
    // ticks stay due in the scheduler; nothing is discarded.
    std::uint32_t max_ticks_per_pump = 24;
};

enum class FixedStepPumpError {
    invalid_frequency,
    incompatible_frequency_range,
    negative_elapsed,
    elapsed_overflow,
    invalid_budget,
};

// Receives the claimed ticks in calendar order (logic first at equal
// deadlines). A tick is claimed before its call: an exception leaves it
// consumed, as the scheduler contract requires, and is not retried.
class FixedStepSink {
  public:
    virtual ~FixedStepSink() = default;
    virtual void logic_tick(const SimulationTick& tick) = 0;
    virtual void physics_tick(const SimulationTick& tick) = 0;
};

struct FixedStepPumpReport {
    std::uint32_t physics_ticks{};
    std::uint32_t logic_ticks{};
    FixedStepSnapshot snapshot;
};

// Counters since creation. physics_per_pump[k] counts the pump calls that
// ran k physics ticks; the last bin holds k >= 7.
struct FixedStepPumpStats {
    std::uint64_t pumps{};
    std::uint64_t physics_ticks{};
    std::uint64_t logic_ticks{};
    std::uint32_t max_physics_per_pump{};
    std::uint64_t pumps_left_behind{};
    std::uint64_t max_pending_physics{};
    std::array<std::uint64_t, 8> physics_per_pump{};
};

class FixedStepPump {
  public:
    [[nodiscard]] static std::expected<FixedStepPump, FixedStepPumpError>
    create(FixedStepPumpConfig config = {});

    // Accepts one interval of a single steady clock, then runs due ticks up
    // to the budget. A rejected interval changes nothing and runs no tick.
    // Paused intervals advance wall time only (FixedStepScheduler::advance).
    [[nodiscard]] std::expected<FixedStepPumpReport, FixedStepPumpError>
    pump(std::chrono::nanoseconds elapsed, bool explicitly_paused,
         FixedStepSink& sink);

    [[nodiscard]] FixedStepSnapshot snapshot() const {
        return scheduler_.snapshot();
    }
    [[nodiscard]] const FixedStepPumpStats& stats() const noexcept {
        return stats_;
    }
    [[nodiscard]] const FixedStepPumpConfig& config() const noexcept {
        return config_;
    }

  private:
    FixedStepPump(FixedStepScheduler scheduler, FixedStepPumpConfig config);
    FixedStepScheduler scheduler_;
    FixedStepPumpConfig config_;
    FixedStepPumpStats stats_;
};

// Dated poses of one simulated object, sampled at the scheduler's common
// presentation date. Times are the tick deadlines in seconds. New policy of
// this project; the presentation never writes into simulation state.
template <class Pose, std::size_t Capacity = 8> class PoseHistory {
    static_assert(Capacity >= 2);

  public:
    // Times must increase; an older or equal time clears the history first
    // (a teleport or reset must start a new history, see invalidate()).
    void push(double time, const Pose& pose) {
        if (count_ && !(time > times_[index(count_ - 1)]))
            invalidate();
        if (count_ == Capacity) {
            first_ = (first_ + 1) % Capacity;
            --count_;
        }
        const auto slot = index(count_);
        times_[slot] = time;
        poses_[slot] = pose;
        ++count_;
    }
    void invalidate() noexcept {
        first_ = 0;
        count_ = 0;
    }
    [[nodiscard]] std::size_t size() const noexcept { return count_; }
    [[nodiscard]] std::optional<Pose> latest() const {
        if (!count_)
            return std::nullopt;
        return poses_[index(count_ - 1)];
    }

    struct Sample {
        Pose pose;
        // Before the oldest or after the newest stored pose: the nearest
        // pose is held, never extrapolated.
        bool held{};
    };
    // Interpolates between the two poses that bracket time with
    // blend(a, b, alpha), alpha in [0, 1].
    template <class Blend>
    [[nodiscard]] std::optional<Sample> sample(double time,
                                               Blend&& blend) const {
        if (!count_)
            return std::nullopt;
        if (!(time > times_[index(0)]))
            return Sample{poses_[index(0)], time < times_[index(0)]};
        for (std::size_t i = 1; i < count_; ++i) {
            const auto b = index(i);
            if (time <= times_[b]) {
                const auto a = index(i - 1);
                const double alpha = std::clamp(
                    (time - times_[a]) / (times_[b] - times_[a]), 0.0, 1.0);
                return Sample{blend(poses_[a], poses_[b], alpha), false};
            }
        }
        return Sample{poses_[index(count_ - 1)], true};
    }

  private:
    [[nodiscard]] std::size_t index(std::size_t i) const noexcept {
        return (first_ + i) % Capacity;
    }
    std::array<double, Capacity> times_{};
    std::array<Pose, Capacity> poses_{};
    std::size_t first_{};
    std::size_t count_{};
};

} // namespace tdur::game
