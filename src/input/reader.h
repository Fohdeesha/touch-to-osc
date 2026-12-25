#pragma once

#include "config/config.h"
#include "core/fd.h"
#include "core/folder_watch.h"
#include "core/log.h"
#include "core/thread.h"
#include "input/claims.h"
#include "input/link.h"
#include "input/mapping.h"
#include "input/probe.h"
#include "input/touch_device.h"
#include "input/touch_out.h"
#include "input/tracker.h"

#include <string>

namespace tto {

// Every contact it announces it also ends, with one `up` or one `cancel`, whatever happens to the screen, its settings or the process.
class DeviceReader {
public:
    DeviceReader(DeviceConfig cfg, size_t index, ReaderLink& link, ScreenClaims& claims, TouchOut& out, SysPaths paths = SysPaths());
    ~DeviceReader();
    DeviceReader(const DeviceReader&) = delete;
    DeviceReader& operator=(const DeviceReader&) = delete;

    void start();
    bool ends_within(Nanos max) { return thread_.ends_within(max); }

private:
    void run();
    void wait_for_change(int timeout_ms);
    void recover(const char* what);

    bool open_screen();
    void say_nothing_matches(const std::vector<NodeInfo>& nodes);
    void say_cannot_open(const NodeInfo& n, int error);

    void session();
    void begin_session();
    void hear_first_reports();
    bool turn();
    bool take_orders();
    bool read_frames();
    bool wait_out_foreign_hold(bool input, bool timed_out);
    int wait_ms() const;
    bool unheld() const { return !cfg_.grab && state_ == DevState::ok; }

    void on_frame(Nanos at);
    void on_resync();
    void on_released();
    void end_if_silent();
    void look_for_foreign_hold(bool input, bool timed_out);
    void foreign_hold();
    void lost(int error);
    void close_screen();

    int cancel(const char* reason);
    void send(int n, Nanos at);
    void report_paused(int n);
    void publish_active();

    void pull_config();
    void apply_enabled();
    void apply_mode();

    void set_state(DevState st, const std::string& reason);
    void publish_state(DevState st, const std::string& reason);
    void publish_gone(DevState st, const std::string& reason);
    void publish_info();
    void notify() { wake(link_.notify_fd); }
    void event(EventKind kind, log::Level level, const std::string& text);
    void event_with_count(EventKind kind, log::Level level, const std::string& text, int cancelled, const std::string& after = std::string());

    DeviceConfig cfg_;
    size_t index_;
    ReaderLink& link_;
    ScreenClaims& claims_;
    TouchOut& out_;
    SysPaths paths_;
    FolderWatch folder_;

    TouchDevice device_;
    std::string node_;
    ContactTracker tracker_;
    Mapping mapping_;
    TouchEvent events_[kMaxFrameEvents];
    int32_t frame_ = 0;
    uint32_t cfg_gen_ = 0;
    bool enabled_ = true;
    ReadMode mode_ = ReadMode::touches;

    Nanos session_began_ = 0;
    Nanos last_frame_ = 0;
    Nanos frame_before_ = 0;
    bool touched_ = false;

    DevState state_ = DevState::starting;
    std::string reason_;
    DevInfo info_;
    Nanos refused_since_ = 0;
    bool was_read_ = false;
    bool hold_doubt_ = false;
    bool went_quiet_ = false;
    int32_t quiet_tracking_[kMaxSlots] = {};
    bool hinted_quiet_ = false;
    bool hinted_aspect_ = false;

    Thread thread_;
};

}
