#include "http.hpp"

#include <curl/curl.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

namespace fdpio {

namespace {

std::atomic<unsigned> g_generation{0};
std::once_flag g_global_once;

struct ThreadHandle {
    CURL *h = nullptr;
    unsigned gen = 0;
};
thread_local ThreadHandle t_handle;

CURL *thread_handle() {
    std::call_once(g_global_once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
    unsigned gen = g_generation.load(std::memory_order_acquire);
    if (t_handle.h && t_handle.gen != gen) {
        // Inherited across fork(): its pooled connections share sockets and TLS
        // state with the parent. curl_easy_cleanup would shut them down
        // gracefully, writing into the parent's streams, so abandon it.
        t_handle.h = nullptr;
    }
    if (!t_handle.h) {
        t_handle.h = curl_easy_init();
        t_handle.gen = gen;
    } else {
        curl_easy_reset(t_handle.h);   // keeps the connection pool
    }
    return t_handle.h;
}

long env_long(const char *name, long dflt) {
    const char *v = std::getenv(name);
    if (!v || !*v) return dflt;
    char *end = nullptr;
    long x = std::strtol(v, &end, 10);
    return (end && *end == '\0') ? x : dflt;
}

const char *ca_file() {
    for (const char *n : {"FDPIO_CA_FILE", "X509_CERT_FILE", "SSL_CERT_FILE"}) {
        const char *v = std::getenv(n);
        if (v && *v) return v;
    }
    return nullptr;
}

std::string lower(std::string s) {
    for (auto &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

struct Ctx {
    HttpResponse *resp;
    CURL *h;
    char *sink;
    size_t cap;
    long long range_first;
    long long skip = -1;   // bytes to drop if the server ignored Range
};

size_t on_header(char *p, size_t sz, size_t n, void *u) {
    auto *c = static_cast<Ctx *>(u);
    size_t len = sz * n;
    std::string line(p, len);
    if (line.rfind("HTTP/", 0) == 0) {
        c->resp->headers.clear();   // keep only the final response's headers
        return len;
    }
    size_t colon = line.find(':');
    if (colon != std::string::npos)
        c->resp->headers.emplace(lower(trim(line.substr(0, colon))), trim(line.substr(colon + 1)));
    return len;
}

size_t on_body(char *p, size_t sz, size_t n, void *u) {
    auto *c = static_cast<Ctx *>(u);
    size_t len = sz * n;
    if (!c->sink) {
        c->resp->body.append(p, len);
        return len;
    }
    if (c->skip < 0) {
        long code = 0;
        curl_easy_getinfo(c->h, CURLINFO_RESPONSE_CODE, &code);
        c->skip = (code == 200 && c->range_first > 0) ? c->range_first : 0;
    }
    size_t off = 0;
    if (c->skip > 0) {
        size_t s = std::min<size_t>(len, static_cast<size_t>(c->skip));
        c->skip -= static_cast<long long>(s);
        off = s;
    }
    size_t room = c->cap - c->resp->sink_len;
    size_t k = std::min(len - off, room);
    std::memcpy(c->sink + c->resp->sink_len, p + off, k);
    c->resp->sink_len += k;
    return len;
}

bool transient(const HttpResponse &r) {
    switch (r.curl_code) {
        case CURLE_COULDNT_CONNECT: case CURLE_OPERATION_TIMEDOUT: case CURLE_RECV_ERROR:
        case CURLE_SEND_ERROR: case CURLE_GOT_NOTHING: case CURLE_PARTIAL_FILE:
            return true;
        default: break;
    }
    return r.status == 502 || r.status == 503 || r.status == 504;
}

HttpResponse perform_once(const HttpRequest &req) {
    HttpResponse resp;
    CURL *h = thread_handle();
    char errbuf[CURL_ERROR_SIZE] = {0};
    Ctx ctx{&resp, h, req.sink, req.sink_cap, req.range_first};

    curl_easy_setopt(h, CURLOPT_URL, req.url.c_str());
    // No file://, ftp:// and the like, neither asked for nor via a redirect.
    curl_easy_setopt(h, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(h, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(h, CURLOPT_USERAGENT, "libfdpio/3");
    curl_easy_setopt(h, CURLOPT_ERRORBUFFER, errbuf);
    curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, req.follow_redirects ? 1L : 0L);
    curl_easy_setopt(h, CURLOPT_MAXREDIRS, 10L);
    curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, env_long("FDPIO_CONNECT_TIMEOUT", 30));
    curl_easy_setopt(h, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(h, CURLOPT_LOW_SPEED_TIME, env_long("FDPIO_STALL_TIMEOUT", 60));
    if (const char *ca = ca_file()) curl_easy_setopt(h, CURLOPT_CAINFO, ca);
    curl_easy_setopt(h, CURLOPT_HEADERFUNCTION, on_header);
    curl_easy_setopt(h, CURLOPT_HEADERDATA, &ctx);
    curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, on_body);
    curl_easy_setopt(h, CURLOPT_WRITEDATA, &ctx);

    if (req.method == "HEAD") {
        curl_easy_setopt(h, CURLOPT_NOBODY, 1L);
    } else if (req.method != "GET") {
        curl_easy_setopt(h, CURLOPT_CUSTOMREQUEST, req.method.c_str());
    }
    if (!req.body.empty()) {
        curl_easy_setopt(h, CURLOPT_POSTFIELDS, req.body.data());
        curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE, static_cast<long>(req.body.size()));
    }

    struct curl_slist *hdrs = nullptr;
    std::string auth;
    const char *tok = std::getenv("BEARER_TOKEN");
    if (req.send_token && tok && *tok && token_allowed(req.url)) {
        auth = std::string("Authorization: Bearer ") + tok;
        hdrs = curl_slist_append(hdrs, auth.c_str());
    }
    for (const auto &line : req.headers) hdrs = curl_slist_append(hdrs, line.c_str());
    curl_easy_setopt(h, CURLOPT_HTTPHEADER, hdrs);
    std::string range;
    if (req.range_first >= 0) {
        range = std::to_string(req.range_first) + "-" + std::to_string(req.range_last);
        curl_easy_setopt(h, CURLOPT_RANGE, range.c_str());
    }

    CURLcode rc = curl_easy_perform(h);
    curl_easy_setopt(h, CURLOPT_HTTPHEADER, nullptr);
    curl_slist_free_all(hdrs);
    resp.curl_code = rc;
    if (rc == CURLE_OK) {
        curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &resp.status);
    } else {
        resp.error = errbuf[0] ? errbuf : curl_easy_strerror(rc);
    }
    return resp;
}

}  // namespace

namespace {
// Test mode: tests/with_fake_pelican.sh serves plain http on 127.0.0.1 and sets
// FDPIO_DISCOVERY_SCHEME=http. Only then may a plaintext loopback host see the token.
bool test_mode() {
    const char *v = std::getenv("FDPIO_DISCOVERY_SCHEME");
    return v && std::strcmp(v, "http") == 0;
}

bool url_part(CURLU *u, CURLUPart part, std::string &out) {
    char *s = nullptr;
    if (curl_url_get(u, part, &s, 0) != CURLUE_OK || !s) return false;
    out = s;
    curl_free(s);
    return true;
}
}  // namespace

bool token_allowed(const std::string &url) {
    CURLU *u = curl_url();
    if (!u) return false;
    bool ok = false;
    std::string scheme, host, ignored;
    if (curl_url_set(u, CURLUPART_URL, url.c_str(), 0) == CURLUE_OK &&
        // Userinfo is how "http://localhost:80@evil.example/" fools a prefix check.
        !url_part(u, CURLUPART_USER, ignored) && !url_part(u, CURLUPART_PASSWORD, ignored) &&
        !url_part(u, CURLUPART_OPTIONS, ignored) &&
        url_part(u, CURLUPART_SCHEME, scheme) && url_part(u, CURLUPART_HOST, host)) {
        if (scheme == "https") {
            ok = true;
        } else if (scheme == "http" && test_mode()) {
            ok = host == "127.0.0.1" || host == "localhost" || host == "[::1]" || host == "::1";
        }
    }
    curl_url_cleanup(u);
    return ok;
}

std::string HttpResponse::header(const std::string &lower_name) const {
    auto it = headers.find(lower_name);
    return it == headers.end() ? std::string() : it->second;
}

HttpResponse perform(const HttpRequest &req) {
    long attempts = std::max(1L, env_long("FDPIO_RETRIES", 3));
    HttpResponse r;
    for (long i = 0; i < attempts; ++i) {
        r = perform_once(req);
        if (!transient(r) || i + 1 == attempts) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(500L << i));
    }
    return r;
}

int errno_for(const HttpResponse &r) {
    if (r.status == 0) {
        switch (r.curl_code) {
            case CURLE_COULDNT_CONNECT: return ECONNREFUSED;
            case CURLE_COULDNT_RESOLVE_HOST: return EHOSTUNREACH;
            case CURLE_OPERATION_TIMEDOUT: return ETIMEDOUT;
            case CURLE_RECV_ERROR: case CURLE_SEND_ERROR: case CURLE_GOT_NOTHING: return ECONNRESET;
            default: return EIO;
        }
    }
    switch (r.status) {
        case 404: case 410: return ENOENT;
        case 401: case 403: return EACCES;
        case 405: case 501: return ENOTSUP;
        case 408: case 504: return ETIMEDOUT;
        default: return EIO;
    }
}

std::string describe(const HttpResponse &r, const std::string &full_url) {
    std::string url = full_url.substr(0, full_url.find('?'));   // a query may carry authz=<token>
    if (r.status == 0) return "transport error: " + r.error + " (" + url + ")";
    return "HTTP " + std::to_string(r.status) + " (" + url + ")";
}

void on_fork_child() { g_generation.fetch_add(1, std::memory_order_acq_rel); }

}  // namespace fdpio
