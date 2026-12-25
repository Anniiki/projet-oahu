#pragma once

// Wheels, pedals and shifters as DirectInput 8 sees them (NEW POLICY of this
// project), read on a thread of its own: the launcher's assistant
// and the mod never wait for a device. Background and non exclusive, except the
// one device asked to give forces: DirectInput wants it exclusive.

#ifndef DIRECTINPUT_VERSION
#define DIRECTINPUT_VERSION 0x0800
#endif
#include "tdur/input/wheel_map.hpp"

#include <windows.h>

#include <dinput.h>

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace tdur::input::wheel {

using CreateDirectInput = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*,
                                           LPUNKNOWN);

struct DeviceInfo {
    DeviceKey key;
    std::string name; // UTF-8, as its driver gives it
    bool driving{};   // DirectInput calls it a driving device
    bool force{};     // has motors
    GUID instance{};  // to open the same device for its forces
    bool operator==(const DeviceInfo&) const = default;
};

// A gamepad already has its own path (SDL, XInput): never taken for a wheel.
// An XInput device carries "IG_" in its path; 054C and 057E are the makers of
// the consoles' own pads.
[[nodiscard]] bool is_gamepad(std::uint16_t vendor,
                              std::wstring_view path) noexcept;

// Every game device but the gamepads, driving devices first, then in the
// order of their paths: the ranks of two equal devices stay the same as long
// as they keep their sockets. At most kMaxDevices when `wanted` is null;
// otherwise the wanted ones only, in the order wanted, absent ones left out.
[[nodiscard]] std::vector<DeviceInfo>
list_devices(IDirectInput8W& input, const std::vector<DeviceKey>* wanted);

// The next torque towards `wanted`: at most kForceStep at once, so that no
// error of the game throws the wheel. Anything but a number is zero.
inline constexpr float kForceStep = 0.1f;
[[nodiscard]] float next_torque(float now, float wanted) noexcept;

// Without a new force for this long, the wheel is let go.
inline constexpr std::uint64_t kForceMs = 150;

// The device is told to stop by itself after this long, should the game end
// without a word; started again well before.
inline constexpr std::uint32_t kForceHoldMs = 500;
inline constexpr std::uint64_t kForceAgainMs = 200;

inline constexpr int kSilentReads = 25; // a tenth of a second

// One device opened. Every axis from 0 to kAxisMax, no dead zone.
class OpenDevice {
  public:
    OpenDevice() = default;
    OpenDevice(const OpenDevice&) = delete;
    OpenDevice& operator=(const OpenDevice&) = delete;
    OpenDevice(OpenDevice&& other) noexcept;
    OpenDevice& operator=(OpenDevice&& other) noexcept;
    ~OpenDevice() { close(); }
    // `window`: a top level window of this process.
    // `force_axis`: open it for forces too. Refused, it is read all the same.
    HRESULT open(IDirectInput8W& input, const GUID& instance, HWND window,
                 std::optional<std::size_t> force_axis = std::nullopt);
    // Empty while the device does not answer; true in `gone` once unplugged,
    // or silent for kSilentReads. Before that, its last state is given: one
    // missed reading does not release a pedal.
    std::optional<DeviceState> read(bool& gone);
    // Empty: nothing must act on the wheel. True while the forces are given.
    bool push(const std::optional<Force>& wanted) noexcept;
    void close() noexcept;

  private:
    void release_effects() noexcept;
    void without_force() noexcept;

    IDirectInputDevice8W* device_ = nullptr;
    HWND window_ = nullptr;
    std::optional<DWORD> force_offset_; // exclusive, for this axis
    IDirectInputEffect* torque_ = nullptr;
    IDirectInputEffect* damper_ = nullptr;
    float torque_now_ = 0;
    std::optional<std::pair<LONG, LONG>> sent_; // running with these
    std::uint64_t started_at_ = 0;
    bool no_damper_ = false;
    int refused_ = 0;
    std::bitset<kAxes> axes_;
    std::optional<DeviceState> last_;
    int silent_ = 0;
};

struct Snapshot {
    std::vector<DeviceInfo> devices;
    std::vector<std::optional<DeviceState>> states; // one per device
    std::uint64_t reads = 0; // rises at each pass: the thread is alive
    bool force = false;      // the wheel is given forces now
    HRESULT error = S_OK;    // DirectInput itself refused
};

// The thread: lists, opens, reads. With `wanted`, the snapshot always holds
// one entry per wanted device, in that order, empty while it is absent.
class Watcher {
  public:
    // Without a window, the thread makes a hidden one of its own.
    Watcher(CreateDirectInput create, HWND window,
            std::vector<DeviceKey> wanted = {},
            std::optional<ForceAxis> force_axis = std::nullopt);
    Watcher(const Watcher&) = delete;
    Watcher& operator=(const Watcher&) = delete;
    ~Watcher();
    [[nodiscard]] Snapshot snapshot() const;
    // To be called again within kForceMs, or the wheel is let go.
    void set_force(const Force& force);
    void stop_force();

  private:
    void run(CreateDirectInput create, HWND window) noexcept;
    void watch(CreateDirectInput create, HWND window);

    std::vector<DeviceKey> wanted_;
    std::optional<ForceAxis> force_axis_;
    std::optional<Force> force_;
    std::uint64_t force_at_ = 0;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    bool stop_ = false;
    Snapshot now_;
    std::thread thread_;
};

} // namespace tdur::input::wheel
