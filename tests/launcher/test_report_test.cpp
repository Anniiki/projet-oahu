// The playtester's report: what it holds, and above all what it
// never holds, on synthetic files in a folder of the test's own. With
// --show, it prints the report of this computer for a check by hand; with
// --log and a file, a real log as the launcher shows and shares it.

#include "tdur/launcher/game_log.hpp"
#include "tdur/launcher/platform.hpp"
#include "tdur/launcher/player.hpp"
#include "tdur/launcher/test_report.hpp"

#include <windows.h>

#include <cstdio>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace {

using namespace tdur::launcher;
namespace fs = std::filesystem;

int checks = 0;
int failures = 0;

void expect(bool ok, const char* label) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL: %s\n", label);
    }
}

bool holds(std::string_view text, std::string_view part) {
    return text.find(part) != std::string_view::npos;
}

constexpr std::string_view kSession =
    R"({"command":"play","result":"alarm","code":"startup-failed",)"
    R"("message":"C:\\Users\\Someone\\secret","details":{)"
    R"("session":"20261225-010203","root":"C:\\Users\\Someone\\ProjetOahu",)"
    R"("documents":"C:\\Users\\Someone\\Documents","end_reason":"crash",)"
    R"("exit_code":3221225477,"anomalies":["observer-log-unreadable",)"
    R"("C:\\Users\\Someone"]}})";

constexpr std::string_view kMeasure =
    "Projet O'ahu performance report\r\nVersion: 0.1.1\r\n"
    "Renderer: Direct3D 12\r\nFrames per second: 141.2\r\n"
    "Added by hand: C:\\Users\\Someone\r\nBad\x01line\r\nGPU: 97%\r\n";

void test_parts() {
    const auto session = session_summary(kSession);
    expect(session == "20261225-010203: alarm, startup-failed, end crash, "
                      "exit code 0xC0000005, observer-log-unreadable",
           "session: result, end, exit code and anomalies");
    expect(!holds(session, "Someone"), "session: no folder, no message");
    expect(session_summary("{}").empty() &&
               session_summary("not json").empty() &&
               session_summary(R"({"command":"check","result":"ok",)"
                               R"("code":"compatible"})")
                   .empty(),
           "session: only the report of a game");
    const auto measure = shareable_measure(kMeasure);
    expect(holds(measure, "Frames per second: 141.2\r\n") &&
               holds(measure, "GPU: 97%\r\n"),
           "measure: its figures");
    expect(!holds(measure, "Someone") && !holds(measure, "Bad"),
           "measure: neither folder nor control character");
    expect(shareable_measure("Something else\r\nGPU: 97%\r\n").empty(),
           "measure: another file is refused");
}

constexpr std::string_view kLog =
    "project=x pid=1 tid=2 tick=1000 event=hooks-installed error=0 "
    "reason=none path=\r\n"
    "project=x pid=1 tid=2 tick=1500 event=file-write-observed error=0 "
    "count=1 reason=none path=C:\\Users\\Some One\\my file.txt\r\n"
    "project=x pid=1 tid=2 tick=2000 event=nt-name-form-refused error=5 "
    "reason=x path=\\??\\regmon\r\n"
    "project=x pid=1 tid=2 tick=3000 event=device-lost error=0 "
    "reason=C:\\Users\\Some One\\a b path=\r\n"
    "project=x pid=1 tid=2 tick=3661234 event=device-lost error=0 "
    "reason=D:/Games/Some One/c path=\r\n"
    "project=x pid=1 tid=2 tick=3661234 event=play-minute error=0 "
    "reason=fps=60.0 limit=gpu mode=17 world=1 car=TT_Cpe_QS path=\r\n"
    "project=x pid=1 tid=2 tick=3661234 event=wheel-drive-off error=0 "
    "reason=gate=0 path=\r\n"
    "not an event of the mod: Some One\r\n";

// Other programs of the player, the game's own words and its commands.
constexpr std::string_view kPrograms =
    "tick=1 event=gamepad-guide-foreground error=0 reason=delay_ms=300 "
    "game=0 image=Private Chat.exe class=My Window visible=1 cloaked=0 path=\n"
    "tick=2 event=foreground-cursor-released error=0 reason=count=2 "
    "image=Discord.exe class=Chrome_WidgetWin_1 path=\n"
    "tick=3 event=gamepad-guide-foreground error=0 reason=game=1 image=game "
    "class=tdu visible=1 path=\n"
    "tick=4 event=foreground-cursor-released error=0 reason=n=1 "
    "image=explorer.exe class=ForegroundStaging path=\n"
    "tick=5 event=file-open error=0 caller_image=main caller_rva=0x1 "
    "reason=none path=\n"
    "tick=6 event=fscmd error=0 reason=src=flash text=nameSomeone arg2=0 "
    "path=\n"
    "tick=7 event=fscmd error=0 reason=src=flash text=sndp:driveout arg2=0 "
    "path=\n"
    "tick=8 event=fscmd error=0 reason=src=flash text=nameSome One arg2=8 "
    "path=\n"
    "tick=9 event=fscmd error=0 reason=src=flash text=name Some One arg2=9 "
    "path=\n"
    "tick=10 event=fscmd error=0 reason=src=flash text=name Some One path=\n";

void test_log() {
    const auto log = parse_game_log(kLog);
    expect(log.lines.size() == 6 && log.problems == 2 &&
               log.length_ms == 3660234,
           "log: its events, its trouble and its length");
    std::string all;
    for (const auto& line : log.lines)
        all += game_log_text(line) + "\n";
    expect(all.starts_with("0:00:00.000  hooks-installed\n") &&
               holds(all, "0:00:00.500  file-write-observed count=1 [file]\n"),
           "log: time since the start, empty fields left out");
    expect(holds(all, "0:00:02.000  device-lost [file] (x2)"),
           "log: the same line again counted");
    expect(!holds(all, "Some") && !holds(all, "One") && !holds(all, "file.txt"),
           "log: no folder and no file name");
    // Names of the mod's own events: whole words count, not pieces of them.
    for (const auto& [name, problem] :
         {std::pair{"display-hooks-installed", false},
          {"gearbox-mode-change", false},
          {"unconfined-write-refused", false},
          {"d3d12-direct-device-removed", true},
          {"present-stall", true},
          {"language-default-applied", false},
          {"pad-layer-access-fault", true},
          {"menu-quit-exception", true},
          {"perf-panel-draw-failed", true}}) {
        const auto one = parse_game_log(std::format("tick=1 event={}\n", name));
        expect(one.lines.size() == 1 && one.lines[0].problem == problem, name);
    }
    std::string programs;
    for (const auto& line : parse_game_log(kPrograms).lines)
        programs += line.text + "\n";
    expect(!holds(programs, "Private") && !holds(programs, "Chat") &&
               !holds(programs, "My Window") && !holds(programs, "Discord") &&
               !holds(programs, "Chrome") && !holds(programs, "Some") &&
               !holds(programs, "One"),
           "log: neither another program nor a name in a command");
    expect(holds(programs, "delay_ms=300 game=0 [other program]\n") &&
               holds(programs, "image=game class=tdu visible=1\n") &&
               holds(programs, "image=explorer.exe class=ForegroundStaging") &&
               holds(programs, "caller_image=main caller_rva=0x1") &&
               holds(programs, "text=name... arg2=0\n") &&
               holds(programs, "text=name... arg2=8\n") &&
               holds(programs, "text=name... arg2=9\n") &&
               holds(programs, "text=sndp:driveout arg2=0\n"),
           "log: the game, Windows and the sounds stay");
    std::string much;
    for (std::size_t i = 0; i < kGameLogLines + 50; ++i)
        much += std::format("tick={} event={} reason={} path=\n", i,
                            i == 20000   ? "device-lost"
                            : i == 12030 ? "device-lost"
                                         : "e",
                            i);
    const auto cut = parse_game_log(much);
    expect(cut.lines.size() == kGameLogLines + 2 && cut.left_out == 49 &&
               cut.lines[kGameLogLines / 5].text == "[49 lines left out]" &&
               cut.lines[kGameLogLines / 5 + 1].text ==
                   "device-lost reason=12030" &&
               cut.problems == 2 && cut.lines.front().text == "e reason=0" &&
               cut.lines.back().text ==
                   std::format("e reason={}", kGameLogLines + 49),
           "log: past the limit, the middle goes, its trouble stays");
    TestReport report;
    PlayedSession game;
    game.name = "20261225T021005Z";
    game.start_ms = session_start_ms(game.name);
    game.end = game_end("crash-dumped");
    game.reason = "crash-dumped";
    expect(game.start_ms == 1798164605000ull &&
               session_start_ms("20261325T021005Z") == 0 &&
               session_start_ms("other") == 0,
           "session: its start from its name");
    expect(game_title(game, 60, true) ==
                   "25/12/2026, 03:10 : le jeu a planté" &&
               game_title(game, -180, false) ==
                   "2026-12-24, 23:10: the game crashed",
           "session: local time and end");
    expect(game_end("exit") == GameEnd::normal &&
               game_end("closed-during-hang") == GameEnd::froze &&
               game_end("startup-failed") == GameEnd::not_started &&
               game_end("deadline") == GameEnd::unexpected &&
               game_end("launcher-failure") == GameEnd::unexpected &&
               game_end("") == GameEnd::interrupted,
           "session: how it ended");
    GameLog large;
    for (int i = 0; i < 30000; ++i)
        large.lines.push_back({0, std::string(300, 'a'), false, 1});
    add_game(report, game, large);
    const auto text = write_test_report(report);
    expect(text.size() < kReportedLogBytes + 4096 &&
               holds(text, " lines left out]") && holds(text, "crash-dumped"),
           "report: a large log loses its middle");
}

void test_file() {
    std::error_code code;
    const auto root =
        fs::temp_directory_path() /
        widen(std::format("tdur-test-report-{}-{}", GetCurrentProcessId(),
                          GetTickCount64()));
    fs::create_directories(root / L"joueur" / L"rapports", code);
    std::string error;
    OptionValues values;
    const auto empty =
        write_test_report(gather_test_report(root, "0.1.2", values, false));
    expect(holds(empty, "Last sessions ==\r\nnone") &&
               holds(empty, "(Shift+F9 in the game) ==\r\nnone"),
           "file: a root without any game");

    fs::create_directories(report_folder(root), code);
    for (int i = 0; i < 14; ++i) {
        expect(write_new_file(report_folder(root) /
                                  widen(std::format("play-{:02}.json", i)),
                              kSession, error) &&
                   write_new_file(root / L"joueur" / L"rapports" /
                                      widen(std::format(
                                          "performance-20261225-{:06}.txt", i)),
                                  kMeasure, error),
               "file: fixtures written");
    }
    values.set("controls.glyphs", "xbox360");
    const auto wheel = root / L"etat" / L"volant.txt";
    fs::create_directories(wheel.parent_path(), code);
    expect(write_new_file(wheel, "tdur-wheel 1\nSome One\n", error),
           "wheel: fixture written");
    const auto refused =
        write_test_report(gather_test_report(root, "0.1.2", values, false));
    expect(holds(refused, "== Steering wheel ==\r\nrefused by the launcher") &&
               !holds(refused, "Some One"),
           "wheel: an unknown text is never copied");
    fs::remove(wheel, code);
    expect(!holds(write_test_report(
                      gather_test_report(root, "0.1.2", values, false)),
                  "Steering wheel"),
           "wheel: nothing said without a setup");
    fs::create_directories(wheel, code);
    const auto unread =
        write_test_report(gather_test_report(root, "0.1.2", values, false));
    expect(holds(unread, "== Steering wheel ==\r\ncannot be read\r\n") &&
               !holds(unread, "\\"),
           "wheel: a file that cannot be read is said, without its folder");
    fs::remove(wheel, code);
    expect(write_new_file(wheel,
                          "tdur-wheel 1\ndevice 046d c24f 0\nforce 30\n"
                          "steer_left 0 axis 0 32768 0\n"
                          "steer_right 0 axis 0 32768 65535\n"
                          "throttle 0 axis 1 65535 0\n"
                          "brake 0 axis 5 65535 0\n",
                          error),
           "wheel: fixture written");
    const auto session = session_folder(root) / L"20261225T021005Z";
    const auto earlier = session_folder(root) / L"20261224T021005Z-interrompue";
    fs::create_directories(session, code);
    fs::create_directories(earlier, code);
    expect(write_new_file(session / L"bilan.json",
                          R"({"end_reason":"hang-stopped","exit_code":3,)"
                          R"("root":"C:\\Users\\Someone"})",
                          error) &&
               write_new_file(session / L"observer.log", kLog, error) &&
               write_new_file(session / L"tdur-1.dmp", "x", error),
           "sessions: fixtures written");
    const auto games = played_sessions(root, false);
    expect(games.size() == 2 && games[0].end == GameEnd::froze &&
               games[0].exit_code == 3 && games[0].crash_file &&
               games[1].end == GameEnd::interrupted && !games[1].crash_file,
           "sessions: listed, the last one first");
    // The next start found the files of the earlier game: same second.
    const auto found = session_folder(root) / L"20261225T031005Z-interrompue";
    const auto next = session_folder(root) / L"20261225T031005Z";
    const auto large = found / L"observer.log";
    fs::create_directories(found, code);
    fs::create_directories(next, code);
    const auto playing = played_sessions(root, true);
    const auto ended = played_sessions(root, false);
    expect(playing.size() == 3 && playing[0].recovered && ended.size() == 4 &&
               !ended[0].recovered && ended[1].recovered &&
               holds(game_title(ended[1], 0, false), "earlier game"),
           "sessions: the one being played and the one found by its start");
    expect(write_new_file(next / L"bilan.json",
                          R"({"end_reason":"exit","exit_code":1,)"
                          R"("crash_handler_armed":false})",
                          error) &&
               played_sessions(root, false)[0].end == GameEnd::not_started,
           "sessions: a game that never ran is said so");
    expect(write_new_file(large, "x", error), "sessions: large log written");
    fs::resize_file(large, kGameLogBytes + 1, code);
    expect(!code && !read_game_log(root, ended[1], error) &&
               error == kGameLogTooLarge,
           "sessions: a log past the limit is not said missing");
    fs::remove_all(found, code);
    fs::remove_all(next, code);
    expect(
        !read_game_log(root, games[1], error) &&
            !read_game_log(root, {"..\\x", 0, {}, {}, 0, false, false}, error),
        "sessions: no log, or not a session");
    // A cable that comes and goes, after two lines of trouble.
    const auto loose = session_folder(root) / L"20261225T041005Z";
    std::string flaps = "tick=1 event=device-lost reason=1 path=\n"
                        "tick=2 event=device-lost reason=2 path=\n"
                        "tick=2 event=play-minute reason=fps=60.0 path=\n";
    for (std::size_t i = 0; i < kReportedTrouble * 2; ++i)
        flaps += std::format("tick={} event=wheel-drive-{} reason=gate=0 "
                             "path=\n",
                             i + 3, i % 2 == 0 ? "off" : "on");
    fs::create_directories(loose, code);
    expect(write_new_file(loose / L"bilan.json", R"({"end_reason":"exit"})",
                          error) &&
               write_new_file(loose / L"observer.log", flaps, error),
           "trouble: fixture written");
    const auto flapped = gather_test_report(root, "0.1.2", values, false);
    expect(flapped.log.size() == kReportedTrouble + 3 &&
               holds(flapped.log.front(), "device-lost reason=1") &&
               holds(flapped.log.back(), "wheel-drive-on"),
           "trouble: never hidden by the wheel's lines");
    const auto listed = write_test_report(flapped);
    expect(flapped.earlier.size() == kReportedEarlier &&
               holds(flapped.earlier[0].game,
                     game_end_text(games[0].end, false)) &&
               !flapped.earlier[0].log.empty() &&
               flapped.earlier[1].log.size() == 1 &&
               holds(flapped.earlier[1].log[0], "left no log") &&
               holds(listed, "Earlier game") && !holds(listed, "Someone"),
           "earlier: the two games before the last one, bounded");
    fs::remove_all(loose, code);
    const auto report = gather_test_report(root, "0.1.2", values, false);
    expect(report.sessions.size() == kReportedSessions &&
               report.measures.size() == kReportedMeasures,
           "file: bounded sessions and measures");
    const auto file = save_test_report(root, report, error);
    std::string text;
    expect(!file.empty() && read_small_file(file, 1 << 20, text, error) &&
               text == write_test_report(report),
           "file: written as composed");
    expect(holds(text, "Version: 0.1.2") &&
               holds(text, "controls.glyphs: xbox360") &&
               holds(text, "display.frame_cap: default") &&
               holds(text, "Windows: Windows 1") && holds(text, "Processor: "),
           "file: version, options and computer");
    wchar_t name[256]{};
    DWORD size = static_cast<DWORD>(std::size(name));
    expect(holds(text, "device-lost [file] (x2)") &&
               holds(text, "play-minute reason=fps=60.0 limit=gpu mode=17") &&
               holds(text, "wheel-drive-off reason=gate=0") &&
               holds(text, "== Steering wheel ==\r\ntdur-wheel 1\r\n") &&
               holds(text, "device 046d c24f 0\r\n") &&
               !holds(text, "hooks-installed"),
           "file: the trouble and the minutes of the last game only");
    expect(!holds(text, "Someone") && !holds(text, "Some One") &&
               !holds(text, "\\") &&
               !holds(text, narrow(root.filename().wstring())),
           "file: no folder at all");
    expect(!GetComputerNameW(name, &size) || size < 6 ||
               !holds(text, narrow(name)),
           "file: not the computer's name");
    expect(remove_tree(root, error), "file: folder of the test removed");
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--show") {
        const auto text = write_test_report(gather_test_report(
            fs::path(L"Z:\\none"), "test", OptionValues{}, false));
        std::fwrite(text.data(), 1, text.size(), stdout);
        return 0;
    }
    if (argc == 3 && std::string_view(argv[1]) == "--log") {
        std::string text;
        std::string error;
        if (!read_small_file(fs::path(argv[2]), kGameLogBytes, text, error)) {
            std::printf("%s\n", error.c_str());
            return 1;
        }
        const auto log = parse_game_log(text);
        for (const auto& line : log.lines)
            std::printf("%c %s\n", line.problem ? '!' : ' ',
                        game_log_text(line).c_str());
        return 0;
    }
    test_parts();
    test_log();
    test_file();
    std::printf("test report: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
