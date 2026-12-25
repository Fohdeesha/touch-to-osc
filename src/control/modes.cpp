#include "control/modes.h"

#include <cstdio>

namespace tto {

void Modes::apply(Nanos now) {
    for (size_t i = 0; i < screens_.size(); ++i)
        screens_.set_mode(i, calibrations_[i].until > now ? ReadMode::calibrate : identify_until_ > now ? ReadMode::identify : ReadMode::touches);
}

std::string Modes::busy(Nanos now, std::optional<size_t> but) const {
    for (size_t i = 0; i < calibrations_.size(); ++i) {
        const std::string& id = device(i).id;
        if (i != but && calibrations_[i].until > now) return id + " is being calibrated: end that first (" + address("device/" + id + "/calibrate") + " 0)";
    }
    return {};
}

Status Modes::identify(int seconds, const Address& asker, Nanos now) {
    if (std::string b = busy(now); seconds && !b.empty()) return err(b);
    const bool was = identify_until_ > now;
    identify_until_ = seconds ? now + seconds * kSec : 0;
    if (seconds) identify_asker_ = asker;
    apply(now);
    if (seconds && !was)
        events_.say("identify", log::Level::notice, "identify",
                    "identifying screens for " + std::to_string(seconds) + " s, as asked by " + asker.ip +
                        ": touches are paused; each screen touched is reported");
    if (!seconds && was)
        events_.say("identify", log::Level::notice, "identify", "identifying screens ended, as asked by " + asker.ip + "; touches go out again");
    return {};
}

Status Modes::calibrate(size_t screen, int seconds, const Address& asker, Nanos now) {
    if (seconds && identify_until_ > now) return err("screens are being identified: end that first (" + address("identify") + " 0)");
    if (std::string b = busy(now, screen); seconds && !b.empty()) return err(b);
    const DeviceConfig& d = device(screen);
    Calibration& c = calibrations_[screen];
    const bool was = c.until > now;
    c.until = seconds ? now + seconds * kSec : 0;
    c.asker = asker;
    apply(now);
    if (seconds && !was)
        events_.say(d.id + "/calibrate", log::Level::notice, "calibrate",
                    d.label + ": guided calibration for " + std::to_string(seconds) + " s, as asked by " + asker.ip +
                        ": its touches are paused; each touch is reported",
                    d.id);
    if (!seconds && was)
        events_.say(d.id + "/calibrate", log::Level::notice, "calibrate", d.label + ": guided calibration ended, as asked by " + asker.ip, d.id);
    return {};
}

bool Modes::expire(Nanos now) {
    bool any = false;
    if (identify_until_ && now >= identify_until_) {
        any = true;
        identify_until_ = 0;
        events_.say("identify", log::Level::notice, "identify", "identifying screens ended: its time ran out; touches go out again");
    }
    for (size_t i = 0; i < calibrations_.size(); ++i) {
        if (!calibrations_[i].until || now < calibrations_[i].until) continue;
        any = true;
        calibrations_[i].until = 0;
        const DeviceConfig& d = device(i);
        events_.say(d.id + "/calibrate", log::Level::notice, "calibrate", d.label + ": guided calibration ended: its time ran out; touches go out again", d.id);
    }
    if (any) apply(now);
    return any;
}

void Modes::touched(size_t screen, const ModeTouch& t, Nanos now) {
    const DeviceConfig& d = device(screen);
    Calibration& c = calibrations_[screen];
    if (t.down && c.until > now) c.down[t.contact] = c.asker;
    if (const auto known = c.down.find(t.contact); known != c.down.end()) {
        const Address asker = known->second;
        if (!t.down) c.down.erase(known);
        receivers_.tell({address("device/" + d.id + "/calibration/touch"), {t.contact, std::string(t.down ? "down" : "up"), t.u, t.v}}, &asker);
        return;
    }
    if (!t.down || identify_until_ <= now) return;
    const std::string port = screens_.info(screen).port;
    char at[48];
    std::snprintf(at, sizeof at, "%.2f, %.2f", double(t.x), double(t.y));
    events_.say(d.id + "/identify", log::Level::notice, "identify", d.label + (port.empty() ? "" : " (port " + port + ")") + " was touched at " + at, d.id);
    receivers_.tell({address("identified"), {d.id, d.label, port, t.x, t.y}}, &identify_asker_);
}

}
