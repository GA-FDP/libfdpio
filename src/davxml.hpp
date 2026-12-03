#pragma once
#include <ctime>
#include <string>
#include <vector>

namespace fdpio {

struct DavEntry {
    std::string href;          // as sent, percent-encoded
    bool is_dir = false;
    long long size = -1;
    time_t mtime = 0;
};

extern const char *const kPropfindBody;

bool parse_multistatus(const std::string &xml, std::vector<DavEntry> &out);
std::string percent_decode(const std::string &s);
// Last path segment of an href, percent-decoded, trailing '/' ignored.
std::string last_segment(const std::string &href);
// Path part of an href (absolute URL or absolute path), percent-decoded,
// without a ?query, #fragment or trailing '/'.
std::string href_path(const std::string &href);

}  // namespace fdpio
