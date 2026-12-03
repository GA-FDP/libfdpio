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
