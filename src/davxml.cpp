#include "davxml.hpp"

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <tinyxml2.h>

namespace fdpio {

const char *const kPropfindBody =
    "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
    "<D:propfind xmlns:D=\"DAV:\"><D:prop><D:resourcetype/>"
    "<D:getcontentlength/><D:getlastmodified/></D:prop></D:propfind>";

namespace {
// Element name without its namespace prefix. The origin declares the DAV:
// namespace under varying prefixes (D:, lp1:), so match on the local name.
const char *local(const char *name) {
    const char *c = std::strrchr(name, ':');
    return c ? c + 1 : name;
}

const tinyxml2::XMLElement *child(const tinyxml2::XMLElement *e, const char *name) {
    for (auto *c = e ? e->FirstChildElement() : nullptr; c; c = c->NextSiblingElement())
        if (std::strcmp(local(c->Name()), name) == 0) return c;
    return nullptr;
}

time_t parse_http_date(const char *s) {
    struct tm tm{};
    if (!s || !strptime(s, "%a, %d %b %Y %H:%M:%S", &tm)) return 0;
    return timegm(&tm);
}
}  // namespace

bool parse_multistatus(const std::string &xml, std::vector<DavEntry> &out) {
    tinyxml2::XMLDocument doc;
    if (doc.Parse(xml.data(), xml.size()) != tinyxml2::XML_SUCCESS) return false;
    auto *root = doc.RootElement();
    if (!root || std::strcmp(local(root->Name()), "multistatus") != 0) return false;
    out.clear();
    for (auto *r = root->FirstChildElement(); r; r = r->NextSiblingElement()) {
        if (std::strcmp(local(r->Name()), "response") != 0) continue;
        DavEntry e;
        if (auto *h = child(r, "href"); h && h->GetText()) e.href = h->GetText();
        for (auto *ps = r->FirstChildElement(); ps; ps = ps->NextSiblingElement()) {
            if (std::strcmp(local(ps->Name()), "propstat") != 0) continue;
            auto *prop = child(ps, "prop");
            if (auto *rt = child(prop, "resourcetype"); rt && child(rt, "collection"))
                e.is_dir = true;
            if (auto *cl = child(prop, "getcontentlength"); cl && cl->GetText())
                e.size = std::atoll(cl->GetText());
            if (auto *lm = child(prop, "getlastmodified"); lm && lm->GetText())
                e.mtime = parse_http_date(lm->GetText());
        }
        out.push_back(std::move(e));
    }
    return true;
}

std::string percent_decode(const std::string &s) {
    std::string o;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && std::isxdigit((unsigned char)s[i + 1]) &&
            std::isxdigit((unsigned char)s[i + 2])) {
            o.push_back(static_cast<char>(std::stoi(s.substr(i + 1, 2), nullptr, 16)));
            i += 2;
        } else {
            o.push_back(s[i]);
        }
    }
    return o;
}

std::string href_path(const std::string &href) {
    std::string p = href.substr(0, href.find_first_of("?#"));
    size_t s = p.find("://");
    if (s != std::string::npos) {
        size_t slash = p.find('/', s + 3);
        p = slash == std::string::npos ? "/" : p.substr(slash);
    }
    p = percent_decode(p);
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    return p;
}

std::string last_segment(const std::string &href) {
    std::string p = href_path(href);
    size_t slash = p.rfind('/');
    return slash == std::string::npos ? p : p.substr(slash + 1);
}

}  // namespace fdpio
