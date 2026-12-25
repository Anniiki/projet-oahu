#include "tdur/input/wheel_devices.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <utility>

namespace tdur::input::wheel {
namespace {

using namespace std::chrono_literals;
constexpr auto kReadEvery = 4ms;
constexpr auto kListEvery = 3s;
constexpr int kForceTries = 250; // a second

constexpr DWORD kAxisOffsets[kAxes] = {offsetof(DIJOYSTATE2, lX),
                                       offsetof(DIJOYSTATE2, lY),
                                       offsetof(DIJOYSTATE2, lZ),
                                       offsetof(DIJOYSTATE2, lRx),
                                       offsetof(DIJOYSTATE2, lRy),
                                       offsetof(DIJOYSTATE2, lRz),
                                       offsetof(DIJOYSTATE2, rglSlider),
                                       offsetof(DIJOYSTATE2, rglSlider) +
                                           sizeof(LONG)};
static_assert(sizeof(DIJOYSTATE2::rgbButtons) == kButtons);
static_assert(std::size(DIJOYSTATE2{}.rgdwPOV) == kHats);

// The positions of DIJOYSTATE2, each optional. Written here: the mod, which is
// itself a dinput8.dll, never links the system's library.
struct Format {
    std::array<DIOBJECTDATAFORMAT, kAxes + kHats + kButtons> objects{};
    DIDATAFORMAT format{};
    Format() {
        constexpr DWORD kOptional = 0x80000000;
        const GUID* const axes[kAxes] = {
            &GUID_XAxis,  &GUID_YAxis,  &GUID_ZAxis,  &GUID_RxAxis,
            &GUID_RyAxis, &GUID_RzAxis, &GUID_Slider, &GUID_Slider};
        std::size_t next = 0;
        for (std::size_t i = 0; i < kAxes; ++i)
            objects[next++] = {axes[i], kAxisOffsets[i],
                               kOptional | DIDFT_AXIS | DIDFT_ANYINSTANCE,
                               DIDOI_ASPECTPOSITION};
        for (std::size_t i = 0; i < kHats; ++i)
            objects[next++] = {
                &GUID_POV,
                static_cast<DWORD>(offsetof(DIJOYSTATE2, rgdwPOV) +
                                   i * sizeof(DWORD)),
                kOptional | DIDFT_POV | DIDFT_ANYINSTANCE, 0};
        for (std::size_t i = 0; i < kButtons; ++i)
            objects[next++] = {
                nullptr,
                static_cast<DWORD>(offsetof(DIJOYSTATE2, rgbButtons) + i),
                kOptional | DIDFT_BUTTON | DIDFT_ANYINSTANCE, 0};
        format.dwSize = sizeof(format);
        format.dwObjSize = sizeof(DIOBJECTDATAFORMAT);
        format.dwFlags = DIDF_ABSAXIS;
        format.dwDataSize = sizeof(DIJOYSTATE2);
        format.dwNumObjs = static_cast<DWORD>(objects.size());
        format.rgodf = objects.data();
    }
    Format(const Format&) = delete;
    Format& operator=(const Format&) = delete;
};

const DIDATAFORMAT& joystick_format() {
    static const Format format;
    return format.format;
}

std::string utf8(const wchar_t* text) {
    const int size =
        WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (size <= 1)
        return {};
    std::string out(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), size, nullptr,
                        nullptr);
    out.pop_back();
    return out;
}

struct Found {
    DIDEVICEINSTANCEW instance{};
    std::wstring path;
};

BOOL CALLBACK collect(const DIDEVICEINSTANCEW* instance, void* context) {
    static_cast<std::vector<Found>*>(context)->push_back({*instance, {}});
    return DIENUM_CONTINUE;
}

HRESULT set_word(IDirectInputDevice8W& device, REFGUID property, DWORD axis,
                 DWORD value) {
    DIPROPDWORD word{};
    word.diph.dwSize = sizeof(word);
    word.diph.dwHeaderSize = sizeof(word.diph);
    word.diph.dwObj = axis;
    word.diph.dwHow = DIPH_BYOFFSET;
    word.dwData = value;
    return device.SetProperty(property, &word.diph);
}

} // namespace

bool is_gamepad(std::uint16_t vendor, std::wstring_view path) noexcept {
    if (vendor == 0x054C || vendor == 0x057E)
        return true;
    for (std::size_t i = 0; i + 3 <= path.size(); ++i) {
        if ((path[i] == L'I' || path[i] == L'i') &&
            (path[i + 1] == L'G' || path[i + 1] == L'g') && path[i + 2] == L'_')
            return true;
    }
    return false;
}

std::vector<DeviceInfo> list_devices(IDirectInput8W& input,
                                     const std::vector<DeviceKey>* wanted) {
    std::vector<Found> found;
    if (FAILED(input.EnumDevices(DI8DEVCLASS_GAMECTRL, collect, &found,
                                 DIEDFL_ATTACHEDONLY)))
        return {};
    // Only a USB device (product GUID ending in PIDVID) has a maker and a
    // product to be known by.
    constexpr GUID kPidVid{0, 0, 0, {0x00, 0x00, 'P', 'I', 'D', 'V', 'I', 'D'}};
    std::vector<DeviceInfo> devices;
    std::vector<std::wstring> paths;
    std::vector<std::size_t> order;
    for (auto& one : found) {
        GUID family = one.instance.guidProduct;
        const DWORD identity = family.Data1;
        family.Data1 = 0;
        if (!IsEqualGUID(family, kPidVid))
            continue;
        IDirectInputDevice8W* device = nullptr;
        if (FAILED(input.CreateDevice(one.instance.guidInstance, &device,
                                      nullptr)) ||
            device == nullptr)
            continue;
        DIPROPGUIDANDPATH path{};
        path.diph.dwSize = sizeof(path);
        path.diph.dwHeaderSize = sizeof(path.diph);
        path.diph.dwHow = DIPH_DEVICE;
        const bool known =
            SUCCEEDED(device->GetProperty(DIPROP_GUIDANDPATH, &path.diph));
        DIDEVCAPS caps{};
        caps.dwSize = sizeof(caps);
        const bool force = SUCCEEDED(device->GetCapabilities(&caps)) &&
                           (caps.dwFlags & DIDC_FORCEFEEDBACK) != 0;
        device->Release();
        path.wszPath[MAX_PATH - 1] = L'\0';
        std::wstring text = known ? std::wstring(path.wszPath) : std::wstring();
        const auto vendor = LOWORD(identity);
        if (is_gamepad(vendor, text))
            continue;
        one.instance.tszProductName[MAX_PATH - 1] = L'\0';
        DeviceInfo info;
        info.key = {vendor, HIWORD(identity), 0};
        info.name = utf8(one.instance.tszProductName);
        info.driving =
            GET_DIDEVICE_TYPE(one.instance.dwDevType) == DI8DEVTYPE_DRIVING;
        info.force = force;
        info.instance = one.instance.guidInstance;
        order.push_back(devices.size());
        devices.push_back(std::move(info));
        paths.push_back(std::move(text));
    }
    std::stable_sort(order.begin(), order.end(),
                     [&](std::size_t a, std::size_t b) {
                         if (devices[a].driving != devices[b].driving)
                             return devices[a].driving;
                         return paths[a] < paths[b];
                     });
    std::vector<DeviceInfo> sorted;
    for (const auto index : order) {
        auto& info = devices[index];
        for (const auto& before : sorted)
            if (before.key.vendor == info.key.vendor &&
                before.key.product == info.key.product)
                ++info.key.rank;
        sorted.push_back(std::move(info));
    }
    if (wanted == nullptr) {
        if (sorted.size() > kMaxDevices)
            sorted.resize(kMaxDevices);
        return sorted;
    }
    std::vector<DeviceInfo> kept;
    for (const auto& key : *wanted)
        for (const auto& info : sorted)
            if (info.key == key)
                kept.push_back(info);
    return kept;
}

float next_torque(float now, float wanted) noexcept {
    if (!std::isfinite(wanted))
        wanted = 0;
    wanted = std::clamp(wanted, -1.0f, 1.0f);
    return std::clamp(wanted, now - kForceStep, now + kForceStep);
}

OpenDevice::OpenDevice(OpenDevice&& other) noexcept {
    *this = std::move(other);
}

OpenDevice& OpenDevice::operator=(OpenDevice&& other) noexcept {
    if (this != &other) {
        close();
        device_ = std::exchange(other.device_, nullptr);
        window_ = other.window_;
        force_offset_ = std::exchange(other.force_offset_, std::nullopt);
        torque_ = std::exchange(other.torque_, nullptr);
        damper_ = std::exchange(other.damper_, nullptr);
        torque_now_ = other.torque_now_;
        sent_ = std::exchange(other.sent_, std::nullopt);
        started_at_ = other.started_at_;
        no_damper_ = other.no_damper_;
        refused_ = other.refused_;
        axes_ = other.axes_;
        last_ = other.last_;
        silent_ = other.silent_;
    }
    return *this;
}

HRESULT OpenDevice::open(IDirectInput8W& input, const GUID& instance,
                         HWND window, std::optional<std::size_t> force_axis) {
    close();
    window_ = window;
    axes_.reset();
    HRESULT result = input.CreateDevice(instance, &device_, nullptr);
    if (SUCCEEDED(result) && device_ == nullptr)
        result = E_POINTER;
    if (SUCCEEDED(result))
        result = device_->SetDataFormat(&joystick_format());
    if (SUCCEEDED(result) && force_axis && *force_axis < kAxes &&
        SUCCEEDED(device_->SetCooperativeLevel(window, DISCL_BACKGROUND |
                                                           DISCL_EXCLUSIVE)))
        force_offset_ = kAxisOffsets[*force_axis];
    else if (SUCCEEDED(result))
        result = device_->SetCooperativeLevel(window, DISCL_BACKGROUND |
                                                          DISCL_NONEXCLUSIVE);
    if (FAILED(result)) {
        close();
        return result;
    }
    for (std::size_t axis = 0; axis < kAxes; ++axis) {
        DIPROPRANGE range{};
        range.diph.dwSize = sizeof(range);
        range.diph.dwHeaderSize = sizeof(range.diph);
        range.diph.dwObj = kAxisOffsets[axis];
        range.diph.dwHow = DIPH_BYOFFSET;
        range.lMin = 0;
        range.lMax = kAxisMax;
        // Refused for an axis the device does not have.
        if (FAILED(device_->SetProperty(DIPROP_RANGE, &range.diph)))
            continue;
        axes_.set(axis);
        set_word(*device_, DIPROP_DEADZONE, kAxisOffsets[axis], 0);
        set_word(*device_, DIPROP_SATURATION, kAxisOffsets[axis], 10000);
    }
    if (force_offset_) {
        // The spring of the driver would fight the forces of the game.
        DIPROPDWORD spring{};
        spring.diph.dwSize = sizeof(spring);
        spring.diph.dwHeaderSize = sizeof(spring.diph);
        spring.diph.dwHow = DIPH_DEVICE;
        spring.dwData = DIPROPAUTOCENTER_OFF;
        device_->SetProperty(DIPROP_AUTOCENTER, &spring.diph);
    }
    return S_OK;
}

std::optional<DeviceState> OpenDevice::read(bool& gone) {
    gone = false;
    if (device_ == nullptr) {
        gone = true;
        return std::nullopt;
    }
    DIJOYSTATE2 raw{};
    HRESULT result = device_->Poll();
    if (SUCCEEDED(result))
        result = device_->GetDeviceState(sizeof(raw), &raw);
    if (FAILED(result)) {
        // Not acquired yet, or lost: once more, then the next pass.
        result = device_->Acquire();
        if (result == DIERR_OTHERAPPHASPRIO && force_offset_) {
            // Another program gives the forces: read it all the same.
            without_force();
            result = device_->Acquire();
        }
        // DirectInput unloads the effects of a device it takes back.
        if (result == DI_OK)
            release_effects();
        if (SUCCEEDED(result))
            result = device_->Poll();
        if (SUCCEEDED(result))
            result = device_->GetDeviceState(sizeof(raw), &raw);
    }
    if (FAILED(result)) {
        gone = result == DIERR_UNPLUGGED || result == DIERR_INPUTLOST ||
               ++silent_ >= kSilentReads;
        return gone ? std::nullopt : last_;
    }
    silent_ = 0;
    DeviceState state;
    state.has_axis = axes_;
    const LONG values[kAxes] = {raw.lX,           raw.lY,          raw.lZ,
                                raw.lRx,          raw.lRy,         raw.lRz,
                                raw.rglSlider[0], raw.rglSlider[1]};
    for (std::size_t axis = 0; axis < kAxes; ++axis)
        state.axes[axis] = std::clamp<std::int32_t>(values[axis], 0, kAxisMax);
    for (std::size_t button = 0; button < kButtons; ++button)
        state.buttons[button] = (raw.rgbButtons[button] & 0x80) != 0;
    for (std::size_t hat = 0; hat < kHats; ++hat)
        state.hats[hat] =
            LOWORD(raw.rgdwPOV[hat]) == 0xFFFF || raw.rgdwPOV[hat] >= 36000
                ? kHatCentred
                : raw.rgdwPOV[hat];
    last_ = state;
    return state;
}

void OpenDevice::release_effects() noexcept {
    for (auto** effect : {&torque_, &damper_}) {
        if (*effect == nullptr)
            continue;
        (*effect)->Stop();
        (*effect)->Release();
        *effect = nullptr;
    }
    sent_.reset();
    torque_now_ = 0;
}

void OpenDevice::without_force() noexcept {
    release_effects();
    force_offset_.reset();
    device_->Unacquire();
    device_->SetCooperativeLevel(window_,
                                 DISCL_BACKGROUND | DISCL_NONEXCLUSIVE);
}

bool OpenDevice::push(const std::optional<Force>& wanted) noexcept {
    if (device_ == nullptr || !force_offset_)
        return false;
    if (!wanted) {
        if (sent_) {
            // Not stopped, it is told again at the next pass.
            const bool torque =
                torque_ == nullptr || SUCCEEDED(torque_->Stop());
            const bool damper =
                damper_ == nullptr || SUCCEEDED(damper_->Stop());
            if (torque && damper)
                sent_.reset();
        }
        torque_now_ = 0;
        return false;
    }
    torque_now_ = next_torque(torque_now_, wanted->torque);
    const float damping = std::isfinite(wanted->damper)
                              ? std::clamp(wanted->damper, 0.0f, 1.0f)
                              : 0.0f;
    const std::pair<LONG, LONG> next{std::lround(torque_now_ * DI_FFNOMINALMAX),
                                     std::lround(damping * DI_FFNOMINALMAX)};
    const auto now = GetTickCount64();
    const bool start = !sent_ || now - started_at_ >= kForceAgainMs;
    if (sent_ == next && !start)
        return true;

    DWORD axis = *force_offset_;
    LONG direction = 0;
    DICONSTANTFORCE constant{next.first};
    DICONDITION condition{};
    condition.lPositiveCoefficient = condition.lNegativeCoefficient =
        next.second;
    condition.dwPositiveSaturation = condition.dwNegativeSaturation =
        DI_FFNOMINALMAX;
    DIEFFECT effect{};
    effect.dwSize = sizeof(effect);
    effect.dwFlags = DIEFF_CARTESIAN | DIEFF_OBJECTOFFSETS;
    effect.dwDuration = kForceHoldMs * 1000; // microseconds
    effect.dwGain = DI_FFNOMINALMAX;
    effect.dwTriggerButton = DIEB_NOTRIGGER;
    effect.cAxes = 1;
    effect.rgdwAxes = &axis;
    effect.rglDirection = &direction;
    const auto give = [&](IDirectInputEffect*& made, REFGUID kind) {
        if (made == nullptr) {
            const HRESULT created =
                device_->CreateEffect(kind, &effect, &made, nullptr);
            if (FAILED(created) || made == nullptr) {
                made = nullptr;
                return FAILED(created) ? created : E_POINTER;
            }
            return made->Start(1, 0);
        }
        return made->SetParameters(
            &effect, DIEP_TYPESPECIFICPARAMS | (start ? DWORD(DIEP_START) : 0));
    };
    effect.cbTypeSpecificParams = sizeof(constant);
    effect.lpvTypeSpecificParams = &constant;
    if (FAILED(give(torque_, GUID_ConstantForce))) {
        // Lost for a moment, or never to be had: the reading goes on.
        release_effects();
        if (++refused_ >= kForceTries)
            without_force();
        return false;
    }
    refused_ = 0;
    effect.cbTypeSpecificParams = sizeof(condition);
    effect.lpvTypeSpecificParams = &condition;
    // Many wheels have no damper: the torque does without it.
    if (!no_damper_ && FAILED(give(damper_, GUID_Damper)))
        no_damper_ = damper_ == nullptr;
    sent_ = next;
    if (start)
        started_at_ = now;
    return true;
}

void OpenDevice::close() noexcept {
    last_.reset();
    silent_ = 0;
    release_effects();
    force_offset_.reset();
    no_damper_ = false;
    refused_ = 0;
    if (device_ == nullptr)
        return;
    device_->Unacquire();
    device_->Release();
    device_ = nullptr;
}

Watcher::Watcher(CreateDirectInput create, HWND window,
                 std::vector<DeviceKey> wanted,
                 std::optional<ForceAxis> force_axis)
    : wanted_(std::move(wanted)), force_axis_(force_axis),
      thread_([this, create, window] { run(create, window); }) {}

Watcher::~Watcher() {
    {
        const std::lock_guard lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    thread_.join();
}

Snapshot Watcher::snapshot() const {
    const std::lock_guard lock(mutex_);
    return now_;
}

void Watcher::set_force(const Force& force) {
    const std::lock_guard lock(mutex_);
    force_ = force;
    force_at_ = GetTickCount64();
}

void Watcher::stop_force() {
    const std::lock_guard lock(mutex_);
    force_.reset();
}

namespace {

struct Factory {
    IDirectInput8W* input = nullptr;
    HRESULT error = E_POINTER;
    explicit Factory(CreateDirectInput create) {
        if (create != nullptr)
            error = create(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION,
                           IID_IDirectInput8W, reinterpret_cast<void**>(&input),
                           nullptr);
        if (SUCCEEDED(error) && input == nullptr)
            error = E_POINTER;
    }
    ~Factory() {
        if (input != nullptr)
            input->Release();
    }
    Factory(const Factory&) = delete;
    Factory& operator=(const Factory&) = delete;
};

struct OwnWindow {
    HWND window = nullptr;
    ~OwnWindow() {
        if (window != nullptr)
            DestroyWindow(window);
    }
};

// Listing can hold for tens of milliseconds, or as long as a driver wants:
// on a thread and a DirectInput of its own, the wheel is read meanwhile.
class Listing {
  public:
    ~Listing() { join(); }
    [[nodiscard]] bool running() const { return thread_.joinable(); }
    void start(CreateDirectInput create, const std::vector<DeviceKey>* wanted) {
        done_ = false;
        thread_ = std::thread([this, create, wanted] {
            try {
                Factory factory(create);
                if (factory.input != nullptr)
                    found_ = list_devices(*factory.input, wanted);
            } catch (...) {
                found_.clear(); // asked again later
            }
            done_ = true;
        });
    }
    std::optional<std::vector<DeviceInfo>> take() {
        if (!running() || !done_)
            return std::nullopt;
        join();
        return std::exchange(found_, {});
    }

  private:
    void join() {
        if (thread_.joinable())
            thread_.join();
    }
    std::vector<DeviceInfo> found_;
    std::atomic<bool> done_ = false;
    std::thread thread_;
};

} // namespace

void Watcher::run(CreateDirectInput create, HWND window) noexcept {
    try {
        watch(create, window);
    } catch (...) {
        // No memory, most often. Every device is closed, the wheel let go.
        const std::lock_guard lock(mutex_);
        now_.devices.clear();
        now_.states.clear();
        now_.force = false;
        now_.error = E_OUTOFMEMORY;
        ++now_.reads;
    }
}

void Watcher::watch(CreateDirectInput create, HWND window) {
    const Factory factory(create);
    if (factory.input == nullptr) {
        const std::lock_guard lock(mutex_);
        now_.error = factory.error;
        return;
    }
    IDirectInput8W* const input = factory.input;
    // Every device needs a top level window of the process. A hidden one still
    // receives the broadcasts of the system: its messages are read below.
    OwnWindow own;
    if (window == nullptr)
        window = own.window = CreateWindowExW(
            WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP, 0, 0,
            0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    const bool fixed = !wanted_.empty();
    std::vector<DeviceInfo> infos(fixed ? wanted_.size() : 0);
    for (std::size_t i = 0; i < infos.size(); ++i)
        infos[i].key = wanted_[i];
    std::vector<OpenDevice> open(infos.size());
    std::vector<bool> present(infos.size(), false);
    auto list_at = std::chrono::steady_clock::now();
    std::uint64_t reads = 0;
    bool lost = false;
    Listing listing;
    for (;;) {
        MSG message;
        while (own.window != nullptr &&
               PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE) != FALSE)
            DispatchMessageW(&message);
        const auto now = std::chrono::steady_clock::now();
        // With known devices, only while one of them is missing.
        const bool missing = !fixed || std::find(present.begin(), present.end(),
                                                 false) != present.end();
        if (missing && now >= list_at && !listing.running())
            listing.start(create, fixed ? &wanted_ : nullptr);
        if (auto listed = listing.take()) {
            if (fixed) {
                for (const auto& info : *listed) {
                    const auto at = static_cast<std::size_t>(
                        std::find(wanted_.begin(), wanted_.end(), info.key) -
                        wanted_.begin());
                    // One of two equal models alone takes the rank of the
                    // other: never the same device in two places.
                    bool taken = present[at];
                    for (std::size_t i = 0; i < infos.size(); ++i)
                        taken = taken || (present[i] &&
                                          infos[i].instance == info.instance);
                    if (taken)
                        continue;
                    const bool gives =
                        force_axis_ && force_axis_->device == at && info.force;
                    if (SUCCEEDED(open[at].open(
                            *input, info.instance, window,
                            gives ? std::optional(force_axis_->axis)
                                  : std::nullopt))) {
                        infos[at] = info;
                        present[at] = true;
                    }
                }
            } else if (lost || *listed != infos) {
                lost = false;
                infos = std::move(*listed);
                open.clear();
                open.resize(infos.size());
                for (std::size_t i = 0; i < infos.size(); ++i)
                    open[i].open(*input, infos[i].instance, window);
            }
            list_at = std::chrono::steady_clock::now() + kListEvery;
        }
        std::vector<std::optional<DeviceState>> states(infos.size());
        for (std::size_t i = 0; i < infos.size(); ++i) {
            bool gone = false;
            states[i] = open[i].read(gone);
            if (gone && fixed && present[i]) {
                open[i].close();
                present[i] = false;
            }
            // Back on the same port, it needs opening again.
            lost = lost || (gone && !fixed);
        }
        bool given = false;
        if (fixed && force_axis_ && force_axis_->device < open.size()) {
            std::optional<Force> force;
            {
                const std::lock_guard lock(mutex_);
                if (force_ && GetTickCount64() - force_at_ <= kForceMs)
                    force = force_;
            }
            given = open[force_axis_->device].push(force);
        }
        std::unique_lock lock(mutex_);
        now_.force = given;
        now_.devices = infos;
        now_.states = std::move(states);
        now_.reads = ++reads;
        if (wake_.wait_for(lock, kReadEvery, [this] { return stop_; }))
            break;
    }
}

} // namespace tdur::input::wheel
