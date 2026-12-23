#include "tdur/presence/discord_ipc.hpp"

#include <windows.h>

#include <algorithm>
#include <format>
#include <utility>

namespace tdur::presence {
namespace {

void put32(std::string& out, std::uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8)
        out.push_back(static_cast<char>((value >> shift) & 0xFF));
}

std::uint32_t get32(std::string_view bytes) {
    std::uint32_t value = 0;
    for (int i = 3; i >= 0; --i)
        value = (value << 8) | static_cast<unsigned char>(bytes[i]);
    return value;
}

// A write or a read waits this long at most: a Discord that stops reading
// never holds the caller's thread.
constexpr DWORD kWriteTimeoutMs = 2000;

// One overlapped operation on the pipe, waited for at most timeout_ms; an
// operation still pending then is cancelled.
bool finish_io(HANDLE pipe, OVERLAPPED& operation, BOOL started,
               DWORD timeout_ms, DWORD& done) {
    done = 0;
    if (!started && GetLastError() != ERROR_IO_PENDING)
        return false;
    if (WaitForSingleObject(operation.hEvent, timeout_ms) != WAIT_OBJECT_0) {
        CancelIoEx(pipe, &operation);
        GetOverlappedResult(pipe, &operation, &done, TRUE);
        return false;
    }
    return GetOverlappedResult(pipe, &operation, &done, FALSE) != FALSE;
}

// A client end of the pipe, opened for overlapped operations: reads and
// writes never block past their delay.
class WinPipe final : public Pipe {
  public:
    explicit WinPipe(HANDLE handle)
        : handle_(handle), event_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {
    }
    ~WinPipe() override {
        CloseHandle(handle_);
        if (event_ != nullptr)
            CloseHandle(event_);
    }
    WinPipe(const WinPipe&) = delete;
    WinPipe& operator=(const WinPipe&) = delete;

    bool write(std::string_view bytes) override {
        while (!bytes.empty()) {
            OVERLAPPED operation{};
            operation.hEvent = event_;
            ResetEvent(event_);
            DWORD written = 0;
            const BOOL started = WriteFile(handle_, bytes.data(),
                                           static_cast<DWORD>(bytes.size()),
                                           nullptr, &operation);
            if (event_ == nullptr ||
                !finish_io(handle_, operation, started, kWriteTimeoutMs,
                           written) ||
                written == 0)
                return false;
            bytes.remove_prefix(written);
        }
        return true;
    }

    bool read(std::string& into, unsigned timeout_ms) override {
        const ULONGLONG deadline = GetTickCount64() + timeout_ms;
        for (;;) {
            DWORD available = 0;
            if (!PeekNamedPipe(handle_, nullptr, 0, nullptr, &available,
                               nullptr))
                return false;
            if (available > 0) {
                std::string chunk(available, '\0');
                OVERLAPPED operation{};
                operation.hEvent = event_;
                ResetEvent(event_);
                DWORD got = 0;
                const BOOL started = ReadFile(handle_, chunk.data(), available,
                                              nullptr, &operation);
                // The bytes are there: the read completes at once.
                if (event_ == nullptr || !finish_io(handle_, operation, started,
                                                    kWriteTimeoutMs, got))
                    return false;
                into.append(chunk.data(), got);
                return true;
            }
            if (GetTickCount64() >= deadline)
                return true;
            Sleep(10);
        }
    }

  private:
    HANDLE handle_;
    HANDLE event_;
};

// What Discord sent, for the log: 300 bytes at most, escaped.
std::string excerpt(std::string_view text) {
    std::size_t end = std::min<std::size_t>(text.size(), 300);
    while (end > 0 && end < text.size() &&
           (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80)
        --end;
    const auto quoted = json_string(text.substr(0, end));
    return quoted.substr(1, quoted.size() - 2);
}

} // namespace

std::string encode_frame(Opcode opcode, std::string_view payload) {
    std::string out;
    out.reserve(8 + payload.size());
    put32(out, static_cast<std::uint32_t>(opcode));
    put32(out, static_cast<std::uint32_t>(payload.size()));
    out.append(payload);
    return out;
}

Decoded decode_frame(std::string_view bytes) {
    Decoded out;
    if (bytes.size() < 8)
        return out;
    const auto opcode = get32(bytes);
    const auto length = get32(bytes.substr(4));
    if (opcode > static_cast<std::uint32_t>(Opcode::pong) ||
        length > kMaxPayload) {
        out.status = DecodeStatus::malformed;
        return out;
    }
    if (bytes.size() - 8 < length)
        return out;
    out.status = DecodeStatus::ok;
    out.frame.opcode = static_cast<Opcode>(opcode);
    out.frame.payload = std::string(bytes.substr(8, length));
    out.consumed = 8 + static_cast<std::size_t>(length);
    return out;
}

std::string handshake_payload(std::string_view client_id) {
    return "{\"v\":1,\"client_id\":" + json_string(client_id) + "}";
}

std::string set_activity_payload(unsigned long pid, const Activity* activity,
                                 std::uint64_t nonce) {
    return std::format(
        "{{\"cmd\":\"SET_ACTIVITY\",\"args\":{{\"pid\":{},"
        "\"activity\":{}}},\"nonce\":\"{}\"}}",
        pid, activity != nullptr ? activity_json(*activity) : "null", nonce);
}

std::unique_ptr<Pipe> open_pipe(std::wstring_view prefix) {
    for (int index = 0; index < 10; ++index) {
        const std::wstring name = std::wstring(prefix) + std::to_wstring(index);
        // Identification only: whoever serves the pipe learns who connects,
        // never acts as this user.
        const HANDLE handle =
            CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                        OPEN_EXISTING,
                        FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT |
                            SECURITY_IDENTIFICATION,
                        nullptr);
        if (handle != INVALID_HANDLE_VALUE)
            return std::make_unique<WinPipe>(handle);
    }
    return nullptr;
}

PresenceClient::PresenceClient(Settings settings, unsigned long pid,
                               Clock clock, Opener opener, Log log)
    : settings_(std::move(settings)), pid_(pid), clock_(std::move(clock)),
      opener_(std::move(opener)), log_(std::move(log)) {}

void PresenceClient::set(Activity activity) { wanted_ = std::move(activity); }

void PresenceClient::tick() {
    const auto now = clock_();
    if (!pipe_) {
        if (last_attempt_ && now - *last_attempt_ < settings_.retry_ms)
            return;
        last_attempt_ = now;
        if (!connect())
            return;
        shown_.reset(); // a new connection shows nothing yet
    } else if (!drain()) {
        // Discord went away while the activity stayed the same.
        return;
    }
    if (!wanted_ || (shown_ && *shown_ == *wanted_))
        return;
    if (last_sent_ && now - *last_sent_ < settings_.min_interval_ms)
        return;
    last_sent_ = now;
    // A refused activity would be refused again: it waits for a change.
    if (send(&*wanted_) != Reply::none)
        shown_ = wanted_;
}

void PresenceClient::finish() {
    if (pipe_ && shown_)
        send(nullptr);
    if (pipe_)
        drop("session ended");
    wanted_.reset();
    shown_.reset();
}

bool PresenceClient::connect() {
    pipe_ = opener_(settings_.pipe_prefix);
    if (!pipe_) {
        note("Discord not found; trying again later");
        return false;
    }
    buffer_.clear();
    // READY tells who the Discord user is: its payload is never logged.
    if (!pipe_->write(encode_frame(Opcode::handshake,
                                   handshake_payload(settings_.client_id))) ||
        await("\"READY\"") != Reply::accepted) {
        if (pipe_)
            drop("no READY after the handshake");
        return false;
    }
    note("connected to Discord");
    return true;
}

PresenceClient::Reply PresenceClient::send(const Activity* activity) {
    const auto nonce = ++nonce_;
    const auto payload = set_activity_payload(pid_, activity, nonce);
    if (!pipe_->write(encode_frame(Opcode::frame, payload))) {
        drop("pipe closed while sending");
        return Reply::none;
    }
    ++sent_;
    note("activity sent: " + payload);
    // Discord answers with the same nonce: the activity was taken, or an
    // ERROR event says why not.
    const auto reply = await(std::format("\"nonce\":\"{}\"", nonce));
    if (reply == Reply::accepted) {
        ++accepted_;
        note(std::format("Discord accepted activity {}", nonce));
    } else if (reply == Reply::refused) {
        ++refused_;
    }
    return reply;
}

PresenceClient::Frames PresenceClient::take_frames(std::string_view wanted) {
    for (;;) {
        const auto decoded = decode_frame(buffer_);
        if (decoded.status == DecodeStatus::malformed) {
            drop("malformed frame from Discord");
            return Frames::dropped;
        }
        if (decoded.status == DecodeStatus::incomplete)
            return Frames::none;
        buffer_.erase(0, decoded.consumed);
        const auto& frame = decoded.frame;
        if (frame.opcode == Opcode::ping) {
            if (!pipe_->write(encode_frame(Opcode::pong, frame.payload))) {
                drop("pipe closed while answering a ping");
                return Frames::dropped;
            }
            continue;
        }
        if (frame.opcode == Opcode::close) {
            drop("Discord closed the connection: " + excerpt(frame.payload));
            return Frames::dropped;
        }
        // An answer to an earlier activity, come late, is passed over.
        if (wanted.empty() || frame.payload.find(wanted) == std::string::npos)
            continue;
        if (frame.payload.find("\"evt\":\"ERROR\"") == std::string::npos)
            return Frames::accepted;
        note("Discord refused: " + excerpt(frame.payload));
        return Frames::refused;
    }
}

bool PresenceClient::drain() {
    if (!pipe_->read(buffer_, 0)) {
        drop("pipe closed");
        return false;
    }
    return take_frames({}) != Frames::dropped;
}

PresenceClient::Reply PresenceClient::await(std::string_view wanted) {
    const ULONGLONG deadline = GetTickCount64() + settings_.reply_timeout_ms;
    for (;;) {
        switch (take_frames(wanted)) {
        case Frames::dropped:
            return Reply::none;
        case Frames::accepted:
            return Reply::accepted;
        case Frames::refused:
            return Reply::refused;
        case Frames::none:
            break;
        }
        const auto now = GetTickCount64();
        if (now >= deadline) {
            // A Discord that does not answer is left: what is sent next
            // would pile up in the pipe.
            drop("no answer from Discord in time");
            return Reply::none;
        }
        if (!pipe_->read(buffer_, static_cast<unsigned>(deadline - now))) {
            drop("pipe closed");
            return Reply::none;
        }
    }
}

void PresenceClient::drop(std::string_view why) {
    note(why);
    pipe_.reset();
    buffer_.clear();
    // The next attempt waits the whole delay from now.
    last_attempt_ = clock_();
}

void PresenceClient::note(std::string_view line) const {
    if (log_)
        log_(line);
}

} // namespace tdur::presence
