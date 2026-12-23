#include "tdur/game/fixed_step_pump.hpp"

#include <utility>

namespace tdur::game {
namespace {
FixedStepPumpError convert(FixedStepError error) {
    switch (error) {
    case FixedStepError::invalid_frequency:
        return FixedStepPumpError::invalid_frequency;
    case FixedStepError::incompatible_frequency_range:
        return FixedStepPumpError::incompatible_frequency_range;
    case FixedStepError::negative_elapsed:
        return FixedStepPumpError::negative_elapsed;
    case FixedStepError::elapsed_overflow:
        return FixedStepPumpError::elapsed_overflow;
    }
    return FixedStepPumpError::invalid_frequency;
}
} // namespace

std::expected<FixedStepPump, FixedStepPumpError>
FixedStepPump::create(FixedStepPumpConfig config) {
    if (config.max_ticks_per_pump == 0)
        return std::unexpected(FixedStepPumpError::invalid_budget);
    auto scheduler = FixedStepScheduler::create(config.steps);
    if (!scheduler)
        return std::unexpected(convert(scheduler.error()));
    return FixedStepPump(std::move(*scheduler), config);
}

FixedStepPump::FixedStepPump(FixedStepScheduler scheduler,
                             FixedStepPumpConfig config)
    : scheduler_(std::move(scheduler)), config_(config) {}

std::expected<FixedStepPumpReport, FixedStepPumpError>
FixedStepPump::pump(std::chrono::nanoseconds elapsed, bool explicitly_paused,
                    FixedStepSink& sink) {
    if (const auto accepted = scheduler_.advance(elapsed, explicitly_paused);
        !accepted)
        return std::unexpected(convert(accepted.error()));
    FixedStepPumpReport report;
    ++stats_.pumps;
    // Counters are updated before each call: a tick is consumed once it is
    // claimed, whether or not the sink returns normally.
    const auto record = [&] {
        stats_.max_physics_per_pump =
            std::max(stats_.max_physics_per_pump, report.physics_ticks);
        ++stats_.physics_per_pump[std::min<std::size_t>(
            report.physics_ticks, stats_.physics_per_pump.size() - 1)];
    };
    try {
        for (std::uint32_t work = 0; work < config_.max_ticks_per_pump;
             ++work) {
            const auto tick = scheduler_.next_tick();
            if (!tick)
                break;
            if (tick->domain == SimulationDomain::logic) {
                ++report.logic_ticks;
                ++stats_.logic_ticks;
                sink.logic_tick(*tick);
            } else {
                ++report.physics_ticks;
                ++stats_.physics_ticks;
                sink.physics_tick(*tick);
            }
        }
    } catch (...) {
        record();
        throw;
    }
    record();
    report.snapshot = scheduler_.snapshot();
    if (report.snapshot.pending_physics || report.snapshot.pending_logic)
        ++stats_.pumps_left_behind;
    stats_.max_pending_physics =
        std::max(stats_.max_pending_physics, report.snapshot.pending_physics);
    return report;
}

} // namespace tdur::game
