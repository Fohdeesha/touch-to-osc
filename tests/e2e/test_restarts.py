"""Starts, restarts, and what is kept between runs."""

import os
import re
import shutil
import signal
import socket
import subprocess
import time

from harness import (BUILD, DAEMON_PORT, KERNEL, MEASURED, OSC_API, RESTART, RUN_DIR, Ctx, Failure, OpenFolder, check, connected, device, exit_code,
                     log_lines, next_seq, raw_messages, raw_receiver, req, run_command, run_tool, said_at, sanitizer_marks, test, test_product)
import watch


@test()
def a_second_copy_on_the_same_port_is_refused():
    with Ctx("twice") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        log = os.path.join(RUN_DIR, "twice-second.log")
        with open(log, "w") as out:
            proc = subprocess.Popen([os.path.join(BUILD, "touch-to-osc"), "--config=" + d.config], stdout=out, stderr=subprocess.STDOUT)
            rc = exit_code(proc, 5)
        check(rc is not None, "a second copy started on the port the first one listens on")
        with open(log) as f:
            text = f.read()
        check(rc == 3, "the second copy exited with %s, not 3: %s" % (rc, text[-600:]))
        check("cannot listen" in text and "systemctl stop touch-to-osc" in text, "message: %s" % text[-600:])
        m = r.mark()
        check(req(r, "/touch/ping") == ["ok", ""], "the first copy still answers")
        r.wait("/touch/pong", since=m)


@test()
def an_address_that_is_not_this_machines_is_refused_with_what_to_do():
    with OpenFolder() as folder:
        cfg = folder.write("away.toml", '[osc]\nlisten = "192.0.2.77:9480"\nallowed_ips = ["127.0.0.1"]\n[paths]\nsettings = ""\nstate = ""\n[[device]]\nid = "t"\n'
                           'match_usb = "7470:0001"\n')
        out = run_tool(["--config=" + cfg])
        check(out.returncode == 3 and "cannot listen on UDP 192.0.2.77:9480" in out.stdout and
              "that address is not one of this machine's; change osc.listen in %s" % cfg in out.stdout, "exit %d: %s" % (out.returncode, out.stdout))


@test()
def the_port_kept_for_a_screen_goes_with_the_screen():
    def ports():
        with open(state) as f:
            return re.findall(r"^(\w+) = \"([\d.-]+)\"$", f.read(), re.M)

    with Ctx("keptports") as c:
        p = test_product()
        c.screen(p)
        state = os.path.join(RUN_DIR, "keptports-state.toml")
        os.makedirs(RUN_DIR, exist_ok=True)
        with open(state, "w") as f:
            f.write('[usb_ports]\nt = "3-3"\ngone = "3-4"\n')
        c.daemon([device(p)], name="keptports", keep_settings=True)
        r = c.receiver()
        connected(r)
        r.wait("/touch/device/t/usb_watched_port", lambda x: x.args == ["3-3"])
        time.sleep(1)
        check(ports() == [("t", "3-3")], "a device the config no longer has: %s" % ports())
        # told to read another screen, it may be on any port
        check(req(r, "/touch/device/t/match_serial", "another") == ["ok", ""], "match_serial")
        time.sleep(1.5)
        check(ports() == [], "after it was told to read another screen: %s" % ports())


@test()
def restart_starts_again_with_a_new_run():
    with Ctx("restart") as c:
        p = test_product()
        s = c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        run1 = r.wait("/touch/alive", timeout=2.5).args[1]
        s.touch(0, 1, 10, 10)
        s.frame()
        c1 = r.wait("/touch/t/down").args[0]
        m = r.mark()
        check(req(r, "/touch/restart") == ["ok", ""], "restart refused")
        cancel = r.wait("/touch/t/cancel", since=m)
        check(cancel.args[:2] == [c1, "restarting"], "cancel %s" % cancel.args)
        bye = r.wait("/touch/bye", since=m)
        check(bye.args == [run1], "bye %s for run %s" % (bye.args, run1))
        r.wait("/touch/alive", lambda x: x.args[1] != run1, since=m, timeout=RESTART)
        check(d.proc.poll() is None, "the daemon process ended instead of starting again")
        connected(r, since=m)
        m2 = r.mark()
        s.touch(0, 1, 30, 30)
        s.frame()
        r.none("/touch/t/down", during=0.3, since=m2)
        s.lift(0)
        s.frame()
        s.touch(0, 2, 20, 20)
        s.frame()
        r.wait("/touch/t/down", since=m2)
        check(d.log_text().count("(osc_api %d), run" % OSC_API) == 2, "expected two start banners in the log")


@test()
def restart_is_refused_when_the_config_would_be():
    with Ctx("restartbad") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        with open(d.config, "a") as f:
            f.write("\nbogus = 1\n")
        got = req(r, "/touch/restart")
        check(got[0] == "refused" and "keeps running" in got[1] and "bogus: unknown key" in got[1], "got %s" % got)
        m = r.mark()
        r.send("/touch/restart")
        got = r.wait("/touch/error", since=m, timeout=5).args
        check(got[0] == "/touch/restart" and "keeps running" in got[1] and "bogus: unknown key" in got[1], "outside a request: %s" % got)
        check(d.proc.poll() is None, "the daemon stopped")
        r.none("/touch/bye", during=0.2, since=0)


@test()
def a_repeated_restart_request_is_answered_without_restarting_again():
    with Ctx("restartonce") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        run1 = r.wait("/touch/alive", timeout=2.5).args[1]
        s = next_seq()
        m = r.mark()
        r.send("/touch/request", s, "/touch/restart")
        check(r.wait("/touch/reply", lambda x: x.args[0] == s, since=m).args[1:] == ["ok", ""], "restart")
        run2 = r.wait("/touch/alive", lambda x: x.args[1] != run1, since=m, timeout=RESTART).args[1]
        m = r.mark()
        r.send("/touch/request", s, "/touch/restart")
        check(r.wait("/touch/reply", lambda x: x.args[0] == s, since=m).args[1:] == ["ok", ""], "the repeated request's reply")
        r.none("/touch/bye", during=2.0, since=m)
        check(r.wait("/touch/alive", since=m).args[1] == run2, "the run changed again")
        check(d.log_text().count("(osc_api ") == 2, "expected two start banners in the log")
    with Ctx("addonce") as c:
        pa, pb = test_product(), test_product()
        c.screen(pa)
        c.screen(pb)
        d = c.daemon([device(pa)])
        r = c.receiver()
        connected(r)
        run1 = r.wait("/touch/alive", timeout=2.5).args[1]
        s = next_seq()
        m = r.mark()
        r.send("/touch/request", s, "/touch/devices/add", "b", "7470:%04x" % pb, "")
        first = r.wait("/touch/reply", lambda x: x.args[0] == s, since=m).args[1:]
        check(first == ["ok", "restarting to apply it; then touch-to-osc reads b too"], "add %s" % first)
        run2 = r.wait("/touch/alive", lambda x: x.args[1] != run1, since=m, timeout=RESTART).args[1]
        m = r.mark()
        r.send("/touch/request", s, "/touch/devices/add", "b", "7470:%04x" % pb, "")
        check(r.wait("/touch/reply", lambda x: x.args[0] == s, since=m).args[1:] == first, "the repeated request's reply")
        r.none("/touch/bye", during=1.5, since=m)
        check(r.wait("/touch/alive", since=m).args[1] == run2, "the run changed again")


@test()
def restart_is_refused_when_the_new_listen_port_cannot_be_used():
    with Ctx("restartport") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        taken = DAEMON_PORT + 19
        busy = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        busy.bind(("127.0.0.1", taken))
        try:
            with open(d.config) as f:
                text = f.read()
            with open(d.config, "w") as f:
                f.write(text.replace("127.0.0.1:%d" % DAEMON_PORT, "127.0.0.1:%d" % taken))
            got = req(r, "/touch/restart")
            check(got[0] == "refused" and "would listen on UDP 127.0.0.1:%d, which cannot be used" % taken in got[1], "got %s" % got)
            time.sleep(0.5)
            check(d.proc.poll() is None, "the daemon stopped")
        finally:
            busy.close()


@test()
def restart_is_refused_when_the_installed_program_would_not_start():
    with Ctx("restartnew") as c:
        p = test_product()
        c.screen(p)
        bindir = os.path.join(RUN_DIR, "restartnew-bin")
        shutil.rmtree(bindir, ignore_errors=True)
        os.makedirs(bindir)
        exe = os.path.join(bindir, "touch-to-osc")
        shutil.copy2(os.path.join(BUILD, "touch-to-osc"), exe)
        d = c.daemon([device(p)], binary=exe)
        r = c.receiver()
        connected(r)
        newer = exe + ".new"
        with open(newer, "w") as f:
            f.write("#!/bin/sh\necho \"this version refuses the config: osc.newkey is missing\"\nexit 2\n")
        os.chmod(newer, 0o755)
        os.rename(newer, exe)
        got = req(r, "/touch/restart")
        check(got[0] == "refused" and "would not start" in got[1] and "osc.newkey is missing" in got[1], "got %s" % got)
        time.sleep(0.5)
        check(d.proc.poll() is None, "the daemon stopped")
        shutil.rmtree(bindir, ignore_errors=True)


@test()
def a_refused_config_runs_on_the_copy_that_last_worked():
    with Ctx("lastgood") as c:
        p = test_product()
        s = c.screen(p)
        d = c.daemon([device(p)], name="lastgood")
        r = c.receiver()
        connected(r)
        deadline = time.time() + 3
        while time.time() < deadline:
            if os.path.exists(d.state) and "config_that_worked" in open(d.state).read():
                break
            time.sleep(0.05)
        check(d.stop() == 0, "the first daemon's exit code")
        r.close()
        d2 = c.daemon([device(p)], name="lastgood", keep_settings=True, extra="bogus = 1")
        r2 = c.receiver()
        connected(r2)
        r2.wait("/touch/health", lambda x: x.args == ["warning"])
        reasons = r2.wait("/touch/reasons", lambda x: any("the config file is refused" in a for a in x.args)).args
        check(any("osc.bogus: unknown key" in a and "copy of it that last worked" in a for a in reasons), "reasons %s" % reasons)
        m = r2.mark()
        s.touch(0, 1, 100, 100)
        s.frame()
        r2.wait("/touch/t/down", since=m)
        s.lift(0)
        s.frame()
        chk = run_command([os.path.join(BUILD, "touch-to-osc"), "--check-config=" + d2.config], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             universal_newlines=True)
        check(chk.returncode == 2 and "osc.bogus: unknown key" in chk.stdout and "copy of it that last worked" in chk.stdout,
              "--check-config said %d: %s" % (chk.returncode, chk.stdout))
    cfg = os.path.join(RUN_DIR, "nocopy.toml")
    with open(cfg, "w") as f:
        f.write('[osc]\nlisten = "127.0.0.1:%d"\nallowed_ips = ["127.0.0.1"]\nbogus = 1\n[paths]\nsettings = ""\nstate = ""\n[[device]]\nid = "t"\nusb = "7470:0001"\n'
                % DAEMON_PORT)
    run = run_command([os.path.join(BUILD, "touch-to-osc"), "--config=" + cfg], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True,
                         timeout=10)
    check(run.returncode == 2 and "config refused" in run.stdout, "without a copy that worked: %d: %s" % (run.returncode, run.stdout))


@test()
def subscribers_are_kept_over_a_restart_and_hear_the_new_run_at_once():
    with Ctx("keeplease") as c:
        p = test_product()
        s = c.screen(p)
        d = c.daemon([device(p)], allowed=("127.0.0.1", "127.0.0.2"))
        r = c.receiver(subscribe=False)
        r.subscribe(30)
        gone = c.receiver(subscribe=False, host="127.0.0.2")
        gone.subscribe(30)
        connected(r)
        run1 = r.wait("/touch/alive", timeout=2.5).args[1]
        gone.wait("/touch/alive", timeout=2.5)
        with open(d.config) as f:
            text = f.read()
        with open(d.config, "w") as f:
            f.write(text.replace('allowed_ips = ["127.0.0.1", "127.0.0.2"]', 'allowed_ips = ["127.0.0.1"]'))
        m = r.mark()
        mg = gone.mark()
        check(req(r, "/touch/restart") == ["ok", ""], "restart refused")
        bye = r.wait("/touch/bye", since=m)
        alive = r.wait("/touch/alive", lambda x: x.args[1] != run1, since=m, timeout=RESTART)
        # what lies between the bye and the new start is the kernel's time to let go of the screens, which can be long on a busy machine
        begun = said_at(log_lines(d, "(osc_api")[-1])
        MEASURED.append("restart: the first alive, to a subscriber kept over it, %.0f ms after the bye and %.0f ms after the new start" %
                        ((alive.at - bye.at) * 1000, (alive.at - begun) * 1000))
        check(alive.at - begun < 0.8, "the new run's first alive came %.2f s after its start" % (alive.at - begun))
        check(alive.args[3:6] == ["ok", 1, 1], "the first alive came before the screen was looked at: %s" % alive.args)
        r.wait("/touch/run", lambda x: x.args[0] != run1, since=m, timeout=1)
        connected(r, since=m)
        m2 = r.mark()
        s.touch(0, 1, 20, 20)
        s.frame()
        r.wait("/touch/t/down", since=m2)
        gone.none("/touch/alive", lambda x: x.args[1] != run1, during=1.5, since=mg)
        text = d.log_text()
        check("subscriber 127.0.0.1:%d kept over the restart" % r.port in text, "log: %s" % text[-1500:])
        check("subscriber 127.0.0.2:%d was not kept over the restart: it is no longer in osc.allowed_ips" % gone.port in text, "log: %s" % text[-1500:])


@test()
def devices_added_and_removed_over_osc_are_saved_and_applied_by_a_restart():
    with Ctx("devadd") as c:
        pa, pb = test_product(), test_product()
        c.screen(pa)
        d = c.daemon([device(pa)])
        r = c.receiver()
        connected(r)
        # screens found by the first scan, about 1.5 s after the start, count as there from the start and are not announced
        time.sleep(2)
        m = r.mark()
        sb = c.screen(pb)
        ours = lambda args: [a for a in args if " 7470:%04x " % pb in a]
        unused = r.wait("/touch/unused_screens", lambda x: ours(x.args), since=m, timeout=8)
        check(len(ours(unused.args)) == 1, "unused %s" % unused.args)
        r.wait("/touch/event", lambda x: x.args[0] == "screens" and "7470:%04x" % pb in x.args[1] and "devices/add" in x.args[1], since=m, timeout=2)
        for args, why in [(("t", "7470:%04x" % pb, ""), "there is a device t already"), (("B", "7470:%04x" % pb, ""), "the id may only use"),
                          (("device", "7470:%04x" % pb, ""), "is a name touch-to-osc uses"), (("b", "", ""), "would match nothing"),
                          (("b", "zz", ""), "match_usb must be")]:
            got = req(r, "/touch/devices/add", *args)
            check(got[0] == "refused" and why in got[1], "%s: %s" % (args, got))
        run1 = r.wait("/touch/alive", timeout=2.5).args[1]
        m = r.mark()
        r.sock.sendto(watch.encode_bundle([watch.encode("/touch/request", 901, "/touch/devices/add", "b", "7470:%04x" % pb, ""),
                                           watch.encode("/touch/device/t/rotation", 90)]), ("127.0.0.1", DAEMON_PORT))
        got = r.wait("/touch/reply", lambda x: x.args[0] == 901, since=m).args[1:]
        check(got == ["ok", "restarting to apply it; then touch-to-osc reads b too"], "add %s" % got)
        late = r.wait("/touch/error", lambda x: x.args[0] == "/touch/device/t/rotation", since=m)
        check("touch-to-osc is restarting" in late.args[1], "a command after it in the bundle: %s" % late.args)
        r.wait("/touch/bye", since=m)
        r.wait("/touch/alive", lambda x: x.args[1] != run1, since=m, timeout=RESTART)
        r.wait("/touch/devices", lambda x: x.args == ["t", "b"], since=m, timeout=3)
        connected(r, "b", since=m, timeout=4)
        r.wait("/touch/overrides", lambda x: "devices" in x.args, since=m, timeout=3)
        with open(d.settings) as f:
            check("devices_added" in f.read(), "the added device was not saved")
        r.wait("/touch/unused_screens", lambda x: ours(x.args) == [], since=m, timeout=8)
        check(req(r, "/touch/device/b/label", "the second") == ["ok", ""], "a setting on the added device")
        run2 = r.wait("/touch/alive", lambda x: x.args[1] != run1, timeout=2.5).args[1]
        m = r.mark()
        got = req(r, "/touch/devices/remove", "b")
        check(got == ["ok", "restarting to apply it; then touch-to-osc no longer reads b"], "remove %s" % got)
        r.wait("/touch/alive", lambda x: x.args[1] != run2, since=m, timeout=RESTART)
        r.wait("/touch/devices", lambda x: x.args == ["t"], since=m, timeout=3)
        r.wait("/touch/unused_screens", lambda x: len(ours(x.args)) == 1, since=m, timeout=8)
        got = req(r, "/touch/devices/remove", "t")
        check(got[0] == "refused" and "the only device" in got[1], "remove the last %s" % got)
        got = req(r, "/touch/devices/remove", "zz")
        check(got[0] == "refused" and "no device zz" in got[1], "remove a missing one %s" % got)
        m = r.mark()
        sb.destroy()
        r.wait("/touch/event", lambda x: x.args[0] == "screens" and "went away" in x.args[1] and "7470:%04x" % pb in x.args[1], since=m, timeout=8)
        check(d.log_text().count("(osc_api %d), run" % OSC_API) == 3, "expected three runs")


@test()
def listen_and_prefix_changed_over_osc_move_the_daemon_after_its_restart():
    with Ctx("listen") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        busy = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        busy.bind(("127.0.0.1", DAEMON_PORT + 9))
        try:
            got = req(r, "/touch/listen", "127.0.0.1:%d" % (DAEMON_PORT + 9))
            check(got[0] == "refused" and "cannot be used" in got[1], "a busy port %s" % got)
        finally:
            busy.close()
        check(req(r, "/touch/listen", "nowhere")[0] == "refused", "a bad address")
        run1 = r.wait("/touch/alive", timeout=2.5).args[1]
        m = r.mark()
        got = req(r, "/touch/listen", "127.0.0.1:%d" % (DAEMON_PORT + 8))
        check(got == ["ok", "restarting to apply it; then touch-to-osc listens on 127.0.0.1:%d: send commands there" % (DAEMON_PORT + 8)], "listen %s" % got)
        r.wait("/touch/alive", lambda x: x.args[1] != run1, since=m, timeout=RESTART)
        r.target = ("127.0.0.1", DAEMON_PORT + 8)
        m = r.mark()
        r.send("/touch/ping")
        r.wait("/touch/pong", since=m)
        r.wait("/touch/listen", lambda x: x.args == ["127.0.0.1:%d" % (DAEMON_PORT + 8)], timeout=3)
        run2 = r.wait("/touch/alive", lambda x: x.args[1] != run1, timeout=2.5).args[1]
        m = r.mark()
        got = req(r, "/touch/prefix", "/t2")
        check(got == ["ok", "restarting to apply it; then every address starts with /t2"], "prefix %s" % got)
        r.wait("/t2/alive", lambda x: x.args[1] != run2, since=m, timeout=RESTART)
        r.prefix = "/t2"
        m = r.mark()
        r.send("/t2/ping")
        r.wait("/t2/pong", since=m)
        s = next_seq()
        m = r.mark()
        r.send("/t2/request", s, "/t2/settings/forget")
        reply = r.wait("/t2/reply", lambda x: x.args[0] == s, since=m)
        check(reply.args[1] == "ok", "forget %s" % reply.args)
        r.prefix = "/touch"
        r.target = ("127.0.0.1", DAEMON_PORT)
        r.wait("/touch/alive", since=m, timeout=RESTART)
        connected(r, since=m, timeout=4)


@test()
def a_listen_address_saved_over_osc_is_where_the_command_line_looks_and_a_config_edit_takes_it_back():
    with Ctx("listencli") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)], name="listencli")
        r = c.receiver()
        connected(r)
        run1 = r.wait("/touch/alive", timeout=2.5).args[1]
        m = r.mark()
        moved = "127.0.0.1:%d" % (DAEMON_PORT + 7)
        check(req(r, "/touch/listen", moved)[0] == "ok", "listen")
        alive = r.wait("/touch/alive", lambda x: x.args[1] != run1, since=m, timeout=RESTART)
        r.wait("/touch/device/t/state", lambda x: x.args == ["ok"], since=r.items.index(alive), timeout=RESTART)
        with open(d.settings) as f:
            saved = f.read()
        check('listen = "%s"' % moved in saved and "[config_values]" in saved and 'listen = "127.0.0.1:%d"' % DAEMON_PORT in saved, "the settings file: %s" % saved)
        st = run_tool(["--config", d.config, "--status"])
        check(st.returncode == 0 and "health: ok" in st.stdout, "--status after the listen address moved: %d %s" % (st.returncode, st.stdout))
        ping = run_tool(["--config", d.config, "--send", "ping"])
        check(ping.returncode == 0 and ping.stdout.startswith("ok"), "--send after the listen address moved: %d %s" % (ping.returncode, ping.stdout))
        check(d.stop() == 0, "exit code")
        c.daemons.remove(d)
        again = "127.0.0.1:%d" % (DAEMON_PORT + 6)
        with open(d.config) as f:
            text = f.read()
        check('listen = "127.0.0.1:%d"' % DAEMON_PORT in text, "the test's config: %s" % text)
        with open(d.config, "w") as f:
            f.write(text.replace('listen = "127.0.0.1:%d"' % DAEMON_PORT, 'listen = "%s"' % again))
        log = os.path.join(RUN_DIR, "listencli-second.log")
        with open(log, "w") as out:
            proc = subprocess.Popen([os.path.join(BUILD, "touch-to-osc"), "--config=" + d.config], stdout=out, stderr=subprocess.STDOUT)
        try:
            deadline = time.time() + 8
            while "OSC on UDP" not in open(log).read() and time.time() < deadline and proc.poll() is None:
                time.sleep(0.05)
            text = open(log).read()
            check("OSC on UDP %s" % again in text, "after the config's own listen was changed it listens elsewhere: %s" % text[-900:])
            check('listen: the config file changed from "127.0.0.1:%d" to "%s" after "%s" was saved over OSC' % (DAEMON_PORT, again, moved) in text,
                  "no note about the config file winning: %s" % text[-900:])
        finally:
            proc.send_signal(signal.SIGTERM)
            rc = exit_code(proc, 10)
        check(rc == 0, "the second start's exit code %s" % rc)
        check(not sanitizer_marks(open(log).read()), "sanitizer report in %s" % log)


@test()
def a_setting_that_needs_a_restart_is_refused_when_it_cannot_be_saved():
    with Ctx("unsaved") as c:
        p = test_product()
        s = c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        run1 = r.wait("/touch/alive", timeout=2.5).args[1]
        s.touch(0, 1, 100, 100)
        s.frame()
        cid = r.wait("/touch/t/down").args[0]
        tmp = "%s.tmp.%d" % (d.settings, d.proc.pid)
        os.mkdir(tmp)
        try:
            m = r.mark()
            for command in (("/touch/devices/add", "b", "7470:0001", ""), ("/touch/prefix", "/t2"), ("/touch/listen", "127.0.0.1:%d" % (DAEMON_PORT + 5))):
                got = req(r, *command)
                check(got[0] == "refused" and "touch-to-osc keeps running as it is" in got[1] and "saving it to %s failed" % d.settings in got[1],
                      "%s with the settings file unwritable: %s" % (command[0], got))
            time.sleep(1.5)
            check(not r.all(m, "/touch/t/cancel") and not r.all(m, "/touch/bye"), "a refused setting cancelled a contact or restarted the daemon")
            check(all(x.args[1] == run1 for x in r.all(m, "/touch/alive")) and r.all(m, "/touch/alive"), "the run changed")
            check(not os.path.exists(d.settings), "a settings file appeared")
        finally:
            os.rmdir(tmp)
        m = r.mark()
        got = req(r, "/touch/devices/add", "b", "7470:0001", "")
        check(got[0] == "ok" and "restarting to apply it" in got[1], "with the disk back: %s" % got)
        cancel = r.wait("/touch/t/cancel", since=m)
        check(cancel.args[:2] == [cid, "restarting"], "cancel %s" % cancel.args)
        r.wait("/touch/alive", lambda x: x.args[1] != run1, since=m, timeout=RESTART)
        r.wait("/touch/devices", lambda x: x.args == ["t", "b"], since=m, timeout=3)
        s.lift(0)
        s.frame()


@test()
def settings_saved_for_a_restart_that_is_given_up_are_put_back():
    with Ctx("putback") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        # a folder where the file belongs: the save fails at its last step, so what is there then has to be seen to
        os.mkdir(d.settings)
        m = r.mark()
        got = req(r, "/touch/devices/add", "b", "7470:0001", "")
        check(got[0] == "refused" and "saving it to %s failed" % d.settings in got[1], "devices/add: %s" % got)
        r.wait("/touch/reasons", lambda x: any(a.startswith("removing %s failed" % d.settings) for a in x.args), since=m, timeout=3)
        os.rmdir(d.settings)


@test()
def a_config_with_three_quotes_in_a_row_still_has_its_copy_to_fall_back_on():
    with Ctx("quotes") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)], name="quotes", extra="# a comment with ''' three quotes in a row\n")
        r = c.receiver()
        connected(r)
        deadline = time.time() + 3
        while time.time() < deadline and not (os.path.exists(d.state) and "config_that_worked" in open(d.state).read()):
            time.sleep(0.05)
        check(d.stop() == 0, "the first daemon's exit code")
        r.close()
        d2 = c.daemon([device(p)], name="quotes", keep_settings=True, extra="# a comment with ''' three quotes in a row\nbogus = 1")
        check("cannot be read back" not in d2.log_text(), "the state file did not come back: %s" % d2.log_text()[-600:])
        r2 = c.receiver()
        connected(r2)
        reasons = r2.wait("/touch/reasons", lambda x: any("the config file is refused" in a for a in x.args)).args
        check(any("copy of it that last worked" in a for a in reasons), "reasons %s" % reasons)


@test()
def a_listen_port_saved_over_osc_that_cannot_be_used_says_where_it_comes_from():
    name = "busylisten"
    path = os.path.join(RUN_DIR, name + "-settings.toml")
    for f in (path, path + ".refused"):
        if os.path.exists(f):
            os.remove(f)
    with open(path, "w") as f:
        f.write('listen = "127.0.0.1:%d"\n' % (DAEMON_PORT + 9))
    busy = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    busy.bind(("127.0.0.1", DAEMON_PORT + 9))
    try:
        with Ctx(name) as c:
            try:
                c.daemon([device(test_product())], name=name, keep_settings=True)
                raise Failure("it started on a port that is in use")
            except Failure as e:
                text = str(e)
                check("exited at start (3)" in text, "not exit code 3: %s" % text)
                check("cannot listen on UDP 127.0.0.1:%d" % (DAEMON_PORT + 9) in text and "was set over OSC and is saved in %s" % path in text and
                      "delete its listen line" in text, "the message does not say the address is a saved setting: %s" % text)
    finally:
        busy.close()


@test()
def unfinished_saves_from_an_earlier_run_are_cleared_at_the_start():
    with Ctx("stale") as c:
        p = test_product()
        c.screen(p)
        base = os.path.join(RUN_DIR, "stale")
        left = [base + "-settings.toml.tmp.4242", base + "-state.toml.tmp.99999", base + "-state.toml.usb-reset.tmp.7"]
        kept = [base + "-settings.toml.tmp.old", base + "-settings.toml.keep"]
        for f in left + kept:
            with open(f, "w") as out:
                out.write("half")
        try:
            d = c.daemon([device(p)], name="stale")
            r = c.receiver()
            connected(r)
            check(not any(os.path.exists(f) for f in left), "left behind: %s" % [f for f in left if os.path.exists(f)])
            check(all(os.path.exists(f) for f in kept), "removed a file that is not an unfinished save: %s" % [f for f in kept if not os.path.exists(f)])
            check("removed 3 unfinished files" in d.log_text(), "the log does not say so: %s" % d.log_text()[-600:])
        finally:
            for f in left + kept:
                if os.path.exists(f):
                    os.remove(f)


@test(slow=True)
def a_failed_write_of_what_is_kept_between_runs_is_tried_again():
    with Ctx("stateretry") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)], name="stateretry")
        r = c.receiver()
        connected(r)
        deadline = time.time() + 3
        while time.time() < deadline and not (os.path.exists(d.state) and "config_that_worked" in open(d.state).read()):
            time.sleep(0.05)
        check(os.path.exists(d.state), "no state file after the start")
        line = "# a line that makes this a new config to keep a copy of"
        blocker = "%s.tmp.%d" % (d.state, d.proc.pid)
        os.mkdir(blocker)
        try:
            with open(d.config, "a") as f:
                f.write(line + chr(10))
            m = r.mark()
            check(req(r, "/touch/restart") == ["ok", ""], "restart")
            r.wait("/touch/reasons", lambda x: any("keeping what touch-to-osc learns between runs" in a and "trying again every 10 s" in a for a in x.args),
                   since=m, timeout=8)
            m = r.mark()
            check(line not in open(d.state).read(), "the write did not fail: the test proved nothing")
        finally:
            os.rmdir(blocker)
        r.wait("/touch/reasons", lambda x: not any("keeping what touch-to-osc learns" in a for a in x.args), since=m, timeout=16)
        deadline = time.time() + 2
        while time.time() < deadline and line not in open(d.state).read():
            time.sleep(0.05)
        check(line in open(d.state).read(), "the state file does not hold the new config copy after the retry")


def guard_config(name):
    path = os.path.join(RUN_DIR, name + ".toml")
    with open(path, "w") as f:
        f.write('[osc]\nlisten = "127.0.0.1:%d"\nallowed_ips = ["127.0.0.1"]\n[paths]\nsettings = ""\nstate = ""\n[[device]]\nid = "t"\nmatch_usb = "7470:%04x"\n'
                % (DAEMON_PORT, test_product()))
    return path


def guard_dir(name):
    path = os.path.join(RUN_DIR, name)
    shutil.rmtree(path, ignore_errors=True)
    os.makedirs(path)
    return path


def timed_start(cfg, rt):
    t0 = time.time()
    out = run_tool(["--config=" + cfg], env=dict(os.environ, RUNTIME_DIRECTORY=rt), timeout=90)
    return out.returncode, time.time() - t0, out.stdout


@test(slow=True)
def a_service_that_cannot_start_waits_longer_each_time():
    os.makedirs(RUN_DIR, exist_ok=True)
    cfg = guard_config("guard")
    rt = guard_dir("guard-rt")
    starts = os.path.join(rt, "starts")
    holder = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    holder.bind(("127.0.0.1", DAEMON_PORT))
    try:
        rc, took, out = timed_start(cfg, rt)
        check(rc == 3 and took < 1.8 and "cannot listen on UDP" in out and "it waits" not in out, "the first failed start: exit %d after %.1f s: %s" % (rc, took, out))
        check(open(starts).read().split()[0] == "1", "the count after one failed start: %r" % open(starts).read())
        rc, took, out = timed_start(cfg, rt)
        check(rc == 3 and took < 1.8 and "it waits" not in out, "the second failed start waited: exit %d after %.1f s: %s" % (rc, took, out))
        rc, took, out = timed_start(cfg, rt)
        check(rc == 3 and 2.0 <= took < 4.5, "the third failed start: exit %d after %.1f s: %s" % (rc, took, out))
        check("stopped within a minute of starting 2 times in a row; it waits 2 s before it starts this time" in out and "systemctl restart touch-to-osc" in out,
              "the third start does not say why it waits: %s" % out)
        check(out.index("it waits 2 s") < out.index("cannot listen on UDP"), "it tried to start before it waited: %s" % out)
        rc, took, out = timed_start(cfg, rt)
        check(rc == 3 and 4.0 <= took < 6.5 and "it waits 4 s" in out, "the fourth failed start: exit %d after %.1f s: %s" % (rc, took, out))
        check(open(starts).read().split()[0] == "4", "the count after four failed starts: %r" % open(starts).read())
        # a stop while it waits is a stop that was asked for: it ends at once, and the next start does not wait
        log = open(os.path.join(RUN_DIR, "guard-5.log"), "w")
        t0 = time.time()
        proc = subprocess.Popen([os.path.join(BUILD, "touch-to-osc"), "--config=" + cfg], stdout=log, stderr=subprocess.STDOUT, env=dict(os.environ, RUNTIME_DIRECTORY=rt))
        time.sleep(1.5)
        check(proc.poll() is None, "the fifth start did not wait (it should for 8 s)")
        proc.send_signal(signal.SIGTERM)
        rc = exit_code(proc, 5)
        log.close()
        text = open(os.path.join(RUN_DIR, "guard-5.log")).read()
        check(rc == 0 and time.time() - t0 < 4 and "it waits 8 s" in text and "stopping on SIGTERM" in text and "cannot listen" not in text,
              "stopped while waiting: exit %d after %.1f s: %s" % (rc, time.time() - t0, text))
        check(not sanitizer_marks(text), "sanitizer report: %s" % text[-2000:])
        check(not os.path.exists(starts), "a stop that was asked for left the count")
        rc, took, out = timed_start(cfg, rt)
        check(rc == 3 and took < 1.8 and "it waits" not in out, "the start after a stop that was asked for waited: exit %d after %.1f s: %s" % (rc, took, out))
        # a config that is refused ends the service until someone edits it: that is not counted either
        bad = os.path.join(RUN_DIR, "guard-bad.toml")
        with open(bad, "w") as f:
            f.write(open(cfg).read() + "nonsense = 1\n")
        for _ in range(4):
            t0 = time.time()
            out = run_tool(["--config=" + bad], env=dict(os.environ, RUNTIME_DIRECTORY=rt))
            check(out.returncode == 2 and time.time() - t0 < 1.8 and "it waits" not in out.stdout and not os.path.exists(starts),
                  "a refused config: exit %d after %.1f s, %s" % (out.returncode, time.time() - t0, out.stdout))
        # without a runtime folder (not the service) nothing is counted and nothing waits
        for _ in range(3):
            t0 = time.time()
            out = run_tool(["--config=" + cfg], env={k: v for k, v in os.environ.items() if k != "RUNTIME_DIRECTORY"})
            check(out.returncode == 3 and time.time() - t0 < 1.8 and "it waits" not in out.stdout, "a start by hand waited: %s" % out.stdout)
    finally:
        holder.close()
        shutil.rmtree(rt, ignore_errors=True)


@test(slow=True)
def a_run_that_is_killed_soon_after_it_starts_counts_and_one_that_lasts_does_not():
    os.makedirs(RUN_DIR, exist_ok=True)
    cfg = guard_config("guardkill")
    rt = guard_dir("guardkill-rt")
    starts = os.path.join(rt, "starts")
    env = dict(os.environ, RUNTIME_DIRECTORY=rt)
    procs = []

    def start(n):
        path = os.path.join(RUN_DIR, "guardkill-%d.log" % n)
        log = open(path, "w")
        proc = subprocess.Popen([os.path.join(BUILD, "touch-to-osc"), "--config=" + cfg], stdout=log, stderr=subprocess.STDOUT, env=env)
        procs.append(proc)
        deadline = time.time() + 15
        while "OSC on UDP" not in open(path).read():
            check(proc.poll() is None, "the daemon exited at start: %s" % open(path).read())
            check(time.time() < deadline, "the daemon did not start: %s" % open(path).read())
            time.sleep(0.02)
        log.close()
        return proc, path

    try:
        for n in range(2):
            proc, path = start(n)
            check("waits" not in open(path).read(), "start %d waited: %s" % (n, open(path).read()))
            proc.kill()
            proc.wait()
        check(open(starts).read().split()[0] == "2", "the count after two runs that were killed: %r" % open(starts).read())
        t0 = time.time()
        proc, path = start(2)
        check(time.time() - t0 >= 2.0 and "starting 2 times in a row; it waits 2 s" in open(path).read(), "the start after two killed runs: %.1f s, %s"
              % (time.time() - t0, open(path).read()))
        # 60 s of running and the count is gone: a crash after that starts again at once
        check(os.path.exists(starts), "the count went before the run had lasted")
        deadline = time.time() + 75
        while os.path.exists(starts) and time.time() < deadline:
            time.sleep(0.5)
        lasted = time.time() - t0
        check(not os.path.exists(starts) and lasted >= 60, "the count went after %.0f s of running (it should after 60)" % lasted)
        proc.kill()
        proc.wait()
        check(not sanitizer_marks(open(path).read()), "sanitizer report: %s" % open(path).read()[-2000:])
        t0 = time.time()
        proc, path = start(3)
        check(time.time() - t0 < 1.8 and "waits" not in open(path).read(), "the start after a run that lasted waited: %s" % open(path).read())
        proc.send_signal(signal.SIGTERM)
        check(exit_code(proc, 10) == 0, "it did not stop cleanly")
        check(not os.path.exists(starts), "a clean stop left the count")
    finally:
        for proc in procs:
            if proc.poll() is None:
                proc.kill()
                proc.wait()
        shutil.rmtree(rt, ignore_errors=True)


@test()
def a_lease_keeps_what_it_asked_for_over_a_restart():
    with Ctx("leasewants") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        port = c.next_port
        plain = raw_receiver(port)
        plain.sendto(watch.encode("/touch/subscribe", port, 30, "touches plain"), ("127.0.0.1", DAEMON_PORT))
        r.wait("/touch/event", lambda x: "%d added" % port in x.args[1])
        run = r.wait("/touch/alive", timeout=2.5).args[1]
        m = r.mark()
        check(req(r, "/touch/restart") == ["ok", ""], "restart")
        r.wait("/touch/alive", lambda x: x.args[1] != run, since=m, timeout=RESTART)
        connected(r, since=m)
        raw_messages(plain, 0.3)
        s.touch(0, 1, 100, 100)
        s.frame()
        s.lift(0)
        s.frame()
        got = raw_messages(plain, 1.3)
        check([t for a, t, _ in got if a == "/touch/t/down"] == [",iffi"], "the down after the restart: %s" % got)
        others = {a for a, _, _ in got} - {"/touch/t/down", "/touch/t/up", "/touch/alive", "/touch/device/t/active"}
        check(not others, "a lease for touches got %s after the restart" % others)
        plain.close()


@test()
def listen_moves_to_an_address_that_overlaps_the_one_in_use():
    with Ctx("overlap") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        for to in ("0.0.0.0:%d" % DAEMON_PORT, "127.0.0.1:%d" % DAEMON_PORT):
            m = r.mark()
            got = req(r, "/touch/listen", to)
            check(got[0] == "ok" and "listens on %s" % to in got[1], "listen %s: %s" % (to, got))
            r.wait("/touch/listen", lambda x: x.args == [to], since=m, timeout=6)


@test()
def a_second_copy_leaves_the_files_of_the_first_alone():
    with Ctx("twicefiles") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        check(req(r, "/touch/device/t/enabled", 0) == ["ok", ""], "off")
        r.wait("/touch/settings_file", lambda x: x.args == [d.settings], timeout=3)
        # one the second copy would refuse and set aside
        text = "[device.t]\nenabled = false\nnonsense = 1\n"
        with open(d.settings, "w") as f:
            f.write(text)
        second = run_tool(["--config=" + d.config])
        check(second.returncode == 3, "the second copy: %d %s" % (second.returncode, second.stdout))
        check(not os.path.exists(d.settings + ".refused"), "it set the settings of the first one aside")
        with open(d.settings) as f:
            check(f.read() == text, "it wrote into the settings of the first one")


@test()
def a_screen_removed_and_added_again_starts_clean():
    with Ctx("cleanstart") as c:
        pa, pb = test_product(), test_product()
        c.screen(pa)
        c.screen(pb)
        d = c.daemon([device(pa), device(0x1111, id="u", match_serial="only this one", rotation=180)])
        r = c.receiver()
        connected(r)

        def restarted_by(*args):
            m = r.mark()
            run = r.all(0, "/touch/alive")[-1].args[1]
            got = req(r, *args)
            check(got[0] == "ok" and "restarting to apply it" in got[1], "%s: %s" % (args, got))
            alive = r.wait("/touch/alive", lambda x: x.args[1] != run, since=m, timeout=RESTART)
            return r.items.index(alive)

        # one the config file has: its serial goes with the screen it was for, the rest of the file still counts
        check(req(r, "/touch/device/u/label", "old") == ["ok", ""], "label")
        m = restarted_by("/touch/devices/remove", "u")
        got = r.wait("/touch/overrides", since=m).args
        check(got == ["devices"], "after the remove: %s" % got)
        check(r.wait("/touch/devices", since=m).args == ["t"], "the devices after the remove")
        m = restarted_by("/touch/devices/add", "u", "7470:%04x" % pb, "")
        connected(r, "u", since=m)
        r.wait("/touch/device/u/match_serial", lambda x: x.args == [""], since=m)
        r.wait("/touch/device/u/label", lambda x: x.args == ["u"], since=m)
        r.wait("/touch/device/u/rotation", lambda x: x.args == [180], since=m)
        # one that was only ever added over OSC
        restarted_by("/touch/devices/add", "v", "7470:0002", "")
        for args in (("rotation", 90), ("mirror", "x"), ("enabled", 0)):
            check(req(r, "/touch/device/v/" + args[0], args[1])[0] == "ok", "%s" % (args,))
        restarted_by("/touch/devices/remove", "v")
        with open(d.settings) as f:
            check("device.v" not in f.read(), "settings of the removed device were kept")
        m = restarted_by("/touch/devices/add", "v", "7470:0003", "")
        for name, value in (("rotation", 0), ("mirror", ""), ("enabled", 1)):
            r.wait("/touch/device/v/" + name, lambda x: x.args == [value], since=m)
        m = restarted_by("/touch/settings/forget", "devices")
        check(r.wait("/touch/devices", since=m).args == ["t", "u"], "after forgetting the devices")
        m = r.mark()
        check(req(r, "/touch/settings/forget", "device/u") == ["ok", ""], "forget")
        r.wait("/touch/device/u/match_serial", lambda x: x.args == ["only this one"], since=m)


@test()
def a_screen_added_under_the_id_of_one_the_config_had_starts_clean():
    with Ctx("oldid") as c:
        p, q = test_product(), test_product()
        c.screen(p)
        c.screen(q)
        d = c.daemon([device(p), device(0x1111, id="u")], name="oldid")
        r = c.receiver()
        connected(r)
        for args in (("rotation", 90), ("enabled", 0)):
            check(req(r, "/touch/device/u/" + args[0], args[1])[0] == "ok", "%s" % (args,))
        check(d.stop() == 0, "exit code")
        c.daemons.remove(d)
        # its block goes from the config file: what was saved for it is kept, in case the id comes back there
        d = c.daemon([device(p)], name="oldid", keep_settings=True)
        check(log_lines(d, 'saved settings for device "u" are kept but not used'), "the log: %s" % d.log_text())
        m = r.mark()
        connected(r, since=m)
        run = r.wait("/touch/alive", since=m).args[1]
        got = req(r, "/touch/devices/add", "u", "7470:%04x" % q, "")
        check(got[0] == "ok", "devices/add: %s" % got)
        alive = r.wait("/touch/alive", lambda x: x.args[1] != run, since=m, timeout=RESTART)
        m = r.items.index(alive)
        connected(r, "u", since=m)
        for name, value in (("rotation", 0), ("enabled", 1)):
            r.wait("/touch/device/u/" + name, lambda x: x.args == [value], since=m)


@test()
def a_config_file_on_a_disk_that_hangs_holds_up_nothing():
    with Ctx("stuckconfig") as c:
        p = test_product()
        s = c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        os.remove(d.config)
        os.mkfifo(d.config)
        try:
            m = r.mark()
            time.sleep(1.5)
            check(req(r, "/touch/device/t/label", "meanwhile") == ["ok", ""], "label")
            s.touch(0, 1, 100, 100)
            s.frame()
            r.wait("/touch/t/down", since=m)
            time.sleep(2)
            alive = r.all(m, "/touch/alive")
            gaps = [b.at - a.at for a, b in zip(alive, alive[1:])]
            check(len(alive) >= 3 and max(gaps) < 1.5, "%d alives while the config file hangs, gaps %s" % (len(alive), gaps))
        finally:
            # one that opens it to write lets the reading go on, and ends it
            for _ in range(20):
                try:
                    os.close(os.open(d.config, os.O_WRONLY | os.O_NONBLOCK))
                except OSError:
                    break
                time.sleep(0.05)


@test()
def a_change_that_a_stop_refused_is_not_saved_after_all():
    with Ctx("refusedbystop") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        half = "%s.tmp.%d" % (d.settings, d.proc.pid)
        os.mkfifo(half)
        # the first save hangs, the second waits behind it, and the restart that the prefix needs waits behind both
        check(req(r, "/touch/device/t/label", "one") == ["ok", ""], "label")
        time.sleep(0.6)
        check(req(r, "/touch/device/t/label", "two") == ["ok", ""], "label again")
        time.sleep(1.2)
        r.send("/touch/request", 77, "/touch/prefix", "/other")
        time.sleep(0.3)
        m = r.mark()
        d.proc.send_signal(signal.SIGTERM)
        reply = r.wait("/touch/reply", lambda x: x.args[0] == 77, since=m)
        check(reply.args[1] == "refused" and "was stopped before it could restart" in reply.args[2], "the reply %s" % reply.args)
        r.wait("/touch/bye", since=m)
        fd = os.open(half, os.O_RDONLY | os.O_NONBLOCK)
        os.unlink(half)
        check(d.stop() == 0, "exit code")
        os.close(fd)
        with open(d.settings) as f:
            text = f.read()
        check('label = "two"' in text and "/other" not in text, "the settings file has %s" % text)


@test()
def a_stop_that_comes_while_it_starts_again_ends_it_in_good_order():
    for k in range(4):
        with Ctx("stopagain%d" % k) as c:
            d = c.daemon([device(test_product())])
            r = c.receiver()
            r.wait("/touch/alive")
            check(req(r, "/touch/restart") == ["ok", ""], "restart")
            deadline = time.time() + 15
            while not log_lines(d, "NOTICE restarting") and time.time() < deadline:
                time.sleep(0.0005)
            time.sleep(0.001 * k)
            rc = d.stop()
            check(rc == 0, "a stop %d ms after the end of a run: exit code %s" % (k, rc))


@test()
def a_restart_works_for_a_daemon_that_was_started_with_ended_children_ignored():
    with Ctx("sigchld") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)], ignore=(signal.SIGCHLD,))
        r = c.receiver()
        connected(r)
        run = r.wait("/touch/alive", timeout=2.5).args[1]
        m = r.mark()
        check(req(r, "/touch/restart") == ["ok", ""], "restart")
        r.wait("/touch/alive", lambda x: x.args[1] != run, since=m, timeout=RESTART)


def replace_program(path, script):
    """Another program in place of a running one, as a package upgrade does it."""
    with open(path + ".new", "w") as f:
        f.write("#!/bin/sh\n%s\n" % script)
    os.chmod(path + ".new", 0o755)
    os.replace(path + ".new", path)


@test()
def slow_checks_before_a_restart_hold_up_nothing_else():
    with OpenFolder() as folder, Ctx("slowcheck") as c:
        p = test_product()
        s = c.screen(p)
        d = c.daemon([device(p)], binary=folder.binary)
        r = c.receiver()
        connected(r)
        time.sleep(1)
        replace_program(folder.binary, "sleep 1.6; echo it does not like this config; exit 2")
        m, began = r.mark(), time.time()
        r.send("/touch/request", 70, "/touch/devices/add", "b", "7470:0001", "")
        time.sleep(0.2)
        # the same again is no second restart, and gets the same answer
        r.send("/touch/request", 70, "/touch/devices/add", "b", "7470:0001", "")
        check(req(r, "/touch/ping") == ["ok", ""], "a ping meanwhile")
        got = req(r, "/touch/device/t/rotation", 90)
        check(got == ["refused", "touch-to-osc is restarting: send it again in a moment"], "a setting meanwhile: %s" % got)
        s.touch(0, 1, 100, 100)
        s.frame()
        r.wait("/touch/t/down", since=m, timeout=0.5)
        s.lift(0)
        s.frame()
        answer = r.wait("/touch/reply", lambda x: x.args[0] == 70, since=m, timeout=4)
        check(answer.at - began > 1.4, "the answer came after %.1f s, before the check was over" % (answer.at - began))
        check(answer.args[1] == "refused" and "touch-to-osc keeps running" in answer.args[2] and "it does not like this config" in answer.args[2], "%s" % answer.args)
        time.sleep(1.2)
        answers = r.all(m, "/touch/reply", lambda x: x.args[0] == 70)
        check(len(answers) == 1, "%d answers to a request that was sent twice before its first answer" % len(answers))
        at = [x.at for x in r.all(0, "/touch/alive")]
        check(max(b - a for a, b in zip(at, at[1:])) < 1.6, "the heartbeat waited for the check")
        check(req(r, "/touch/device/t/rotation", 90) == ["ok", ""], "a setting after it")
        check(not os.path.exists(d.settings) or "devices_added" not in open(d.settings).read(), "the refused device was saved")


@test()
def a_stop_while_a_restart_is_checked_leaves_the_settings_as_they_are():
    with OpenFolder() as folder, Ctx("stopcheck") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)], binary=folder.binary)
        r = c.receiver()
        connected(r)
        check(req(r, "/touch/device/t/label", "kept") == ["ok", ""], "label")
        r.wait("/touch/settings_file", lambda x: x.args == [d.settings], timeout=3)
        replace_program(folder.binary, "sleep 1")
        m = r.mark()
        r.send("/touch/request", 71, "/touch/devices/add", "b", "7470:0001", "")
        time.sleep(0.3)
        check(d.stop() == 0, "exit code")
        got = r.wait("/touch/reply", lambda x: x.args[0] == 71, since=m).args
        check(got[1] == "refused" and "was stopped before it could restart" in got[2], "the answer %s" % got)
        with open(d.settings) as f:
            text = f.read()
        check('label = "kept"' in text and "devices_added" not in text, "the settings after the stop: %s" % text)


@test()
def the_start_says_where_a_screen_was_turned_off_and_a_removed_destination_stays_removed():
    with Ctx("startsays") as c:
        p = test_product()
        c.screen(p)
        kw = dict(name="startsays", destinations=["127.0.0.1:19494", "127.0.0.1:19495"])
        d = c.daemon([device(p), device(0x1111, id="u", enabled=False)], **kw)
        r = c.receiver()
        connected(r)
        check(req(r, "/touch/device/t/enabled", 0) == ["ok", ""], "off")
        check(req(r, "/touch/saved_destinations/remove", "127.0.0.1:19494") == ["ok", ""], "remove")
        check(d.stop() == 0, "exit code")
        c.daemons.remove(d)
        m = r.mark()
        d = c.daemon([device(p), device(0x1111, id="u", enabled=False)], keep_settings=True, **kw)
        for id_, where in (("t", "turned off by a saved setting"), ("u", "turned off in the config")):
            line = log_lines(d, "device %s (%s)" % (id_, id_))
            check(len(line) == 1 and where in line[0], "%s: %s" % (id_, line))
        r.wait("/touch/saved_destinations", lambda x: x.args == ["127.0.0.1:19495 touches status"], since=m, timeout=4)
        check(req(r, "/touch/settings/forget", "saved_destinations") == ["ok", ""], "forget")
        r.wait("/touch/saved_destinations", lambda x: len(x.args) == 2, since=m)


@test()
def the_service_manager_hears_of_start_life_restart_and_stop():
    with socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM) as s, Ctx("notify") as c:
        # a name in the abstract namespace: the folder of a test is longer than a socket's path may be
        s.bind("\0tto-notify-%d" % os.getpid())
        s.settimeout(0.05)
        said = []

        def hear(what, timeout=5):
            began = time.time()
            while what not in said:
                check(time.time() - began < timeout + KERNEL.allowance(), "never said %s: %s" % (what, said))
                try:
                    said.append(s.recv(4096).decode())
                except socket.timeout:
                    pass

        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)], env={"NOTIFY_SOCKET": "@tto-notify-%d" % os.getpid(), "WATCHDOG_USEC": "10000000"})
        hear("READY=1")
        hear("WATCHDOG=1")
        r = c.receiver()
        connected(r)
        del said[:]
        check(req(r, "/touch/restart") == ["ok", ""], "restart")
        hear("READY=1", timeout=RESTART)
        check(said[0] == "RELOADING=1" or "RELOADING=1" in said, "a restart said %s" % said)
        hear("WATCHDOG=1")
        d.proc.send_signal(signal.SIGTERM)
        hear("STOPPING=1")
