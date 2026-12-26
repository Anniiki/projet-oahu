#pragma once

// The test report of a playtester (new policy): one readable text
// file made on demand from the Preferences page, that the tester reads and
// posts in person. The launcher sends nothing.
//
// Only fields named here are written: never the account, the computer's
// name, a folder, a serial number, a save or a crash dump.

#include "tdur/launcher/game_log.hpp"
#include "tdur/launcher/options.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace tdur::launcher {

inline constexpr std::size_t kReportedSessions = 10;
inline constexpr std::size_t kReportedMeasures = 12;
inline constexpr std::size_t kMeasureBytes = 16 * 1024;
// Lines of trouble, and as many of the minutes, and of the wheel.
inline constexpr std::size_t kReportedTrouble = 200;
// The games before the last one, and the lines of each kind kept for them.
inline constexpr std::size_t kReportedEarlier = 2;
inline constexpr std::size_t kReportedEarlierLines = 60;
// A log past this size loses its middle: the file stays easy to post.
inline constexpr std::size_t kReportedLogBytes = 6 * 1024 * 1024;

struct TestReport {
    struct Fact {
        std::string name;
        std::string value;
    };
    std::string version;
    std::string made_at; // UTC
    std::vector<Fact> computer;
    std::vector<Fact> options;
    std::vector<std::string> sessions; // the last one first
    std::vector<std::string> measures; // Shift+F9 reports, last one first
    // The wheel's setup, read and written again: numbers and known words. Or
    // why it could not be read. Empty without one.
    std::string wheel;
    // The report of one game: which one, and its log as game_log.hpp reads
    // it. The general report gives the trouble of the last game,
    // then that of the games before it in `earlier`.
    std::string game;
    std::vector<std::string> log;
    struct Earlier {
        std::string game;
        std::vector<std::string> log;
    };
    std::vector<Earlier> earlier; // the latest one first
};

// One session, from its play-*.json report: result, code, end, exit code and
// anomalies. Its message and its folders are left out. Empty when the text is
// not such a report.
std::string session_summary(std::string_view report_json);
// A Shift+F9 report as it may be posted: printable lines only, without any
// that holds a folder. Empty when the text is not such a report.
std::string shareable_measure(std::string_view text);
std::string write_test_report(const TestReport& report);

// Windows, processor, memory, cards and drivers, screens and controllers.
// A controller is given by its maker and model numbers only.
std::vector<TestReport::Fact> read_computer();
TestReport gather_test_report(const std::filesystem::path& root,
                              std::string version, const OptionValues& values,
                              bool game_running);
// What the report says instead of a log that read_game_log did not give.
std::string game_log_missing(std::string_view error);
// Adds one game to the report: how it ended and its whole log.
void add_game(TestReport& report, const PlayedSession& game,
              const GameLog& log);

// A new file in etat\rapports; the empty path and error when it fails.
std::filesystem::path save_test_report(const std::filesystem::path& root,
                                       const TestReport& report,
                                       std::string& error);

} // namespace tdur::launcher
