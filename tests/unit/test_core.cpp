#include "core/folder_watch.h"
#include "core/names.h"
#include "core/net.h"
#include "core/process.h"
#include "core/text.h"
#include "core/thread.h"
#include "core/worker.h"

#include "support.h"

#include <atomic>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace tto;

TEST_CASE("texts for people") {
    CHECK(counted(1, "contact") == "1 contact");
    CHECK(counted(0, "contact") == "0 contacts");
    for (const auto& [n, text] : std::vector<std::pair<size_t, const char*>>{{1, "1st"},
                                                                             {2, "2nd"},
                                                                             {3, "3rd"},
                                                                             {4, "4th"},
                                                                             {11, "11th"},
                                                                             {12, "12th"},
                                                                             {13, "13th"},
                                                                             {21, "21st"},
                                                                             {112, "112th"}})
        CHECK(ordinal(n) == text);
    CHECK(joined({"a", "b", "c"}) == "a, b, c");
    CHECK(joined({"", "b"}) == ", b");
    CHECK(split("a//b", '/') == std::vector<std::string>{"a", "", "b"});
    CHECK(split("", '/') == std::vector<std::string>{""});
    CHECK(printable("a\tb\xc3\xbc\x7f~") == "a?b???~");
    CHECK(number_text(1.778) == "1.778");
}

TEST_CASE("the closest name is offered for a slip, and none for something else") {
    const std::vector<std::string> names = {"rotation", "mirror", "identify", "listen", "hello", "devices/add"};
    CHECK(closest_name("rotaton", names) == "rotation");
    CHECK(closest_name("identfy", names) == "identify");
    CHECK(closest_name("listn", names) == "listen");
    CHECK(closest_name("helo", names) == "hello");
    CHECK(closest_name("device/add", names) == "devices/add");
    CHECK(closest_name("colour", names).empty());
    CHECK(closest_name("", names).empty());
    CHECK(did_you_mean("miror", names) == " (did you mean mirror?)");
}

TEST_CASE("addresses") {
    auto a = parse_address("192.0.2.1:9480");
    REQUIRE(a);
    CHECK(a->text() == "192.0.2.1:9480");
    CHECK(address_of(to_sockaddr(*a)) == *a);
    for (const char* bad : {"", ":", "192.0.2.1", "192.0.2.1:", "192.0.2.1:0", "192.0.2.1:65536", "192.0.2.1:99999", "192.0.2.1:123456", "192.0.2.1:9a",
                            "192.0.2.1:-1", "host:80", "1.2.3:80", "01.2.3.4:80", " 1.2.3.4:80"})
        CHECK_MESSAGE(!parse_address(bad), bad);
}

TEST_CASE("a worker does its jobs in order, and waiting for it has a limit") {
    Worker w("test");
    std::string done;
    std::atomic<bool> go{false};
    CHECK(w.idle());
    REQUIRE(w.add([&] {
        while (!go) usleep(1000);
        done += "a";
    }));
    REQUIRE(w.add([&] { done += "b"; }));
    REQUIRE(w.add([] { throw 1; }));
    REQUIRE(w.add([&] { done += "c"; }));
    CHECK_FALSE(w.idle());
    CHECK_FALSE(w.wait_idle(50 * kMs));
    go = true;
    REQUIRE(w.wait_idle(5 * kSec));
    CHECK(done == "abc");
}

TEST_CASE("the end of a thread is waited for with a limit") {
    std::atomic<bool> go{false};
    Thread t;
    CHECK(t.ends_within(0));
    t.start([&] {
        while (!go) usleep(1000);
    });
    const Nanos began = monotonic_ns();
    CHECK_FALSE(t.ends_within(50 * kMs));
    CHECK(monotonic_ns() - began >= 50 * kMs);
    go = true;
    CHECK(t.ends_within(5 * kSec));
    t.join();
    CHECK(t.ends_within(0));
}

TEST_CASE("a job stuck in the kernel does not hold up the worker's owner going away") {
    auto go = std::make_shared<std::atomic<int>>(0);
    const Nanos began = monotonic_ns();
    {
        Worker w("stuck");
        REQUIRE(w.add([go] {
            for (*go = 1; *go == 1;) usleep(1000);
            *go = 3;
        }));
        while (*go == 0) usleep(1000);
    }
    CHECK(monotonic_ns() - began < kSec);
    *go = 2;
    for (int i = 0; i < 1000 && *go != 3; ++i) usleep(1000);
    CHECK(*go == 3);
}

TEST_CASE("a program is run with its output and exit code, or an error says why it was not") {
    auto r = run_program("/bin/sh", {"-c", "echo out; echo err >&2; exit 5"}, 5 * kSec);
    REQUIRE(r);
    CHECK(r->code == 5);
    CHECK(r->out == "out\nerr\n");
    r = run_program("/bin/sh", {"-c", "kill -9 $$"}, 5 * kSec);
    REQUIRE(r);
    CHECK(r->code == -1);
    r = run_program("/bin/sh", {"-c", "head -c 100000 /dev/zero | tr '\\0' x"}, 5 * kSec);
    REQUIRE(r);
    CHECK(r->code == 0);
    CHECK(r->out.size() == 4096);
    const Nanos began = monotonic_ns();
    r = run_program("/bin/sleep", {"30"}, 200 * kMs);
    REQUIRE_FALSE(r);
    CHECK_HAS(r.error(), "did not finish in time");
    CHECK(monotonic_ns() - began < 5 * kSec);
    r = run_program("/no/such/program", {}, kSec);
    REQUIRE_FALSE(r);
    CHECK_HAS(r.error(), "cannot be run (No such file");
    // a parent that ignores its children never learns how they ended: that is said, and no other process is killed for it
    auto before = std::signal(SIGCHLD, SIG_IGN);
    r = run_program("/bin/true", {}, 2 * kSec);
    std::signal(SIGCHLD, before);
    REQUIRE_FALSE(r);
    CHECK_HAS(r.error(), "how it ended cannot be read");
}

TEST_CASE("the numbers of stdin, stdout and stderr are never those of a file it opens") {
    const pid_t child = fork();
    REQUIRE(child >= 0);
    if (child == 0) {
        for (int fd : {0, 1, 2}) close(fd);
        hold_standard_files();
        // a new file gets the lowest number that is free
        _exit(open("/dev/null", O_RDONLY) > 2 ? 0 : 1);
    }
    int status = 0;
    REQUIRE(waitpid(child, &status, 0) == child);
    CHECK(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 0);
}

TEST_CASE("a folder is watched also when it comes later or is made again") {
    TempDir dir;
    const std::string folder = dir.path + "/input";
    FolderWatch w(folder);
    REQUIRE(w.fd() >= 0);
    auto changed = [&] {
        pollfd p{w.fd(), POLLIN, 0};
        return poll(&p, 1, 100) == 1;
    };
    mkdir(folder.c_str(), 0755);
    CHECK_FALSE(changed());
    for (int round = 0; round < 2; ++round) {
        w.look_again();
        CHECK_FALSE(changed());
        spill(folder + "/event1", "");
        CHECK(changed());
        w.look_again();
        CHECK_FALSE(changed());
        unlink((folder + "/event1").c_str());
        CHECK(changed());
        rmdir(folder.c_str());
        mkdir(folder.c_str(), 0755);
    }
}
