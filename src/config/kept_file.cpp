#include "config/kept_file.h"

#include <algorithm>
#include <cerrno>

namespace tto {

namespace {

constexpr Nanos kSettle = 300 * kMs;
constexpr Nanos kEvery = kSec;
constexpr Nanos kRetry = 10 * kSec;
constexpr Nanos kStuck = 5 * kSec;

}

std::string where_it_can_write(const Status& failed) {
    return failed.code() == EROFS ? "; the service can only write under /var/lib/touch-to-osc: keep paths.settings and paths.state there" : "";
}

KeptFile::KeptFile(std::string path, Words words, FileWriter& writer, Contents contents, Say say)
    : path_(std::move(path)), words_(std::move(words)), writer_(writer), contents_(std::move(contents)), say_(std::move(say)) {}

void KeptFile::changed(Nanos now, bool at_once) {
    if (path_.empty()) return;
    const Nanos at = std::max(now + (at_once ? 0 : kSettle), last_ ? last_ + kEvery : 0);
    due_ = due_ ? std::min(due_, at) : at;
    tick(now);
}

void KeptFile::tick(Nanos now) {
    if (due_ && now >= due_) save(now);
}

void KeptFile::flush() {
    if (due_) save(monotonic_ns());
}

void KeptFile::save(Nanos now) {
    due_ = 0;
    last_ = now;
    if (auto text = contents_()) writer_.write(path_, std::move(*text));
    else writer_.remove(path_);
}

void KeptFile::written(const FileWriter::Outcome& o, Nanos now) {
    const std::string what = o.removed ? "removing " + path_ : words_.saving + " " + path_;
    if (o.result) {
        if (!problem_.empty()) say_(log::Level::notice, what + " works again");
        problem_.clear();
        return;
    }
    const std::string before = problem_;
    problem_ =
        what + " failed (" + o.result.error() + "): " + (o.removed ? "what it holds comes back at a restart" : words_.at_stake) + "; trying again every 10 s";
    problem_ += where_it_can_write(o.result);
    if (problem_ != before) say_(words_.level, problem_);
    if (!due_) due_ = now + kRetry;
}

std::string KeptFile::problem(Nanos now) const {
    const Nanos since = writer_.unfinished_since(path_);
    if (problem_.empty() && since && now - since >= kStuck) return words_.saving + " " + path_ + " does not get done: the disk is slow or stuck";
    return problem_;
}

}
