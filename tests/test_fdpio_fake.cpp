#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <cerrno>
#include <cstdlib>
#include <string>
#include "http.hpp"

using namespace fdpio;

static std::string fed() { return std::getenv("FDPIO_TEST_FED"); }
static std::string origin(const std::string &p) { return "http://" + fed() + p; }

TEST_CASE("http: range GET into a sink") {
    char buf[5];
    HttpRequest r;
    r.url = origin("/ns/small.txt");
    r.range_first = 0; r.range_last = 4;
    r.sink = buf; r.sink_cap = sizeof buf;
    auto resp = perform(r);
    CHECK(resp.status == 206);
    REQUIRE(resp.sink_len == 5);
    CHECK(std::string(buf, 5) == "hello");
}

TEST_CASE("http: HEAD gives the length") {
    HttpRequest r; r.method = "HEAD"; r.url = origin("/ns/big.bin");
    auto resp = perform(r);
    CHECK(resp.status == 200);
    CHECK(resp.header("content-length") == "3145728");
}

TEST_CASE("http: status to errno") {
    HttpRequest r; r.method = "HEAD"; r.url = origin("/ns/missing");
    auto a = perform(r);
    CHECK(a.status == 404);
    CHECK(errno_for(a) == ENOENT);
    r.url = origin("/ns/secure/s.txt");
    setenv("BEARER_TOKEN", "wrong", 1);
    auto b = perform(r);
    CHECK(b.status == 403);
    CHECK(errno_for(b) == EACCES);
    setenv("BEARER_TOKEN", "testtoken", 1);
}

TEST_CASE("http: connection refused maps to ECONNREFUSED, no response") {
    setenv("FDPIO_RETRIES", "1", 1);
    HttpRequest r; r.method = "HEAD"; r.url = "http://127.0.0.1:1/x";
    auto resp = perform(r);
    CHECK(resp.status == 0);
    CHECK(errno_for(resp) == ECONNREFUSED);
    unsetenv("FDPIO_RETRIES");
}

TEST_CASE("http: no redirect following when asked") {
    HttpRequest r; r.method = "HEAD"; r.follow_redirects = false;
    r.url = "http://" + fed() + "/director/api/v1.0/director/origin/ns/small.txt";
    auto resp = perform(r);
    CHECK(resp.status == 307);
    CHECK_FALSE(resp.header("location").empty());
    CHECK_FALSE(resp.header("link").empty());
}

#include "pelican.hpp"
#include <regex>

static int director_hits() {
    HttpRequest r; r.url = "http://" + fed() + "/stats";
    auto s = perform(r).body;
    std::smatch m;
    std::regex_search(s, m, std::regex("\"director\": (\\d+)"));
    return std::stoi(m[1]);
}

TEST_CASE("resolve: pelican URL goes to the origin, then hits the cache") {
    reset_caches();
    std::string out, err; int e = 0;
    int before = director_hits();
    // Deep path first: the cached prefix must be the namespace (/ns), not the
    // first `depth` components (/ns/dir), or the second lookup misses.
    REQUIRE(resolve("pelican://" + fed() + "/ns/dir/a.bin", out, e, err));
    CHECK(out == "http://" + fed() + "/ns/dir/a.bin");
    REQUIRE(resolve("pelican://" + fed() + "/ns/small.txt", out, e, err));
    CHECK(out == "http://" + fed() + "/ns/small.txt");
    CHECK(director_hits() == before + 1);   // second path served from the Link prefix
}

TEST_CASE("resolve: unknown namespace is ENOENT") {
    reset_caches();
    std::string out, err; int e = 0;
    CHECK_FALSE(resolve("pelican://" + fed() + "/nope/x", out, e, err));
    CHECK(e == ENOENT);
}

TEST_CASE("resolve: root:// and https:// bypass the director") {
    std::string out, err; int e = 0;
    REQUIRE(resolve("root://o.example:8443/x", out, e, err));
    CHECK(out == "https://o.example:8443/x");
}
