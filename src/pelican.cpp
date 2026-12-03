#include "pelican.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <map>
#include <mutex>

#include "http.hpp"

namespace fdpio {

namespace {
std::string trim(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

bool starts_with(const std::string &s, const char *p) { return s.rfind(p, 0) == 0; }
}  // namespace

std::vector<LinkEntry> parse_link_header(const std::string &value) {
    std::vector<LinkEntry> out;
    size_t i = 0;
    while (i < value.size()) {
        while (i < value.size() && (value[i] == ' ' || value[i] == ',')) ++i;
        if (i >= value.size()) break;
        if (value[i] != '<') return {};
        size_t close = value.find('>', i);
        if (close == std::string::npos) return {};
        LinkEntry e;
        e.link = value.substr(i + 1, close - i - 1);
        bool keep = true;
        i = close + 1;
        // parameters up to the next ',' that is outside quotes
        while (i < value.size() && value[i] != ',') {
            if (value[i] == ';' || value[i] == ' ') { ++i; continue; }
            size_t eq = value.find('=', i);
            if (eq == std::string::npos) return {};
            std::string key = trim(value.substr(i, eq - i));
            size_t v = eq + 1;
            std::string val;
            if (v < value.size() && value[v] == '"') {
                size_t endq = value.find('"', v + 1);
                if (endq == std::string::npos) return {};
                val = value.substr(v + 1, endq - v - 1);
                i = endq + 1;
                if (key == "rel" && val != "duplicate") keep = false;
            } else {
                size_t end = value.find_first_of(";,", v);
                if (end == std::string::npos) end = value.size();
                val = trim(value.substr(v, end - v));
                i = end;
                try {
                    if (key == "pri") e.prio = std::stoi(val);
                    if (key == "depth") e.depth = std::stoi(val);
                } catch (...) { return {}; }
            }
        }
        if (keep) out.push_back(std::move(e));
    }
    std::stable_sort(out.begin(), out.end(),
                     [](const LinkEntry &a, const LinkEntry &b) { return a.prio < b.prio; });
    return out;
}

bool split_url(const std::string &url, std::string &hostport, std::string &path) {
    size_t s = url.find("://");
    if (s == std::string::npos) return false;
    size_t h = s + 3;
    size_t slash = url.find('/', h);
    std::string host = url.substr(h, slash == std::string::npos ? std::string::npos : slash - h);
    if (host.empty()) return false;
    if (host.find(':') == std::string::npos) host += ":443";
    hostport = host;
    path = slash == std::string::npos ? "/" : url.substr(slash);
    return true;
}

std::string direct_https_url(const std::string &url) {
    if (starts_with(url, "http://") || starts_with(url, "https://")) return url;
    for (const char *p : {"roots://", "root://", "xroots://", "xroot://"}) {
        if (starts_with(url, p)) return "https://" + url.substr(std::string(p).size());
    }
    return "";
}


namespace {

std::mutex g_mu;
std::map<std::string, std::string> g_director;               // fed host:port -> director URL
std::map<std::string, std::vector<std::pair<std::string, std::string>>> g_origins;
                                                             // fed -> [(path prefix, base URL)]

std::string discovery_scheme() {
    const char *v = std::getenv("FDPIO_DISCOVERY_SCHEME");   // tests only
    return (v && *v) ? v : "https";
}

// Minimal extraction of "director_endpoint": "<url>" from the discovery JSON.
std::string json_string_field(const std::string &json, const std::string &key) {
    size_t k = json.find("\"" + key + "\"");
    if (k == std::string::npos) return "";
    size_t colon = json.find(':', k);
    size_t q1 = json.find('"', colon + 1);
    size_t q2 = json.find('"', q1 + 1);
    if (colon == std::string::npos || q1 == std::string::npos || q2 == std::string::npos) return "";
    return json.substr(q1 + 1, q2 - q1 - 1);
}

bool director_for(const std::string &fed, std::string &out, int &err_no, std::string &err) {
    {
        std::lock_guard<std::mutex> lk(g_mu);
        auto it = g_director.find(fed);
        if (it != g_director.end()) { out = it->second; return true; }
    }
    HttpRequest r;
    r.send_token = false;
    r.url = discovery_scheme() + "://" + fed + "/.well-known/pelican-configuration";
    auto resp = perform(r);
    std::string d = resp.status == 200 ? json_string_field(resp.body, "director_endpoint") : "";
    if (d.empty()) {
        err_no = resp.status ? EIO : errno_for(resp);
        err = "federation discovery failed: " + describe(resp, r.url);
        return false;
    }
    while (!d.empty() && d.back() == '/') d.pop_back();
    std::lock_guard<std::mutex> lk(g_mu);
    g_director[fed] = d;
    out = d;
    return true;
}

// Longest cached prefix of `path`, matched at a path-component boundary.
bool cached_origin(const std::string &fed, const std::string &path, std::string &out) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_origins.find(fed);
    if (it == g_origins.end()) return false;
    size_t best = 0;
    for (const auto &pb : it->second) {
        const auto &pre = pb.first;
        bool match = path.compare(0, pre.size(), pre) == 0 &&
                     (path.size() == pre.size() || path[pre.size()] == '/');
        if (match && pre.size() >= best) {
            best = pre.size();
            out = pb.second + path.substr(pre.size());
        }
    }
    return best > 0;
}

}  // namespace

void remember_origin(const std::string &fed, const LinkEntry &e) {
    std::string hp, lpath;
    if (e.depth <= 0 || !split_url(e.link, hp, lpath)) return;
    // `depth` counts the link path's components below the namespace
    // (docs/protocol-notes.md); dropping that many from the end leaves the
    // namespace prefix, e.g. /fdp-d3d.
    std::string prefix = lpath;
    while (!prefix.empty() && prefix.back() == '/') prefix.pop_back();
    for (int d = 0; d < e.depth; ++d) {
        size_t pos = prefix.rfind('/');
        if (pos == std::string::npos || pos == 0) return;
        prefix.erase(pos);
    }
    std::string scheme = e.link.substr(0, e.link.find("://"));
    std::string base = scheme + "://" + e.link.substr(scheme.size() + 3, e.link.find('/', scheme.size() + 3) - scheme.size() - 3) + prefix;
    std::lock_guard<std::mutex> lk(g_mu);
    auto &entries = g_origins[fed];
    for (auto &pb : entries) {
        if (pb.first == prefix) { pb.second = base; return; }   // one entry per prefix
    }
    entries.emplace_back(prefix, base);
}

void forget_origin(const std::string &url) {
    std::lock_guard<std::mutex> lk(g_mu);
    for (auto &f : g_origins) {
        auto &v = f.second;
        v.erase(std::remove_if(v.begin(), v.end(), [&](const std::pair<std::string, std::string> &pb) {
                    const std::string &b = pb.second;
                    return url.compare(0, b.size(), b) == 0 &&
                           (url.size() == b.size() || url[b.size()] == '/' || url[b.size()] == '?');
                }), v.end());
    }
}

size_t origin_cache_size() {
    std::lock_guard<std::mutex> lk(g_mu);
    size_t n = 0;
    for (const auto &f : g_origins) n += f.second.size();
    return n;
}

bool resolve(const std::string &url, std::string &out, int &err_no, std::string &err) {
    std::string direct = direct_https_url(url);
    if (!direct.empty()) { out = direct; return true; }
    if (url.rfind("pelican://", 0) != 0) { err_no = EINVAL; err = "unsupported URL: " + url; return false; }

    std::string fed, path;
    if (!split_url(url, fed, path)) { err_no = EINVAL; err = "invalid URL: " + url; return false; }
    if (cached_origin(fed, path, out)) return true;

    std::string director;
    if (!director_for(fed, director, err_no, err)) return false;
    HttpRequest r;
    r.send_token = false;
    r.method = "HEAD";
    r.follow_redirects = false;
    r.url = director + "/api/v1.0/director/origin" + path;
    auto resp = perform(r);
    if (resp.status == 405) {   // director without HEAD (see docs/protocol-notes.md)
        r.method = "GET";
        resp = perform(r);
    }
    std::string loc = resp.header("location");
    loc = loc.substr(0, loc.find('?'));   // never keep an authz= query
    if (resp.status < 300 || resp.status >= 400 || loc.empty()) {
        err_no = errno_for(resp);
        if (err_no == EIO && resp.status == 404) err_no = ENOENT;
        err = "director: " + describe(resp, r.url);
        return false;
    }
    auto links = parse_link_header(resp.header("link"));
    if (!links.empty()) remember_origin(fed, links.front());
    out = loc;
    return true;
}

void reset_caches() {
    std::lock_guard<std::mutex> lk(g_mu);
    g_director.clear();
    g_origins.clear();
}

void fork_prepare() { g_mu.lock(); }
void fork_parent() { g_mu.unlock(); }
void fork_child() { g_mu.unlock(); }

}  // namespace fdpio
