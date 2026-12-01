// nexus-api-tool: read a Nexus Mods page's information from the command line. See README.md.
//
// Sources: the v1 REST API (needs an API key) for description, changelog and downloads, the public v2 GraphQL API for
// file lists, requirements and dependents, and the v3 REST API for changing a mod page. Everything is printed as JSON (UTF-8) on stdout; errors go to stderr.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>
#include <winhttp.h>

#include <fcntl.h>
#include <io.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace fs = std::filesystem;
using json = nlohmann::ordered_json;

namespace {

// The one environment variable the tool reads its key from. Everybody sets the same name.
constexpr const wchar_t* kKeyEnvVar = L"NEXUS_API_KEY";
constexpr const char* kKeyEnvVarText = "NEXUS_API_KEY";

constexpr const char* kToolName = "nexus-api-tool";
constexpr const char* kToolVersion = APP_VERSION;  // from CMakeLists.txt
constexpr const char* kDefaultGame = "skyrimspecialedition";
constexpr const char* kV1 = "https://api.nexusmods.com/v1";
constexpr const char* kGraphQl = "https://api.nexusmods.com/v2/graphql";
constexpr const char* kV3 = "https://api.nexusmods.com/v3";
constexpr long long kMaxUploadBytes = 100LL * 1024 * 1024;  // larger files need the API's multipart upload
constexpr int kPageSize = 50;  // 100 goes over the GraphQL API's query complexity limit
// One call never asks for more than this, so a mod with thousands of dependents can't run up the API
// rate limit or flood the caller. The output gives next_offset to continue from.
constexpr int kDefaultLimit = 50;
constexpr int kMaxLimit = 200;

constexpr const char* kUsage = R"(nexus-api-tool - work with Nexus Mods pages through the Nexus Mods API; prints JSON

USAGE
  nexus-api-tool <command> <mod id> [arguments] [options]
  nexus-api-tool <command> --list <file> [options]       a query or download command for every line of <file>
  nexus-api-tool --usage [--verbose] [--per <unit>]      requests made, and what is left of the API limits
  nexus-api-tool --help [--verbose]

COMMANDS                                                                                  API USED
  desc <mod>                          name, author, version, summary and description      v1
                                      (BBCode as stored; --plain gives readable text)
  changelog <mod>                     the changelog, per version (--plain)                v1
  files <mod>                         every file that isn't archived, grouped by category GraphQL
                                      (main, update, optional, miscellaneous, old)
  archived-files <mod>                the same for archived and removed files             GraphQL
  file-note <mod> <file#>             the note on one file (--plain)                      GraphQL
  contents <mod> <file#>              the files inside one archive, its plugins and BSAs  GraphQL (v1 + content
                                                                                          preview if not indexed)
  dl-file <mod> <file#> --dest <path> download one file; <path> is a folder or a file name v1 + file download
                                      Needs a Premium account. --force replaces an existing file,
                                      --skip-existing leaves it, --max-size <size> skips bigger files
  reqs <mod>                          what this mod requires                              GraphQL
  search-files --ext .esp [--mod-range A-B] [--name <file name>] [--max-results n]      GraphQL
                                      every archive file with that extension or exact name,
                                      in mods A to B. 1,000 results by default (--max-results, up to 10,000)
  dependents <mod>                    the mods that require this mod                      GraphQL
  list-mods <user>                    the mods a user uploaded, newest first              GraphQL
                                      reqs, dependents and list-mods return 50 entries by default,
                                      at most 200 per call; use next_offset from the output with --offset
  mods <mod>[,<mod>...]               name, author, uploader, version, status, adult flag, GraphQL
                                      created, updated and summary of many mods, 50 per request;
                                      ids GraphQL doesn't return are listed in not_found.
                                      --list <file> takes the ids from a file (one batched run)
  updated-since <date> [--until <date>] [--max-results n]                                  GraphQL
                                      every mod of the game updated after <date> (and up to --until),
                                      oldest update first: id, name, version, author, uploader, status,
                                      adult flag, created, updated. A date is 2026-10-11, 2026-10-11T10:04:39
                                      (UTC) or Unix seconds. 100,000 results by default
  check-updates <patch>[:<file#>]     which mods the patch requires have a file newer     GraphQL
                                      than the patch's newest file (or <file#>), with each
                                      newer file's version and changelog. Exit code 4 if any
  check-updates --pairs <file>        the same for the pairs in <file>, one per line:
                                      <source mod> <patch mod>[:<file#>]

  save-desc <mod> --dest <path>       save the description page as a BBCode text file     v3
  set-desc <mod> --file <path>        REPLACE the description page with a BBCode text     v3
                                      file. The current page is backed up first; if that fails nothing is
                                      changed. Options: --backup-dir <folder>, --dry-run, --allow-html
  upload-file <mod> --file <path> --name <label> --file-version <v>                       v3 + Cloudflare-
                                      upload an archive as a new file (under 100 MiB).    limited upload
                                      Options: --replaces <file#> (new version of that file, the old one
                                      is archived), --category main|optional|miscellaneous, --note <text>,
                                      --changelog <text>, --set-mod-version, --dry-run, --allow-html

DESCRIPTION PROJECTS (a mod page kept as BBCode sections, see README)
  settings [--projects-root <folder>] show or set the folder the projects live in          local
  desc-templates                      list the templates in <projects root>\templates         local
  desc-init <mod> [--from-file <f>]   start a project from the page (or a saved page),      v3
                                      split at its [url=#nat-s-...][/url] section markers
  desc-new <mod> --template <name>    start a project from a template; --offline skips      v3
                                      filling name, summary, version and author from the page
  desc-set <mod> <part> --file <f>    replace one part's text (or --text <text>); a part    local
                                      is preamble, <section> or <section>.<subsection>
  desc-build <mod> [--out <file>]     assemble the page: markers, {{vars}}, {{> partials}};  local
                                      checks HTML, BBCode tags and that it splits back the same
  desc-diff <mod>                     which parts differ between the project and the page   v3
  desc-pull <mod> [--write]           what changed on the page; --write takes it in         v3
  desc-push <mod> [--dry-run]         build and REPLACE the page, backed up first. Refused   v3
                                      if the page changed on the site since the last push;
                                      --force replaces it anyway
  desc-split --file <f>               show how a saved page splits into parts               local
  Every desc command takes --root <folder> instead of the projects folder from the settings.

OPTIONS
  --game <domain|id>  the game, as its Nexus domain (skyrim, skyrimspecialedition) or its number. Default:
                      the NEXUS_GAME_ID environment variable if it is set, else skyrimspecialedition
  --limit <n>         reqs, dependents, list-mods: entries to return (default 50, at most 200)
  --offset <n>        reqs, dependents, list-mods: entries to skip (default 0)
  --list <file>       run the command once per line of <file>. A line holds what the command takes
                      (a mod id, a mod id and a file number, or a user name), separated by spaces or
                      commas; # starts a comment. For desc, changelog, files, archived-files, file-note,
                      contents, dl-file, reqs, dependents, list-mods and save-desc. Prints one JSON
                      object per line, and stops at the first rate limit. mods --list is one batched
                      run instead: one JSON object for every id in the file.
  --plain             desc, changelog, file-note: readable text instead of BBCode. Links become
                      text (url), list items - item, headings and spoiler titles their own lines;
                      images are dropped, videos become [video: url], invisible characters (byte-order
                      marks, zero-width spaces) are removed and runs of blank lines collapse to one
  --interval <s>      seconds between two requests of the same kind, instead of the built-in pacing
                      (0 = no pause). Applies to every kind this run makes.
  --usage             (also --rate, --rates, --limits, or --limit with no command) report the requests
                      made and what is left of the API limits. --verbose adds a breakdown by command,
                      --per s|m|h|d sets the window (second, minute, hour, day; default hour)
  --verbose           with --help: the calls each command makes and how many runs the limits allow
  --help, --version
  An option that takes a value refuses an empty value and one that starts with --, so a forgotten value
  can't swallow the next option (say --dry-run). Write --option=<value> for a value that starts with --.

RATE LIMITS
  Nexus Mods API: 2000/hr per API key (v1 and v3 are counted separately), and 20,000/day.
    2000/hr = 0.56/sec, 33.3/min, 2,000/hr, 48,000/day; the daily limit of 20,000 comes first.
  GraphQL: Nexus Mods publishes no limit and reports none.
  Built-in pacing: queries 1 per 3 s, downloads 1 per 4 s, uploads 1 per 31 s (--interval overrides it).
  Cloudflare's upload limit is inconsistent with their stated instructions e.g. "retry_after: 30". Once this
  limit is tripped Cloudflare may impose a limit of 4/hour.

API KEY
  Every command that uses v1 or v3 reads your personal API key from the NEXUS_API_KEY environment
  variable (nexusmods.com > Site preferences > API Keys). GraphQL needs no key.

FILES
  nexus-api-tool-usage.jsonl and nexus-api-tool-state.json beside the exe (or in %LOCALAPPDATA%\nexus-api-tool
  when that folder can't be written): every request made, and the last limits Nexus Mods reported.
  NEXUS_API_TOOL_DATA_DIR names another folder for them (and for the settings file).

EXIT CODES
  0 ok   1 the request failed   2 bad arguments   3 rate limited (the error says whether by Nexus Mods
  or by Cloudflare, and how long to wait)   4 check-updates: a source mod has a file newer than the patch
)";

struct Failure : std::runtime_error {
    int code;
    Failure(int exit_code, const std::string& message) : std::runtime_error(message), code(exit_code) {}
};

// Exit code 3: Nexus Mods or Cloudflare is refusing requests for now. by says which; retry_after is in seconds.
struct RateLimited : Failure {
    std::string by;
    long long retry_after;
    RateLimited(const std::string& who, long long seconds, const std::string& message) : Failure(3, message), by(who), retry_after(seconds) {}
};

// A failure that still has something to report on stdout, for example a file that was uploaded before a later step
// failed. wmain prints `report` as JSON on stdout and the message on stderr.
struct ReportedFailure : Failure {
    json report;
    ReportedFailure(int exit_code, const std::string& message, json r) : Failure(exit_code, message), report(std::move(r)) {}
};

[[noreturn]] void fail(const std::string& message) { throw Failure(1, message); }
[[noreturn]] void bad_args(const std::string& message) { throw Failure(2, message + " (see --help)"); }

// A bad argument that belongs to one item (the mod id or file number), not to the whole run. With --list it fails only
// that line; on its own it is exit code 2 like any bad argument.
struct BadItem : Failure {
    explicit BadItem(const std::string& message) : Failure(2, message + " (see --help)") {}
};
[[noreturn]] void bad_item(const std::string& message) { throw BadItem(message); }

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

// ---------------------------------------------------------------- API key

std::string api_key() {
    wchar_t buf[512];
    DWORD n = GetEnvironmentVariableW(kKeyEnvVar, buf, 512);
    if (n > 0 && n < 512) return to_utf8(buf);
    // A variable set after this shell started is only in the registry so far.
    DWORD size = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Environment", kKeyEnvVar, RRF_RT_REG_SZ, nullptr, buf, &size) == ERROR_SUCCESS)
        return to_utf8(buf);
    fail(std::string("no API key: set the ") + kKeyEnvVarText +
         " environment variable to your personal key (nexusmods.com > Site preferences > API Keys)");
}

// ---------------------------------------------------------------- HTTP

struct HttpCloser {
    void operator()(void* h) const {
        if (h) WinHttpCloseHandle(h);
    }
};
using HttpHandle = std::unique_ptr<void, HttpCloser>;

// CDN links can hold spaces and non-ASCII names. Existing %XX, '?' and the like stay as they are.
std::string encode_url(const std::string& url) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : url) {
        if (c <= 0x20 || c >= 0x7F || std::string("\"<>\\^`{|}").find(static_cast<char>(c)) != std::string::npos) {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        } else {
            out += static_cast<char>(c);
        }
    }
    return out;
}

struct Http {
    int status = 0;
    std::string error_body;                      // the response body when status isn't 200
    std::map<std::string, std::string> headers;  // lower-case names: x-rl-*, retry-after, server, cf-ray
};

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

// An environment variable of this process only (never the registry), or "".
std::string env_text(const wchar_t* name) {
    std::wstring buf(32768, L'\0');
    DWORD n = GetEnvironmentVariableW(name, buf.data(), static_cast<DWORD>(buf.size()));
    return n > 0 && n < buf.size() ? to_utf8(buf.substr(0, n)) : std::string();
}

std::string read_file(const fs::path& path);
fs::path data_dir();
bool valid_utf8(const std::string& s);

// Tests: NEXUS_API_TOOL_REPLAY=<file.json> answers every request from that file and never opens a connection.
// The file holds {"rules": [{"method", "url" (without its query string), "status", "headers", "body" (text or JSON),
// "body_file" (a file beside the replay file, instead of "body"), "times" (optional: how many requests the rule answers),
// "body_match" (optional: text the request body must contain, which tells GraphQL calls to one URL apart)}]};
// the first rule that matches and isn't used up answers.
// A request no rule matches fails. Every request is appended to replay-requests.jsonl in the data folder.
bool replay_on() { return !env_text(L"NEXUS_API_TOOL_REPLAY").empty(); }

Http replay_send(const std::string& method, const std::string& url, const std::string& body,
                 const std::function<void(const char*, size_t)>& sink) {
    static json rules;
    static std::vector<int> used;
    if (rules.is_null()) {
        std::string file = env_text(L"NEXUS_API_TOOL_REPLAY");
        json j = json::parse(read_file(fs::u8path(file)), nullptr, false);
        rules = j.is_object() && j.contains("rules") && j["rules"].is_array() ? j["rules"] : json::array();
        used.assign(rules.size(), 0);
    }
    std::string bare = url.substr(0, url.find('?'));
    {
        json entry = {{"method", method}, {"url", bare}};
        entry["body"] = body.size() <= 8192 && valid_utf8(body) ? json(body) : json(std::to_string(body.size()) + " bytes");
        std::string line = entry.dump(-1, ' ', false, json::error_handler_t::replace) + "\n";
        FILE* f = _wfopen((data_dir() / L"replay-requests.jsonl").c_str(), L"ab");
        if (f) {
            std::fwrite(line.data(), 1, line.size(), f);
            std::fclose(f);
        }
    }
    for (size_t i = 0; i < rules.size(); ++i) {
        const json& r = rules[i];
        if (r.value("method", std::string("GET")) != method || r.value("url", std::string()) != bare) continue;
        if (r.contains("times") && used[i] >= r["times"].get<int>()) continue;
        if (r.contains("body_match") && body.find(r["body_match"].get<std::string>()) == std::string::npos) continue;
        ++used[i];
        Http result;
        result.status = r.value("status", 200);
        if (r.contains("headers"))
            for (auto& [k, v] : r["headers"].items()) result.headers[lower(k)] = v.get<std::string>();
        std::string text = r.contains("body_file") ? read_file(fs::u8path(env_text(L"NEXUS_API_TOOL_REPLAY")).parent_path() / fs::u8path(r["body_file"].get<std::string>()))
                           : !r.contains("body")      ? std::string()
                           : r["body"].is_string()    ? r["body"].get<std::string>()
                                                      : r["body"].dump();
        if (result.status >= 200 && result.status < 300) {
            if (!text.empty()) sink(text.data(), text.size());
        } else {
            result.error_body = text.substr(0, 4096);
        }
        return result;
    }
    fail("no replay rule for " + method + " " + bare);
}

// Sends one request. sink receives the body of a 200 response, piece by piece.
Http send(const std::string& method, const std::string& url, const std::vector<std::string>& headers,
          const std::string& body, const std::function<void(const char*, size_t)>& sink) {
    if (replay_on()) return replay_send(method, url, body, sink);
    std::wstring wurl = to_wide(encode_url(url));
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &parts)) fail("bad URL from the server");
    std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
    if (parts.lpszExtraInfo) path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);

    std::wstring agent = to_wide(std::string(kToolName) + "/" + kToolVersion);
    HttpHandle session(WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                   WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) fail("could not start WinHTTP");
    WinHttpSetTimeouts(session.get(), 30000, 30000, 60000, 120000);
    HttpHandle connection(WinHttpConnect(session.get(), host.c_str(), parts.nPort, 0));
    if (!connection) fail("could not connect to the server");
    DWORD flags = parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
    HttpHandle request(WinHttpOpenRequest(connection.get(), to_wide(method).c_str(), path.c_str(), nullptr,
                                          WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
    if (!request) fail("could not create the request");
    for (const auto& h : headers) {
        std::wstring wh = to_wide(h);
        WinHttpAddRequestHeaders(request.get(), wh.c_str(), static_cast<DWORD>(wh.size()), WINHTTP_ADDREQ_FLAG_ADD);
    }
    if (!WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body.data()),
                            static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr))
        fail(connection_problem(GetLastError(), host));

    Http result;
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
                    std::string name = lower(line.substr(0, colon));
                    std::string value = line.substr(colon + 1);
                    while (!value.empty() && value.front() == ' ') value.erase(0, 1);
                    if (name.rfind("x-rl-", 0) == 0 || name == "retry-after" || name == "server" || name == "cf-ray")
                        result.headers[name] = value;
                }
                start = end + 2;
            }
        }
    }

    std::vector<char> buffer(1 << 20);
    for (;;) {
        DWORD got = 0;
        if (!WinHttpReadData(request.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &got))
            fail(connection_problem(GetLastError(), host));
        if (got == 0) break;
        if (result.status >= 200 && result.status < 300)
            sink(buffer.data(), got);
        else if (result.error_body.size() < 4096)
            result.error_body.append(buffer.data(), got);
    }
    return result;
}

// What Nexus Mods said, in words. 429 never gets here: api_send turns it into RateLimited.
std::string api_error(int status, const std::string& body) {
    std::string detail;
    json j = json::parse(body, nullptr, false);
    if (j.is_object()) {
        for (const char* k : {"error", "message", "title", "detail"})  // the last one found is the most specific
            if (j.contains(k) && j[k].is_string()) detail = j[k].get<std::string>();
    }
    std::string said = detail.empty() ? "" : " Nexus Mods said: " + detail;
    if (status == 401)
        return std::string("Nexus Mods refused the API key. Check that the ") + kKeyEnvVarText +
               " environment variable holds your personal API key (nexusmods.com > Site preferences > API Keys).";
    if (status == 403) return "Nexus Mods refused this request (HTTP 403)." + said;
    if (status == 404) return "Nexus Mods couldn't find that (HTTP 404)." + said;
    if (status >= 500) return "Nexus Mods' server ran into a problem (HTTP " + std::to_string(status) + "). Try again in a few minutes." + said;
    return "Nexus Mods answered with HTTP " + std::to_string(status) + "." + said;
}

// ---------------------------------------------------------------- pacing, usage log and rate limits
//
// Every request goes through api_send. Requests of one kind are spaced out (queries 1 per 3 s, downloads 1 per 4 s,
// uploads 1 per 31 s; --interval overrides it), across separate runs too: the time of the last request of each kind
// and the last limits Nexus reported are kept in nexus-api-tool-state.json, and every request is logged to
// nexus-api-tool-usage.jsonl. Both live beside the exe, or in %LOCALAPPDATA%\nexus-api-tool when that folder
// can't be written. --usage reads them.

enum class Api { V1, GraphQl, V3, Download, Preview, Storage };
enum class Kind { Query, Download, Upload };

const char* api_name(Api a) {
    switch (a) {
        case Api::V1: return "v1";
        case Api::GraphQl: return "graphql";
        case Api::V3: return "v3";
        case Api::Download: return "file download";
        case Api::Preview: return "content preview";
        default: return "upload storage";
    }
}

const char* kind_name(Kind k) { return k == Kind::Query ? "query" : k == Kind::Download ? "download" : "upload"; }

constexpr long long kQueryGapMs = 3000, kDownloadGapMs = 4000, kUploadGapMs = 31000;
constexpr long long kHourlyLimit = 2000, kDailyLimit = 20000;

struct RunContext {
    std::string command;      // the subcommand running now, for the usage log
    long long gap_ms = -1;    // --interval, or -1 for the built-in pacing
} g_run;

long long gap_ms(Kind k) {
    if (g_run.gap_ms >= 0) return g_run.gap_ms;
    return k == Kind::Query ? kQueryGapMs : k == Kind::Download ? kDownloadGapMs : kUploadGapMs;
}

long long now_ms() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return static_cast<long long>(u.QuadPart / 10000ULL) - 11644473600000LL;
}

std::string iso_ms(long long ms) {
    std::time_t t = static_cast<std::time_t>(ms / 1000);
    std::tm utc{};
    gmtime_s(&utc, &t);
    char buffer[40];
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &utc);
    return buffer;
}

std::string clock_utc(long long ms) {
    std::time_t t = static_cast<std::time_t>(ms / 1000);
    std::tm utc{};
    gmtime_s(&utc, &t);
    char buffer[40];
    std::strftime(buffer, sizeof(buffer), "%H:%M UTC on %Y-%m-%d", &utc);
    return buffer;
}

// "2026-11-12 17:00:00 +0000" (the x-rl-*-reset headers) -> ms since 1970, 0 if it doesn't parse.
long long parse_reset(const std::string& s) {
    std::tm tm{};
    if (std::sscanf(s.c_str(), "%d-%d-%d %d:%d:%d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &tm.tm_hour, &tm.tm_min, &tm.tm_sec) != 6) return 0;
    tm.tm_year -= 1900;
    tm.tm_mon -= 1;
    return static_cast<long long>(_mkgmtime(&tm)) * 1000;
}

std::string with_commas(long long n) {
    std::string s = std::to_string(n < 0 ? -n : n), out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (i > 0 && (s.size() - i) % 3 == 0) out += ',';
        out += s[i];
    }
    return n < 0 ? "-" + out : out;
}

std::string read_file(const fs::path& path);

fs::path data_dir() {
    static fs::path dir;
    if (!dir.empty()) return dir;
    // NEXUS_API_TOOL_DATA_DIR replaces the folder: tests use it to keep away from the real log, state and settings.
    std::string override_dir = env_text(L"NEXUS_API_TOOL_DATA_DIR");
    if (!override_dir.empty()) {
        dir = fs::u8path(override_dir);
        std::error_code ec;
        fs::create_directories(dir, ec);
        return dir;
    }
    auto writable = [](const fs::path& d) {
        fs::path probe = d / L"nexus-api-tool-usage.jsonl";
        HANDLE h = CreateFileW(probe.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        CloseHandle(h);
        return true;
    };
    std::wstring exe(32768, L'\0');
    DWORD n = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
    fs::path beside = fs::path(exe.substr(0, n)).parent_path();
    if (n > 0 && writable(beside)) {
        dir = beside;
    } else {
        wchar_t buf[32768];
        DWORD m = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, 32768);
        fs::path local = (m > 0 && m < 32768) ? fs::path(buf) / L"nexus-api-tool" : fs::temp_directory_path() / L"nexus-api-tool";
        std::error_code ec;
        fs::create_directories(local, ec);
        dir = local;
    }
    return dir;
}

fs::path usage_path() { return data_dir() / L"nexus-api-tool-usage.jsonl"; }
fs::path state_path() { return data_dir() / L"nexus-api-tool-state.json"; }

// Several copies of the tool can run at once; this serialises their pacing and state updates.
struct StateLock {
    HANDLE h = INVALID_HANDLE_VALUE;
    StateLock() {
        fs::path p = data_dir() / L"nexus-api-tool.lock";
        for (int i = 0; i < 1500; ++i) {
            h = CreateFileW(p.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h != INVALID_HANDLE_VALUE) return;
            Sleep(100);
        }
        fail("another copy of nexus-api-tool has held " + p.u8string() + " for over two minutes. Check for a copy that hangs.");
    }
    ~StateLock() {
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
    StateLock(const StateLock&) = delete;
    StateLock& operator=(const StateLock&) = delete;
};

json load_state() {
    std::error_code ec;
    if (!fs::exists(state_path(), ec)) return json::object();
    try {
        json j = json::parse(read_file(state_path()), nullptr, false);
        return j.is_object() ? j : json::object();
    } catch (const std::exception&) {
        return json::object();
    }
}

void save_state(const json& s) {
    fs::path tmp = state_path();
    tmp += L".tmp";
    std::string text = s.dump(1);
    FILE* f = _wfopen(tmp.c_str(), L"wb");
    if (!f) return;  // pacing state is a convenience; never fail a request over it
    bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    ok = std::fclose(f) == 0 && ok;
    if (ok) MoveFileExW(tmp.c_str(), state_path().c_str(), MOVEFILE_REPLACE_EXISTING);
}

constexpr long long kUsagePruneBytes = 8LL * 1024 * 1024, kUsageKeepBytes = 4LL * 1024 * 1024;

// Once the log passes 8 MB: keeps the last 8 days, and at most the newest 4 MB of them, so the next prune is 4 MB of
// requests away (before, 8 days of a busy log stayed over 8 MB and every request rewrote the whole file).
// The caller holds the StateLock, so no other copy appends between the read and the rename.
void prune_usage() {
    try {
        std::string text = read_file(usage_path()), kept;
        long long cutoff = now_ms() - 8LL * 24 * 3600 * 1000;
        size_t start = 0;
        while (start < text.size()) {
            size_t end = text.find('\n', start);
            if (end == std::string::npos) end = text.size();
            std::string line = text.substr(start, end - start);
            json j = json::parse(line, nullptr, false);
            if (j.is_object() && j.value("t", 0LL) >= cutoff) kept += line + "\n";
            start = end + 1;
        }
        if (static_cast<long long>(kept.size()) > kUsageKeepBytes) {
            size_t from = kept.find('\n', kept.size() - static_cast<size_t>(kUsageKeepBytes));
            kept.erase(0, from == std::string::npos ? kept.size() : from + 1);
        }
        fs::path tmp = usage_path();
        tmp += L".tmp";
        FILE* f = _wfopen(tmp.c_str(), L"wb");
        if (!f) return;
        std::fwrite(kept.data(), 1, kept.size(), f);
        std::fclose(f);
        MoveFileExW(tmp.c_str(), usage_path().c_str(), MOVEFILE_REPLACE_EXISTING);
    } catch (const std::exception&) {
    }
}

// The caller holds the StateLock.
void log_usage(const json& entry) {
    std::string line = entry.dump(-1, ' ', false, json::error_handler_t::replace) + "\n";
    HANDLE h = CreateFileW(usage_path().c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(h, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
    LARGE_INTEGER size{};
    GetFileSizeEx(h, &size);
    CloseHandle(h);
    if (size.QuadPart > kUsagePruneBytes) prune_usage();
}

long long header_number(const Http& r, const char* name) {
    auto it = r.headers.find(name);
    return it == r.headers.end() ? -1 : std::strtoll(it->second.c_str(), nullptr, 10);
}

// The limits Nexus reported on this response, or null when it sent none (GraphQL never does).
json limits_from(const Http& r) {
    if (header_number(r, "x-rl-hourly-remaining") < 0) return nullptr;
    auto text = [&](const char* n) { auto it = r.headers.find(n); return it == r.headers.end() ? std::string() : it->second; };
    return {{"hourly_limit", header_number(r, "x-rl-hourly-limit")},
            {"hourly_remaining", header_number(r, "x-rl-hourly-remaining")},
            {"hourly_reset", parse_reset(text("x-rl-hourly-reset"))},
            {"daily_limit", header_number(r, "x-rl-daily-limit")},
            {"daily_remaining", header_number(r, "x-rl-daily-remaining")},
            {"daily_reset", parse_reset(text("x-rl-daily-reset"))},
            {"as_of", now_ms()}};
}

RateLimited nexus_limit(Api api, const json& l) {
    long long now = now_ms();
    bool hour_out = l.value("hourly_remaining", 1LL) <= 0 && l.value("hourly_reset", 0LL) > now;
    long long reset = hour_out ? l.value("hourly_reset", 0LL) : l.value("daily_reset", 0LL);
    long long wait = reset > now ? (reset - now + 999) / 1000 : 60;
    std::string msg = std::string("Nexus Mods' API limit for this key is used up (") + api_name(api) + " API): " +
                      with_commas(std::max(0LL, l.value("hourly_remaining", 0LL))) + " of " + with_commas(l.value("hourly_limit", kHourlyLimit)) +
                      " requests left this hour and " + with_commas(std::max(0LL, l.value("daily_remaining", 0LL))) + " of " +
                      with_commas(l.value("daily_limit", kDailyLimit)) + " left today. ";
    msg += reset > now ? "Try again after " + clock_utc(reset) + "." : "Try again later.";
    return RateLimited("Nexus Mods", wait, msg);
}

RateLimited cloudflare_limit(Kind kind, const Http& r) {
    long long wait = header_number(r, "retry-after");
    json j = json::parse(r.error_body, nullptr, false);
    if (j.is_object() && j.contains("retry_after") && j["retry_after"].is_number()) wait = j["retry_after"].get<long long>();
    if (wait <= 0) wait = 30;
    std::string msg = "Cloudflare, the network service in front of Nexus Mods, is refusing requests from this program for now "
                      "(HTTP 429, Cloudflare error 1015). This is not your Nexus Mods API limit. ";
    if (kind == Kind::Upload)
        msg += "Cloudflare asks to wait " + std::to_string(wait) + " seconds, but its upload limit doesn't keep to that: "
               "once it has been tripped, Cloudflare may allow as few as 4 uploads an hour.";
    else
        msg += "Cloudflare asks to wait " + std::to_string(wait) + " seconds before trying again.";
    return RateLimited("Cloudflare", wait, msg);
}

bool from_cloudflare(const Http& r) {
    std::string body = lower(r.error_body);
    return body.find("1015") != std::string::npos || body.find("cloudflare") != std::string::npos;
}

Kind kind_of(Api api, const std::string& method, const std::string& url) {
    if (api == Api::Download) return Kind::Download;
    if (api == Api::V3 && method == "POST" && url.size() >= 8 && url.compare(url.size() - 8, 8, "/uploads") == 0) return Kind::Upload;
    return Kind::Query;
}

// Sends one request with pacing, logging and rate-limit checks. Storage is the upload's own presigned PUT, which
// belongs to the upload just started and isn't paced.
Http api_send(Api api, const std::string& method, const std::string& url, const std::vector<std::string>& headers,
              const std::string& body, const std::function<void(const char*, size_t)>& sink) {
    Kind kind = kind_of(api, method, url);
    bool counted = api == Api::V1 || api == Api::V3;
    if (api != Api::Storage) {
        // The lock is held only to reserve this request's slot (last + gap), not while waiting for it, so other copies
        // aren't kept waiting on the lock (they gave up after two minutes) and long --interval values aren't cut short.
        long long wait = 0;
        {
            StateLock lock;
            json state = load_state();
            if (counted && state.contains("limits") && state["limits"].contains(api_name(api))) {
                const json& l = state["limits"][api_name(api)];
                long long now = now_ms();
                if ((l.value("hourly_remaining", 1LL) <= 0 && l.value("hourly_reset", 0LL) > now) ||
                    (l.value("daily_remaining", 1LL) <= 0 && l.value("daily_reset", 0LL) > now))
                    throw nexus_limit(api, l);
            }
            long long last = state.contains("last") ? state["last"].value(kind_name(kind), 0LL) : 0LL;
            long long now = now_ms();
            long long slot = std::max(now, last + gap_ms(kind));
            wait = slot - now;
            state["last"][kind_name(kind)] = slot;
            save_state(state);
        }
        if (wait > 0) Sleep(static_cast<DWORD>(wait));
    }

    long long started = now_ms();
    Http r = send(method, url, headers, body, sink);

    std::string path = url;
    size_t q = path.find('?');
    if (q != std::string::npos) path.erase(q);  // download links carry signed query strings
    json entry = {{"t", started}, {"command", g_run.command}, {"api", api_name(api)}, {"kind", kind_name(kind)}, {"method", method},
                  {"url", path}, {"status", r.status}};
    json limits = limits_from(r);
    bool throttled = r.status == 429;
    std::string by = throttled ? (from_cloudflare(r) ? "Cloudflare" : "Nexus Mods") : "";
    if (!limits.is_null()) entry["limits"] = limits;
    if (throttled) entry["rate_limited_by"] = by;
    {
        StateLock lock;
        log_usage(entry);
        if (!limits.is_null() || throttled) {
            json state = load_state();
            if (!limits.is_null()) state["limits"][api_name(api)] = limits;
            if (throttled && by == "Cloudflare") state["cloudflare_limited"] = {{"at", started}, {"kind", kind_name(kind)}};
            save_state(state);
        }
    }

    if (throttled) {
        if (by == "Cloudflare") throw cloudflare_limit(kind, r);
        throw nexus_limit(api, limits.is_null() ? json{{"hourly_remaining", 0}, {"daily_remaining", 0}} : limits);
    }
    return r;
}

std::vector<std::string> nexus_headers(bool json_body) {
    std::vector<std::string> h = {"apikey: " + api_key(), "Accept: application/json", std::string("Application-Name: ") + kToolName,
                                  std::string("Application-Version: ") + kToolVersion};
    if (json_body) h.push_back("Content-Type: application/json");
    return h;
}

json parse_reply(const std::string& text, const char* what) {
    json j = json::parse(text, nullptr, false);
    if (j.is_discarded()) fail(std::string("Nexus Mods sent a reply this program can't read (") + what + " API).");
    return j;
}

json v1_get(const std::string& path) {
    std::string text;
    Http r = api_send(Api::V1, "GET", std::string(kV1) + path, nexus_headers(false), "", [&](const char* p, size_t n) { text.append(p, n); });
    if (r.status != 200) fail(api_error(r.status, r.error_body));
    return parse_reply(text, "v1");
}

// v3 is the API that can change things. Returns null for a response with no body.
json v3_call(const std::string& method, const std::string& path, const json* body = nullptr) {
    std::string text;
    Http r = api_send(Api::V3, method, std::string(kV3) + path, nexus_headers(body != nullptr),
                      body ? body->dump(-1, ' ', false, json::error_handler_t::replace) : "", [&](const char* p, size_t n) { text.append(p, n); });
    if (r.status < 200 || r.status >= 300) fail(api_error(r.status, r.error_body));
    return text.empty() ? json(nullptr) : parse_reply(text, "v3");
}

json graphql(const std::string& query, const json& variables) {
    json payload = {{"query", query}, {"variables", variables}};
    std::string text;
    Http r = api_send(Api::GraphQl, "POST", kGraphQl, {"Content-Type: application/json", "Accept: application/json",
                                                       std::string("Application-Name: ") + kToolName, std::string("Application-Version: ") + kToolVersion},
                      payload.dump(), [&](const char* p, size_t n) { text.append(p, n); });
    if (r.status != 200) fail(api_error(r.status, r.error_body));
    json j = parse_reply(text, "GraphQL");
    if (j.contains("errors") && j["errors"].is_array() && !j["errors"].empty()) {
        std::string messages;
        for (const auto& e : j["errors"])
            if (e.contains("message") && e["message"].is_string()) messages += (messages.empty() ? "" : "; ") + e["message"].get<std::string>();
        fail("Nexus Mods' GraphQL API reported an error: " + (messages.empty() ? j["errors"].dump() : messages));
    }
    return j["data"];
}

// ---------------------------------------------------------------- JSON and text helpers

std::string text_of(const json& j, const char* key) {
    return j.contains(key) && j[key].is_string() ? j[key].get<std::string>() : std::string();
}

json value_of(const json& j, const char* key) { return j.contains(key) ? j[key] : json(nullptr); }

void append_utf8(std::string& out, unsigned long cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 63));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 63));
        out += static_cast<char>(0x80 | (cp & 63));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 63));
        out += static_cast<char>(0x80 | ((cp >> 6) & 63));
        out += static_cast<char>(0x80 | (cp & 63));
    }
}

// The API returns text with <br /> line breaks and HTML entities. BBCode tags are left alone.
std::string clean_text(const std::string& s) {
    static const std::map<std::string, char> named = {{"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}};
    std::string out;
    out.reserve(s.size());
    bool after_break = false;  // the last thing written was a <br />
    for (size_t i = 0; i < s.size();) {
        char c = s[i];
        if (c == '\r') {
            ++i;
            continue;
        }
        if (c == '<' && lower(s.substr(i, 3)) == "<br") {
            size_t end = s.find('>', i);
            if (end == std::string::npos) {
                out += s.substr(i);
                break;
            }
            if (out.empty() || out.back() != '\n' || after_break) out += '\n';  // the site stores "\n<br />" for one break
            after_break = true;
            i = end + 1;
            continue;
        }
        after_break = false;
        if (c == '&') {
            size_t end = s.find(';', i);
            std::string name = end != std::string::npos && end - i <= 10 ? s.substr(i + 1, end - i - 1) : std::string();
            auto it = named.find(name);
            if (it != named.end()) {
                out += it->second;
                i = end + 1;
            } else if (name.size() > 1 && name[0] == '#') {
                bool is_hex = name[1] == 'x' || name[1] == 'X';
                append_utf8(out, std::strtoul(name.c_str() + (is_hex ? 2 : 1), nullptr, is_hex ? 16 : 10));
                i = end + 1;
            } else {
                out += c;
                ++i;
            }
        } else {
            out += c;
            ++i;
        }
    }
    return out;
}

std::string strip_bbcode(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '[') {
            size_t end = s.find(']', i);
            if (end != std::string::npos && end - i <= 200) {
                i = end;
                continue;
            }
        }
        out += s[i];
    }
    return out;
}

// --plain: BBCode (after clean_text) as readable text. Only known tag names count as tags, so "[WIP]" or "[SSE]"
// in the text stays. Links become "text (url)", list items "- item", headings and spoiler titles their own lines,
// images are dropped, videos become "[video: url]", byte-order marks and zero-width characters are removed.
std::string plain_text(const std::string& s) {
    static const std::set<std::string> known = {
        "b", "i", "u", "s", "size", "color", "colour", "font", "center", "centre", "left", "right", "justify", "align",
        "quote", "code", "spoiler", "heading", "line", "hr", "list", "ul", "ol", "*", "li", "url", "email", "img",
        "youtube", "video", "table", "tr", "td", "th", "sup", "sub", "indent", "highlight", "style", "strike"};
    static const std::set<std::string> blocks = {"center", "centre", "left", "right", "justify", "align", "quote", "code",
                                                 "heading", "table", "tr", "indent"};
    auto newline = [](std::string& out) {
        if (!out.empty() && out.back() != '\n') out += '\n';
    };
    std::string out;
    std::vector<std::pair<size_t, std::string>> links;  // where each open [url] began in out, and its address
    for (size_t i = 0; i < s.size();) {
        if (s[i] != '[') {
            out += s[i++];
            continue;
        }
        size_t end = s.find(']', i);
        if (end == std::string::npos) {
            out += s.substr(i);
            break;
        }
        std::string inner = s.substr(i + 1, end - i - 1);
        bool closing = !inner.empty() && inner[0] == '/';
        if (closing) inner.erase(0, 1);
        size_t eq = inner.find('=');
        std::string name = lower(inner.substr(0, std::min(eq, inner.find(' '))));
        std::string arg = eq == std::string::npos ? std::string() : inner.substr(eq + 1);
        if (arg.size() >= 2 && (arg.front() == '"' || arg.front() == '\'') && arg.back() == arg.front()) arg = arg.substr(1, arg.size() - 2);
        if (!known.count(name)) {
            out += s[i++];
            continue;
        }
        i = end + 1;
        auto content_until_close = [&](const std::string& tag) {  // the raw text up to [/tag]; skips past it
            std::string rest = lower(s.substr(i));
            size_t close = rest.find("[/" + tag + "]");
            std::string content = close == std::string::npos ? s.substr(i) : s.substr(i, close);
            i = close == std::string::npos ? s.size() : i + close + tag.size() + 3;
            return content;
        };
        if (!closing && name == "img") {
            content_until_close("img");
        } else if (!closing && (name == "youtube" || name == "video")) {
            std::string id = content_until_close(name);
            while (!id.empty() && std::isspace(static_cast<unsigned char>(id.back()))) id.pop_back();
            while (!id.empty() && std::isspace(static_cast<unsigned char>(id.front()))) id.erase(0, 1);
            if (!id.empty())
                out += "[video: " + (id.find("://") == std::string::npos ? "https://www.youtube.com/watch?v=" + id : id) + "]";
        } else if (name == "url" || name == "email") {
            if (!closing) {
                links.push_back({out.size(), arg});
            } else if (!links.empty()) {
                auto [start, address] = links.back();
                links.pop_back();
                std::string text = out.substr(start);
                out.resize(start);
                std::string trimmed = text;
                while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.back()))) trimmed.pop_back();
                while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.front()))) trimmed.erase(0, 1);
                if (address.empty() || trimmed == address) out += text;
                else if (trimmed.empty()) out += address;
                else out += trimmed + " (" + address + ")";
            }
        } else if (name == "*" || name == "li") {
            if (!closing) {
                newline(out);
                out += "- ";
            }
        } else if (name == "list" || name == "ul" || name == "ol") {
            newline(out);
        } else if (name == "line" || name == "hr") {
            newline(out);
            out += '\n';
        } else if (name == "spoiler") {
            newline(out);
            if (!closing && !arg.empty()) out += arg + "\n";
        } else if (name == "td" || name == "th") {
            if (closing) out += "  ";
        } else if (blocks.count(name)) {
            newline(out);
        }
    }
    // Byte-order marks, zero-width spaces and joiners, word joiners: invisible, and they trip some consoles.
    for (const char* junk : {"\xEF\xBB\xBF", "\xE2\x80\x8B", "\xE2\x80\x8C", "\xE2\x80\x8D", "\xE2\x81\xA0"})
        for (size_t p; (p = out.find(junk)) != std::string::npos;) out.erase(p, std::strlen(junk));
    // Trailing spaces on each line, at most one blank line in a row, no blank lines at the start or end.
    std::string tidy;
    size_t blank = 0;
    for (size_t start = 0; start <= out.size();) {
        size_t nl = out.find('\n', start);
        std::string line = out.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
        while (!line.empty() && (line.back() == ' ' || line.back() == '\t')) line.pop_back();
        if (line.empty()) {
            ++blank;
        } else {
            if (!tidy.empty()) tidy += blank > 0 ? "\n\n" : "\n";
            tidy += line;
            blank = 0;
        }
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    return tidy;
}

// ---------------------------------------------------------------- commands

std::string read_file(const fs::path& path);

struct Target {
    std::string game;
    std::string mod;
    int limit = kDefaultLimit;
    int offset = 0;

    std::string v1_mod() const { return "/games/" + game + "/mods/" + mod; }
    long long mod_id() const { return std::stoll(mod); }
    json header() const { return {{"mod_id", mod_id()}, {"game", game}}; }
};

// The category keys, in the order the page shows them. Nexus has no name for category 6 (removed files).
std::string category_key(int id) {
    switch (id) {
        case 1: return "main";
        case 2: return "update";
        case 3: return "optional";
        case 4: return "old";
        case 5: return "miscellaneous";
        case 6: return "removed";
        case 7: return "archived";
        default: return "category_" + std::to_string(id);
    }
}

bool is_archived(int category) { return category == 6 || category == 7; }

std::string iso_time(long long timestamp) {
    std::time_t t = static_cast<std::time_t>(timestamp);
    std::tm utc{};
    gmtime_s(&utc, &t);
    char buffer[40];
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%S.000+00:00", &utc);
    return buffer;
}

// One object from the GraphQL modFiles list.
json file_object(const json& f) {
    int category = f.value("categoryId", 0);
    long long uploaded = f.value("date", 0LL);
    std::string uri = text_of(f, "uri");
    std::string bytes = text_of(f, "sizeInBytes");
    return {{"file_id", value_of(f, "fileId")},
            {"label", clean_text(text_of(f, "name"))},
            {"version", value_of(f, "version")},
            {"category", category_key(category)},
            {"uploaded", iso_time(uploaded)},
            {"uploaded_timestamp", uploaded},
            {"note", clean_text(text_of(f, "description"))},
            {"file_name", uri.empty() || uri.find('/') != std::string::npos ? json(nullptr) : json(uri)},  // newer uploads hold a storage path here
            {"size_bytes", bytes.empty() ? json(nullptr) : json(std::stoll(bytes))},
            {"size_kb", value_of(f, "size")},
            {"primary", f.value("primary", 0) != 0}};
}

std::string game_number(const std::string& game) {
    if (game == kDefaultGame) return "1704";  // saves a request in the usual case
    try {
        return std::to_string(graphql("query($d:String!){game(domainName:$d){id}}", {{"d", game}})["game"]["id"].get<long long>());
    } catch (const Failure&) {
        fail("Nexus has no game with the domain " + game);
    }
}

// Every file of a mod, whatever its category, in one request. Unlike v1 this also works on unpublished mods.
json mod_files(const Target& t) {
    json files = graphql("query($m:ID!,$g:ID!){modFiles(modId:$m,gameId:$g){fileId name version categoryId description size sizeInBytes date primary uri}}",
                         {{"m", t.mod}, {"g", game_number(t.game)}})["modFiles"];
    if (files.empty()) {  // a mod with no files and a mod that doesn't exist look the same here
        json nodes = graphql("query($ids:[CompositeDomainWithIdInput!]!){legacyModsByDomain(ids:$ids){nodes{modId}}}",
                             {{"ids", json::array({{{"gameDomain", t.game}, {"modId", t.mod_id()}}})}})["legacyModsByDomain"]["nodes"];
        if (nodes.empty()) fail("Nexus Mods has no mod " + t.mod + " for the game " + t.game + ".");
    }
    return files;
}

json cmd_desc(const Target& t, bool plain) {
    auto text = [&](const std::string& s) { return plain ? plain_text(clean_text(s)) : clean_text(s); };
    json m = v1_get(t.v1_mod() + ".json");
    json out = t.header();
    out["name"] = value_of(m, "name");
    out["author"] = value_of(m, "author");
    out["uploader"] = value_of(m, "uploaded_by");
    out["version"] = value_of(m, "version");
    out["status"] = value_of(m, "status");
    out["updated"] = value_of(m, "updated_time");
    out["summary"] = text(text_of(m, "summary"));
    out["description"] = text(text_of(m, "description"));
    return out;
}

json cmd_changelog(const Target& t, bool plain) {
    json log = v1_get(t.v1_mod() + "/changelogs.json");
    json versions = json::array();
    if (log.is_object()) {
        for (auto& [version, entries] : log.items()) {
            json lines = json::array();
            for (const auto& e : entries)
                if (e.is_string()) lines.push_back(plain ? plain_text(clean_text(e.get<std::string>())) : clean_text(e.get<std::string>()));
            versions.push_back({{"version", version}, {"entries", lines}});
        }
    }
    json out = t.header();
    out["changelog"] = versions;
    return out;
}

json cmd_files(const Target& t, bool archived) {
    json listing = mod_files(t);
    std::map<int, std::vector<json>> groups;
    for (const auto& f : listing) {
        int category = f.value("categoryId", 0);
        if (is_archived(category) == archived) groups[category].push_back(f);
    }
    std::vector<int> order = archived ? std::vector<int>{7, 6} : std::vector<int>{1, 2, 3, 5, 4};
    for (const auto& g : groups)
        if (std::find(order.begin(), order.end(), g.first) == order.end()) order.push_back(g.first);

    json categories = json::object();
    size_t total = 0;
    for (int id : order) {
        auto& files = groups[id];
        std::stable_sort(files.begin(), files.end(), [](const json& a, const json& b) {
            return a.value("date", 0LL) > b.value("date", 0LL);
        });
        json list = json::array();
        for (const auto& f : files) list.push_back(file_object(f));
        total += list.size();
        categories[category_key(id)] = list;
    }
    json out = t.header();
    out["count"] = total;
    out["categories"] = categories;
    return out;
}

json cmd_file_note(const Target& t, const std::string& file, bool plain) {
    json files = mod_files(t);
    auto f = std::find_if(files.begin(), files.end(), [&](const json& x) { return x.value("fileId", 0LL) == std::stoll(file); });
    if (f == files.end()) fail("mod " + t.mod + " has no file " + file);
    json o = file_object(*f);
    json out = t.header();
    for (const char* k : {"file_id", "label", "version", "category", "uploaded", "note"}) out[k] = o[k];
    if (plain) out["note"] = plain_text(o["note"].get<std::string>());
    return out;
}

struct DownloadOptions {
    std::string dest;
    bool force = false;
    bool skip_existing = false;  // a file already at the target is left alone and reported as skipped
    long long max_size = -1;     // bytes; a larger file is skipped before anything is downloaded
};

json cmd_dl_file(const Target& t, const std::string& file, const DownloadOptions& o) {
    std::string base = t.v1_mod() + "/files/" + file;
    json info = v1_get(base + ".json");
    std::string file_name = fs::u8path(text_of(info, "file_name")).filename().u8string();
    if (file_name.empty()) fail("Nexus Mods gave no file name for file " + file + " of mod " + t.mod + ".");
    long long size = info.contains("size_in_bytes") && info["size_in_bytes"].is_number_integer() ? info["size_in_bytes"].get<long long>() : -1;

    fs::path target = to_wide(o.dest);
    bool is_folder = fs::is_directory(target) || o.dest.back() == '/' || o.dest.back() == '\\';
    if (is_folder) target /= fs::u8path(file_name);

    json out = t.header();
    out["file_id"] = value_of(info, "file_id");
    out["file_name"] = file_name;  // the name Nexus has for the file, also when the file list shows none
    out["saved_as"] = target.filename().u8string();
    out["path"] = fs::absolute(target).u8string();
    out["size_bytes"] = size < 0 ? json(nullptr) : json(size);
    if (fs::exists(target) && o.skip_existing) {
        out["skipped"] = true;
        out["reason"] = "the file is already there (--skip-existing)";
        return out;
    }
    if (o.max_size >= 0 && size > o.max_size) {
        out["skipped"] = true;
        out["reason"] = "the file is " + with_commas(size) + " bytes, more than --max-size (" + with_commas(o.max_size) + ")";
        return out;
    }
    if (fs::exists(target) && !o.force) fail(target.u8string() + " already exists. --force replaces it; --skip-existing leaves it.");

    json links;
    {
        std::string text;
        Http r = api_send(Api::V1, "GET", std::string(kV1) + base + "/download_link.json", nexus_headers(false), "",
                          [&](const char* p, size_t n) { text.append(p, n); });
        if (r.status == 403)
            fail("Nexus Mods won't give this key a download link: downloads through the API need a Premium account. " + api_error(r.status, r.error_body));
        if (r.status != 200) fail(api_error(r.status, r.error_body));
        links = parse_reply(text, "v1");
    }
    if (!links.is_array() || links.empty() || !links[0].contains("URI")) fail("Nexus Mods returned no download link for file " + file + ".");

    if (target.has_parent_path()) fs::create_directories(target.parent_path());
    fs::path part = target;
    part += L".part";

    FILE* out_file = _wfopen(part.c_str(), L"wb");
    if (!out_file) fail("cannot write " + part.u8string());
    long long written = 0;
    try {
        Http r = api_send(Api::Download, "GET", links[0]["URI"].get<std::string>(), {}, "", [&](const char* p, size_t n) {
            if (std::fwrite(p, 1, n, out_file) != n) fail("cannot write " + part.u8string() + " (is the disk full?)");
            written += static_cast<long long>(n);
        });
        std::fclose(out_file);
        out_file = nullptr;
        if (r.status != 200) fail("the download failed: the file server answered with HTTP " + std::to_string(r.status) + ".");
        if (size >= 0 && size != written)
            fail("the download stopped early: got " + with_commas(written) + " of " + with_commas(size) + " bytes.");
        fs::rename(part, target);
    } catch (...) {
        if (out_file) std::fclose(out_file);
        std::error_code ignored;
        fs::remove(part, ignored);
        throw;
    }
    out["skipped"] = false;
    out["bytes"] = written;
    return out;
}

// ---------------------------------------------------------------- contents

long long id_number(const json& v);

// The files inside one archive. GraphQL's file-contents index first; files it hasn't indexed (often the newest)
// fall back to the content preview Nexus makes for every upload (its link comes from the v1 API).
void collect_preview(const json& node, json& files) {
    if (!node.is_object()) return;
    if (node.contains("files") && node["files"].is_array()) {  // the newer manifest: a flat list
        for (const auto& f : node["files"])
            if (f.is_object()) files.push_back({{"path", value_of(f, "file_path")}, {"size", value_of(f, "file_size")}});
        return;
    }
    if (node.value("type", "") == "file") {  // the older preview: a folder tree
        files.push_back({{"path", value_of(node, "path")}, {"size", value_of(node, "size")}});
        return;
    }
    if (node.contains("children") && node["children"].is_array())
        for (const auto& c : node["children"]) collect_preview(c, files);
}

json cmd_contents(const Target& t, const std::string& file) {
    std::string game_id = game_number(t.game);
    json filter = {{"fileId", json::array({{{"value", std::stoll(file)}, {"op", "EQUALS"}}})},
                   {"gameId", json::array({{{"value", std::stoll(game_id)}, {"op", "EQUALS"}}})}};
    const std::string query = "query($f:ModFileContentSearchFilter,$o:Int,$c:Int){modFileContents(filter:$f,offset:$o,count:$c){totalCount nodes{filePath fileSize modId}}}";
    json files = json::array();
    std::string source = "graphql";
    int offset = 0, total = 0;
    do {
        json page = graphql(query, {{"f", filter}, {"o", offset}, {"c", 80}})["modFileContents"];
        total = page["totalCount"].get<int>();
        for (const auto& n : page["nodes"]) {
            if (id_number(n["modId"]) != t.mod_id()) fail("file " + file + " belongs to mod " + std::to_string(id_number(n["modId"])) + ", not " + t.mod + ".");
            std::string bytes = text_of(n, "fileSize");
            files.push_back({{"path", value_of(n, "filePath")}, {"size", bytes.empty() ? json(nullptr) : json(std::stoll(bytes))}});
        }
        offset += static_cast<int>(page["nodes"].size());
        if (page["nodes"].empty()) break;
    } while (offset < total && offset < 10000);

    if (files.empty()) {
        json info = v1_get(t.v1_mod() + "/files/" + file + ".json");
        std::string link = text_of(info, "content_preview_link");
        if (link.empty()) fail("Nexus Mods has no list of the files inside file " + file + ".");
        std::string text;
        Http r = api_send(Api::Preview, "GET", link, {"Accept: application/json"}, "", [&](const char* p, size_t n) { text.append(p, n); });
        if (r.status != 200) fail("Nexus Mods' content preview for file " + file + " isn't available (HTTP " + std::to_string(r.status) + ").");
        collect_preview(parse_reply(text, "content preview"), files);
        source = "content preview";
    }

    json plugins = json::array(), archives = json::array();
    for (const auto& f : files) {
        std::string p = lower(f["path"].is_string() ? f["path"].get<std::string>() : "");
        std::string ext = p.size() > 4 ? p.substr(p.size() - 4) : "";
        if (ext == ".esp" || ext == ".esm" || ext == ".esl") plugins.push_back(f["path"]);
        if (ext == ".bsa" || ext == ".ba2") archives.push_back(f["path"]);
    }
    json out = t.header();
    out["file_id"] = std::stoll(file);
    out["source"] = source;
    out["count"] = files.size();
    out["plugin_count"] = plugins.size();
    out["single_plugin"] = plugins.size() == 1;
    out["plugins"] = plugins;
    out["bsa_archives"] = archives;
    out["files"] = files;
    return out;
}

json ids_variable(const Target& t) {
    return {{"ids", json::array({{{"gameDomain", t.game}, {"modId", t.mod_id()}}})}};
}

json single_mod(const std::string& query, json variables) {
    json nodes = graphql(query, variables)["legacyModsByDomain"]["nodes"];
    if (nodes.empty()) {
        const json& id = variables["ids"][0];
        fail("Nexus Mods has no mod " + std::to_string(id.value("modId", 0LL)) + " for the game " + id.value("gameDomain", "") + ".");
    }
    return nodes[0];
}

long long id_number(const json& v) {
    if (v.is_number_integer()) return v.get<long long>();
    return v.is_string() ? std::strtoll(v.get<std::string>().c_str(), nullptr, 10) : 0;
}

// The modRequirements lists are paged. field is nexusRequirements or modsRequiringThisMod.
struct RequirementPage {
    std::vector<json> nodes;
    json mod;       // the extra_mod_fields of the first response
    int total = 0;  // every entry the mod has, not just the ones returned
};

RequirementPage requirement_nodes(const Target& t, const std::string& field, const std::string& node_fields,
                                  const std::string& extra_mod_fields) {
    const std::string query = "query($ids:[CompositeDomainWithIdInput!]!,$offset:Int,$count:Int){legacyModsByDomain(ids:$ids){nodes{" +
                              extra_mod_fields + " modRequirements{" + field + "(offset:$offset,count:$count){totalCount nodes{" +
                              node_fields + "}}}}}}";
    RequirementPage out;
    int offset = t.offset;
    bool first = true;
    while (static_cast<int>(out.nodes.size()) < t.limit) {
        json vars = ids_variable(t);
        vars["offset"] = offset;
        vars["count"] = std::min(kPageSize, t.limit - static_cast<int>(out.nodes.size()));
        json mod = single_mod(query, vars);
        if (first) out.mod = mod;
        first = false;
        const json& page = mod["modRequirements"][field];
        out.total = page["totalCount"].get<int>();
        for (const auto& n : page["nodes"]) out.nodes.push_back(n);
        offset += static_cast<int>(page["nodes"].size());
        if (page["nodes"].empty() || offset >= out.total) break;
    }
    return out;
}

void add_page_info(json& out, const Target& t, const RequirementPage& page) {
    int end = t.offset + static_cast<int>(page.nodes.size());
    out["total"] = page.total;
    out["offset"] = t.offset;
    out["returned"] = page.nodes.size();
    out["next_offset"] = !page.nodes.empty() && end < page.total ? json(end) : json(nullptr);
}

json cmd_reqs(const Target& t) {
    RequirementPage page = requirement_nodes(t, "nexusRequirements", "modId modName gameId url notes externalRequirement",
                                             "name legacyModRequirementsEnabled modRequirements{dlcRequirements{gameExpansion{name} notes}}");
    const json& mod = page.mod;
    json nexus = json::array(), external = json::array(), dlc = json::array();
    for (const auto& n : page.nodes) {
        if (n.value("externalRequirement", false)) {
            external.push_back({{"name", value_of(n, "modName")}, {"url", value_of(n, "url")}, {"notes", value_of(n, "notes")}});
        } else {
            nexus.push_back({{"mod_id", id_number(n["modId"])}, {"name", value_of(n, "modName")}, {"game_id", id_number(n["gameId"])},
                             {"notes", value_of(n, "notes")}});
        }
    }
    for (const auto& d : mod["modRequirements"]["dlcRequirements"])
        dlc.push_back({{"name", d["gameExpansion"].value("name", "")}, {"notes", value_of(d, "notes")}});
    json out = t.header();
    out["name"] = value_of(mod, "name");
    out["legacy_requirements"] = value_of(mod, "legacyModRequirementsEnabled");
    add_page_info(out, t, page);
    // One clear answer: does the mod list anything at all it needs (Nexus mods, external links or DLC)?
    out["has_requirements"] = page.total > 0 || !mod["modRequirements"]["dlcRequirements"].empty();
    out["nexus"] = nexus;
    out["external"] = external;
    out["dlc"] = dlc;
    return out;
}

json cmd_dependents(const Target& t) {
    RequirementPage page = requirement_nodes(t, "modsRequiringThisMod", "modId modName gameId notes", "name");
    json list = json::array();
    for (const auto& n : page.nodes)
        list.push_back({{"mod_id", id_number(n["modId"])}, {"name", value_of(n, "modName")}, {"game_id", id_number(n["gameId"])},
                        {"notes", value_of(n, "notes")}});
    json out = t.header();
    out["name"] = value_of(page.mod, "name");
    add_page_info(out, t, page);
    out["dependents"] = list;
    return out;
}

// ---------------------------------------------------------------- local files

std::string read_file(const fs::path& path) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) fail("cannot read " + path.u8string());
    std::string out;
    char buffer[65536];
    size_t n;
    while ((n = std::fread(buffer, 1, sizeof(buffer), f)) > 0) out.append(buffer, n);
    bool failed = std::ferror(f) != 0;
    std::fclose(f);
    if (failed) fail("cannot read " + path.u8string());
    return out;
}

// Reads the file back, so a backup that didn't really land is caught before anything is overwritten.
void write_file(const fs::path& path, const std::string& data) {
    if (path.has_parent_path()) fs::create_directories(path.parent_path());
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) fail("cannot write " + path.u8string());
    size_t written = std::fwrite(data.data(), 1, data.size(), f);
    bool failed = std::fclose(f) != 0 || written != data.size();
    if (failed || read_file(path) != data) fail("cannot write " + path.u8string());
}

bool valid_utf8(const std::string& s) {
    return s.empty() || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0) > 0;
}

std::string utc_stamp() {
    SYSTEMTIME t;
    GetSystemTime(&t);
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%04d%02d%02d-%02d%02d%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    return buffer;
}

// Removes a UTF-8 BOM, turns every line ending into \n and drops trailing whitespace.
std::string normalize_text(std::string s) {
    if (s.rfind("\xEF\xBB\xBF", 0) == 0) s.erase(0, 3);
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\r') {
            if (i + 1 < s.size() && s[i + 1] == '\n') continue;
            out += '\n';
        } else {
            out += s[i];
        }
    }
    while (!out.empty() && (out.back() == '\n' || out.back() == ' ' || out.back() == '\t')) out.pop_back();
    return out;
}

// The API escapes < and & in what it is sent, so HTML tags and entities would show up on the page as literal text.
// Returns where the first one is, or "" if there are none.
std::string html_problem(const std::string& s) {
    static const std::set<std::string> tags = {"a", "b", "blockquote", "br", "center", "div", "em", "font", "h1", "h2", "h3", "h4",
                                               "h5", "h6", "hr", "i", "img", "li", "ol", "p", "pre", "span", "strong", "table", "td",
                                               "th", "tr", "u", "ul"};
    static const std::set<std::string> entities = {"amp", "lt", "gt", "quot", "apos", "nbsp"};
    int line = 1;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\n') ++line;
        size_t end = 0;
        bool found = false;
        if (s[i] == '<') {
            size_t j = i + 1;
            if (j < s.size() && s[j] == '/') ++j;
            size_t name = j;
            while (j < s.size() && std::isalnum(static_cast<unsigned char>(s[j]))) ++j;
            found = j < s.size() && (s[j] == '>' || s[j] == ' ' || s[j] == '/') && tags.count(lower(s.substr(name, j - name))) > 0;
            end = s.find('>', j);
        } else if (s[i] == '&') {
            end = s.find(';', i);
            if (end != std::string::npos && end - i <= 10) {
                std::string name = lower(s.substr(i + 1, end - i - 1));
                found = entities.count(name) > 0 ||
                        (name.size() > 1 && name[0] == '#' && std::all_of(name.begin() + 1, name.end(), [](unsigned char c) { return std::isdigit(c); }));
            }
        }
        if (found) return "line " + std::to_string(line) + ": " + s.substr(i, end == std::string::npos ? 20 : std::min<size_t>(end - i + 1, 40));
    }
    return {};
}

void check_no_html(const std::string& what, const std::string& text, bool allow) {
    if (allow) return;
    std::string problem = html_problem(text);
    if (!problem.empty())
        fail(what + " has HTML in it (" + problem + "). Nexus would show that as literal text. Use BBCode and plain line breaks, " +
             "or pass --allow-html if it's meant to be shown literally");
}

// ---------------------------------------------------------------- changing a mod page

json v3_mod(const Target& t) { return v3_call("GET", "/games/" + t.game + "/mods/" + t.mod)["data"]; }

json cmd_save_desc(const Target& t, const std::string& dest, bool force) {
    json mod = v3_mod(t);
    fs::path target = to_wide(dest);
    if (fs::is_directory(target) || dest.back() == '/' || dest.back() == '\\') target /= to_wide(t.mod + "-description.bbcode");
    if (fs::exists(target) && !force) fail(target.u8string() + " already exists (--force replaces it)");
    std::string text = clean_text(text_of(mod, "description"));
    write_file(target, text);
    json out = t.header();
    out["name"] = value_of(mod, "name");
    out["path"] = fs::absolute(target).u8string();
    out["chars"] = text.size();
    return out;
}

// Two files: the BBCode, which set-desc can restore, and the text exactly as the server stored it.
json backup_description(const Target& t, const std::string& stored, const fs::path& folder) {
    if (stored.empty()) fail("could not read the current description, so it can't be backed up; nothing was changed");
    std::string base = t.mod + "-" + utc_stamp() + "-description";
    fs::path bbcode = folder / to_wide(base + ".bbcode"), raw = folder / to_wide(base + ".raw.txt");
    write_file(bbcode, clean_text(stored));
    write_file(raw, stored);
    return {{"bbcode", fs::absolute(bbcode).u8string()}, {"as_stored", fs::absolute(raw).u8string()}};
}

// on_sent runs as soon as the PATCH has been accepted, before the read-back, so a caller can record what the page now
// holds even when the read-back fails.
json cmd_set_desc(const Target& t, const std::string& file, std::string backup_dir, bool dry_run, bool allow_html,
                  const std::function<void()>& on_sent = nullptr) {
    fs::path input = to_wide(file);
    std::string raw_input = read_file(input);
    if (!valid_utf8(raw_input)) fail(file + " isn't valid UTF-8; save it as UTF-8 first");
    std::string text = normalize_text(raw_input);
    if (text.empty()) fail(file + " is empty");
    check_no_html(file, text, allow_html);

    json mod = v3_mod(t);
    std::string stored = text_of(mod, "description");
    fs::path folder = backup_dir.empty() ? fs::absolute(input).parent_path() / L"nexus-api-tool-backups" : fs::path(to_wide(backup_dir));
    json backup = backup_description(t, stored, folder);

    json out = t.header();
    out["name"] = value_of(mod, "name");
    out["backup"] = backup;
    out["chars"] = text.size();
    if (normalize_text(clean_text(stored)) == text) {
        out["changed"] = false;
        out["message"] = "the page already has this text; nothing was sent";
        return out;
    }
    if (dry_run) {
        out["changed"] = false;
        out["dry_run"] = true;
        out["message"] = "backed up and checked; nothing was sent";
        return out;
    }
    json body = {{"description", text}};
    v3_call("PATCH", "/mods/" + text_of(mod, "id"), &body);
    out["changed"] = true;
    if (on_sent) on_sent();

    std::string after = normalize_text(clean_text(text_of(v3_mod(t), "description")));
    out["verified"] = after == text;
    if (after != text) fail("the page was changed but reads back differently from " + file + ". The old text is in " + backup["bbcode"].get<std::string>());
    return out;
}

std::string md5_of(const std::string& data, bool hex) {
    unsigned char hash[16];
    if (BCryptHash(BCRYPT_MD5_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())), static_cast<ULONG>(data.size()), hash, sizeof(hash)) != 0)
        fail("could not hash the file");
    if (hex) {
        std::string out;
        char piece[3];
        for (unsigned char b : hash) {
            std::snprintf(piece, sizeof(piece), "%02x", b);
            out += piece;
        }
        return out;
    }
    DWORD size = 0;
    CryptBinaryToStringA(hash, sizeof(hash), CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, nullptr, &size);
    std::string out(size, '\0');
    CryptBinaryToStringA(hash, sizeof(hash), CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, out.data(), &size);
    out.resize(size);
    return out;
}

struct UploadArgs {
    std::string file, name, version, category, note, replaces, changelog;
    bool set_mod_version = false, dry_run = false, allow_html = false;
};

bool all_in(const std::string& s, const char* punctuation) {
    return std::all_of(s.begin(), s.end(), [&](unsigned char c) { return std::isalnum(c) || (c < 0x80 && std::strchr(punctuation, c)); });
}

json cmd_upload_file(const Target& t, const UploadArgs& a) {
    // Everything the API would refuse is checked first, so a bad name never costs an upload.
    if (a.name.empty() || a.name.size() > 50 || !all_in(a.name, " _'().-"))
        fail("--name must be 1 to 50 characters: letters, digits, spaces and _ ' ( ) . -");
    if (a.version.empty() || a.version.size() > 50 || !all_in(a.version, ".-"))
        fail("--file-version must be 1 to 50 characters: letters, digits and . -");
    if (!a.category.empty() && a.category != "main" && a.category != "optional" && a.category != "miscellaneous")
        fail("--category must be main, optional or miscellaneous");
    if (!valid_utf8(a.note) || !valid_utf8(a.changelog)) fail("--note and --changelog must be UTF-8");
    check_no_html("--note", a.note, a.allow_html);
    check_no_html("--changelog", a.changelog, a.allow_html);

    fs::path path = to_wide(a.file);
    if (!fs::is_regular_file(path)) fail(a.file + " isn't a file");
    long long size = static_cast<long long>(fs::file_size(path));
    if (size == 0) fail(a.file + " is empty");
    if (size >= kMaxUploadBytes) fail(a.file + " is 100 MiB or larger; this tool only does the API's simple upload, which is limited to that");
    std::string filename = path.filename().u8string();
    if (filename.find('"') != std::string::npos || std::any_of(filename.begin(), filename.end(), [](unsigned char c) { return c >= 0x80; }))
        fail("the file name has to be plain ASCII with no quotes: " + filename);

    json mod = v3_mod(t);
    std::string mod_uuid = text_of(mod, "id"), group, category = a.category;
    if (!a.replaces.empty()) {
        json version = v3_call("GET", "/games/" + t.game + "/mod-file-versions/" + a.replaces)["data"];
        group = text_of(version["file"], "id");
        if (group.empty()) fail("could not find the file group of file " + a.replaces);
        json groups = v3_call("GET", "/mods/" + mod_uuid + "/files")["data"]["mod_files"];
        if (std::none_of(groups.begin(), groups.end(), [&](const json& g) { return text_of(g, "id") == group; }))
            fail("file " + a.replaces + " doesn't belong to mod " + t.mod);
        if (category.empty()) {
            std::string old_category = text_of(version, "category");
            category = old_category == "optional" || old_category == "miscellaneous" ? old_category : "main";
        }
    }
    if (category.empty()) category = "main";

    json out = t.header();
    out["mod_name"] = value_of(mod, "name");
    out["file"] = filename;
    out["bytes"] = size;
    out["label"] = a.name;
    out["version"] = a.version;
    out["category"] = category;
    out["replaces"] = a.replaces.empty() ? json(nullptr) : json(std::stoll(a.replaces));
    if (a.dry_run) {
        out["dry_run"] = true;
        out["message"] = "checked; nothing was uploaded";
        return out;
    }

    std::string data = read_file(path);
    json request = {{"size_bytes", size}, {"filename", filename}, {"md5", md5_of(data, true)}};
    json upload = v3_call("POST", "/uploads", &request)["data"];
    std::string upload_id = text_of(upload, "id");
    // From here on something has reached Nexus. Whatever fails later, the output must say how far it got, so that the
    // natural next step (running the command again) doesn't upload a second copy.
    bool finalised = false, file_created = false;
    try {
        // The presigned URL signs these three headers, so they must be exactly this.
        Http put = api_send(Api::Storage, "PUT", text_of(upload, "presigned_url"),
                            {"Content-Disposition: attachment; filename=\"" + filename + "\"", "Content-MD5: " + md5_of(data, false),
                             "Content-Type: application/octet-stream"},
                            data, [](const char*, size_t) {});
        if (put.status < 200 || put.status >= 300)
            fail("sending the file to Nexus Mods' storage failed: it answered with HTTP " + std::to_string(put.status) + ".");
        v3_call("POST", "/uploads/" + upload_id + "/finalise");
        finalised = true;
        std::string state;
        for (int tries = 0; tries < 90 && state != "available"; ++tries) {
            Sleep(2000);
            state = text_of(v3_call("GET", "/uploads/" + upload_id)["data"], "state");
        }
        if (state != "available") fail("Nexus never finished processing the upload (state: " + state + ")");

        json file = {{"upload_id", upload_id}, {"name", a.name}, {"version", a.version}, {"file_category", category},
                     {"show_requirements_pop_up", false}, {"allow_mod_manager_download", true}, {"update_mod_version", a.set_mod_version}};
        if (!a.note.empty()) file["description"] = a.note;
        json created;
        if (a.replaces.empty()) {
            file["mod_id"] = mod_uuid;
            created = v3_call("POST", "/mod-files", &file);
        } else {
            file["archive_existing_file"] = true;
            created = v3_call("POST", "/mod-files/" + group + "/versions", &file);
        }
        file_created = true;
        out["uploaded"] = true;
        out["result"] = created.is_object() ? value_of(created, "data") : json(nullptr);
        if (!a.changelog.empty()) {
            json entry = {{"version", a.version}, {"changelog", a.changelog}};
            v3_call("POST", "/mods/" + mod_uuid + "/changelogs", &entry);
            out["changelog_added"] = true;
        }
    } catch (const std::exception& e) {
        json report = out;
        report["uploaded"] = file_created;
        report["upload_id"] = upload_id;
        if (file_created && !a.changelog.empty()) report["changelog_added"] = false;
        report["error"] = e.what();
        std::string message = e.what();
        if (file_created) {
            const json& r = out["result"];
            std::string id = r.is_object() ? text_of(r, "id") : std::string();
            message = "the file WAS uploaded (" + filename + " is on mod " + t.mod + " as \"" + a.name + "\" " + a.version +
                      (id.empty() ? std::string() : ", file id " + id) + (a.replaces.empty() ? "" : "; file " + a.replaces + " was archived") +
                      "), but a later step failed: " + e.what() + " Don't run upload-file again for it: that would upload a second copy" +
                       (a.replaces.empty() ? "" : " and archive this one") + "." +
                       (a.changelog.empty() ? "" : " The changelog was not added; add it on the mod page.");
            report["message"] = "the file was uploaded; only a later step failed. Don't run upload-file again for it.";
        } else {
            message += " The upload " + upload_id + (finalised ? " was sent and finalised, but no file was created from it." : " was started, but no file was created from it.") +
                       " Check the mod's files before trying again.";
            report["message"] = "no file was created from this upload";
        }
        int code = 1;
        if (auto rl = dynamic_cast<const RateLimited*>(&e)) {
            code = 3;
            report["rate_limited_by"] = rl->by;
            report["retry_after"] = rl->retry_after;
        }
        throw ReportedFailure(code, message, report);
    }
    return out;
}

// ---------------------------------------------------------------- list-mods

json cmd_list_mods(const Target& t, const std::string& user) {
    json found = graphql("query($n:String!){userByName(name:$n){memberId name}}", {{"n", user}})["userByName"];
    if (!found.is_object()) fail("no Nexus user is called " + user);
    json filter = {{"uploaderId", json::array({{{"value", std::to_string(found["memberId"].get<long long>())}, {"op", "EQUALS"}}})},
                   {"gameDomainName", json::array({{{"value", t.game}, {"op", "EQUALS"}}})}};
    const std::string query =
        "query($f:ModsFilter,$o:Int,$c:Int){mods(filter:$f,offset:$o,count:$c,sort:[{createdAt:{direction:DESC}}]){totalCount "
        "nodes{modId name version status adultContent createdAt updatedAt downloads endorsements author}}}";
    json list = json::array();
    int offset = t.offset, total = 0;
    while (static_cast<int>(list.size()) < t.limit) {
        json vars = {{"f", filter}, {"o", offset}, {"c", std::min(kPageSize, t.limit - static_cast<int>(list.size()))}};
        json page = graphql(query, vars)["mods"];
        total = page["totalCount"].get<int>();
        for (const auto& n : page["nodes"])
            list.push_back({{"mod_id", id_number(n["modId"])}, {"name", value_of(n, "name")}, {"version", value_of(n, "version")},
                            {"author", value_of(n, "author")}, {"status", value_of(n, "status")}, {"adult", value_of(n, "adultContent")},
                            {"created", value_of(n, "createdAt")}, {"updated", value_of(n, "updatedAt")},
                            {"downloads", value_of(n, "downloads")}, {"endorsements", value_of(n, "endorsements")}});
        offset += static_cast<int>(page["nodes"].size());
        if (page["nodes"].empty() || offset >= total) break;
    }
    int end = t.offset + static_cast<int>(list.size());
    json out = {{"user", value_of(found, "name")}, {"member_id", value_of(found, "memberId")}, {"game", t.game},
                {"total", total}, {"offset", t.offset}, {"returned", list.size()},
                {"next_offset", !list.empty() && end < total ? json(end) : json(nullptr)}, {"mods", list}};
    return out;
}

// ---------------------------------------------------------------- mods (many at once) and check-updates

// Many mods of one game, kBatchSize per legacyModsByDomain call. Each call passes count: without it the API returns
// only its default page of 20 and drops the rest without a word. A mod the API doesn't return is simply absent from
// the map (a wrong id, or a mod GraphQL won't show). The nodes come back in any order.
constexpr int kBatchSize = 50;

bool all_digits(const std::string& s);
std::vector<std::pair<int, std::vector<std::string>>> read_list(const std::string& list_file);

std::map<long long, json> mods_by_id(const std::string& game, const std::vector<long long>& ids, const std::string& fields) {
    const std::string query = "query($ids:[CompositeDomainWithIdInput!]!,$count:Int){legacyModsByDomain(ids:$ids,offset:0,count:$count){totalCount nodes{modId " +
                              fields + "}}}";
    std::map<long long, json> found;
    for (size_t i = 0; i < ids.size(); i += kBatchSize) {
        json list = json::array();
        for (size_t k = i; k < std::min(ids.size(), i + kBatchSize); ++k) list.push_back({{"gameDomain", game}, {"modId", ids[k]}});
        json page = graphql(query, {{"ids", list}, {"count", list.size()}})["legacyModsByDomain"];
        const json& nodes = page["nodes"];
        if (page.contains("totalCount") && page["totalCount"].is_number_integer() && page["totalCount"].get<size_t>() > nodes.size())
            fail("GraphQL returned " + std::to_string(nodes.size()) + " of " + std::to_string(page["totalCount"].get<size_t>()) +
                 " mods in one batch; the rest would be missing, so nothing is reported.");
        for (const auto& n : nodes) found[id_number(n["modId"])] = n;
    }
    return found;
}

json mod_row(const json& n) {
    json uploader = n.contains("uploader") && n["uploader"].is_object() ? n["uploader"] : json::object();
    return {{"mod_id", id_number(n["modId"])}, {"name", value_of(n, "name")}, {"author", value_of(n, "author")},
            {"uploader", value_of(uploader, "name")}, {"uploader_id", value_of(uploader, "memberId")}, {"version", value_of(n, "version")},
            {"status", value_of(n, "status")}, {"adult", value_of(n, "adultContent")}, {"created", value_of(n, "createdAt")},
            {"updated", value_of(n, "updatedAt")}, {"summary", clean_text(text_of(n, "summary"))}};
}

// ids keep their order; repeats are dropped. invalid holds list-file lines that held no mod id.
json cmd_mods(const std::string& game, std::vector<long long> ids, const json& invalid) {
    std::vector<long long> unique;
    std::set<long long> seen;
    for (long long id : ids)
        if (seen.insert(id).second) unique.push_back(id);
    std::map<long long, json> found =
        mods_by_id(game, unique, "name author uploader{name memberId} version status adultContent createdAt updatedAt summary");
    json rows = json::array(), missing = json::array();
    for (long long id : unique) {
        auto f = found.find(id);
        if (f == found.end()) missing.push_back(id);
        else rows.push_back(mod_row(f->second));
    }
    json out = {{"game", game}, {"requested", unique.size()}, {"returned", rows.size()}, {"not_found", missing}};
    if (!invalid.empty()) out["invalid"] = invalid;
    out["mods"] = rows;
    return out;
}

// "123" or "123:456" (a mod, or a mod and one of its files).
struct PatchRef {
    long long mod = 0;
    long long file = 0;  // 0: the patch's newest file
};

bool parse_patch_ref(const std::string& s, PatchRef& out) {
    size_t colon = s.find(':');
    std::string mod = s.substr(0, colon), file = colon == std::string::npos ? "" : s.substr(colon + 1);
    if (mod.empty() || mod.size() > 12 || !all_digits(mod)) return false;
    if (colon != std::string::npos && (file.empty() || file.size() > 12 || !all_digits(file))) return false;
    out.mod = std::stoll(mod);
    out.file = file.empty() ? 0 : std::stoll(file);
    return true;
}

// Every file of a mod, from GraphQL, with the changelog of each file.
json files_with_changelog(const std::string& game, long long mod) {
    return graphql("query($m:ID!,$g:ID!){modFiles(modId:$m,gameId:$g){fileId name version categoryId date changelogText}}",
                   {{"m", std::to_string(mod)}, {"g", game_number(game)}})["modFiles"];
}

// Which source mods have a file newer than the patch's newest file (or than the named patch file). pairs are
// (source, patch); with no pairs, the sources are the patch's own Nexus requirements. Removed files count for neither.
json cmd_check_updates(const std::string& game, std::vector<std::pair<long long, PatchRef>> pairs, const PatchRef& from_reqs) {
    json skipped = json::array();
    if (from_reqs.mod != 0) {
        Target t{game, std::to_string(from_reqs.mod)};
        t.limit = kMaxLimit;
        RequirementPage page = requirement_nodes(t, "nexusRequirements", "modId modName gameId externalRequirement", "name");
        std::string game_id = game_number(game);
        for (const auto& n : page.nodes) {
            if (n.value("externalRequirement", false)) {
                skipped.push_back({{"name", value_of(n, "modName")}, {"reason", "an external requirement (not on Nexus Mods)"}});
            } else if (std::to_string(id_number(n["gameId"])) != game_id) {
                skipped.push_back({{"mod_id", id_number(n["modId"])}, {"name", value_of(n, "modName")}, {"reason", "a mod of another game"}});
            } else {
                pairs.push_back({id_number(n["modId"]), from_reqs});
            }
        }
        if (page.total > kMaxLimit)
            skipped.push_back({{"reason", "only the first " + std::to_string(kMaxLimit) + " of " + std::to_string(page.total) + " requirements were checked"}});
    }

    std::vector<long long> ids;
    for (const auto& p : pairs) ids.push_back(p.first), ids.push_back(p.second.mod);
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    std::map<long long, json> info = mods_by_id(game, ids, "name version status updatedAt");
    auto name_of = [&](long long id) { return info.count(id) ? value_of(info[id], "name") : json(nullptr); };

    std::map<long long, json> files;  // fetched once per mod
    auto files_of = [&](long long id) -> const json& {
        if (!files.count(id)) files[id] = files_with_changelog(game, id);
        return files[id];
    };

    json rows = json::array();
    int newer_count = 0, failed = 0;
    for (const auto& [source, patch] : pairs) {
        json row = {{"source_mod_id", source}, {"source_name", name_of(source)}, {"patch_mod_id", patch.mod}, {"patch_name", name_of(patch.mod)}};
        auto bad = [&](const std::string& message) {
            row["ok"] = false;
            row["error"] = message;
            ++failed;
            rows.push_back(row);
        };
        if (!info.count(patch.mod)) { bad("Nexus Mods returned no mod " + std::to_string(patch.mod) + " (the patch): not_found"); continue; }
        if (!info.count(source)) { bad("Nexus Mods returned no mod " + std::to_string(source) + " (the source): not_found"); continue; }

        // The patch's reference time: the named file, else its newest file that wasn't removed.
        const json* ref = nullptr;
        for (const auto& f : files_of(patch.mod)) {
            if (patch.file != 0 ? f.value("fileId", 0LL) == patch.file
                                : f.value("categoryId", 0) != 6 && (!ref || f.value("date", 0LL) > ref->value("date", 0LL)))
                ref = &f;
        }
        if (!ref) {
            bad(patch.file != 0 ? "mod " + std::to_string(patch.mod) + " has no file " + std::to_string(patch.file)
                                : "mod " + std::to_string(patch.mod) + " has no files to compare against");
            continue;
        }
        long long since = ref->value("date", 0LL);
        row["patch_file_id"] = value_of(*ref, "fileId");
        row["patch_file_version"] = value_of(*ref, "version");
        row["patch_uploaded"] = iso_time(since);

        std::vector<json> later;
        for (const auto& f : files_of(source))
            if (f.value("categoryId", 0) != 6 && f.value("date", 0LL) > since) later.push_back(f);
        std::stable_sort(later.begin(), later.end(), [](const json& a, const json& b) { return a.value("date", 0LL) < b.value("date", 0LL); });
        json newer = json::array();
        bool all_have_changelog = true;
        for (const auto& f : later) {
            json changelog = json::array();
            if (f.contains("changelogText") && f["changelogText"].is_array())
                for (const auto& line : f["changelogText"])
                    if (line.is_string() && !clean_text(line.get<std::string>()).empty()) changelog.push_back(clean_text(line.get<std::string>()));
            if (changelog.empty()) all_have_changelog = false;
            newer.push_back({{"file_id", value_of(f, "fileId")}, {"label", clean_text(text_of(f, "name"))}, {"version", value_of(f, "version")},
                             {"category", category_key(f.value("categoryId", 0))}, {"uploaded", iso_time(f.value("date", 0LL))},
                             {"changelog", changelog.empty() ? json(nullptr) : changelog}});
        }
        row["ok"] = true;
        row["newer"] = !newer.empty();
        row["source_version"] = value_of(info[source], "version");
        row["source_updated"] = value_of(info[source], "updatedAt");
        row["newer_files"] = newer;
        if (!newer.empty() && !all_have_changelog) row["changelog_missing"] = true;  // a newer file gave no changelog
        if (!newer.empty()) ++newer_count;
        rows.push_back(row);
    }

    json out = {{"game", game}, {"checked", pairs.size()}, {"newer", newer_count}, {"failed", failed}, {"updates_found", newer_count > 0}};
    if (from_reqs.mod != 0) out["sources_from_requirements_of"] = from_reqs.mod;
    if (!skipped.empty()) out["skipped"] = skipped;
    out["pairs"] = rows;
    if (failed > 0)
        throw ReportedFailure(1, std::to_string(failed) + " of " + std::to_string(pairs.size()) + " pairs could not be checked; see \"error\" on them.", out);
    return out;
}


// ---------------------------------------------------------------- search-files

// Every archive file whose contents match, from GraphQL's file-contents index. The index only serves the first
// 10,000 results of one query, so a mod-id range with more is split in halves until each part fits; pages are 80.
json cmd_search_files(const std::string& game, const std::string& ext, long long lo, long long hi, const std::string& name, long long max_results) {
    long long game_id = std::stoll(game_number(game));
    auto filter_for = [&](long long a, long long b) {
        json f = {{"gameId", json::array({{{"value", game_id}, {"op", "EQUALS"}}})},
                  {"modId", json::array({{{"value", a}, {"op", "GTE"}}, {{"value", b}, {"op", "LTE"}}})}};
        if (!ext.empty()) f["fileExtensionExact"] = json::array({{{"value", ext}, {"op", "EQUALS"}}});
        if (!name.empty()) f["fileNameWildcard"] = json::array({{{"value", name}, {"op", "WILDCARD"}}});
        return f;
    };
    const std::string query = "query($f:ModFileContentSearchFilter,$o:Int,$c:Int){modFileContents(filter:$f,offset:$o,count:$c){totalCount nodes{modId fileId filePath fileSize}}}";
    auto total_of = [&](long long a, long long b) { return graphql(query, {{"f", filter_for(a, b)}, {"o", 0}, {"c", 1}})["modFileContents"]["totalCount"].get<long long>(); };

    std::vector<std::pair<long long, long long>> todo = {{lo, hi}}, parts;
    long long total = 0;
    while (!todo.empty()) {
        auto [a, b] = todo.back();
        todo.pop_back();
        long long n = total_of(a, b);
        if (n == 0) continue;
        if (n > 10000 && b > a) {
            long long mid = a + (b - a) / 2;
            todo.push_back({mid + 1, b});
            todo.push_back({a, mid});
            continue;
        }
        if (n > 10000) fail("mod " + std::to_string(a) + " alone has more than 10,000 matching files; narrow the search with --name.");
        parts.push_back({a, b});
        total += n;
    }
    std::sort(parts.begin(), parts.end());

    json rows = json::array();
    bool truncated = false;
    for (const auto& [a, b] : parts) {
        int offset = 0;
        for (;;) {
            if (static_cast<long long>(rows.size()) >= max_results) { truncated = true; break; }
            json page = graphql(query, {{"f", filter_for(a, b)}, {"o", offset}, {"c", 80}})["modFileContents"];
            for (const auto& n : page["nodes"]) {
                if (static_cast<long long>(rows.size()) >= max_results) { truncated = true; break; }
                std::string bytes = text_of(n, "fileSize");
                rows.push_back({{"mod_id", id_number(n["modId"])}, {"file_id", id_number(n["fileId"])}, {"path", value_of(n, "filePath")},
                                {"size", bytes.empty() ? json(nullptr) : json(std::stoll(bytes))}});
            }
            offset += static_cast<int>(page["nodes"].size());
            if (truncated || page["nodes"].empty() || offset >= page["totalCount"].get<int>()) break;
        }
        if (truncated) break;
    }
    return {{"game", game}, {"extension", ext.empty() ? json(nullptr) : json(ext)}, {"name", name.empty() ? json(nullptr) : json(name)},
            {"mod_range", json::array({lo, hi})}, {"total", total}, {"returned", rows.size()}, {"truncated", truncated},
            {"note", truncated ? json("stopped at --max-results; narrow --mod-range or raise --max-results") : json(nullptr)}, {"files", rows}};
}

// ---------------------------------------------------------------- updated-since

// "2026-10-11", "2026-10-11T10:04:39" (a trailing Z or fraction is fine; always UTC) or Unix seconds -> Unix seconds.
long long parse_when(const std::string& s, const char* what) {
    if (!s.empty() && all_digits(s) && s.size() <= 12) return std::stoll(s);
    std::tm tm{};
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, se = 0;
    int n = std::sscanf(s.c_str(), "%4d-%2d-%2d%*1[T ]%2d:%2d:%2d", &y, &mo, &d, &h, &mi, &se);
    if (n != 3 && n != 6) bad_args(std::string(what) + " must be a date (2026-10-11), a date and time (2026-10-11T10:04:39, UTC) or Unix seconds");
    if (mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || se > 60) bad_args(std::string(what) + ": \"" + s + "\" isn't a valid date");
    tm.tm_year = y - 1900; tm.tm_mon = mo - 1; tm.tm_mday = d; tm.tm_hour = h; tm.tm_min = mi; tm.tm_sec = se;
    return static_cast<long long>(_mkgmtime(&tm));
}

std::string iso_utc(long long t) {
    std::time_t tt = static_cast<std::time_t>(t);
    std::tm tm{};
    gmtime_s(&tm, &tt);
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buf;
}

// Every mod of the game whose page was updated after <since> (and at or before --until), oldest update first.
// Paged by time, not only by offset: each page starts at the last update time seen (GTE) and repeats are dropped,
// so a mod updated while the run pages can't push another one out of view. 80 mods a page (the API's most).
json cmd_updated_since(const std::string& game, long long since, long long until, long long max_results) {
    const std::string query =
        "query($f:ModsFilter,$o:Int,$c:Int){mods(filter:$f,offset:$o,count:$c,sort:[{updatedAt:{direction:ASC}}]){totalCount "
        "nodes{modId name version author uploader{name} status adultContent createdAt updatedAt}}}";
    auto filter_for = [&](long long from, const char* op) {
        json upd = json::array({{{"value", std::to_string(from)}, {"op", op}}});
        if (until > 0) upd.push_back({{"value", std::to_string(until)}, {"op", "LTE"}});
        return json{{"gameDomainName", json::array({{{"value", game}, {"op", "EQUALS"}}})}, {"updatedAt", upd}};
    };
    long long total = graphql(query, {{"f", filter_for(since, "GT")}, {"o", 0}, {"c", 1}})["mods"]["totalCount"].get<long long>();
    json rows = json::array();
    std::set<long long> seen;
    bool truncated = false;
    long long from = since;
    const char* op = "GT";
    int offset = 0;
    for (;;) {
        json page = graphql(query, {{"f", filter_for(from, op)}, {"o", offset}, {"c", 80}})["mods"];
        const json& nodes = page["nodes"];
        if (nodes.empty()) break;
        size_t fresh = 0;
        std::string last;
        for (const auto& n : nodes) {
            last = text_of(n, "updatedAt");
            long long id = id_number(n["modId"]);
            if (!seen.insert(id).second) continue;
            ++fresh;
            if (static_cast<long long>(rows.size()) >= max_results) { truncated = true; break; }
            json uploader = n.contains("uploader") && n["uploader"].is_object() ? n["uploader"] : json::object();
            rows.push_back({{"mod_id", id}, {"name", value_of(n, "name")}, {"version", value_of(n, "version")},
                            {"author", value_of(n, "author")}, {"uploader", value_of(uploader, "name")},
                            {"status", value_of(n, "status")}, {"adult", value_of(n, "adultContent")},
                            {"created", value_of(n, "createdAt")}, {"updated", value_of(n, "updatedAt")}});
        }
        if (truncated || static_cast<int>(nodes.size()) < 80) break;
        long long next = last.empty() ? from : parse_when(last, "updatedAt");
        if (fresh == 0 || next == from) {
            offset += static_cast<int>(nodes.size());           // a whole page at one second: step through it
        } else {
            from = next;
            op = "GTE";
            offset = 0;
        }
    }
    return {{"game", game}, {"since", iso_utc(since)}, {"until", until > 0 ? json(iso_utc(until)) : json(nullptr)},
            {"total", total}, {"returned", rows.size()}, {"truncated", truncated},
            {"note", truncated ? json("stopped at --max-results; raise it or narrow the dates with --until") : json(nullptr)},
            {"mods", rows}};
}

// ---------------------------------------------------------------- usage report and --help --verbose

struct CallCost {
    const char* command;
    int v1, graphql, v3, downloads, uploads;  // uploads are counted in v3 too
    const char* note;
};

const std::vector<CallCost>& call_costs() {
    static const std::vector<CallCost> costs = {
        {"desc", 1, 0, 0, 0, 0, ""},
        {"changelog", 1, 0, 0, 0, 0, ""},
        {"files", 0, 1, 0, 0, 0, "+1 GraphQL for a game other than Skyrim Special Edition"},
        {"archived-files", 0, 1, 0, 0, 0, "+1 GraphQL for a game other than Skyrim Special Edition"},
        {"file-note", 0, 1, 0, 0, 0, "+1 GraphQL for a game other than Skyrim Special Edition"},
        {"contents", 0, 2, 0, 0, 0, "+1 GraphQL per 80 files; +1 v1 and a preview if GraphQL hasn't indexed the file"},
        {"dl-file", 2, 0, 0, 1, 0, "1 v1 and no download when --skip-existing or --max-size skips the file"},
        {"reqs", 0, 1, 0, 0, 0, "+1 GraphQL per 50 entries"},
        {"dependents", 0, 1, 0, 0, 0, "+1 GraphQL per 50 entries"},
        {"list-mods", 0, 2, 0, 0, 0, "+1 GraphQL per 50 mods"},
        {"mods", 0, 1, 0, 0, 0, "+1 GraphQL per 50 mods"},
        {"search-files", 0, 2, 0, 0, 0, "+1 GraphQL per 80 results, +1 per range split over 10,000 results"},
        {"updated-since", 0, 2, 0, 0, 0, "+1 GraphQL per 80 mods"},
        {"check-updates", 0, 4, 0, 0, 0, "for one source: +1 GraphQL per further source or patch, +1 per 50 mods; --pairs saves 1"},
        {"save-desc", 0, 0, 1, 0, 0, ""},
        {"set-desc", 0, 0, 3, 0, 0, "1 with --dry-run"},
        {"desc-init", 0, 0, 1, 0, 0, "0 with --from-file"},
        {"desc-new", 0, 0, 1, 0, 0, "0 with --offline"},
        {"desc-diff", 0, 0, 1, 0, 0, ""},
        {"desc-pull", 0, 0, 1, 0, 0, ""},
        {"desc-push", 0, 0, 4, 0, 0, "2 with --dry-run"},
        {"upload-file", 0, 0, 6, 0, 1, "about 6 v3 calls; more while Nexus processes a big file; Cloudflare limits the upload"},
    };
    return costs;
}

std::string rate_text(double runs) {
    char buffer[32];
    if (runs < 10) std::snprintf(buffer, sizeof(buffer), "%.1f", runs);
    else return with_commas(static_cast<long long>(runs));
    return buffer;
}

std::string help_verbose() {
    std::string out = "\nCALLS PER RUN, AND THE MOST RUNS THE PACING AND THE API LIMITS ALLOW\n";
    out += "  pacing: queries 1 per " + rate_text(gap_ms(Kind::Query) / 1000.0) + " s, downloads 1 per " + rate_text(gap_ms(Kind::Download) / 1000.0) +
           " s, uploads 1 per " + rate_text(gap_ms(Kind::Upload) / 1000.0) + " s\n";
    char line[256];
    std::snprintf(line, sizeof(line), "  %-15s %3s %8s %3s %9s %7s   %8s %9s %9s\n", "command", "v1", "GraphQL", "v3", "downloads", "uploads",
                  "per min", "per hour", "per day");
    out += line;
    for (const auto& c : call_costs()) {
        long long queries = c.v1 + c.graphql + c.v3 - c.uploads;
        long long run_ms = std::max({queries * gap_ms(Kind::Query), c.downloads * gap_ms(Kind::Download), c.uploads * gap_ms(Kind::Upload), 1LL});
        double per_min = 60000.0 / run_ms, per_hour = 3600000.0 / run_ms, per_day = 86400000.0 / run_ms;
        for (int n : {c.v1, c.v3}) {
            if (n > 0) {
                per_min = std::min(per_min, static_cast<double>(kHourlyLimit) / n);
                per_hour = std::min(per_hour, static_cast<double>(kHourlyLimit) / n);
                per_day = std::min(per_day, static_cast<double>(kDailyLimit) / n);
            }
        }
        std::snprintf(line, sizeof(line), "  %-15s %3d %8d %3d %9d %7d   %8s %9s %9s\n", c.command, c.v1, c.graphql, c.v3, c.downloads, c.uploads,
                      rate_text(per_min).c_str(), rate_text(per_hour).c_str(), rate_text(per_day).c_str());
        out += line;
        if (*c.note) out += std::string("                  ") + c.note + "\n";
    }
    out += "  v1 and v3 each allow 2,000 requests an hour and 20,000 a day; GraphQL reports no limit.\n";
    out += "  upload-file: Cloudflare's upload limit is inconsistent with their stated instructions e.g. \"retry_after: 30\".\n"
           "  Once this limit is tripped Cloudflare may impose a limit of 4/hour.\n";
    return out;
}

bool parse_per(const std::string& unit, long long& ms, std::string& label) {
    std::string u = lower(unit);
    if (u == "s" || u == "sec" || u == "second" || u == "seconds") { ms = 1000; label = "second"; }
    else if (u == "m" || u == "min" || u == "minute" || u == "minutes") { ms = 60000; label = "minute"; }
    else if (u == "h" || u == "hr" || u == "hour" || u == "hours") { ms = 3600000; label = "hour"; }
    else if (u == "d" || u == "day" || u == "days") { ms = 86400000; label = "day"; }
    else return false;
    return true;
}

json cmd_usage(bool verbose, long long window_ms, const std::string& label) {
    long long now = now_ms(), since = now - window_ms, hour_ago = now - 3600000;
    std::map<std::string, long long> by_api, hour_by_api;
    std::map<std::string, std::map<std::string, long long>> by_command;
    long long requests = 0, downloads = 0, uploads = 0, nexus_limited = 0, cloudflare_limited = 0;
    std::error_code ec;
    if (fs::exists(usage_path(), ec)) {
        std::string text = read_file(usage_path());
        size_t start = 0;
        while (start < text.size()) {
            size_t end = text.find('\n', start);
            if (end == std::string::npos) end = text.size();
            json e = json::parse(text.substr(start, end - start), nullptr, false);
            start = end + 1;
            if (!e.is_object()) continue;
            long long t = e.value("t", 0LL);
            std::string api = e.value("api", ""), kind = e.value("kind", "");
            if (t >= hour_ago) ++hour_by_api[api];
            if (t < since) continue;
            if (api == "upload storage") continue;  // part of the upload just counted
            ++requests;
            ++by_api[api];
            if (kind == "download") ++downloads;
            if (kind == "upload") ++uploads;
            if (e.value("rate_limited_by", "") == "Cloudflare") ++cloudflare_limited;
            if (e.value("rate_limited_by", "") == "Nexus Mods") ++nexus_limited;
            std::string cmd = e.value("command", "");
            ++by_command[cmd.empty() ? "(unknown)" : cmd][api];
        }
    }

    json state = load_state();
    json remaining = json::object();
    std::vector<std::string> summary;
    summary.push_back("In the last " + label + ": " + with_commas(requests) + " requests (" + with_commas(by_api["v1"]) + " v1, " +
                      with_commas(by_api["graphql"]) + " GraphQL, " + with_commas(by_api["v3"]) + " v3), " + with_commas(downloads) +
                      " downloads and " + with_commas(uploads) + " uploads.");
    for (const char* api : {"v1", "v3"}) {
        json r;
        if (state.contains("limits") && state["limits"].contains(api)) {
            const json& l = state["limits"][api];
            bool hour_reset = l.value("hourly_reset", 0LL) <= now, day_reset = l.value("daily_reset", 0LL) <= now;
            long long hourly = hour_reset ? l.value("hourly_limit", kHourlyLimit) : l.value("hourly_remaining", 0LL);
            long long daily = day_reset ? l.value("daily_limit", kDailyLimit) : l.value("daily_remaining", 0LL);
            r = {{"this_hour", hourly}, {"hourly_limit", l.value("hourly_limit", kHourlyLimit)},
                 {"hour_resets", hour_reset ? json(nullptr) : json(iso_ms(l.value("hourly_reset", 0LL)))},
                 {"today", daily}, {"daily_limit", l.value("daily_limit", kDailyLimit)},
                 {"day_resets", day_reset ? json(nullptr) : json(iso_ms(l.value("daily_reset", 0LL)))},
                 {"as_of", iso_ms(l.value("as_of", 0LL))}, {"made_by_this_tool_last_hour", hour_by_api[api]}};
            summary.push_back(std::string(api) + " API: " + with_commas(hourly) + " of " + with_commas(l.value("hourly_limit", kHourlyLimit)) +
                              " requests left this hour" + (hour_reset ? " (the hour has reset since the last request)" : ", resets at " + clock_utc(l.value("hourly_reset", 0LL))) +
                              "; " + with_commas(daily) + " of " + with_commas(l.value("daily_limit", kDailyLimit)) + " left today. As Nexus Mods reported at " +
                              iso_ms(l.value("as_of", 0LL)) + ".");
        } else {
            r = {{"this_hour", nullptr}, {"note", "no request to this API recorded yet, so Nexus Mods hasn't reported the limits"}};
            summary.push_back(std::string(api) + " API: no request recorded yet, so the remaining count isn't known. The limits are 2,000 an hour and 20,000 a day.");
        }
        remaining[api] = r;
    }
    remaining["graphql"] = "Nexus Mods publishes no limit for GraphQL and reports none.";
    if (nexus_limited > 0) summary.push_back("Nexus Mods refused " + with_commas(nexus_limited) + " requests in this window for the API limit.");
    if (cloudflare_limited > 0) summary.push_back("Cloudflare refused " + with_commas(cloudflare_limited) + " requests in this window.");

    json upload_section = {{"in_window", uploads}, {"note", "Upload limits are handled by Cloudflare."},
                           {"last_cloudflare_limit", state.contains("cloudflare_limited") ? json(iso_ms(state["cloudflare_limited"].value("at", 0LL))) : json(nullptr)}};
    json out = {{"window", "last " + label}, {"since", iso_ms(since)}, {"usage_file", usage_path().u8string()},
                {"requests", requests}, {"by_api", by_api}, {"downloads", downloads}, {"remaining", remaining}, {"uploads", upload_section},
                {"summary", summary}};
    if (verbose) out["by_command"] = by_command;
    return out;
}

// ---------------------------------------------------------------- command line

bool all_digits(const std::string& s) {
    return !s.empty() && s.size() <= 12 && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c); });
}

bool valid_game(const std::string& s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isalnum(c) || c == '-' || c == '_'; });
}

void print(const std::string& text) { std::fwrite(text.data(), 1, text.size(), stdout); }

// ---------------------------------------------------------------- description projects
//
// A mod's description kept as a folder of BBCode sections: <projects root>\<game>\<mod id>\page.json + one file per
// section. The built page marks every section with an empty link to an anchor at the start of its heading line:
//     [url=#nat-s-<section>][/url]<heading>          [url=#nat-ss-<section>-<subsection>][/url]<heading>
// That marker renders as nothing, carries the id, and survives a save in the site's editor (tested 2026-11-18: every
// other empty tag was stripped by the editor, unknown tags show as text). The live page is split at those markers.
// Templates (<root>\templates\<name>\) have the same layout; {{var}} and {{> partial}} are filled in when a page is built.

fs::path settings_path() { return data_dir() / L"nexus-api-tool-settings.json"; }

json load_settings() {
    std::error_code ec;
    if (!fs::exists(settings_path(), ec)) return json::object();
    json j = json::parse(read_file(settings_path()), nullptr, false);
    if (j.is_discarded() || !j.is_object()) fail(settings_path().u8string() + " isn't valid JSON; fix or delete it");
    return j;
}

fs::path projects_root(const std::string& override_root) {
    if (!override_root.empty()) return fs::absolute(fs::path(to_wide(override_root)));
    json s = load_settings();
    if (!s.contains("projects_root") || !s["projects_root"].is_string() || s["projects_root"].get<std::string>().empty())
        fail("no projects folder is set. Set one with: nexus-api-tool settings --projects-root <folder> (or pass --root <folder>)");
    return fs::path(to_wide(s["projects_root"].get<std::string>()));
}

json cmd_settings(const std::string& new_root) {
    json s = load_settings();
    if (!new_root.empty()) {
        fs::path root = fs::absolute(fs::path(to_wide(new_root)));
        std::error_code ec;
        fs::create_directories(root, ec);
        if (!fs::is_directory(root)) fail("cannot create the folder " + root.u8string());
        s["projects_root"] = root.u8string();
        write_file(settings_path(), s.dump(2) + "\n");
    }
    json out = {{"settings_file", settings_path().u8string()}};
    out["projects_root"] = s.contains("projects_root") ? s["projects_root"] : json(nullptr);
    return out;
}

bool valid_part_id(const std::string& id) {
    return !id.empty() && id.size() <= 40 && std::all_of(id.begin(), id.end(), [](unsigned char c) { return std::islower(c) || std::isdigit(c) || c == '_'; });
}

// One piece of a page: the preamble (id ""), a section (sub "") or a subsection.
struct DescPart {
    std::string id, sub, heading, body;
    std::string key() const { return id.empty() ? "preamble" : sub.empty() ? id : id + "." + sub; }
};

std::string part_marker(const std::string& id, const std::string& sub) {
    return sub.empty() ? "[url=#nat-s-" + id + "][/url]" : "[url=#nat-ss-" + id + "-" + sub + "][/url]";
}

// The marker at the start of a line, if there is one: true and the ids, and where the rest of the line starts.
bool read_marker(const std::string& line, std::string& id, std::string& sub, size_t& rest) {
    std::string l = lower(line);
    if (l.rfind("[url=", 0) != 0) return false;
    size_t p = 5;
    if (p < l.size() && l[p] == '"') ++p;
    if (l.compare(p, 5, "#nat-") != 0) return false;
    p += 5;
    bool subsection = l.compare(p, 3, "ss-") == 0;
    if (!subsection && l.compare(p, 2, "s-") != 0) return false;
    p += subsection ? 3 : 2;
    size_t end = l.find(']', p);
    if (end == std::string::npos) return false;
    std::string anchor = line.substr(p, end - p);
    if (!anchor.empty() && anchor.back() == '"') anchor.pop_back();
    if (l.compare(end, 7, "][/url]") != 0) return false;
    if (subsection) {
        size_t dash = anchor.find('-');
        if (dash == std::string::npos) return false;
        id = anchor.substr(0, dash);
        sub = anchor.substr(dash + 1);
        if (!valid_part_id(id) || !valid_part_id(sub)) return false;
    } else {
        id = anchor;
        sub.clear();
        if (!valid_part_id(id)) return false;
    }
    rest = end + 7;
    return true;
}

// Splits a page at its markers. Text before the first marker is the preamble. Every body keeps its own line breaks,
// so joining the parts again gives the page back exactly.
std::vector<DescPart> split_description(const std::string& text) {
    std::vector<DescPart> parts(1);
    std::set<std::string> seen;
    std::string current_section;
    size_t pos = 0;
    int line_no = 0;
    while (pos <= text.size()) {
        size_t nl = text.find('\n', pos);
        size_t line_end = nl == std::string::npos ? text.size() : nl;
        std::string line = text.substr(pos, line_end - pos);
        ++line_no;
        std::string id, sub;
        size_t rest = 0;
        if (read_marker(line, id, sub, rest)) {
            if (!sub.empty() && id != current_section)
                fail("line " + std::to_string(line_no) + ": subsection " + id + "." + sub + " isn't inside section " + id);
            if (sub.empty() && id == "preamble")
                fail("line " + std::to_string(line_no) + ": the section id preamble is reserved for the text before the first marker; "
                     "rename that section's marker");
            DescPart p;
            p.id = id;
            p.sub = sub;
            p.heading = line.substr(rest);
            if (!seen.insert(p.key()).second) fail("line " + std::to_string(line_no) + ": " + p.key() + " appears twice");
            if (sub.empty()) current_section = id;
            parts.push_back(p);
        } else {
            parts.back().body += line;
            if (nl != std::string::npos) parts.back().body += '\n';
        }
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }
    return parts;
}

std::string join_description(const std::vector<DescPart>& parts) {
    std::string out;
    for (const auto& p : parts) {
        if (!p.id.empty()) {
            if (!out.empty() && out.back() != '\n') out += '\n';
            out += part_marker(p.id, p.sub) + p.heading + "\n";
        }
        out += p.body;
    }
    return out;
}

struct Project {
    fs::path root, dir;
    json page;
    fs::path file(const std::string& name) const { return dir / to_wide(name); }
};

fs::path project_dir(const fs::path& root, const Target& t) { return root / to_wide(t.game) / to_wide(t.mod); }

Project open_project(const std::string& override_root, const Target& t) {
    Project p;
    p.root = projects_root(override_root);
    p.dir = project_dir(p.root, t);
    fs::path page = p.dir / L"page.json";
    if (!fs::exists(page)) fail("no description project for mod " + t.mod + " (" + p.dir.u8string() + "). Start one with desc-init or desc-new");
    p.page = json::parse(read_file(page), nullptr, false);
    if (p.page.is_discarded() || !p.page.is_object()) fail(page.u8string() + " isn't valid JSON");
    if (!p.page.contains("sections")) p.page["sections"] = json::array();
    return p;
}

void save_page_json(const Project& p) { write_file(p.dir / L"page.json", p.page.dump(2) + "\n"); }

std::string section_file_name(const std::string& id, const std::string& sub) {
    return id.empty() ? "preamble.bbcode" : sub.empty() ? id + ".bbcode" : id + "." + sub + ".bbcode";
}

// {{name}} -> a variable, {{> name}} -> a partial file, \{{ -> a literal {{. A missing variable or partial is collected,
// not guessed, so nothing goes out with a placeholder still in it.
struct Renderer {
    const Project& project;
    json vars;
    std::set<std::string> missing;

    // The partial's text, or false when there is no such file (it is then listed in `missing`).
    bool partial(const std::string& name, std::string& text) {
        std::vector<fs::path> where = {project.dir / L"partials"};
        if (project.page.contains("template") && project.page["template"].is_string())
            where.push_back(project.root / L"templates" / to_wide(project.page["template"].get<std::string>()) / L"partials");
        where.push_back(project.root / L"templates" / L"_shared");
        for (const auto& d : where) {
            fs::path f = d / to_wide(name + ".bbcode");
            if (fs::exists(f)) {
                text = normalize_text(read_file(f));
                return true;
            }
        }
        missing.insert("partial " + name);
        return false;
    }

    std::string render(const std::string& text, int depth = 0) {
        if (depth > 10) fail("partials include each other more than 10 deep");
        std::string out;
        for (size_t i = 0; i < text.size();) {
            if (text.compare(i, 3, "\\{{") == 0) {
                out += "{{";
                i += 3;
                continue;
            }
            if (text.compare(i, 2, "{{") != 0) {
                out += text[i++];
                continue;
            }
            size_t end = text.find("}}", i + 2);
            if (end == std::string::npos) {
                out += text.substr(i);
                break;
            }
            std::string inner = text.substr(i + 2, end - i - 2);
            auto trim = [](std::string s) {
                size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t");
                return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
            };
            inner = trim(inner);
            if (!inner.empty() && inner[0] == '>') {
                // A missing partial keeps its placeholder and is not rendered again: rendering "{{> name}}" would
                // look for the same partial forever and end in the "more than 10 deep" error instead of naming it.
                std::string body;
                if (partial(trim(inner.substr(1)), body)) out += render(body, depth + 1);
                else out += text.substr(i, end + 2 - i);
            } else if (vars.contains(inner) && !vars[inner].is_null()) {
                out += vars[inner].is_string() ? vars[inner].get<std::string>() : vars[inner].dump();
            } else {
                missing.insert(inner);
                out += text.substr(i, end + 2 - i);
            }
            i = end + 2;
        }
        return out;
    }
};

// Tags whose [x]..[/x] must pair up. [*], [line] and [hr] stand alone.
std::vector<std::string> bbcode_balance_warnings(const std::string& text) {
    static const std::set<std::string> paired = {"b", "i", "u", "s", "size", "color", "font", "url", "img", "quote", "code", "spoiler",
                                                 "center", "left", "right", "justify", "list", "heading", "youtube", "email", "sup", "sub"};
    std::vector<std::pair<std::string, int>> stack;
    std::vector<std::string> warnings;
    int line = 1;
    for (size_t i = 0; i < text.size() && warnings.size() < 10; ++i) {
        if (text[i] == '\n') ++line;
        if (text[i] != '[') continue;
        size_t end = text.find(']', i);
        if (end == std::string::npos || end - i > 300) continue;
        std::string inner = lower(text.substr(i + 1, end - i - 1));
        bool closing = !inner.empty() && inner[0] == '/';
        if (closing) inner.erase(0, 1);
        std::string name = inner.substr(0, std::min(inner.find('='), inner.find(' ')));
        if (!paired.count(name)) continue;
        if (!closing) {
            stack.push_back({name, line});
        } else if (!stack.empty() && stack.back().first == name) {
            stack.pop_back();
        } else {
            warnings.push_back("line " + std::to_string(line) + ": [/" + name + "] has no matching [" + name + "]" +
                               (stack.empty() ? "" : " (the open tag is [" + stack.back().first + "] from line " + std::to_string(stack.back().second) + ")"));
            auto it = std::find_if(stack.rbegin(), stack.rend(), [&](const auto& e) { return e.first == name; });
            if (it != stack.rend()) stack.erase(std::next(it).base(), stack.end());
        }
    }
    for (const auto& e : stack)
        if (warnings.size() < 10) warnings.push_back("line " + std::to_string(e.second) + ": [" + e.first + "] is never closed");
    return warnings;
}

struct Built {
    std::string text;
    std::vector<DescPart> parts;
    std::vector<std::string> warnings;
};

// Reads every part's file, fills in the template expressions, puts the markers in and checks the result.
Built build_description(const Project& p, const Target& t, bool allow_html) {
    Renderer r{p, p.page.value("vars", json::object()), {}};
    r.vars["mod_id"] = t.mod;
    r.vars["game"] = t.game;
    json heading_style = p.page.value("heading", json::object());
    std::string section_style = heading_style.value("section", std::string("[size=5][b]{{title}}[/b][/size]"));
    std::string sub_style = heading_style.value("subsection", std::string("[size=4][b]{{title}}[/b][/size]"));

    auto body_of = [&](const std::string& file) {
        fs::path f = p.file(file);
        if (!fs::exists(f)) fail("missing section file " + f.u8string());
        std::string raw = read_file(f);
        if (raw.rfind("\xEF\xBB\xBF", 0) == 0) raw.erase(0, 3);
        std::string text;
        for (char c : raw)
            if (c != '\r') text += c;
        if (!text.empty() && text.back() != '\n') text += '\n';  // the next marker must start a line
        return r.render(text);
    };
    auto heading_of = [&](const json& s, const std::string& style) {
        if (s.contains("heading") && s["heading"].is_string()) return r.render(s["heading"].get<std::string>());
        Renderer local = r;
        local.vars["title"] = r.render(s.value("title", s.value("id", std::string())));  // a title may use {{vars}} too
        std::string h = local.render(style);
        r.missing.insert(local.missing.begin(), local.missing.end());
        return h;
    };

    Built b;
    DescPart pre;
    std::string pre_file = p.page.value("preamble", std::string());
    if (!pre_file.empty()) pre.body = body_of(pre_file);
    b.parts.push_back(pre);
    std::set<std::string> ids;
    for (const auto& s : p.page["sections"]) {
        std::string id = s.value("id", std::string());
        if (!valid_part_id(id)) fail("page.json: section id \"" + id + "\" must be 1-40 characters of a-z, 0-9 and _");
        if (id == "preamble") fail("page.json: the section id preamble is reserved for the text before the first section; rename it");
        if (!ids.insert(id).second) fail("page.json: section " + id + " is listed twice");
        DescPart sec{id, "", heading_of(s, section_style), body_of(s.value("file", section_file_name(id, "")))};
        b.parts.push_back(sec);
        std::set<std::string> subs;
        for (const auto& ss : s.value("subsections", json::array())) {
            std::string sub = ss.value("id", std::string());
            if (!valid_part_id(sub)) fail("page.json: subsection id \"" + id + "." + sub + "\" must be 1-40 characters of a-z, 0-9 and _");
            if (!subs.insert(sub).second) fail("page.json: subsection " + id + "." + sub + " is listed twice");
            b.parts.push_back({id, sub, heading_of(ss, sub_style), body_of(ss.value("file", section_file_name(id, sub)))});
        }
    }
    if (!r.missing.empty()) {
        std::string list;
        for (const auto& m : r.missing) list += (list.empty() ? "" : ", ") + m;
        fail("not filled in: " + list + ". Set them under \"vars\" in page.json (or add the partial files)");
    }
    b.text = normalize_text(join_description(b.parts));

    // A body must not contain a marker of its own, or the page would split differently than it was built.
    std::vector<DescPart> again = split_description(b.text);
    if (again.size() != b.parts.size()) fail("a section's text contains a [url=#nat-...][/url] marker at the start of a line; remove it");
    for (size_t i = 0; i < again.size(); ++i)
        if (again[i].key() != b.parts[i].key()) fail("a section's text contains a marker for " + again[i].key() + "; remove it");
    check_no_html("the built description", b.text, allow_html);
    if (!valid_utf8(b.text)) fail("the built description isn't valid UTF-8; save the section files as UTF-8");
    b.warnings = bbcode_balance_warnings(b.text);
    return b;
}

json parts_summary(const std::vector<DescPart>& parts) {
    json a = json::array();
    for (const auto& p : parts) a.push_back({{"part", p.key()}, {"chars", p.body.size()}});
    return a;
}

// Writes a split page into a project folder: page.json lists the parts, each body goes to its own file.
// A heading that the page.json heading style wouldn't produce is kept as it is ("heading").
void write_parts(Project& p, const std::vector<DescPart>& parts) {
    json sections = json::array();
    for (const auto& part : parts) {
        std::string body = part.body;
        for (size_t at = 0; (at = body.find("{{", at)) != std::string::npos; at += 3) body.insert(at, "\\");  // literal, not a template
        std::string file = section_file_name(part.id, part.sub);
        write_file(p.file(file), body);
        if (part.id.empty()) {
            p.page["preamble"] = file;
            continue;
        }
        json entry = {{"id", part.sub.empty() ? part.id : part.sub}, {"heading", part.heading}, {"file", file}};
        if (part.sub.empty()) {
            sections.push_back(entry);
        } else {
            if (!sections.back().contains("subsections")) sections.back()["subsections"] = json::array();
            sections.back()["subsections"].push_back(entry);
        }
    }
    p.page["sections"] = sections;
}

std::string live_description(const Target& t) { return normalize_text(clean_text(text_of(v3_mod(t), "description"))); }

fs::path snapshot_path(const Project& p) { return p.dir / L".nat" / L"last_pushed.bbcode"; }

json cmd_desc_init(const Target& t, const std::string& root_opt, const std::string& from_file, bool force) {
    Project p;
    p.root = projects_root(root_opt);
    p.dir = project_dir(p.root, t);
    if (fs::exists(p.dir / L"page.json") && !force) fail(p.dir.u8string() + " already has a project (--force replaces it)");
    std::string text = from_file.empty() ? live_description(t) : normalize_text(read_file(fs::path(to_wide(from_file))));
    std::vector<DescPart> parts = split_description(text);
    p.page = {{"mod_id", t.mod_id()}, {"game", t.game}, {"vars", json::object()},
              {"heading", {{"section", "[size=5][b]{{title}}[/b][/size]"}, {"subsection", "[size=4][b]{{title}}[/b][/size]"}}}};
    write_parts(p, parts);
    save_page_json(p);
    if (from_file.empty()) write_file(snapshot_path(p), text + "\n");
    json out = t.header();
    out["project"] = p.dir.u8string();
    out["parts"] = parts_summary(parts);
    if (parts.size() == 1)
        out["note"] = "the page has no [url=#nat-s-...][/url] markers, so all of it is the preamble. Split it into sections in page.json "
                      "or start a marked page with desc-new";
    return out;
}

json cmd_desc_templates(const std::string& root_opt) {
    fs::path dir = projects_root(root_opt) / L"templates";
    json list = json::array();
    std::error_code ec;
    if (fs::is_directory(dir, ec)) {
        for (const auto& e : fs::directory_iterator(dir)) {
            if (!e.is_directory() || e.path().filename() == L"_shared") continue;
            json item = {{"name", e.path().filename().u8string()}};
            fs::path page = e.path() / L"page.json";
            if (fs::exists(page)) {
                json j = json::parse(read_file(page), nullptr, false);
                if (!j.is_discarded()) {
                    item["description"] = j.value("description", std::string());
                    json ids = json::array();
                    for (const auto& s : j.value("sections", json::array())) ids.push_back(s.value("id", std::string()));
                    item["sections"] = ids;
                }
            } else {
                item["problem"] = "no page.json";
            }
            list.push_back(item);
        }
    }
    return {{"templates_folder", dir.u8string()}, {"templates", list}};
}

json cmd_desc_new(const Target& t, const std::string& root_opt, const std::string& name, bool force, bool offline) {
    Project p;
    p.root = projects_root(root_opt);
    p.dir = project_dir(p.root, t);
    fs::path src = p.root / L"templates" / to_wide(name);
    if (!fs::exists(src / L"page.json")) fail("no template " + name + " (" + src.u8string() + "); desc-templates lists them");
    if (fs::exists(p.dir / L"page.json") && !force) fail(p.dir.u8string() + " already has a project (--force replaces it)");
    fs::create_directories(p.dir);
    fs::copy(src, p.dir, fs::copy_options::recursive | fs::copy_options::overwrite_existing);
    p.page = json::parse(read_file(p.dir / L"page.json"), nullptr, false);
    if (p.page.is_discarded()) fail("the template's page.json isn't valid JSON");
    p.page.erase("description");
    p.page["template"] = name;
    p.page["mod_id"] = t.mod_id();
    p.page["game"] = t.game;
    if (!p.page.contains("vars") || !p.page["vars"].is_object()) p.page["vars"] = json::object();
    json filled = json::array();
    if (!offline) {  // what the page already knows about the mod
        json mod = v3_mod(t);
        for (const char* k : {"name", "summary", "version", "author"}) {
            std::string v = text_of(mod, k);
            if (!v.empty() && (!p.page["vars"].contains(k) || p.page["vars"][k].is_null() || p.page["vars"][k] == "")) {
                p.page["vars"][k] = clean_text(v);
                filled.push_back(k);
            }
        }
    }
    save_page_json(p);
    json out = t.header();
    out["project"] = p.dir.u8string();
    out["template"] = name;
    out["vars_from_the_mod_page"] = filled;
    out["next"] = "fill in the section files and \"vars\" in page.json, then desc-build";
    return out;
}

json cmd_desc_build(const Target& t, const std::string& root_opt, const std::string& out_file, bool allow_html) {
    Project p = open_project(root_opt, t);
    Built b = build_description(p, t, allow_html);
    fs::path target = out_file.empty() ? p.dir / L"build" / L"description.bbcode" : fs::path(to_wide(out_file));
    write_file(target, b.text + "\n");
    json out = t.header();
    out["built"] = fs::absolute(target).u8string();
    out["chars"] = b.text.size();
    out["parts"] = parts_summary(b.parts);
    out["round_trip"] = true;
    if (!b.warnings.empty()) out["warnings"] = b.warnings;
    return out;
}

json cmd_desc_set(const Target& t, const std::string& root_opt, const std::string& part, const std::string& file, const std::string& text_opt) {
    if (file.empty() == text_opt.empty()) bad_args("desc-set takes --file <path> or --text <text>");
    Project p = open_project(root_opt, t);
    std::string id = part, sub;
    size_t dot = part.find('.');
    if (dot != std::string::npos) {
        id = part.substr(0, dot);
        sub = part.substr(dot + 1);
    }
    std::string target_file;
    if (part == "preamble") {
        target_file = p.page.value("preamble", std::string("preamble.bbcode"));
        p.page["preamble"] = target_file;
    } else {
        for (const auto& s : p.page["sections"]) {
            if (s.value("id", std::string()) != id) continue;
            if (sub.empty()) {
                target_file = s.value("file", section_file_name(id, ""));
            } else {
                for (const auto& ss : s.value("subsections", json::array()))
                    if (ss.value("id", std::string()) == sub) target_file = ss.value("file", section_file_name(id, sub));
            }
        }
    }
    if (target_file.empty()) {
        std::string ids = "preamble";
        for (const auto& s : p.page["sections"]) {
            ids += ", " + s.value("id", std::string());
            for (const auto& ss : s.value("subsections", json::array())) ids += ", " + s.value("id", std::string()) + "." + ss.value("id", std::string());
        }
        fail("no part " + part + " in page.json; the parts are " + ids);
    }
    std::string text = file.empty() ? text_opt : read_file(fs::path(to_wide(file)));
    if (!valid_utf8(text)) fail("the new text isn't valid UTF-8");
    text = normalize_text(text) + "\n";
    write_file(p.file(target_file), text);
    save_page_json(p);
    json out = t.header();
    out["part"] = part;
    out["file"] = p.file(target_file).u8string();
    out["chars"] = text.size();
    return out;
}

// Which parts differ between two split pages (by key; "added" = only in b, "removed" = only in a).
json compare_parts(const std::vector<DescPart>& a, const std::vector<DescPart>& b) {
    std::map<std::string, const DescPart*> ma, mb;
    for (const auto& p : a) ma[p.key()] = &p;
    for (const auto& p : b) mb[p.key()] = &p;
    json changed = json::array(), added = json::array(), removed = json::array();
    for (const auto& [k, p] : ma) {
        auto it = mb.find(k);
        if (it == mb.end()) removed.push_back(k);
        else if (normalize_text(p->body) != normalize_text(it->second->body) || p->heading != it->second->heading) changed.push_back(k);
    }
    for (const auto& [k, p] : mb)
        if (!ma.count(k)) added.push_back(k);
    return {{"changed", changed}, {"only_on_the_page", added}, {"only_in_the_project", removed}};
}

json cmd_desc_diff(const Target& t, const std::string& root_opt, bool allow_html) {
    Project p = open_project(root_opt, t);
    Built b = build_description(p, t, allow_html);
    std::string live = live_description(t);
    json out = t.header();
    out["same"] = live == b.text;
    out["parts"] = compare_parts(b.parts, split_description(live));
    return out;
}

// "{{" in text taken from the page is literal, not a template expression.
std::string escape_braces(std::string s) {
    for (size_t at = 0; (at = s.find("{{", at)) != std::string::npos; at += 3) s.insert(at, "\\");
    return s;
}

// A folder that doesn't exist yet: <base>, else <base>-2, -3...
fs::path new_folder(const fs::path& base) {
    fs::path p = base;
    for (int n = 2; fs::exists(p); ++n) p = base.wstring() + L"-" + std::to_wstring(n);
    fs::create_directories(p);
    return p;
}

json cmd_desc_pull(const Target& t, const std::string& root_opt, bool write, bool force) {
    Project p = open_project(root_opt, t);
    std::string live = live_description(t);
    std::vector<DescPart> live_parts = split_description(live);
    Built b = build_description(p, t, true);
    json out = t.header();
    json diff = compare_parts(b.parts, live_parts);
    out["parts"] = diff;
    if (!write) {
        out["note"] = "nothing written; --write takes the page's version of every changed part into the project";
        return out;
    }
    // Only the parts that differ are taken. Every other part keeps its file and its page.json entry (title, file name,
    // template expressions) exactly as it is.
    std::set<std::string> take;
    for (const auto& k : diff["changed"]) take.insert(k.get<std::string>());
    for (const auto& k : diff["only_on_the_page"]) take.insert(k.get<std::string>());

    // The project's page.json entry and file of every part.
    std::map<std::string, json> entries;
    std::map<std::string, std::string> files;
    files["preamble"] = p.page.value("preamble", std::string("preamble.bbcode"));
    for (const auto& s : p.page["sections"]) {
        std::string id = s.value("id", std::string());
        json entry = s;
        entry.erase("subsections");
        entries[id] = entry;
        files[id] = s.value("file", section_file_name(id, ""));
        for (const auto& ss : s.value("subsections", json::array())) {
            std::string key = id + "." + ss.value("id", std::string());
            entries[key] = ss;
            files[key] = ss.value("file", section_file_name(id, ss.value("id", std::string())));
        }
    }
    std::map<std::string, const DescPart*> built;
    for (const auto& part : b.parts) built[part.key()] = &part;

    // A part whose file, title or heading has template expressions would lose them; those are listed, not overwritten.
    auto templated = [&](const std::string& key) {
        auto f = files.find(key);
        if (f != files.end() && fs::exists(p.file(f->second)) && read_file(p.file(f->second)).find("{{") != std::string::npos) return true;
        auto e = entries.find(key);
        return e != entries.end() && (e->second.value("title", std::string()).find("{{") != std::string::npos ||
                                      e->second.value("heading", std::string()).find("{{") != std::string::npos);
    };
    json kept = json::array();
    if (!force)
        for (const auto& key : take)
            if (built.count(key) && templated(key)) kept.push_back(key);
    if (!kept.empty()) {
        out["not_written"] = kept;
        fail("these parts changed on the page but their files use template expressions, which taking the page's text would remove: " +
             kept.dump() + ". Copy the change into the file by hand, or use --force to take the page's text anyway");
    }

    std::vector<std::pair<std::string, std::string>> writes;  // file, text
    json sections = json::array();
    for (const auto& part : live_parts) {
        std::string key = part.key();
        if (part.id.empty()) {
            if (take.count(key)) {
                writes.push_back({files[key], escape_braces(part.body)});
                p.page["preamble"] = files[key];
            }
            continue;
        }
        bool known = entries.count(key) > 0;
        json entry = known ? entries[key] : json{{"id", part.sub.empty() ? part.id : part.sub}};
        if (take.count(key)) {
            std::string file = known ? files[key] : section_file_name(part.id, part.sub);
            if (!known) entry["file"] = file;
            if (!known || built[key]->heading != part.heading) entry["heading"] = escape_braces(part.heading);
            writes.push_back({file, escape_braces(part.body)});
        }
        if (part.sub.empty()) {
            sections.push_back(entry);
        } else {
            if (!sections.back().contains("subsections")) sections.back()["subsections"] = json::array();
            sections.back()["subsections"].push_back(entry);
        }
    }
    p.page["sections"] = sections;

    // Everything about to be overwritten is copied first.
    json written = json::array();
    for (const auto& key : take) written.push_back(key);
    out["written"] = written;
    out["dropped_from_page_json"] = diff["only_in_the_project"];
    if (!take.empty() || !diff["only_in_the_project"].empty()) {
        fs::path backup = new_folder(p.dir / L"backups" / to_wide("pull-" + utc_stamp()));
        fs::copy_file(p.dir / L"page.json", backup / L"page.json");
        for (const auto& w : writes)
            if (fs::exists(p.file(w.first))) fs::copy_file(p.file(w.first), backup / to_wide(w.first));
        out["backup"] = fs::absolute(backup).u8string();
        for (const auto& w : writes) write_file(p.file(w.first), w.second);
        save_page_json(p);
    }
    write_file(snapshot_path(p), live + "\n");
    return out;
}

json cmd_desc_push(const Target& t, const std::string& root_opt, bool dry_run, bool force, bool allow_html) {
    Project p = open_project(root_opt, t);
    Built b = build_description(p, t, allow_html);
    fs::path built = p.dir / L"build" / L"description.bbcode";
    write_file(built, b.text + "\n");
    std::string live = live_description(t);
    fs::path snap = snapshot_path(p);
    json out = t.header();
    if (!force) {
        if (!fs::exists(snap)) {
            if (!live.empty() && live != b.text)
                fail("this project has never been pushed or pulled, and the page has text that isn't in it. desc-pull shows the difference; "
                     "--force replaces the page anyway");
        } else if (normalize_text(read_file(snap)) != live) {
            json diff = compare_parts(split_description(normalize_text(read_file(snap))), split_description(live));
            fail("the page was changed on the site since the last push (" + diff.dump() + "). Take those changes with desc-pull --write, "
                 "or use --force to replace them");
        }
    }
    // The snapshot is what the page holds after a push. It is written as soon as the PATCH is accepted, so a failed
    // read-back doesn't leave the project refusing every later push over the tool's own change.
    auto record = [&] { write_file(snap, b.text + "\n"); };
    json result = cmd_set_desc(t, built.u8string(), (p.dir / L"backups").u8string(), dry_run, allow_html, record);
    if (!dry_run) record();
    out["push"] = result;
    out["parts"] = parts_summary(b.parts);
    if (!b.warnings.empty()) out["warnings"] = b.warnings;
    return out;
}

json cmd_desc_split(const std::string& file) {
    std::vector<DescPart> parts = split_description(normalize_text(read_file(fs::path(to_wide(file)))));
    json a = json::array();
    for (const auto& p : parts) a.push_back({{"part", p.key()}, {"heading", p.heading}, {"chars", p.body.size()}});
    return {{"file", file}, {"parts", a}};
}

struct CommandSpec {
    const char* name;
    int positional;                 // arguments after the command
    std::set<std::string> options;  // besides --game, --interval and --list
    bool listable;                  // may run from --list
};

const std::vector<CommandSpec>& command_specs() {
    static const std::set<std::string> paged = {"--limit", "--offset"};
    static const std::vector<CommandSpec> specs = {
        {"settings", 0, {"--projects-root"}, false},
        {"desc-templates", 0, {"--root"}, false},
        {"desc-split", 0, {"--file"}, false},
        {"desc-init", 1, {"--root", "--from-file", "--force"}, false},
        {"desc-new", 1, {"--root", "--template", "--force", "--offline"}, false},
        {"desc-set", 2, {"--root", "--file", "--text"}, false},
        {"desc-build", 1, {"--root", "--out", "--allow-html"}, false},
        {"desc-diff", 1, {"--root", "--allow-html"}, false},
        {"desc-pull", 1, {"--root", "--write", "--force"}, false},
        {"desc-push", 1, {"--root", "--dry-run", "--force", "--allow-html"}, false},
        {"desc", 1, {"--plain"}, true},
        {"changelog", 1, {"--plain"}, true},
        {"files", 1, {}, true},
        {"archived-files", 1, {}, true},
        {"dl-file", 2, {"--dest", "--force", "--skip-existing", "--max-size"}, true},
        {"file-note", 2, {"--plain"}, true},
        {"contents", 2, {}, true},
        {"reqs", 1, paged, true},
        {"mods", 1, {}, true},
        {"search-files", 0, {"--ext", "--mod-range", "--name", "--max-results"}, false},
        {"updated-since", 1, {"--until", "--max-results"}, false},
        {"check-updates", 1, {"--pairs"}, false},
        {"dependents", 1, paged, true},
        {"list-mods", 1, paged, true},
        {"save-desc", 1, {"--dest", "--force"}, true},
        {"set-desc", 1, {"--file", "--backup-dir", "--dry-run", "--allow-html"}, false},
        {"upload-file", 1, {"--file", "--name", "--file-version", "--replaces", "--category", "--note", "--changelog", "--set-mod-version", "--dry-run", "--allow-html"}, false},
    };
    return specs;
}

std::string env_or_registry(const wchar_t* name) {
    wchar_t buf[512];
    DWORD n = GetEnvironmentVariableW(name, buf, 512);
    if (n > 0 && n < 512) return to_utf8(buf);
    DWORD size = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Environment", name, RRF_RT_REG_SZ, nullptr, buf, &size) == ERROR_SUCCESS) return to_utf8(buf);
    return {};
}

// A game's domain, from a domain or a Nexus game number.
std::string resolve_game(const std::string& game, const char* where) {
    if (all_digits(game)) {
        if (game == "1704") return kDefaultGame;
        json g = graphql("query($i:ID!){game(id:$i){domainName}}", {{"i", game}})["game"];
        if (!g.is_object() || !g["domainName"].is_string()) fail(std::string("Nexus Mods has no game number ") + game + " (from " + where + ").");
        return g["domainName"].get<std::string>();
    }
    if (!valid_game(game)) bad_args(std::string("\"") + game + "\" (from " + where + ") isn't a game domain or number");
    return game;
}

long long parse_size(const std::string& s) {
    size_t i = 0;
    while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) ++i;
    if (i == 0 || i > 15) bad_args("--max-size must be a number of bytes, or end in KB, MB or GB");
    long long n = std::stoll(s.substr(0, i));
    std::string unit = lower(s.substr(i));
    if (unit.empty() || unit == "b") return n;
    if (unit == "k" || unit == "kb") return n * 1024;
    if (unit == "m" || unit == "mb") return n * 1024 * 1024;
    if (unit == "g" || unit == "gb") return n * 1024 * 1024 * 1024;
    bad_args("--max-size must be a number of bytes, or end in KB, MB or GB");
}

// One run of one command. positional[0] is the command.
json run_one(const CommandSpec& spec, const std::vector<std::string>& positional, std::map<std::string, std::string>& options, const std::string& game) {
    auto has = [&](const char* k) { return options.count(k) > 0; };
    auto option = [&](const char* k) { return has(k) ? options[k] : std::string(); };
    const std::string& command = positional[0];
    g_run.command = command;
    if (command == "settings" || command == "desc-templates" || command == "desc-split") {
        if (positional.size() != 1) bad_args(command + " takes no mod id");
        if (command == "settings") return cmd_settings(option("--projects-root"));
        if (command == "desc-templates") return cmd_desc_templates(option("--root"));
        if (option("--file").empty()) bad_args("desc-split needs --file <saved page>");
        return cmd_desc_split(option("--file"));
    }
    if (command == "search-files") {
        if (positional.size() != 1) bad_args("search-files takes no mod id; use --mod-range A-B");
        long long lo = 1, hi = 999999;
        std::string range = option("--mod-range");
        if (!range.empty()) {
            size_t dash = range.find('-');
            if (dash == std::string::npos || !all_digits(range.substr(0, dash)) || !all_digits(range.substr(dash + 1)))
                bad_args("--mod-range must look like 1000-2000");
            lo = std::stoll(range.substr(0, dash));
            hi = std::stoll(range.substr(dash + 1));
            if (lo > hi) bad_args("--mod-range must go from the lower id to the higher");
        }
        std::string ext = option("--ext");
        if (!ext.empty() && ext[0] != '.') ext = "." + ext;
        long long max_results = 1000;   // user 2026-12-01: 1,000 by default
        if (has("--max-results")) {
            if (!all_digits(option("--max-results"))) bad_args("--max-results must be a number");
            max_results = std::stoll(option("--max-results"));
            if (max_results < 1 || max_results > 10000) bad_args("--max-results must be 1 to 10,000");  // user 2026-12-01: at most 10,000
        }
        if (ext.empty() && !has("--name")) bad_args("search-files needs --ext or --name");
        return cmd_search_files(game, lower(ext), lo, hi, option("--name"), max_results);
    }
    if (command == "updated-since") {
        if (positional.size() != 2) bad_args("updated-since takes one date: updated-since 2026-10-11");
        long long since = parse_when(positional[1], "the date");
        long long until = has("--until") ? parse_when(option("--until"), "--until") : 0;
        if (until > 0 && until <= since) bad_args("--until must be later than the date");
        long long max_results = 100000;
        if (has("--max-results")) {
            if (!all_digits(option("--max-results"))) bad_args("--max-results must be a number");
            max_results = std::stoll(option("--max-results"));
            if (max_results < 1 || max_results > 1000000) bad_args("--max-results must be 1 to 1,000,000");
        }
        return cmd_updated_since(game, since, until, max_results);
    }
    if (command == "mods") {
        std::vector<long long> ids;
        for (size_t i = 1; i < positional.size(); ++i) {
            std::string token;
            for (char c : positional[i] + ",") {
                if (c != ',') { token += c; continue; }
                if (token.empty()) continue;
                if (!all_digits(token) || token.size() > 12) bad_args("mods: \"" + token + "\" isn't a mod id");
                ids.push_back(std::stoll(token));
                token.clear();
            }
        }
        if (ids.empty()) bad_args("mods needs mod ids (mods 266,12604) or --list <file>");
        return cmd_mods(game, ids, json::array());
    }
    if (command == "check-updates") {
        std::string pairs_file = option("--pairs");
        if (positional.size() > 2) bad_args("check-updates takes one patch mod (<mod> or <mod>:<file>)");
        if (positional.size() == 2 && !pairs_file.empty()) bad_args("check-updates takes a patch mod or --pairs <file>, not both");
        if (positional.size() == 1 && pairs_file.empty()) bad_args("check-updates needs a patch mod (<mod> or <mod>:<file>) or --pairs <file>");
        PatchRef from_reqs;
        std::vector<std::pair<long long, PatchRef>> pairs;
        if (positional.size() == 2) {
            if (!parse_patch_ref(positional[1], from_reqs)) bad_args("the patch must be a mod id, or a mod id and a file number as <mod>:<file>");
        } else {
            for (const auto& [line, tokens] : read_list(pairs_file)) {
                PatchRef patch;
                if (tokens.size() != 2 || !all_digits(tokens[0]) || tokens[0].size() > 12 || !parse_patch_ref(tokens[1], patch))
                    bad_args(pairs_file + " line " + std::to_string(line) + ": expected <source mod> <patch mod>[:<file>]");
                pairs.push_back({std::stoll(tokens[0]), patch});
            }
            if (pairs.empty()) bad_args(pairs_file + " has no pairs");
        }
        return cmd_check_updates(game, pairs, from_reqs);
    }
    bool lists_user = command == "list-mods";
    bool takes_file = spec.positional == 2;
    if (static_cast<int>(positional.size()) != spec.positional + 1)
        bad_item(command + (lists_user ? " needs a user name" : takes_file ? " needs a mod id and a file number" : " needs a mod id"));
    if (!lists_user && !all_digits(positional[1])) bad_item("the mod id must be a number");
    if (takes_file && command != "desc-set" && !all_digits(positional[2])) bad_item("the file number must be a number");
    if ((command == "dl-file" || command == "save-desc") && option("--dest").empty()) bad_args(command + " needs --dest <path>");
    if ((command == "set-desc" || command == "upload-file") && option("--file").empty()) bad_args(command + " needs --file <path>");
    if (command == "upload-file" && (option("--name").empty() || option("--file-version").empty())) bad_args("upload-file needs --name and --file-version");
    if (has("--replaces") && !all_digits(option("--replaces"))) bad_args("--replaces must be a file number");

    Target t{game, lists_user ? std::string("0") : positional[1]};
    std::string limit_text = option("--limit"), offset_text = option("--offset");
    if (!limit_text.empty() && (!all_digits(limit_text) || limit_text.size() > 9)) bad_args("--limit must be a number");
    if (!offset_text.empty() && (!all_digits(offset_text) || offset_text.size() > 9)) bad_args("--offset must be a number");
    if (!offset_text.empty()) t.offset = std::stoi(offset_text);
    if (!limit_text.empty()) t.limit = std::stoi(limit_text);
    if (t.limit < 1 || t.limit > kMaxLimit) bad_args("--limit must be 1 to " + std::to_string(kMaxLimit) + "; use --offset to read further");

    if (command.rfind("desc-", 0) == 0) {
        std::string root = option("--root");
        if (command == "desc-init") return cmd_desc_init(t, root, option("--from-file"), has("--force"));
        if (command == "desc-new") {
            if (option("--template").empty()) bad_args("desc-new needs --template <name>");
            return cmd_desc_new(t, root, option("--template"), has("--force"), has("--offline"));
        }
        if (command == "desc-set") return cmd_desc_set(t, root, positional[2], option("--file"), option("--text"));
        if (command == "desc-build") return cmd_desc_build(t, root, option("--out"), has("--allow-html"));
        if (command == "desc-diff") return cmd_desc_diff(t, root, has("--allow-html"));
        if (command == "desc-pull") return cmd_desc_pull(t, root, has("--write"), has("--force"));
        if (command == "desc-push") return cmd_desc_push(t, root, has("--dry-run"), has("--force"), has("--allow-html"));
    }
    if (command == "desc") return cmd_desc(t, has("--plain"));
    if (command == "changelog") return cmd_changelog(t, has("--plain"));
    if (command == "files") return cmd_files(t, false);
    if (command == "archived-files") return cmd_files(t, true);
    if (command == "dl-file") {
        DownloadOptions o;
        o.dest = option("--dest");
        o.force = has("--force");
        o.skip_existing = has("--skip-existing");
        if (has("--max-size")) o.max_size = parse_size(option("--max-size"));
        return cmd_dl_file(t, positional[2], o);
    }
    if (command == "file-note") return cmd_file_note(t, positional[2], has("--plain"));
    if (command == "contents") return cmd_contents(t, positional[2]);
    if (command == "reqs") return cmd_reqs(t);
    if (command == "dependents") return cmd_dependents(t);
    if (command == "list-mods") return cmd_list_mods(t, positional[1]);
    if (command == "save-desc") return cmd_save_desc(t, option("--dest"), has("--force"));
    if (command == "set-desc") return cmd_set_desc(t, option("--file"), option("--backup-dir"), has("--dry-run"), has("--allow-html"));
    UploadArgs a;
    a.file = option("--file");
    a.name = option("--name");
    a.version = option("--file-version");
    a.category = option("--category");
    a.note = option("--note");
    a.replaces = option("--replaces");
    a.changelog = option("--changelog");
    a.set_mod_version = has("--set-mod-version");
    a.dry_run = has("--dry-run");
    a.allow_html = has("--allow-html");
    return cmd_upload_file(t, a);
}

// The values on each line of a list file: (line number, values). Values are separated by spaces, tabs, commas,
// semicolons or |; quotes are dropped (so a quoted CSV reads too); # starts a comment; empty lines are left out.
std::vector<std::pair<int, std::vector<std::string>>> read_list(const std::string& list_file) {
    std::string text = normalize_text(read_file(to_wide(list_file)));
    std::vector<std::pair<int, std::vector<std::string>>> items;
    int line_no = 0;
    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(start, end - start);
        start = end + 1;
        ++line_no;
        size_t hash = line.find('#');
        if (hash != std::string::npos) line.erase(hash);
        std::vector<std::string> values;
        std::string token;
        for (char c : line + " ") {
            if (c == ' ' || c == '\t' || c == ',' || c == ';' || c == '|' || c == '"') {
                if (!token.empty()) values.push_back(token);
                token.clear();
            } else {
                token += c;
            }
        }
        if (!values.empty()) items.push_back({line_no, values});
        if (end == text.size()) break;
    }
    return items;
}

// mods --list: every id of the file in one batched run (50 per GraphQL call), not one run per line. A value that
// isn't a mod id is listed under "invalid" with its line, and makes the exit code 1; the other ids are still looked up.
int run_mods_list(const std::string& list_file, const std::string& game) {
    std::vector<long long> ids;
    json invalid = json::array();
    for (const auto& [line, values] : read_list(list_file)) {
        for (const auto& v : values) {
            if (all_digits(v) && v.size() <= 12) ids.push_back(std::stoll(v));
            else invalid.push_back({{"line", line}, {"value", v}, {"error", "not a mod id"}});
        }
    }
    if (ids.empty() && invalid.empty()) bad_args(list_file + " has no items");
    g_run.command = "mods";
    json result = ids.empty() ? json{{"game", game}, {"requested", 0}, {"returned", 0}, {"not_found", json::array()}, {"invalid", invalid}, {"mods", json::array()}}
                              : cmd_mods(game, ids, invalid);
    print(result.dump(2, ' ', false, json::error_handler_t::replace) + "\n");
    if (!invalid.empty()) std::fprintf(stderr, "%zu values in %s aren't mod ids; see \"invalid\".\n", invalid.size(), list_file.c_str());
    return invalid.empty() ? 0 : 1;
}

// --list: one run per line, one JSON object per line on stdout.
int run_list(const CommandSpec& spec, const std::string& list_file, std::map<std::string, std::string>& options, const std::string& game) {
    std::vector<std::pair<int, std::vector<std::string>>> items;
    for (auto& [line, values] : read_list(list_file)) {
        std::vector<std::string> args = {spec.name};
        args.insert(args.end(), values.begin(), values.end());
        items.push_back({line, args});
    }
    if (items.empty()) bad_args(list_file + " has no items");

    int failed = 0;
    for (size_t i = 0; i < items.size(); ++i) {
        json row = {{"line", items[i].first}, {"args", json(std::vector<std::string>(items[i].second.begin() + 1, items[i].second.end()))}};
        try {
            row["ok"] = true;
            row["result"] = run_one(spec, items[i].second, options, game);
        } catch (const RateLimited& e) {
            row["ok"] = false;
            row["error"] = e.what();
            row["rate_limited_by"] = e.by;
            row["retry_after"] = e.retry_after;
            print(row.dump(-1, ' ', false, json::error_handler_t::replace) + "\n");
            std::fprintf(stderr, "Stopped at line %d (item %zu of %zu): %s\n", items[i].first, i + 1, items.size(), e.what());
            return 3;
        } catch (const BadItem& e) {  // this line's own arguments (a header line, a missing file number): only it fails
            row["ok"] = false;
            row["error"] = e.what();
            ++failed;
        } catch (const Failure& e) {
            if (e.code == 2) throw;  // a bad option applies to every line
            row["ok"] = false;
            row["error"] = e.what();
            ++failed;
        } catch (const std::exception& e) {
            row["ok"] = false;
            row["error"] = e.what();
            ++failed;
        }
        print(row.dump(-1, ' ', false, json::error_handler_t::replace) + "\n");
        std::fflush(stdout);
    }
    if (failed > 0) std::fprintf(stderr, "%d of %zu items failed; see \"error\" on their lines.\n", failed, items.size());
    return failed > 0 ? 1 : 0;
}

int run(const std::vector<std::string>& args) {
    static const std::set<std::string> with_value = {"--root", "--projects-root", "--from-file", "--template", "--text", "--out","--game", "--dest", "--offset", "--file", "--backup-dir", "--name", "--file-version", "--replaces",
                                                     "--category", "--note", "--changelog", "--list", "--interval", "--max-size", "--per", "--pairs", "--max-results", "--until", "--ext", "--mod-range"};
    static const std::set<std::string> flags = {"--force", "--dry-run", "--allow-html", "--set-mod-version", "--skip-existing", "--verbose",
                                                "--rate", "--rates", "--limits", "--usage", "--plain", "--write", "--offline"};
    std::vector<std::string> positional;
    std::map<std::string, std::string> options;
    bool help = false, limit_flag = false;
    for (size_t i = 0; i < args.size(); ++i) {
        std::string a = args[i];
        // --option=value: the only way to pass a value that starts with "--".
        std::string inline_value;
        bool has_inline = false;
        size_t eq = a.find('=');
        if (a.rfind("--", 0) == 0 && eq != std::string::npos && with_value.count(a.substr(0, eq))) {
            inline_value = a.substr(eq + 1);
            a.erase(eq);
            has_inline = true;
        }
        if (has_inline) {
            // An option's value never comes from the next argument here, so nothing can be swallowed.
            if (inline_value.empty()) bad_args(a + " needs a value, and it was empty");
            options[a] = inline_value;
        } else if (a == "--help" || a == "-h" || a == "help") {
            help = true;
        } else if (a == "--version") {
            print(std::string(kToolName) + " " + kToolVersion + "\n");
            return 0;
        } else if (a == "--limit") {  // a page size after a command, the usage report on its own
            limit_flag = true;
            if (i + 1 < args.size() && all_digits(args[i + 1])) options[a] = args[++i];
        } else if (with_value.count(a)) {
            // A forgotten value must not take the next option (say --dry-run) as the value: that option would be
            // lost and the command would run for real. A value that really starts with -- is written --option=value.
            if (i + 1 >= args.size()) bad_args(a + " needs a value");
            const std::string& value = args[i + 1];
            if (value.rfind("--", 0) == 0)
                bad_args(a + " needs a value, but the next argument is " + value + ". For a value that starts with --, write " + a + "=<value>");
            if (value.empty()) bad_args(a + " needs a value, and it was empty");
            options[a] = args[++i];
        } else if (flags.count(a)) {
            options[a] = "1";
        } else if (a.rfind("--", 0) == 0) {
            bad_args("unknown option " + a);
        } else {
            positional.push_back(a);
        }
    }
    auto has = [&](const char* k) { return options.count(k) > 0; };
    if (has("--interval")) {
        char* end = nullptr;
        double s = std::strtod(options["--interval"].c_str(), &end);
        if (end == options["--interval"].c_str() || *end != '\0' || s < 0 || s > 3600) bad_args("--interval must be a number of seconds from 0 to 3600");
        g_run.gap_ms = static_cast<long long>(s * 1000 + 0.5);
    }
    if (help) {
        print(kUsage);
        if (has("--verbose")) print(help_verbose());
        return 0;
    }

    bool report = has("--rate") || has("--rates") || has("--limits") || has("--usage") || (limit_flag && positional.empty());
    if (report) {
        if (!positional.empty()) bad_args("--usage (--rate, --rates, --limits) runs on its own, without a command");
        long long window = 3600000;
        std::string label = "hour";
        if (has("--per") && !parse_per(options["--per"], window, label)) bad_args("--per takes s, sec, second, m, min, minute, h, hr, hour, d or day");
        print(cmd_usage(has("--verbose"), window, label).dump(2, ' ', false, json::error_handler_t::replace) + "\n");
        return 0;
    }
    if (positional.empty()) {
        print(kUsage);
        return 2;
    }

    const std::string& command = positional[0];
    const auto& specs = command_specs();
    auto spec = std::find_if(specs.begin(), specs.end(), [&](const CommandSpec& c) { return command == c.name; });
    if (spec == specs.end()) bad_args("unknown command " + command);
    for (const auto& kv : options) {
        if (kv.first == "--game" || kv.first == "--interval" || kv.first == "--list") continue;
        if (!spec->options.count(kv.first)) {
            if (kv.first == "--limit" || kv.first == "--offset") bad_args("--limit and --offset only apply to reqs, dependents and list-mods");
            if (kv.first == "--verbose" || kv.first == "--per") bad_args(kv.first + " goes with --help or --usage");
            bad_args(kv.first + " doesn't apply to " + command);
        }
    }

    std::string game_text = has("--game") ? options["--game"] : env_or_registry(L"NEXUS_GAME_ID");
    const char* where = has("--game") ? "--game" : "NEXUS_GAME_ID";
    std::string game = game_text.empty() ? std::string(kDefaultGame) : resolve_game(game_text, where);

    if (has("--list")) {
        if (!spec->listable) {
            static const std::set<std::string> page_changers = {"set-desc", "upload-file", "desc-push"};
            bad_args(command + (page_changers.count(command) ? " changes a mod page, so it" : "") + " doesn't run from --list");
        }
        if (positional.size() > 1) bad_args("with --list, the items come from the file; give only the command");
        if (command == "mods") return run_mods_list(options["--list"], game);
        return run_list(*spec, options["--list"], options, game);
    }
    json result = run_one(*spec, positional, options, game);
    print(result.dump(2, ' ', false, json::error_handler_t::replace) + "\n");
    // check-updates: exit code 4 says a source changed after the patch (updates_found in the JSON says the same).
    if (command == "check-updates" && result.value("updates_found", false)) return 4;
    return 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    _setmode(_fileno(stdout), _O_BINARY);
    SetConsoleOutputCP(CP_UTF8);
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.push_back(to_utf8(argv[i]));
    try {
        return run(args);
    } catch (const RateLimited& e) {
        json j = {{"error", e.what()}, {"rate_limited_by", e.by}, {"retry_after", e.retry_after}};
        print(j.dump(2, ' ', false, json::error_handler_t::replace) + "\n");
        std::fprintf(stderr, "error: %s\n", e.what());
        return e.code;
    } catch (const ReportedFailure& e) {
        print(e.report.dump(2, ' ', false, json::error_handler_t::replace) + "\n");
        std::fprintf(stderr, "error: %s\n", e.what());
        return e.code;
    } catch (const Failure& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return e.code;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}
