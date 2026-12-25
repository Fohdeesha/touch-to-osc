"""The command line and the watch tool."""

import os
import re
import signal
import socket
import subprocess
import sys
import threading
import time

from harness import (BUILD, DAEMON_PORT, KERNEL, OSC_API, RUN_DIR, TEST_VENDOR, Ctx, Failure, OpenFolder, check, connected, device, run_command, run_tool,
                     sanitizer_marks, test, test_product)
from uinput import try_grab
import watch


class Tool:
    """The daemon's binary run as a command that takes a while: what it prints can be waited for."""

    def __init__(self, name, *args):
        os.makedirs(RUN_DIR, exist_ok=True)
        self.path = os.path.join(RUN_DIR, name + "-tool.log")
        with open(self.path, "w") as out:
            self.proc = subprocess.Popen([os.path.join(BUILD, "touch-to-osc")] + list(args), stdout=out, stderr=subprocess.STDOUT)

    def text(self):
        with open(self.path) as f:
            return f.read()

    def shows(self, what, timeout=20):
        began = time.time()
        while what not in self.text():
            if self.proc.poll() is not None or time.time() - began > timeout + KERNEL.allowance():
                raise Failure("it never printed %r: %s" % (what, self.text()[-1500:]))
            time.sleep(0.02)

    def end(self, timeout=60):
        """Its exit code, everything it printed, and the processor time it took."""
        timer = threading.Timer(timeout, self.proc.kill)
        timer.start()
        try:
            _, status, usage = os.wait4(self.proc.pid, 0)
        finally:
            timer.cancel()
        self.proc.returncode = os.WEXITSTATUS(status) if os.WIFEXITED(status) else -os.WTERMSIG(status)
        out = self.text()
        check(not sanitizer_marks(out), "sanitizer report: %s" % out[-2000:])
        return self.proc.returncode, out, usage.ru_utime + usage.ru_stime


@test()
def list_names_the_device_reading_each_screen_and_a_block_for_the_rest():
    with Ctx("list") as c:
        p = test_product()
        pid = os.getpid()
        c.screen(p, phys="tto-la-%d" % pid)
        c.screen(p, phys="tto-lb-%d" % pid)
        cfg = os.path.join(RUN_DIR, "list.toml")
        with open(cfg, "w") as f:
            f.write('[osc]\nallowed_ips = ["127.0.0.1"]\n[paths]\nsettings = ""\nstate = ""\n[[device]]\nid = "screen"\nusb = "%04x:%04x"\n' % (TEST_VENDOR, p))
        time.sleep(0.3)
        out = run_tool(["--list", "--config=" + cfg]).stdout
        blocks = out.split("\n\n")
        a = [b for b in blocks if "tto-la-%d" % pid in b]
        b = [b for b in blocks if "tto-lb-%d" % pid in b and "id %04x" % TEST_VENDOR in b]
        check(len(a) == 1 and 'read as device "screen" in the config' in a[0], "screen a: %s" % out)
        check(len(b) == 1 and "not read by the config; to read it, add this to the config:" in b[0] and 'match_usb = "%04x:%04x"' % (TEST_VENDOR, p) in b[0] and
              'match_port = "tto-lb-%d"' % pid in b[0] and 'id = "screen2"' in b[0], "screen b: %s" % out)
        check("touch-to-osc --list --all shows them" in out and "not a touchscreen" not in out, "others: %s" % out)
        everything = run_tool(["--list", "--all", "--config=" + cfg]).stdout
        check("not a touchscreen" in everything and "--list --all shows them" not in everything, "--all: %s" % everything)
        dump = run_tool(["--dump=nope", "--config=" + cfg])
        check(dump.returncode == 1 and 'no device "nope" in the config (its devices: screen)' in dump.stdout, "--dump=nope: %d %s" % (dump.returncode, dump.stdout))
        with open(cfg, "a") as f:
            f.write('[[device]]\nid = "away"\nusb = "%04x:0001"\n' % TEST_VENDOR)
        out = run_tool(["--list", "--config=" + cfg])
        check('device "away" in the config (usb %04x:0001): no touchscreen here matches it' % TEST_VENDOR in out.stdout, "a screen that is not there: %s" % out.stdout)
        with open(cfg, "a") as f:
            f.write("bogus = 1\n")
        out = run_tool(["--list", "--config=" + cfg])
        check(out.returncode == 0 and "bogus: unknown key)" in out.stdout and "no config read; to read it, add this" in out.stdout, "a refused config: %s" % out.stdout)
        out = run_tool(["--dump", "--config=" + cfg])
        check(out.returncode == 2 and "config refused: " in out.stdout, "--dump with a refused config: %d %s" % (out.returncode, out.stdout))


@test()
def status_and_send_work_from_the_command_line():
    def cli(config, *args):
        return run_tool(["--config=" + config] + list(args))

    with Ctx("cli") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p, label="the screen")])
        r = c.receiver()
        connected(r)
        st = run_tool(["--config", d.config, "--status"])
        check(st.returncode == 0 and "health: ok" in st.stdout and "t (the screen): ok" in st.stdout and "reading tto-test-" in st.stdout
              and "), 0 contacts down" in st.stdout, st.stdout)
        sent = cli(d.config, "--send", "device/t/rotation", "90")
        check(sent.returncode == 0 and sent.stdout == "ok\n", "rotation: %d %s" % (sent.returncode, sent.stdout))
        r.wait("/touch/device/t/rotation", lambda x: x.args == [90], timeout=3)
        check(cli(d.config, "--send", "device/t/mirror", "x").returncode == 0, "a word")
        r.wait("/touch/device/t/mirror", lambda x: x.args == ["x"], timeout=3)
        bad = cli(d.config, "--send", "device/t/rotation", "45")
        check(bad.returncode == 6 and "refused: rotation must be 0, 90, 180 or 270" in bad.stdout, "45: %d %s" % (bad.returncode, bad.stdout))
        check(cli(d.config, "--send", "device/t/label", "s:42").returncode == 0, "label as text")
        r.wait("/touch/device/t/label", lambda x: x.args == ["42"], timeout=3)
        check(cli(d.config, "--send", "device/t/aspect", "1.778").returncode == 0, "aspect")
        r.wait("/touch/settings_file", lambda x: x.args == [d.settings], timeout=3)
        time.sleep(1.2)
        with open(d.settings) as f:
            check("aspect = 1.778\n" in f.read(), "a decimal is not saved as it was typed")
        cal = cli(d.config, "--send", "/touch/device/t/calibration", "1", "0", "-0.02", "0", "1", "0")
        check(cal.returncode == 0, "calibration: %s" % cal.stdout)
        r.wait("/touch/device/t/calibration", lambda x: len(x.args) == 6 and abs(x.args[2] + 0.02) < 1e-6, timeout=3)
        st = cli(d.config, "--status")
        saved = [line for line in st.stdout.splitlines() if line.startswith("saved over OSC (these win over the config file): ")]
        check(len(saved) == 1 and all(n in saved[0] for n in ("device/t/label", "device/t/rotation", "device/t/calibration")), st.stdout)
        empty = cli(d.config, "--send")
        check(empty.returncode == 1 and "--send needs an address" in empty.stdout, "no address: %d %s" % (empty.returncode, empty.stdout))
    cfg = os.path.join(RUN_DIR, "cli-nobody.toml")
    with open(cfg, "w") as f:
        f.write('[osc]\nlisten = "127.0.0.1:%d"\nallowed_ips = ["127.0.0.1"]\n[[device]]\nid = "t"\nusb = "7470:0001"\n' % DAEMON_PORT)
    for words in (["--status"], ["--send", "ping"]):
        out = cli(cfg, *words)
        check(out.returncode == 6 and "no answer from touch-to-osc on 127.0.0.1:%d" % DAEMON_PORT in out.stdout, "nobody: %d %s" % (out.returncode, out.stdout))
    with open(cfg, "a") as f:
        f.write("bogus = 1\n")
    out = cli(cfg, "--status")
    check(out.returncode == 6 and "bogus: unknown key; asking touch-to-osc on 127.0.0.1:9480)" in out.stdout, "a config that is refused: %d %s" % (out.returncode, out.stdout))


@test()
def the_command_line_says_so_when_its_machine_may_not_send_commands():
    for words in (["--status"], ["--send", "ping"]):
        with Ctx("cliout") as c:
            d = c.daemon([device(test_product())], allowed=("10.9.9.9",))
            out = run_tool(["--config=" + d.config] + words)
            check(out.returncode == 6 and "refused: 127.0.0.1 may not send commands here: add it to osc.allowed_ips" in out.stdout,
                  "%s: %d %s" % (words, out.returncode, out.stdout))


@test()
def version_and_help_go_to_the_output_and_end_well():
    out = run_tool(["--version"])
    check(out.returncode == 0 and re.fullmatch(r"touch-to-osc \d+\.\d+\.\d+ \(osc_api %d\)\n" % OSC_API, out.stdout), "--version: %d %s" % (out.returncode, out.stdout))
    for option in ("--help", "-h"):
        out = run_tool([option])
        check(out.returncode == 0 and out.stdout.startswith("usage: touch-to-osc") and "Exit codes: 0 good" in out.stdout, "%s: %d %s" % (option, out.returncode, out.stdout))


@test(alone=True)
def list_touch_names_the_unread_screen_that_was_touched():
    with Ctx("listtouch") as c:
        pa, pb = test_product(), test_product()
        pid = os.getpid()
        a = c.screen(pa, phys="tto-ta-%d" % pid)
        b = c.screen(pb, phys="tto-tb-%d" % pid)
        cfg = os.path.join(RUN_DIR, "listtouch.toml")
        with open(cfg, "w") as f:
            f.write('[osc]\nallowed_ips = ["127.0.0.1"]\n[paths]\nsettings = ""\nstate = ""\n[[device]]\nid = "t"\nusb = "%04x:%04x"\n' % (TEST_VENDOR, pa))
        time.sleep(0.3)
        tool = Tool("listtouch", "--list", "--touch", "8", "--config=" + cfg)
        tool.shows("touch one of the 1 touchscreen that no device reads")
        a.touch(0, 1, 100, 100)
        a.frame()
        time.sleep(0.3)
        b.touch(0, 1, 100, 100)
        b.frame()
        rc, out, _ = tool.end()
        check(rc == 0 and "touched: " in out and "tto-tb-%d" % pid in out and 'match_usb = "%04x:%04x"' % (TEST_VENDOR, pb) in out and
              "tto-ta-%d" % pid not in out.split("touched: ", 1)[1], "--list --touch: %d %s" % (rc, out))
        quiet = run_tool(["--list", "--touch=1", "--config=" + cfg])
        check(quiet.returncode == 1 and "nothing was touched in 1 s" in quiet.stdout, "nothing touched: %d %s" % (quiet.returncode, quiet.stdout))
        with open(cfg, "a") as f:
            f.write('[[device]]\nid = "u"\nusb = "%04x:%04x"\n' % (TEST_VENDOR, pb))
        none = run_tool(["--list", "--touch=5", "--config=" + cfg])
        check(none.returncode == 0 and "no touchscreen here is left unread by the config" in none.stdout, "all read: %d %s" % (none.returncode, none.stdout))


@test()
def check_config_without_root_says_to_use_sudo():
    with OpenFolder() as folder:
        settings = folder.write("settings.toml", '[device.t]\nlabel = "x"\n', 0o640)
        cfg = folder.write("sudo.toml", '[osc]\nallowed_ips = ["127.0.0.1"]\n[paths]\nsettings = "%s"\nstate = ""\n[[device]]\nid = "t"\n'
                           'usb = "7470:0001"\n' % settings)
        chk = run_command(OpenFolder.AS_NOBODY + [folder.binary, "--check-config", cfg], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True)
        check(chk.returncode == 0 and "can only be read by root: run it with sudo" in chk.stdout, "--check-config said %d: %s" % (chk.returncode, chk.stdout))
        chk = run_tool(["--check-config", cfg])
        check(chk.returncode == 0 and "wins over the config for: device/t/label" in chk.stdout, "as root: %d: %s" % (chk.returncode, chk.stdout))


@test(alone=True)
def the_command_line_refuses_what_would_start_a_second_daemon_by_mistake_and_does_not_spin_on_an_unplug():
    for option in ("--touch=5", "--all"):
        out = run_tool([option])
        check(out.returncode == 1 and "goes with --list" in out.stdout, "%s alone: %d %s" % (option, out.returncode, out.stdout))
    with Ctx("listunplug") as c:
        p = test_product()
        s = c.screen(p, phys="tto-tu-%d" % os.getpid())
        cfg = os.path.join(RUN_DIR, "listunplug.toml")
        with open(cfg, "w") as f:
            f.write('[osc]\nallowed_ips = ["127.0.0.1"]\n[paths]\nsettings = ""\nstate = ""\n[[device]]\nid = "t"\nusb = "7470:0001"\n')
        time.sleep(0.3)
        tool = Tool("listunplug", "--list", "--touch", "4", "--config=" + cfg)
        tool.shows("touch one of the 1 touchscreen that no device reads")
        s.destroy()
        rc, out, cpu = tool.end()
        check(rc == 1 and "was unplugged" in out, "--list --touch with its screen unplugged: %d %s" % (rc, out))
        check(cpu < 1.0, "it used %.1f s of processor time waiting on an unplugged screen" % cpu)


@test()
def the_watch_tool_follows_touches_and_survives_what_it_cannot_read():
    with Ctx("watchtool") as c:
        p = test_product()
        s = c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        log = os.path.join(RUN_DIR, "watchtool-out.log")
        tool = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "tools", "watch.py")
        with open(log, "w") as out:
            w = subprocess.Popen([sys.executable, tool, "--target", "127.0.0.1:%d" % DAEMON_PORT, "--port", str(DAEMON_PORT + 18), "--no-alive"], stdout=out,
                                 stderr=subprocess.STDOUT)

        def shown(what, timeout=5):
            deadline = time.time() + timeout
            while time.time() < deadline:
                with open(log) as f:
                    if what in f.read():
                        return
                time.sleep(0.05)
            with open(log) as f:
                raise Failure("the watch tool never printed %r: %s" % (what, f.read()[-1500:]))

        junk = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        stranger = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            shown("status /health 'ok'")
            s.touch(0, 1, 960, 540)
            s.frame()
            shown("/t/down 1 0.5000 0.5000")
            junk.bind(("127.0.0.1", DAEMON_PORT + 17))
            for data in (b"\x00\x01", b"", watch.encode("/touch/alive"), watch.encode("/touch/alive", "x", "y"), watch.encode("/touch/t/down", "x"),
                         watch.encode("/touch/t/up"), watch.encode("/touch/device/t/active", "x"),
                         b"#bundle\0" + b"\0" * 8 + b"\xff\xff\xff\xff", watch.encode("/touch/t/move", 99, 0.5, 0.5, 5, ("h", 5))):
                junk.sendto(data, ("127.0.0.1", DAEMON_PORT + 18))
            stranger.bind(("127.0.0.2", DAEMON_PORT + 17))
            stranger.sendto(watch.encode("/touch/bye", 1), ("127.0.0.1", DAEMON_PORT + 18))
            shown("leaving out packets from 127.0.0.2")
            shown("is not what OSC.md describes")
            shown("(ignored: this contact's down was not seen)")
            s.lift(0)
            s.frame()
            shown("/t/up 1 ")
            check(w.poll() is None, "the watch tool ended on a packet it could not read")
            s.touch(0, 2, 100, 100)
            s.frame()
            shown("/t/down 2 ")
            check(d.stop() == 0, "exit code")
            shown("/t/cancel 2 'stopping'")
            shown("BYE run")
            with open(log) as f:
                text = f.read()
            check("ENDED contact" not in text and "Traceback" not in text, "the watch tool's output: %s" % text[-1500:])
            w.send_signal(signal.SIGTERM)
            check(w.wait(5) == 0, "the watch tool's exit code %s" % w.returncode)
        finally:
            junk.close()
            stranger.close()
            if w.poll() is None:
                w.kill()
                w.wait()


@test()
def dump_shows_what_receivers_would_get():
    with Ctx("dump") as c:
        p = test_product()
        s = c.screen(p, tool=True, phys="tto-dump-%d" % os.getpid())
        cfg = os.path.join(RUN_DIR, "dump.toml")
        with open(cfg, "w") as f:
            f.write('[osc]\nallowed_ips = ["127.0.0.1"]\n[paths]\nsettings = ""\nstate = ""\n[[device]]\nid = "t"\nmatch_usb = "%04x:%04x"\n'
                    'enabled = false\nrotation = 180\n' % (TEST_VENDOR, p))
        s.touch(0, 5, 960, 540)
        s.frame()
        tool = Tool("dump", "--dump", "--config=" + cfg)
        tool.shows(" connected: ")
        free = try_grab(s.node)
        # the finger that was down before is no touch, and neither is a palm
        s.lift(0)
        s.frame()
        s.touch(0, 6, 192, 108)
        s.palm(0)
        s.frame()
        s.palm(0, on=False)
        s.lift(0)
        s.frame()
        s.touch(0, 7, 192, 108)
        s.frame()
        s.touch(0, 7, 384, 108)
        s.frame()
        s.lift(0)
        s.frame()
        s.touch(0, 8, 960, 540)
        s.frame()
        s.palm(0)
        s.frame()
        # what is not read by the time of an unplug is lost
        tool.shows("(palm)")
        s.destroy()
        rc, out, _ = tool.end()
        check(rc == 1 and "dropped off USB" in out, "--dump and an unplug: %d %s" % (rc, out))
        check(free, "--dump held the screen for itself")
        touches = [x.split("  ", 1)[1] for x in out.split("\n") if "  c" in x]
        check(touches == ["c1 down 192,108 -> 0.9000,0.9000", "c1 move 384,108 -> 0.8000,0.9000", "c1 up 384,108 -> 0.8000,0.9000",
                          "c2 down 960,540 -> 0.5000,0.5000", "c2 cancel 960,540 -> 0.5000,0.5000 (palm)"], "the touches it shows: %s" % out)
        check("on port tto-dump-%d" % os.getpid() in out, "the port: %s" % out)
        gone = run_tool(["--dump", "--config=" + cfg])
        check(gone.returncode == 1 and "no input device matches" in gone.stdout, "--dump without the screen: %d %s" % (gone.returncode, gone.stdout))


@test()
def dump_beside_the_service_says_that_it_holds_the_screen_and_what_to_do():
    with Ctx("dumpheld") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        out = run_tool(["--dump", "--config=" + d.config])
        check(out.returncode == 1 and "another program holds" in out.stdout and "systemctl stop touch-to-osc, dump, then" in out.stdout,
              "--dump of a screen that is held: %d %s" % (out.returncode, out.stdout))
        check(r.wait("/touch/alive", since=r.mark()).args[3] == "ok", "the service lost its screen to --dump")
