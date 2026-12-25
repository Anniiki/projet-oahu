// The reading of wheels against a fake DirectInput: no driver, no device.
#include "tdur/input/wheel_devices.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>

using namespace tdur::input::wheel;

namespace {

int checks = 0;
int failures = 0;
void expect(bool ok, const char* what) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", what);
    }
}

struct FakeModel {
    DWORD instance;
    WORD vendor, product;
    DWORD type;
    const wchar_t* path;
    const wchar_t* name;
    bool force;
    std::atomic<bool> plugged{true};
    std::atomic<bool> acquired{false};
    std::atomic<LONG> axis_x{32768};
    std::atomic<LONG> axis_y{65535};
    std::atomic<bool> button{false};
    std::atomic<DWORD> hat{0xFFFFFFFF};
    std::atomic<int> opened{0};
    std::atomic<int> background{0};
    std::atomic<int> exclusive{0};
    std::atomic<bool> taken{false}; // by another program
    std::atomic<bool> no_effects{false};
    std::atomic<LONG> torque{0}, damping{0};
    std::atomic<bool> pushing{false}; // the constant force runs
    std::atomic<int> effects{0};
    std::atomic<int> starts{0};          // of the constant force
    std::atomic<bool> stop_fails{false}; // its Stop is refused
};
std::atomic<bool> listing_held{false}; // a driver that does not answer

// In the order of the enumeration, not of the paths.
FakeModel shifter{
    1,          0x1234, 0x0002, DI8DEVTYPE_SUPPLEMENTAL, L"\\\\?\\hid#b",
    L"Shifter", false};
FakeModel pedals_b{
    2, 0x1234, 0x0001, DI8DEVTYPE_JOYSTICK, L"\\\\?\\hid#d", L"Pedals", false};
FakeModel xbox{3,
               0x045E,
               0x028E,
               DI8DEVTYPE_GAMEPAD,
               L"\\\\?\\hid#vid_045e&pid_028e&ig_00#7",
               L"Pad",
               false};
FakeModel base{4,
               0x046D,
               0xC24F,
               DI8DEVTYPE_DRIVING,
               L"\\\\?\\hid#z",
               L"Roue \x00E9t\x00E9",
               true};
FakeModel pedals_a{
    5, 0x1234, 0x0001, DI8DEVTYPE_JOYSTICK, L"\\\\?\\hid#c", L"Pedals", false};
FakeModel* const kModels[] = {&shifter, &pedals_b, &xbox, &base, &pedals_a};

FakeModel* model_of(REFGUID guid) {
    for (auto* model : kModels)
        if (model->instance == guid.Data1)
            return model;
    return nullptr;
}

class FakeEffect final : public IDirectInputEffect {
  public:
    FakeEffect(FakeModel& model, bool torque) : model_(model), torque_(torque) {
        ++model_.effects;
    }
    STDMETHODIMP QueryInterface(REFIID, void**) override {
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override {
        --model_.effects;
        delete this;
        return 0;
    }
    STDMETHODIMP Initialize(HINSTANCE, DWORD, REFGUID) override {
        return E_NOTIMPL;
    }
    STDMETHODIMP GetEffectGuid(LPGUID) override { return E_NOTIMPL; }
    STDMETHODIMP GetParameters(LPDIEFFECT, DWORD) override { return E_NOTIMPL; }
    STDMETHODIMP SetParameters(LPCDIEFFECT effect, DWORD flags) override {
        if (!model_.plugged)
            return DIERR_INPUTLOST;
        take(*effect);
        if ((flags & DIEP_START) != 0)
            return Start(1, 0);
        return DI_OK;
    }
    STDMETHODIMP Start(DWORD, DWORD) override {
        if (torque_) {
            model_.pushing = true;
            ++model_.starts;
        }
        return DI_OK;
    }
    STDMETHODIMP Stop() override {
        if (model_.stop_fails)
            return E_FAIL;
        if (torque_)
            model_.pushing = false;
        return DI_OK;
    }
    STDMETHODIMP GetEffectStatus(LPDWORD) override { return E_NOTIMPL; }
    STDMETHODIMP Download() override { return E_NOTIMPL; }
    STDMETHODIMP Unload() override { return E_NOTIMPL; }
    STDMETHODIMP Escape(LPDIEFFESCAPE) override { return E_NOTIMPL; }
    void take(const DIEFFECT& effect) {
        if (torque_)
            model_.torque = static_cast<const DICONSTANTFORCE*>(
                                effect.lpvTypeSpecificParams)
                                ->lMagnitude;
        else
            model_.damping =
                static_cast<const DICONDITION*>(effect.lpvTypeSpecificParams)
                    ->lPositiveCoefficient;
    }

  private:
    ~FakeEffect() = default;
    FakeModel& model_;
    bool torque_;
};

class FakeDevice final : public IDirectInputDevice8W {
  public:
    explicit FakeDevice(FakeModel& model) : model_(model) {
        ++model_.opened;
        model_.acquired = false;
    }
    STDMETHODIMP QueryInterface(REFIID, void**) override {
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++references_; }
    STDMETHODIMP_(ULONG) Release() override {
        const auto left = --references_;
        if (left == 0) {
            --model_.opened;
            delete this;
        }
        return left;
    }
    STDMETHODIMP GetCapabilities(LPDIDEVCAPS caps) override {
        caps->dwFlags = model_.force ? DIDC_FORCEFEEDBACK : 0;
        return DI_OK;
    }
    STDMETHODIMP EnumObjects(LPDIENUMDEVICEOBJECTSCALLBACKW, void*,
                             DWORD) override {
        return E_NOTIMPL;
    }
    STDMETHODIMP GetProperty(REFGUID property, LPDIPROPHEADER header) override {
        if (&property != &DIPROP_GUIDANDPATH ||
            header->dwSize != sizeof(DIPROPGUIDANDPATH))
            return DIERR_INVALIDPARAM;
        wcsncpy_s(reinterpret_cast<DIPROPGUIDANDPATH*>(header)->wszPath,
                  model_.path, _TRUNCATE);
        return DI_OK;
    }
    STDMETHODIMP SetProperty(REFGUID property,
                             LPCDIPROPHEADER header) override {
        if (&property == &DIPROP_AUTOCENTER)
            return header->dwHow == DIPH_DEVICE ? DI_OK : DIERR_INVALIDPARAM;
        if (header->dwHow != DIPH_BYOFFSET || !formatted_)
            return DIERR_INVALIDPARAM;
        // Two axes only: X and Y.
        if (header->dwObj != offsetof(DIJOYSTATE2, lX) &&
            header->dwObj != offsetof(DIJOYSTATE2, lY))
            return DIERR_OBJECTNOTFOUND;
        if (&property == &DIPROP_RANGE) {
            const auto* range = reinterpret_cast<const DIPROPRANGE*>(header);
            expect(range->lMin == 0 && range->lMax == kAxisMax,
                   "device: whole range asked");
        }
        return DI_OK;
    }
    STDMETHODIMP Acquire() override {
        if (!model_.plugged)
            return DIERR_UNPLUGGED;
        if (exclusive_ && model_.taken)
            return DIERR_OTHERAPPHASPRIO;
        model_.acquired = true;
        return DI_OK;
    }
    STDMETHODIMP Unacquire() override {
        model_.acquired = false;
        return DI_OK;
    }
    STDMETHODIMP GetDeviceState(DWORD size, void* data) override {
        if (!model_.plugged || !model_.acquired)
            return DIERR_NOTACQUIRED;
        if (size != sizeof(DIJOYSTATE2))
            return DIERR_INVALIDPARAM;
        DIJOYSTATE2 state{};
        state.lX = model_.axis_x;
        state.lY = model_.axis_y;
        state.rgbButtons[127] = model_.button ? 0x80 : 0;
        for (auto& hat : state.rgdwPOV)
            hat = 0xFFFFFFFF;
        state.rgdwPOV[0] = model_.hat;
        std::memcpy(data, &state, size);
        return DI_OK;
    }
    STDMETHODIMP GetDeviceData(DWORD, LPDIDEVICEOBJECTDATA, LPDWORD,
                               DWORD) override {
        return E_NOTIMPL;
    }
    STDMETHODIMP SetDataFormat(LPCDIDATAFORMAT format) override {
        // The same objects at the same places as the system's own format.
        formatted_ = format->dwDataSize == sizeof(DIJOYSTATE2) &&
                     format->dwFlags == c_dfDIJoystick2.dwFlags &&
                     format->dwNumObjs == 140;
        for (DWORD i = 0; formatted_ && i < format->dwNumObjs; ++i) {
            const auto& mine = format->rgodf[i];
            const auto& system = c_dfDIJoystick2.rgodf[i];
            formatted_ = mine.dwOfs == system.dwOfs &&
                         mine.dwType == system.dwType &&
                         mine.dwFlags == system.dwFlags &&
                         (mine.pguid == nullptr) == (system.pguid == nullptr) &&
                         (mine.pguid == nullptr ||
                          IsEqualGUID(*mine.pguid, *system.pguid));
        }
        expect(formatted_, "device: the system's joystick format");
        return DI_OK;
    }
    STDMETHODIMP SetEventNotification(HANDLE) override { return E_NOTIMPL; }
    STDMETHODIMP SetCooperativeLevel(HWND, DWORD flags) override {
        if (flags == (DISCL_BACKGROUND | DISCL_NONEXCLUSIVE))
            ++model_.background;
        exclusive_ = (flags & DISCL_EXCLUSIVE) != 0;
        if (exclusive_)
            ++model_.exclusive;
        return DI_OK;
    }
    STDMETHODIMP GetObjectInfo(LPDIDEVICEOBJECTINSTANCEW, DWORD,
                               DWORD) override {
        return E_NOTIMPL;
    }
    STDMETHODIMP GetDeviceInfo(LPDIDEVICEINSTANCEW) override {
        return E_NOTIMPL;
    }
    STDMETHODIMP RunControlPanel(HWND, DWORD) override { return E_NOTIMPL; }
    STDMETHODIMP Initialize(HINSTANCE, DWORD, REFGUID) override {
        return E_NOTIMPL;
    }
    STDMETHODIMP CreateEffect(REFGUID kind, LPCDIEFFECT effect,
                              LPDIRECTINPUTEFFECT* out, LPUNKNOWN) override {
        expect(exclusive_, "device: a force only on an exclusive device");
        if (model_.no_effects)
            return DIERR_DEVICENOTREG;
        expect(effect->cAxes == 1 && effect->rgdwAxes[0] == DIJOFS_X &&
                   effect->dwDuration == kForceHoldMs * 1000,
               "device: a force that ends by itself, on the steering axis");
        auto* made =
            new FakeEffect(model_, IsEqualGUID(kind, GUID_ConstantForce) != 0);
        made->take(*effect);
        *out = made;
        return DI_OK;
    }
    STDMETHODIMP EnumEffects(LPDIENUMEFFECTSCALLBACKW, void*, DWORD) override {
        return E_NOTIMPL;
    }
    STDMETHODIMP GetEffectInfo(LPDIEFFECTINFOW, REFGUID) override {
        return E_NOTIMPL;
    }
    STDMETHODIMP GetForceFeedbackState(LPDWORD) override { return E_NOTIMPL; }
    STDMETHODIMP SendForceFeedbackCommand(DWORD) override {
        expect(false, "device: a force command was sent");
        return E_NOTIMPL;
    }
    STDMETHODIMP EnumCreatedEffectObjects(LPDIENUMCREATEDEFFECTOBJECTSCALLBACK,
                                          void*, DWORD) override {
        return E_NOTIMPL;
    }
    STDMETHODIMP Escape(LPDIEFFESCAPE) override { return E_NOTIMPL; }
    STDMETHODIMP Poll() override {
        if (!model_.plugged) {
            model_.acquired = false;
            return DIERR_INPUTLOST;
        }
        return model_.acquired ? DI_NOEFFECT : DIERR_NOTACQUIRED;
    }
    STDMETHODIMP SendDeviceData(DWORD, LPCDIDEVICEOBJECTDATA, LPDWORD,
                                DWORD) override {
        return E_NOTIMPL;
    }
    STDMETHODIMP EnumEffectsInFile(LPCWSTR, LPDIENUMEFFECTSINFILECALLBACK,
                                   void*, DWORD) override {
        return E_NOTIMPL;
    }
    STDMETHODIMP WriteEffectToFile(LPCWSTR, DWORD, LPDIFILEEFFECT,
                                   DWORD) override {
        return E_NOTIMPL;
    }
    STDMETHODIMP BuildActionMap(LPDIACTIONFORMATW, LPCWSTR, DWORD) override {
        return E_NOTIMPL;
    }
    STDMETHODIMP SetActionMap(LPDIACTIONFORMATW, LPCWSTR, DWORD) override {
        return E_NOTIMPL;
    }
    STDMETHODIMP GetImageInfo(LPDIDEVICEIMAGEINFOHEADERW) override {
        return E_NOTIMPL;
    }

  private:
    ~FakeDevice() = default;
    FakeModel& model_;
    std::atomic<ULONG> references_ = 1;
    bool formatted_ = false;
    bool exclusive_ = false;
};

std::atomic<int> live_factories = 0;

class FakeFactory final : public IDirectInput8W {
  public:
    FakeFactory() { ++live_factories; }
    STDMETHODIMP QueryInterface(REFIID, void**) override {
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++references_; }
    STDMETHODIMP_(ULONG) Release() override {
        const auto left = --references_;
        if (left == 0) {
            --live_factories;
            delete this;
        }
        return left;
    }
    STDMETHODIMP CreateDevice(REFGUID guid, LPDIRECTINPUTDEVICE8W* device,
                              LPUNKNOWN) override {
        auto* model = model_of(guid);
        if (model == nullptr || !model->plugged)
            return DIERR_DEVICENOTREG;
        *device = new FakeDevice(*model);
        return DI_OK;
    }
    STDMETHODIMP EnumDevices(DWORD, LPDIENUMDEVICESCALLBACKW callback,
                             void* context, DWORD) override {
        while (listing_held)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        for (const auto* model : kModels) {
            if (!model->plugged)
                continue;
            DIDEVICEINSTANCEW info{};
            info.dwSize = sizeof(info);
            info.guidInstance.Data1 = model->instance;
            info.guidProduct = {
                static_cast<DWORD>(MAKELONG(model->vendor, model->product)),
                0,
                0,
                {0, 0, 'P', 'I', 'D', 'V', 'I', 'D'}};
            info.dwDevType = model->type;
            wcscpy_s(info.tszProductName, model->name);
            if (callback(&info, context) != DIENUM_CONTINUE)
                break;
        }
        return DI_OK;
    }
    STDMETHODIMP GetDeviceStatus(REFGUID) override { return E_NOTIMPL; }
    STDMETHODIMP RunControlPanel(HWND, DWORD) override { return E_NOTIMPL; }
    STDMETHODIMP Initialize(HINSTANCE, DWORD) override { return E_NOTIMPL; }
    STDMETHODIMP FindDevice(REFGUID, LPCWSTR, LPGUID) override {
        return E_NOTIMPL;
    }
    STDMETHODIMP EnumDevicesBySemantics(LPCWSTR, LPDIACTIONFORMATW,
                                        LPDIENUMDEVICESBYSEMANTICSCBW, void*,
                                        DWORD) override {
        return E_NOTIMPL;
    }
    STDMETHODIMP ConfigureDevices(LPDICONFIGUREDEVICESCALLBACK,
                                  LPDICONFIGUREDEVICESPARAMSW, DWORD,
                                  void*) override {
        return E_NOTIMPL;
    }

  private:
    ~FakeFactory() = default;
    std::atomic<ULONG> references_ = 1;
};

HRESULT WINAPI create_fake(HINSTANCE, DWORD version, REFIID, void** out,
                           LPUNKNOWN) {
    if (version != 0x0800)
        return DIERR_OLDDIRECTINPUTVERSION;
    *out = static_cast<IDirectInput8W*>(new FakeFactory());
    return DI_OK;
}
HRESULT WINAPI create_refused(HINSTANCE, DWORD, REFIID, void**, LPUNKNOWN) {
    return DIERR_BETADIRECTINPUTVERSION;
}

bool wait_for(const std::function<bool()>& done) {
    for (int i = 0; i < 1200; ++i) {
        if (done())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

constexpr DeviceKey kBase{0x046D, 0xC24F, 0};
constexpr DeviceKey kPedalsA{0x1234, 0x0001, 0};
constexpr DeviceKey kPedalsB{0x1234, 0x0001, 1};
constexpr DeviceKey kShifter{0x1234, 0x0002, 0};

void test_list() {
    auto* factory = new FakeFactory();
    const auto all = list_devices(*factory, nullptr);
    expect(all.size() == 4, "list: the gamepad is left to its own path");
    expect(all.size() == 4 && all[0].key == kBase && all[0].driving &&
               all[0].force,
           "list: the wheel comes first");
    expect(!all.empty() && all[0].name == "Roue \xC3\xA9t\xC3\xA9",
           "list: names in UTF-8");
    expect(all.size() == 4 && all[1].key == kShifter &&
               all[2].key == kPedalsA && all[2].instance.Data1 == 5 &&
               all[3].key == kPedalsB && all[3].instance.Data1 == 2,
           "list: equal devices ranked by their paths");
    const std::vector<DeviceKey> wanted{kPedalsB, kBase, {0x9999, 1, 0}};
    const auto some = list_devices(*factory, &wanted);
    expect(some.size() == 2 && some[0].key == kPedalsB && some[1].key == kBase,
           "list: the wanted ones, in the order wanted");
    factory->Release();
    expect(base.opened == 0 && xbox.opened == 0 && live_factories == 0,
           "list: nothing stays open");
    expect(is_gamepad(0x054C, L"") && !is_gamepad(0x046D, L"\\\\?\\hid#ig"),
           "list: which device is a gamepad");
}

void test_watch() {
    {
        Watcher watcher(create_fake, nullptr);
        expect(wait_for([&] {
                   const auto now = watcher.snapshot();
                   return now.states.size() == 4 && now.states[0];
               }),
               "watch: devices read");
        auto now = watcher.snapshot();
        expect(now.states[0]->has_axis.count() == 2 &&
                   now.states[0]->axes[1] == 65535 &&
                   now.states[0]->hats[0] == kHatCentred &&
                   now.states[0]->buttons.none(),
               "watch: state at rest");
        base.axis_x = 70000;
        base.button = true;
        base.hat = 9000;
        expect(wait_for([&] {
                   const auto state = watcher.snapshot().states[0];
                   return state && state->buttons[127] &&
                          state->axes[0] == kAxisMax && state->hats[0] == 9000;
               }),
               "watch: moves seen, values kept in range");
        base.axis_x = 32768;
        base.button = false;
        base.hat = 0x0000FFFF; // the other centred value of old drivers
        expect(wait_for([&] {
                   const auto state = watcher.snapshot().states[0];
                   return state && state->buttons.none() &&
                          state->hats[0] == kHatCentred;
               }),
               "watch: back at rest");
    }
    expect(base.opened == 0 && pedals_a.opened == 0 && live_factories == 0,
           "watch: closed with its owner");
    expect(base.background > 0, "watch: background and not exclusive");
}

void test_unplug() {
    pedals_b.plugged = false;
    Watcher watcher(create_fake, nullptr, {kBase, kPedalsA});
    expect(wait_for([&] {
               const auto now = watcher.snapshot();
               return now.states.size() == 2 && now.states[0] && now.states[1];
           }),
           "unplug: both read");
    base.plugged = false;
    expect(wait_for([&] {
               const auto now = watcher.snapshot();
               return now.states.size() == 2 && !now.states[0] &&
                      now.states[1] && now.devices[0].key == kBase;
           }),
           "unplug: the missing one keeps its place, empty");
    // The search of the missing one never holds the reading of the others.
    listing_held = true;
    std::this_thread::sleep_for(std::chrono::milliseconds(3500));
    const auto before = watcher.snapshot().reads;
    pedals_a.axis_y = 1000;
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const auto held = watcher.snapshot();
    expect(held.reads > before + 3 && held.states[1] &&
               held.states[1]->axes[1] == 1000,
           "unplug: the others are read during a search");
    pedals_a.axis_y = 65535;
    listing_held = false;
    base.plugged = true;
    expect(wait_for([&] { return watcher.snapshot().states[0].has_value(); }),
           "unplug: back by itself");
    pedals_b.plugged = true;
}

void test_force() {
    expect(next_torque(0, 1) == kForceStep &&
               next_torque(0, -9) == -kForceStep &&
               next_torque(1, std::nanf("")) == 1 - kForceStep &&
               next_torque(0.95f, 7) == 1,
           "force: a step at a time, never above the whole");
    const std::vector<DeviceKey> wanted{kBase, kPedalsA};
    {
        base.exclusive = 0;
        Watcher watcher(create_fake, nullptr, wanted, ForceAxis{0, 0});
        const auto keep = [&](float torque) {
            return [&, torque] {
                watcher.set_force({torque, 0.2f});
                const auto now = watcher.snapshot();
                return now.force &&
                       base.torque == std::lround(torque * 10000) &&
                       base.pushing;
            };
        };
        expect(wait_for([&] {
                   const auto now = watcher.snapshot();
                   return now.states.size() == 2 && now.states[0] &&
                          now.states[1];
               }) &&
                   base.exclusive == 1 && base.effects == 0,
               "force: the base alone is exclusive, nothing pushes at first");
        expect(wait_for(keep(0.5f)) && base.damping == 2000,
               "force: given to the base");
        expect(wait_for(keep(-0.25f)), "force: the other way");
        const int starts = base.starts;
        const auto until = GetTickCount64() + 700;
        while (GetTickCount64() < until)
            (void)keep(-0.25f)();
        expect(base.starts >= starts + 2 && base.starts <= starts + 5,
               "force: started again before its end, not at each pass");
        // Taken back by the system: its effects were unloaded.
        const int taken_back = base.starts;
        base.acquired = false;
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        expect(wait_for(keep(-0.25f)) && base.starts > taken_back,
               "force: started again once the wheel is acquired again");
        base.stop_fails = true;
        watcher.stop_force();
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        const bool refused = base.pushing;
        base.stop_fails = false;
        expect(refused && wait_for([&] { return !base.pushing; }),
               "force: a refused stop is asked again");
        expect(wait_for(keep(-0.25f)), "force: and given after it");
        expect(wait_for([&] { return !base.pushing; }) &&
                   !watcher.snapshot().force,
               "force: let go when nothing comes any more");
        expect(wait_for(keep(0.5f)), "force: again");
        watcher.stop_force();
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        expect(!base.pushing, "force: let go at once when told");
        expect(wait_for(keep(0.5f)), "force: before the wheel is unplugged");
        base.plugged = false;
        expect(wait_for([&] { return !watcher.snapshot().states[0]; }) &&
                   base.effects == 0,
               "force: unplugged, its effects are gone");
        base.plugged = true;
        expect(wait_for(keep(0.5f)), "force: back with the wheel");
    }
    expect(base.effects == 0 && !base.pushing && base.opened == 0,
           "force: let go at the end");
    {
        base.taken = true;
        Watcher watcher(create_fake, nullptr, wanted, ForceAxis{0, 0});
        expect(wait_for([&] {
                   const auto now = watcher.snapshot();
                   return now.states.size() == 2 && now.states[0];
               }),
               "force: taken by another program, the wheel is still read");
        watcher.set_force({1, 1});
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        expect(!watcher.snapshot().force && base.effects == 0,
               "force: and nothing is given");
        base.taken = false;
    }
    {
        base.no_effects = true;
        Watcher watcher(create_fake, nullptr, wanted, ForceAxis{0, 0});
        const auto until = GetTickCount64() + 1800;
        while (GetTickCount64() < until) {
            watcher.set_force({1, 1});
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        const auto now = watcher.snapshot();
        expect(!now.force && now.states.size() == 2 && now.states[0],
               "force: without motors that answer, the wheel is still read");
        base.no_effects = false;
    }
}

// Two equal models: the one that stays is not taken for the one that left.
void test_twins() {
    auto second = kPedalsA;
    second.rank = 1;
    Watcher watcher(create_fake, nullptr, {kPedalsA, second});
    const auto both = [&] {
        const auto now = watcher.snapshot();
        return now.states.size() == 2 && now.states[0] && now.states[1];
    };
    expect(wait_for(both), "twins: both read");
    pedals_a.plugged = false;
    expect(wait_for([&] { return !watcher.snapshot().states[0]; }),
           "twins: the first one left");
    std::this_thread::sleep_for(std::chrono::milliseconds(3500));
    expect(!watcher.snapshot().states[0] && watcher.snapshot().states[1],
           "twins: its place stays empty");
    pedals_a.plugged = true;
    expect(wait_for(both), "twins: back in its place");
}

void test_refused() {
    Watcher watcher(create_refused, nullptr);
    expect(wait_for([&] {
               return watcher.snapshot().error == DIERR_BETADIRECTINPUTVERSION;
           }),
           "refused: said, no crash");
}

} // namespace

int main() {
    test_list();
    test_watch();
    test_unplug();
    test_twins();
    test_force();
    test_refused();
    std::printf("wheel devices: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
