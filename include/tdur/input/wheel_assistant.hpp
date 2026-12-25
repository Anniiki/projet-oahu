#pragma once

// Steps by which the player sets a wheel up (NEW POLICY of this project):
// one control asked at a time, each learnt by wheel_map's Learner.
// No text and no window here: the launcher shows what this says.

#include "tdur/input/wheel_map.hpp"

namespace tdur::input::wheel {

enum class Note : std::uint8_t {
    none,
    already_used, // the control moved already gives another command
    unplugged,    // one of the devices no longer answers
};

class Assistant {
  public:
    // `force_percent` is kept from the former setup.
    Assistant(std::vector<DeviceKey> devices, std::uint8_t force_percent);

    // `states`: one entry per device given above, in that order.
    void observe(States states, std::uint64_t now_ms) noexcept;
    // Leaves a control out. Refused for what driving needs. Without a first
    // gear, the other gears are not asked.
    bool skip() noexcept;
    // Asks the control before again, forgetting what it had learnt.
    bool back() noexcept;

    [[nodiscard]] bool finished() const noexcept { return step_ >= kSteps; }
    // Of the step under way; meaningless once finished.
    [[nodiscard]] Control control() const noexcept;
    [[nodiscard]] bool can_skip() const noexcept;
    [[nodiscard]] std::size_t step() const noexcept { return step_; }
    [[nodiscard]] float travel() const noexcept { return learner_.travel(); }
    [[nodiscard]] Note note() const noexcept { return note_; }
    // The other command, with Note::already_used.
    [[nodiscard]] Control used_by() const noexcept { return used_by_; }
    // What was learnt, without the devices that give nothing.
    [[nodiscard]] WheelSetup setup() const;

    static constexpr std::size_t kSteps = kControls;

  private:
    void begin(std::size_t step) noexcept;
    void next() noexcept;

    WheelSetup setup_;
    std::size_t step_ = 0;
    Learner learner_;
    std::array<bool, kSteps> passed_{}; // not asked, or given by another step
    Note note_ = Note::none;
    Control used_by_{};
};

} // namespace tdur::input::wheel
