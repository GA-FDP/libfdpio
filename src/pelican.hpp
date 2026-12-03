#pragma once
#include <string>
#include <vector>

namespace fdpio {

struct LinkEntry {
    std::string link;
    int prio = 1 << 30;
    int depth = -1;
};

// RFC 8288 Link header as the Pelican director sends it; entries sorted by
// pri. Entries with rel other than "duplicate" are dropped. Malformed -> {}.
std::vector<LinkEntry> parse_link_header(const std::string &value);

// root(s)/xroot(s)://h:p/x -> https://h:p/x; http(s) unchanged;
// pelican:// and anything else -> "".
std::string direct_https_url(const std::string &url);

// Split "scheme://host[:port]/path" -> host:port (default port 443), path.
bool split_url(const std::string &url, std::string &hostport, std::string &path);

// The https(s) URL a data operation on `url` should use. On failure returns
// false and sets err_no / err.
bool resolve(const std::string &url, std::string &out, int &err_no, std::string &err);

void reset_caches();   // tests only

// pthread_atfork hooks for the cache mutex, called from fdpio.cpp's handlers
// in its fixed lock order: prepare locks, parent and child unlock.
void fork_prepare();
void fork_parent();
void fork_child();

}  // namespace fdpio
