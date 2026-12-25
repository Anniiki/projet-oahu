#include "tdur/render/d3d9dev/call_queue.hpp"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <vector>

using tdur::render::d3d9dev::CallQueue;

namespace {
int checks = 0;
int failures = 0;
void check(bool ok, const char* what) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", what);
    }
}

struct Seen {
    std::uint64_t next = 0;
    std::uint64_t wrong = 0;
    std::uint64_t sum = 0;
    std::atomic<std::uint32_t> frames{0};
};
} // namespace

int main() {
    Seen seen;
    {
        CallQueue queue(64U << 10, &seen);
        check(queue.idle() && !queue.on_consumer() && queue.alive(),
              "at rest at first");
        check(!queue.drain(), "nothing to wait for");
        check(queue.push([](void*, std::byte*) {}, 0) == nullptr,
              "no data asked, none given");
        check(!queue.idle(), "a queued call is not done before publish");
        // Many calls of every size: order kept, data intact, the ring
        // wrapping many times.
        std::uint64_t sum = 0;
        for (std::uint64_t i = 0; i < 200000; ++i) {
            const std::size_t bytes = (i * 37) % 700;
            const auto value = static_cast<unsigned char>(i * 11);
            std::byte* const data = queue.push(
                [i, bytes, value](void* context, std::byte* copy) {
                    auto& s = *static_cast<Seen*>(context);
                    s.wrong += s.next++ != i;
                    for (std::size_t b = 0; b < bytes; ++b) {
                        s.wrong += static_cast<unsigned char>(copy[b]) != value;
                    }
                    s.sum += bytes;
                },
                bytes);
            if (bytes != 0) {
                std::memset(data, value, bytes);
            }
            sum += bytes;
        }
        check(queue.drain() && queue.idle(), "drained");
        check(seen.next == 200000 && seen.wrong == 0 && seen.sum == sum,
              "every call once, in order, with its data");
        // The largest data a call may carry.
        std::byte* const large = queue.push(
            [](void* context, std::byte* copy) {
                static_cast<Seen*>(context)->sum =
                    static_cast<std::uint64_t>(copy[(16U << 10) - 65]);
            },
            queue.largest() - 64);
        std::memset(large, 7, queue.largest() - 64);
        (void)queue.drain();
        check(seen.sum == 7, "a large call");
        // Frames: the producer never gets more than one ahead.
        std::uint32_t queued = 0;
        bool ahead = false;
        for (int i = 0; i < 3000; ++i) {
            CallQueue* const q = &queue;
            (void)queue.push(
                [q](void* context, std::byte*) {
                    static_cast<Seen*>(context)->frames.fetch_add(1);
                    q->notify();
                },
                0);
            queue.publish();
            queue.wait_for(seen.frames, ++queued - 1);
            ahead = ahead || queued - seen.frames.load() > 1;
        }
        (void)queue.drain();
        check(!ahead && seen.frames.load() == 3000, "one frame ahead at most");
        // A call sees its own thread; the thread wakes after a rest.
        bool inside = false;
        bool* const said = &inside;
        CallQueue* const q = &queue;
        Sleep(30);
        (void)queue.push(
            [q, said](void*, std::byte*) { *said = q->on_consumer(); }, 0);
        (void)queue.drain();
        check(inside, "the consumer knows itself, after a rest");
        // A call that throws is lost alone.
        (void)queue.push([](void*, std::byte*) { throw 1; }, 0);
        check(queue.drain() && queue.thrown() == 1 && queue.alive(),
              "the thread outlives a call that throws");
        (void)queue.push(
            [](void* context, std::byte*) {
                static_cast<Seen*>(context)->sum = 99;
            },
            0);
    }
    check(seen.sum == 99, "what is queued runs before the end");
    std::printf("call queue: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
