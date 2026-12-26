#pragma once

// Queue of calls between the thread of the game and the thread of the
// rendering. New policy of the project, declared: the original game
// makes every Direct3D 9 call on its own thread. One producer at a time, one
// consumer; the calls run in the order they were written. No Direct3D here.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <thread>
#include <type_traits>

namespace tdur::render::d3d9dev {

#pragma warning(push)
#pragma warning(disable : 4324) // padded on purpose: one line per thread
class CallQueue {
  public:
    static constexpr std::size_t kAlign = 16;

    // `bytes`: a power of two. `context` is handed to every call.
    CallQueue(std::size_t bytes, void* context);
    // Runs what is queued, then ends the thread.
    ~CallQueue();
    CallQueue(const CallQueue&) = delete;
    CallQueue& operator=(const CallQueue&) = delete;

    // The largest data a call can carry beside itself.
    [[nodiscard]] std::size_t largest() const { return capacity_ / 4; }

    // Queues `call(context, data)`, `data` being the `extra` bytes this
    // function gives back for the caller to fill at once (null when none).
    // The call is seen by the consumer at the next publish() only.
    template <class Call> std::byte* push(const Call& call, std::size_t extra) {
        static_assert(std::is_trivially_copyable_v<Call> &&
                      std::is_trivially_destructible_v<Call>);
        static_assert(alignof(Call) <= kAlign);
        constexpr std::size_t own = aligned(sizeof(Call));
        if (write_ - published_local_ >= kPublishBytes) {
            publish();
        }
        const std::size_t size = sizeof(Header) + own + aligned(extra);
        std::byte* at = reserve(size);
        const Header header{[](void* context, std::byte* payload) {
                                Call copy = *std::launder(
                                    reinterpret_cast<const Call*>(payload));
                                copy(context, payload + own);
                            },
                            static_cast<std::uint32_t>(size)};
        std::memcpy(at, &header, sizeof(header));
        std::memcpy(at + sizeof(Header), &call, sizeof(Call));
        ++calls_;
        return extra == 0 ? nullptr : at + sizeof(Header) + own;
    }
    // Shows the queued calls to the consumer and wakes it.
    void publish();
    // Waits until every queued call has run; true when it had to wait.
    bool drain();
    // Waits until `value` reaches at least `wanted`; the consumer calls
    // notify() after a change.
    void wait_for(const std::atomic<std::uint32_t>& value,
                  std::uint32_t wanted);
    void notify();

    // Every queued call has run (seen from the producer).
    [[nodiscard]] bool idle() const {
        return read_.load(std::memory_order_acquire) == write_;
    }
    [[nodiscard]] bool on_consumer() const {
        return GetCurrentThreadId() ==
               consumer_.load(std::memory_order_relaxed);
    }
    // The consumer still runs: false when the process ended its threads.
    [[nodiscard]] bool alive() const;
    // Queued calls ended by an exception.
    [[nodiscard]] std::uint32_t thrown() const {
        return thrown_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] std::uint64_t calls() const { return calls_; }
    [[nodiscard]] std::uint64_t bytes() const { return bytes_; }
    // Calls that found no room and waited.
    [[nodiscard]] std::uint64_t full() const { return full_; }

  private:
    struct alignas(kAlign) Header {
        void (*run)(void* context, std::byte* payload); // null: skipped bytes
        std::uint32_t size;
    };
    static_assert(sizeof(Header) == kAlign);
    static constexpr std::size_t kPublishBytes = 2048;
    static constexpr std::size_t aligned(std::size_t n) {
        return (n + kAlign - 1) & ~(kAlign - 1);
    }

    std::byte* reserve(std::size_t size);
    void run();
    template <class Done> void wait_until(const Done& done);

    std::size_t capacity_;
    void* context_;
    std::byte* ring_ = nullptr;
    std::unique_ptr<std::byte[]> memory_;
    HANDLE work_ = nullptr;     // auto-reset: something published
    HANDLE progress_ = nullptr; // auto-reset: something done
    // Producer. Positions only grow; they wrap with their type.
    std::size_t write_ = 0;
    std::size_t published_local_ = 0;
    std::size_t read_seen_ = 0; // last read_ looked at: rarely, its line is
                                // the consumer's
    std::uint64_t calls_ = 0;
    std::uint64_t bytes_ = 0;
    std::uint64_t full_ = 0;
    alignas(64) std::atomic<std::size_t> published_{0};
    std::atomic<bool> stop_{false};
    alignas(64) std::atomic<std::size_t> read_{0};
    std::atomic<bool> consumer_sleeps_{false};
    alignas(64) std::atomic<bool> producer_sleeps_{false};
    std::atomic<DWORD> consumer_{0};
    std::atomic<std::uint32_t> thrown_{0};
    std::thread thread_; // last: starts once the rest is ready
};
#pragma warning(pop)

} // namespace tdur::render::d3d9dev
