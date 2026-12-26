#include "wheel_page.hpp"

#include "tdur/launcher/platform.hpp"

#include <algorithm>
#include <chrono>
#include <system_error>
#include <utility>

namespace tdur::launcher {
namespace {

namespace wheel = input::wheel;
using wheel::Control;

struct Words {
    Control control;
    Text step;
    Text name;
};

constexpr Words kWords[] = {
    {Control::steer_left,
     {"Volant droit, pieds levés. Tournez à fond à gauche, puis revenez au "
      "centre",
      "Wheel straight, feet off the pedals. Turn fully left, then back to "
      "the centre"},
     {"Direction à gauche", "Steering left"}},
    {Control::steer_right,
     {"Tournez le volant à fond à droite, puis ramenez-le au centre",
      "Turn the wheel fully right, then bring it back to the centre"},
     {"Direction à droite", "Steering right"}},
    {Control::throttle,
     {"Appuyez à fond sur l'accélérateur, puis relâchez",
      "Press the throttle all the way, then release it"},
     {"Accélérateur", "Throttle"}},
    {Control::brake,
     {"Appuyez à fond sur le frein, puis relâchez",
      "Press the brake all the way, then release it"},
     {"Frein", "Brake"}},
    {Control::clutch,
     {"Appuyez à fond sur l'embrayage, puis relâchez. Pas d'embrayage ? "
      "Passez",
      "Press the clutch all the way, then release it. No clutch? Skip"},
     {"Embrayage", "Clutch"}},
    {Control::handbrake,
     {"Tirez puis relâchez le frein à main, ou appuyez sur un bouton",
      "Pull then release the handbrake, or press a button for it"},
     {"Frein à main", "Handbrake"}},
    {Control::shift_up,
     {"Montez un rapport : palette de droite, levier séquentiel ou bouton",
      "Shift up: right paddle, sequential shifter or button"},
     {"Rapport supérieur", "Shift up"}},
    {Control::shift_down,
     {"Descendez un rapport : palette de gauche, levier séquentiel ou "
      "bouton",
      "Shift down: left paddle, sequential shifter or button"},
     {"Rapport inférieur", "Shift down"}},
    {Control::gear_reverse,
     {"Levier en H : engagez la marche arrière",
      "H-pattern shifter: engage reverse"},
     {"Marche arrière", "Reverse"}},
    {Control::gear_1,
     {"Levier en H : engagez la 1re. Pas de levier ? Passez, c'est "
      "terminé",
      "H-pattern shifter: engage 1st. No shifter? Skip, and it is "
      "done"},
     {"1re vitesse", "1st gear"}},
    {Control::gear_2,
     {"Levier en H : engagez la 2e", "H-pattern shifter: engage 2nd"},
     {"2e vitesse", "2nd gear"}},
    {Control::gear_3,
     {"Levier en H : engagez la 3e", "H-pattern shifter: engage 3rd"},
     {"3e vitesse", "3rd gear"}},
    {Control::gear_4,
     {"Levier en H : engagez la 4e", "H-pattern shifter: engage 4th"},
     {"4e vitesse", "4th gear"}},
    {Control::gear_5,
     {"Levier en H : engagez la 5e", "H-pattern shifter: engage 5th"},
     {"5e vitesse", "5th gear"}},
    {Control::gear_6,
     {"Levier en H : engagez la 6e", "H-pattern shifter: engage 6th"},
     {"6e vitesse", "6th gear"}},
    {Control::gear_7,
     {"Levier en H : engagez la 7e. Six vitesses ? Passez",
      "H-pattern shifter: engage 7th. Six gears? Skip"},
     {"7e vitesse", "7th gear"}},
    {Control::camera,
     {"Appuyez sur le bouton pour changer de caméra",
      "Press the button to change the camera"},
     {"Caméra", "Camera"}},
    {Control::look_back,
     {"Appuyez sur le bouton pour regarder derrière",
      "Press the button to look back"},
     {"Regarder derrière", "Look back"}},
    {Control::horn,
     {"Appuyez sur le bouton du klaxon", "Press the button for the horn"},
     {"Klaxon", "Horn"}},
    {Control::lights,
     {"Appuyez sur le bouton des phares",
      "Press the button for the headlights"},
     {"Phares", "Headlights"}},
    {Control::pause,
     {"Appuyez sur le bouton de pause", "Press the button to pause"},
     {"Pause", "Pause"}},
    {Control::confirm,
     {"Dans les menus : appuyez sur le bouton pour valider",
      "In the menus: press the button to confirm"},
     {"Valider", "Confirm"}},
    {Control::cancel,
     {"Dans les menus : appuyez sur le bouton pour revenir en arrière",
      "In the menus: press the button to go back"},
     {"Retour", "Back"}},
    {Control::up,
     {"Dans les menus : appuyez vers le haut. Une croix donne les quatre "
      "directions",
      "In the menus: press up. A D-pad gives the four directions"},
     {"Haut", "Up"}},
    {Control::down,
     {"Dans les menus : appuyez vers le bas", "In the menus: press down"},
     {"Bas", "Down"}},
    {Control::left,
     {"Dans les menus : appuyez vers la gauche", "In the menus: press left"},
     {"Gauche", "Left"}},
    {Control::right,
     {"Dans les menus : appuyez vers la droite", "In the menus: press right"},
     {"Droite", "Right"}},
};
static_assert(std::size(kWords) == wheel::kControls);

const Words* words_of(Control control) {
    const auto found = std::find_if(
        std::begin(kWords), std::end(kWords),
        [control](const Words& words) { return words.control == control; });
    return found == std::end(kWords) ? nullptr : &*found;
}

// The system's DirectInput, never one dropped beside the launcher.
wheel::CreateDirectInput system_direct_input() {
    static const auto create = [] {
        const HMODULE library = LoadLibraryExW(L"dinput8.dll", nullptr,
                                               LOAD_LIBRARY_SEARCH_SYSTEM32);
        return library == nullptr ? nullptr
                                  : reinterpret_cast<wheel::CreateDirectInput>(
                                        reinterpret_cast<void*>(GetProcAddress(
                                            library, "DirectInput8Create")));
    }();
    return create;
}

// The states of the devices `keys` names, in their order.
std::vector<std::optional<wheel::DeviceState>>
states_of(const wheel::Snapshot& now,
          const std::vector<wheel::DeviceKey>& keys) {
    std::vector<std::optional<wheel::DeviceState>> states(keys.size());
    for (std::size_t i = 0; i < keys.size(); ++i)
        for (std::size_t d = 0; d < now.devices.size(); ++d)
            if (now.devices[d].key == keys[i] && d < now.states.size())
                states[i] = now.states[d];
    return states;
}

} // namespace

Text wheel_step_text(Control control) {
    const auto* words = words_of(control);
    return words == nullptr ? Text{} : words->step;
}

Text wheel_control_name(Control control) {
    const auto* words = words_of(control);
    return words == nullptr ? Text{} : words->name;
}

void WheelPage::load(const std::filesystem::path& root, std::string& error) {
    file_ = root / L"etat" / L"volant.txt";
    error.clear();
    setup_.reset();
    std::error_code ignored;
    if (!std::filesystem::exists(file_, ignored))
        return;
    std::string text;
    if (!read_small_file(file_, wheel::kSetupBytes, text, error))
        return;
    auto setup = wheel::read_setup(text);
    if (!setup) {
        error = setup.error();
        return;
    }
    setup_ = std::move(*setup);
    reader_ = std::make_unique<wheel::Reader>(*setup_);
}

void WheelPage::show() {
    if (watcher_ == nullptr)
        watcher_ =
            std::make_unique<wheel::Watcher>(system_direct_input(), nullptr);
}

void WheelPage::hide() {
    // A slow driver may hold the end of a listing: leaving the page never
    // waits, only the end of the launcher does. Without a thread left, the
    // devices are closed here.
    if (watcher_ != nullptr) {
        try {
            std::erase_if(closing_, [](const std::future<void>& one) {
                return one.wait_for(std::chrono::seconds(0)) ==
                       std::future_status::ready;
            });
            closing_.push_back(std::async(
                std::launch::async,
                [last = std::move(watcher_)]() mutable { last.reset(); }));
        } catch (const std::system_error&) {
            watcher_.reset();
        }
    }
    assistant_.reset();
    devices_.clear();
    commands_ = {};
}

void WheelPage::start() {
    if (devices_.empty())
        return;
    asked_.clear();
    for (const auto& device : devices_)
        asked_.push_back(device.key);
    assistant_.emplace(asked_, setup_ ? setup_->force_percent
                                      : wheel::WheelSetup{}.force_percent);
}

void WheelPage::skip() {
    if (assistant_)
        assistant_->skip();
}

void WheelPage::back() {
    if (assistant_)
        assistant_->back();
}

bool WheelPage::set_force(unsigned percent, std::string& error) {
    if (!setup_)
        return true;
    auto setup = *setup_;
    setup.force_percent = static_cast<std::uint8_t>(std::min(percent, 100u));
    if (!write_file_atomically(file_, wheel::write_setup(setup), error))
        return false;
    setup_ = std::move(setup);
    return true;
}

bool WheelPage::forget(std::string& error) {
    std::error_code failed;
    std::filesystem::remove(file_, failed);
    if (failed) {
        error = failed.message();
        return false;
    }
    setup_.reset();
    reader_.reset();
    commands_ = {};
    return true;
}

bool WheelPage::keep(std::string& error) {
    auto setup = assistant_->setup();
    assistant_.reset();
    if (!write_file_atomically(file_, wheel::write_setup(setup), error))
        return false;
    setup_ = std::move(setup);
    reader_ = std::make_unique<wheel::Reader>(*setup_);
    return true;
}

void WheelPage::take(UiState& state, const wheel::Snapshot& now) {
    devices_ = now.devices;
    state.wheel_devices.clear();
    for (const auto& device : devices_)
        state.wheel_devices.push_back(device.name);
    if (reader_ != nullptr)
        commands_ = reader_->read(states_of(now, setup_->devices));
}

bool WheelPage::poll(UiState& state, std::uint64_t now_ms, std::string& error) {
    bool kept = true;
    if (watcher_ != nullptr) {
        const auto now = watcher_->snapshot();
        take(state, now);
        if (assistant_) {
            assistant_->observe(states_of(now, asked_), now_ms);
            if (assistant_->finished())
                kept = keep(error);
        }
    }
    state.wheel_ready = setup_.has_value();
    state.wheel_force = setup_ ? setup_->force_percent : 0;
    state.wheel_running = assistant_.has_value();
    state.wheel_can_skip = assistant_ && assistant_->can_skip();
    state.wheel_can_back = assistant_ && assistant_->step() > 0;
    return kept;
}

void WheelPage::preview(UiState& state, std::vector<wheel::DeviceInfo> devices,
                        std::optional<wheel::WheelSetup> setup,
                        const std::vector<wheel::DeviceState>& states,
                        bool assistant) {
    setup_ = std::move(setup);
    if (setup_)
        reader_ = std::make_unique<wheel::Reader>(*setup_);
    wheel::Snapshot now;
    now.devices = std::move(devices);
    for (const auto& one : states)
        now.states.emplace_back(one);
    // A reading at rest first: a pedal counts from there.
    auto rest = now;
    if (setup_)
        for (const auto& source : setup_->sources)
            if (source && source->kind == wheel::SourceKind::axis &&
                source->device < rest.states.size())
                rest.states[source->device]->axes[source->index] = source->rest;
    take(state, rest);
    take(state, now);
    if (assistant)
        start();
    std::string ignored;
    poll(state, 0, ignored);
}

} // namespace tdur::launcher
