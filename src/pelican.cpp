#include "pelican.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>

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

}  // namespace fdpio
