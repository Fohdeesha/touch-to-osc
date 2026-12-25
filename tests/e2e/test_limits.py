"""What floods, loops and faults may cost in the journal and on the disk."""

import fcntl
import os
import signal
import subprocess
import threading
import time

from harness import (BUILD, MEASURED, RESTART, Ctx, check, connected, device, exit_code, log_lines, req, test, test_product)


@test()
def a_journal_stream_variable_alone_does_not_change_how_it_logs():
    with Ctx("journalvar") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)], env={"JOURNAL_STREAM": "1:1"})
        r = c.receiver()
        connected(r)
        text = d.log_text()
        check("NOTICE touch-to-osc" in text and not any(line.startswith("<") for line in text.splitlines()), "log %s" % text[:400])


def file_versions(path, load):
    """How many different files stood at the path while load() ran: every save puts a new one there."""
    seen = set()
    stop = threading.Event()

    def poll():
        while not stop.is_set():
            try:
                st = os.stat(path)
                seen.add((st.st_ino, st.st_mtime_ns))
            except FileNotFoundError:
                pass
            time.sleep(0.0003)

    t = threading.Thread(target=poll, daemon=True)
    t.start()
    try:
        load()
    finally:
        stop.set()
        t.join(2)
    return len(seen)


@test()
def a_screen_turned_off_and_on_in_a_loop_is_saved_once_a_second():
    with Ctx("offonloop") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        s = c.receiver(subscribe=False)

        def loop():
            end = time.time() + 4
            n = 0
            while time.time() < end:
                s.send("/touch/device/t/enabled", n % 2)
                if n % 7 == 0:
                    s.send("/touch/device/t/rotation", (n % 3 + 1) * 90)
                n += 1
                time.sleep(0.003)
            # a slow build is still working through them: everything it does with them belongs to the count
            m = r.mark()
            r.send("/touch/request", 990001, "/touch/ping")
            r.wait("/touch/reply", lambda x: x.args[0] == 990001, since=m, timeout=30)

        versions = file_versions(d.settings, loop)
        MEASURED.append("a screen turned off and on in a loop for 4 s: the settings file was written %d times" % versions)
        check(versions >= 2, "the settings were not saved while they changed (%d files seen)" % versions)
        check(versions <= 10, "the settings file was written %d times in 4 s: every turn-off synced the disk" % versions)
        check(req(r, "/touch/device/t/enabled", 1) == ["ok", ""], "turn it on")
        check(req(r, "/touch/device/t/enabled", 0) == ["ok", ""], "turn it off")
        deadline = time.time() + 1.6
        while time.time() < deadline and not (os.path.exists(d.settings) and "enabled = false" in open(d.settings).read()):
            time.sleep(0.02)
        check("enabled = false" in open(d.settings).read(), "a screen turned off right after a save was not on the disk 1.6 s later")


@test(slow=True)
def a_settings_file_that_cannot_be_written_is_said_once_and_again_when_it_works():
    with Ctx("saveonce") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        blocker = "%s.tmp.%d" % (d.settings, d.proc.pid)
        os.mkdir(blocker)
        failed = lambda x: x.args[0] == "settings" and "saving the settings to" in x.args[1] and "failed" in x.args[1]  # noqa: E731
        try:
            m = r.mark()
            check(req(r, "/touch/device/t/rotation", 90) == ["ok", ""], "set")
            ev = r.wait("/touch/event", failed, since=m, timeout=4)
            check(ev.args[2] == "error" and "trying again every 10 s" in ev.args[1], "the event %s" % ev.args)
            r.wait("/touch/reasons", lambda x: any("saving the settings to" in a for a in x.args), since=m, timeout=3)
            # it tries again at 10 and 20 s: the health keeps saying it, the events and the journal do not
            r.none("/touch/event", failed, during=23, since=r.mark())
            check(len(log_lines(d, "saving the settings to", "failed")) == 1, "the journal repeats the failed save: %s" % log_lines(d, "saving the settings to", "failed"))
            check(any("saving the settings to" in a for a in r.all(0, "/touch/reasons")[-1].args), "the health forgot the failed save")
        finally:
            os.rmdir(blocker)
        back = r.wait("/touch/event", lambda x: x.args[0] == "settings" and "works again" in x.args[1], since=m, timeout=13)
        check(back.args[2] == "notice", "the event %s" % back.args)
        r.wait("/touch/reasons", lambda x: not any("saving the settings to" in a for a in x.args), since=m, timeout=3)
        check("rotation = 90" in open(d.settings).read(), "the setting was not saved once the file could be written")
        check(len(log_lines(d, "saving the settings to", "works again")) == 1, "the journal does not say the save works again once")


@test(slow=True)
def restarts_asked_for_in_a_loop_are_refused_after_ten():
    with Ctx("restartloop") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        started = time.time()
        accepted = 0
        refusal = None
        run = r.wait("/touch/alive", timeout=3).args[1]
        for _ in range(18):
            m = r.mark()
            got = req(r, "/touch/restart")
            if got[0] != "ok":
                refusal = got
                break
            accepted += 1
            run = r.wait("/touch/alive", lambda x: x.args[1] != run, since=m, timeout=RESTART).args[1]
        took = time.time() - started
        check(refusal is not None, "18 restarts in %.0f s were all accepted" % took)
        check(10 <= accepted <= 10 + int(took / 30) + 1, "%d restarts were accepted in %.0f s before one was refused" % (accepted, took))
        check("touch-to-osc was asked to restart 10 times in a few minutes and takes the next restart in " in refusal[1] and "send it again then" in refusal[1],
              "the refusal %s" % refusal)
        wait = int(refusal[1].split("takes the next restart in ")[1].split(" s")[0])
        check(1 <= wait <= 30, "the refusal names a wait of %d s" % wait)
        got = req(r, "/touch/devices/add", "extra", "7470:0001", "")
        check(got[0] == "refused" and "touch-to-osc keeps running as it is: touch-to-osc was asked to restart 10 times" in got[1], "a setting that needs a restart: %s" % got)
        check(not os.path.exists(d.settings) or "extra" not in open(d.settings).read(), "the refused device was saved")
        check(r.wait("/touch/alive", since=r.mark(), timeout=3).args[1] == run, "it restarted all the same")
        banners = len(log_lines(d, "touch-to-osc ", "(osc_api"))
        check(banners == accepted + 1, "%d starts in the journal for %d restarts" % (banners, accepted))


@test()
def restarts_that_are_refused_count_too():
    with Ctx("restartfail") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        run = r.wait("/touch/alive", timeout=3).args[1]
        with open(d.config, "a") as f:
            f.write("nonsense = 1\n")
        answers = [req(r, "/touch/restart") for _ in range(12)]
        refused_by_config = [a for a in answers if a[0] == "refused" and "its config file would be refused" in a[1]]
        refused_by_count = [a for a in answers if a[0] == "refused" and "was asked to restart 10 times in a few minutes" in a[1]]
        check(len(refused_by_config) == 10 and len(refused_by_count) == 2 and answers[10] in refused_by_count,
              "12 restarts with a config that would be refused: %s" % [a[1][:60] for a in answers])
        got = req(r, "/touch/devices/add", "extra", "7470:0001", "")
        check(got[0] == "refused" and "was asked to restart 10 times" in got[1], "a setting that needs a restart: %s" % got)
        check(r.wait("/touch/alive", since=r.mark(), timeout=3).args[1] == run, "it restarted")


@test()
def settings_that_would_restart_and_are_refused_count_too():
    with Ctx("restartsetfail") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        run = r.wait("/touch/alive", timeout=3).args[1]
        with open(d.config, "a") as f:
            f.write("nonsense = 1\n")
        answers = [req(r, "/touch/devices/add", "extra%d" % i, "7470:%04x" % (i + 1), "") for i in range(12)]
        refused_by_config = [a for a in answers if a[0] == "refused" and "its config file would be refused" in a[1]]
        refused_by_count = [a for a in answers if a[0] == "refused" and "touch-to-osc keeps running as it is: touch-to-osc was asked to restart 10 times" in a[1]]
        check(len(refused_by_config) == 10 and len(refused_by_count) == 2 and answers[10] in refused_by_count,
              "12 devices added with a config that would be refused: %s" % [a[1][:70] for a in answers])
        got = req(r, "/touch/restart")
        check(got[0] == "refused" and "was asked to restart 10 times" in got[1], "a restart after them: %s" % got)
        check(r.wait("/touch/alive", since=r.mark(), timeout=3).args[1] == run, "it restarted")
        check(not os.path.exists(d.settings) or "extra" not in open(d.settings).read(), "a refused device was saved")


@test(slow=True)
def events_that_keep_coming_reach_receivers_but_only_sixty_then_one_a_minute_reach_the_journal():
    with Ctx("logbudget") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        s = c.receiver(subscribe=False)
        m = r.mark()
        end = time.time() + 72
        while time.time() < end:
            s.send("/touch/subscribe", s.port, 10)
            s.send("/touch/unsubscribe", s.port)
            time.sleep(0.05)
        time.sleep(1.2)
        events = len(r.all(m, "/touch/event", lambda x: x.args[0] == "subscriber"))
        lines = log_lines(d, "subscriber")
        MEASURED.append("subscribe and unsubscribe in a loop for 72 s: %d events to the receiver, %d lines in the journal" % (events, len(lines)))
        check(events >= 65, "the receiver got %d subscriber events in 72 s (one a second is the limit)" % events)
        check(58 <= len(lines) <= 66, "%d subscriber lines in the journal for 72 s of them (60 in a row, then one a minute)" % len(lines))
        told = [line for line in lines if "left out of the log" in line]
        check(told and "more \"subscriber\" lines before this one were left out of the log: while they keep coming, one a minute is logged" in told[0],
              "no line says how many were left out: %s" % lines[-3:])
        check(int(told[0].split(" (")[-1].split(" more")[0]) >= 5, "the count of lines left out: %s" % told[0])


@test()
def a_flood_from_a_host_that_is_not_allowed_is_one_line_about_what_was_not_answered():
    with Ctx("outsiderlog") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        out = c.receiver(subscribe=False, host="127.0.0.2")
        end = time.time() + 6.5
        n = 0
        while time.time() < end:
            out.send("/touch/hello")
            out.send("/touch/device/t/rotation", 90)
            n += 2
            if n % 200 == 0:
                time.sleep(0.001)
        time.sleep(1.2)
        # an allowed host that sends what is refused, and what is not OSC at all: one line each, not one a packet
        own = c.receiver(subscribe=False)
        for i in range(300):
            own.send("/touch/nope")
            own.sock.sendto(b"garbage", own.target)
        time.sleep(0.5)
        check(len(log_lines(d, "OSC /touch/nope from 127.0.0.1 refused")) == 1, "refused commands in the journal: %s" % log_lines(d, "/touch/nope"))
        check(len(log_lines(d, "could not be read as OSC")) == 1, "unreadable packets in the journal: %s" % log_lines(d, "read as OSC"))
        unanswered = log_lines(d, "were not answered")
        refused = log_lines(d, "from 127.0.0.2 refused")
        MEASURED.append("%d commands in 6.5 s from a host that is not allowed: %d + %d lines in the journal" % (n, len(unanswered), len(refused)))
        check(len(unanswered) == 1, "%d lines about refusals that were not answered in 6.5 s: %s" % (len(unanswered), unanswered))
        check(1 <= len(refused) <= 2, "%d lines about the refused host: %s" % (len(refused), refused))
        r.wait("/touch/alive", since=r.mark(), timeout=2.5)


@test()
def log_level_debug_logs_a_burst_of_commands_then_ten_a_second():
    with Ctx("debugcap") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)], extra='[log]\nlevel = "debug"')
        r = c.receiver()
        connected(r)
        s = c.receiver(subscribe=False)
        t0 = time.time()
        for i in range(3000):
            s.send("/touch/ping")
            if i % 100 == 99:
                time.sleep(0.002)
        took = time.time() - t0
        time.sleep(1.3)
        s.send("/touch/ping")
        time.sleep(0.3)
        lines = log_lines(d, "DEBUG", "OSC /touch/ping")
        MEASURED.append("3000 pings in %.2f s at log level debug: %d lines in the journal" % (took, len(lines)))
        check(len(lines) >= 150, "only %d of the pings were logged at debug" % len(lines))
        check(len(lines) <= 200 + int((took + 1.6) * 10) + 10, "%d debug lines for 3000 pings in %.2f s" % (len(lines), took))
        check(any("more like this were left out of the log" in line for line in lines), "no debug line says how many were left out")


@test(slow=True)
def a_destination_that_keeps_failing_is_logged_six_times_then_every_five_minutes():
    with Ctx("destlog") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)], destinations=("255.255.255.255:9",))
        r = c.receiver()
        connected(r)
        r.wait("/touch/destinations", lambda x: "255.255.255.255:9 failing" in x.args, timeout=4)
        time.sleep(83)
        lines = log_lines(d, "sending to 255.255.255.255:9 failing")
        events = r.all(0, "/touch/event", lambda x: x.args[0] == "send")
        check(5 <= len(lines) <= 6, "%d lines about the failing destination in 85 s (one every 10 s for the first six): %s" % (len(lines), lines[-2:]))
        check(len(events) == len(lines), "%d send events for %d lines" % (len(events), len(lines)))
        check("255.255.255.255:9 failing" in r.all(0, "/touch/destinations")[-1].args, "the status no longer says it fails")


@test()
def a_log_that_nobody_reads_does_not_stop_the_heartbeat():
    for journal in (False, True):
        with Ctx("logstuck") as c:
            p = test_product()
            s = c.screen(p)
            # the config of this one is what the next goes by, whose log goes into a pipe that is soon full
            d = c.daemon([device(p)], name="logstuck")
            d.stop()
            c.daemons.remove(d)
            read, write = os.pipe()
            fcntl.fcntl(write, fcntl.F_SETPIPE_SZ if hasattr(fcntl, "F_SETPIPE_SZ") else 1031, 4096)
            st = os.fstat(write)
            env = dict(os.environ, JOURNAL_STREAM="%d:%d" % (st.st_dev, st.st_ino)) if journal else None
            proc = subprocess.Popen([os.path.join(BUILD, "touch-to-osc"), "--config=" + d.config], stdout=subprocess.DEVNULL, stderr=write, env=env)
            os.close(write)
            try:
                r = c.receiver()
                connected(r)
                # a line for every command from here on: twice what the pipe holds
                check(req(r, "/touch/log_level", "debug") == ["ok", ""], "log_level")
                for k in range(30):
                    check(req(r, "/touch/device/t/label", "%02d %s" % (k, "x" * 60)) == ["ok", ""], "label %d" % k)
                    r.send("/touch/identify", 5)
                    r.send("/touch/identify", 0)
                    r.send("/touch/subscribe", 19499, 5)
                    r.send("/touch/unsubscribe", 19499)
                m = r.mark()
                s.touch(0, 1, 100, 100)
                s.frame()
                r.wait("/touch/t/down", since=m)
                s.lift(0)
                s.frame()
                time.sleep(2.3)
                alives = len(r.all(m, "/touch/alive"))
                check(alives >= 2, "%d alives in 2.3 s with nobody reading the log (%s)" % (alives, "the journal" if journal else "a pipe"))
                os.set_blocking(read, False)
                text = os.read(read, 65536)
                # the note comes with the next line there is
                check(req(r, "/touch/device/t/label", "t") == ["ok", ""], "label")
                end = time.time() + 2.5
                while time.time() < end and b"were dropped" not in text:
                    try:
                        text += os.read(read, 65536)
                    except BlockingIOError:
                        time.sleep(0.02)
                check(b"were dropped because they could not be written in time" in text, "nothing says that lines are missing: %s" % text[-600:])
                check(text.startswith(b"<") == journal, "the first line: %s" % text[:80])
            finally:
                proc.send_signal(signal.SIGTERM)
                os.close(read)
                rc = exit_code(proc, 8)
            check(rc == 0, "exit code %s" % rc)


@test()
def refused_commands_that_keep_coming_are_logged_sparingly():
    with Ctx("refusedlog") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        for k in range(50):
            r.send("/touch/nothing_%d" % k)
        r.wait("/touch/error", count=50)
        check(len(log_lines(d, "/touch/nothing_", "refused")) == 1, "the log has %s" % log_lines(d, "/touch/nothing_"))
        time.sleep(5.2)
        r.send("/touch/nothing_more")
        r.wait("/touch/error", lambda x: x.args[0] == "/touch/nothing_more")
        check(log_lines(d, "/touch/nothing_more", "(49 more like this were left out of the log)"), "the log has %s" % log_lines(d, "/touch/nothing_"))
