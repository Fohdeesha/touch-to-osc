"""Settings changed over OSC: checked, applied, saved, forgotten."""

import os
import subprocess
import threading
import time

from harness import (BUILD, DAEMON_PORT, RESTART, RUN_DIR, TEST_VENDOR, Ctx, check, connected, device, exit_code, req, run_command, test, test_product)
from uinput import try_grab
import watch


@test()
def rotation_setting_restarts_reading_and_is_saved():
    with Ctx("setrot") as c:
        p = test_product()
        s = c.screen(p)
        d = c.daemon([device(p)], name="setrot")
        r = c.receiver()
        connected(r)
        s.touch(0, 1, 100, 100)
        s.frame()
        c1 = r.wait("/touch/t/down").args[0]
        m = r.mark()
        check(req(r, "/touch/device/t/rotation", 90) == ["ok", ""], "rotation refused")
        cancel = r.wait("/touch/t/cancel", since=m)
        check(cancel.args[:2] == [c1, "reconfigured"], "cancel %s" % cancel.args)
        r.wait("/touch/event", lambda x: x.args[0] == "device" and "map differently" in x.args[1], since=m)
        check(not try_grab(s.node), "the device was let go: a rotation must not reopen it")
        ev = r.wait("/touch/event", lambda x: x.args[0] == "settings", since=m)
        check(ev.args[1] == "t rotation 0 -> 90, from 127.0.0.1", "event %r" % ev.args[1])
        r.wait("/touch/device/t/rotation", lambda x: x.args == [90], since=m)
        r.wait("/touch/overrides", lambda x: x.args == ["device/t/rotation"], since=m)
        r.wait("/touch/settings_file", lambda x: x.args == [d.settings], since=m)
        check(not r.all(m, "/touch/device/t/state", lambda x: x.args == ["restarting"]), "a rotation restarted the device")
        m2 = r.mark()
        s.touch(0, 1, 150, 150)
        s.frame()
        r.none("/touch/t/down", during=0.3, since=m2)
        s.lift(0)
        s.frame()
        s.touch(0, 2, 0, 0)
        s.frame()
        down = r.wait("/touch/t/down", since=m2)
        check(abs(down.args[1] - 1) < 1e-3 and abs(down.args[2]) < 1e-3, "rotated down at %s" % down.args)
        with open(d.settings) as f:
            text = f.read()
        check("rotation = 90" in text, "settings file: %s" % text)
        s.lift(0)
        s.frame()
        check(d.stop() == 0, "exit code")
        c.daemons.remove(d)
        d2 = c.daemon([device(p)], name="setrot", keep_settings=True)
        m3 = r.mark()
        r.wait("/touch/device/t/rotation", lambda x: x.args == [90], since=m3, timeout=5)
        r.wait("/touch/overrides", lambda x: x.args == ["device/t/rotation"], since=m3)
        check("saved settings from" in d2.log_text(), "the banner does not mention the saved settings")
        m4 = r.mark()
        check(req(r, "/touch/settings/forget", "device/t/rotation") == ["ok", ""], "forget")
        r.wait("/touch/device/t/rotation", lambda x: x.args == [0], since=m4)
        r.wait("/touch/overrides", lambda x: x.args == [], since=m4)
        r.wait("/touch/settings_file", lambda x: x.args == [""], since=m4)
        check(not os.path.exists(d.settings), "the settings file is still there")


@test()
def bad_settings_are_refused_in_the_configs_words():
    with Ctx("setbad") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        cases = [
            (("/touch/device/t/rotation", 45), "rotation must be 0, 90, 180 or 270"),
            (("/touch/device/t/mirror", "z"), 'mirror must be "", "x", "y" or "xy"'),
            (("/touch/device/t/silence_ms", 10), "silence_ms must be 0 (off) or between 50 and 10000"),
            (("/touch/device/t/calibration", 1.0, 2.0, 3.0), "calibration must be six numbers [a, b, c, d, e, f] as in config.example.toml, each between -100 and 100, or none"),
            (("/touch/device/t/match_usb", "zz"), 'match_usb must be vendor:product in hex, like "0712:0009" (touch-to-osc --list shows it)'),
            (("/touch/device/t/aspect", 50.0), "aspect must be 0 (taken from the device) or between 0.1 and 10"),
            (("/touch/log_level", "loud"), "log_level must be crit, error, warning, notice, info or debug"),
            (("/touch/device/t/connected", 1), "connected is reported by touch-to-osc and cannot be set"),
            (("/touch/device/t/port", "3-3"), "port is reported by touch-to-osc and cannot be set: it is the screen read now; to choose which screen is read, set match_usb, match_serial or match_port"),
            (("/touch/device/t/rotate", 90), "unknown address (did you mean /touch/device/t/rotation?)"),
            (("/touch/restrat",), "unknown address (did you mean /touch/restart?)"),
            (("/touch/health", "ok"), "health is reported by touch-to-osc and cannot be set"),
            (("/touch/allowed_ips", "10.0.0.1"), "allowed_ips is changed with /touch/allowed_ips/add and /touch/allowed_ips/remove"),
            (("/touch2/ping",), "unknown address: every address here starts with /touch/"),
            (("/touch/allowed_ips/add", "nowhere"), "'nowhere' is not an IPv4 address"),
            (("/touch/saved_destinations/add", "1.2.3.4"), 'the destination must be an IPv4 address and a port, like "192.168.1.27:9481"'),
            (("/touch/settings/forget", "device/t/rotation"), "nothing is saved for device/t/rotation"),
            (("/touch/device/t/match_usb", ""), "device t would match nothing: it needs a usb id or a port"),
        ]
        for address_args, why in cases:
            got = req(r, *address_args)
            check(got == ["refused", why], "%s -> %s" % (address_args, got))
        r.none("/touch/event", lambda x: x.args[0] == "settings", during=0.2, since=0)
        check(not os.path.exists(d.settings), "a refused change was saved")


@test()
def a_host_cannot_lock_itself_out():
    with Ctx("lockout") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)], allowed=("127.0.0.1", "10.0.0.9"))
        r = c.receiver()
        connected(r)
        got = req(r, "/touch/allowed_ips/remove", "127.0.0.1")
        check(got == ["refused", "this would lock out 127.0.0.1, the host sending this command"], "own address: %s" % got)
        m = r.mark()
        check(req(r, "/touch/allowed_ips/add", "10.9.8.7") == ["ok", ""], "add")
        r.wait("/touch/allowed_ips", lambda x: x.args == ["127.0.0.1", "10.0.0.9", "10.9.8.7"], since=m)
        r.wait("/touch/overrides", lambda x: x.args == ["allowed_ips"], since=m)
        check(req(r, "/touch/allowed_ips/add", "10.9.8.7") == ["refused", "10.9.8.7 is already allowed"], "twice")
        m = r.mark()
        check(req(r, "/touch/allowed_ips/remove", "10.9.8.7") == ["ok", ""], "remove")
        r.wait("/touch/allowed_ips", lambda x: x.args == ["127.0.0.1", "10.0.0.9"], since=m)
        r.wait("/touch/overrides", lambda x: x.args == [], since=m)
        check(req(r, "/touch/allowed_ips/remove", "10.0.0.9") == ["ok", ""], "remove the other")
        got = req(r, "/touch/allowed_ips/remove", "127.0.0.1")
        check(got == ["refused", "this would lock out every host: at least one must stay allowed"], "last address: %s" % got)


@test()
def a_saved_destination_added_over_osc_gets_touches():
    with Ctx("setdest") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        plain = c.receiver(subscribe=False)
        m = r.mark()
        check(req(r, "/touch/saved_destinations/add", "127.0.0.1:%d" % plain.port, 1, 0) == ["ok", ""], "add")
        r.wait("/touch/saved_destinations", lambda x: x.args == ["127.0.0.1:%d touches" % plain.port], since=m)
        plain.wait("/touch/alive", timeout=2.5)
        s.touch(0, 1, 10, 10)
        s.frame()
        plain.wait("/touch/t/down")
        check(not plain.all(0, "/touch/health"), "a touches-only destination got the status")
        check(req(r, "/touch/saved_destinations/remove", "127.0.0.1:%d" % plain.port) == ["ok", ""], "remove")
        m2 = plain.mark()
        s.lift(0)
        s.frame()
        plain.none("/touch/t/up", during=0.3, since=m2)


@test()
def label_and_silence_apply_without_a_restart():
    with Ctx("setlive") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        s.touch(0, 1, 10, 10)
        s.frame()
        c1 = r.wait("/touch/t/down").args[0]
        m = r.mark()
        check(req(r, "/touch/device/t/label", "front screen") == ["ok", ""], "label")
        r.wait("/touch/device/t/label", lambda x: x.args == ["front screen"], since=m)
        check(req(r, "/touch/device/t/silence_ms", 200) == ["ok", ""], "silence")
        cancel = r.wait("/touch/t/cancel", since=m, timeout=2)
        check(cancel.args[:2] == [c1, "device silent"], "the held contact ended %s" % cancel.args)
        check(not r.all(m, "/touch/device/t/state", lambda x: x.args == ["restarting"]), "a live setting restarted the device")


@test()
def enabled_is_saved_and_forget_all_restores_the_config():
    with Ctx("setenabled") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)], name="setenabled")
        r = c.receiver()
        connected(r)
        check(req(r, "/touch/device/t/enabled", 0) == ["ok", ""], "off")
        check(req(r, "/touch/log_level", "debug") == ["ok", ""], "log level")
        check(d.stop() == 0, "exit code")
        c.daemons.remove(d)
        c.daemon([device(p)], name="setenabled", keep_settings=True)
        m = r.mark()
        r.wait("/touch/device/t/state", lambda x: x.args == ["disabled"], since=m, timeout=5)
        r.wait("/touch/log_level", lambda x: x.args == ["debug"], since=m)
        r.wait("/touch/overrides", lambda x: sorted(x.args) == ["device/t/enabled", "log_level"], since=m)
        m = r.mark()
        check(req(r, "/touch/settings/forget") == ["ok", ""], "forget all")
        r.wait("/touch/device/t/state", lambda x: x.args == ["ok"], since=m)
        r.wait("/touch/log_level", lambda x: x.args == ["info"], since=m)
        r.wait("/touch/overrides", lambda x: x.args == [], since=m)


@test()
def match_port_moves_reading_to_another_screen():
    with Ctx("setport") as c:
        p = test_product()
        a = c.screen(p, phys="tto-pa-%d" % os.getpid())
        b = c.screen(p, phys="tto-pb-%d" % os.getpid())
        c.daemon([device(p, port="tto-pa-%d" % os.getpid())])
        r = c.receiver()
        connected(r)
        a.touch(0, 7, 50, 50)
        a.frame()
        held = r.wait("/touch/t/down").args[0]
        m = r.mark()
        check(req(r, "/touch/device/t/match_port", "tto-pb-%d" % os.getpid()) == ["ok", ""], "port")
        cancel = r.wait("/touch/t/cancel", since=m)
        check(cancel.args[:2] == [held, "reconfigured"], "cancel %s" % cancel.args)
        a.lift(0)
        a.frame()
        r.wait("/touch/device/t/state", lambda x: x.args == ["restarting"], since=m)
        r.wait("/touch/device/t/state", lambda x: x.args == ["ok"], since=m, timeout=3)
        m2 = r.mark()
        a.touch(0, 1, 10, 10)
        a.frame()
        r.none("/touch/t/down", during=0.3, since=m2)
        b.touch(0, 1, 10, 10)
        b.frame()
        r.wait("/touch/t/down", since=m2)


@test()
def grab_setting_lets_go_of_the_device():
    with Ctx("setgrab") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        r.wait("/touch/device/t/grabbed", lambda x: x.args == [1])
        s.touch(0, 1, 100, 100)
        s.frame()
        cid = r.wait("/touch/t/down").args[0]
        m = r.mark()
        check(req(r, "/touch/device/t/grab", 0) == ["ok", ""], "grab 0")
        check(r.wait("/touch/t/cancel", since=m).args[:2] == [cid, "reconfigured"], "the contact that was down: %s" % r.all(m, "/touch/t/cancel"))
        r.wait("/touch/device/t/grab", lambda x: x.args == [0], since=m)
        r.wait("/touch/device/t/grabbed", lambda x: x.args == [0], since=m, timeout=RESTART)
        check(try_grab(s.node), "the device is still held")
        s.touch(0, 1, 120, 120)
        s.frame()
        r.none("/touch/t/down", during=0.3, since=m)
        s.lift(0)
        s.frame()


@test()
def a_refused_settings_file_is_set_aside():
    with Ctx("setrefused") as c:
        p = test_product()
        c.screen(p)
        os.makedirs(RUN_DIR, exist_ok=True)
        path = os.path.join(RUN_DIR, "setrefused-settings.toml")
        for f in (path, path + ".refused"):
            if os.path.exists(f):
                os.remove(f)
        with open(path, "w") as f:
            f.write("[device.t]\nrotation = 45\n")
        cfg = os.path.join(RUN_DIR, "setrefused-check.toml")
        with open(cfg, "w") as f:
            f.write('[osc]\nallowed_ips = ["127.0.0.1"]\n[paths]\nsettings = "%s"\nstate = ""\n[[device]]\nid = "t"\nusb = "%04x:%04x"\n' % (path, TEST_VENDOR, p))
        chk = run_command([os.path.join(BUILD, "touch-to-osc"), "--check-config=" + cfg], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True)
        check(chk.returncode == 5 and "device.t.rotation: must be 0, 90, 180 or 270" in chk.stdout, "--check-config said %d: %s" % (chk.returncode, chk.stdout))
        c.daemon([device(p)], name="setrefused", keep_settings=True)
        r = c.receiver()
        connected(r)
        r.wait("/touch/health", lambda x: x.args == ["warning"])
        reasons = r.wait("/touch/reasons", lambda x: any("settings file was refused" in a for a in x.args)).args
        check(any("device.t.rotation: must be 0, 90, 180 or 270" in a and ".refused" in a for a in reasons), "reasons %s" % reasons)
        check(os.path.exists(path + ".refused") and not os.path.exists(path), "the file was not set aside")
        r.wait("/touch/device/t/rotation", lambda x: x.args == [0])


@test()
def an_unchanged_setting_is_neither_saved_nor_reported():
    with Ctx("setsame") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        m = r.mark()
        check(req(r, "/touch/device/t/rotation", 0) == ["ok", ""], "same value")
        check(req(r, "/touch/settings/forget") == ["ok", ""], "forget nothing")
        r.none("/touch/event", lambda x: x.args[0] == "settings", during=1.5, since=m)
        check(not os.path.exists(d.settings), "an unchanged value was saved")
        m = r.mark()
        check(req(r, "/touch/device/t/rotation", 90) == ["ok", ""], "rotation 90")
        r.wait("/touch/overrides", lambda x: x.args == ["device/t/rotation"], since=m)
        m = r.mark()
        check(req(r, "/touch/device/t/rotation", 0) == ["ok", ""], "back to the config file's 0")
        r.wait("/touch/overrides", lambda x: x.args == [], since=m)
        deadline = time.time() + 3
        while os.path.exists(d.settings) and time.time() < deadline:
            time.sleep(0.05)
        check(not os.path.exists(d.settings), "the settings file stayed after the only saved setting went back to the config file's value")


@test()
def a_burst_of_settings_is_saved_and_reported_sparingly():
    with Ctx("setburst") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        inodes = set()
        stop = [False]

        def watch_file():
            while not stop[0]:
                try:
                    st = os.stat(d.settings)
                    inodes.add((st.st_ino, st.st_mtime_ns))
                except OSError:
                    pass
                time.sleep(0.001)

        t = threading.Thread(target=watch_file, daemon=True)
        t.start()
        m = r.mark()
        for batch in range(4):
            msgs = [watch.encode("/touch/device/t/label", "label %d" % (batch * 50 + k)) for k in range(50)]
            r.sock.sendto(watch.encode_bundle(msgs), ("127.0.0.1", DAEMON_PORT))
        r.wait("/touch/device/t/label", lambda x: x.args == ["label 199"], since=m, timeout=3)
        time.sleep(2.5)
        stop[0] = True
        t.join()
        with open(d.settings) as f:
            text = f.read()
        check("label 199" in text, "the last label was not saved: %s" % text)
        check(len(inodes) <= 2, "the settings file was rewritten %d times for one burst" % len(inodes))
        events = r.all(m, "/touch/event", lambda x: x.args[0] == "settings")
        check(len(events) <= 12, "%d settings events for one burst" % len(events))
        check(any("came too fast" in e.args[1] for e in events), "no summary of the suppressed events: %s" % [e.args for e in events[-3:]])
        r.wait("/touch/alive", lambda x: x.at > time.time() - 1.5, timeout=2)


@test()
def a_removed_failing_destination_clears_the_warning():
    with Ctx("setfail") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        m = r.mark()
        check(req(r, "/touch/saved_destinations/add", "192.0.2.1:9") == ["ok", ""], "add")
        r.wait("/touch/reasons", lambda x: any("sending to 192.0.2.1:9 fails" in a for a in x.args), since=m, timeout=3)
        m = r.mark()
        check(req(r, "/touch/saved_destinations/remove", "192.0.2.1:9") == ["ok", ""], "remove")
        r.wait("/touch/health", lambda x: x.args == ["ok"], since=m, timeout=3)


@test()
def the_disabled_reason_says_where_it_came_from():
    with Ctx("offreason") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p, enabled=False)])
        r = c.receiver()
        r.wait("/touch/device/t/reason", lambda x: "in the config file (enabled = false)" in x.args[0], timeout=3)
        r.wait("/touch/health", lambda x: x.args == ["ok"], timeout=3)
        m = r.mark()
        check(req(r, "/touch/device/t/enabled", 1) == ["ok", ""], "on")
        r.wait("/touch/device/t/state", lambda x: x.args == ["ok"], since=m)
    with Ctx("offreason2") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        m = r.mark()
        check(req(r, "/touch/device/t/enabled", 0) == ["ok", ""], "off")
        r.wait("/touch/device/t/reason", lambda x: "by a saved setting" in x.args[0] and "/touch/device/t/enabled 1" in x.args[0], since=m)


@test()
def a_screen_that_is_away_is_turned_on_by_forgetting_its_settings():
    with Ctx("forgetaway") as c:
        here = test_product()
        c.screen(here)
        c.daemon([device(test_product())])
        r = c.receiver()
        r.wait("/touch/device/t/state", lambda x: x.args == ["not connected"], timeout=4)
        m = r.mark()
        check(req(r, "/touch/device/t/match_usb", "7470:%04x" % here) == ["ok", ""], "match_usb")
        connected(r, since=m)
        check(req(r, "/touch/device/t/enabled", 0) == ["ok", ""], "off")
        r.wait("/touch/device/t/enabled", lambda x: x.args == [0], since=m)
        # back to the screen that is not here, and on, both in one step
        m = r.mark()
        check(req(r, "/touch/settings/forget", "device/t") == ["ok", ""], "forget")
        r.wait("/touch/device/t/enabled", lambda x: x.args == [1], since=m, timeout=RESTART)
        r.wait("/touch/device/t/state", lambda x: x.args == ["not connected"], since=m)


@test()
def text_settings_must_be_ascii():
    with Ctx("ascii") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        got = req(r, "/touch/device/t/label", "Bühne")
        check(got == ["refused", "label may only use printable ASCII characters"], "got %s" % got)


@test()
def a_refused_settings_file_keeps_a_screen_turned_off():
    with Ctx("keepoff") as c:
        p = test_product()
        c.screen(p)
        os.makedirs(RUN_DIR, exist_ok=True)
        path = os.path.join(RUN_DIR, "keepoff-settings.toml")
        for f in (path, path + ".refused"):
            if os.path.exists(f):
                os.remove(f)
        with open(path, "w") as f:
            f.write("[device.t]\nenabled = false\nrotation = 45\n")
        c.daemon([device(p)], name="keepoff", keep_settings=True)
        r = c.receiver()
        r.wait("/touch/device/t/state", lambda x: x.args == ["disabled"], timeout=3)
        reasons = r.wait("/touch/reasons", lambda x: any("stays turned off" in a for a in x.args)).args
        check(any("set aside" in a for a in reasons), "reasons %s" % reasons)
        r.wait("/touch/settings_file", lambda x: x.args == [path], timeout=3)
        with open(path) as f:
            check("enabled = false" in f.read(), "the kept setting was not saved again")


@test()
def a_settings_write_stuck_on_the_disk_never_holds_up_the_heartbeat():
    with Ctx("stuckdisk") as c:
        p = test_product()
        s = c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        tmp = "%s.tmp.%d" % (d.settings, d.proc.pid)
        os.mkfifo(tmp)
        try:
            m = r.mark()
            check(req(r, "/touch/device/t/label", "stuck") == ["ok", ""], "label")
            time.sleep(1)
            for k in range(10):
                t0 = time.time()
                s.touch(0, k + 1, 100 + k, 100)
                s.frame()
                r.wait("/touch/t/down", lambda x, n=k: len(r.all(m, "/touch/t/down")) > n, since=m, timeout=1)
                s.lift(0)
                s.frame()
                r.wait("/touch/t/up", lambda x, n=k: len(r.all(m, "/touch/t/up")) > n, since=m, timeout=1)
                check(time.time() - t0 < 0.5, "a touch took %.2f s while a settings write is stuck" % (time.time() - t0))
                time.sleep(0.25)
            check(len(r.all(m, "/touch/t/up")) == 10, "touches while a settings write is stuck: %s" % r.all(m, "/touch/t/up"))
            check(not os.path.exists(d.settings), "the settings write was not stuck: the test proved nothing")
            time.sleep(0.5)
            alive = r.all(m, "/touch/alive")
            gaps = [b.at - a.at for a, b in zip(alive, alive[1:])]
            check(len(alive) >= 3 and max(gaps) < 1.5, "%d alives while a settings write is stuck, gaps %s" % (len(alive), gaps))
            r.wait("/touch/device/t/label", lambda x: x.args == ["stuck"], since=m)
        finally:
            fd = os.open(tmp, os.O_RDONLY | os.O_NONBLOCK)
            time.sleep(0.5)
            os.close(fd)


@test()
def a_config_edit_made_after_a_setting_was_saved_over_osc_wins_at_the_next_start():
    with Ctx("newer") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)], name="newer")
        r = c.receiver()
        connected(r)
        check(req(r, "/touch/device/t/rotation", 90) == ["ok", ""], "rotation")
        check(req(r, "/touch/allowed_ips/add", "10.0.0.5") == ["ok", ""], "allowed host")
        check(d.stop() == 0, "the first daemon's exit code")
        r.close()
        d2 = c.daemon([device(p, rotation=180)], name="newer", keep_settings=True, allowed=("127.0.0.1", "10.0.0.9"))
        r2 = c.receiver()
        connected(r2)
        r2.wait("/touch/device/t/rotation", lambda x: x.args == [180])
        r2.wait("/touch/allowed_ips", lambda x: x.args == ["127.0.0.1", "10.0.0.9", "10.0.0.5"])
        r2.wait("/touch/overrides", lambda x: x.args == ["allowed_ips"])
        check("device/t/rotation: the config file changed from 0 to 180 after 90 was saved over OSC, so the config file's 180 applies now" in d2.log_text(),
              "no note in the log")
        check("10.0.0.9, 10.0.0.5" in d2.log_text(), "the start banner does not list the allowed hosts")


@test()
def forgetting_every_setting_cannot_lock_out_the_host_that_asks_even_when_it_restarts():
    with Ctx("forgetlock") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        check(req(r, "/touch/allowed_ips/add", "127.0.0.2") == ["ok", ""], "allow the second host")
        other = c.receiver(host="127.0.0.2")
        other.target = ("127.0.0.1", DAEMON_PORT)
        other.wait("/touch/osc_api", timeout=5)
        run1 = r.wait("/touch/alive", timeout=2.5).args[1]
        m = r.mark()
        check(req(r, "/touch/devices/add", "b", "7470:0001", "")[0] == "ok", "add a device")
        r.wait("/touch/alive", lambda x: x.args[1] != run1, since=m, timeout=RESTART)
        run2 = r.wait("/touch/alive", since=r.mark(), timeout=2.5).args[1]
        other.wait("/touch/alive", lambda x: x.args[1] == run2, timeout=5)
        mo = other.mark()
        got = req(other, "/touch/settings/forget")
        check(got == ["refused", "this would lock out 127.0.0.2, the host sending this command"], "forget from the host only a saved setting allows: %s" % got)
        other.none("/touch/bye", during=1.2, since=mo)
        check(all(x.args[1] == run2 for x in other.all(mo, "/touch/alive")), "it restarted all the same")
        m = r.mark()
        got = req(r, "/touch/settings/forget")
        check(got[0] == "ok", "forget from a host the config file allows: %s" % got)
        r.wait("/touch/alive", lambda x: x.args[1] != run2, since=m, timeout=RESTART)
        r.wait("/touch/devices", lambda x: x.args == ["t"], since=m, timeout=3)


@test()
def a_settings_file_too_damaged_to_parse_still_keeps_a_screen_turned_off():
    with Ctx("keepoff2") as c:
        p = test_product()
        c.screen(p)
        path = os.path.join(RUN_DIR, "keepoff2-settings.toml")
        for f in (path, path + ".refused"):
            if os.path.exists(f):
                os.remove(f)
        with open(path, "w") as f:
            f.write('log_level = "debug"\n\n[device.other]\nenabled = false\n\n[device.t]\nrotation = 90\n  enabled = false   # as saved\n\n[device.t\ncut off he')
        c.daemon([device(p)], name="keepoff2", keep_settings=True)
        r = c.receiver()
        r.wait("/touch/device/t/state", lambda x: x.args == ["disabled"], timeout=3)
        reasons = r.wait("/touch/reasons", lambda x: any("stays turned off" in a for a in x.args)).args
        check(any("set aside" in a for a in reasons), "reasons %s" % reasons)
        check(r.all(0, "/touch/device/t/rotation")[-1].args == [0], "a setting other than turned off came out of the damaged file")


@test()
def turning_a_screen_off_is_saved_at_once():
    with Ctx("offnow") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        tmp = "%s.tmp.%d" % (d.settings, d.proc.pid)
        check(req(r, "/touch/device/t/enabled", 0) == ["ok", ""], "turn it off")
        deadline = time.time() + 0.2
        begun = False
        while not begun and time.time() < deadline:
            begun = os.path.exists(tmp) or os.path.exists(d.settings)
            time.sleep(0.002)
        check(begun, "the save of a screen turned off had not begun 200 ms after the answer: a power cut then turns it back on")
        deadline = time.time() + 5
        while time.time() < deadline and not (os.path.exists(d.settings) and "enabled = false" in open(d.settings).read()):
            time.sleep(0.02)
        check("enabled = false" in open(d.settings).read(), "the settings file: %s" % open(d.settings).read())


@test()
def without_a_settings_file_changes_count_until_a_restart_and_none_needs_one():
    with Ctx("nofile") as c:
        p = test_product()
        c.screen(p)
        cfg = os.path.join(RUN_DIR, "nofile.toml")
        d = c.daemon([device(p)], name="nofile")
        d.stop()
        c.daemons.remove(d)
        with open(cfg) as f:
            text = f.read()
        with open(cfg, "w") as f:
            f.write(text.replace('settings = "%s"' % d.settings, 'settings = ""'))
        proc = subprocess.Popen([os.path.join(BUILD, "touch-to-osc"), "--config=" + cfg], stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
        try:
            r = c.receiver()
            connected(r)
            check(req(r, "/touch/device/t/label", "for now") == ["ok", ""], "label")
            r.wait("/touch/device/t/label", lambda x: x.args == ["for now"])
            r.wait("/touch/settings_file", lambda x: x.args == [""])
            got = req(r, "/touch/devices/add", "b", "7470:0001", "")
            check(got[0] == "refused" and "paths.settings is empty" in got[1], "a device that could not be saved: %s" % got)
            m = r.mark()
            check(req(r, "/touch/restart") == ["ok", ""], "restart")
            r.wait("/touch/device/t/label", lambda x: x.args == ["t"], since=m, timeout=6)
        finally:
            proc.terminate()
            rc = exit_code(proc, 10)
        check(rc == 0, "exit code %s" % rc)
