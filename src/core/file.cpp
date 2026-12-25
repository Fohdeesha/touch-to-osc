#include "core/file.h"

#include "core/fd.h"
#include "core/process.h"
#include "core/text.h"

#include <cerrno>
#include <climits>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace tto {

namespace {

std::string dir_of(const std::string& path) {
    auto slash = path.rfind('/');
    if (slash == std::string::npos) return ".";
    if (slash == 0) return "/";
    return path.substr(0, slash);
}

std::string behind_links(std::string path) {
    for (int hops = 0; hops < 8; ++hops) {
        char to[PATH_MAX];
        ssize_t n = readlink(path.c_str(), to, sizeof to);
        if (n <= 0 || n == ssize_t(sizeof to)) return path;
        std::string target(to, size_t(n));
        path = target[0] == '/' ? target : dir_of(path) + "/" + target;
    }
    return path;
}

Error failed(const std::string& what) {
    const int e = errno;
    return err(what + ": " + errno_str(e), e);
}

std::string temp_prefix(const std::string& path) { return path + ".tmp."; }

Status write_all(int fd, const std::string& data) {
    size_t off = 0;
    while (off < data.size()) {
        ssize_t n = ::write(fd, data.data() + off, data.size() - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return failed("write");
        }
        off += size_t(n);
    }
    return {};
}

Status sync_dir(const std::string& dir) {
    UniqueFd fd(open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (!fd) return failed("open " + dir);
    if (fsync(fd.get()) != 0) return failed("fsync " + dir);
    return {};
}

void keep_mode_and_owner(int fd, const std::string& path) {
    struct stat now{}, mine{};
    if (stat(path.c_str(), &now) != 0 || fstat(fd, &mine) != 0) return;
    if ((now.st_mode & 0777) != (mine.st_mode & 0777)) fchmod(fd, now.st_mode & 0777);
    if (now.st_uid == mine.st_uid && now.st_gid == mine.st_gid) return;
    // the service may not give a file away: it stays its own then
    int ignored = fchown(fd, now.st_uid, now.st_gid);
    (void)ignored;
}

Status fill_and_rename(const std::string& tmp, const std::string& path, const std::string& contents) {
    UniqueFd fd(open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0640));
    if (!fd) return failed("cannot create " + tmp);
    if (Status st = write_all(fd.get(), contents); !st) return st;
    keep_mode_and_owner(fd.get(), path);
    if (fsync(fd.get()) != 0) return failed("fsync " + tmp);
    fd.reset();
    if (rename(tmp.c_str(), path.c_str()) != 0) return failed("rename " + tmp);
    return {};
}

}

bool is_no_file(const std::string& path) {
    struct stat st{};
    return stat(path.c_str(), &st) == 0 && !S_ISREG(st.st_mode);
}

Status write_file_atomic(const std::string& path, const std::string& contents) {
    const std::string to = behind_links(path);
    if (is_no_file(to)) return err(to + " is no file");
    const std::string tmp = temp_prefix(to) + std::to_string(getpid());
    Status st = fill_and_rename(tmp, to, contents);
    if (!st) {
        // not one this call did not make: a link planted under that name is left where it is
        struct stat left{};
        if (lstat(tmp.c_str(), &left) == 0 && S_ISREG(left.st_mode)) unlink(tmp.c_str());
        return st;
    }
    return sync_dir(dir_of(to));
}

Status remove_file_durable(const std::string& path) {
    const std::string at = behind_links(path);
    if (is_no_file(at)) return err(at + " is no file");
    if (unlink(at.c_str()) != 0) {
        if (errno == ENOENT) return {};
        return failed("removing " + at + " failed");
    }
    return sync_dir(dir_of(at));
}

int remove_stale_temp_files(const std::string& path) {
    if (path.empty()) return 0;
    const std::string at = behind_links(path);
    const std::string dir = dir_of(at), prefix = temp_prefix(at.substr(at.rfind('/') + 1));
    DIR* d = opendir(dir.c_str());
    if (!d) return 0;
    std::vector<std::string> stale;
    while (dirent* e = readdir(d)) {
        std::string name = e->d_name;
        if (name.size() > prefix.size() && starts_with(name, prefix) && name.find_first_not_of("0123456789", prefix.size()) == std::string::npos)
            stale.push_back(dir + "/" + name);
    }
    closedir(d);
    int removed = 0;
    for (const auto& f : stale) removed += unlink(f.c_str()) == 0 ? 1 : 0;
    return removed;
}

Result<std::string> read_file(const std::string& path, size_t max_bytes, bool* too_large) {
    UniqueFd fd(open(path.c_str(), O_RDONLY | O_CLOEXEC));
    if (!fd) return failed(path);
    std::string out;
    char buf[65536];
    for (;;) {
        ssize_t n = ::read(fd.get(), buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR) continue;
            return failed(path);
        }
        if (n == 0) return out;
        if (out.size() + size_t(n) > max_bytes) {
            if (too_large) *too_large = true;
            return err(path + ": larger than " + std::to_string(max_bytes) + " bytes");
        }
        out.append(buf, size_t(n));
    }
}

bool same_file(const std::string& a, const std::string& b) {
    struct stat x{}, y{};
    if (stat(a.c_str(), &x) == 0 && stat(b.c_str(), &y) == 0) return x.st_dev == y.st_dev && x.st_ino == y.st_ino;
    std::error_code e1, e2;
    auto p = std::filesystem::weakly_canonical(behind_links(a), e1), q = std::filesystem::weakly_canonical(behind_links(b), e2);
    return !e1 && !e2 && p == q;
}

}
