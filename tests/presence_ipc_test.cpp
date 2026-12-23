// Contract tests of the Discord presence client: frames, the
// handshake, SET_ACTIVITY at most once per interval with the latest
// activity, its content (process, texts, start, no image), Discord absent then
// back, a connection closed by Discord, pings, a refusal, a malformed frame,
// and the presence cleared at the end. A fake Discord serves a pipe of the
// test's own name, never discord-ipc-*, so that the real Discord of the
// computer is never disturbed.

#include "tdur/presence/discord_ipc.hpp"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace tdur::presence;

int failures = 0;
int checks = 0;

void expect(bool ok, const char* label) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", label);
    }
}

std::wstring test_prefix(const wchar_t* scenario) {
    return L"\\\\.\\pipe\\tdur-presence-test-" +
           std::to_wstring(GetCurrentProcessId()) + L"-" + scenario + L"-";
}

bool read_exact(HANDLE pipe, char* data, DWORD size) {
    while (size > 0) {
        DWORD got = 0;
        if (!ReadFile(pipe, data, size, &got, nullptr) || got == 0)
            return false;
        data += got;
        size -= got;
    }
    return true;
}

bool read_frame(HANDLE pipe, Frame& frame) {
    std::string bytes(8, '\0');
    if (!read_exact(pipe, bytes.data(), 8))
        return false;
    std::uint32_t length = 0;
    for (int i = 7; i >= 4; --i)
        length = (length << 8) | static_cast<unsigned char>(bytes[i]);
    if (length > kMaxPayload)
        return false;
    bytes.resize(8 + static_cast<std::size_t>(length));
    if (length > 0 && !read_exact(pipe, bytes.data() + 8, length))
        return false;
    const auto whole = decode_frame(bytes);
    if (whole.status != DecodeStatus::ok)
        return false;
    frame = whole.frame;
    return true;
}

bool write_all(HANDLE pipe, std::string_view bytes) {
    DWORD written = 0;
    return WriteFile(pipe, bytes.data(), static_cast<DWORD>(bytes.size()),
                     &written, nullptr) &&
           written == bytes.size();
}

std::string nonce_of(const std::string& payload) {
    const auto at = payload.find("\"nonce\":\"");
    if (at == std::string::npos)
        return {};
    const auto start = at + 9;
    return payload.substr(start, payload.find('"', start) - start);
}

// A Discord of the test: a listening instance always waits for the next
// connection; each connection is served by its script.
struct Script {
    std::size_t close_after_acks = 0; // 0: until the client closes
    bool ping_first = false;
    bool refuse = false;    // an ERROR event for each SET_ACTIVITY
    bool malformed = false; // a frame of an unknown opcode instead
    bool oversized = false; // a frame announcing 128 KiB instead
    bool truncated = false; // six bytes of a frame, then the end
    bool deaf = false;      // READY, then nothing read nor answered
};

class FakeDiscord {
  public:
    FakeDiscord(std::wstring prefix, std::vector<Script> scripts)
        : name_(std::move(prefix) + L"0"), scripts_(std::move(scripts)) {
        first_ = make_instance();
        thread_ = std::thread([this] { run(); });
    }
    ~FakeDiscord() {
        stopping_ = true;
        // A client that never came: a dummy one ends the wait.
        const HANDLE dummy = CreateFileW(name_.c_str(), GENERIC_READ, 0,
                                         nullptr, OPEN_EXISTING, 0, nullptr);
        if (dummy != INVALID_HANDLE_VALUE)
            CloseHandle(dummy);
        if (thread_.joinable())
            thread_.join();
    }
    FakeDiscord(const FakeDiscord&) = delete;
    FakeDiscord& operator=(const FakeDiscord&) = delete;

    std::vector<Frame> frames() {
        const std::lock_guard lock(mutex_);
        return frames_;
    }
    std::size_t connections() const { return connections_; }

  private:
    HANDLE make_instance() {
        return CreateNamedPipeW(name_.c_str(), PIPE_ACCESS_DUPLEX,
                                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                                PIPE_UNLIMITED_INSTANCES, 65536, 65536, 0,
                                nullptr);
    }

    void run() {
        HANDLE current = first_;
        for (std::size_t i = 0; i < scripts_.size(); ++i) {
            if (current == INVALID_HANDLE_VALUE)
                return;
            const BOOL connected = ConnectNamedPipe(current, nullptr);
            if (!connected && GetLastError() != ERROR_PIPE_CONNECTED) {
                CloseHandle(current);
                return;
            }
            HANDLE next = i + 1 < scripts_.size() ? make_instance()
                                                  : INVALID_HANDLE_VALUE;
            if (!stopping_) {
                ++connections_;
                serve(current, scripts_[i]);
            }
            // Disconnecting discards what the client has not read yet: wait
            // until it has read the last answer, as Discord's own close does.
            FlushFileBuffers(current);
            DisconnectNamedPipe(current);
            CloseHandle(current);
            current = next;
            if (stopping_)
                break;
        }
        if (current != INVALID_HANDLE_VALUE && current != first_)
            CloseHandle(current);
    }

    void serve(HANDLE pipe, const Script& script) {
        Frame frame;
        if (!read_frame(pipe, frame) || frame.opcode != Opcode::handshake)
            return;
        record(frame);
        write_all(pipe, encode_frame(Opcode::frame,
                                     "{\"cmd\":\"DISPATCH\",\"evt\":\"READY\","
                                     "\"data\":{\"v\":1}}"));
        if (script.deaf) {
            // Until the client goes: what it sends stays in the pipe.
            DWORD available = 0;
            while (!stopping_ && PeekNamedPipe(pipe, nullptr, 0, nullptr,
                                               &available, nullptr))
                Sleep(20);
            return;
        }
        std::size_t acks = 0;
        while (read_frame(pipe, frame)) {
            record(frame);
            if (frame.opcode != Opcode::frame ||
                frame.payload.find("SET_ACTIVITY") == std::string::npos)
                continue;
            if (script.ping_first) {
                write_all(pipe, encode_frame(Opcode::ping, "{\"p\":7}"));
                Frame pong;
                if (!read_frame(pipe, pong))
                    return;
                record(pong);
            }
            if (script.malformed) {
                write_all(pipe, encode_frame(static_cast<Opcode>(9), "{}"));
                continue;
            }
            if (script.oversized) {
                std::string header = encode_frame(Opcode::frame, "");
                header[6] = 2; // 128 KiB announced
                write_all(pipe, header);
                continue;
            }
            if (script.truncated) {
                write_all(
                    pipe,
                    encode_frame(Opcode::frame, "{\"nonce\":1}").substr(0, 6));
                return;
            }
            if (script.refuse) {
                write_all(pipe,
                          encode_frame(Opcode::frame,
                                       "{\"cmd\":\"SET_ACTIVITY\",\"data\":{"
                                       "\"code\":4000,\"message\":\"refused "
                                       "by the test\"},\"evt\":\"ERROR\","
                                       "\"nonce\":\"" +
                                           nonce_of(frame.payload) + "\"}"));
                continue;
            }
            write_all(pipe,
                      encode_frame(Opcode::frame,
                                   "{\"cmd\":\"SET_ACTIVITY\",\"data\":{},"
                                   "\"evt\":null,\"nonce\":\"" +
                                       nonce_of(frame.payload) + "\"}"));
            ++acks;
            if (script.close_after_acks != 0 && acks >= script.close_after_acks)
                return;
        }
    }

    void record(const Frame& frame) {
        const std::lock_guard lock(mutex_);
        frames_.push_back(frame);
    }

    std::wstring name_;
    std::vector<Script> scripts_;
    HANDLE first_ = INVALID_HANDLE_VALUE;
    std::thread thread_;
    std::atomic<bool> stopping_{false};
    std::atomic<std::size_t> connections_{0};
    std::mutex mutex_;
    std::vector<Frame> frames_;
};

std::size_t count_activities(const std::vector<Frame>& frames,
                             std::string_view text) {
    std::size_t count = 0;
    for (const auto& frame : frames) {
        if (frame.opcode == Opcode::frame &&
            frame.payload.find("SET_ACTIVITY") != std::string::npos &&
            frame.payload.find(text) != std::string::npos)
            ++count;
    }
    return count;
}

Activity activity(std::string details) {
    Activity made;
    made.details = std::move(details);
    made.start_ms = 1763290000000;
    return made;
}

void test_frames() {
    const auto bytes = encode_frame(Opcode::frame, "{\"a\":1}");
    expect(bytes.size() == 15 && bytes[0] == 1 && bytes[4] == 7,
           "frames: opcode and length on 32 bits, little-endian");
    const auto decoded = decode_frame(bytes);
    expect(decoded.status == DecodeStatus::ok &&
               decoded.frame.payload == "{\"a\":1}" && decoded.consumed == 15,
           "frames: round trip");
    expect(decode_frame(bytes.substr(0, 7)).status ==
                   DecodeStatus::incomplete &&
               decode_frame(bytes.substr(0, 12)).status ==
                   DecodeStatus::incomplete,
           "frames: an incomplete frame waits for the rest");
    expect(decode_frame(encode_frame(static_cast<Opcode>(9), "x")).status ==
               DecodeStatus::malformed,
           "frames: an unknown opcode is refused");
    std::string huge = encode_frame(Opcode::frame, "");
    huge[4] = 0;
    huge[5] = 0;
    huge[6] = 2; // 128 KiB
    expect(decode_frame(huge).status == DecodeStatus::malformed,
           "frames: a payload longer than 64 KiB is refused");
    expect(handshake_payload("123") == "{\"v\":1,\"client_id\":\"123\"}",
           "frames: handshake");
    const auto shown = activity("Conduite libre");
    const auto set = set_activity_payload(4242, &shown, 3);
    expect(set.find("\"cmd\":\"SET_ACTIVITY\"") != std::string::npos &&
               set.find("\"pid\":4242") != std::string::npos &&
               set.find("\"details\":\"Conduite libre\"") !=
                   std::string::npos &&
               set.find("\"nonce\":\"3\"") != std::string::npos,
           "frames: SET_ACTIVITY names the game's process");
    expect(set_activity_payload(4242, nullptr, 4).find("\"activity\":null") !=
               std::string::npos,
           "frames: clearing sends a null activity");
}

void test_session() {
    const auto prefix = test_prefix(L"session");
    FakeDiscord discord(prefix, {Script{.ping_first = true}});
    std::uint64_t now = 0;
    std::vector<std::string> log;
    PresenceClient client(
        {"111", prefix, 15000, 30000, 2000}, 4242, [&] { return now; },
        open_pipe, [&](std::string_view line) { log.emplace_back(line); });
    client.set(activity("Conduite libre"));
    client.tick();
    expect(client.connected() && client.activities_sent() == 1 &&
               client.activities_accepted() == 1,
           "session: connected, the activity sent and accepted");
    now = 1000;
    client.set(activity("Sur la carte"));
    client.tick();
    expect(client.activities_sent() == 1,
           "session: nothing more within 15 seconds");
    now = 15000;
    client.set(activity("Au garage"));
    client.tick();
    client.tick();
    expect(client.activities_sent() == 2, "session: the latest sent once");
    client.finish();
    expect(!client.connected(), "session: closed at the end");
    // The client gone, the fake ends its connection.
    Sleep(200);
    const auto frames = discord.frames();
    expect(!frames.empty() && frames.front().opcode == Opcode::handshake &&
               frames.front().payload.find("\"client_id\":\"111\"") !=
                   std::string::npos,
           "session: handshake with the application's identifier");
    expect(count_activities(frames, "Conduite libre") == 1 &&
               count_activities(frames, "Sur la carte") == 0 &&
               count_activities(frames, "Au garage") == 1 &&
               count_activities(frames, "\"activity\":null") == 1,
           "session: the latest activity wins, cleared at the end");
    expect(count_activities(frames, "\"pid\":4242") == 3 &&
               count_activities(
                   frames, "\"timestamps\":{\"start\":1763290000000}") == 2 &&
               count_activities(frames, "assets") == 0,
           "session: the game's process and the start sent, never an image");
    std::size_t answers = 0;
    bool user_logged = false;
    for (const auto& line : log) {
        if (line.starts_with("Discord accepted activity"))
            ++answers;
        if (line.find("READY") != std::string::npos)
            user_logged = true;
    }
    expect(answers == 3 && !user_logged,
           "session: each answer of Discord logged, never READY's payload");
    std::size_t pongs = 0;
    for (const auto& frame : frames) {
        if (frame.opcode == Opcode::pong && frame.payload == "{\"p\":7}")
            ++pongs;
    }
    expect(pongs >= 1, "session: a ping is answered with its payload");
}

void test_absent_then_back() {
    const auto prefix = test_prefix(L"absent");
    std::uint64_t now = 0;
    std::size_t attempts = 0;
    PresenceClient client(
        {"111", prefix, 15000, 30000, 2000}, 4242, [&] { return now; },
        [&](std::wstring_view name) {
            ++attempts;
            return open_pipe(name);
        });
    client.set(activity("Conduite libre"));
    client.tick();
    now = 10000;
    client.tick();
    expect(attempts == 1 && !client.connected(),
           "absent: Discord not running, no new attempt within 30 seconds");
    FakeDiscord discord(prefix, {Script{}});
    now = 30000;
    client.tick();
    expect(attempts == 2 && client.connected() &&
               client.activities_accepted() == 1,
           "absent: Discord started later, the activity shown then");
    client.finish();
}

void test_closed_by_discord() {
    const auto prefix = test_prefix(L"closed");
    FakeDiscord discord(prefix, {Script{.close_after_acks = 1}, Script{}});
    std::uint64_t now = 0;
    PresenceClient client({"111", prefix, 15000, 30000, 2000}, 4242,
                          [&] { return now; });
    client.set(activity("Conduite libre"));
    client.tick();
    Sleep(200); // the fake closes after its first answer
    now = 15000;
    client.set(activity("Au garage"));
    client.tick();
    expect(!client.connected(), "closed: the closed connection is dropped");
    // The retry delay counts from the drop.
    now = 45000;
    client.tick();
    expect(client.connected() && client.activities_accepted() == 2,
           "closed: connected again, the current activity shown");
    client.finish();
    Sleep(200);
    expect(discord.connections() == 2 &&
               count_activities(discord.frames(), "Au garage") == 1,
           "closed: two connections, the activity sent again once");
}

void test_refused_by_discord() {
    const auto prefix = test_prefix(L"refused");
    FakeDiscord discord(prefix, {Script{.refuse = true}});
    std::uint64_t now = 0;
    std::vector<std::string> log;
    PresenceClient client(
        {"111", prefix, 15000, 30000, 2000}, 4242, [&] { return now; },
        open_pipe, [&](std::string_view line) { log.emplace_back(line); });
    client.set(activity("Conduite libre"));
    client.tick();
    expect(client.connected() && client.activities_sent() == 1 &&
               client.activities_accepted() == 0 &&
               client.activities_refused() == 1,
           "refused: counted as refused, the connection kept");
    now = 15000;
    client.tick();
    expect(client.activities_sent() == 1,
           "refused: the same activity is not sent again");
    client.set(activity("Au garage"));
    now = 30000;
    client.tick();
    expect(client.activities_sent() == 2 && client.activities_refused() == 2,
           "refused: the next change is sent");
    bool reason_logged = false;
    for (const auto& line : log)
        reason_logged = reason_logged ||
                        (line.starts_with("Discord refused") &&
                         line.find("refused by the test") != std::string::npos);
    expect(reason_logged, "refused: Discord's reason logged");
    client.finish();
}

void test_malformed_answer() {
    const auto prefix = test_prefix(L"malformed");
    FakeDiscord discord(prefix, {Script{.malformed = true}, Script{}});
    std::uint64_t now = 0;
    PresenceClient client({"111", prefix, 15000, 30000, 2000}, 4242,
                          [&] { return now; });
    client.set(activity("Conduite libre"));
    client.tick();
    expect(!client.connected() && client.activities_sent() == 1 &&
               client.activities_accepted() == 0 &&
               client.activities_refused() == 0,
           "malformed: a frame of an unknown opcode drops the connection");
    now = 30000;
    client.tick();
    expect(client.connected() && client.activities_accepted() == 1,
           "malformed: connected again, the activity shown");
    client.finish();
}

// Discord closes while the activity stays the same: the next tick sees it,
// and the retry delay counts from then.
void test_closed_unchanged() {
    const auto prefix = test_prefix(L"unchanged");
    FakeDiscord discord(prefix, {Script{.close_after_acks = 1}, Script{}});
    std::uint64_t now = 0;
    PresenceClient client({"111", prefix, 15000, 30000, 2000}, 4242,
                          [&] { return now; });
    client.set(activity("Conduite libre"));
    client.tick();
    Sleep(200); // the fake closes after its first answer
    now = 20000;
    client.tick();
    expect(!client.connected(),
           "unchanged: the closed pipe seen while the activity stays");
    now = 45000;
    client.tick();
    expect(!client.connected(),
           "unchanged: no new attempt within 30 seconds of the drop");
    now = 50000;
    client.tick();
    expect(client.connected() && client.activities_accepted() == 2,
           "unchanged: connected again, the activity shown again");
    client.finish();
}

// Discord answers READY, then neither reads nor answers: it is left after
// the reply delay, and the caller's thread is free again.
void test_silent_discord() {
    const auto prefix = test_prefix(L"silent");
    FakeDiscord discord(prefix, {Script{.deaf = true}});
    std::uint64_t now = 0;
    PresenceClient client({"111", prefix, 15000, 30000, 2000}, 4242,
                          [&] { return now; });
    client.set(activity("Conduite libre"));
    const auto start = GetTickCount64();
    client.tick();
    const auto spent = GetTickCount64() - start;
    expect(!client.connected() && client.activities_sent() == 1 &&
               client.activities_accepted() == 0 && spent < 5000,
           "silent: left after the reply delay");
    client.finish();
    expect(GetTickCount64() - start < 6000,
           "silent: the end of the session does not wait");
}

// A frame announcing more than 64 KiB, or cut by the end of the pipe, drops
// the connection.
void test_bad_frames() {
    for (const bool oversized : {true, false}) {
        const auto prefix =
            test_prefix(oversized ? L"oversized" : L"truncated");
        FakeDiscord discord(prefix, {oversized ? Script{.oversized = true}
                                               : Script{.truncated = true}});
        std::uint64_t now = 0;
        PresenceClient client({"111", prefix, 15000, 30000, 2000}, 4242,
                              [&] { return now; });
        client.set(activity("Conduite libre"));
        client.tick();
        expect(!client.connected() && client.activities_accepted() == 0,
               oversized ? "bad frames: more than 64 KiB announced"
                         : "bad frames: cut by the end of the pipe");
        client.finish();
    }
}

} // namespace

int main() {
    test_frames();
    test_session();
    test_absent_then_back();
    test_closed_by_discord();
    test_refused_by_discord();
    test_malformed_answer();
    test_closed_unchanged();
    test_silent_discord();
    test_bad_frames();
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
