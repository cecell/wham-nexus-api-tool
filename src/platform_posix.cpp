// platform.h on Linux (and other POSIX systems): libcurl for requests, OpenSSL's libcrypto for MD5. Both come from
// vcpkg at the manifest's baseline and are linked in statically.
#include <curl/curl.h>
#include <openssl/evp.h>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <memory>
#include <stdexcept>
#include <thread>

#include "platform.h"

namespace plat {

namespace {

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

}  // namespace

// ---------------------------------------------------------------- process

void init_console() {}

std::vector<std::string> utf8_args(int argc, char** argv) {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
    return args;
}

std::string env(const char* name) {
    const char* v = std::getenv(name);
    return v ? std::string(v) : std::string();
}

std::string user_env(const char* name) { return env(name); }

fs::path exe_path() {
    std::error_code ec;
    fs::path p = fs::read_symlink("/proc/self/exe", ec);
    return ec ? fs::path() : p;
}

fs::path user_data_dir() {
    std::string xdg = env("XDG_DATA_HOME");
    if (!xdg.empty() && xdg.front() == '/') return fs::u8path(xdg);
    std::string home = env("HOME");
    if (!home.empty()) return fs::u8path(home) / ".local" / "share";
    return {};
}

const char* program_file_name() { return "nexus-api-tool"; }

// ---------------------------------------------------------------- time

long long now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::tm utc(std::time_t t) {
    std::tm out{};
    gmtime_r(&t, &out);
    return out;
}

std::time_t from_utc(std::tm tm) { return timegm(&tm); }

void sleep_ms(long long ms) {
    if (ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

// ---------------------------------------------------------------- files

FILE* open_file(const fs::path& p, const char* mode) { return std::fopen(p.c_str(), mode); }

bool replace_file(const fs::path& from, const fs::path& to) { return std::rename(from.c_str(), to.c_str()) == 0; }

long long append_file(const fs::path& p, const std::string& data) {
    int fd = ::open(p.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    size_t done = 0;
    while (done < data.size()) {
        ssize_t n = ::write(fd, data.data() + done, data.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        done += static_cast<size_t>(n);
    }
    struct stat st {};
    long long size = ::fstat(fd, &st) == 0 ? static_cast<long long>(st.st_size) : -1;
    ::close(fd);
    return size;
}

FileLock::~FileLock() {
    if (fd_ >= 0) ::close(fd_);  // closing the file releases the lock
}

bool FileLock::try_lock(const fs::path& p) {
    int fd = ::open(p.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        ::close(fd);
        return false;
    }
    fd_ = fd;
    return true;
}

// ---------------------------------------------------------------- hashing

std::array<unsigned char, 16> md5(const std::string& data) {
    std::array<unsigned char, 16> hash{};
    unsigned int size = 0;
    if (EVP_Digest(data.data(), data.size(), hash.data(), &size, EVP_md5(), nullptr) != 1 || size != hash.size())
        throw std::runtime_error("could not hash the file");
    return hash;
}

// ---------------------------------------------------------------- HTTP

namespace {

// The certificate store: OpenSSL looks in /etc/ssl (Debian, Ubuntu, Arch, SteamOS). Other systems keep their bundle
// elsewhere, so the first of these that exists is named explicitly. SSL_CERT_FILE and CURL_CA_BUNDLE override it.
std::string ca_bundle() {
    for (const char* v : {"CURL_CA_BUNDLE", "SSL_CERT_FILE"}) {
        std::string s = env(v);
        if (!s.empty()) return s;
    }
    for (const char* f : {"/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt", "/etc/ssl/ca-bundle.pem",
                          "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem", "/etc/ssl/cert.pem"}) {
        std::error_code ec;
        if (fs::exists(f, ec)) return f;
    }
    return {};
}

std::string host_of(const std::string& url) {
    size_t start = url.find("://");
    start = start == std::string::npos ? 0 : start + 3;
    size_t end = url.find_first_of(":/?#", start);
    return url.substr(start, end == std::string::npos ? std::string::npos : end - start);
}

// What a curl error means, in words (the same wording as the Windows build where the cause is the same).
std::string connection_problem(CURLcode code, const std::string& host, const char* detail) {
    switch (code) {
        case CURLE_COULDNT_RESOLVE_HOST: return "could not find " + host + ". Is the computer online?";
        case CURLE_COULDNT_CONNECT: return "could not connect to " + host + ". Is the computer online, or is a firewall blocking nexus-api-tool?";
        case CURLE_OPERATION_TIMEDOUT: return host + " took too long to answer (the request timed out). Try again in a few minutes.";
        case CURLE_RECV_ERROR:
        case CURLE_SEND_ERROR:
        case CURLE_GOT_NOTHING:
        case CURLE_PARTIAL_FILE: return "the connection to " + host + " was cut off. Try again in a few minutes.";
        case CURLE_SSL_CONNECT_ERROR:
        case CURLE_PEER_FAILED_VERIFICATION:
        case CURLE_SSL_CACERT_BADFILE:
        case CURLE_SSL_CERTPROBLEM:
            return "the secure connection to " + host + " failed (certificate or TLS problem" + (detail && *detail ? std::string(": ") + detail : "") +
                   "). If your system keeps its certificates somewhere unusual, set SSL_CERT_FILE to the bundle.";
        default:
            return "the request to " + host + " failed (curl error " + std::to_string(static_cast<int>(code)) + ": " +
                   (detail && *detail ? detail : curl_easy_strerror(code)) + ").";
    }
}

struct Transfer {
    CURL* curl = nullptr;
    HttpReply* reply = nullptr;
    const std::function<void(int, const char*, size_t)>* on_body = nullptr;
    std::exception_ptr error;  // an exception from on_body, rethrown once curl has stopped
};

size_t on_header(char* data, size_t size, size_t count, void* user) {
    auto* t = static_cast<Transfer*>(user);
    std::string line(data, size * count);
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
    if (line.rfind("HTTP/", 0) == 0) {
        t->reply->headers.clear();  // a new response (after a redirect or a 100 Continue): its headers replace the old ones
    } else {
        size_t colon = line.find(':');
        if (colon != std::string::npos) {
            std::string value = line.substr(colon + 1);
            while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.erase(0, 1);
            t->reply->headers.emplace_back(lower(line.substr(0, colon)), value);
        }
    }
    return size * count;
}

size_t on_data(char* data, size_t size, size_t count, void* user) {
    auto* t = static_cast<Transfer*>(user);
    long status = 0;
    curl_easy_getinfo(t->curl, CURLINFO_RESPONSE_CODE, &status);
    t->reply->status = static_cast<int>(status);
    try {
        (*t->on_body)(t->reply->status, data, size * count);
    } catch (...) {
        t->error = std::current_exception();
        return 0;  // stops the transfer; the exception goes on after curl returns
    }
    return size * count;
}

struct CurlGlobal {
    CurlGlobal() { curl_global_init(CURL_GLOBAL_DEFAULT); }
    ~CurlGlobal() { curl_global_cleanup(); }
};

}  // namespace

HttpReply http(const std::string& method, const std::string& url, const std::vector<std::string>& headers,
               const std::string& body, const std::string& user_agent,
               const std::function<void(int, const char*, size_t)>& on_body) {
    static CurlGlobal global;
    HttpReply result;
    std::unique_ptr<CURL, void (*)(CURL*)> curl(curl_easy_init(), curl_easy_cleanup);
    if (!curl) {
        result.error = "could not start libcurl";
        return result;
    }
    struct curl_slist* list = nullptr;
    for (const auto& h : headers) list = curl_slist_append(list, h.c_str());
    // No "Expect: 100-continue" on large bodies: WinHTTP doesn't send it, and the upload storage needn't handle it.
    list = curl_slist_append(list, "Expect:");
    std::unique_ptr<curl_slist, void (*)(curl_slist*)> header_list(list, curl_slist_free_all);

    Transfer t;
    t.curl = curl.get();
    t.reply = &result;
    t.on_body = &on_body;
    char detail[CURL_ERROR_SIZE] = {};
    CURL* c = curl.get();
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, method.c_str());
    if (method == "HEAD") curl_easy_setopt(c, CURLOPT_NOBODY, 1L);
    if (!body.empty() || method == "POST" || method == "PUT" || method == "PATCH") {
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, body.data());
        curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(body.size()));
    }
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, list);
    curl_easy_setopt(c, CURLOPT_USERAGENT, user_agent.c_str());
    curl_easy_setopt(c, CURLOPT_ERRORBUFFER, detail);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    // The same limits as the Windows build: 30 s to connect, and a transfer that stalls for 120 s is given up.
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 30L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 120L);
    // WinHTTP doesn't follow redirects for other hosts either; the tool reads the answer it gets.
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 0L);
    std::string ca = ca_bundle();
    if (!ca.empty()) curl_easy_setopt(c, CURLOPT_CAINFO, ca.c_str());
    curl_easy_setopt(c, CURLOPT_HEADERFUNCTION, on_header);
    curl_easy_setopt(c, CURLOPT_HEADERDATA, &t);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, on_data);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &t);

    CURLcode code = curl_easy_perform(c);
    if (t.error) std::rethrow_exception(t.error);
    long status = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    result.status = static_cast<int>(status);
    if (code != CURLE_OK) result.error = connection_problem(code, host_of(url), detail);
    return result;
}

}  // namespace plat
