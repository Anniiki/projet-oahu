#pragma once

// The launcher's wheel page: the words of the assistant, the
// thread that reads the devices and the setup kept in etat\volant.txt. The
// window draws it (ui_window.cpp).

#include "tdur/input/wheel_assistant.hpp"
#include "tdur/input/wheel_devices.hpp"
#include "tdur/launcher/ui_model.hpp"

#include <filesystem>
#include <future>
#include <memory>
#include <string>
#include <vector>

namespace tdur::launcher {

// What the player is asked to do, then the short name of a control.
Text wheel_step_text(input::wheel::Control control);
Text wheel_control_name(input::wheel::Control control);

class WheelPage {
  public:
    // `error`: why a setup that is there was not read; empty otherwise.
    void load(const std::filesystem::path& root, std::string& error);
    // The devices are read only while the page is shown.
    void show();
    void hide();
    [[nodiscard]] bool shown() const { return watcher_ != nullptr; }

    void start();
    void stop() { assistant_.reset(); }
    void skip();
    void back();
    // The strength of the forces, in percent, kept with the setup.
    bool set_force(unsigned percent, std::string& error);
    // Forgets the setup: its file goes too.
    bool forget(std::string& error);
    // Reads the devices once and moves the assistant on; what the page shows
    // goes into the state. False with `error` when the setup it finished was
    // not kept.
    bool poll(UiState& state, std::uint64_t now_ms, std::string& error);

    [[nodiscard]] const input::wheel::Assistant* assistant() const {
        return assistant_ ? &*assistant_ : nullptr;
    }
    [[nodiscard]] const input::wheel::Commands& commands() const {
        return commands_;
    }
    [[nodiscard]] const std::optional<input::wheel::WheelSetup>& setup() const {
        return setup_;
    }
    // For a preview: states given instead of devices.
    void preview(UiState& state, std::vector<input::wheel::DeviceInfo> devices,
                 std::optional<input::wheel::WheelSetup> setup,
                 const std::vector<input::wheel::DeviceState>& states,
                 bool assistant);

  private:
    void take(UiState& state, const input::wheel::Snapshot& now);
    bool keep(std::string& error);

    std::filesystem::path file_;
    std::optional<input::wheel::WheelSetup> setup_;
    std::unique_ptr<input::wheel::Reader> reader_;
    std::unique_ptr<input::wheel::Watcher> watcher_;
    std::vector<std::future<void>> closing_; // waited for with the page
    std::optional<input::wheel::Assistant> assistant_;
    std::vector<input::wheel::DeviceKey> asked_; // the assistant's devices
    std::vector<input::wheel::DeviceInfo> devices_;
    input::wheel::Commands commands_{};
};

} // namespace tdur::launcher
