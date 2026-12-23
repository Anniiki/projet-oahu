#pragma once

// Address rules of the launcher's downloads (new policy). Release builds
// accept https only. Test variants may also reach http://127.0.0.1, and only
// that host, so that the end-to-end check can run against a local server.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace tdur::launcher {

enum class UrlMode { https_only, https_or_loopback_http };

struct Url {
    bool secure = true;
    std::string host; // lowercase
    std::uint16_t port = 443;
    std::string target; // path and optional query, starts with '/'
};

// Absolute http(s) URL with a DNS host name (https) or 127.0.0.1 (loopback
// http in test variants), optional port, a path, no user information, no
// fragment, printable ASCII only.
std::optional<Url> parse_url(std::string_view text, UrlMode mode);
std::string to_string(const Url& url);

// Location of a redirect: absolute URL, or absolute path on the same origin.
// The result obeys the same rules as parse_url.
std::optional<Url> resolve_redirect(const Url& current,
                                    std::string_view location, UrlMode mode);

} // namespace tdur::launcher
