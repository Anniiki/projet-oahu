// Contract tests of the Discord status of a session: the state the
// mod publishes (tdur-etat-jeu.json), the game process checked by its
// creation time and image, a trial's suspended-pid.json, the player's live
// record of a session, and a presence that shows the game's mode and car
// through a fake Discord of the test's own pipe (never discord-ipc-*, so
// that the computer's Discord is never disturbed), follows a change of the
// state and clears the presence once the game closed. The "game" is this
// test program started again with --game-child. With --live-discord
// <application> [seconds], run by hand only, it shows the presence in this
// computer's own Discord (see live_discord).

#include "tdur/launcher/presence_session.hpp"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace tdur::launcher;
using tdur::presence::decode_frame;
using tdur::presence::DecodeStatus;
using tdur::presence::encode_frame;
using tdur::presence::Frame;
using tdur::presence::kMaxPayload;
using tdur::presence::Opcode;

int failures = 0;
int checks = 0;

void expect(bool ok, const char* label) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", label);
    }
}

std::uint64_t filetime_value(const FILETIME& time) {
    return (std::uint64_t{time.dwHighDateTime} << 32) | time.dwLowDateTime;
}

std::uint64_t creation_of(HANDLE process) {
    FILETIME created{};
    FILETIME exited{};
    FILETIME kernel{};
    FILETIME user{};
    GetProcessTimes(process, &created, &exited, &kernel, &user);
    return filetime_value(created);
}

fs::path own_program() {
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    return fs::path(path);
}

void write_text(const fs::path& file, std::string_view text) {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << text;
}

// Written whole beside, then renamed over, as the mod does.
void publish(const fs::path& file, std::string_view text) {
    const fs::path temporary = file.wstring() + L".tmp";
    write_text(temporary, text);
    MoveFileExW(temporary.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING);
}

// The file's last write set to a FILETIME, as a file of an earlier session.
void age(const fs::path& file, std::uint64_t written) {
    const HANDLE handle =
        CreateFileW(file.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ,
                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return;
    FILETIME time{static_cast<DWORD>(written & 0xFFFFFFFFull),
                  static_cast<DWORD>(written >> 32)};
    SetFileTime(handle, nullptr, nullptr, &time);
    CloseHandle(handle);
}

fs::path temporary_folder(const wchar_t* name) {
    const fs::path folder = fs::temp_directory_path() /
                            (std::wstring(L"tdur-presence-session-") + name +
                             L"-" + std::to_wstring(GetCurrentProcessId()));
    std::error_code ignored;
    fs::remove_all(folder, ignored);
    fs::create_directories(folder);
    return folder;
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

// A Discord of the test, for one connection: READY after the handshake, each
// SET_ACTIVITY acknowledged, every frame recorded.
class FakeDiscord {
  public:
    explicit FakeDiscord(std::wstring prefix)
        : name_(std::move(prefix) + L"0") {
        pipe_ =
            CreateNamedPipeW(name_.c_str(), PIPE_ACCESS_DUPLEX,
                             PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1,
                             65536, 65536, 0, nullptr);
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

  private:
    void run() {
        if (pipe_ == INVALID_HANDLE_VALUE)
            return;
        const BOOL connected = ConnectNamedPipe(pipe_, nullptr);
        if ((connected || GetLastError() == ERROR_PIPE_CONNECTED) && !stopping_)
            serve();
        FlushFileBuffers(pipe_);
        DisconnectNamedPipe(pipe_);
        CloseHandle(pipe_);
    }

    void serve() {
        Frame frame;
        if (!read_frame(pipe_, frame) || frame.opcode != Opcode::handshake)
            return;
        record(frame);
        write_all(pipe_, encode_frame(Opcode::frame,
                                      "{\"cmd\":\"DISPATCH\",\"evt\":\"READY\","
                                      "\"data\":{\"v\":1}}"));
        while (read_frame(pipe_, frame)) {
            record(frame);
            if (frame.opcode != Opcode::frame ||
                frame.payload.find("SET_ACTIVITY") == std::string::npos)
                continue;
            write_all(pipe_,
                      encode_frame(Opcode::frame,
                                   "{\"cmd\":\"SET_ACTIVITY\",\"data\":{},"
                                   "\"evt\":null,\"nonce\":\"" +
                                       nonce_of(frame.payload) + "\"}"));
        }
    }

    void record(const Frame& frame) {
        const std::lock_guard lock(mutex_);
        frames_.push_back(frame);
    }

    std::wstring name_;
    HANDLE pipe_ = INVALID_HANDLE_VALUE;
    std::thread thread_;
    std::atomic<bool> stopping_{false};
    std::mutex mutex_;
    std::vector<Frame> frames_;
};

// The SET_ACTIVITY frames received so far.
std::vector<std::string> activities(FakeDiscord& discord) {
    std::vector<std::string> out;
    for (const auto& frame : discord.frames()) {
        if (frame.opcode == Opcode::frame &&
            frame.payload.find("SET_ACTIVITY") != std::string::npos)
            out.push_back(frame.payload);
    }
    return out;
}

// Waits until a SET_ACTIVITY holds every text, for five seconds at most.
bool wait_for_activity(FakeDiscord& discord,
                       std::initializer_list<std::string_view> texts,
                       std::string* found = nullptr) {
    const auto until =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < until) {
        for (const auto& payload : activities(discord)) {
            bool all = true;
            for (const auto text : texts)
                all = all && payload.find(text) != std::string::npos;
            if (all) {
                if (found != nullptr)
                    *found = payload;
                return true;
            }
        }
        Sleep(20);
    }
    return false;
}

void published_state() {
    std::string error;
    const auto state = read_published_state(
        R"({"schema":1,"sequence":2,"pid":1234,"tick_ms":158544812,"mode":1,)"
        R"("modal":0,"world":true,"car":{"id":204,"file":"SLK_55"},)"
        R"("graphics":{"antialias":2,"hdri":1,"quality":2},"language":"fr"})",
        error);
    expect(state && state->pid == 1234 && state->sequence == 2 &&
               state->mode == 1 && state->car_id == 204 &&
               state->car_file == "SLK_55",
           "state: the mod's example read whole");
    const auto unreadable = read_published_state(
        R"({"schema":1,"sequence":3,"pid":1234,"mode":null,"car":null})",
        error);
    expect(unreadable && !unreadable->mode && unreadable->car_id == 0 &&
               unreadable->car_file.empty(),
           "state: unreadable fields are null");
    const auto odd_name = read_published_state(
        R"({"schema":1,"pid":7,"mode":5,"car":{"id":9,"file":"SLK 55"}})",
        error);
    expect(odd_name && odd_name->car_id == 9 && odd_name->car_file.empty(),
           "state: a car name outside the list is never shown");
    expect(!read_published_state(R"({"schema":2,"pid":7,"mode":1})", error),
           "state: another schema refused");
    expect(!read_published_state(R"({"schema":1,"mode":1})", error),
           "state: without the game's process refused");
    expect(!read_published_state("not json", error), "state: not JSON refused");
    expect(!read_published_state(std::string(5000, ' ') + "{}", error),
           "state: longer than 4 KiB refused");
    expect(car_display_name("SLK_55") == "SLK 55" &&
               car_display_name("TT_Coupe") == "TT Coupe",
           "state: car names with spaces");
}

void shown_state() {
    using tdur::presence::activity_for;
    using tdur::presence::kUnknownMode;
    using tdur::presence::Language;
    PublishedState driving;
    driving.pid = 1234;
    driving.mode = 1;
    driving.car_id = 204;
    driving.car_file = "SLK_55";
    const auto shown = presence_state(driving, 1234);
    expect(shown.mode == 1 && shown.car_id == 204 && shown.car_name == "SLK 55",
           "shown: the game's state");
    const auto activity = activity_for(shown, Language::french, 1);
    expect(activity.details == "Conduite libre" && activity.state == "SLK 55",
           "shown: free ride and the car, in French");
    expect(
        activity_for(shown, Language::spanish, 1).details == "Carrera libre" &&
            activity_for(shown, Language::italian, 1).details == "Free ride" &&
            activity_for(shown, Language::german, 1).details == "Freie Fahrt" &&
            activity_for(shown, Language::russian, 1).details ==
                "Свободная езда" &&
            activity_for(shown, static_cast<Language>(99), 1).details ==
                "Free ride",
        "shown: free ride in Spanish, Italian, German, Russian and "
        "fallback");
    expect(presence_state(driving, 999).mode == kUnknownMode,
           "shown: a state of another process is never believed");
    expect(presence_state(std::nullopt, 1234).mode == kUnknownMode,
           "shown: nothing published yet");
    PublishedState unreadable = driving;
    unreadable.mode.reset();
    expect(presence_state(unreadable, 1234).mode == kUnknownMode,
           "shown: an unreadable mode");
    const auto playing =
        activity_for(presence_state(std::nullopt, 1234), Language::english, 1);
    expect(playing.details == "Playing" && playing.state.empty(),
           "shown: playing, never a guessed mode");
}

void game_process() {
    std::string why;
    const GameProcess self{GetCurrentProcessId(),
                           creation_of(GetCurrentProcess())};
    const auto image = own_program().filename().wstring();
    expect(game_process_matches(self, image, why), "process: itself matches");
    expect(!game_process_matches(self, kGameImageName, why) &&
               why.find("image") != std::string::npos,
           "process: another image refused");
    GameProcess later = self;
    later.creation_filetime += 1;
    expect(!game_process_matches(later, image, why) &&
               why.find("creation") != std::string::npos,
           "process: another creation time refused");
    expect(!game_process_matches(GameProcess{}, image, why),
           "process: none named");
    // A process that ended.
    std::wstring command = L"\"" + own_program().wstring() + L"\" --game-child";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                       CREATE_NO_WINDOW, nullptr, nullptr, &startup, &child)) {
        const GameProcess ended{child.dwProcessId, creation_of(child.hProcess)};
        TerminateProcess(child.hProcess, 0);
        WaitForSingleObject(child.hProcess, 5000);
        expect(!game_process_matches(ended, image, why),
               "process: an ended process refused");
        CloseHandle(child.hThread);
        CloseHandle(child.hProcess);
    } else {
        expect(false, "process: child started");
    }
}

void records() {
    const auto folder = temporary_folder(L"records");
    std::string error;
    write_text(folder / L"suspended-pid.json",
               R"({"suspended":true,"pid":4242,)"
               R"("creation_filetime":134392946138756749})");
    const auto game = read_suspended_pid(folder, error);
    expect(game && game->pid == 4242 &&
               game->creation_filetime == 134392946138756749ull,
           "trial: suspended-pid.json read");
    write_text(folder / L"suspended-pid.json",
               R"({"suspended":true,"pid":4242})");
    expect(!read_suspended_pid(folder, error),
           "trial: without the creation time refused");
    expect(!read_suspended_pid(folder / L"absent", error),
           "trial: without the file refused");

    const fs::path report = folder / L"etat" / L"rapports" / L"play-1.json";
    expect(live_session_path(report) ==
               folder / L"etat" / L"en-cours" / L"play-1.json",
           "player: the live record beside the reports");
    fs::create_directories(folder / L"etat" / L"en-cours");
    const auto live = [&](std::string_view text) {
        write_text(live_session_path(report), text);
        return read_live_session(report, error);
    };
    const auto running =
        live(R"({"schema":1,"pid":4242,"creation_filetime":7,)"
             R"("documents":"C:\\Oahu\\joueur\\documents","state":"running"})");
    expect(running && running->game.pid == 4242 &&
               running->game.creation_filetime == 7 &&
               running->documents == fs::path(L"C:\\Oahu\\joueur\\documents") &&
               !running->ended,
           "player: a running session read");
    const auto ended =
        live(R"({"schema":1,"pid":4242,"creation_filetime":7,)"
             R"("documents":"C:\\Oahu\\joueur\\documents","state":"ended"})");
    expect(ended && ended->ended, "player: an ended session read");
    expect(!live(R"({"schema":1,"pid":4242,"creation_filetime":7,)"
                 R"("documents":"\\\\server\\share\\documents",)"
                 R"("state":"running"})"),
           "player: Documents on a remote share refused");
    expect(!live(R"({"schema":1,"pid":4242,"creation_filetime":7,)"
                 R"("documents":"C:\\Oahu\\..\\documents","state":"running"})"),
           "player: Documents that climb refused");
    expect(!live(R"({"schema":1,"pid":4242,"creation_filetime":7,)"
                 R"("documents":"documents","state":"running"})"),
           "player: relative Documents refused");
    expect(!live(R"({"schema":1,"pid":4242,"creation_filetime":7,)"
                 R"("documents":"C:\\Oahu","state":"paused"})"),
           "player: an unknown state refused");
    expect(!live(R"({"schema":1,"pid":4242,"documents":"C:\\Oahu",)"
                 R"("state":"running"})"),
           "player: without the creation time refused");
    expect(is_local_absolute(L"C:\\x") && !is_local_absolute(L"\\\\?\\C:\\x") &&
               !is_local_absolute(L"C:x") &&
               !is_local_absolute(L"\\\\server\\share"),
           "paths: local absolute only");
    std::error_code ignored;
    fs::remove_all(folder, ignored);
}

void session() {
    using tdur::presence::Language;
    const auto folder = temporary_folder(L"session");
    const fs::path state_file = folder / L"tdur-etat-jeu.json";
    std::wstring command = L"\"" + own_program().wstring() + L"\" --game-child";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &child)) {
        expect(false, "session: game child started");
        return;
    }
    const GameProcess game{child.dwProcessId, creation_of(child.hProcess)};
    const std::wstring prefix = L"\\\\.\\pipe\\tdur-presence-session-test-" +
                                std::to_wstring(GetCurrentProcessId()) + L"-";
    std::mutex log_mutex;
    std::vector<std::string> lines;
    const auto logger = [&](std::string_view line) {
        const std::lock_guard lock(log_mutex);
        lines.emplace_back(line);
    };
    PresenceSession::Settings settings;
    settings.client_id = "123456789012345678";
    settings.game = game;
    settings.image_name = own_program().filename().wstring();
    settings.state_file = state_file;
    settings.language = Language::french;
    settings.start_ms = 1764460800000ull;
    settings.pipe_prefix = prefix;
    settings.poll_ms = 50;
    settings.min_interval_ms = 300;
    settings.retry_ms = 300;

    PresenceSession without;
    auto no_application = settings;
    no_application.client_id.clear();
    expect(!without.start(no_application, logger) && !without.started(),
           "session: nothing without an application");
    auto another = settings;
    another.game.creation_filetime += 1;
    expect(!without.start(another, logger) && !without.started(),
           "session: nothing for another process");

    // A file of an earlier session in the same Documents, written before
    // this game existed, even with its process identifier: never believed.
    publish(state_file,
            "{\"schema\":1,\"sequence\":9,\"pid\":" + std::to_string(game.pid) +
                ",\"mode\":5,\"car\":{\"id\":7,\"file\":\"OLD\"}}\n");
    age(state_file, game.creation_filetime - 10'000'000ull);
    {
        FakeDiscord discord(prefix);
        PresenceSession presence;
        expect(presence.start(settings, logger), "session: started");
        const std::string pid = "\"pid\":" + std::to_string(game.pid) + ",";
        std::string first;
        expect(wait_for_activity(discord, {"En jeu", pid}, &first),
               "session: playing until the mod publishes");
        Sleep(400);
        bool earlier = false;
        for (const auto& payload : activities(discord))
            earlier = earlier || payload.find("OLD") != std::string::npos;
        expect(!earlier, "session: a state of an earlier session never shown");
        expect(first.find("\"start\":1764460800000") != std::string::npos,
               "session: the start of the session");
        const auto handshake = discord.frames().front();
        expect(handshake.opcode == Opcode::handshake &&
                   handshake.payload.find("123456789012345678") !=
                       std::string::npos,
               "session: the application of the build");
        publish(
            state_file,
            "{\"schema\":1,\"sequence\":1,\"pid\":" + std::to_string(game.pid) +
                ",\"mode\":1,\"car\":{\"id\":204,\"file\":\"SLK_55\"}}\n");
        expect(wait_for_activity(discord, {"Conduite libre", "SLK 55", pid}),
               "session: free ride and the car");
        publish(state_file, "{\"schema\":1,\"sequence\":2,\"pid\":" +
                                std::to_string(game.pid) +
                                ",\"mode\":2,\"car\":null}\n");
        std::string map;
        expect(wait_for_activity(discord, {"Sur la carte"}, &map) &&
                   map.find("SLK 55") == std::string::npos,
               "session: the map, without the car");
        publish(state_file, "{\"schema\":1,\"sequence\":3,\"pid\":99,"
                            "\"mode\":5,\"car\":null}\n");
        Sleep(600);
        expect(activities(discord).back().find("En épreuve") ==
                   std::string::npos,
               "session: a state of another process never shown");
        TerminateProcess(child.hProcess, 0);
        WaitForSingleObject(child.hProcess, 5000);
        expect(wait_for_activity(discord, {"\"activity\":null"}),
               "session: cleared once the game closed");
        presence.stop();
        expect(!presence.started(), "session: stopped");
    }
    {
        const std::lock_guard lock(log_mutex);
        bool closed = false;
        bool none = false;
        bool other = false;
        for (const auto& line : lines) {
            closed = closed || line == "presence: the game closed";
            none = none ||
                   line == "presence: no Discord application in this build";
            other = other || line.starts_with("presence: not shown, ");
        }
        expect(closed && none && other, "session: each end logged");
    }
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
    std::error_code ignored;
    fs::remove_all(folder, ignored);
}

// By hand only, never by CTest: the presence shown for a few seconds in this
// computer's own Discord, through its real pipe, the "game" being this
// program started again. Free ride with the car first, the map after 16
// seconds (the client's interval is 15), then the game ended and the
// presence cleared. Each line of the log is printed: Discord's answers say
// what it took.
int live_discord(std::wstring_view application, int seconds) {
    using tdur::presence::Language;
    std::string client_id;
    for (const wchar_t c : application) {
        if (c < L'0' || c > L'9')
            return 2;
        client_id += static_cast<char>(c);
    }
    const auto folder = temporary_folder(L"live");
    const fs::path state_file = folder / L"tdur-etat-jeu.json";
    std::wstring command = L"\"" + own_program().wstring() + L"\" --game-child";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &child))
        return 3;
    const GameProcess game{child.dwProcessId, creation_of(child.hProcess)};
    const auto state = [&](int mode, std::string_view car) {
        publish(state_file,
                "{\"schema\":1,\"sequence\":" + std::to_string(mode) +
                    ",\"pid\":" + std::to_string(game.pid) +
                    ",\"mode\":" + std::to_string(mode) +
                    ",\"car\":" + std::string(car) + "}\n");
    };
    state(1, R"({"id":204,"file":"SLK_55"})");
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    std::mutex log_mutex;
    const auto logger = [&](std::string_view line) {
        const std::lock_guard lock(log_mutex);
        std::printf("%.*s\n", static_cast<int>(line.size()), line.data());
        std::fflush(stdout);
    };
    PresenceSession::Settings settings;
    settings.client_id = client_id;
    settings.game = game;
    settings.image_name = own_program().filename().wstring();
    settings.state_file = state_file;
    settings.language = Language::french;
    settings.start_ms = (filetime_value(now) - 116444736000000000ull) / 10000;
    PresenceSession presence;
    if (!presence.start(settings, logger)) {
        TerminateProcess(child.hProcess, 0);
        return 4;
    }
    Sleep(16000);
    state(2, "null");
    Sleep(static_cast<DWORD>(seconds > 16 ? seconds - 16 : 1) * 1000);
    TerminateProcess(child.hProcess, 0);
    WaitForSingleObject(child.hProcess, 5000);
    Sleep(3000); // the thread clears the presence once it sees the end
    presence.stop();
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
    std::error_code ignored;
    fs::remove_all(folder, ignored);
    return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    // The stand-in game: runs until it is ended.
    if (argc == 2 && std::wstring_view(argv[1]) == L"--game-child") {
        Sleep(60000);
        return 0;
    }
    if (argc >= 3 && std::wstring_view(argv[1]) == L"--live-discord")
        return live_discord(argv[2], argc >= 4 ? _wtoi(argv[3]) : 24);
    published_state();
    shown_state();
    game_process();
    records();
    session();
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
