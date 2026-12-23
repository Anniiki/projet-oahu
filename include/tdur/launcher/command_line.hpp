#pragma once

// Command-line plumbing shared by the launcher's programs: strict option
// parsing, child processes, standard handles and small JSON results.

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace tdur::launcher {

struct Arguments {
    std::set<std::wstring> flags;
    std::map<std::wstring, std::wstring> values;
    bool has(std::wstring_view flag) const;
    const std::wstring* value(std::wstring_view name) const;
};

// Every option must be known, given once; value options take one argument.
std::optional<Arguments>
parse_arguments(const std::vector<std::wstring>& args,
                const std::set<std::wstring>& flag_names,
                const std::set<std::wstring>& value_names, std::string& error);

std::vector<std::wstring> arguments_of_process();
std::optional<std::filesystem::path> executable_path();
bool same_name_ignoring_case(std::wstring_view a, std::wstring_view b);

// Windows quoting rules for one argument of a command line.
std::wstring quote_argument(std::wstring_view argument);

struct ChildProcess {
    void* process = nullptr;
    unsigned long id = 0;
};
// The child runs in its own folder; no handle is inherited. hidden_console
// keeps a console child without a window of its own (test variants).
std::optional<ChildProcess>
start_child(const std::filesystem::path& program,
            const std::vector<std::wstring>& arguments, bool hidden_console,
            std::string& error);
void close_child(ChildProcess& child);

void write_standard_output(std::string_view text);
void write_standard_error(std::string_view text);

class JsonObject {
  public:
    void text(std::string_view key, std::string_view value);
    void number(std::string_view key, std::uint64_t value);
    void boolean(std::string_view key, bool value);
    std::string str() const;

  private:
    std::vector<std::string> fields_;
};

} // namespace tdur::launcher
