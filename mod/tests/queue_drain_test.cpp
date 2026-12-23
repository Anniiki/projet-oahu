#include "../src/display_drain.hpp"

#include <cstdio>

namespace {
struct Fake {
    HRESULT initial = S_OK;
    HRESULT final = S_OK;
    HRESULT submitted = S_OK;
    HRESULT awaited = S_OK;
    UINT64 done = 23;
    UINT64 wake = 24;
    UINT64 marker = 0;
    unsigned queries = 0;
    unsigned signals = 0;
    unsigned waits = 0;
    DWORD limit = 0;

    HRESULT reason() noexcept { return queries++ ? final : initial; }
    HRESULT signal(UINT64 value) noexcept {
        ++signals;
        marker = value;
        return submitted;
    }
    UINT64 completed() const noexcept { return done; }
    HRESULT wait(UINT64 value, DWORD timeout) noexcept {
        ++waits;
        limit = timeout;
        done = wake;
        return value == marker ? awaited : E_INVALIDARG;
    }
};
} // namespace

int main() {
    unsigned checks = 0;
    unsigned failures = 0;
    const auto check = [&](bool ok) {
        ++checks;
        if (!ok) {
            std::printf("failed check %u\n", checks);
            ++failures;
        }
    };
    const auto attempt = [&](Fake& q, HRESULT expected, unsigned signals,
                             unsigned waits) {
        UINT64 serial = 23;
        check(tdur::mod::detail::drain(q, serial, 250) == expected);
        check(q.signals == signals && q.waits == waits);
        check(signals ? q.marker == 24 && serial == 24 : serial == 23);
        check(!waits || q.limit == 250);
    };
    Fake q;
    attempt(q, S_OK, 1, 1);
    q = {};
    q.done = 24;
    attempt(q, S_OK, 1, 0);
    q = {};
    q.initial = DXGI_ERROR_DEVICE_HUNG;
    attempt(q, DXGI_ERROR_DEVICE_HUNG, 0, 0);
    q = {};
    q.final = DXGI_ERROR_DEVICE_REMOVED;
    attempt(q, DXGI_ERROR_DEVICE_REMOVED, 1, 1);
    q = {};
    q.done = UINT64_MAX;
    attempt(q, DXGI_ERROR_DEVICE_REMOVED, 1, 0);
    q = {};
    q.wake = UINT64_MAX;
    attempt(q, DXGI_ERROR_DEVICE_REMOVED, 1, 1);
    q = {};
    q.wake = 23;
    attempt(q, E_UNEXPECTED, 1, 1);
    q = {};
    q.submitted = E_OUTOFMEMORY;
    attempt(q, E_OUTOFMEMORY, 1, 0);
    q = {};
    q.awaited = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    attempt(q, q.awaited, 1, 1);
    q = {};
    q.awaited = E_FAIL;
    attempt(q, E_FAIL, 1, 1);
    q = {};
    UINT64 serial = UINT64_MAX - 1;
    check(tdur::mod::detail::drain(q, serial, 250) == E_UNEXPECTED);
    check(q.signals == 0 && q.waits == 0);
    std::printf("checks=%u failures=%u\n", checks, failures);
    return failures ? 1 : 0;
}
