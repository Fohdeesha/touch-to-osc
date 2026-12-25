#pragma once

#include "config/config.h"
#include "core/worker.h"

#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <sys/stat.h>

namespace tto {

struct StartConfig {
    std::optional<Config> config;
    std::string text;
    std::string refused;
    std::string problem;
};

// a config file that is refused still says where the state is kept, and that is where its last good copy is
std::string state_path_in(const std::string& config_text);
StartConfig load_start_config(const std::string& path);

// Read on a worker's thread, so that a disk that hangs holds up nobody.
class ConfigFile {
public:
    explicit ConfigFile(std::string path) : path_(std::move(path)), sh_(std::make_shared<Shared>()) {}
    const std::string& path() const { return path_; }
    void look(Worker& worker);
    std::shared_ptr<const Config> last() const;

private:
    struct Shared {
        std::mutex m;
        bool looking = false;
        std::shared_ptr<const Config> config;
        struct stat seen{};
    };
    std::string path_;
    std::shared_ptr<Shared> sh_;
};

}
