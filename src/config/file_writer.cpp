#include "config/file_writer.h"

#include "core/file.h"

#include <exception>
#include <utility>

namespace tto {

FileWriter::FileWriter(Worker& worker, std::function<void()> done) : worker_(worker), sh_(std::make_shared<Shared>()) { sh_->tell = std::move(done); }

void FileWriter::Shared::finish(Outcome o) {
    {
        std::lock_guard<std::mutex> lock(m);
        done.push_back(std::move(o));
        path.clear();
        since = 0;
    }
    if (tell) tell();
}

void FileWriter::queue(const std::string& path, Job job) {
    bool remove = job.remove, first;
    {
        std::lock_guard<std::mutex> lock(sh_->m);
        const auto waiting = sh_->pending.find(path);
        first = waiting == sh_->pending.end();
        if (!first) job.since = waiting->second.since;
        sh_->pending[path] = std::move(job);
    }
    if (!first || worker_.add([sh = sh_, path] { work(sh, path); })) return;
    {
        std::lock_guard<std::mutex> lock(sh_->m);
        sh_->pending.erase(path);
    }
    sh_->finish(Outcome{path, remove, err("touch-to-osc is out of threads")});
}

void FileWriter::work(const std::shared_ptr<Shared>& sh, const std::string& path) {
    Job job;
    {
        std::lock_guard<std::mutex> lock(sh->m);
        job = std::move(sh->pending[path]);
        sh->pending.erase(path);
        sh->path = path;
        sh->since = job.since;
    }
    Outcome o{path, job.remove, {}};
    try {
        o.result = job.remove ? remove_file_durable(path) : write_file_atomic(path, job.contents);
    } catch (const std::exception& e) {
        o.result = err(std::string("internal error: ") + e.what());
    }
    sh->finish(std::move(o));
}

std::vector<FileWriter::Outcome> FileWriter::outcomes() {
    std::lock_guard<std::mutex> lock(sh_->m);
    return std::exchange(sh_->done, {});
}

Nanos FileWriter::unfinished_since(const std::string& path) const {
    std::lock_guard<std::mutex> lock(sh_->m);
    if (sh_->path == path) return sh_->since;
    const auto waiting = sh_->pending.find(path);
    return waiting == sh_->pending.end() ? 0 : waiting->second.since;
}

}
