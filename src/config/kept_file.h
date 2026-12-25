#pragma once

#include "config/file_writer.h"
#include "core/clock.h"
#include "core/log.h"
#include "core/result.h"

#include <functional>
#include <optional>
#include <string>

namespace tto {

std::string where_it_can_write(const Status& failed);

class KeptFile {
public:
    struct Words {
        std::string saving;    // "saving the settings to"
        std::string at_stake;  // "changes made over OSC are lost at a restart"
        log::Level level = log::Level::err;
    };
    using Contents = std::function<std::optional<std::string>()>;
    using Say = std::function<void(log::Level level, const std::string& text)>;

    KeptFile(std::string path, Words words, FileWriter& writer, Contents contents, Say say);

    const std::string& path() const { return path_; }
    void changed(Nanos now, bool at_once = false);
    void tick(Nanos now);
    void flush();
    bool is_dirty() const { return due_ != 0; }
    void written(const FileWriter::Outcome& o, Nanos now);
    std::string problem(Nanos now) const;

private:
    void save(Nanos now);

    std::string path_;
    Words words_;
    FileWriter& writer_;
    Contents contents_;
    Say say_;
    Nanos due_ = 0;
    Nanos last_ = 0;
    std::string problem_;
};

}
