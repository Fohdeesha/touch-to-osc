#include "config/start_config.h"

#include "config/loose_toml.h"
#include "config/state.h"

#include <utility>

namespace tto {

namespace {

bool same_version(const struct stat& a, const struct stat& b) {
    auto same_time = [](const timespec& x, const timespec& y) { return x.tv_sec == y.tv_sec && x.tv_nsec == y.tv_nsec; };
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_size == b.st_size && same_time(a.st_mtim, b.st_mtim) && same_time(a.st_ctim, b.st_ctim);
}

}

std::string state_path_in(const std::string& config_text) {
    auto said = loose_values(config_text);
    auto state = said.find("paths.state");
    if (state == said.end()) return Config().paths.state;
    // "" keeps nothing: a copy at the usual place is from before that
    if (state->second.empty()) return {};
    return state->second[0] == '/' && text_problem(state->second, 256).empty() ? state->second : Config().paths.state;
}

StartConfig load_start_config(const std::string& path) {
    StartConfig out;
    auto text = read_config(path);
    Result<Config> config = text ? parse_config(*text, path, path) : Result<Config>(err(text.error()));
    if (config) {
        out.config = std::move(*config);
        out.text = std::move(*text);
        return out;
    }
    out.refused = config.error();
    State kept = load_state(state_path_in(text ? *text : std::string()), nullptr);
    if (kept.config_path != path) return out;
    auto last = parse_config(kept.config_text, path + " (the copy that last worked)", path);
    if (!last) return out;
    out.config = std::move(*last);
    out.text = kept.config_text;
    out.problem = "the config file is refused (" + out.refused + "): touch-to-osc runs on the copy of it that last worked" +
                  (kept.config_saved.empty() ? std::string() : ", saved " + kept.config_saved) + "; fix the file, then restart touch-to-osc";
    return out;
}

void ConfigFile::look(Worker& worker) {
    {
        std::lock_guard<std::mutex> lock(sh_->m);
        if (std::exchange(sh_->looking, true)) return;
    }
    const bool begun = worker.add([sh = sh_, path = path_] {
        {
            // so at most one more waits behind one that hangs
            std::lock_guard<std::mutex> lock(sh->m);
            sh->looking = false;
        }
        struct stat st{};
        const bool there = stat(path.c_str(), &st) == 0;
        std::optional<std::shared_ptr<const Config>> news;
        if (!there) {
            news = nullptr;
            st = {};
        } else if (!same_version(st, sh->seen)) {
            auto fresh = load_config(path);
            news = fresh ? std::make_shared<const Config>(std::move(*fresh)) : nullptr;
        }
        sh->seen = st;
        if (!news) return;
        std::lock_guard<std::mutex> lock(sh->m);
        sh->config = std::move(*news);
    });
    if (begun) return;
    std::lock_guard<std::mutex> lock(sh_->m);
    sh_->looking = false;
}

std::shared_ptr<const Config> ConfigFile::last() const {
    std::lock_guard<std::mutex> lock(sh_->m);
    return sh_->config;
}

}
