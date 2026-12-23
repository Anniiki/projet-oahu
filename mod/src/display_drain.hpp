#pragma once

#include <dxgi.h>
#include <windows.h>

#include <cstdint>
#include <limits>

namespace tdur::mod::detail {

// A copy fence may precede Present. Always enqueue a new marker at the
// boundary, including the synchronous path and a ring with no live slots.
// A wakeup is only a hint. Never release on a stale event or UINT64_MAX.
template <class Queue>
HRESULT drain(Queue& queue, std::uint64_t& serial, DWORD timeout) noexcept {
    constexpr auto removed = std::numeric_limits<std::uint64_t>::max();
    const HRESULT reason = queue.reason();
    if (FAILED(reason))
        return reason;
    if (serial >= removed - 1)
        return E_UNEXPECTED;
    const auto value = ++serial;
    const HRESULT sent = queue.signal(value);
    if (FAILED(sent))
        return sent;
    auto completed = queue.completed();
    if (completed < value) {
        const HRESULT waited = queue.wait(value, timeout);
        if (FAILED(waited))
            return waited;
        completed = queue.completed();
    }
    const HRESULT after = queue.reason();
    if (FAILED(after))
        return after;
    if (completed == removed)
        return DXGI_ERROR_DEVICE_REMOVED;
    return completed >= value ? S_OK : E_UNEXPECTED;
}

} // namespace tdur::mod::detail
