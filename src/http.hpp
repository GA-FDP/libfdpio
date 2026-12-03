#pragma once
#include <cstddef>
#include <map>
#include <string>
#include <vector>

namespace fdpio {

struct HttpRequest {
    std::string method = "GET";          // GET, HEAD or PROPFIND
    std::string url;
    std::vector<std::string> headers;    // extra "Name: value" lines
    bool follow_redirects = true;
    long long range_first = -1;          // inclusive byte range; -1 = none
    long long range_last = -1;
    char *sink = nullptr;                // if set, the body is copied here...
    size_t sink_cap = 0;                 // ...up to this many bytes
    std::string body;                    // request body (PROPFIND)
    bool send_token = true;              // false for the director: it echoes the token into Location
};

struct HttpResponse {
    long status = 0;                     // HTTP status; 0 = no response
    int curl_code = 0;                   // CURLcode
    std::string error;                   // human-readable, never contains the token
    std::multimap<std::string, std::string> headers;  // lower-case names, final response only
    std::string body;                    // when no sink was given
    size_t sink_len = 0;                 // bytes copied into the sink
    std::string header(const std::string &lower_name) const;
};

HttpResponse perform(const HttpRequest &req);   // retries transient failures
int errno_for(const HttpResponse &r);           // ENOENT, EACCES, ETIMEDOUT, ...
std::string describe(const HttpResponse &r, const std::string &url);
void on_fork_child();                           // invalidates inherited handles

// Whether a bearer token may be sent to `url`: https to any host; plain http
// only to 127.0.0.1, localhost or ::1 in test mode (FDPIO_DISCOVERY_SCHEME=http,
// as tests/with_fake_pelican.sh sets). Never to a URL carrying userinfo.
bool token_allowed(const std::string &url);

}  // namespace fdpio
