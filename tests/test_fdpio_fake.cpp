#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <string>
#include <fcntl.h>
#include "fdpio.h"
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

#include <curl/curl.h>

TEST_CASE("http: only http and https, also on redirects") {
    setenv("FDPIO_RETRIES", "1", 1);
    HttpRequest a; a.url = "file:///etc/hostname";
    auto ra = perform(a);
    CHECK(ra.status == 0);
    CHECK(ra.curl_code == CURLE_UNSUPPORTED_PROTOCOL);
    HttpRequest b; b.url = origin("/redirect-ftp");
    auto rb = perform(b);
    CHECK(rb.status == 0);
    CHECK(rb.curl_code == CURLE_UNSUPPORTED_PROTOCOL);
    unsetenv("FDPIO_RETRIES");
}

#include <chrono>
#include <thread>
#include <regex>

static long stat_of(const char *key) {
    HttpRequest r; r.url = "http://" + fed() + "/stats";
    auto s = perform(r).body;
    std::smatch m;
    std::regex_search(s, m, std::regex(std::string("\"") + key + "\": (\\d+)"));
    return std::stol(m[1]);
}

TEST_CASE("http: a server ignoring Range is cut off once the sink is full") {
    for (long long first : {0LL, 1000LL}) {
        long done = stat_of("norange_done");
        unsigned char buf[10];
        HttpRequest r; r.url = origin("/norange.bin");
        r.range_first = first; r.range_last = first + 9;
        r.sink = reinterpret_cast<char *>(buf); r.sink_cap = sizeof buf;
        auto resp = perform(r);
        CHECK(resp.status == 200);
        CHECK(resp.curl_code == 0);
        REQUIRE(resp.sink_len == 10);
        bool ok = true;
        for (int i = 0; i < 10; ++i) ok &= buf[i] == ((first + i) * 7 + 3) % 251;
        CHECK(ok);
        for (int i = 0; i < 100 && stat_of("norange_done") == done; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        REQUIRE(stat_of("norange_done") == done + 1);
        CHECK(stat_of("norange_sent") < 64L * 1024 * 1024);   // of ~256 MiB
    }
}

TEST_CASE("http: an error body never reaches the caller's sink") {
    char buf[64];
    std::memset(buf, 'X', sizeof buf);
    HttpRequest r; r.url = origin("/html404");
    r.range_first = 0; r.range_last = sizeof buf - 1;
    r.sink = buf; r.sink_cap = sizeof buf;
    auto resp = perform(r);
    CHECK(resp.status == 404);
    CHECK(errno_for(resp) == ENOENT);
    CHECK(resp.sink_len == 0);
    CHECK(std::string(buf, sizeof buf) == std::string(sizeof buf, 'X'));
    CHECK_FALSE(resp.body.empty());              // kept for diagnostics...
    CHECK(resp.body.size() <= 4096);             // ...but only the start of it
    CHECK(resp.body.rfind("<html>", 0) == 0);
}

TEST_CASE("http: 429/502/503/504 are retried, other 4xx are not") {
    setenv("FDPIO_RETRIES", "2", 1);
    for (const char *code : {"429", "502", "503", "504"}) {
        HttpRequest r; r.url = origin(std::string("/flaky/") + code + "/retry");
        auto resp = perform(r);
        CHECK_MESSAGE(resp.status == 200, code);
        CHECK(resp.body == "ok");
    }
    for (const char *code : {"400", "404", "409"}) {
        HttpRequest r; r.url = origin(std::string("/flaky/") + code + "/once");
        CHECK_MESSAGE(perform(r).status == std::stol(code), code);
    }
    unsetenv("FDPIO_RETRIES");
}

TEST_CASE("http: surrounding whitespace in BEARER_TOKEN is ignored") {
    setenv("BEARER_TOKEN", "  testtoken\r\n", 1);
    HttpRequest r; r.method = "HEAD"; r.url = origin("/ns/secure/s.txt");
    CHECK(perform(r).status == 200);
    setenv("BEARER_TOKEN", "testtoken", 1);
}

#include "pelican.hpp"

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

TEST_CASE("resolve: the token never reaches the director or the resolved URL") {
    reset_caches();
    std::string out, err; int e = 0;
    REQUIRE(resolve("pelican://" + fed() + "/ns/small.txt", out, e, err));
    CHECK(out == "http://" + fed() + "/ns/small.txt");
    CHECK(out.find("authz") == std::string::npos);
}

TEST_CASE("resolve: a transport error through a cached origin sends the next open to the director") {
    reset_caches();
    setenv("FDPIO_RETRIES", "1", 1);
    int before = director_hits();
    std::string url = "pelican://" + fed() + "/deadns/x.bin";
    CHECK(fdpio_open(url.c_str(), O_RDONLY) == -1);
    CHECK(errno == ECONNREFUSED);
    CHECK(fdpio_open(url.c_str(), O_RDONLY) == -1);
    CHECK(director_hits() == before + 2);   // the dead origin was not reused from the cache
    unsetenv("FDPIO_RETRIES");
}

TEST_CASE("resolve: forget_origin drops the cached entry") {
    reset_caches();
    std::string out, err; int e = 0;
    REQUIRE(resolve("pelican://" + fed() + "/ns/small.txt", out, e, err));
    CHECK(origin_cache_size() == 1);
    forget_origin("http://" + fed() + "/nsx/other");     // not under the cached base
    CHECK(origin_cache_size() == 1);
    forget_origin(out);
    CHECK(origin_cache_size() == 0);
    int before = director_hits();
    REQUIRE(resolve("pelican://" + fed() + "/ns/small.txt", out, e, err));
    CHECK(director_hits() == before + 1);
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

#include <fcntl.h>
#include <vector>
#include "fdpio.h"

static std::string purl(const char *p) { return "pelican://" + fed() + p; }

TEST_CASE("fdpio: open/read/close a pelican URL") {
    int fd = fdpio_open(purl("/ns/small.txt").c_str(), O_RDONLY);
    REQUIRE(fd >= (1 << 20));
    char buf[64];
    ssize_t n = fdpio_read(fd, buf, sizeof buf);
    CHECK(n == 14);
    CHECK(std::string(buf, 14) == "hello pelican\n");
    CHECK(fdpio_read(fd, buf, sizeof buf) == 0);   // EOF is 0, not -1
    CHECK(fdpio_close(fd) == 0);
}

TEST_CASE("fdpio: chunked read of big.bin matches the generator") {
    int fd = fdpio_open(purl("/ns/big.bin").c_str(), O_RDONLY);
    REQUIRE(fd >= 0);
    std::vector<unsigned char> all;
    unsigned char buf[100000];
    ssize_t n;
    while ((n = fdpio_read(fd, buf, sizeof buf)) > 0) all.insert(all.end(), buf, buf + n);
    CHECK(n == 0);
    REQUIRE(all.size() == 3u * 1024 * 1024);
    bool ok = true;
    for (size_t i = 0; i < all.size(); ++i) ok &= all[i] == (i * 7 + 3) % 251;
    CHECK(ok);
    fdpio_close(fd);
}

TEST_CASE("fdpio: lseek SET/CUR/END") {
    int fd = fdpio_open(purl("/ns/big.bin").c_str(), O_RDONLY);
    CHECK(fdpio_lseek(fd, 1000, SEEK_SET) == 1000);
    unsigned char b[3];
    REQUIRE(fdpio_read(fd, b, 3) == 3);
    CHECK(b[0] == (1000 * 7 + 3) % 251);
    CHECK(fdpio_lseek(fd, 0, SEEK_CUR) == 1003);
    CHECK(fdpio_lseek(fd, -10, SEEK_END) == 3 * 1024 * 1024 - 10);
    CHECK(fdpio_read(fd, b, 3) == 3);
    CHECK(fdpio_lseek(fd, 100, SEEK_END) == 3 * 1024 * 1024 + 100);
    CHECK(fdpio_read(fd, b, 3) == 0);
    fdpio_close(fd);
}

TEST_CASE("fdpio: errors") {
    CHECK(fdpio_open(purl("/ns/missing").c_str(), O_RDONLY) == -1);
    CHECK(errno == ENOENT);
    CHECK(fdpio_open(purl("/ns/small.txt").c_str(), O_WRONLY | O_CREAT, 0644) == -1);
    CHECK(errno == ENOTSUP);
    setenv("BEARER_TOKEN", "wrong", 1);
    CHECK(fdpio_open(purl("/ns/secure/s.txt").c_str(), O_RDONLY) == -1);
    CHECK(errno == EACCES);
    setenv("BEARER_TOKEN", "testtoken", 1);
    CHECK(fdpio_open(purl("/ns/secure/s.txt").c_str(), O_RDONLY) >= 0);
}

TEST_CASE("fdpio: FDPIO_MIN_READ serves small reads from one request") {
    setenv("FDPIO_MIN_READ", "65536", 1);
    int fd = fdpio_open(purl("/ns/big.bin").c_str(), O_RDONLY);
    unsigned char b[16];
    int before = 0;
    { HttpRequest r; r.url = "http://" + fed() + "/stats";
      auto s = perform(r).body; std::smatch m;
      std::regex_search(s, m, std::regex("\"origin\": (\\d+)")); before = std::stoi(m[1]); }
    for (int i = 0; i < 100; ++i) REQUIRE(fdpio_read(fd, b, 16) == 16);
    { HttpRequest r; r.url = "http://" + fed() + "/stats";
      auto s = perform(r).body; std::smatch m;
      std::regex_search(s, m, std::regex("\"origin\": (\\d+)"));
      CHECK(std::stoi(m[1]) == before + 1); }
    CHECK(b[15] == ((99 * 16 + 15) * 7 + 3) % 251);
    fdpio_close(fd);
    unsetenv("FDPIO_MIN_READ");
}

static int origin_requests() {
    HttpRequest r; r.url = "http://" + fed() + "/stats";
    auto s = perform(r).body; std::smatch m;
    std::regex_search(s, m, std::regex("\"origin\": (\\d+)"));
    return std::stoi(m[1]);
}

TEST_CASE("fdpio: sequential reads grow the read-ahead; a seek resets it") {
    int fd = fdpio_open(purl("/ns/big.bin").c_str(), O_RDONLY);
    REQUIRE(fd >= 0);
    std::vector<unsigned char> buf(64 * 1024);
    int before = origin_requests();
    size_t total = 0;
    bool ok = true;
    ssize_t n;
    while ((n = fdpio_read(fd, buf.data(), buf.size())) > 0) {
        for (ssize_t i = 0; i < n; ++i) ok &= buf[i] == ((total + i) * 7 + 3) % 251;
        total += n;
    }
    CHECK(ok);
    CHECK(total == 3u * 1024 * 1024);
    // 48 reads of 64 KiB; doubling from 64 KiB needs 7 requests, not 48.
    CHECK(origin_requests() - before <= 8);
    fdpio_close(fd);

    // Scattered small reads after seeks: one request each, correct bytes.
    fd = fdpio_open(purl("/ns/big.bin").c_str(), O_RDONLY);
    REQUIRE(fd >= 0);
    before = origin_requests();
    for (int k = 0; k < 10; ++k) {
        off_t at = 1000 + k * 300000;
        REQUIRE(fdpio_lseek(fd, at, SEEK_SET) == at);
        unsigned char b[16];
        REQUIRE(fdpio_read(fd, b, 16) == 16);
        CHECK(b[0] == (at * 7 + 3) % 251);
    }
    CHECK(origin_requests() - before == 10);
    fdpio_close(fd);
}

#include <climits>
#include <cstdint>

TEST_CASE("fdpio: huge nbyte or offsets do not wrap") {
    setenv("FDPIO_MIN_READ", "65536", 1);
    int fd = fdpio_open(purl("/ns/big.bin").c_str(), O_RDONLY);
    REQUIRE(fd >= 0);
    std::vector<unsigned char> buf(3 * 1024 * 1024);
    REQUIRE(fdpio_read(fd, buf.data(), 16) == 16);       // fills the read-ahead buffer
    // pos + SIZE_MAX wraps below the buffer's end; this must not be served
    // from it. It reads to EOF instead (reads clamp at the file size).
    CHECK(fdpio_read(fd, buf.data(), SIZE_MAX) == 3 * 1024 * 1024 - 16);
    CHECK(buf[0] == (16 * 7 + 3) % 251);
    unsetenv("FDPIO_MIN_READ");

    CHECK(fdpio_lseek(fd, LLONG_MAX, SEEK_SET) == LLONG_MAX);
    CHECK(fdpio_read(fd, buf.data(), 16) == 0);
    CHECK(fdpio_lseek(fd, 1, SEEK_CUR) == -1);
    CHECK(errno == EINVAL);
    CHECK(fdpio_lseek(fd, LLONG_MAX, SEEK_END) == -1);
    CHECK(errno == EINVAL);
    fdpio_close(fd);
}

#include <sys/stat.h>

TEST_CASE("fdpio_stat: file and directory") {
    struct stat st;
    REQUIRE(fdpio_stat(purl("/ns/big.bin").c_str(), &st) == 0);
    CHECK(st.st_size == 3 * 1024 * 1024);
    CHECK(S_ISREG(st.st_mode));
    CHECK(st.st_mtime > 0);
    REQUIRE(fdpio_stat(purl("/ns/dir/").c_str(), &st) == 0);
    CHECK(S_ISDIR(st.st_mode));
    CHECK(fdpio_stat(purl("/ns/missing").c_str(), &st) == -1);
    CHECK(errno == ENOENT);
}

#include <set>

static int collect(const char *name, int is_dir, void *ctx) {
    static_cast<std::set<std::pair<std::string, int>> *>(ctx)->insert({name, is_dir});
    return 0;
}

TEST_CASE("fdpio_listdir: entries, decoded names, no self entry") {
    std::set<std::pair<std::string, int>> got;
    REQUIRE(fdpio_listdir(purl("/ns/dir/").c_str(), collect, &got) == 0);
    std::set<std::pair<std::string, int>> want = {
        {"a.bin", 0}, {"b.bin", 0}, {"odd:name.bin", 0}, {"sub", 1}};
    CHECK(got == want);
    got.clear();
    REQUIRE(fdpio_listdir(purl("/ns/dir").c_str(), collect, &got) == 0);   // no trailing slash
    CHECK(got == want);
}

TEST_CASE("fdpio_listdir: early stop and errors") {
    int calls = 0;
    auto stop = [](const char *, int, void *c) -> int { return ++*static_cast<int *>(c) == 2 ? 7 : 0; };
    CHECK(fdpio_listdir(purl("/ns/dir/").c_str(), stop, &calls) == 7);
    CHECK(calls == 2);
    std::set<std::pair<std::string, int>> got;
    CHECK(fdpio_listdir(purl("/ns/missing/").c_str(), collect, &got) == -1);
    CHECK(errno == ENOENT);
}

TEST_CASE("fdpio_listdir: a query on the URL does not hide the self entry") {
    std::set<std::pair<std::string, int>> got;
    std::string url = "http://" + fed() + "/ns/dir?x=1";
    REQUIRE(fdpio_listdir(url.c_str(), collect, &got) == 0);
    std::set<std::pair<std::string, int>> want = {
        {"a.bin", 0}, {"b.bin", 0}, {"odd:name.bin", 0}, {"sub", 1}};
    CHECK(got == want);
}
