// Fixed-step service loop of the native client: frame-rate
// independence, exact 90 Hz deadlines, budget and visible debt, pause,
// errors and dated pose sampling. Synthetic integrators only.
#include "tdur/game/fixed_step_pump.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <vector>

using namespace tdur::game;
using namespace std::chrono_literals;

namespace {
unsigned checks = 0;
unsigned failures = 0;
void check(bool value, const char* description) {
    ++checks;
    if (!value) {
        ++failures;
        std::cerr << "FAIL " << description << '\n';
    }
}

// A body under constant acceleration integrated at each physics tick, and a
// logic counter. Its final state must not depend on the frame rate.
struct Ball final : FixedStepSink {
    double x = 0, v = 0;
    std::uint64_t logic = 0, physics = 0;
    std::uint64_t last_physics_index = 0, last_logic_index = 0;
    bool order_ok = true;
    bool exact_90 = true;
    double last_deadline = -1;
    PoseHistory<double> history;
    // The initial state is the pose of date zero.
    Ball() { history.push(0.0, 0.0); }
    void logic_tick(const SimulationTick& tick) override {
        ++logic;
        order_ok = order_ok && tick.index == last_logic_index + 1 &&
                   tick.deadline_seconds() >= last_deadline;
        last_logic_index = tick.index;
        last_deadline = tick.deadline_seconds();
    }
    void physics_tick(const SimulationTick& tick) override {
        ++physics;
        order_ok = order_ok && tick.index == last_physics_index + 1 &&
                   tick.deadline_seconds() >= last_deadline;
        // 90 Hz exactly: deadline k/90 s, k = index, on 180 quanta/s.
        exact_90 = exact_90 && tick.frequency_hz == 90 &&
                   tick.quanta_per_second == 180 &&
                   tick.deadline_quanta == 2 * tick.index;
        last_physics_index = tick.index;
        last_deadline = tick.deadline_seconds();
        const double dt = tick.delta_seconds();
        v += 3.0 * dt;
        x += v * dt;
        history.push(tick.deadline_seconds(), 7.5 * tick.deadline_seconds());
    }
};

double Lerp(double a, double b, double alpha) { return a + (b - a) * alpha; }

void frame_rates() {
    struct Result {
        double x, v;
        std::uint64_t physics, logic;
    };
    std::vector<Result> results;
    for (const double fps : {20.0, 60.0, 144.0, 240.0, 500.0, 1000.0}) {
        auto pump = FixedStepPump::create();
        check(bool(pump), "default pump is created (90/60 Hz)");
        if (!pump)
            return;
        Ball ball;
        const auto frames = std::int64_t(std::llround(120.0 * fps));
        std::int64_t sent = 0;
        bool presentation_exact = true;
        std::uint64_t presented = 0;
        for (std::int64_t f = 1; f <= frames; ++f) {
            // Integer nanosecond schedule of the frame boundaries.
            const auto target = std::int64_t(
                std::llround(double(f) * 120'000'000'000.0 / double(frames)));
            const auto report = pump->pump(
                std::chrono::nanoseconds(target - sent), false, ball);
            sent = target;
            check(bool(report), "frame interval accepted");
            if (!report)
                return;
            if (const auto when = report->snapshot.presentation_seconds) {
                const auto sample = ball.history.sample(*when, Lerp);
                if (sample) {
                    ++presented;
                    presentation_exact =
                        presentation_exact && !sample->held &&
                        std::abs(sample->pose - 7.5 * *when) < 1e-9;
                }
            }
        }
        check(ball.physics == 10'800 && ball.logic == 7'200,
              "120 s give 10 800 physics and 7 200 logic ticks");
        check(ball.order_ok, "ticks arrive in calendar order");
        check(ball.exact_90, "physics deadlines are k/90 s exactly");
        check(presented > 0 && presentation_exact,
              "linear motion sampled at the presentation date is exact");
        check(pump->stats().physics_ticks == 10'800 &&
                  pump->stats().pumps == std::uint64_t(frames) &&
                  pump->stats().pumps_left_behind == 0,
              "stats count every tick, no pump left debt");
        results.push_back({ball.x, ball.v, ball.physics, ball.logic});
        if (fps == 60.0) {
            const auto& bins = pump->stats().physics_per_pump;
            check(bins[1] == bins[2] && bins[1] + bins[2] == 7'200 &&
                      pump->stats().max_physics_per_pump == 2,
                  "60 FPS alternates one and two physics ticks");
        }
        if (fps == 144.0) {
            const auto& bins = pump->stats().physics_per_pump;
            check(bins[0] + bins[1] == std::uint64_t(frames) &&
                      bins[1] == 10'800,
                  "144 FPS runs zero or one physics tick per frame");
        }
    }
    bool identical = true;
    for (const auto& r : results)
        identical =
            identical && r.x == results.front().x && r.v == results.front().v;
    check(identical, "final state is bit-identical at every frame rate");
    const double t = 120.0;
    check(std::abs(results.front().v - 3.0 * t) < 1e-6,
          "velocity matches the constant acceleration");
}

void jitter_and_eleven_ms() {
    // 11 ms frames (90.909 Hz) must not become 91 physics steps per second.
    auto pump = FixedStepPump::create();
    Ball ball;
    for (int i = 0; i < 91; ++i)
        (void)pump->pump(11ms, false, ball);
    check(ball.physics == 90, "91 frames of 11 ms (1.001 s) give 90 steps");
    auto precise = FixedStepPump::create();
    Ball before;
    (void)precise->pump(11'111'111ns, false, before);
    check(before.physics == 0,
          "11 111 111 ns stays below the first 1/90 s deadline");
    (void)precise->pump(1ns, false, before);
    check(before.physics == 1, "11 111 112 ns reaches the first deadline");

    // Irregular frames, 2 to 37 ms, over 60 s of wall time.
    auto irregular = FixedStepPump::create();
    Ball ball2;
    std::uint64_t state = 0x9e3779b97f4a7c15ULL;
    std::int64_t total = 0;
    while (total < 60'000'000'000LL) {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        auto step = std::int64_t(2'000'000 + (state >> 33) % 35'000'000);
        step = std::min(step, 60'000'000'000LL - total);
        total += step;
        (void)irregular->pump(std::chrono::nanoseconds(step), false, ball2);
    }
    check(ball2.physics == 5'400 && ball2.logic == 3'600,
          "irregular frames over 60 s give 5 400 physics ticks");
}

void stall_budget_and_pause() {
    FixedStepPumpConfig config;
    config.max_ticks_per_pump = 8;
    auto pump = FixedStepPump::create(config);
    Ball ball;
    const auto first = pump->pump(2s, false, ball);
    check(first && first->physics_ticks + first->logic_ticks == 8,
          "a 2 s stall runs the budget of 8 ticks");
    check(first &&
              first->snapshot.pending_physics + first->snapshot.pending_logic ==
                  292,
          "292 ticks stay due and visible");
    check(first && !first->snapshot.presentation_seconds,
          "no presentation date while behind");
    int calls = 1;
    while (true) {
        const auto report = pump->pump(0ns, false, ball);
        ++calls;
        if (!report || report->snapshot.caught_up())
            break;
    }
    check(ball.physics == 180 && ball.logic == 120,
          "the debt is drained without adding time");
    check(calls == 38, "drained by 38 calls of 8 ticks (300 = 37*8 + 4)");
    check(pump->stats().pumps_left_behind == 37 &&
              pump->stats().max_pending_physics == 175,
          "pumps that left debt and the largest physics debt are counted");

    const auto paused = pump->pump(5s, true, ball);
    check(paused && paused->physics_ticks == 0 && paused->logic_ticks == 0,
          "a paused interval runs no tick");
    check(paused && paused->snapshot.wall_elapsed == 7s &&
              paused->snapshot.active_elapsed == 2s,
          "pause advances wall time only");
    // 100 ms of resumed time: 9 physics and 6 logic ticks, over two pumps
    // with this budget of 8.
    const auto resumed = pump->pump(100ms, false, ball);
    const auto rest = pump->pump(0ns, false, ball);
    check(resumed && rest &&
              resumed->physics_ticks + rest->physics_ticks == 9 &&
              rest->snapshot.caught_up() && ball.physics == 189,
          "resumed time runs its own ticks only");
}

struct Thrower final : FixedStepSink {
    int physics = 0;
    void logic_tick(const SimulationTick&) override {}
    void physics_tick(const SimulationTick& tick) override {
        ++physics;
        if (tick.index == 2)
            throw std::runtime_error("synthetic");
    }
};

void errors() {
    FixedStepPumpConfig zero;
    zero.max_ticks_per_pump = 0;
    check(!FixedStepPump::create(zero) &&
              FixedStepPump::create(zero).error() ==
                  FixedStepPumpError::invalid_budget,
          "a zero budget is refused");
    FixedStepPumpConfig bad;
    bad.steps.physics_hz = 0;
    check(!FixedStepPump::create(bad) &&
              FixedStepPump::create(bad).error() ==
                  FixedStepPumpError::invalid_frequency,
          "a zero frequency is refused");

    auto pump = FixedStepPump::create();
    Ball ball;
    (void)pump->pump(50ms, false, ball);
    const auto before = pump->snapshot();
    const auto negative = pump->pump(-1ns, false, ball);
    check(!negative && negative.error() == FixedStepPumpError::negative_elapsed,
          "a negative interval is refused");
    const auto after = pump->snapshot();
    check(after.active_elapsed == before.active_elapsed &&
              after.physics_ticks == before.physics_ticks &&
              pump->stats().pumps == 1,
          "a refused interval changes nothing");

    auto throwing = FixedStepPump::create();
    Thrower sink;
    bool thrown = false;
    try {
        (void)throwing->pump(40ms, false, sink);
    } catch (const std::runtime_error&) {
        thrown = true;
    }
    check(thrown, "a sink exception propagates");
    check(throwing->stats().physics_ticks == 2 && sink.physics == 2,
          "the throwing tick stays consumed and counted");
    (void)throwing->pump(0ns, false, sink);
    check(sink.physics == 3, "the next pump continues with tick 3");
}

void history() {
    PoseHistory<double, 4> h;
    check(!h.sample(1.0, Lerp), "an empty history gives no sample");
    h.push(1.0, 10.0);
    h.push(2.0, 20.0);
    const auto mid = h.sample(1.25, Lerp);
    check(mid && !mid->held && std::abs(mid->pose - 12.5) < 1e-12,
          "interpolation between the bracketing poses");
    const auto early = h.sample(0.5, Lerp);
    check(early && early->held && early->pose == 10.0,
          "before the oldest pose: held, not extrapolated");
    const auto late = h.sample(3.0, Lerp);
    check(late && late->held && late->pose == 20.0,
          "after the newest pose: held, not extrapolated");
    for (int i = 3; i <= 9; ++i)
        h.push(double(i), double(i) * 10);
    check(h.size() == 4, "capacity bounds the history");
    const auto wrapped = h.sample(8.5, Lerp);
    check(wrapped && std::abs(wrapped->pose - 85.0) < 1e-12,
          "ring order survives wrapping");
    const auto oldest = h.sample(5.0, Lerp);
    check(oldest && oldest->held && oldest->pose == 60.0,
          "dropped poses are no longer bracketed");
    h.push(4.0, 1.0);
    check(h.size() == 1 && h.latest() == 1.0,
          "a non-increasing time starts a new history");
    h.invalidate();
    check(h.size() == 0 && !h.latest(), "invalidate clears the history");
}
} // namespace

int main() {
    frame_rates();
    jitter_and_eleven_ms();
    stall_budget_and_pause();
    errors();
    history();
    std::cout << checks - failures << '/' << checks << " checks passed\n";
    return failures == 0 ? 0 : 1;
}
