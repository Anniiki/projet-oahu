#include "tdur/render/d3d9dev/call_queue.hpp"

#include <intrin.h>

#include <new>

namespace tdur::render::d3d9dev {

namespace {
// Looks a moment before sleeping: the next call usually comes at once.
constexpr int kSpins = 2000;
constexpr DWORD kCheckMs = 50; // a lost thread is noticed at this pace
} // namespace

CallQueue::CallQueue(std::size_t bytes, void* context)
    : capacity_(bytes), context_(context),
      memory_(std::make_unique_for_overwrite<std::byte[]>(bytes + kAlign)) {
    const auto start = reinterpret_cast<std::uintptr_t>(memory_.get());
    ring_ = memory_.get() + (aligned(start) - start);
    work_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    progress_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (work_ == nullptr || progress_ == nullptr) {
        if (work_ != nullptr) {
            CloseHandle(work_);
        }
        if (progress_ != nullptr) {
            CloseHandle(progress_);
        }
        throw std::bad_alloc();
    }
    try {
        thread_ = std::thread([this] { run(); });
    } catch (...) {
        CloseHandle(work_);
        CloseHandle(progress_);
        throw;
    }
    // Until it runs: a host that suspends every thread of the process must
    // not find it halfway through its start, a lock of the system held.
    (void)WaitForSingleObject(progress_, 5000);
    consumer_.store(GetThreadId(thread_.native_handle()),
                    std::memory_order_relaxed);
}

CallQueue::~CallQueue() {
    (void)drain();
    stop_.store(true, std::memory_order_seq_cst);
    SetEvent(work_);
    if (alive()) {
        thread_.join();
    } else {
        thread_.detach();
    }
    CloseHandle(work_);
    CloseHandle(progress_);
}

bool CallQueue::alive() const {
    const HANDLE thread =
        const_cast<std::thread&>(thread_).native_handle(); // not const in MSVC
    return WaitForSingleObject(thread, 0) == WAIT_TIMEOUT;
}

template <class Done> void CallQueue::wait_until(const Done& done) {
    for (int i = 0; i < kSpins; ++i) {
        if (done()) {
            return;
        }
        _mm_pause();
    }
    for (;;) {
        producer_sleeps_.store(true, std::memory_order_seq_cst);
        if (done()) {
            break;
        }
        if (WaitForSingleObject(progress_, kCheckMs) == WAIT_TIMEOUT &&
            !alive()) {
            break; // the process is ending: nothing runs any more
        }
    }
    producer_sleeps_.store(false, std::memory_order_seq_cst);
}

std::byte* CallQueue::reserve(std::size_t size) {
    std::size_t offset = write_ & (capacity_ - 1);
    std::size_t skipped = 0;
    if (size > capacity_ - offset) {
        skipped = capacity_ - offset;
    }
    const std::size_t end = write_ + skipped + size;
    if (end - read_seen_ > capacity_) {
        read_seen_ = read_.load(std::memory_order_acquire);
    }
    if (end - read_seen_ > capacity_) {
        publish();
        ++full_;
        wait_until([&] {
            return end - read_.load(std::memory_order_seq_cst) <= capacity_;
        });
    }
    if (skipped != 0) {
        const Header skip{nullptr, static_cast<std::uint32_t>(skipped)};
        std::memcpy(ring_ + offset, &skip, sizeof(skip));
        offset = 0;
    }
    write_ = end;
    bytes_ += size;
    return ring_ + offset;
}

void CallQueue::publish() {
    if (published_local_ == write_) {
        return;
    }
    published_local_ = write_;
    published_.store(write_, std::memory_order_seq_cst);
    if (consumer_sleeps_.load(std::memory_order_seq_cst) &&
        consumer_sleeps_.exchange(false, std::memory_order_seq_cst)) {
        SetEvent(work_);
    }
}

bool CallQueue::drain() {
    if (idle()) {
        return false;
    }
    publish();
    wait_until(
        [this] { return read_.load(std::memory_order_seq_cst) == write_; });
    return true;
}

void CallQueue::wait_for(const std::atomic<std::uint32_t>& value,
                         std::uint32_t wanted) {
    const auto reached = [&] {
        return static_cast<std::int32_t>(value.load(std::memory_order_seq_cst) -
                                         wanted) >= 0;
    };
    if (reached()) {
        return;
    }
    publish();
    wait_until(reached);
}

void CallQueue::notify() {
    if (producer_sleeps_.load(std::memory_order_seq_cst) &&
        producer_sleeps_.exchange(false, std::memory_order_seq_cst)) {
        SetEvent(progress_);
    }
}

void CallQueue::run() {
    consumer_.store(GetCurrentThreadId(), std::memory_order_relaxed);
    SetEvent(progress_);
    std::size_t read = 0;
    unsigned since = 0;
    for (;;) {
        std::size_t end = published_.load(std::memory_order_acquire);
        for (int i = 0; end == read && i < kSpins; ++i) {
            _mm_pause();
            end = published_.load(std::memory_order_acquire);
        }
        while (end == read) {
            if (stop_.load(std::memory_order_seq_cst)) {
                return;
            }
            consumer_sleeps_.store(true, std::memory_order_seq_cst);
            end = published_.load(std::memory_order_seq_cst);
            if (end != read) {
                consumer_sleeps_.store(false, std::memory_order_seq_cst);
                break;
            }
            WaitForSingleObject(work_, INFINITE);
            end = published_.load(std::memory_order_seq_cst);
        }
        while (read != end) {
            std::byte* at = ring_ + (read & (capacity_ - 1));
            Header header;
            std::memcpy(&header, at, sizeof(header));
            if (header.run != nullptr) {
                try {
                    header.run(context_, at + sizeof(Header));
                } catch (...) {
                    // Memory of a 32-bit game, most often: this call is
                    // lost, not the game.
                    thrown_.fetch_add(1, std::memory_order_relaxed);
                }
            }
            read += header.size;
            if (read == end || ++since == 64) {
                since = 0;
                read_.store(read, std::memory_order_seq_cst);
                notify();
            } else {
                read_.store(read, std::memory_order_release);
            }
        }
    }
}

} // namespace tdur::render::d3d9dev
