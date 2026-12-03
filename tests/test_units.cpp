#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include "davxml.hpp"
#include "pelican.hpp"

using namespace fdpio;

TEST_CASE("Link header: single duplicate entry") {
    auto v = parse_link_header(
        "<https://o.example:8443/fdp-d3d>; rel=\"duplicate\"; pri=1; depth=1");
    REQUIRE(v.size() == 1);
    CHECK(v[0].link == "https://o.example:8443/fdp-d3d");
    CHECK(v[0].prio == 1);
    CHECK(v[0].depth == 1);
}

TEST_CASE("Link header: sorted by pri, non-duplicate dropped") {
    auto v = parse_link_header(
        "<https://b/x>; rel=\"duplicate\"; pri=2; depth=1, "
        "<https://n/x>; rel=\"next\"; pri=0, "
        "<https://a/x>; rel=\"duplicate\"; pri=1; depth=1");
    REQUIRE(v.size() == 2);
    CHECK(v[0].link == "https://a/x");
    CHECK(v[1].link == "https://b/x");
}

TEST_CASE("Link header: malformed gives nothing") {
    CHECK(parse_link_header("").empty());
    CHECK(parse_link_header("<https://a/x; pri=1").empty());
    CHECK(parse_link_header("https://a/x; pri=1").empty());
}

TEST_CASE("split_url") {
    std::string hp, p;
    REQUIRE(split_url("pelican://osg-htc.org:443/fdp-d3d/a/b", hp, p));
    CHECK(hp == "osg-htc.org:443");
    CHECK(p == "/fdp-d3d/a/b");
    REQUIRE(split_url("pelican://osg-htc.org/fdp-d3d", hp, p));
    CHECK(hp == "osg-htc.org:443");
    CHECK_FALSE(split_url("pelican://", hp, p));
}

TEST_CASE("direct_https_url") {
    CHECK(direct_https_url("root://o:8443/fdp-d3d/x") == "https://o:8443/fdp-d3d/x");
    CHECK(direct_https_url("roots://o:8443/x") == "https://o:8443/x");
    CHECK(direct_https_url("xroot://o:8443/x") == "https://o:8443/x");
    CHECK(direct_https_url("https://o/x") == "https://o/x");
    CHECK(direct_https_url("http://o/x") == "http://o/x");
    CHECK(direct_https_url("pelican://o/x") == "");
}

static const char *kListing =
    "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
    "<D:multistatus xmlns:D=\"DAV:\" xmlns:lp1=\"DAV:\">"
    "<D:response><D:href>/ns/dir/</D:href><D:propstat><D:prop>"
    "<lp1:resourcetype><D:collection/></lp1:resourcetype>"
    "<lp1:getlastmodified>Tue, 01 Dec 2026 10:00:00 GMT</lp1:getlastmodified>"
    "</D:prop></D:propstat></D:response>"
    "<D:response><D:href>/ns/dir/a.bin</D:href><D:propstat><D:prop>"
    "<lp1:resourcetype/><lp1:getcontentlength>5</lp1:getcontentlength>"
    "<lp1:getlastmodified>Tue, 01 Dec 2026 10:00:01 GMT</lp1:getlastmodified>"
    "</D:prop></D:propstat></D:response>"
    "<D:response><D:href>https://o:8443/ns/dir/odd%3Aname.bin</D:href><D:propstat><D:prop>"
    "<lp1:resourcetype/><lp1:getcontentlength>12</lp1:getcontentlength>"
    "</D:prop></D:propstat></D:response>"
    "</D:multistatus>";

TEST_CASE("parse_multistatus") {
    std::vector<DavEntry> v;
    REQUIRE(parse_multistatus(kListing, v));
    REQUIRE(v.size() == 3);
    CHECK(v[0].is_dir);
    CHECK(v[0].mtime == 1796119200);   // 2026-12-01T10:00:00Z
    CHECK_FALSE(v[1].is_dir);
    CHECK(v[1].size == 5);
    CHECK(v[2].size == 12);
}

TEST_CASE("parse_multistatus rejects garbage") {
    std::vector<DavEntry> v;
    CHECK_FALSE(parse_multistatus("not xml", v));
    CHECK_FALSE(parse_multistatus("<a/>", v));
}

TEST_CASE("href helpers") {
    CHECK(last_segment("/ns/dir/") == "dir");
    CHECK(last_segment("https://o:8443/ns/dir/odd%3Aname.bin") == "odd:name.bin");
    CHECK(href_path("https://o:8443/ns/dir/") == "/ns/dir");
    CHECK(href_path("/ns/dir/a.bin") == "/ns/dir/a.bin");
    CHECK(href_path("https://o:8443/ns/dir/?authz=x") == "/ns/dir");
    CHECK(href_path("https://o:8443/ns/dir?x=1#f") == "/ns/dir");
    CHECK(last_segment("https://o:8443/ns/dir/a.bin?x=1") == "a.bin");
    CHECK(percent_decode("json_indexes_2026-06-23_15%3A20%3A51") ==
          "json_indexes_2026-06-23_15:20:51");
}

// Verbatim shapes recorded from the real origin (docs/protocol-notes.md):
// namespaces declared per D:response, lp1:iscollection (repeated), lp1:executable,
// directories with a getcontentlength, unencoded ':' in hrefs.
static const char *kRealFile =
    "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
    "<D:multistatus xmlns:D=\"DAV:\" xmlns:ns1=\"http://apache.org/dav/props/\" xmlns:ns0=\"DAV:\">\n"
    "<D:response xmlns:lp1=\"DAV:\" xmlns:lp2=\"http://apache.org/dav/props/\" xmlns:lp3=\"LCGDM:\">\n"
    "<D:href>/fdp-d3d/archives/ptdata/ptdata3/16592x/165920.MAG</D:href>\n"
    "<D:propstat>\n<D:prop>\n"
    "<lp1:getcontentlength>323076096</lp1:getcontentlength>\n"
    "<lp1:getlastmodified>Wed, 02 Mar 2016 18:35:48 GMT</lp1:getlastmodified>\n"
    "<lp1:resourcetype/>\n"
    "<lp1:iscollection>0</lp1:iscollection>\n"
    "<lp1:executable>F</lp1:executable>\n"
    "</D:prop>\n<D:status>HTTP/1.1 200 OK</D:status>\n</D:propstat>\n"
    "</D:response>\n</D:multistatus>\n";

static const char *kRealDir =
    "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
    "<D:multistatus xmlns:D=\"DAV:\" xmlns:ns1=\"http://apache.org/dav/props/\" xmlns:ns0=\"DAV:\">\n"
    "<D:response xmlns:lp1=\"DAV:\" xmlns:lp2=\"http://apache.org/dav/props/\" xmlns:lp3=\"LCGDM:\">\n"
    "<D:href>/fdp-d3d/archives/index/json</D:href>\n"
    "<D:propstat>\n<D:prop>\n"
    "<lp1:getcontentlength>6</lp1:getcontentlength>\n"
    "<lp1:getlastmodified>Tue, 23 Jun 2026 23:36:30 GMT</lp1:getlastmodified>\n"
    "<lp1:resourcetype><D:collection/></lp1:resourcetype>\n"
    "<lp1:iscollection>1</lp1:iscollection>\n"
    "<lp1:executable>T</lp1:executable>\n"
    "<lp1:iscollection>1</lp1:iscollection>\n"
    "</D:prop>\n<D:status>HTTP/1.1 200 OK</D:status>\n</D:propstat>\n"
    "</D:response>\n"
    "<D:response xmlns:lp1=\"DAV:\" xmlns:lp2=\"http://apache.org/dav/props/\" xmlns:lp3=\"LCGDM:\">\n"
    "<D:href>/fdp-d3d/archives/index/json/json_indexes_2026-06-23_15:20:51</D:href>\n"
    "<D:propstat>\n<D:prop>\n"
    "<lp1:getcontentlength>783</lp1:getcontentlength>\n"
    "<lp1:getlastmodified>Tue, 23 Jun 2026 23:36:30 GMT</lp1:getlastmodified>\n"
    "<lp1:resourcetype><D:collection/></lp1:resourcetype>\n"
    "<lp1:iscollection>1</lp1:iscollection>\n"
    "<lp1:executable>T</lp1:executable>\n"
    "<lp1:iscollection>1</lp1:iscollection>\n"
    "</D:prop>\n<D:status>HTTP/1.1 200 OK</D:status>\n</D:propstat>\n"
    "</D:response>\n"
    "<D:response xmlns:lp1=\"DAV:\" xmlns:lp2=\"http://apache.org/dav/props/\" xmlns:lp3=\"LCGDM:\">\n"
    "<D:href>/fdp-d3d/archives/index/json/json_indexes_2026-06-11_07:56:01</D:href>\n"
    "<D:propstat>\n<D:prop>\n"
    "<lp1:getcontentlength>279</lp1:getcontentlength>\n"
    "<lp1:getlastmodified>Thu, 11 Jun 2026 14:56:14 GMT</lp1:getlastmodified>\n"
    "<lp1:resourcetype><D:collection/></lp1:resourcetype>\n"
    "<lp1:iscollection>1</lp1:iscollection>\n"
    "<lp1:executable>T</lp1:executable>\n"
    "<lp1:iscollection>1</lp1:iscollection>\n"
    "</D:prop>\n<D:status>HTTP/1.1 200 OK</D:status>\n</D:propstat>\n"
    "</D:response>\n</D:multistatus>\n";

TEST_CASE("parse_multistatus: real depth-0 file body") {
    std::vector<DavEntry> v;
    REQUIRE(parse_multistatus(kRealFile, v));
    REQUIRE(v.size() == 1);
    CHECK_FALSE(v[0].is_dir);
    CHECK(v[0].size == 323076096);
    CHECK(v[0].mtime == 1456943748);   // 2016-03-02T18:35:48Z
    CHECK(href_path(v[0].href) == "/fdp-d3d/archives/ptdata/ptdata3/16592x/165920.MAG");
    CHECK(last_segment(v[0].href) == "165920.MAG");
}

TEST_CASE("parse_multistatus: real depth-1 json-index listing") {
    std::vector<DavEntry> v;
    REQUIRE(parse_multistatus(kRealDir, v));
    REQUIRE(v.size() == 3);
    CHECK(v[0].is_dir);
    CHECK(v[0].mtime != 0);
    CHECK(href_path(v[0].href) == "/fdp-d3d/archives/index/json");
    CHECK(v[1].is_dir);
    CHECK(v[1].mtime != 0);
    CHECK(last_segment(v[1].href) == "json_indexes_2026-06-23_15:20:51");
    CHECK(v[2].is_dir);
    CHECK(last_segment(v[2].href) == "json_indexes_2026-06-11_07:56:01");
    // children are distinguishable from the self entry by path
    CHECK(href_path(v[1].href) != href_path(v[0].href));
}

#include <cstdlib>
#include "http.hpp"

TEST_CASE("token_allowed: https anywhere; plain http only to loopback in test mode") {
    unsetenv("FDPIO_DISCOVERY_SCHEME");
    CHECK(token_allowed("https://origin.example:8443/x"));
    CHECK_FALSE(token_allowed("http://127.0.0.1:8000/x"));
    CHECK_FALSE(token_allowed("http://localhost/x"));
    CHECK_FALSE(token_allowed("http://[::1]/x"));
    CHECK_FALSE(token_allowed("http://evil.example/x"));
    setenv("FDPIO_DISCOVERY_SCHEME", "http", 1);
    CHECK(token_allowed("http://127.0.0.1:8000/x"));
    CHECK(token_allowed("http://localhost/x"));
    CHECK(token_allowed("http://[::1]:8000/x"));
    CHECK_FALSE(token_allowed("http://127.0.0.1.evil.example/x"));
    CHECK_FALSE(token_allowed("http://localhost.evil.example/x"));
    CHECK_FALSE(token_allowed("http://evil.example/x"));
    CHECK_FALSE(token_allowed("ftp://127.0.0.1/x"));
    CHECK_FALSE(token_allowed("not a url"));
    unsetenv("FDPIO_DISCOVERY_SCHEME");
}

TEST_CASE("token_allowed: a URL with userinfo never gets the token") {
    setenv("FDPIO_DISCOVERY_SCHEME", "http", 1);
    CHECK_FALSE(token_allowed("http://localhost:80@evil.example/x"));
    CHECK_FALSE(token_allowed("http://127.0.0.1@evil.example/x"));
    CHECK_FALSE(token_allowed("http://u:p@127.0.0.1/x"));
    CHECK_FALSE(token_allowed("https://user@origin.example/x"));
    CHECK_FALSE(token_allowed("https://user:pw@origin.example/x"));
    CHECK_FALSE(token_allowed("https://:pw@origin.example/x"));
    unsetenv("FDPIO_DISCOVERY_SCHEME");
}

#include <cstdio>
#include <string>
#include <unistd.h>
#include "fdpio.h"

TEST_CASE("token file: surrounding whitespace and CRLF are trimmed") {
    char path[] = "/tmp/fdpio_token_XXXXXX";
    int fd = mkstemp(path);
    REQUIRE(fd >= 0);
    const char body[] = "  tok123\t \r\nsecond line\n";
    REQUIRE(write(fd, body, sizeof body - 1) == static_cast<ssize_t>(sizeof body - 1));
    close(fd);
    unsetenv("BEARER_TOKEN");
    setenv("BEARER_TOKEN_FILE", path, 1);
    REQUIRE(fdpio_init() == 0);
    const char *tok = std::getenv("BEARER_TOKEN");
    REQUIRE(tok != nullptr);
    CHECK(std::string(tok) == "tok123");
    unlink(path);
    unsetenv("BEARER_TOKEN_FILE");
    unsetenv("BEARER_TOKEN");
}

TEST_CASE("origin cache: the same Link twice is one entry") {
    reset_caches();
    LinkEntry e;
    e.link = "https://o.example:8443/fdp-d3d/a/b.bin"; e.prio = 1; e.depth = 2;
    remember_origin("osg-htc.org:443", e);
    remember_origin("osg-htc.org:443", e);
    CHECK(origin_cache_size() == 1);
    e.link = "https://p.example:8443/fdp-d3d/c.bin"; e.depth = 1;   // same prefix, new origin
    remember_origin("osg-htc.org:443", e);
    CHECK(origin_cache_size() == 1);
    reset_caches();
}
