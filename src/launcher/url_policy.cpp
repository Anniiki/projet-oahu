#include "tdur/launcher/url_policy.hpp"

#include "tdur/launcher/basics.hpp"

#include <charconv>
#include <system_error>

namespace tdur::launcher {
namespace {

bool is_dns_name(std::string_view host) {
    if (host.empty() || host.size() > 253)
        return false;
    std::size_t labels = 0;
    std::size_t start = 0;
    bool last_numeric = true;
    for (;;) {
        const auto dot = host.find('.', start);
        const auto label = host.substr(start, dot == std::string_view::npos
                                                  ? std::string_view::npos
                                                  : dot - start);
        if (label.empty() || label.size() > 63 || label.front() == '-' ||
            label.back() == '-')
            return false;
        last_numeric = true;
        for (const char c : label) {
            const bool digit = c >= '0' && c <= '9';
            if (!digit && !(c >= 'a' && c <= 'z') && c != '-')
                return false;
            if (!digit)
                last_numeric = false;
        }
        ++labels;
        if (dot == std::string_view::npos)
            break;
        start = dot + 1;
    }
    // At least two labels, and never an IP address in disguise.
    return labels >= 2 && !last_numeric;
}

bool is_target(std::string_view target) {
    if (target.empty() || target.front() != '/' || target.size() > 4096)
        return false;
    if (target.size() > 1 && target[1] == '/')
        return false;
    for (const char c : target) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 0x21 || u > 0x7E)
            return false;
        switch (c) {
        case '#':
        case '\\':
        case '"':
        case '<':
        case '>':
        case '^':
        case '`':
        case '{':
        case '|':
        case '}':
            return false;
        default:
            break;
        }
    }
    return true;
}

} // namespace

std::optional<Url> parse_url(std::string_view text, UrlMode mode) {
    Url url;
    std::string_view rest;
    if (text.starts_with("https://")) {
        url.secure = true;
        url.port = 443;
        rest = text.substr(8);
#if defined(TDUR_LAUNCHER_FIXTURE)
        // Test variants only: plain http towards the local test server.
    } else if (text.starts_with("http://") &&
               mode == UrlMode::https_or_loopback_http) {
        url.secure = false;
        url.port = 80;
        rest = text.substr(7);
#endif
    } else {
        return std::nullopt;
    }
#if !defined(TDUR_LAUNCHER_FIXTURE)
    (void)mode; // a release build never accepts http, whatever the mode
#endif
    const auto slash = rest.find('/');
    if (slash == std::string_view::npos)
        return std::nullopt;
    const auto hostPort = rest.substr(0, slash);
    const auto target = rest.substr(slash);
    if (hostPort.empty() || hostPort.find('@') != std::string_view::npos)
        return std::nullopt;
    auto host = hostPort;
    const auto colon = hostPort.find(':');
    if (colon != std::string_view::npos) {
        host = hostPort.substr(0, colon);
        const auto digits = hostPort.substr(colon + 1);
        if (digits.empty() || digits.size() > 5 || digits.front() == '0')
            return std::nullopt;
        unsigned value = 0;
        const auto [end, error] = std::from_chars(
            digits.data(), digits.data() + digits.size(), value);
        if (error != std::errc{} || end != digits.data() + digits.size() ||
            value == 0 || value > 65535)
            return std::nullopt;
        url.port = static_cast<std::uint16_t>(value);
    }
    url.host = ascii_lower(host);
    if (url.secure) {
        if (!is_dns_name(url.host))
            return std::nullopt;
    }
#if defined(TDUR_LAUNCHER_FIXTURE)
    else if (!mutant_active("any-host-http") && url.host != "127.0.0.1") {
        return std::nullopt;
    }
#endif
    if (!is_target(target))
        return std::nullopt;
    url.target = std::string(target);
    return url;
}

std::string to_string(const Url& url) {
    std::string text = url.secure ? "https://" : "http://";
    text += url.host;
    if (url.port != (url.secure ? 443 : 80)) {
        text += ':';
        text += std::to_string(url.port);
    }
    text += url.target;
    return text;
}

std::optional<Url> resolve_redirect(const Url& current,
                                    std::string_view location, UrlMode mode) {
    if (location.starts_with("/") && !location.starts_with("//")) {
        Url next = current;
        next.target = std::string(location);
        // Same origin: reuse the full parser so the target obeys every rule.
        return parse_url(to_string(next), mode);
    }
    return parse_url(location, mode);
}

} // namespace tdur::launcher
