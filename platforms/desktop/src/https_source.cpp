#include "jamzero/desktop/app_update.hpp"

#if defined(_WIN32)
#include "jamzero/windows_api.hpp"

#include <winhttp.h>

#include <vector>
#endif

namespace jamzero::desktop {

#if defined(_WIN32)

namespace {

// Closes a WinHTTP handle when it goes out of scope
struct Handle {
    HINTERNET h = nullptr;
    ~Handle() {
        if (h) WinHttpCloseHandle(h);
    }
};

std::string lastError(const char* what) { return std::string(what) + " failed (" + std::to_string(GetLastError()) + ")"; }

}  // namespace

bool HttpsSource::fetch(const std::string& url, const std::function<bool(const uint8_t*, size_t)>& sink, std::string* error) {
    const auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    const std::wstring wide(url.begin(), url.end());  // the addresses are ASCII (checked by readRelease)
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    wchar_t host[256] = {}, path[2048] = {};
    parts.lpszHostName = host;
    parts.dwHostNameLength = 256;
    parts.lpszUrlPath = path;
    parts.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(wide.c_str(), 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS) return fail("not a web address");
    Handle session{WinHttpOpen(L"JamZero", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
    if (!session.h) return fail(lastError("WinHttpOpen"));
    WinHttpSetTimeouts(session.h, 15000, 15000, 15000, 15000);
    Handle connection{WinHttpConnect(session.h, host, parts.nPort, 0)};
    if (!connection.h) return fail(lastError("WinHttpConnect"));
    Handle request{WinHttpOpenRequest(connection.h, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)};
    if (!request.h) return fail(lastError("WinHttpOpenRequest"));
    const wchar_t* headers = L"Accept: application/vnd.github+json\r\n";
    if (!WinHttpSendRequest(request.h, headers, static_cast<DWORD>(-1L), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.h, nullptr)) {
        return fail("cannot reach the server");
    }
    DWORD status = 0, size = sizeof(status);
    WinHttpQueryHeaders(request.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size,
                        WINHTTP_NO_HEADER_INDEX);
    if (status == 404) return fail(update::kNotFound);
    if (status != 200) return fail("the server answered " + std::to_string(status));
    std::vector<uint8_t> buffer(16384);
    for (;;) {
        DWORD read = 0;
        if (!WinHttpReadData(request.h, buffer.data(), static_cast<DWORD>(buffer.size()), &read)) return fail("connection lost");
        if (read == 0) return true;
        if (!sink(buffer.data(), read)) {
            if (error) error->clear();  // the sink refused it: its own reason
            return false;
        }
    }
}

#elif !defined(__APPLE__)

bool HttpsSource::fetch(const std::string&, const std::function<bool(const uint8_t*, size_t)>&, std::string* error) {
    if (error) *error = "not available on this computer";
    return false;
}

#endif

}  // namespace jamzero::desktop
