#include "tdur/launcher/command_line.hpp"

#include "tdur/launcher/json.hpp"
#include "tdur/launcher/platform.hpp"

#include <windows.h>

#include <shellapi.h>

#include <format>

namespace tdur::launcher {
namespace {

void write_handle(DWORD which, std::string_view text) {
    const HANDLE handle = GetStdHandle(which);
    if (handle == nullptr || handle == INVALID_HANDLE_VALUE)
        return;
    DWORD written = 0;
    WriteFile(handle, text.data(), static_cast<DWORD>(text.size()), &written,
              nullptr);
}

} // namespace

bool Arguments::has(std::wstring_view flag) const {
    return flags.contains(std::wstring(flag));
}

const std::wstring* Arguments::value(std::wstring_view name) const {
    const auto found = values.find(std::wstring(name));
    return found == values.end() ? nullptr : &found->second;
}

std::optional<Arguments>
parse_arguments(const std::vector<std::wstring>& args,
                const std::set<std::wstring>& flag_names,
                const std::set<std::wstring>& value_names, std::string& error) {
    Arguments parsed;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const auto& argument = args[i];
        if (flag_names.contains(argument)) {
            if (!parsed.flags.insert(argument).second) {
                error = "repeated option " + narrow(argument);
                return std::nullopt;
            }
            continue;
        }
        if (value_names.contains(argument)) {
            if (i + 1 >= args.size()) {
                error = "missing value for " + narrow(argument);
                return std::nullopt;
            }
            if (!parsed.values.emplace(argument, args[i + 1]).second) {
                error = "repeated option " + narrow(argument);
                return std::nullopt;
            }
            ++i;
            continue;
        }
        error = "unknown option " + narrow(argument);
        return std::nullopt;
    }
    return parsed;
}

std::vector<std::wstring> arguments_of_process() {
    std::vector<std::wstring> out;
    int count = 0;
    wchar_t** values = CommandLineToArgvW(GetCommandLineW(), &count);
    if (values == nullptr)
        return out;
    for (int i = 1; i < count; ++i)
        out.emplace_back(values[i]);
    LocalFree(values);
    return out;
}

std::optional<std::filesystem::path> executable_path() {
    std::wstring buffer(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, buffer.data(),
                                            static_cast<DWORD>(buffer.size()));
    if (length == 0 || length >= buffer.size())
        return std::nullopt;
    buffer.resize(length);
    return std::filesystem::path(buffer);
}

bool same_name_ignoring_case(std::wstring_view a, std::wstring_view b) {
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(),
                                static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

std::wstring quote_argument(std::wstring_view argument) {
    if (!argument.empty() &&
        argument.find_first_of(L" \t\n\v\"") == std::wstring_view::npos)
        return std::wstring(argument);
    std::wstring out = L"\"";
    std::size_t backslashes = 0;
    for (const wchar_t c : argument) {
        if (c == L'\\') {
            ++backslashes;
            continue;
        }
        if (c == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
        } else {
            out.append(backslashes, L'\\');
            out.push_back(c);
        }
        backslashes = 0;
    }
    out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}

std::optional<ChildProcess>
start_child(const std::filesystem::path& program,
            const std::vector<std::wstring>& arguments, bool hidden_console,
            std::string& error) {
    std::wstring command = quote_argument(program.wstring());
    for (const auto& argument : arguments) {
        command += L' ';
        command += quote_argument(argument);
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION information{};
    const std::wstring folder = program.parent_path().wstring();
    const DWORD flags =
        CREATE_UNICODE_ENVIRONMENT | (hidden_console ? CREATE_NO_WINDOW : 0);
    if (!CreateProcessW(program.c_str(), command.data(), nullptr, nullptr,
                        FALSE, flags, nullptr, folder.c_str(), &startup,
                        &information)) {
        error = std::format("cannot start {} (error {})",
                            narrow(program.wstring()), GetLastError());
        return std::nullopt;
    }
    CloseHandle(information.hThread);
    ChildProcess child;
    child.process = information.hProcess;
    child.id = information.dwProcessId;
    return child;
}

void close_child(ChildProcess& child) {
    if (child.process != nullptr)
        CloseHandle(static_cast<HANDLE>(child.process));
    child.process = nullptr;
}

void write_standard_output(std::string_view text) {
    write_handle(STD_OUTPUT_HANDLE, text);
}

void write_standard_error(std::string_view text) {
    write_handle(STD_ERROR_HANDLE, text);
}

void JsonObject::text(std::string_view key, std::string_view value) {
    fields_.push_back(json::quote(key) + ": " + json::quote(value));
}

void JsonObject::number(std::string_view key, std::uint64_t value) {
    fields_.push_back(json::quote(key) + ": " + std::to_string(value));
}

void JsonObject::boolean(std::string_view key, bool value) {
    fields_.push_back(json::quote(key) + ": " + (value ? "true" : "false"));
}

std::string JsonObject::str() const {
    std::string out = "{";
    for (std::size_t i = 0; i < fields_.size(); ++i) {
        out += i == 0 ? "\n  " : ",\n  ";
        out += fields_[i];
    }
    out += "\n}\n";
    return out;
}

} // namespace tdur::launcher
