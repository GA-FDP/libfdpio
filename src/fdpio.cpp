/*
Copyright 2025 General Atomics

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
*/

// libfdpio v3: POSIX-style I/O over native POSIX (local) and libcurl (URL).

#include <fdpio.h>

#include "http.hpp"
#include "pelican.hpp"
#include "davxml.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <memory>
#include <mutex>
#include <pthread.h>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

// Synthetic fds for URL-backed handles. Real kernel fds are
// effectively always < 2^20 even under heavy load; this gap keeps
// the two namespaces fully disjoint so fdpio_read/write/lseek/close
// can dispatch by fd value alone.
constexpr int SYNTH_FD_BASE = 1 << 20;

struct FdEntry {
    std::string url;          // resolved http(s) URL
    uint64_t pos = 0;         // libfdpio tracks the lseek position itself.
    uint64_t size = 0;        // Cached at open; reads clamp at EOF.
    bool size_known = false;
    std::string ra;           // read-ahead buffer
    uint64_t ra_off = 0;      // file offset of ra[0]
    uint64_t seq_end = UINT64_MAX;  // where the previous read ended
    size_t window = 0;        // read-ahead size for the next sequential miss
};

// Each request is a round trip, so a sequential reader issuing 1 MiB reads
// over a WAN spends most of its time waiting. Doubling the request on every
// sequential miss bounds the round trips; a seek resets it, so scattered
// small reads fetch only what they ask for.
constexpr size_t kMaxReadAhead = 16u << 20;

// Immortal (intentionally-leaked) globals. These are bound to heap objects
// that are NEVER destroyed, instead of being plain namespace-scope objects.
//
// Why: fdpio_cleanup() runs both from Python's atexit (via the ptdata _core
// module, while the interpreter is alive) AND from this library's own
// __attribute__((destructor)) (fdpio_module_dtor, below) during _dl_fini.
// _dl_fini runs *after* __run_exit_handlers has already destroyed ordinary
// static-duration objects. If g_table / g_table_mu were ordinary globals,
// the destructor-time fdpio_cleanup() would touch already-freed memory ->
// heap-use-after-free, which surfaces in production as the GH#6 crash
// ("corrupted size vs. prev_size" / SIGSEGV at interpreter shutdown).
//
// Leaking these singletons removes the static-destruction-order dependency
// entirely: the objects outlive every destructor, so a late fdpio_cleanup()
// is always safe. The memory is reclaimed by the OS at process exit.
std::mutex&                         g_table_mu = *new std::mutex();
std::unordered_map<int, FdEntry>&   g_table    = *new std::unordered_map<int, FdEntry>();
int                                 g_next_fd = SYNTH_FD_BASE;

thread_local char                   g_errbuf[256];

// URL schemes we recognize, populated by fdpio_init from
// FDPIO_PROTOCOLS env or a default list.
std::vector<std::string>            g_protocols;

void set_error(const char *msg) {
    std::strncpy(g_errbuf, msg, sizeof(g_errbuf) - 1);
    g_errbuf[sizeof(g_errbuf) - 1] = '\0';
}

void set_error_errno() {
    set_error(std::strerror(errno));
}

void set_error_http(const fdpio::HttpResponse &r, const std::string &url) {
    set_error(fdpio::describe(r, url).c_str());
    // No response at all: the origin may be gone. Forget any cached origin
    // behind this URL so the next resolve asks the director again.
    if (r.status == 0) fdpio::forget_origin(url);
}

size_t min_read() {
    const char *v = std::getenv("FDPIO_MIN_READ");
    return v && *v ? static_cast<size_t>(std::strtoull(v, nullptr, 10)) : 0;
}

void parse_protocols(const char *raw) {
    g_protocols.clear();
    std::string s = raw ? raw : "";
    size_t start = 0;
    while (start < s.size()) {
        size_t end = s.find(',', start);
        if (end == std::string::npos) end = s.size();
        std::string proto = s.substr(start, end - start);
        if (!proto.empty()) g_protocols.push_back(std::move(proto));
        start = end + 1;
    }
}

// Forward declaration so ensure_initialized() can call fdpio_init(),
// which is defined in the extern "C" block below.
extern "C" int fdpio_init(void);

// Lazy-init bookkeeping. Each public entry point that needs transport state
// (fdpio_open, fdpio_stat) calls ensure_initialized() before doing work.
// Pre-2.0.2 callers had to call fdpio_init() themselves; that contract is
// preserved (still callable, still idempotent), but no longer required.
std::atomic_bool g_initialized{false};
std::mutex      g_init_mutex;
std::once_flag  g_atfork_once;

// fork() with libfdpio's mutexes held by other threads would leave them locked
// for good in the child. prepare takes every one, in this fixed order (init,
// fd table, origin cache), so none is mid-update at the fork; parent and child
// release them. No libfdpio code calls fork() or a user callback while holding
// any of them, so prepare cannot self-deadlock.
void atfork_prepare() {
    g_init_mutex.lock();
    g_table_mu.lock();
    fdpio::fork_prepare();
}

void atfork_parent() {
    fdpio::fork_parent();
    g_table_mu.unlock();
    g_init_mutex.unlock();
}

void atfork_child() {
    fdpio::fork_child();
    g_table_mu.unlock();
    g_init_mutex.unlock();
    // After fork, the parent's transport state is unusable
    // in the child. Reset so the next URL op re-initializes locally.
    g_initialized.store(false, std::memory_order_relaxed);
    fdpio::on_fork_child();
}

int ensure_initialized() {
    if (g_initialized.load(std::memory_order_acquire)) return 0;
    std::lock_guard<std::mutex> lock(g_init_mutex);
    if (g_initialized.load(std::memory_order_relaxed)) return 0;

    if (fdpio_init() != 0) return -1;        // fdpio_init() populates g_errbuf

    std::call_once(g_atfork_once, [] {
        pthread_atfork(atfork_prepare, atfork_parent, atfork_child);
    });
    g_initialized.store(true, std::memory_order_release);
    return 0;
}

}  // namespace

extern "C" {

int fdpio_init(void) {
    // Protocol list (URL schemes handled as URLs).
    const char *protos = std::getenv("FDPIO_PROTOCOLS");
    parse_protocols(protos ? protos
                            : "pelican,http,https,xroot,xroots,root,roots");

    // Resolve auth token: BEARER_TOKEN env wins; else BEARER_TOKEN_FILE;
    // else first line of ~/.fdp/token. Matches v1 behavior.
    if (!std::getenv("BEARER_TOKEN")) {
        const char *token_file = std::getenv("BEARER_TOKEN_FILE");
        std::string token_path;
        if (token_file && *token_file) {
            token_path = token_file;
        } else {
            const char *home = std::getenv("HOME");
            if (home) token_path = std::string(home) + "/.fdp/token";
        }
        if (!token_path.empty()) {
            std::ifstream ifs(token_path);
            if (ifs.is_open()) {
                std::string token;
                std::getline(ifs, token);
                // Drop surrounding whitespace, including a CRLF file's '\r'.
                const char *ws = " \t\r\n\v\f";
                size_t a = token.find_first_not_of(ws);
                token = a == std::string::npos ? "" : token.substr(a, token.find_last_not_of(ws) - a + 1);
                if (!token.empty()) setenv("BEARER_TOKEN", token.c_str(), 1);
            }
        }
    }

    g_errbuf[0] = '\0';
    return 0;
}

void fdpio_cleanup(void) {
    // Drop URL handle entries (no connections are held per fd). Native fds are
    // the caller's responsibility (we only track the ones we minted).
    std::lock_guard<std::mutex> lk(g_table_mu);
    g_table.clear();
}

int fdpio_is_url(const char *path) {
    if (!path) return 0;
    for (const auto &proto : g_protocols) {
        size_t n = proto.size();
        if (std::strncmp(path, proto.c_str(), n) == 0
            && path[n] == ':' && path[n+1] == '/' && path[n+2] == '/') {
            return 1;
        }
    }
    return 0;
}

void fdpio_set_token(const char *token) {
    if (token) setenv("BEARER_TOKEN", token, 1);
}

const char *fdpio_error_string(void) {
    return g_errbuf;
}

int fdpio_open(const char *path, int oflag, ...) {
    if (ensure_initialized() != 0) {
        errno = EIO;
        return -1;                  // fdpio_error_string() already populated
    }
    if (!path) { errno = EINVAL; set_error("null path"); return -1; }

    // Local path: native POSIX. Returns a real kernel fd (< SYNTH_FD_BASE).
    if (!fdpio_is_url(path)) {
        mode_t mode = 0;
        if (oflag & O_CREAT) {
            va_list ap;
            va_start(ap, oflag);
            mode = static_cast<mode_t>(va_arg(ap, int));
            va_end(ap);
        }
        int fd = ::open(path, oflag, mode);
        if (fd < 0) set_error_errno();
        return fd;
    }

    if ((oflag & O_ACCMODE) != O_RDONLY) {
        errno = ENOTSUP;
        set_error("fdpio_open: URLs are read-only in libfdpio 3");
        return -1;
    }
    std::string https; int e = 0; std::string err;
    if (!fdpio::resolve(path, https, e, err)) { errno = e; set_error(err.c_str()); return -1; }
    fdpio::HttpRequest r; r.method = "HEAD"; r.url = https;
    auto resp = fdpio::perform(r);
    if (resp.status != 200) {
        set_error_http(resp, https);
        errno = fdpio::errno_for(resp);
        return -1;
    }
    FdEntry ent;
    ent.url = https;
    std::string cl = resp.header("content-length");
    if (!cl.empty()) { ent.size = std::strtoull(cl.c_str(), nullptr, 10); ent.size_known = true; }
    std::lock_guard<std::mutex> lk(g_table_mu);
    int fd = g_next_fd++;
    g_table.emplace(fd, std::move(ent));
    return fd;
}
int fdpio_close(int fildes) {
    if (fildes < SYNTH_FD_BASE) {
        int rc = ::close(fildes);
        if (rc < 0) set_error_errno();
        return rc;
    }

    {
        std::lock_guard<std::mutex> lk(g_table_mu);
        auto it = g_table.find(fildes);
        if (it == g_table.end()) {
            errno = EBADF; set_error("fdpio_close: bad fd"); return -1;
        }
        g_table.erase(it);
    }
    return 0;
}

ssize_t fdpio_read(int fildes, void *buf, size_t nbyte) {
    if (fildes < SYNTH_FD_BASE) {
        ssize_t n = ::read(fildes, buf, nbyte);
        if (n < 0) set_error_errno();
        return n;
    }

    std::string url; uint64_t off, size; bool size_known; size_t window;
    {
        std::lock_guard<std::mutex> lk(g_table_mu);
        auto it = g_table.find(fildes);
        if (it == g_table.end()) { errno = EBADF; set_error("fdpio_read: bad fd"); return -1; }
        FdEntry &e = it->second;
        // Serve from the read-ahead buffer when it covers the request.
        // (Compared by subtraction: pos + nbyte can wrap.)
        if (!e.ra.empty() && e.pos >= e.ra_off && e.pos - e.ra_off <= e.ra.size() &&
            nbyte <= e.ra.size() - (e.pos - e.ra_off)) {
            std::memcpy(buf, e.ra.data() + (e.pos - e.ra_off), nbyte);
            e.pos += nbyte;
            e.seq_end = e.pos;
            return static_cast<ssize_t>(nbyte);
        }
        url = e.url; off = e.pos; size = e.size; size_known = e.size_known;
        e.window = e.pos == e.seq_end
            ? std::min(std::max(e.window, nbyte) * 2, kMaxReadAhead) : 0;
        window = e.window;
    }
    if (nbyte == 0) return 0;
    if (size_known) {
        if (off >= size) return 0;
        if (nbyte > size - off) nbyte = static_cast<size_t>(size - off);
    }
    size_t want = std::max({nbyte, min_read(), window});
    if (size_known && want > size - off) want = static_cast<size_t>(size - off);
    // The Range end, off + want - 1, must fit a long long (lseek keeps off <= LLONG_MAX).
    const uint64_t kMaxOff = static_cast<uint64_t>(LLONG_MAX);
    if (off > kMaxOff) return 0;
    if (want - 1 > kMaxOff - off) want = static_cast<size_t>(kMaxOff - off + 1);
    if (nbyte > want) nbyte = want;
    std::string tmp;
    char *dst = static_cast<char *>(buf);
    if (want > nbyte) { tmp.resize(want); dst = &tmp[0]; }

    fdpio::HttpRequest r;
    r.url = url; r.range_first = static_cast<long long>(off);
    r.range_last = static_cast<long long>(off + want - 1);
    r.sink = dst; r.sink_cap = want;
    auto resp = fdpio::perform(r);
    if (resp.status == 416) return 0;                    // wholly past EOF (size unknown)
    if (resp.status != 206 && resp.status != 200) {
        set_error_http(resp, url);
        errno = fdpio::errno_for(resp);
        return -1;
    }
    size_t got = resp.sink_len;
    size_t give = std::min(got, nbyte);
    if (dst != buf) std::memcpy(buf, dst, give);

    std::lock_guard<std::mutex> lk(g_table_mu);
    auto it = g_table.find(fildes);
    if (it != g_table.end()) {
        it->second.pos = off + give;
        it->second.seq_end = off + give;
        if (dst != buf) { tmp.resize(got); it->second.ra = std::move(tmp); it->second.ra_off = off; }
    }
    return static_cast<ssize_t>(give);
}

ssize_t fdpio_write(int fildes, const void *buf, size_t nbyte) {
    if (fildes < SYNTH_FD_BASE) {
        ssize_t n = ::write(fildes, buf, nbyte);
        if (n < 0) set_error_errno();
        return n;
    }

    errno = ENOTSUP;
    set_error("fdpio_write: URLs are read-only in libfdpio 3");
    return -1;
}
off_t fdpio_lseek(int fildes, off_t offset, int whence) {
    if (fildes < SYNTH_FD_BASE) {
        off_t r = ::lseek(fildes, offset, whence);
        if (r == (off_t)-1) set_error_errno();
        return r;
    }

    std::string url; uint64_t pos, size; bool size_known;
    {
        std::lock_guard<std::mutex> lk(g_table_mu);
        auto it = g_table.find(fildes);
        if (it == g_table.end()) { errno = EBADF; set_error("fdpio_lseek: bad fd"); return -1; }
        url = it->second.url; pos = it->second.pos;
        size = it->second.size; size_known = it->second.size_known;
    }
    long long base;
    if (whence == SEEK_SET) base = 0;
    else if (whence == SEEK_CUR) base = static_cast<long long>(pos);
    else if (whence == SEEK_END) {
        if (!size_known) {
            fdpio::HttpRequest r; r.method = "HEAD"; r.url = url;
            auto resp = fdpio::perform(r);
            std::string cl = resp.header("content-length");
            if (resp.status != 200 || cl.empty()) {
                set_error_http(resp, url);
                errno = resp.status == 200 ? EIO : fdpio::errno_for(resp);
                return -1;
            }
            size = std::strtoull(cl.c_str(), nullptr, 10);
            std::lock_guard<std::mutex> lk(g_table_mu);
            auto it = g_table.find(fildes);
            if (it != g_table.end()) { it->second.size = size; it->second.size_known = true; }
        }
        base = static_cast<long long>(size);
    } else { errno = EINVAL; set_error("fdpio_lseek: bad whence"); return -1; }
    long long np;
    if (__builtin_add_overflow(base, static_cast<long long>(offset), &np)) {
        errno = EINVAL; set_error("fdpio_lseek: offset overflows"); return -1;
    }
    if (np < 0) { errno = EINVAL; set_error("fdpio_lseek: negative offset"); return -1; }
    std::lock_guard<std::mutex> lk(g_table_mu);
    auto it = g_table.find(fildes);
    if (it == g_table.end()) { errno = EBADF; set_error("fdpio_lseek: bad fd"); return -1; }
    it->second.pos = static_cast<uint64_t>(np);
    return static_cast<off_t>(np);
}

int fdpio_stat(const char *path, struct stat *out) {
    if (ensure_initialized() != 0) {
        errno = EIO;
        return -1;
    }
    if (!path || !out) { errno = EINVAL; return -1; }

    if (!fdpio_is_url(path)) {
        int rc = ::stat(path, out);
        if (rc < 0) set_error_errno();
        return rc;
    }

    std::string https; int e = 0; std::string err;
    if (!fdpio::resolve(path, https, e, err)) { errno = e; set_error(err.c_str()); return -1; }
    fdpio::HttpRequest r;
    r.method = "PROPFIND"; r.url = https;
    r.headers = {"Depth: 0", "Content-Type: application/xml"};
    r.body = fdpio::kPropfindBody;
    auto resp = fdpio::perform(r);
    std::vector<fdpio::DavEntry> ents;
    if (resp.status != 207 || !fdpio::parse_multistatus(resp.body, ents) || ents.empty()) {
        if (resp.status == 207) { errno = EIO; set_error("fdpio_stat: bad PROPFIND reply"); }
        else { set_error_http(resp, https); errno = fdpio::errno_for(resp); }
        return -1;
    }
    std::memset(out, 0, sizeof(*out));
    out->st_size = ents[0].size < 0 ? 0 : ents[0].size;
    out->st_mtime = ents[0].mtime;
    out->st_mode = S_IRUSR | (ents[0].is_dir ? S_IFDIR : S_IFREG);
    return 0;
}

int fdpio_listdir(const char *path,
                  int (*cb)(const char *name, int is_dir, void *ctx),
                  void *ctx) {
    if (ensure_initialized() != 0) { errno = EIO; return -1; }
    if (!path || !cb) {
        errno = EINVAL; set_error("fdpio_listdir: null arg"); return -1;
    }

    if (!fdpio_is_url(path)) {
        DIR *d = ::opendir(path);
        if (!d) { set_error_errno(); return -1; }
        int rc = 0;
        for (;;) {
            errno = 0;
            struct dirent *ent = ::readdir(d);
            if (ent == nullptr) {
                break;   // end-of-dir (errno==0) or error (errno!=0); checked below
            }
            if (std::strcmp(ent->d_name, ".") == 0 ||
                std::strcmp(ent->d_name, "..") == 0) {
                continue;
            }
            int is_dir;
            if (ent->d_type == DT_DIR) {
                is_dir = 1;
            } else if (ent->d_type == DT_UNKNOWN) {
                // Some filesystems leave d_type unset; stat to decide.
                std::string full = std::string(path) + "/" + ent->d_name;
                struct ::stat st;
                is_dir = (::stat(full.c_str(), &st) == 0 &&
                          S_ISDIR(st.st_mode)) ? 1 : 0;
            } else {
                is_dir = 0;
            }
            rc = cb(ent->d_name, is_dir, ctx);
            if (rc != 0) break;   // caller requested early stop
        }
        // Distinguish a readdir error from normal end-of-iteration. Only treat
        // it as an error if the callback did NOT request an early stop (rc==0),
        // since an early-stop break can leave errno set by the in-loop ::stat.
        if (rc == 0 && errno != 0) {
            set_error_errno();
            ::closedir(d);
            return -1;
        }
        ::closedir(d);
        return rc;
    }

    std::string https; int e = 0; std::string err;
    if (!fdpio::resolve(path, https, e, err)) { errno = e; set_error(err.c_str()); return -1; }
    {   // add the trailing '/' to the path, not after a ?query
        size_t q = https.find('?');
        size_t end = q == std::string::npos ? https.size() : q;
        if (end == 0 || https[end - 1] != '/') https.insert(end, "/");
    }
    fdpio::HttpRequest r;
    r.method = "PROPFIND"; r.url = https;
    r.headers = {"Depth: 1", "Content-Type: application/xml"};
    r.body = fdpio::kPropfindBody;
    auto resp = fdpio::perform(r);
    std::vector<fdpio::DavEntry> ents;
    if (resp.status != 207 || !fdpio::parse_multistatus(resp.body, ents)) {
        if (resp.status == 207) { errno = EIO; set_error("fdpio_listdir: bad PROPFIND reply"); }
        else { set_error_http(resp, https); errno = fdpio::errno_for(resp); }
        return -1;
    }
    // The depth-1 reply includes the directory itself; compare decoded paths
    // without trailing slash (the director may have dropped it).
    std::string self = fdpio::href_path(https);
    int rc = 0;
    for (const auto &ent : ents) {
        if (fdpio::href_path(ent.href) == self) continue;
        std::string name = fdpio::last_segment(ent.href);
        if (name.empty()) continue;
        rc = cb(name.c_str(), ent.is_dir ? 1 : 0, ctx);
        if (rc != 0) break;
    }
    return rc;
}

}  // extern "C"

// Library-load atexit hook: invoke fdpio_cleanup when the library
// unloads. Safe because we don't depend on any other library's
// destructor having run first.
__attribute__((destructor))
static void fdpio_module_dtor() {
    fdpio_cleanup();
}
