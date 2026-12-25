"""USB recovery on a made-up USB tree."""

import ctypes
import os
import shutil
import signal
import threading
import time

from harness import (RESTART, RUN_DIR, TEST_VENDOR, Ctx, check, connected, device, exit_code, req, run_tool, test, test_product)


@test()
def a_usb_reset_keeps_a_marker_and_holds_off_a_restart():
    root = fake_usb_tree("usb-marker")
    devices = os.path.join(root, "sys", "bus", "usb", "devices")
    unbind = os.path.join(root, "sys", "bus", "usb", "drivers", "hub", "unbind")
    os.remove(os.path.join(devices, "usb3", "busnum"))
    with open(os.path.join(devices, "usb3", "busnum"), "w") as f:
        f.write("3\n")
    os.remove(unbind)
    os.mkfifo(unbind)
    for name, product in (("3-1", "Test Keyboard\n"), ("3-1:1.0", None), ("3-4.1", ""), ("4-1", "Elsewhere\n"), ("3-3.1", "Behind the screen\n")):
        os.makedirs(os.path.join(devices, name))
        if product is not None:
            with open(os.path.join(devices, name, "product"), "w") as f:
                f.write(product)
    with Ctx("usbmarker") as c:
        d = c.daemon([device(test_product(), port="3-3")], env={"TTO_USB_ROOT": root})
        r = c.receiver()
        r.wait("/touch/device/t/usb_watched_port", lambda x: x.args == ["3-3"])
        m = r.mark()
        check(req(r, "/touch/device/t/usb_reset") == ["ok", ""], "usb_reset")
        r.wait("/touch/event", lambda x: x.args[0] == "usb" and "resetting USB bus 3" in x.args[1], since=m, timeout=3)
        marker = d.state + ".usb-reset"
        deadline = time.time() + 3
        while not os.path.exists(marker) and time.time() < deadline:
            time.sleep(0.05)
        check(os.path.exists(marker), "no marker while the reset runs")
        with open(marker) as f:
            check(f.read() == "3-0:1.0\n", "the marker does not name the hub")
        got = req(r, "/touch/restart")
        check(got[0] == "refused" and "a USB reset is running" in got[1], "a restart during a reset: %s" % got)
        with open(unbind) as f:
            f.read()
        done = r.wait("/touch/event", lambda x: x.args[0] == "usb" and "USB bus 3 reset in" in x.args[1], since=m, timeout=3)
        check("(it also dropped Test Keyboard (3-1), a USB device (3-4.1))" in done.args[1], "what the reset dropped: %s" % done.args[1])
        check(not os.path.exists(marker), "the marker stayed after the hub was bound again")


@test(slow=True)
def a_stop_waits_for_a_usb_reset_in_flight_and_binds_the_hub():
    root = fake_usb_tree("usb-stopwait")
    devices = os.path.join(root, "sys", "bus", "usb", "devices")
    hub = os.path.join(root, "sys", "bus", "usb", "drivers", "hub")
    os.remove(os.path.join(devices, "usb3", "busnum"))
    with open(os.path.join(devices, "usb3", "busnum"), "w") as f:
        f.write("3\n")
    unbind = os.path.join(hub, "unbind")
    os.remove(unbind)
    os.mkfifo(unbind)
    with Ctx("usbstopwait") as c:
        d = c.daemon([device(test_product(), port="3-3")], env={"TTO_USB_ROOT": root})
        r = c.receiver()
        r.wait("/touch/device/t/usb_watched_port", lambda x: x.args == ["3-3"])
        m = r.mark()
        check(req(r, "/touch/device/t/usb_reset") == ["ok", ""], "usb_reset")
        r.wait("/touch/event", lambda x: x.args[0] == "usb" and "resetting USB bus 3" in x.args[1], since=m, timeout=3)
        d.proc.send_signal(signal.SIGTERM)
        time.sleep(3)
        check(d.proc.poll() is None, "the daemon stopped while a USB reset was between its unbind and its bind")
        with open(unbind) as f:
            f.read()
        rc = exit_code(d.proc, 10)
        check(rc == 0, "exit %s" % rc)
        with open(os.path.join(hub, "bind")) as f:
            check(f.read().startswith("3-0:1.0"), "the hub was not bound again before the stop")
        check(not os.path.exists(d.state + ".usb-reset"), "the marker stayed")


@test(slow=True)
def a_restart_waits_for_a_usb_port_check_in_flight():
    root = fake_usb_tree("usb-restartwait")
    busnum = os.path.join(root, "sys", "bus", "usb", "devices", "usb3", "busnum")
    with Ctx("usbrestartwait") as c:
        d = c.daemon([device(test_product(), port="3-3")], env={"TTO_USB_ROOT": root})
        r = c.receiver()
        run1 = r.wait("/touch/alive", timeout=2.5).args[1]
        time.sleep(1.5)
        m = r.mark()
        check(req(r, "/touch/restart") == ["ok", ""], "restart refused")
        r.wait("/touch/bye", since=m)
        r.none("/touch/alive", lambda x: x.args[1] != run1, during=2.5, since=m)
        check("a USB port check is still waiting" not in d.log_text(), "it went on without waiting: %s" % d.log_text()[-800:])
        with open(busnum, "w") as f:
            f.write("3\n")
        r.wait("/touch/alive", lambda x: x.args[1] != run1, since=m, timeout=RESTART)


@test()
def a_hub_left_unbound_by_a_cut_short_reset_is_bound_at_start():
    root = fake_usb_tree("usb-cutshort")
    devices = os.path.join(root, "sys", "bus", "usb", "devices")
    driver = os.path.join(devices, "3-0:1.0", "driver")
    bind = os.path.join(root, "sys", "bus", "usb", "drivers", "hub", "bind")
    os.rmdir(driver)
    os.remove(bind)
    os.mkfifo(bind)
    written = []
    done = threading.Event()

    def kernel():
        while not done.is_set():
            with open(bind) as f:
                data = f.read()
            if done.is_set():
                return
            written.append(data)
            os.makedirs(driver, exist_ok=True)

    t = threading.Thread(target=kernel, daemon=True)
    t.start()
    for f in ("usbcutshort-settings.toml", "usbcutshort-state.toml"):
        if os.path.exists(os.path.join(RUN_DIR, f)):
            os.remove(os.path.join(RUN_DIR, f))
    marker = os.path.join(RUN_DIR, "usbcutshort-state.toml.usb-reset")
    with open(marker, "w") as f:
        f.write("3-0:1.0\n")
    try:
        with Ctx("usbcutshort") as c:
            d = c.daemon([device(test_product(), port="3-3")], name="usbcutshort", keep_settings=True, env={"TTO_USB_ROOT": root})
            deadline = time.time() + 3
            note = "was left unbound by a reset cut short when touch-to-osc last stopped; it is bound again"
            while note not in d.log_text() and time.time() < deadline:
                time.sleep(0.05)
            check(note in d.log_text(), "no note in the log")
            check(written and written[0].startswith("3-0:1.0"), "the hub was not bound at start: %s" % written)
            check(not os.path.exists(marker), "the marker stayed")
            r = c.receiver()
            r.wait("/touch/reasons", lambda x: not any("left unbound" in a for a in x.args))
    finally:
        done.set()
        try:
            os.close(os.open(bind, os.O_WRONLY | os.O_NONBLOCK))
        except OSError:
            pass


@test()
def a_screen_is_watched_on_the_port_it_was_last_read_on_after_a_restart():
    root = fake_usb_tree("usb-remember")
    busnum = os.path.join(root, "sys", "bus", "usb", "devices", "usb3", "busnum")
    os.remove(busnum)
    with open(busnum, "w") as f:
        f.write("3\n")
    for f in ("usbremember-settings.toml",):
        if os.path.exists(os.path.join(RUN_DIR, f)):
            os.remove(os.path.join(RUN_DIR, f))
    with open(os.path.join(RUN_DIR, "usbremember-state.toml"), "w") as f:
        f.write('[usb_ports]\nt = "3-3"\n')
    with Ctx("usbremember") as c:
        c.daemon([device(test_product())], name="usbremember", keep_settings=True, env={"TTO_USB_ROOT": root})
        r = c.receiver()
        r.wait("/touch/device/t/usb_watched_port", lambda x: x.args == ["3-3"], timeout=3)


@test()
def usb_reset_needs_a_screen_on_usb_and_recovery_is_a_saved_setting():
    with Ctx("usbcmd") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        got = req(r, "/touch/device/t/usb_reset")
        check(got == ["refused", "t has not been seen on a USB port since touch-to-osc started and no port is set for it, so there is nothing to reset: plug the screen"
                      " in again, or set match_port to the USB port it is plugged into, such as 3-3"], "got %s" % got)
        check(req(r, "/touch/device/t/usb_reset", 1) == ["refused", "usb_reset takes no arguments"], "arguments")
        m = r.mark()
        check(req(r, "/touch/device/t/usb_recovery", 0) == ["ok", ""], "off")
        r.wait("/touch/device/t/usb_recovery", lambda x: x.args == [0], since=m)
        r.wait("/touch/overrides", lambda x: x.args == ["device/t/usb_recovery"], since=m)
        check(req(r, "/touch/device/t/usb_recovery", 2) == ["refused", "usb_recovery needs 0 or 1"], "bad value")
        r.none("/touch/event", lambda x: x.args[0] == "usb", during=1.5, since=0)


def fake_usb_tree(name):
    """A /sys and /dev for TTO_USB_ROOT with port 3-3 on bus 3, whose busnum is a FIFO: a port check reading it waits until
    the test writes to it, the way a check waits for the hub's lock while the kernel retries a device."""
    root = os.path.join(RUN_DIR, name)
    shutil.rmtree(root, ignore_errors=True)
    devices = os.path.join(root, "sys", "bus", "usb", "devices")
    hub = os.path.join(root, "sys", "bus", "usb", "drivers", "hub")
    os.makedirs(os.path.join(devices, "usb3"))
    os.makedirs(os.path.join(devices, "3-0:1.0", "driver"))
    os.makedirs(hub)
    os.makedirs(os.path.join(root, "dev", "bus", "usb", "003"))
    for f in ("bind", "unbind"):
        open(os.path.join(hub, f), "w").close()
    with open(os.path.join(devices, "usb3", "devnum"), "w") as f:
        f.write("1\n")
    os.mkfifo(os.path.join(devices, "usb3", "busnum"))
    return root


def stuck_usb_tree(name, others=()):
    """fake_usb_tree whose port 3-3 reads as plugged in but not set up (port-status/3-3), so recovery acts on it; others are
    (name, product) of devices on the same bus."""
    root = fake_usb_tree(name)
    devices = os.path.join(root, "sys", "bus", "usb", "devices")
    os.remove(os.path.join(devices, "usb3", "busnum"))
    with open(os.path.join(devices, "usb3", "busnum"), "w") as f:
        f.write("3\n")
    os.makedirs(os.path.join(root, "port-status"))
    set_port_status(root, 1)
    for other, product in others:
        os.makedirs(os.path.join(devices, other))
        with open(os.path.join(devices, other, "product"), "w") as f:
            f.write(product)
    return root


def set_port_status(root, status):
    tmp = os.path.join(root, "port-status", ".3-3")
    with open(tmp, "w") as f:
        f.write("%d\n" % status)
    os.replace(tmp, os.path.join(root, "port-status", "3-3"))


def automatic_reset(attempt=None):
    want = "but the kernel has not set it up; reset USB bus 3 in "
    tail = "(attempt %d of 5, nothing else was on it)" % attempt if attempt else ""
    return lambda x: x.args[0] == "usb" and want in x.args[1] and tail in x.args[1]


@test(slow=True)
def usb_recovery_stops_after_5_resets_and_an_unplug_starts_it_over():
    root = stuck_usb_tree("usb-giveup")
    unbind = os.path.join(root, "sys", "bus", "usb", "drivers", "hub", "unbind")
    with Ctx("usbgiveup") as c:
        c.daemon([device(test_product(), port="3-3")], env={"TTO_USB_ROOT": root})
        r = c.receiver()
        r.wait("/touch/device/t/usb_port_state", lambda x: x.args == ["plugged in but not set up"], timeout=4)
        resets = r.wait("/touch/event", automatic_reset(), timeout=50, count=5)
        for n, e in enumerate(resets, 1):
            check("(attempt %d of 5, nothing else was on it)" % n in e.args[1] and e.args[2:] == ["warning", "t"], "reset %d: %s" % (n, e.args))
        gave = r.wait("/touch/event", lambda x: x.args[0] == "usb" and "did not bring it back" in x.args[1], timeout=25)
        check(gave.args == ["usb", "t: something is plugged into USB port 3-3 but the kernel has not set it up, and 5 USB resets did not bring it back, so"
                            " touch-to-osc stopped resetting it: check the cable and its joints, then unplug the screen and plug it back in, or send"
                            " /touch/device/t/usb_reset to try again", "warning", "t"], "the give-up event %s" % gave.args)
        check(gave.at - resets[-1].at >= 14, "gave up %.1f s after the last reset, not after waiting for it" % (gave.at - resets[-1].at))
        r.wait("/touch/device/t/reason", lambda x: "5 USB resets did not bring it back" in x.args[0], timeout=3)
        r.wait("/touch/reasons", lambda x: any("5 USB resets did not bring it back" in a for a in x.args), timeout=3)
        m = r.mark()
        r.none("/touch/event", lambda x: x.args[0] == "usb", during=20, since=m)
        check(len(r.all(0, "/touch/event", automatic_reset())) == 5, "more than 5 automatic resets")
        check(req(r, "/touch/device/t/usb_reset") == ["ok", ""], "a usb_reset asked for after recovery gave up")
        r.wait("/touch/event", lambda x: x.args[0] == "usb" and "USB bus 3 reset in" in x.args[1] and "as asked" not in x.args[1], since=m, timeout=3)
        r.wait("/touch/device/t/usb_resets", lambda x: x.args == [6], since=m, timeout=3)
        m = r.mark()
        r.none("/touch/event", automatic_reset(), during=4, since=m)
        set_port_status(root, 0)
        r.wait("/touch/device/t/usb_port_state", lambda x: x.args == ["nothing plugged in"], since=m, timeout=3)
        with open(unbind, "w") as f:
            f.truncate()
        m = r.mark()
        set_port_status(root, 1)
        r.wait("/touch/event", automatic_reset(1), since=m, timeout=5)
        with open(unbind) as f:
            check(f.read() == "3-0:1.0", "the hub was not unbound for the reset after the replug")
        r.wait("/touch/device/t/usb_resets", lambda x: x.args == [7], since=m, timeout=3)


@test(slow=True)
def usb_recovery_never_resets_a_hub_that_holds_other_devices():
    root = stuck_usb_tree("usb-held", others=(("3-1", "Test Keyboard\n"), ("4-1", "Elsewhere\n")))
    devices = os.path.join(root, "sys", "bus", "usb", "devices")
    hub = os.path.join(root, "sys", "bus", "usb", "drivers", "hub")
    with Ctx("usbheld") as c:
        c.daemon([device(test_product(), port="3-3")], env={"TTO_USB_ROOT": root})
        r = c.receiver()
        held = r.wait("/touch/event", lambda x: x.args[0] == "usb", timeout=5)
        check(held.args == ["usb", "t: something is plugged into USB port 3-3 but the kernel has not set it up; touch-to-osc does not reset USB bus 3 by"
                            " itself, because that would also drop Test Keyboard (3-1): unplug the screen and plug it back in, give it a USB port of its own,"
                            " or send /touch/device/t/usb_reset to reset it anyway", "warning", "t"], "the event %s" % held.args)
        r.wait("/touch/device/t/reason", lambda x: "would also drop Test Keyboard (3-1)" in x.args[0], timeout=3)
        m = r.mark()
        r.none("/touch/event", lambda x: x.args[0] == "usb", during=5, since=m)
        for f in ("unbind", "bind"):
            with open(os.path.join(hub, f)) as fh:
                check(fh.read() == "", "the hub's %s was written" % f)
        check(r.all(0, "/touch/device/t/usb_resets")[-1].args == [0], "usb_resets counts a reset that did not happen")
        m = r.mark()
        check(req(r, "/touch/device/t/usb_recovery", 0) == ["ok", ""], "usb_recovery 0")
        check(req(r, "/touch/device/t/usb_recovery", 1) == ["ok", ""], "usb_recovery 1")
        r.wait("/touch/event", lambda x: x.args[0] == "usb" and "would also drop Test Keyboard (3-1)" in x.args[1], since=m, timeout=5)
        shutil.rmtree(os.path.join(devices, "3-1"))
        m = r.mark()
        set_port_status(root, 0)
        r.wait("/touch/device/t/usb_port_state", lambda x: x.args == ["nothing plugged in"], since=m, timeout=3)
        set_port_status(root, 1)
        r.wait("/touch/event", automatic_reset(1), since=m, timeout=5)
        with open(os.path.join(hub, "unbind")) as fh:
            check(fh.read() == "3-0:1.0", "the hub was not unbound once nothing else was on it")


@test(slow=True)
def a_port_check_waiting_on_the_kernel_never_holds_up_the_heartbeat():
    root = fake_usb_tree("usb-root")
    busnum = os.path.join(root, "sys", "bus", "usb", "devices", "usb3", "busnum")
    driver = os.path.join(root, "sys", "bus", "usb", "devices", "3-0:1.0", "driver")
    hub = os.path.join(root, "sys", "bus", "usb", "drivers", "hub")

    def let_one_check_through():
        with open(busnum, "w") as f:
            f.write("3\n")

    with Ctx("usbwait") as c:
        p = test_product()
        s = c.screen(p)
        d = c.daemon([device(test_product(), port="3-3"), device(p, id="s")], env={"TTO_USB_ROOT": root})
        r = c.receiver()
        r.wait("/touch/device/t/usb_watched_port", lambda x: x.args == ["3-3"])
        r.wait("/touch/device/t/usb_port_state", lambda x: x.args == ["being set up"], timeout=4)
        check("TTO_USB_ROOT is set" in d.log_text(), "no warning about TTO_USB_ROOT in the log")
        connected(r, "s")
        m = r.mark()
        for k in range(8):
            t0 = time.time()
            s.touch(0, k + 1, 100 + k, 100)
            s.frame()
            r.wait("/touch/s/down", since=m, count=k + 1, timeout=1)
            s.lift(0)
            s.frame()
            r.wait("/touch/s/up", since=m, count=k + 1, timeout=1)
            check(time.time() - t0 < 0.5, "a touch on another screen took %.2f s while a port check waits" % (time.time() - t0))
            time.sleep(0.45)
        alive = r.all(m, "/touch/alive")
        gaps = [b.at - a.at for a, b in zip(alive, alive[1:])]
        check(len(alive) >= 3 and max(gaps) < 1.5, "%d alives while a port check waits, gaps %s" % (len(alive), gaps))
        check(req(r, "/touch/device/t/usb_reset") == ["ok", ""], "usb_reset while a check waits")
        check(req(r, "/touch/device/t/usb_reset") == ["refused", "a USB reset is already running; try again in a moment"], "a second usb_reset")
        r.none("/touch/event", lambda x: x.args[0] == "usb" and "resetting" in x.args[1], during=1.0, since=m)
        m = r.mark()
        let_one_check_through()
        unknown = r.wait("/touch/event", lambda x: x.args[0] == "usb" and "cannot tell whether anything is plugged into USB port 3-3" in x.args[1], since=m, timeout=3)
        check("003/001" in unknown.args[1] and unknown.args[2:] == ["warning", "t"], "event %s" % unknown.args)
        started = r.wait("/touch/event", lambda x: x.args[0] == "usb" and "t: resetting USB bus 3 as asked by 127.0.0.1" in x.args[1], since=m, timeout=3)
        check(started.args[2:] == ["warning", "t"], "event %s" % started.args)
        done = r.wait("/touch/event", lambda x: x.args[0] == "usb" and "t: USB bus 3 reset in " in x.args[1], since=m, timeout=3)
        check(done.args[2:] == ["notice", "t"], "event %s" % done.args)
        for f in ("unbind", "bind"):
            with open(os.path.join(hub, f)) as fh:
                check(fh.read().startswith("3-0:1.0"), "%s was not written" % f)
        os.rmdir(driver)
        r.wait("/touch/device/t/usb_port_state", lambda x: x.args == ["being set up"], since=m, timeout=4)
        m = r.mark()
        check(req(r, "/touch/device/t/usb_reset") == ["ok", ""], "usb_reset with a hub that does not bind")
        let_one_check_through()
        failed = r.wait("/touch/event", lambda x: x.args[0] == "usb" and "could not be bound again (the kernel did not take it)" in x.args[1], since=m, timeout=4)
        check(failed.args[2:] == ["error", "t"], "event %s" % failed.args)
        r.wait("/touch/reasons", lambda x: any("could not be bound again" in a for a in x.args), since=m, timeout=3)
        r.wait("/touch/device/t/usb_port_state", lambda x: x.args == ["being set up"] and x.at > failed.at, since=m, timeout=4)
        m = r.mark()
        t0 = time.time()
        rc = d.stop()
        bye = r.wait("/touch/bye", since=m, timeout=1)
        check(rc == 0 and bye.at - t0 < 1.5, "with a port check waiting, the bye came after %.1f s and the daemon ended with exit %s" % (bye.at - t0, rc))
        check("a USB port check is still waiting in the kernel; stopping without waiting for it" in d.log_text(), "no note about the waiting check")


@test()
def a_failed_usb_reset_is_no_longer_a_fault_once_the_screen_reads_again():
    root = stuck_usb_tree("usb-absent")
    set_port_status(root, 0)
    shutil.rmtree(os.path.join(root, "sys", "bus", "usb", "devices", "3-0:1.0"))
    hub = os.path.join(root, "sys", "bus", "usb", "drivers", "hub")
    with Ctx("usbabsent") as c:
        p = test_product()
        d = c.daemon([device(p, port="3-3")], env={"TTO_USB_ROOT": root})
        r = c.receiver()
        r.wait("/touch/device/t/usb_watched_port", lambda x: x.args == ["3-3"])
        m = r.mark()
        check(req(r, "/touch/device/t/usb_reset") == ["ok", ""], "usb_reset")
        ev = r.wait("/touch/event", lambda x: x.args[0] == "usb" and x.args[2] == "error", since=m, timeout=3)
        check("the USB hub 3-0:1.0 is not there, so there is nothing to reset" in ev.args[1], "the event %s" % ev.args)
        r.wait("/touch/device/t/reasons", lambda x: any("is not there" in a for a in x.args), since=m, timeout=3)
        for f in ("unbind", "bind"):
            with open(os.path.join(hub, f)) as fh:
                check(fh.read() == "", "the hub's %s was written for a hub that is not there" % f)
        check(not os.path.exists(d.state + ".usb-reset"), "a marker was left for a hub that is not there")
        m = r.mark()
        s = c.screen(p, phys="3-3")
        connected(r, since=m)
        r.wait("/touch/event", lambda x: x.args[0] == "usb" and "no longer matters" in x.args[1], since=m, timeout=3)
        r.wait("/touch/device/t/reasons", lambda x: x.args == [], since=m, timeout=3)
        r.wait("/touch/health", lambda x: x.args == ["ok"], since=m, timeout=3)
        s.touch(0, 1, 100, 100)
        s.frame()
        r.wait("/touch/t/down", since=m)
        s.lift(0)
        s.frame()


@test()
def a_hub_a_failed_reset_left_unbound_is_bound_again_while_running():
    root = stuck_usb_tree("usb-rebind")
    set_port_status(root, 0)
    driver = os.path.join(root, "sys", "bus", "usb", "devices", "3-0:1.0", "driver")
    bind = os.path.join(root, "sys", "bus", "usb", "drivers", "hub", "bind")
    os.rmdir(driver)
    with Ctx("usbrebind") as c:
        d = c.daemon([device(test_product(), port="3-3")], env={"TTO_USB_ROOT": root})
        r = c.receiver()
        r.wait("/touch/device/t/usb_watched_port", lambda x: x.args == ["3-3"])
        m = r.mark()
        check(req(r, "/touch/device/t/usb_reset") == ["ok", ""], "usb_reset")
        ev = r.wait("/touch/event", lambda x: x.args[0] == "usb" and x.args[2] == "error", since=m, timeout=4)
        check("could not be bound again" in ev.args[1], "the event %s" % ev.args)
        r.wait("/touch/device/t/reasons", lambda x: any("could not be bound again" in a for a in x.args), since=m, timeout=3)
        check(os.path.exists(d.state + ".usb-reset"), "no marker for the hub left unbound")
        with open(bind, "w") as f:
            f.truncate()
        deadline = time.time() + 5
        while time.time() < deadline and not open(bind).read().startswith("3-0:1.0"):
            time.sleep(0.05)
        check(open(bind).read().startswith("3-0:1.0"), "the bind was not tried again while running")
        check(any("could not be bound again" in a for a in r.all(0, "/touch/device/t/reasons")[-1].args), "the fault went away while the hub is still unbound")
        m = r.mark()
        os.mkdir(driver)
        back = r.wait("/touch/event", lambda x: x.args[0] == "usb" and "is bound again" in x.args[1], since=m, timeout=4)
        check(back.args[2:] == ["notice", "t"], "the event %s" % back.args)
        r.wait("/touch/device/t/reasons", lambda x: not any("bound again" in a for a in x.args), since=m, timeout=3)
        deadline = time.time() + 3
        while os.path.exists(d.state + ".usb-reset") and time.time() < deadline:
            time.sleep(0.05)
        check(not os.path.exists(d.state + ".usb-reset"), "the marker stayed after the hub was bound again")


@test(slow=True)
def usb_recovery_leaves_a_screen_that_is_turned_off_alone():
    root = stuck_usb_tree("usb-off")
    unbind = os.path.join(root, "sys", "bus", "usb", "drivers", "hub", "unbind")
    with Ctx("usboff") as c:
        c.daemon([device(test_product(), port="3-3", enabled=False)], env={"TTO_USB_ROOT": root})
        r = c.receiver()
        r.wait("/touch/device/t/state", lambda x: x.args == ["disabled"], timeout=4)
        m = r.mark()
        r.none("/touch/event", lambda x: x.args[0] == "usb" and "reset" in x.args[1], during=4, since=m)
        with open(unbind) as f:
            check(f.read() == "", "the hub of a screen that is turned off was reset")
        check(req(r, "/touch/device/t/enabled", 1) == ["ok", ""], "turn it on")
        r.wait("/touch/event", automatic_reset(1), since=m, timeout=6)
        with open(unbind) as f:
            check(f.read() == "3-0:1.0", "the hub was not reset once the screen was turned on")


@test(slow=True)
def an_automatic_usb_reset_that_cannot_leave_its_note_is_not_done_and_not_counted():
    root = stuck_usb_tree("usb-nonote")
    unbind = os.path.join(root, "sys", "bus", "usb", "drivers", "hub", "unbind")
    set_port_status(root, 0)
    with Ctx("usbnonote") as c:
        d = c.daemon([device(test_product(), port="3-3")], env={"TTO_USB_ROOT": root})
        blocker = "%s.usb-reset.tmp.%d" % (d.state, d.proc.pid)
        os.mkdir(blocker)
        try:
            r = c.receiver()
            r.wait("/touch/device/t/usb_watched_port", lambda x: x.args == ["3-3"])
            m = r.mark()
            set_port_status(root, 1)
            ev = r.wait("/touch/event", lambda x: x.args[0] == "usb" and x.args[2] == "error", since=m, timeout=6)
            check("was not reset: touch-to-osc could not write" in ev.args[1], "the event %s" % ev.args)
            r.wait("/touch/device/t/reason", lambda x: "could not reset its USB connection by itself" in x.args[0], since=m, timeout=3)
            r.none("/touch/event", lambda x: x.args[0] == "usb" and x.args[2] == "error", during=5, since=r.mark())
            with open(unbind) as f:
                check(f.read() == "", "the hub was unbound without the note that lets a cut-short reset be finished")
            check(r.all(0, "/touch/device/t/usb_resets")[-1].args == [0], "a reset that was not done was counted: %s" % r.all(0, "/touch/device/t/usb_resets")[-1].args)
            m = r.mark()
            check(req(r, "/touch/device/t/enabled", 0) == ["ok", ""], "turn it off")
            r.wait("/touch/event", lambda x: x.args[0] == "usb" and "is turned off, so the USB reset that failed no longer matters" in x.args[1], since=m, timeout=3)
            r.wait("/touch/device/t/reasons", lambda x: not any("was not reset" in a for a in x.args), since=m, timeout=3)
            m = r.mark()
            check(req(r, "/touch/device/t/enabled", 1) == ["ok", ""], "turn it on")
            again = r.wait("/touch/event", lambda x: x.args[0] == "usb" and x.args[2] == "error", since=m, timeout=6)
            check("was not reset: touch-to-osc could not write" in again.args[1], "turned back on, the event %s" % again.args)
        finally:
            os.rmdir(blocker)
        m = r.mark()
        check(req(r, "/touch/device/t/usb_reset") == ["ok", ""], "a usb_reset asked for")
        r.wait("/touch/event", lambda x: x.args[0] == "usb" and "USB bus 3 reset in" in x.args[1], since=m, timeout=4)
        with open(unbind) as f:
            check(f.read() == "3-0:1.0", "the reset asked for did not unbind the hub")
        r.wait("/touch/reasons", lambda x: not any("was not reset" in a for a in x.args), since=m, timeout=3)
        back = r.wait("/touch/event", automatic_reset(1), since=m, timeout=6)
        check(back.args[2:] == ["warning", "t"], "recovery by itself after the reset asked for worked: %s" % back.args)


@test(slow=True)
def a_screen_that_comes_back_for_a_moment_is_not_forgiven_its_usb_resets():
    root = stuck_usb_tree("usb-flap")
    with Ctx("usbflap") as c:
        p = test_product()
        c.daemon([device(p, port="3-3")], env={"TTO_USB_ROOT": root})
        r = c.receiver()
        r.wait("/touch/device/t/usb_watched_port", lambda x: x.args == ["3-3"])
        r.wait("/touch/event", automatic_reset(1), timeout=6)
        # it reads for a moment (under the 6 s that count as back, a tenth of the real 60 s), then is stuck again; once more when the
        # kernel took so long to let go of it that it was no moment
        for _ in range(4):
            m = r.mark()
            s = c.screen(p, phys="3-3")
            connected(r, since=m, timeout=RESTART)
            back = r.wait("/touch/event", lambda x: x.args[0] == "usb" and "is back after 1 USB reset" in x.args[1], since=m, timeout=4)
            time.sleep(1.5)
            check(len(r.all(m, "/touch/event", lambda x: x.args[0] == "usb" and "is back after" in x.args[1])) == 1, "it is said to be back more than once")
            m = r.mark()
            s.destroy()
            c.screens.remove(s)
            gone = r.wait("/touch/event", lambda x: x.args[0] == "device" and " lost: " in x.args[1], since=m, timeout=RESTART)
            second = r.wait("/touch/event", automatic_reset(), since=m, timeout=12)
            if gone.at - back.at < 5:
                break
        check("(attempt 2 of 5" in second.args[1], "the reset after a moment of reading started the count again: %s" % second.args[1])
        check(second.at - back.at >= 3.4, "the second reset came %.1f s after the screen read again (the second wait is 2 s after it is stuck)" % (second.at - back.at))
        # read for longer than that, it has earned a new count (looked at once a second: 6 s can take 8 to be seen)
        m = r.mark()
        s = c.screen(p, phys="3-3")
        connected(r, since=m)
        time.sleep(10)
        m = r.mark()
        s.destroy()
        c.screens.remove(s)
        third = r.wait("/touch/event", automatic_reset(), since=m, timeout=8)
        check("(attempt 1 of 5" in third.args[1], "after 10 s of reading the count went on: %s" % third.args[1])


@test()
def a_usb_reset_asked_for_right_after_another_is_refused():
    root = stuck_usb_tree("usb-again")
    set_port_status(root, 0)
    with Ctx("usbagain") as c:
        c.daemon([device(test_product(), port="3-3")], env={"TTO_USB_ROOT": root})
        r = c.receiver()
        r.wait("/touch/device/t/usb_watched_port", lambda x: x.args == ["3-3"])
        m = r.mark()
        check(req(r, "/touch/device/t/usb_reset") == ["ok", ""], "the first usb_reset")
        r.wait("/touch/event", lambda x: x.args[0] == "usb" and "USB bus 3 reset in" in x.args[1], since=m, timeout=4)
        got = req(r, "/touch/device/t/usb_reset")
        check(got[0] == "refused" and "a USB reset was asked for a moment ago; the next one is taken in 1 s" in got[1], "a second usb_reset at once: %s" % got)
        check(len(r.all(m, "/touch/event", lambda x: x.args[0] == "usb" and "USB bus 3 reset in" in x.args[1])) == 1, "the refused reset was done")
        time.sleep(0.7)
        m = r.mark()
        check(req(r, "/touch/device/t/usb_reset") == ["ok", ""], "a usb_reset after the wait")
        r.wait("/touch/event", lambda x: x.args[0] == "usb" and "USB bus 3 reset in" in x.args[1], since=m, timeout=4)


class UsbMachine:
    """For this test and all it starts: a machine whose input devices are the virtual screens plugged in here, each on a USB port. They
    are in another /sys/class/input, which a mount namespace puts in the place of the real one, and in the USB tree for TTO_USB_ROOT."""

    def __init__(self, name):
        self.root = os.path.join(RUN_DIR, name)
        shutil.rmtree(self.root, ignore_errors=True)
        self.devices = os.path.join(self.root, "sys", "bus", "usb", "devices")
        self.hub = os.path.join(self.root, "sys", "bus", "usb", "drivers", "hub")
        self.inputs = os.path.join(self.root, "input")
        self.env = {"TTO_USB_ROOT": self.root}
        for folder in (self.devices, self.hub, self.inputs, os.path.join(self.root, "port-status")):
            os.makedirs(folder)
        for f in ("bind", "unbind"):
            open(os.path.join(self.hub, f), "w").close()
        libc = ctypes.CDLL(None, use_errno=True)
        new_mounts, bind, recursive, private = 0x20000, 0x1000, 0x4000, 0x40000
        if libc.unshare(new_mounts) or libc.mount(b"none", b"/", None, recursive | private, None) or \
                libc.mount(self.inputs.encode(), b"/sys/class/input", None, bind, None):
            raise OSError(ctypes.get_errno(), "a mount namespace: " + os.strerror(ctypes.get_errno()))

    def add(self, port, **files):
        folder = os.path.join(self.devices, port)
        os.makedirs(folder)
        for name, text in dict(files, busnum=port.split("-")[0], devpath=port.split("-")[1], idVendor="7470").items():
            with open(os.path.join(folder, name), "w") as f:
                f.write(text + "\n")
        return folder

    def add_hub(self, port):
        self.add(port, devnum="2", product="USB2.0 Hub")
        os.makedirs(os.path.join(self.devices, port + ":1.0", "driver"))

    def remove(self, port):
        shutil.rmtree(os.path.join(self.devices, port))

    def status(self, port, bits):
        with open(os.path.join(self.root, "port-status", port), "w") as f:
            f.write("%d\n" % bits)

    def plug(self, port, screen, serial):
        real = "/sys/devices/virtual/input/" + screen.sysname
        at = os.path.join(self.add(port, serial=serial), port + ":1.0", "input", screen.sysname)
        for name in ("name", "phys", "properties", "id/vendor", "id/product", "capabilities/abs", "capabilities/key"):
            os.makedirs(os.path.dirname(os.path.join(at, name)), exist_ok=True)
            shutil.copyfile(os.path.join(real, name), os.path.join(at, name))
        event = os.path.join(self.inputs, os.path.basename(screen.node))
        os.makedirs(event)
        os.symlink(at, os.path.join(event, "device"))
        # as udev does with a new node, which is when it is looked at again
        os.chmod(screen.node, 0o660)

    def unplug(self, port, screen):
        shutil.rmtree(os.path.join(self.inputs, os.path.basename(screen.node)))
        self.remove(port)
        screen.destroy()


@test(slow=True)
def a_screen_behind_a_usb_hub_is_known_by_its_port_and_reset_there_when_the_kernel_gives_up_on_it():
    usb = UsbMachine("usb-machine")
    usb.add_hub("3-1")
    with Ctx("usbport") as c:
        p = test_product()

        def plug_in():
            s = c.screen(p, phys="usb-0000:00:14.0-1.4/input0")
            usb.plug("3-1.4", s, "SN 1")
            return s

        def listed():
            out = run_tool(["--list", "--config=" + d.config], env=dict(os.environ, **usb.env))
            check(out.returncode == 0 and "usb %04x:%04x, serial \"SN 1\", port 3-1.4\n" % (TEST_VENDOR, p) in out.stdout and
                  'read as device "t" in the config' in out.stdout, "--list: %s" % out.stdout)
            return out.stdout

        def kept():
            with open(d.state) as f:
                return 't = "3-1.4"' in f.read()

        s = plug_in()
        d = c.daemon([device(p)], name="usbport", env=usb.env)
        r = c.receiver()
        connected(r)
        r.wait("/touch/device/t/port", lambda x: x.args == ["3-1.4"])
        r.wait("/touch/device/t/usb", lambda x: x.args == ["%04x:%04x SN 1" % (TEST_VENDOR, p)])
        r.wait("/touch/device/t/usb_watched_port", lambda x: x.args == ["3-1.4"])
        check("t is on USB port 3-1.4; a USB reset for it resets the USB hub 3-1 (" in d.log_text(), "the log: %s" % d.log_text())
        check("    a USB reset for it resets the USB hub 3-1, which holds nothing else\n" in listed(), "--list: %s" % listed())
        usb.add("3-1.2", product="Test Keyboard")
        check("resets the USB hub 3-1, which also holds Test Keyboard (3-1.2)\n    so usb_recovery never resets it by itself" in listed(), "--list: %s" % listed())
        usb.remove("3-1.2")
        time.sleep(1)
        check(kept(), "the port is not kept for the next run")

        # it drops out, and the kernel does not get it going again
        m = r.mark()
        s.touch(0, 1, 100, 100)
        s.frame()
        r.wait("/touch/t/down", since=m)
        usb.status("3-1.4", 1)
        usb.unplug("3-1.4", s)
        r.wait("/touch/t/cancel", since=m, timeout=3)
        r.wait("/touch/device/t/usb_port_state", lambda x: x.args == ["plugged in but not set up"], since=m, timeout=6)
        reset = r.wait("/touch/event", lambda x: x.args[0] == "usb" and "reset the USB hub 3-1 in " in x.args[1], since=m, timeout=8).args[1]
        check("something is plugged into USB port 3-1.4 but the kernel has not set it up" in reset and "attempt 1 of 5, nothing else was on it" in reset, reset)
        for f in ("unbind", "bind"):
            with open(os.path.join(usb.hub, f)) as fh:
                check(fh.read() == "3-1:1.0", "%s was not written" % f)
        m = r.mark()
        s = plug_in()
        connected(r, since=m, timeout=20)
        r.wait("/touch/event", lambda x: x.args[0] == "usb" and "t is back after " in x.args[1] and " USB reset" in x.args[1], since=m, timeout=4)

        # the next run knows the port too, whether the screen is there or not
        usb.unplug("3-1.4", s)
        check(d.stop() == 0, "exit code")
        c.daemons.remove(d)
        m = r.mark()
        d = c.daemon([device(p)], name="usbport", keep_settings=True, env=usb.env)
        r.wait("/touch/device/t/usb_watched_port", lambda x: x.args == ["3-1.4"], since=m, timeout=6)
        r.wait("/touch/device/t/usb_port_state", lambda x: x.args == ["plugged in but not set up"], since=m, timeout=6)
