// The operating system, behind one small interface: every Win32 / POSIX call nexus-api-tool makes goes through here
// (platform_win.cpp, platform_posix.cpp). The rest of the tool is the same on every system.
//
// Text is UTF-8 everywhere (std::string); paths are std::filesystem::path, made from UTF-8 with fs::u8path.
#pragma once

#include <array>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace plat {

namespace fs = std::filesystem;

// ---------------------------------------------------------------- process

// Windows: stdout in binary mode (no CRLF translation) and the console set to UTF-8. Elsewhere nothing to do.
void init_console();
// The command line's arguments after the program name, as UTF-8.
#ifdef _WIN32
std::vector<std::string> utf8_args(int argc, wchar_t** argv);
#else
std::vector<std::string> utf8_args(int argc, char** argv);
#endif
// A variable of this process's environment, or "" when it isn't set.
std::string env(const char* name);
// A setting the user made: this process's environment, and on Windows also the user's saved variables
// (HKCU\Environment), so a variable set after this shell started is seen. "" when it isn't set.
std::string user_env(const char* name);
// The executable's own path; empty when unknown.
fs::path exe_path();
// The per-user data folder: %LOCALAPPDATA% on Windows, $XDG_DATA_HOME or ~/.local/share elsewhere. Empty when unknown.
fs::path user_data_dir();
// The name the firewall knows the program by, for error messages.
const char* program_file_name();

// ---------------------------------------------------------------- time

long long now_ms();                 // milliseconds since 1970 (UTC)
std::tm utc(std::time_t t);         // gmtime
std::time_t from_utc(std::tm tm);   // the inverse (timegm); -1 when out of range
void sleep_ms(long long ms);

// ---------------------------------------------------------------- files

// fopen with a UTF-8 mode ("rb", "wb", "ab"). nullptr on failure.
FILE* open_file(const fs::path& p, const char* mode);
// Renames from over to, replacing it. False on failure.
bool replace_file(const fs::path& from, const fs::path& to);
// Appends the bytes (the file is created when missing; other copies of the tool may append at the same time) and
// returns the file's size afterwards, or -1 when it can't be opened. An empty `data` only checks that it can be.
long long append_file(const fs::path& p, const std::string& data);

// An exclusive lock between copies of the tool, held while the object lives.
class FileLock {
public:
    FileLock() = default;
    ~FileLock();
    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;
    // True when this copy now holds the lock on p (created when missing); false when another copy holds it.
    bool try_lock(const fs::path& p);

private:
    void* handle_ = nullptr;  // Windows: the HANDLE
    int fd_ = -1;             // POSIX: the open file
};

// ---------------------------------------------------------------- hashing

std::array<unsigned char, 16> md5(const std::string& data);

// ---------------------------------------------------------------- HTTP

struct HttpReply {
    int status = 0;
    std::vector<std::pair<std::string, std::string>> headers;  // names in lower case
    std::string error;  // set when no answer came (no connection, a timeout...): what went wrong, in words
};

// Sends one request to an already-encoded URL. headers are "Name: value" lines. on_body receives the response body
// piece by piece, with the status code; it is never called before the status and headers are known.
HttpReply http(const std::string& method, const std::string& url, const std::vector<std::string>& headers,
               const std::string& body, const std::string& user_agent,
               const std::function<void(int status, const char* data, size_t size)>& on_body);

}  // namespace plat
