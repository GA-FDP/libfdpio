#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#include <cstdlib>
#include <string>
#include "fdpio.h"

static std::string purl(const char *p) {
    return std::string("pelican://") + std::getenv("FDPIO_TEST_FED") + p;
}

static bool read_small(int fd_or_minus1) {
    int fd = fd_or_minus1 >= 0 ? fd_or_minus1 : fdpio_open(purl("/ns/small.txt").c_str(), O_RDONLY);
    if (fd < 0) return false;
    fdpio_lseek(fd, 0, SEEK_SET);
    char b[14];
    bool ok = fdpio_read(fd, b, 14) == 14 && std::string(b, 5) == "hello";
    if (fd_or_minus1 < 0) fdpio_close(fd);
    return ok;
}

TEST_CASE("URL I/O works in children forked after the parent used it") {
    REQUIRE(read_small(-1));                       // parent warms pool + caches
    int inherited = fdpio_open(purl("/ns/small.txt").c_str(), O_RDONLY);
    REQUIRE(inherited >= 0);
    for (int i = 0; i < 20; ++i) {
        pid_t pid = fork();
        REQUIRE(pid >= 0);
        if (pid == 0) {
            alarm(20);                              // a hang becomes SIGALRM
            bool ok = read_small(-1) && read_small(inherited);
            _exit(ok ? 0 : 1);
        }
        int status = 0;
        REQUIRE(waitpid(pid, &status, 0) == pid);
        CHECK_MESSAGE(WIFEXITED(status), "child " << i << " killed by signal " << WTERMSIG(status));
        CHECK(WEXITSTATUS(status) == 0);
        CHECK(read_small(-1));                      // parent unaffected
    }
}

#include <atomic>
#include <thread>
#include "pelican.hpp"

// Other threads hold libfdpio's locks at the moment of fork(). Without
// prepare/parent handlers the child inherits a locked mutex whose owner does
// not exist in it, and its first URL operation hangs.
TEST_CASE("fork while other threads hold the fd-table and origin-cache locks") {
    REQUIRE(read_small(-1));                       // origin cached, library initialized
    std::atomic<bool> stop{false};
    std::thread table([&] {                         // g_table_mu
        while (!stop.load(std::memory_order_relaxed)) fdpio_close((1 << 20) + 999999);
    });
    std::thread cache([&] {                         // pelican's g_mu
        std::string out, err; int e = 0;
        while (!stop.load(std::memory_order_relaxed)) fdpio::resolve(purl("/ns/small.txt"), out, e, err);
    });
    int hung = 0;
    for (int i = 0; i < 40; ++i) {
        pid_t pid = fork();
        REQUIRE(pid >= 0);
        if (pid == 0) {
            alarm(3);                               // a child read takes milliseconds
            _exit(read_small(-1) ? 0 : 1);
        }
        int status = 0;
        REQUIRE(waitpid(pid, &status, 0) == pid);
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) ++hung;
    }
    stop = true;
    table.join();
    cache.join();
    CHECK(hung == 0);
}
