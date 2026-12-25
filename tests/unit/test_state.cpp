#include "config/file_writer.h"
#include "config/state.h"
#include "core/file.h"

#include "support.h"

#include <atomic>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace tto;

TEST_CASE("what touch-to-osc keeps between runs comes back the same") {
    State s;
    s.usb_ports["screen"] = "3-3";
    s.usb_ports["back"] = "1-1.4";
    s.config_path = "/etc/touch-to-osc/touch-to-osc.toml";
    s.config_text = "# a \"quoted\" comment\n[osc]\nallowed_ips = ['127.0.0.1'] # tab\there, a backslash \\ and \xc3\xa9\n";
    s.config_saved = "2026-10-25 10:00:00";
    std::string problem;
    State back = parse_state(state_text(s), "state.toml", &problem);
    CHECK(problem.empty());
    CHECK(back.usb_ports == s.usb_ports);
    CHECK(back.config_path == s.config_path);
    CHECK(back.config_text == s.config_text);
    CHECK(back.config_saved == s.config_saved);
}

TEST_CASE("a damaged state file is set aside with a note, and odd entries are dropped") {
    std::string problem;
    State s = parse_state("[usb_ports\nscreen = ", "state.toml", &problem);
    CHECK(s.usb_ports.empty());
    CHECK(problem.find("state.toml cannot be read back") == 0);
    problem.clear();
    s = parse_state("[usb_ports]\nscreen = 3\nback = \"3-4\"\n\"bad\\u0001id\" = \"3-5\"\n[config_that_worked]\npath = \"/x.toml\"\n", "state.toml", &problem);
    CHECK(problem.empty());
    CHECK(s.usb_ports.size() == 1);
    CHECK(s.usb_ports["back"] == "3-4");
    CHECK(s.config_path.empty());
    TempDir dir;
    CHECK(load_state(dir.path + "/nothing", &problem).usb_ports.empty());
    CHECK(problem.empty());
    CHECK(load_state(dir.path, &problem).usb_ports.empty());
    CHECK_HAS(problem, "what touch-to-osc kept between runs cannot be read (" + dir.path);
}

TEST_CASE("the file writer writes, replaces a pending write, removes, and reports each outcome") {
    TempDir dir;
    Worker worker("files");
    std::atomic<int> told{0};
    FileWriter w(worker, [&told] { ++told; });
    std::string a = dir.path + "/a.toml";
    std::atomic<bool> go{false};
    REQUIRE(worker.add([&go] {
        while (!go) usleep(1000);
    }));
    w.write(a, "one");
    w.write(a, "two");
    go = true;
    REQUIRE(worker.wait_idle(5 * kSec));
    CHECK(told == 1);
    auto out = w.outcomes();
    REQUIRE(out.size() == 1);
    CHECK(out[0].path == a);
    CHECK(out[0].result);
    CHECK(slurp(a) == "two");
    w.remove(a);
    REQUIRE(worker.wait_idle(5 * kSec));
    out = w.outcomes();
    REQUIRE(out.size() == 1);
    CHECK(out[0].removed);
    CHECK(out[0].result);
    CHECK(access(a.c_str(), F_OK) != 0);
    w.write(dir.path + "/no/such/dir/b.toml", "x");
    REQUIRE(worker.wait_idle(5 * kSec));
    out = w.outcomes();
    REQUIRE(out.size() == 1);
    CHECK_FALSE(out[0].result);
    CHECK(out[0].result.error().find("cannot create") == 0);
}

TEST_CASE("a write stuck on the disk does not hold up the writer's owner going away") {
    TempDir dir;
    std::string a = dir.path + "/stuck.toml";
    std::string tmp = a + ".tmp." + std::to_string(getpid());
    REQUIRE(mkfifo(tmp.c_str(), 0600) == 0);
    Nanos t0 = monotonic_ns();
    {
        Worker worker("files");
        FileWriter w(worker);
        w.write(a, "content");
        CHECK_FALSE(worker.wait_idle(200 * kMs));
        CHECK(w.unfinished_since(a) > 0);
    }
    CHECK(monotonic_ns() - t0 < 2 * kSec);
    int fd = open(tmp.c_str(), O_RDONLY | O_NONBLOCK);
    usleep(300000);
    if (fd >= 0) close(fd);
    usleep(200000);
}

TEST_CASE("a config with quotes in threes, blank first lines or Windows line ends comes back from the state file byte for byte") {
    for (const char* text : {"# see ''' below\n[osc]\n", "label = '''Screen'''\n", "\n\n[osc]\nallowed_ips = ['127.0.0.1']\n", "[osc]\r\nprefix = \"/t\"\r\n",
                             "a = \"\"\"x\"\"\"\n", "# ends without a newline", "'''", "\t# \\ \" ' \xc3\xa9\n"}) {
        State s;
        s.config_path = "/etc/touch-to-osc/touch-to-osc.toml";
        s.config_text = text;
        s.config_saved = "2026-11-25 09:00:00";
        s.usb_ports["screen"] = "3-1.4";
        std::string problem;
        State back = parse_state(state_text(s), "state.toml", &problem);
        INFO(text);
        CHECK(problem.empty());
        CHECK(back.config_text == s.config_text);
        CHECK(back.usb_ports == s.usb_ports);
    }
}

TEST_CASE("removing a file is an outcome like a write, and a missing file is not a failure") {
    TempDir dir;
    std::string a = dir.path + "/a.toml";
    spill(a, "x");
    CHECK(remove_file_durable(a));
    CHECK(access(a.c_str(), F_OK) != 0);
    CHECK(remove_file_durable(a));
    CHECK_FALSE(remove_file_durable(dir.path));
    spill(a, "x");
    CHECK_HAS(remove_file_durable(a + "/b").error(), "removing " + a + "/b failed: Not a directory");
}

TEST_CASE("the leftovers of saves cut short are removed, and nothing else") {
    TempDir dir;
    std::string a = dir.path + "/settings.toml";
    for (const char* name : {"/settings.toml", "/settings.toml.tmp.123", "/settings.toml.tmp.99999", "/settings.toml.tmp.", "/settings.toml.tmp.12a",
                             "/settings.toml.refused", "/state.toml.tmp.5", "/xsettings.toml.tmp.5"})
        spill(dir.path + name, "x");
    CHECK(remove_stale_temp_files(a) == 2);
    CHECK(access((a + ".tmp.123").c_str(), F_OK) != 0);
    CHECK(access((a + ".tmp.99999").c_str(), F_OK) != 0);
    for (const char* kept :
         {"/settings.toml", "/settings.toml.tmp.", "/settings.toml.tmp.12a", "/settings.toml.refused", "/state.toml.tmp.5", "/xsettings.toml.tmp.5"})
        CHECK_MESSAGE(access((dir.path + kept).c_str(), F_OK) == 0, kept);
    CHECK(remove_stale_temp_files(a) == 0);
    CHECK(remove_stale_temp_files("") == 0);
    CHECK(remove_stale_temp_files(dir.path + "/no/such/dir/x.toml") == 0);
}

TEST_CASE("a save through a symlink planted at the temporary name is refused, not followed") {
    TempDir dir;
    std::string a = dir.path + "/a.toml", victim = dir.path + "/victim";
    spill(victim, "keep");
    REQUIRE(symlink(victim.c_str(), (a + ".tmp." + std::to_string(getpid())).c_str()) == 0);
    CHECK_FALSE(write_file_atomic(a, "new"));
    CHECK(slurp(victim) == "keep");
}

TEST_CASE("a file saved by root still belongs to whom it did" * doctest::skip(geteuid() != 0)) {
    TempDir dir;
    const std::string a = dir.path + "/a.toml";
    spill(a, "old");
    REQUIRE(chown(a.c_str(), 1234, 2345) == 0);
    CHECK(write_file_atomic(a, "new"));
    struct stat st{};
    REQUIRE(stat(a.c_str(), &st) == 0);
    CHECK(slurp(a) == "new");
    CHECK(st.st_uid == 1234);
    CHECK(st.st_gid == 2345);
}

TEST_CASE("a save through a link replaces the file it points to, and a file keeps its mode") {
    TempDir dir;
    std::string real = dir.path + "/real.toml", link = dir.path + "/link.toml", again = dir.path + "/again.toml";
    spill(real, "old");
    REQUIRE(chmod(real.c_str(), 0604) == 0);
    REQUIRE(symlink("real.toml", link.c_str()) == 0);
    REQUIRE(symlink(link.c_str(), again.c_str()) == 0);
    CHECK(write_file_atomic(again, "new"));
    CHECK(slurp(real) == "new");
    struct stat st{};
    REQUIRE(lstat(again.c_str(), &st) == 0);
    CHECK(S_ISLNK(st.st_mode));
    REQUIRE(lstat(real.c_str(), &st) == 0);
    CHECK((st.st_mode & 0777) == 0604);
    spill(real + ".tmp.77", "x");
    CHECK(remove_stale_temp_files(link) == 1);
    CHECK(remove_file_durable(link));
    CHECK(access(real.c_str(), F_OK) != 0);
    CHECK(lstat(link.c_str(), &st) == 0);
    CHECK(write_file_atomic(link, "back"));
    CHECK(slurp(real) == "back");
    REQUIRE(symlink("loop", (dir.path + "/loop").c_str()) == 0);
    CHECK_FALSE(read_file(dir.path + "/loop", 100));
}

TEST_CASE("what stands at a path and is no file is neither replaced nor removed") {
    TempDir dir;
    const std::string pipe = dir.path + "/pipe", link = dir.path + "/link", folder = dir.path + "/folder";
    REQUIRE(mkfifo(pipe.c_str(), 0600) == 0);
    REQUIRE(symlink("pipe", link.c_str()) == 0);
    REQUIRE(mkdir(folder.c_str(), 0700) == 0);
    for (const std::string& path : {pipe, link, folder}) {
        CHECK_HAS(write_file_atomic(path, "x").error(), " is no file");
        CHECK_HAS(remove_file_durable(path).error(), " is no file");
        CHECK(is_no_file(path));
    }
    CHECK_FALSE(is_no_file(dir.path + "/nothing"));
    CHECK(remove_file_durable(dir.path + "/nothing"));
}

TEST_CASE("two spellings of one path are the same file") {
    TempDir dir;
    std::string a = dir.path + "/a";
    CHECK(same_file(a, dir.path + "/./a"));
    CHECK(same_file(a, dir.path + "//b/../a"));
    CHECK_FALSE(same_file(a, dir.path + "/b"));
    spill(a, "x");
    CHECK(same_file(a, dir.path + "/./a"));
    CHECK_FALSE(same_file(a, dir.path + "/b"));
    REQUIRE(symlink("a", (dir.path + "/l").c_str()) == 0);
    CHECK(same_file(a, dir.path + "/l"));
}
