#include "control/settings_store.h"

#include "core/net.h"

#include <algorithm>
#include <set>
#include <utility>

namespace tto {

SettingsStore::SettingsStore(Config file, SavedSettings saved, const std::string& config_path, FileWriter& writer, KeptFile::Say say)
    : file_(std::move(file)),
      over_(saved.overrides),
      file_said_(saved.file_said),
      now_(apply_overrides(file_, over_)),
      on_disk_(config_path),
      loaded_(std::move(saved)),
      notes_(loaded_.notes),
      load_problem_(loaded_.problem),
      saved_(loaded_.file_exists && !loaded_.refused && !over_.empty()),
      store_(
          file_.paths.settings, {"saving the settings to", "changes made over OSC are lost at a restart"}, writer,
          [this] { return over_.empty() ? std::nullopt : std::optional<std::string>(text_now()); }, std::move(say)) {}

void SettingsStore::begin(Nanos now) {
    if (loaded_.refused) {
        set_aside(store_.path(), loaded_);
        load_problem_ = loaded_.problem;
    }
    if (loaded_.rewrite || (!over_.empty() && !loaded_.file_exists)) store_.changed(now);
    loaded_ = SavedSettings();
}

DeviceConfig SettingsStore::as_listed(const std::string& id) const {
    for (auto& d : listed_devices(file_, over_)) {
        if (d.id == id) return d;
    }
    return DeviceConfig();
}

Result<SettingsStore::Change> SettingsStore::plan(Overrides over, const std::string& asker) {
    Change c;
    // the config the next start reads, which may have been edited since this one
    const std::shared_ptr<const Config> on_disk = on_disk_.last();
    c.over = without_idle(std::move(over), {&file_, on_disk ? on_disk.get() : &file_});
    c.changes_nothing = c.over == over_;
    if (c.changes_nothing) return c;
    c.config = apply_overrides(file_, c.over);
    c.needs_restart = needs_restart(over_, c.over);
    const Config& to = c.config;
    if (to.devices.empty()) return err("that would leave no device");
    std::set<std::string> ids;
    for (const auto& d : to.devices) {
        if (!d.names_a_screen()) return err("device " + d.id + " would match nothing: it needs a usb id or a port");
        if (!ids.insert(d.id).second) return err("two devices would be called " + d.id);
    }
    if (!to.osc.open_to_any && to.osc.allowed_ips.empty()) return err("this would lock out every host: at least one must stay allowed");
    if (!to.allows(asker)) return err("this would lock out " + asker + ", the host sending this command");
    for (const auto& d : to.destinations) {
        if (to.osc.listen != now_.osc.listen && sends_to_itself(to.osc.listen, d.address))
            return err("touch-to-osc would listen on " + to.osc.listen.text() + " and send to itself there: " + d.address.text() +
                       " is a saved destination; remove that destination first");
    }
    c.file_said = file_said_;
    note_file_values(over_, c.over, on_disk ? *on_disk : file_, c.file_said);
    return c;
}

void SettingsStore::take(Change c, Nanos now) {
    bool turned_off = false;
    for (const auto& d : now_.devices) {
        const DeviceConfig* then = c.config.device(d.id);
        turned_off = turned_off || (d.enabled && then && !then->enabled);
    }
    over_ = std::move(c.over);
    file_said_ = std::move(c.file_said);
    now_ = std::move(c.config);
    // a screen turned off must stay off over a crash or a power cut
    store_.changed(now, turned_off);
}

void SettingsStore::leave_to_next_run(Change c) {
    over_ = std::move(c.over);
    file_said_ = std::move(c.file_said);
}

void SettingsStore::written(const FileWriter::Outcome& o, Nanos now) {
    if (o.result) saved_ = !o.removed;
    store_.written(o, now);
}

}
