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

