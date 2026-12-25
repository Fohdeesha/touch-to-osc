"""Finding, holding, losing and telling apart screens; identify and calibrate."""

import contextlib
import fcntl
import os
import stat
import subprocess
import threading
import time

from harness import (DAEMON_PORT, MEASURED, RESTART, RUN_DIR, TEST_VENDOR, Ctx, Daemon, Failure, OpenFolder, check, connected, device,
                     reads_a_screen, req, test, test_product)
from uinput import EVIOCGRAB, try_grab


@test()
def hotplug_connects_and_reconnects():
    with Ctx("hotplug") as c:
        p = test_product()
        c.daemon([device(p)])
        r = c.receiver()
        r.wait("/touch/device/t/state", lambda m: m.args == ["not connected"], timeout=3)
        r.wait("/touch/health", lambda m: m.args == ["fault"], timeout=2)
        s = c.screen(p)
        connected(r, timeout=4)
        r.wait("/touch/health", lambda m: m.args == ["ok"], timeout=2)
        s.touch(0, 1, 100, 100)
        s.frame()
        c1 = r.wait("/touch/t/down").args[0]
        s.lift(0)
        s.frame()
        m = r.mark()
        s.destroy()
        connected(r, value=0, since=m)
        m = r.mark()
        s2 = c.screen(p)
        connected(r, timeout=4, since=m)
        s2.touch(0, 1, 100, 100)
        s2.frame()
        c2 = r.wait("/touch/t/down", since=m).args[0]
        check(c2 > c1, "contact ids went backwards after a reconnect")


@test()
def disable_cancels_and_enable_waits_for_a_lift():
    with Ctx("disable") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        s.touch(0, 1, 100, 100)
        s.frame()
        c1 = r.wait("/touch/t/down").args[0]
        r.send("/touch/request", 1, "/touch/device/t/enabled", 0)
        r.wait("/touch/reply", lambda m: m.args == [1, "ok", ""])
        cancel = r.wait("/touch/t/cancel")
        check(cancel.args[:2] == [c1, "device disabled"], "cancel %s" % cancel.args)
        r.wait("/touch/device/t/enabled", lambda m: m.args == [0])
        r.wait("/touch/device/t/state", lambda m: m.args == ["disabled"])
        r.wait("/touch/health", lambda m: m.args == ["warning"])
        m = r.mark()
        s.touch(0, 1, 200, 200)
        s.frame()
        s.lift(0)
        s.frame()
        s.touch(0, 3, 250, 250)
        s.frame()
        r.none("/touch/t/move", during=0.3, since=m)
        r.none("/touch/t/down", during=0.01, since=m)
        r.send("/touch/device/t/enabled", 1)
        r.wait("/touch/device/t/enabled", lambda x: x.args == [1], since=m)
        s.touch(0, 3, 300, 300)
        s.frame()
        r.none("/touch/t/move", during=0.3, since=m)
        r.none("/touch/t/down", during=0.01, since=m)
        s.lift(0)
        s.frame()
        s.touch(0, 4, 400, 400)
        s.frame()
        r.wait("/touch/t/down", since=m)


@test()
def grab_holds_the_device():
    with Ctx("grab") as c:
        p = test_product()
        s = c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        r.wait("/touch/device/t/grabbed", lambda m: m.args == [1])
        check(not try_grab(s.node), "another program could grab the device while the daemon holds it")
        d.stop()
        c.daemons.remove(d)
        check(try_grab(s.node), "the grab outlived the daemon")
        c.daemon([device(p, grab=False)])
        r.wait("/touch/device/t/grabbed", lambda m: m.args == [0], since=r.mark(), timeout=4)
        check(try_grab(s.node), "grab = false still holds the device")


@test()
def foreign_grab_is_a_fault_with_the_reason():
    with Ctx("foreigngrab") as c:
        p = test_product()
        s = c.screen(p)
        fd = os.open(s.node, os.O_RDONLY | os.O_NONBLOCK)
        fcntl.ioctl(fd, EVIOCGRAB, 1)
        try:
            c.daemon([device(p)])
            r = c.receiver()
            r.wait("/touch/device/t/state", lambda m: m.args == ["grab refused"], timeout=4)
            reason = r.wait("/touch/device/t/reason", lambda m: m.args[0] != "").args[0]
            check("another program holds" in reason and "stop that program" in reason, "reason %r" % reason)
            r.wait("/touch/health", lambda m: m.args == ["fault"])
        finally:
            os.close(fd)
        try:
            r.wait("/touch/device/t/state", lambda m: m.args == ["ok"], timeout=8)
        except Failure:
            raise Failure("not read again 8 s after the other program let go; states %s, reasons %s"
                          % ([x.args for x in r.all(0, "/touch/device/t/state")], [x.args for x in r.all(0, "/touch/device/t/reason")][-3:]))
        s.touch(0, 1, 10, 10)
        s.frame()
        r.wait("/touch/t/down")


@test()
def a_screen_let_go_by_another_program_is_read_afresh():
    with Ctx("letgo") as c:
        p = test_product()
        s = c.screen(p)
        fd = os.open(s.node, os.O_RDONLY | os.O_NONBLOCK)
        fcntl.ioctl(fd, EVIOCGRAB, 1)
        try:
            c.daemon([device(p)])
            r = c.receiver()
            r.wait("/touch/device/t/state", lambda m: m.args == ["grab refused"], timeout=4)
        finally:
            os.close(fd)
        m = r.mark()
        s.touch(0, 1, 100, 100)
        s.frame()
        time.sleep(3)
        s.lift(0)
        s.frame()
        r.wait("/touch/device/t/state", lambda x: x.args == ["ok"], timeout=4, since=m)
        time.sleep(0.5)
        downs = r.all(m, "/touch/t/down")
        check(not downs, "a finger put down as the other program let go was announced from the state read before: %s" % downs)
        s.touch(0, 2, 200, 200)
        s.frame()
        s.lift(0)
        s.frame()
        r.wait("/touch/t/up", since=m)


@test()
def a_screen_let_go_by_another_program_still_tells_its_fingers_apart():
    with Ctx("whichslot") as c:
        p = test_product()
        s = c.screen(p)
        fd = os.open(s.node, os.O_RDONLY | os.O_NONBLOCK)
        fcntl.ioctl(fd, EVIOCGRAB, 1)
        try:
            c.daemon([device(p)])
            r = c.receiver()
            r.wait("/touch/device/t/state", lambda m: m.args == ["grab refused"], timeout=4)
            # which slot events are about is only said when it changes, and only the other program gets to hear of this change
            s.touch(1, 1, 100, 100)
            s.frame()
            s.lift(1)
            s.frame()
        finally:
            os.close(fd)
        r.wait("/touch/device/t/state", lambda x: x.args == ["ok"], timeout=4)
        s.touch(1, 2, 200, 200)
        s.frame()
        r.wait("/touch/t/down")
        s.touch(0, 3, 900, 900)
        s.frame()
        r.wait("/touch/t/down", count=2)
        check(not r.all(0, "/touch/t/up"), "the second finger ended the first: %s" % r.all(0, "/touch/t/up"))
        s.lift(0)
        s.lift(1)
        s.frame()
        r.wait("/touch/t/up", count=2)


@test()
def two_identical_screens_told_apart_by_port():
    with Ctx("two") as c:
        p = test_product()
        a = c.screen(p, phys="tto-a-%d" % os.getpid())
        b = c.screen(p, phys="tto-b-%d" % os.getpid())
        c.daemon([device(p, id="a", port="tto-a-%d" % os.getpid()), device(p, id="b", port="tto-b-%d" % os.getpid())])
        r = c.receiver()
        connected(r, "a")
        connected(r, "b")
        a.touch(0, 1, 10, 10)
        a.frame()
        b.touch(0, 1, 20, 20)
        b.frame()
        r.wait("/touch/a/down")
        r.wait("/touch/b/down")
        check(r.wait("/touch/alive", lambda m: m.args[4] == 2 and m.args[6] == 2, timeout=2.5).args[5] == 2, "alive counts")


@test()
def identical_screens_are_shared_out_in_port_order_at_every_start():
    pid = os.getpid()
    for first_made in ("b", "a"):
        with Ctx("portorder-" + first_made) as c:
            p = test_product()
            for k in (first_made, "a" if first_made == "b" else "b"):
                c.screen(p, phys="tto-order-%s-%d" % (k, pid))
            c.daemon([device(p, id="one"), device(p, id="two")])
            r = c.receiver()
            connected(r, "one")
            connected(r, "two")
            r.wait("/touch/device/one/port", lambda x: x.args == ["tto-order-a-%d" % pid])
            r.wait("/touch/device/two/port", lambda x: x.args == ["tto-order-b-%d" % pid])
            reasons = r.wait("/touch/reasons", lambda x: any("matches 2 touchscreens" in a for a in x.args)).args
            check(any("which can change when they are plugged in elsewhere: set match_port" in a for a in reasons), "reasons %s" % reasons)


@test()
def a_device_naming_a_port_gets_its_screen_before_one_matching_by_usb_id():
    pid = os.getpid()
    with Ctx("portfirst") as c:
        p = test_product()
        c.screen(p, phys="tto-first-a-%d" % pid)
        c.screen(p, phys="tto-first-b-%d" % pid)
        c.daemon([device(p, id="any"), device(p, id="front", port="tto-first-a-%d" % pid)])
        r = c.receiver()
        connected(r, "any")
        connected(r, "front")
        r.wait("/touch/device/front/port", lambda x: x.args == ["tto-first-a-%d" % pid])
        r.wait("/touch/device/any/port", lambda x: x.args == ["tto-first-b-%d" % pid])
    with Ctx("moved") as c:
        p = test_product()
        c.screen(p, phys="tto-moved-%d" % pid)
        c.daemon([device(p, port="tto-nowhere")])
        r = c.receiver()
        reason = r.wait("/touch/device/t/reason", lambda x: "plugged into port" in x.args[0], timeout=3).args[0]
        check(reason == "a 7470:%04x touchscreen is plugged into port tto-moved-%d, not tto-nowhere: plug it into tto-nowhere, or set match_port to tto-moved-%d"
              % (p, pid, pid), "reason %r" % reason)


@test()
def not_a_touchscreen_is_reported():
    with Ctx("nottouch") as c:
        p = test_product()
        c.screen(p, touchpad=True)
        c.daemon([device(p)])
        r = c.receiver()
        r.wait("/touch/device/t/state", lambda m: m.args == ["not a touchscreen"], timeout=3)
        reason = r.wait("/touch/device/t/reason", lambda m: "is \"" in m.args[0]).args[0]
        check("not a direct-touch device" in reason and "touch-to-osc --list" in reason, "reason %r" % reason)


@test()
def no_permission_says_what_to_do():
    with OpenFolder() as folder, Ctx("noperm") as c:
        p = test_product()
        c.screen(p)
        r = c.receiver(subscribe=False)
        config = folder.write("noperm.toml", '[osc]\nlisten = "127.0.0.1:%d"\nallowed_ips = ["127.0.0.1"]\n[paths]\nsettings = ""\nstate = ""\n'
                              '[[destination]]\naddress = "127.0.0.1:%d"\n[[device]]\nid = "t"\nusb = "%04x:%04x"\n' % (DAEMON_PORT, r.port, TEST_VENDOR, p))
        d = Daemon.__new__(Daemon)
        d.name, d.config, d.log_path = "noperm", config, os.path.join(RUN_DIR, "noperm.log")
        d.log = open(d.log_path, "w")
        d.proc = subprocess.Popen(OpenFolder.AS_NOBODY + [folder.binary, "--config=" + config], stdout=d.log, stderr=subprocess.STDOUT)
        c.daemons.append(d)
        r.wait("/touch/device/t/state", lambda m: m.args == ["no permission"], timeout=8)
        # a new node is root's alone until udev has seen to it, so for a second that is no fault
        states = [m.args[0] for m in r.all(0, "/touch/device/t/state")]
        check(states[0] == "starting", "the states it went through: %s" % states)
        reason = r.wait("/touch/device/t/reason", lambda m: m.args[0] != "").args[0]
        check("permission denied" in reason and "input group" in reason, "reason %r" % reason)


@test()
def a_screen_that_reports_no_size_says_its_aspect_is_a_guess():
    with Ctx("aspect") as c:
        p = test_product()
        c.daemon([device(p)])
        r = c.receiver()
        r.wait("/touch/device/t/connected", lambda x: x.args == [0], timeout=3)
        c.screen(p, resolution=0)
        connected(r)
        got = r.wait("/touch/event", lambda x: "reports no physical size" in x.args[1], timeout=2)
        check("its aspect 1.78" in got.args[1] and "set aspect for it" in got.args[1] and got.args[2] == "notice", "event %s" % got.args)
    with Ctx("aspectsized") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        r.none("/touch/event", lambda x: "reports no physical size" in x.args[1], during=0.5, since=0)


@test()
def last_loss_and_losses_say_a_screen_dropped_out():
    with Ctx("lastloss") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        r.wait("/touch/device/t/last_loss_s", lambda x: x.args == [-1.0], timeout=2.5)
        r.wait("/touch/device/t/last_gone_s", lambda x: x.args == [-1.0], timeout=2.5)
        m = r.mark()
        s.destroy()
        connected(r, value=0, since=m)
        gone = r.wait("/touch/device/t/last_loss_s", lambda x: x.args[0] >= 0, since=m, timeout=2.5)
        check(r.all(m, "/touch/device/t/last_gone_s", lambda x: x.bundle == gone.bundle)[0].args == [-1.0], "last_gone_s while the screen is gone")
        lost = r.wait("/touch/event", lambda x: x.args[0] == "device" and " lost: " in x.args[1], since=m)
        m2 = r.mark()
        time.sleep(0.8)
        c.screen(p)
        connected(r, since=m2, timeout=RESTART)
        back = r.wait("/touch/event", lambda x: x.args[0] == "device" and " connected: " in x.args[1], since=m2, timeout=3)
        check(", back after " in back.args[1], "the connected event says how long it was gone: %s" % back.args[1])
        lasted = r.wait("/touch/device/t/last_gone_s", lambda x: x.args[0] > 0, since=m, timeout=2.5).args[0]
        check(lasted >= 0.8 and abs(lasted - (back.at - lost.at)) < 0.5, "last_gone_s %s, and it was gone for %.1f s" % (lasted, back.at - lost.at))
        got = r.wait("/touch/device/t/last_loss_s", lambda x: 0 <= x.args[0] < 3, since=m, timeout=2.5)
        later = r.wait("/touch/device/t/last_loss_s", lambda x: x.at > got.at + 1.5, since=m, timeout=3)
        check(later.args[0] > got.args[0], "last_loss_s does not grow: %s then %s" % (got.args, later.args))
        r.wait("/touch/device/t/counts", lambda x: x.args[5] == 1, since=m, timeout=2.5)


@test()
def identify_pauses_touches_reports_each_screen_touched_and_ends_by_itself():
    with Ctx("identify") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p, label="front")])
        r = c.receiver()
        connected(r)
        m0 = r.mark()
        s.touch(0, 1, 960, 540)
        s.frame()
        held = r.wait("/touch/t/down", since=m0).args[0]
        m = r.mark()
        check(req(r, "/touch/identify", 5) == ["ok", ""], "identify on")
        cancel = r.wait("/touch/t/cancel", since=m)
        check(cancel.args[:2] == [held, "identifying"], "cancel %s" % cancel.args)
        r.wait("/touch/device/t/state", lambda x: x.args == ["identifying"], since=m)
        r.wait("/touch/identify_s", lambda x: 0 < x.args[0] <= 5, since=m)
        both = req(r, "/touch/device/t/calibrate", 5)
        check(both[0] == "refused" and "screens are being identified: end that first" in both[1], "calibrate meanwhile: %s" % both)
        r.wait("/touch/reasons", lambda x: any("touches are paused while screens are identified" in a for a in x.args), since=m)
        on = r.wait("/touch/event", lambda x: x.args[0] == "identify" and "for 5 s" in x.args[1], since=m)
        check(on.args[3] == "", "identify on names a device: %s" % on.args)
        s.lift(0)
        s.frame()
        s.touch(0, 2, 480, 270)
        s.frame()
        got = r.wait("/touch/identified", since=m)
        check(got.args[:3] == ["t", "front", ""] and abs(got.args[3] - 0.25) < 0.01 and abs(got.args[4] - 0.25) < 0.01, "identified %s" % got.args)
        ev = r.wait("/touch/event", lambda x: x.args[0] == "identify" and "was touched at 0.25, 0.25" in x.args[1], since=m)
        check(ev.args[3] == "t", "the touch event %s" % ev.args)
        ma = r.mark()
        active = r.wait("/touch/device/t/active", since=ma, timeout=2.5)
        check(active.args[1:] == [], "the active list while identifying %s" % active.args)
        check(not r.all(m, "/touch/t/down"), "a touch went out while identifying")
        md = r.mark()
        check(req(r, "/touch/device/t/enabled", 0) == ["ok", ""], "off while identifying")
        r.wait("/touch/device/t/enabled", lambda x: x.args == [0], since=md)
        check(req(r, "/touch/device/t/enabled", 1) == ["ok", ""], "back on")
        r.none("/touch/t/cancel", during=0.3, since=md)
        m2 = r.mark()
        check(req(r, "/touch/identify", 0) == ["ok", ""], "identify off")
        r.wait("/touch/device/t/state", lambda x: x.args == ["ok"], since=m2)
        r.wait("/touch/identify_s", lambda x: x.args == [0], since=m2)
        s.touch(0, 2, 500, 300)
        s.frame()
        r.none("/touch/t/down", during=0.3, since=m2)
        s.lift(0)
        s.frame()
        s.touch(0, 3, 100, 100)
        s.frame()
        r.wait("/touch/t/down", since=m2)
        s.lift(0)
        s.frame()
        r.wait("/touch/t/up", since=m2)
        m3 = r.mark()
        check(req(r, "/touch/identify", 1) == ["ok", ""], "identify for 1 s")
        r.wait("/touch/event", lambda x: x.args[0] == "identify" and "its time ran out" in x.args[1], since=m3, timeout=2.5)
        r.wait("/touch/device/t/state", lambda x: x.args == ["ok"], since=m3, timeout=1)
        s.touch(0, 4, 100, 100)
        s.frame()
        r.wait("/touch/t/down", since=m3)
        check(req(r, "/touch/identify", 61)[0] == "refused", "61 s")


@test()
def guided_calibration_reports_raw_touches_and_a_fit_applies_and_saves_the_numbers():
    with Ctx("calibrate") as c:
        p = test_product()
        s = c.screen(p)
        d = c.daemon([device(p, calibration=[1, 0, 0.1, 0, 1, 0])])
        r = c.receiver()
        connected(r)
        m = r.mark()
        check(req(r, "/touch/device/t/calibrate", 10) == ["ok", ""], "calibrate on")
        r.wait("/touch/device/t/state", lambda x: x.args == ["calibrating"], since=m)
        r.wait("/touch/device/t/health", lambda x: x.args == ["warning"], since=m)
        r.wait("/touch/device/t/calibrate_s", lambda x: 0 < x.args[0] <= 10, since=m)
        check(req(r, "/touch/identify", 5)[0] == "refused", "identify while calibrating")
        targets = [(0.1, 0.1), (0.9, 0.1), (0.1, 0.9), (0.9, 0.9)]
        points = []
        for k, (x, y) in enumerate(targets):
            # the panel is offset: each target is touched 0.02 to the right of where it is shown
            s.touch(0, 10 + k, int((x + 0.02) * 1920), int(y * 1080))
            s.frame()
            found = r.wait("/touch/device/t/calibration/touch", lambda m_: m_.args[1] == "down", since=m, count=k + 1)
            got = found[-1] if k else found
            s.lift(0)
            s.frame()
            points += [x, y, got.args[2], got.args[3]]
        ups = r.wait("/touch/device/t/calibration/touch", lambda m_: m_.args[1] == "up", since=m, count=4)
        check(len(ups) == 4, "the lifts")
        downs = r.all(m, "/touch/device/t/calibration/touch", lambda m_: m_.args[1] == "down")
        check(abs(downs[0].args[2] - 0.12) < 0.002, "u is not the uncalibrated position: %s" % downs[0].args)
        check(not r.all(m, "/touch/t/down"), "a touch went out while calibrating")
        m2 = r.mark()
        got = req(r, "/touch/device/t/calibration/fit", *points)
        check(got[0] == "ok" and got[1].startswith("fitted from 4 points: worst miss 0.0% of the screen ("), "fit %s" % got)
        fitted = r.wait("/touch/device/t/calibration/fitted", since=m2)
        check(fitted.args[0] < 0.001 and fitted.args[1] >= 0, "fitted %s" % fitted.args)
        cal = r.wait("/touch/device/t/calibration", since=m2).args
        check(abs(cal[0] - 1) < 0.01 and abs(cal[2] + 0.02) < 0.002, "the calibration %s" % cal)
        r.wait("/touch/event", lambda x: x.args[0] == "calibrate" and "fitted from 4 points" in x.args[1] and x.args[3] == "t", since=m2)
        r.wait("/touch/overrides", lambda x: "device/t/calibration" in x.args, since=m2)
        check(req(r, "/touch/device/t/calibrate", 0) == ["ok", ""], "calibrate off")
        r.wait("/touch/device/t/state", lambda x: x.args == ["ok"], since=m2)
        m3 = r.mark()
        s.touch(0, 30, int(0.52 * 1920), 540)
        s.frame()
        down = r.wait("/touch/t/down", since=m3)
        check(abs(down.args[1] - 0.5) < 0.005, "a touch after the fit lands at %s" % down.args)
        s.lift(0)
        s.frame()
        many = [v for k in range(16) for v in (0.1 + 0.2 * (k % 4), 0.1 + 0.2 * (k // 4)) * 2]
        got = req(r, "/touch/device/t/calibration/fit", *many)
        check(got[0] == "ok" and got[1].startswith("fitted from 16 points"), "sixteen points: %s" % got)
        refused = [
            (many + many[:4], "takes 3 to 16 points"),
            ((0.1, 0.1, 0.1, 0.1, 0.9, 0.9, 0.9, 0.9), "takes 3 to 16 points"),
            ((0.1, 0.1, 0.1, 0.1, 0.5, 0.5, 0.5, 0.5, 0.9, 0.9, 0.9, 0.9), "lie on one line"),
            ((0.1, 0.1, 0.1, 0.1, 0.9, 0.1, 0.9, 0.1, 0.1, 0.9, 0.1, 0.9, 0.9, 0.9, 0.5, 0.5), "worst miss"),
            ((1.5, 0.1, 0.1, 0.1, 0.9, 0.1, 0.9, 0.1, 0.1, 0.9, 0.1, 0.9), "0..1 of the display"),
            ((0.1, 0.1, 0.1, 5.0, 0.9, 0.1, 0.9, 0.1, 0.1, 0.9, 0.1, 0.9), "as calibration/touch reports it"),
        ]
        for args, why in refused:
            got = req(r, "/touch/device/t/calibration/fit", *args)
            check(got[0] == "refused" and why in got[1], "%s: %s" % (why, got))
    with open(d.settings) as f:
        check("calibration" in f.read(), "the fitted calibration was not saved")


@test()
def a_fit_on_a_screen_that_does_not_say_its_size_names_no_millimetres():
    with Ctx("fitnosize") as c:
        p = test_product()
        c.screen(p, resolution=0)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        m = r.mark()
        got = req(r, "/touch/device/t/calibration/fit", 0.1, 0.1, 0.1, 0.1, 0.9, 0.1, 0.9, 0.1, 0.1, 0.9, 0.1, 0.9)
        check(got == ["ok", "fitted from 3 points: worst miss 0.0% of the screen"], "fit %s" % got)
        fitted = r.wait("/touch/device/t/calibration/fitted", since=m).args
        check(fitted[0] < 0.001 and fitted[1] == -1, "fitted %s" % fitted)


@test()
def a_screen_that_drops_out_is_counted_and_health_is_ok_again_once_it_reads():
    with Ctx("losses") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        counts = r.wait("/touch/device/t/counts", timeout=2.5).args
        check(len(counts) == 6 and counts[5] == 0, "counts %s" % counts)
        m = r.mark()
        s.destroy()
        lost = r.wait("/touch/event", lambda x: x.args[0] == "device" and " lost: " in x.args[1], since=m)
        check(lost.args[2:] == ["warning", "t"], "the lost event %s" % lost.args)
        connected(r, value=0, since=m)
        m1 = r.mark()
        c.screen(p)
        back = r.wait("/touch/event", lambda x: x.args[0] == "device" and " connected: " in x.args[1], since=m1, timeout=4)
        check(back.args[2:] == ["notice", "t"], "the connected event %s" % back.args)
        r.wait("/touch/health", lambda x: x.args == ["fault"], since=m, timeout=3)
        r.wait("/touch/device/t/state", lambda x: x.args == ["ok"], since=m, timeout=3)
        m2 = r.mark()
        r.wait("/touch/device/t/counts", lambda x: x.args[5] == 1, since=m, timeout=2.5)
        time.sleep(2.5)
        health = r.all(m, "/touch/health")
        check(health and health[-1].args == ["ok"], "health after the screen came back: %s" % health[-3:])
        r.none("/touch/health", lambda x: x.args != ["ok"], during=0.1, since=m2)
        r.none("/touch/reasons", lambda x: x.args != [], during=0.1, since=m2)


@test()
def calibrating_cancels_a_finger_that_is_down_and_waits_for_it_to_lift():
    with Ctx("calfinger") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        s.touch(0, 1, 100, 100)
        s.frame()
        c1 = r.wait("/touch/t/down").args[0]
        m = r.mark()
        check(req(r, "/touch/device/t/calibrate", 5) == ["ok", ""], "calibrate on")
        cancel = r.wait("/touch/t/cancel", since=m)
        check(cancel.args[:2] == [c1, "calibrating"], "cancel %s" % cancel.args)
        r.wait("/touch/device/t/state", lambda x: x.args == ["calibrating"], since=m)
        s.touch(0, 1, 300, 300)
        s.frame()
        r.none("/touch/device/t/calibration/touch", during=0.3, since=m)
        check(req(r, "/touch/device/t/calibrate", 0) == ["ok", ""], "calibrate off")
        r.wait("/touch/device/t/state", lambda x: x.args == ["ok"], since=m)
        m2 = r.mark()
        s.touch(0, 1, 350, 350)
        s.frame()
        s.lift(0)
        s.frame()
        time.sleep(0.3)
        sent = [x for x in r.all(m2) if x.address.startswith("/touch/t/")]
        check(not sent, "the finger that was down through the calibration sent %s" % sent)
        s.touch(0, 2, 400, 400)
        s.frame()
        down = r.wait("/touch/t/down", since=m2)
        check(down.args[0] > c1, "contact id %d after %d" % (down.args[0], c1))
        s.lift(0)
        s.frame()
        r.wait("/touch/t/up", since=m2)


@test()
def a_screen_unplugged_while_screens_are_identified_sends_nothing_and_reads_again_after():
    with Ctx("identunplug") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        m = r.mark()
        check(req(r, "/touch/identify", 4) == ["ok", ""], "identify on")
        r.wait("/touch/device/t/state", lambda x: x.args == ["identifying"], since=m)
        s.touch(0, 1, 960, 540)
        s.frame()
        r.wait("/touch/identified", since=m)
        s.destroy()
        connected(r, value=0, since=m)
        r.wait("/touch/health", lambda x: x.args == ["fault"], since=m)
        check(req(r, "/touch/identify", 0) == ["ok", ""], "identify off")
        time.sleep(0.3)
        sent = [x for x in r.all(m) if x.address.startswith("/touch/t/")]
        check(not sent, "a touch message went out for a screen that was being identified and was unplugged: %s" % sent)
        m2 = r.mark()
        s2 = c.screen(p)
        connected(r, since=m2)
        s2.touch(0, 1, 100, 100)
        s2.frame()
        r.wait("/touch/t/down", since=m2)
        s2.lift(0)
        s2.frame()
        r.wait("/touch/t/up", since=m2)


@test()
def two_programs_that_read_a_screen_without_holding_it_leave_each_other_alone():
    with Ctx("twolooks") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p, grab=False)])
        r = c.receiver()
        connected(r)
        s.touch(0, 1, 100, 100)
        s.frame()
        s.lift(0)
        s.frame()
        at = time.monotonic()
        r.wait("/touch/t/up")
        # the other one looks whether somebody holds the screen just when the daemon does: 5 s after the last input
        fd = os.open(s.node, os.O_RDONLY | os.O_NONBLOCK)
        try:
            time.sleep(max(0, at + 4.92 - time.monotonic()))
            fcntl.ioctl(fd, EVIOCGRAB, 1)
            time.sleep(max(0, at + 5.08 - time.monotonic()))
            fcntl.ioctl(fd, EVIOCGRAB, 0)
        finally:
            os.close(fd)
        time.sleep(0.5)
        check([x.args for x in r.all(0, "/touch/device/t/state")][-1] == ["ok"], "another reader's look was taken for a hold: %s" % r.all(0, "/touch/device/t/state"))
        m = r.mark()
        s.touch(0, 2, 100, 100)
        s.frame()
        r.wait("/touch/t/down", since=m)
        s.lift(0)
        s.frame()


@test(slow=True)
def without_the_grab_a_program_that_takes_the_screen_for_itself_is_noticed_while_nothing_is_touched():
    with Ctx("grabtaken") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p, grab=False)])
        r = c.receiver()
        connected(r)
        r.wait("/touch/device/t/grabbed", lambda m: m.args == [0])
        time.sleep(6)
        check(r.all(0, "/touch/device/t/state")[-1].args == ["ok"], "the check for another program's hold changed the state by itself")
        m = r.mark()
        fd = os.open(s.node, os.O_RDONLY | os.O_NONBLOCK)
        fcntl.ioctl(fd, EVIOCGRAB, 1)
        try:
            refused = r.wait("/touch/device/t/state", lambda x: x.args == ["grab refused"], since=m, timeout=9)
            reason = r.wait("/touch/device/t/reason", lambda x: x.args[0] != "", since=m).args[0]
            check("another program took" in reason and "stop that program" in reason, "reason %r" % reason)
            r.wait("/touch/health", lambda x: x.args == ["fault"], since=m)
            ev = r.wait("/touch/event", lambda x: x.args[0] == "grab", since=m)
            check(ev.args[2:] == ["warning", "t"], "the event %s" % ev.args)
        finally:
            os.close(fd)
        r.wait("/touch/device/t/state", lambda x: x.args == ["ok"] and x.at > refused.at, since=m, timeout=5)
        m2 = r.mark()
        s.touch(0, 1, 10, 10)
        s.frame()
        r.wait("/touch/t/down", since=m2)
        s.lift(0)
        s.frame()
        r.wait("/touch/t/up", since=m2)


@test()
def without_the_grab_and_without_silence_a_held_finger_is_cancelled_when_another_program_takes_the_screen():
    with Ctx("grabheld") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p, grab=False, silence_ms=0)])
        r = c.receiver()
        connected(r)
        s.touch(0, 1, 100, 100)
        s.frame()
        cid = r.wait("/touch/t/down").args[0]
        m = r.mark()
        fd = os.open(s.node, os.O_RDONLY | os.O_NONBLOCK)
        fcntl.ioctl(fd, EVIOCGRAB, 1)
        try:
            cancel = r.wait("/touch/t/cancel", since=m, timeout=9)
            check(cancel.args[:2] == [cid, "device lost"], "cancel %s" % cancel.args)
            refused = r.wait("/touch/device/t/state", lambda x: x.args == ["grab refused"], since=m, timeout=3)
            ev = r.wait("/touch/event", lambda x: x.args[0] == "grab", since=m)
            check("1 contact cancelled" in ev.args[1], "the event %s" % ev.args)
            active = r.wait("/touch/device/t/active", lambda x: x.at > cancel.at, since=m, timeout=2.5)
            check(active.args[1:] == [], "the active list %s" % active.args)
        finally:
            os.close(fd)
        r.wait("/touch/device/t/state", lambda x: x.args == ["ok"] and x.at > refused.at, since=m, timeout=5)
        s.lift(0)
        s.frame()
        time.sleep(0.2)
        check(not r.all(m, "/touch/t/up"), "the cancelled finger's lift went out as an up")


@contextlib.contextmanager
def restless(screen, every):
    """The folder of the input devices keeps changing, so whoever looks for a screen there does so all the time."""
    done, mode = threading.Event(), stat.S_IMODE(os.stat(screen.node).st_mode)

    def change():
        while not done.wait(every):
            os.chmod(screen.node, mode)

    t = threading.Thread(target=change, daemon=True)
    t.start()
    try:
        yield
    finally:
        done.set()
        t.join()


def thread_reads(pid, name):
    """The read calls one of the daemon's threads has made so far."""
    for tid in os.listdir("/proc/%d/task" % pid):
        with open("/proc/%d/task/%s/comm" % (pid, tid)) as f:
            if f.read().strip() != name:
                continue
        with open("/proc/%d/task/%s/io" % (pid, tid)) as f:
            return int(dict(line.split(":") for line in f if ":" in line)["syscr"])
    raise Failure("the daemon has no thread called %s" % name)


@test(slow=True)
def a_plugged_in_device_does_not_leave_the_daemon_scanning_the_input_devices_for_ever():
    with Ctx("scanrate") as c:
        p = test_product()
        s = c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        # what is there at the daemon's first look (1.5 s after its start) is not news: plug the other one in after it
        time.sleep(2.5)
        m = r.mark()
        other = c.screen(test_product())
        r.wait("/touch/event", lambda x: x.args[0] == "screens" and "was plugged in" in x.args[1], since=m, timeout=8)
        other.destroy()
        r.wait("/touch/event", lambda x: x.args[0] == "screens" and "went away" in x.args[1], since=m, timeout=8)
        time.sleep(3)
        nodes = len([e for e in os.listdir("/sys/class/input") if e.startswith("event")])
        with restless(s, 0.2):
            before = thread_reads(d.proc.pid, "screens")
            time.sleep(11)
            rate = (thread_reads(d.proc.pid, "screens") - before) / 11.0
        MEASURED.append("looking for unused touchscreens while the folder keeps changing: %.1f reads a second for %d input devices" % (rate, nodes))
        # a look reads about 9 files a device twice, half a second apart, and then there is none for 2 s: 7 a device. Without that rest 36
        check(rate <= 14.0 * nodes, "the thread that looks for unused touchscreens makes %.0f reads a second with %d input devices: it never stops looking"
              % (rate, nodes))


@test()
def a_second_identical_screen_is_read_whatever_was_plugged_in_first():
    with Ctx("twins") as c:
        p = test_product()
        first, second = "tto-a-%d" % os.getpid(), "tto-b-%d" % os.getpid()
        c.screen(p, phys=second)
        c.daemon([device(p, id="one"), device(p, id="two")])
        r = c.receiver()
        r.wait("/touch/device/one/port", lambda x: x.args == [second], timeout=4)
        connected(r, "two", value=0)
        m = r.mark()
        c.screen(p, phys=first)
        r.wait("/touch/device/two/port", lambda x: x.args == [first], since=m, timeout=5)
        check(not r.all(m, "/touch/device/one/connected", lambda x: x.args == [0]), "the screen that was read was let go for it")
        r.wait("/touch/device/two/health", lambda x: x.args != ["fault"], since=m, timeout=3)


@test()
def of_two_screens_of_a_model_each_stays_with_its_device():
    with Ctx("keepplace") as c:
        p = test_product()
        ports = {k: "tto-%s-%d" % (k, os.getpid()) for k in ("left", "right")}
        screens = {k: c.screen(p, phys=ports[k]) for k in ("left", "right")}
        c.daemon([device(p, id="left"), device(p, id="right")])
        r = c.receiver()
        connected(r, "left")
        connected(r, "right")
        m = r.mark()
        screens["left"].destroy()
        connected(r, "left", value=0, since=m)
        # right lets go of its screen for a moment, while left has none and looks for one all the time
        m = r.mark()
        with restless(screens["right"], 0.002):
            check(req(r, "/touch/device/right/grab", 0) == ["ok", ""], "grab")
            gone = connected(r, "right", value=0, since=m)
            connected(r, "right", since=r.items.index(gone), timeout=RESTART)
        check(r.all(m, "/touch/device/right/grabbed")[-1].args == [0], "right still holds its screen")
        screens["right"].touch(0, 1, 100, 100)
        screens["right"].frame()
        screens["right"].lift(0)
        screens["right"].frame()
        r.wait("/touch/right/up", since=m)
        check(not r.all(m, "/touch/left/down") and not r.all(m, "/touch/device/left/connected", lambda x: x.args == [1]), "right's screen went to left")
        screens["left"] = c.screen(p, phys=ports["left"])
        connected(r, "left", since=m)
        r.wait("/touch/device/left/port", lambda x: x.args == [ports["left"]], since=m)


@test()
def a_touchscreen_whose_driver_does_not_call_it_direct_is_read():
    with Ctx("notdirect") as c:
        p = test_product()
        s = c.screen(p, direct=False, multitouch=False)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        s.touch(0, 1, 960, 540)
        s.frame()
        down = r.wait("/touch/t/down")
        check(abs(down.args[1] - 0.5) < 1e-3 and abs(down.args[2] - 0.5) < 1e-3, "the down is at %s" % down.args)
        s.lift(0)
        s.frame()
        r.wait("/touch/t/up")


@test(slow=True)
def the_warning_about_more_than_one_matching_screen_comes_and_goes():
    with Ctx("matching") as c:
        p = test_product()
        c.screen(p, phys="tto-a-%d" % os.getpid())
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        warned = lambda x: any("t matches 2 touchscreens" in a and "reads the one on port tto-a-" in a and "set match_port to choose" in a for a in x.args)
        for _ in range(2):
            m = r.mark()
            other = c.screen(p, phys="tto-b-%d" % os.getpid())
            r.wait("/touch/device/t/reasons", warned, since=m, timeout=8)
            m = r.mark()
            other.destroy()
            r.wait("/touch/device/t/health", lambda x: x.args == ["ok"], since=m, timeout=8)


@test()
def whoever_asks_hears_of_every_touch_while_calibrating_and_of_its_end():
    with Ctx("calends") as c:
        p = test_product()
        s = c.screen(p)
        reads_a_screen(c.daemon([device(p)]))
        # one that wants touches only, so not what calibrating reports to everybody else
        r = c.receiver(subscribe=False)
        r.send("/touch/subscribe", r.port, 30, "touches")
        r.wait("/touch/subscribed")
        reported = "/touch/device/t/calibration/touch"
        check(req(r, "/touch/device/t/calibrate", 1) == ["ok", ""], "calibrate")
        s.touch(0, 1, 100, 100)
        s.frame()
        cid = r.wait(reported, lambda x: x.args[1] == "down").args[0]
        r.wait(reported, lambda x: x.args[:2] == [cid, "up"], timeout=3)
        s.lift(0)
        s.frame()
        check(req(r, "/touch/identify", 5) == ["ok", ""], "identify")
        s.touch(0, 2, 100, 100)
        s.frame()
        r.wait("/touch/identified", lambda x: x.args[0] == "t")
        s.lift(0)
        s.frame()
        check(req(r, "/touch/identify", 0) == ["ok", ""], "end of identify")
        check(req(r, "/touch/device/t/calibrate", 10) == ["ok", ""], "calibrate again")
        m = r.mark()
        s.touch(0, 3, 100, 100)
        s.frame()
        cid = r.wait(reported, lambda x: x.args[1] == "down", since=m).args[0]
        s.destroy()
        r.wait(reported, lambda x: x.args[:2] == [cid, "up"], since=m, timeout=3)
        check(not r.all(0, "/touch/event"), "a lease for touches got events")


@test()
def a_calibration_that_another_host_ends_still_tells_the_one_that_calibrates():
    with Ctx("calother") as c:
        p = test_product()
        s = c.screen(p)
        reads_a_screen(c.daemon([device(p)], allowed=("127.0.0.1", "127.0.0.2")))
        r = c.receiver(subscribe=False)
        other = c.receiver(subscribe=False, host="127.0.0.2")
        reported = "/touch/device/t/calibration/touch"
        check(req(r, "/touch/device/t/calibrate", 20) == ["ok", ""], "calibrate")
        s.touch(0, 1, 100, 100)
        s.frame()
        cid = r.wait(reported, lambda x: x.args[1] == "down").args[0]
        check(req(other, "/touch/device/t/calibrate", 0) == ["ok", ""], "calibrate 0 from another host")
        r.wait(reported, lambda x: x.args[:2] == [cid, "up"])
        check(not other.all(0, reported), "the host that ended it was told of the touch")
        s.lift(0)
        s.frame()
        # and when another host takes it over
        check(req(r, "/touch/device/t/calibrate", 20) == ["ok", ""], "calibrate again")
        m = r.mark()
        s.touch(0, 2, 100, 100)
        s.frame()
        cid = r.wait(reported, lambda x: x.args[1] == "down", since=m).args[0]
        check(req(other, "/touch/device/t/calibrate", 20) == ["ok", ""], "calibrate from another host")
        s.lift(0)
        s.frame()
        r.wait(reported, lambda x: x.args[:2] == [cid, "up"], since=m)
        s.touch(0, 3, 100, 100)
        s.frame()
        other.wait(reported, lambda x: x.args[1] == "down" and x.args[0] != cid)


@test()
def mirror_aspect_and_serial_set_over_osc_take_effect_and_a_calibration_for_another_rotation_is_pointed_out():
    with Ctx("setmore") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        check(req(r, "/touch/device/t/calibration", 1.0, 0.0, 0.1, 0.0, 1.0, 0.0) == ["ok", ""], "calibration")
        m = r.mark()
        got = req(r, "/touch/device/t/mirror", "x")
        check(got[0] == "ok" and "was made for its old rotation and mirror" in got[1], "mirror over a calibration: %s" % got)
        r.wait("/touch/event", lambda x: x.args[0] == "settings" and "t mirror" in x.args[1] and "calibrate it again" in x.args[1], since=m)
        check(req(r, "/touch/device/t/calibration") == ["ok", ""], "no calibration")
        check(req(r, "/touch/device/t/rotation", 180) == ["ok", ""], "a rotation without a calibration needs no word")
        s.touch(0, 1, 192, 108)
        s.frame()
        down = r.wait("/touch/t/down")
        check(abs(down.args[1] - 0.1) < 1e-3 and abs(down.args[2] - 0.9) < 1e-3, "turned by 180 and mirrored left to right, the down is at %s" % down.args)
        s.lift(0)
        s.frame()
        for aspect, shown in ((1.5, 1.5), (0, 16 / 9.0)):
            m = r.mark()
            check(req(r, "/touch/device/t/aspect", aspect) == ["ok", ""], "aspect %s" % aspect)
            r.wait("/touch/device/t/aspect", lambda x: abs(x.args[0] - shown) < 1e-3, since=m)
        m = r.mark()
        check(req(r, "/touch/device/t/match_serial", "none has this") == ["ok", ""], "match_serial")
        connected(r, value=0, since=m)
        r.wait("/touch/device/t/reason", lambda x: "serial none has this" in x.args[0], since=m)
        m = r.mark()
        check(req(r, "/touch/device/t/match_serial", "") == ["ok", ""], "any serial")
        connected(r, since=m)
