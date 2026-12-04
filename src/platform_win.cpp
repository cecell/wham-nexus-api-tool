// platform.h on Windows: WinHTTP for requests, CNG for MD5, the registry for the user's saved variables.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>

#include <fcntl.h>
#include <io.h>

#include <algorithm>
#include <cctype>
#include <memory>
#include <stdexcept>

#include "platform.h"

namespace plat {

namespace {

std::wstring to_wide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::string to_utf8(const std::wstring& s) {
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

}  // namespace

// ---------------------------------------------------------------- process

void init_console() {
    _setmode(_fileno(stdout), _O_BINARY);
    SetConsoleOutputCP(CP_UTF8);
}

std::vector<std::string> utf8_args(int argc, wchar_t** argv) {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.push_back(to_utf8(argv[i]));
    return args;
}

std::string env(const char* name) {
    std::wstring buf(32768, L'\0');
    DWORD n = GetEnvironmentVariableW(to_wide(name).c_str(), buf.data(), static_cast<DWORD>(buf.size()));
    return n > 0 && n < buf.size() ? to_utf8(buf.substr(0, n)) : std::string();
}

std::string user_env(const char* name) {
    std::string v = env(name);
    if (!v.empty()) return v;
    // A variable set after this shell started is only in the registry so far.
    wchar_t buf[512];
    DWORD size = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Environment", to_wide(name).c_str(), RRF_RT_REG_SZ, nullptr, buf, &size) == ERROR_SUCCESS)
        return to_utf8(buf);
    return {};
}

fs::path exe_path() {
    std::wstring exe(32768, L'\0');
    DWORD n = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
    return n > 0 && n < exe.size() ? fs::path(exe.substr(0, n)) : fs::path();
}

fs::path user_data_dir() {
    std::wstring buf(32768, L'\0');
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf.data(), static_cast<DWORD>(buf.size()));
    return n > 0 && n < buf.size() ? fs::path(buf.substr(0, n)) : fs::path();
}

const char* program_file_name() { return "nexus-api-tool.exe"; }

// ---------------------------------------------------------------- time

long long now_ms() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return static_cast<long long>(u.QuadPart / 10000ULL) - 11644473600000LL;
}

std::tm utc(std::time_t t) {
    std::tm out{};
    gmtime_s(&out, &t);
    return out;
}

std::time_t from_utc(std::tm tm) { return _mkgmtime(&tm); }

void sleep_ms(long long ms) {
    if (ms > 0) Sleep(static_cast<DWORD>(ms));
}

// ---------------------------------------------------------------- files

FILE* open_file(const fs::path& p, const char* mode) { return _wfopen(p.c_str(), to_wide(mode).c_str()); }

bool replace_file(const fs::path& from, const fs::path& to) {
    return MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

long long append_file(const fs::path& p, const std::string& data) {
    HANDLE h = CreateFileW(p.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return -1;
    if (!data.empty()) {
        DWORD written = 0;
        WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &written, nullptr);
    }
    LARGE_INTEGER size{};
    GetFileSizeEx(h, &size);
    CloseHandle(h);
    return static_cast<long long>(size.QuadPart);
}

FileLock::~FileLock() {
    if (handle_) CloseHandle(static_cast<HANDLE>(handle_));
}

bool FileLock::try_lock(const fs::path& p) {
    // Opened with no sharing: a second copy can't open it until this one closes it.
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    handle_ = h;
    return true;
}

// ---------------------------------------------------------------- hashing

std::array<unsigned char, 16> md5(const std::string& data) {
    std::array<unsigned char, 16> hash{};
    if (BCryptHash(BCRYPT_MD5_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())), static_cast<ULONG>(data.size()),
                   hash.data(), static_cast<ULONG>(hash.size())) != 0)
        throw std::runtime_error("could not hash the file");
    return hash;
}

// ---------------------------------------------------------------- HTTP

namespace {

struct HttpCloser {
    void operator()(void* h) const {
        if (h) WinHttpCloseHandle(h);
    }
};
using HttpHandle = std::unique_ptr<void, HttpCloser>;

// What a WinHTTP error code means, in words.
std::string connection_problem(DWORD code, const std::wstring& host) {
    std::string h = to_utf8(host);
    switch (code) {
        case 12007: return "could not find " + h + ". Is the computer online?";
        case 12029: return "could not connect to " + h + ". Is the computer online, or is a firewall blocking nexus-api-tool.exe?";
        case 12002: return h + " took too long to answer (the request timed out). Try again in a few minutes.";
        case 12030: return "the connection to " + h + " was cut off. Try again in a few minutes.";
        case 12175: return "the secure connection to " + h + " failed (certificate or TLS problem).";
        default: return "the request to " + h + " failed (WinHTTP error " + std::to_string(code) + ").";
    }
}

}  // namespace

HttpReply http(const std::string& method, const std::string& url, const std::vector<std::string>& headers,
               const std::string& body, const std::string& user_agent,
               const std::function<void(int, const char*, size_t)>& on_body) {
    HttpReply result;
    std::wstring wurl = to_wide(url);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &parts)) {
        result.error = "bad URL from the server";
        return result;
    }
    std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
    if (parts.lpszExtraInfo) path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);

    HttpHandle session(WinHttpOpen(to_wide(user_agent).c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                   WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) {
        result.error = "could not start WinHTTP";
        return result;
    }
    WinHttpSetTimeouts(session.get(), 30000, 30000, 60000, 120000);
    HttpHandle connection(WinHttpConnect(session.get(), host.c_str(), parts.nPort, 0));
    if (!connection) {
        result.error = "could not connect to the server";
        return result;
    }
    DWORD flags = parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
    HttpHandle request(WinHttpOpenRequest(connection.get(), to_wide(method).c_str(), path.c_str(), nullptr,
                                          WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
    if (!request) {
        result.error = "could not create the request";
        return result;
    }
    for (const auto& h : headers) {
        std::wstring wh = to_wide(h);
        WinHttpAddRequestHeaders(request.get(), wh.c_str(), static_cast<DWORD>(wh.size()), WINHTTP_ADDREQ_FLAG_ADD);
    }
    if (!WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body.data()),
                            static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr)) {
        result.error = connection_problem(GetLastError(), host);
        return result;
    }

    DWORD status = 0, size = sizeof(status);
    WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                        &status, &size, WINHTTP_NO_HEADER_INDEX);
    result.status = static_cast<int>(status);
    DWORD raw_size = 0;
    WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, WINHTTP_NO_OUTPUT_BUFFER, &raw_size,
                        WINHTTP_NO_HEADER_INDEX);
    if (GetLastError() == ERROR_INSUFFICIENT_BUFFER && raw_size > 0) {
        std::wstring raw(raw_size / sizeof(wchar_t) + 1, L'\0');
        if (WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, raw.data(), &raw_size,
                                WINHTTP_NO_HEADER_INDEX)) {
            std::string text = to_utf8(raw.c_str());
            size_t start = 0;
            while (start < text.size()) {
                size_t end = text.find("\r\n", start);
                if (end == std::string::npos) end = text.size();
                std::string line = text.substr(start, end - start);
                size_t colon = line.find(':');
                if (colon != std::string::npos) {
                    std::string value = line.substr(colon + 1);
                    while (!value.empty() && value.front() == ' ') value.erase(0, 1);
                    result.headers.emplace_back(lower(line.substr(0, colon)), value);
                }
                start = end + 2;
            }
        }
    }

    std::vector<char> buffer(1 << 20);
    for (;;) {
        DWORD got = 0;
        if (!WinHttpReadData(request.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &got)) {
            result.error = connection_problem(GetLastError(), host);
            return result;
        }
        if (got == 0) break;
        on_body(result.status, buffer.data(), got);
    }
    return result;
}

}  // namespace plat
