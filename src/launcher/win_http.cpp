#include "tdur/launcher/platform.hpp"

#include <windows.h>

#include <winhttp.h>

#include <algorithm>
#include <charconv>
#include <format>
#include <system_error>

namespace tdur::launcher {
namespace {

class InternetHandle {
  public:
    explicit InternetHandle(HINTERNET handle) : handle_(handle) {}
    ~InternetHandle() {
        if (handle_ != nullptr)
            WinHttpCloseHandle(handle_);
    }
    InternetHandle(const InternetHandle&) = delete;
    InternetHandle& operator=(const InternetHandle&) = delete;
    HINTERNET get() const { return handle_; }
    explicit operator bool() const { return handle_ != nullptr; }

  private:
    HINTERNET handle_;
};

std::string failure(std::string_view step) {
    return std::format("{} failed (error {})", step, GetLastError());
}

bool is_redirect(unsigned status) {
    return status == 301 || status == 302 || status == 303 || status == 307 ||
           status == 308;
}

std::wstring query_text(HINTERNET request, DWORD info) {
    DWORD size = 0;
    WinHttpQueryHeaders(request, info, WINHTTP_HEADER_NAME_BY_INDEX,
                        WINHTTP_NO_OUTPUT_BUFFER, &size,
                        WINHTTP_NO_HEADER_INDEX);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || size == 0 ||
        size > 16 * 1024)
        return {};
    std::wstring text(size / sizeof(wchar_t) + 1, L'\0');
    if (!WinHttpQueryHeaders(request, info, WINHTTP_HEADER_NAME_BY_INDEX,
                             text.data(), &size, WINHTTP_NO_HEADER_INDEX))
        return {};
    text.resize(size / sizeof(wchar_t));
    return text;
}

} // namespace

WinHttpTransport::WinHttpTransport(const std::wstring& user_agent,
                                   HttpTimeouts timeouts,
                                   bool direct_connection) {
    const HINTERNET session =
        WinHttpOpen(user_agent.c_str(),
                    direct_connection ? WINHTTP_ACCESS_TYPE_NO_PROXY
                                      : WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session == nullptr)
        return;
    WinHttpSetTimeouts(session, timeouts.resolve_ms, timeouts.connect_ms,
                       timeouts.send_ms, timeouts.receive_ms);
    // Redirects are followed by the caller, one checked hop at a time.
    DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(session, WINHTTP_OPTION_REDIRECT_POLICY, &policy,
                     sizeof(policy));
    session_ = session;
}

WinHttpTransport::~WinHttpTransport() {
    if (session_ != nullptr)
        WinHttpCloseHandle(static_cast<HINTERNET>(session_));
}

bool WinHttpTransport::get(const Url& url, const ByteSink& sink,
                           HttpResult& result, std::string& error) {
    result = {};
    if (session_ == nullptr) {
        error = "HTTP session unavailable";
        return false;
    }
    const InternetHandle connection(WinHttpConnect(
        static_cast<HINTERNET>(session_), widen(url.host).c_str(),
        static_cast<INTERNET_PORT>(url.port), 0));
    if (!connection) {
        error = failure("connect");
        return false;
    }
    const InternetHandle request(WinHttpOpenRequest(
        connection.get(), L"GET", widen(url.target).c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
        url.secure ? WINHTTP_FLAG_SECURE : 0));
    if (!request) {
        error = failure("open request");
        return false;
    }
    DWORD feature = WINHTTP_DISABLE_COOKIES;
    WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &feature,
                     sizeof(feature));
    if (!WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
        error = failure("send");
        return false;
    }
    if (!WinHttpReceiveResponse(request.get(), nullptr)) {
        error = failure("receive");
        return false;
    }
    DWORD status = 0;
    DWORD size = sizeof(status);
    if (!WinHttpQueryHeaders(request.get(),
                             WINHTTP_QUERY_STATUS_CODE |
                                 WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &size,
                             WINHTTP_NO_HEADER_INDEX)) {
        error = failure("status");
        return false;
    }
    result.status = status;
    if (is_redirect(status)) {
        result.location =
            narrow(query_text(request.get(), WINHTTP_QUERY_LOCATION));
        return true;
    }
    if (status == 429 || status == 503) {
        const auto text =
            narrow(query_text(request.get(), WINHTTP_QUERY_RETRY_AFTER));
        std::uint64_t seconds = 0;
        const auto [end, parse_error] =
            std::from_chars(text.data(), text.data() + text.size(), seconds);
        if (parse_error == std::errc{} && end == text.data() + text.size())
            result.retry_after_seconds = seconds;
    }
    if (status != 200)
        return true;
    std::vector<std::uint8_t> buffer;
    for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request.get(), &available)) {
            error = failure("read");
            return false;
        }
        if (available == 0)
            break;
        buffer.resize(std::min<DWORD>(available, 1u << 20));
        DWORD read = 0;
        if (!WinHttpReadData(request.get(), buffer.data(),
                             static_cast<DWORD>(buffer.size()), &read)) {
            error = failure("read");
            return false;
        }
        if (read == 0)
            break;
        if (!sink(std::span<const std::uint8_t>(buffer.data(), read))) {
            result.aborted = true;
            error = "download stopped";
            return false;
        }
    }
    return true;
}

} // namespace tdur::launcher
