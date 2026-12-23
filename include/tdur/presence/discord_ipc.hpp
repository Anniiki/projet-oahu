#pragma once

// Discord's local IPC, as its documentation describes it (topics "RPC" and
// "Gateway events"), for launcher presence. The local pipe is
// \\?\pipe\discord-ipc-<n>. Frames consist of a 32-bit
// opcode, a 32-bit length and a JSON payload, the handshake answered by
// READY, and SET_ACTIVITY for the game's process. The pipe communicates
// only with the local Discord client.

#include "tdur/presence/activity.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace tdur::presence {

enum class Opcode : std::uint32_t {
    handshake = 0,
    frame = 1,
    close = 2,
    ping = 3,
    pong = 4,
};
inline constexpr std::size_t kMaxPayload = 64 * 1024;

// Little-endian opcode, little-endian length, payload.
std::string encode_frame(Opcode opcode, std::string_view payload);

struct Frame {
    Opcode opcode = Opcode::frame;
    std::string payload;
};
enum class DecodeStatus { incomplete, ok, malformed };
struct Decoded {
    DecodeStatus status = DecodeStatus::incomplete;
    Frame frame;
    std::size_t consumed = 0;
};
// The first frame of bytes: incomplete until all of it is there; malformed
// for an unknown opcode or a payload longer than kMaxPayload.
Decoded decode_frame(std::string_view bytes);

std::string handshake_payload(std::string_view client_id);
// SET_ACTIVITY for a process; without an activity, the presence is cleared.
std::string set_activity_payload(unsigned long pid, const Activity* activity,
                                 std::uint64_t nonce);

// One connection to the local pipe.
class Pipe {
  public:
    virtual ~Pipe() = default;
    // False once the pipe closed, or when the bytes could not all be
    // written within the delay.
    virtual bool write(std::string_view bytes) = 0;
    // Appends what arrives within timeout_ms; false once the pipe closed.
    virtual bool read(std::string& into, unsigned timeout_ms) = 0;
};

inline constexpr std::wstring_view kDiscordPipePrefix =
    L"\\\\?\\pipe\\discord-ipc-";
// The first of <prefix>0 to <prefix>9 that opens; nothing when Discord does
// not run.
std::unique_ptr<Pipe> open_pipe(std::wstring_view prefix);

// The presence of one game session: it connects when Discord is there,
// sends the latest activity at most once per interval, tries again later
// when Discord is absent or goes away, and clears the presence at the end.
// Each tick reads what Discord sent, so that a closed pipe is seen even
// while the activity stays the same; the next attempt then waits the whole
// retry delay from the drop. An activity Discord refused is not sent again
// before it changes; Discord silent past the reply delay is left, and the
// activity shown once connected again. Reads and writes never wait past the
// reply delay. The log keeps each activity sent and Discord's answer,
// escaped, never what READY says of the user. All calls come from one
// thread.
class PresenceClient {
  public:
    struct Settings {
        std::string client_id;
        std::wstring pipe_prefix = std::wstring(kDiscordPipePrefix);
        std::uint64_t min_interval_ms = 15000;
        std::uint64_t retry_ms = 30000;
        unsigned reply_timeout_ms = 2000;
    };
    using Clock = std::function<std::uint64_t()>;
    using Opener = std::function<std::unique_ptr<Pipe>(std::wstring_view)>;
    using Log = std::function<void(std::string_view)>;

    PresenceClient(Settings settings, unsigned long pid, Clock clock,
                   Opener opener = open_pipe, Log log = {});
    // The activity to show; the latest wins.
    void set(Activity activity);
    // Connects when due, then sends the activity when it changed and the
    // interval has passed.
    void tick();
    // Clears the presence and closes the pipe.
    void finish();
    bool connected() const { return pipe_ != nullptr; }
    std::size_t activities_sent() const { return sent_; }
    std::size_t activities_accepted() const { return accepted_; }
    std::size_t activities_refused() const { return refused_; }

  private:
    enum class Reply { accepted, refused, none };
    enum class Frames { none, accepted, refused, dropped };
    bool connect();
    Reply send(const Activity* activity);
    // The frames received so far: pings answered, a close or a malformed
    // frame drops the connection; the first one carrying `wanted` (when not
    // empty) gives the answer.
    Frames take_frames(std::string_view wanted);
    // What Discord sent since, without waiting; false once dropped.
    bool drain();
    // Reads frames until one carries `wanted`: accepted, refused by an
    // ERROR event, or none (the pipe or the connection closed, a malformed
    // frame, or no answer in time, which drops the connection).
    Reply await(std::string_view wanted);
    void drop(std::string_view why);
    void note(std::string_view line) const;

    Settings settings_;
    unsigned long pid_;
    Clock clock_;
    Opener opener_;
    Log log_;
    std::unique_ptr<Pipe> pipe_;
    std::string buffer_;
    std::optional<Activity> wanted_;
    std::optional<Activity> shown_;
    std::optional<std::uint64_t> last_attempt_;
    std::optional<std::uint64_t> last_sent_;
    std::uint64_t nonce_ = 0;
    std::size_t sent_ = 0;
    std::size_t accepted_ = 0;
    std::size_t refused_ = 0;
};

} // namespace tdur::presence
