#pragma once

#include "config/config.h"
#include "config/file_writer.h"
#include "config/kept_file.h"
#include "config/overrides.h"
#include "config/settings_file.h"
#include "config/start_config.h"
#include "core/clock.h"
#include "core/result.h"

#include <optional>
#include <string>
#include <vector>

namespace tto {

class SettingsStore {
public:
    SettingsStore(Config file, SavedSettings saved, const std::string& config_path, FileWriter& writer, KeptFile::Say say);

    const Config& now() const { return now_; }
    // the config file as it was at the start
    const Config& file() const { return file_; }
    const Overrides& overrides() const { return over_; }
    const std::string& config_path() const { return on_disk_.path(); }
    DeviceConfig as_listed(const std::string& id) const;
    std::string file_in_use() const { return saved_ ? store_.path() : std::string(); }
    bool can_save() const { return !store_.path().empty(); }

    struct Change {
        Overrides over;
        FileValues file_said;
        Config config;
        bool needs_restart = false;
        bool changes_nothing = false;
    };
    Result<Change> plan(Overrides over, const std::string& asker);
    void take(Change c, Nanos now);
    std::string text_with(const Change& c) const { return text(c.over, c.file_said); }
    void leave_to_next_run(Change c);
    std::string text_now() const { return text(over_, file_said_); }

    // a refused settings file is only set aside once this is the one touch-to-osc that runs
    void begin(Nanos now);
    // an edit of the config file counts at the next start, so what is saved goes by what the file says by then
    void look_at_config_file(Worker& files) { on_disk_.look(files); }
    const std::vector<std::string>& notes() const { return notes_; }
    const std::string& load_problem() const { return load_problem_; }
    KeptFile& store() { return store_; }
    const KeptFile& store() const { return store_; }
    void written(const FileWriter::Outcome& o, Nanos now);

private:
    std::string text(const Overrides& over, const FileValues& said) const { return over.empty() ? std::string() : settings_text(over, said, config_path()); }

    Config file_;
    Overrides over_;
    FileValues file_said_;
    Config now_;
    ConfigFile on_disk_;
    SavedSettings loaded_;
    std::vector<std::string> notes_;
    std::string load_problem_;
    bool saved_ = false;
    KeptFile store_;
};

}
