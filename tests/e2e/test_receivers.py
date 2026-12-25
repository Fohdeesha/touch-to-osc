"""Leases, destinations, answers, status and events."""

import collections
import os
import socket
import struct
import threading
import time

from harness import (DAEMON_PORT, MEASURED, OSC_API, TEST_VENDOR, Ctx, check, connected, description, device, log_lines, raw_messages,
                     raw_receiver, req, run_command, test, test_product)
import watch

# an address that can be reached only while far_away() has put it on this test's own network
FAR_AWAY = "10.9.9.9"


def far_away(action):
    check(run_command(["ip", "address", action, FAR_AWAY + "/32", "dev", "lo"]).returncode == 0, "ip address %s" % action)


@test()
def requests_answer_once():
    with Ctx("requests") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        run = r.wait("/touch/alive", timeout=2.5).args[1]
        r.send("/touch/request", 1, "/touch/ping")
        check(r.wait("/touch/reply", lambda m: m.args[0] == 1).args == [1, "ok", ""], "ping reply")
        check(r.wait("/touch/pong").args == [run], "pong")
        m = r.mark()
        r.send("/touch/request", 1, "/touch/ping")
        check(r.wait("/touch/reply", since=m).args == [1, "ok", ""], "repeat reply")
        r.none("/touch/pong", during=0.4, since=m)
        r.send("/touch/request", 1, "/touch/status/send")
        check(r.wait("/touch/reply", since=m, count=2)[1].args == [1, "refused", "seq 1 was used for another command in the last 30 s: use a new seq for each command"], "reused seq")
        r.send("/touch/request", 2, "/touch/nope")
        check(r.wait("/touch/reply", lambda x: x.args[0] == 2).args == [2, "refused", "unknown address"], "unknown address")
        r.send("/touch/request", 3, "/touch/request", 4, "/touch/ping")
        check(r.wait("/touch/reply", lambda x: x.args[0] == 3).args[1:] == ["refused", "a request cannot carry another request"], "nested")
        r.send("/touch/nope", 1)
        check(r.wait("/touch/error").args == ["/touch/nope", "unknown address"], "bare refusal")
        r.send("/touch/request", 5, "/touch/device/zz/enabled", 0)
        check(r.wait("/touch/reply", lambda x: x.args[0] == 5).args == [5, "refused", "no device zz (devices: t)"], "unknown device")
        r.send("/touch/request", 6, "/touch/device/t/enabled", 2)
        check(r.wait("/touch/reply", lambda x: x.args[0] == 6).args == [6, "refused", "enabled needs 0 or 1"], "bad value")


@test(slow=True)
def kept_reply_expires_after_30_s():
    with Ctx("kept30") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        r.send("/touch/request", 9, "/touch/ping")
        r.wait("/touch/pong")
        time.sleep(31)
        m = r.mark()
        r.send("/touch/request", 9, "/touch/ping")
        r.wait("/touch/pong", since=m)


@test()
def outsiders_are_refused_with_the_reason():
    with Ctx("outsider") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)])
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        sock.bind(("127.0.0.2", c.next_port))
        sock.settimeout(2)
        try:
            sock.sendto(watch.encode("/touch/subscribe", c.next_port, 10), ("127.0.0.1", DAEMON_PORT))
            data, _ = sock.recvfrom(65536)
        finally:
            sock.close()
        _, msgs = watch.decode_packet(data)
        address, args = msgs[0]
        check(address == "/touch/error" and "127.0.0.2 may not send commands here: add it to osc.allowed_ips" in args[1], "answer %s %s" % (address, args))


@test()
def leases_deliver_renew_refuse_and_expire():
    with Ctx("leases") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        for attempt in range(3):
            m = r.mark()
            r.subscribe()
            sub = r.wait("/touch/subscribed", since=m)
            near = r.all(m, "/touch/osc_api", lambda x: abs(x.at - sub.at) < 0.1)
            if not near:
                break
        check(not near, "a renewal sent the full status")
        short = c.receiver(subscribe=False)
        short.subscribe(1)
        short.wait("/touch/osc_api", timeout=2)
        others = [c.receiver(subscribe=False) for _ in range(6)]
        for o in others:
            o.subscribe(30)
            o.wait("/touch/subscribed")
        ninth = c.receiver(subscribe=False)
        ninth.subscribe(30)
        err = ninth.wait("/touch/error")
        check("at most 8 subscribers" in err.args[1], "ninth: %s" % err.args)
        time.sleep(2.5)
        m = r.mark()
        ms = short.mark()
        s.touch(0, 1, 100, 100)
        s.frame()
        r.wait("/touch/t/down", since=m)
        short.none("/touch/t/down", during=0.3, since=ms)
        ev = r.wait("/touch/event", lambda x: x.args[0] == "subscriber" and "ended" in x.args[1], timeout=1)
        check(str(short.port) in ev.args[1], "expiry event %s" % ev.args)


@test()
def saved_destination_gets_touches_without_subscribing():
    with Ctx("saved") as c:
        p = test_product()
        s = c.screen(p)
        port = c.next_port
        c.daemon([device(p)], destinations=["127.0.0.1:%d" % port])
        r = c.receiver(subscribe=False)
        connected(r)
        s.touch(0, 1, 100, 100)
        s.frame()
        r.wait("/touch/t/down")


@test()
def status_describes_the_device():
    with Ctx("status") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p, label="test screen")])
        r = c.receiver()
        connected(r)
        want = {
            "/touch/osc_api": [OSC_API],
            "/touch/device/t/usb_recovery": [1],
            "/touch/device/t/usb_watched_port": [""],
            "/touch/device/t/usb_port_state": [""],
            "/touch/device/t/usb_resets": [0],
            "/touch/config": [c.daemons[0].config],
            "/touch/settings_file": [""],
            "/touch/log_level": ["info"],
            "/touch/allowed_ips": ["127.0.0.1"],
            "/touch/saved_destinations": [],
            "/touch/overrides": [],
            "/touch/device/t/match_usb": ["%04x:%04x" % (TEST_VENDOR, p)],
            "/touch/device/t/match_port": [""],
            "/touch/device/t/calibration": [],
            "/touch/device/t/grab": [1],
            "/touch/devices": ["t"],
            "/touch/device/t/label": ["test screen"],
            "/touch/device/t/state": ["ok"],
            "/touch/device/t/slots": [10],
            "/touch/device/t/usb": ["%04x:%04x" % (TEST_VENDOR, p)],
            "/touch/device/t/rotation": [0],
            "/touch/device/t/mirror": [""],
            "/touch/device/t/silence_ms": [0],
            "/touch/device/t/grabbed": [1],
            "/touch/health": ["ok"],
        }
        for address, args in want.items():
            r.wait(address, lambda m, a=args: m.args == a)
        size = r.wait("/touch/device/t/size_mm", lambda m: m.args[0] > 0).args
        check(abs(size[0] - 480) < 0.5 and abs(size[1] - 270) < 0.5, "size %s" % size)
        r.wait("/touch/device/t/aspect", lambda m: abs(m.args[0] - 16 / 9) < 1e-3)
        r.wait("/touch/device/t/counts", timeout=2.5)
        r.wait("/touch/device/t/latency_us", timeout=2.5)
        check(r.wait("/touch/host").args[0] != "", "no host name")
        u1 = r.wait("/touch/uptime_s", timeout=2.5)
        u2 = r.wait("/touch/uptime_s", lambda m: m.at > u1.at + 1.5, timeout=3)
        check(u2.args[0] > u1.args[0], "uptime %s then %s" % (u1.args, u2.args))
        m = r.mark()
        r.send("/touch/status/send")
        r.wait("/touch/run", since=m)
        log = c.daemons[0].log_text()
        with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "CMakeLists.txt")) as f:
            version = f.read().split("project(touch-to-osc VERSION ", 1)[1].split()[0]
        check("touch-to-osc %s (osc_api %d)" % (version, OSC_API) in log, "banner for %s" % version)


@test()
def an_expired_lease_stops_getting_touches_while_others_renew():
    with Ctx("leaserace") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p)])
        r = c.receiver(subscribe=False)
        stop = [False]

        def hammer():
            while not stop[0]:
                r.subscribe(10)
                time.sleep(0.02)

        threading.Thread(target=hammer, daemon=True).start()
        connected(r)
        short = c.receiver(subscribe=False)
        short.subscribe(1)
        short.wait("/touch/osc_api", timeout=2)
        time.sleep(2.5)
        m = r.mark()
        ms = short.mark()
        s.touch(0, 1, 10, 10)
        s.frame()
        r.wait("/touch/t/down", since=m)
        short.none("/touch/t/down", during=0.4, since=ms)
        stop[0] = True


@test()
def refusals_to_many_outside_hosts_are_capped():
    with Ctx("outsiders") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)])
        socks = []
        try:
            for k in range(2, 102):
                s2 = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
                s2.bind(("127.0.0.%d" % k, 19499))
                s2.setblocking(False)
                socks.append(s2)
            for s2 in socks:
                s2.sendto(watch.encode("/touch/ping"), ("127.0.0.1", DAEMON_PORT))
            time.sleep(0.5)
            answered = 0
            for s2 in socks:
                try:
                    s2.recvfrom(65536)
                    answered += 1
                except BlockingIOError:
                    pass
        finally:
            for s2 in socks:
                s2.close()
        MEASURED.append("100 outside hosts at once: %d refusals answered" % answered)
        check(0 < answered <= 25, "%d of 100 outside hosts were answered" % answered)


@test()
def text_from_outside_is_never_echoed_unprintable():
    with Ctx("echo") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        got = req(r, "/touch/devéice/t/label", "x")
        check(got[0] == "refused" and "needs an OSC address: an address is a slash, then printable characters" in got[1], "address %s" % got)
        got = req(r, "/touch/allowed_ips/add", "10.0.0.é")
        check(got == ["refused", "that is not an IPv4 address"], "allowed_ips %s" % got)
        got = req(r, "/touch/settings/forget", "devé")
        check(got == ["refused", "nothing is saved under that name"], "forget %s" % got)


@test()
def outsiders_are_told_where_the_allowed_hosts_come_from():
    with Ctx("whyrefused") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)], allowed=("127.0.0.1", "127.0.0.2"))
        r = c.receiver()
        connected(r)
        check(req(r, "/touch/allowed_ips/remove", "127.0.0.2") == ["ok", ""], "remove")
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.bind(("127.0.0.2", 0))
        s.settimeout(3)
        try:
            s.sendto(watch.encode("/touch/ping"), ("127.0.0.1", DAEMON_PORT))
            data, _ = s.recvfrom(65536)
        finally:
            s.close()
        _, msgs = watch.decode_packet(data)
        address, args = msgs[0]
        check(address == "/touch/error" and "taken off the allowed hosts over OSC" in args[1] and "/touch/allowed_ips/add 127.0.0.2" in args[1],
              "refusal %s %s" % (address, args))


@test()
def health_and_its_reasons_always_come_in_one_bundle():
    with Ctx("healthpair") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        r.wait("/touch/health", lambda x: x.args == ["ok"], timeout=3)
        m = r.mark()
        check(req(r, "/touch/device/t/enabled", 0) == ["ok", ""], "off")
        h = r.wait("/touch/health", lambda x: x.args == ["warning"], since=m)
        check(r.all(m, "/touch/reasons", lambda x: x.bundle == h.bundle), "the health came without its reasons")
        m = r.mark()
        check(req(r, "/touch/device/t/label", "the other name") == ["ok", ""], "label")
        reasons = r.wait("/touch/reasons", lambda x: any("the other name is turned off" in a for a in x.args), since=m)
        check(r.all(m, "/touch/health", lambda x: x.bundle == reasons.bundle and x.args == ["warning"]), "reasons that changed came without the health")


@test()
def health_is_per_device_and_every_event_names_its_device():
    with Ctx("devhealth") as c:
        pa, pb = test_product(), test_product()
        c.screen(pa)
        c.daemon([device(pa, id="a"), device(pb, id="b")])
        r = c.receiver()
        connected(r, "a")
        r.wait("/touch/device/b/health", lambda x: x.args == ["fault"], timeout=3)
        reasons = r.wait("/touch/device/b/reasons", lambda x: x.args and "no input device matches" in x.args[0], timeout=3)
        r.wait("/touch/device/a/health", lambda x: x.args == ["ok"], timeout=3)
        r.wait("/touch/device/a/reasons", lambda x: x.args == [], timeout=3)
        r.wait("/touch/health", lambda x: x.args == ["fault"], timeout=3)
        sub = r.wait("/touch/event", lambda x: x.args[0] == "subscriber", timeout=2)
        check(sub.args[3] == "", "a subscriber event names a device: %s" % sub.args)
        m = r.mark()
        c.screen(pb)
        back = r.wait("/touch/event", lambda x: x.args[0] == "device" and x.args[1].startswith("b connected: "), since=m, timeout=4)
        check(back.args[2:] == ["notice", "b"], "the event %s" % back.args)
        ok = r.wait("/touch/device/b/health", lambda x: x.args == ["ok"], since=m, timeout=3)
        same = [x.address for x in r.all(m) if x.bundle == ok.bundle]
        for want in ("/touch/health", "/touch/reasons", "/touch/device/a/health", "/touch/device/a/reasons", "/touch/device/b/reasons"):
            check(want in same, "%s not in the bundle of device/b/health: %s" % (want, same))
        check(same[0] == "/touch/status_gen", "the bundle does not start with its number: %s" % same)
        r.wait("/touch/health", lambda x: x.args == ["ok"], since=m, timeout=3)
        check(reasons.args[0].startswith("b: "), "device reasons %s" % reasons.args)


@test()
def status_bundles_are_numbered_and_the_alive_carries_the_number():
    with Ctx("statusgen") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        time.sleep(1.2)
        m = r.mark()
        for k in range(4):
            check(req(r, "/touch/device/t/label", "label %d" % k) == ["ok", ""], "label %d" % k)
            r.wait("/touch/device/t/label", lambda x: x.args == ["label %d" % k], since=m)
        gens = [x.args[0] for x in r.all(m, "/touch/status_gen")]
        check(len(gens) >= 4 and all(b == a + 1 for a, b in zip(gens, gens[1:])), "status bundles are not numbered one by one: %s" % gens)
        for g in r.all(m, "/touch/status_gen"):
            first = [x for x in r.all(0) if x.bundle == g.bundle][0]
            check(first.address == "/touch/status_gen", "a status bundle starts with %s" % first.address)
        alive = r.wait("/touch/alive", lambda x: x.at > r.all(m, "/touch/status_gen")[-1].at, since=m, timeout=2.5)
        latest = [x.args[0] for x in r.all(m, "/touch/status_gen") if x.at <= alive.at][-1]
        check(len(alive.args) == 8 and alive.args[7] == latest, "the alive carries %s, the last status bundle was %d" % (alive.args, latest))
        m2 = r.mark()
        r.send("/touch/status/send")
        full = r.wait("/touch/osc_api", since=m2)
        full_gen = [x.args[0] for x in r.all(m2, "/touch/status_gen") if x.bundle == full.bundle]
        before = [x.args[0] for x in r.all(m, "/touch/status_gen") if x.at < full.at and x.bundle != full.bundle][-1]
        check(full_gen and full_gen[0] == before, "a full status to one receiver took a new number: %s after %d" % (full_gen, before))
        m3 = r.mark()
        check(req(r, "/touch/device/t/label", "after") == ["ok", ""], "label after")
        nxt = r.wait("/touch/status_gen", lambda x: x.args[0] > before, since=m3)
        check(nxt.args[0] == before + 1, "the next change bundle is %d after %d" % (nxt.args[0], before))


@test()
def answers_reach_the_asking_hosts_lease_ports_too():
    with Ctx("leaseanswers") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        other = c.receiver(subscribe=False)
        m, mo = r.mark(), other.mark()
        other.send("/touch/request", 41, "/touch/device/t/label", "from another port")
        other.wait("/touch/reply", lambda x: x.args[0] == 41, since=mo)
        r.wait("/touch/reply", lambda x: x.args[0] == 41, since=m)
        other.send("/touch/ping")
        other.wait("/touch/pong", since=mo)
        r.wait("/touch/pong", since=m)
        named = c.receiver(subscribe=False)
        mn = named.mark()
        other.send("/touch/subscribe", named.port, 99)
        named.wait("/touch/error", lambda x: x.args[0] == "/touch/subscribe" and "1-60 seconds" in x.args[1], since=mn)
        other.wait("/touch/error", lambda x: x.args[0] == "/touch/subscribe", since=mo)
        check(len(r.all(m, "/touch/reply", lambda x: x.args[0] == 41)) == 1, "the lease port got the reply twice")


@test()
def a_subscription_can_ask_for_touches_status_or_plain_types():
    with Ctx("subwhat") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p)])
        t = c.receiver(subscribe=False)
        t.send("/touch/subscribe", t.port, 10, "touches")
        check(t.wait("/touch/subscribed").args == [t.port, 10, "touches"], "subscribed touches")
        st = c.receiver(subscribe=False)
        st.send("/touch/subscribe", st.port, 10, "status")
        check(st.wait("/touch/subscribed").args == [st.port, 10, "status"], "subscribed status")
        plain = raw_receiver(c.next_port)
        c.next_port += 1
        plain.sendto(watch.encode("/touch/subscribe", plain.getsockname()[1], 10, "all plain"), ("127.0.0.1", DAEMON_PORT))
        connected(st)
        st.wait("/touch/event", lambda x: x.args[0] == "subscriber" and "%d added" % plain.getsockname()[1] in x.args[1])
        t.wait("/touch/alive", timeout=2.5)
        m_t, m_s = t.mark(), st.mark()
        s.touch(0, 1, 100, 100)
        s.frame()
        s.lift(0)
        s.frame()
        t.wait("/touch/t/up", since=m_t)
        msgs = raw_messages(plain, 2.5)
        st.none("/touch/t/down", during=0.3, since=m_s)
        check(not t.all(0, "/touch/health") and not t.all(0, "/touch/event"), "a touches lease got status or events")
        st.wait("/touch/health", timeout=1)
        sub = [x for x in msgs if x[0] == "/touch/subscribed"]
        check(sub and sub[0][2] == [plain.getsockname()[1], 10, "all plain"], "subscribed plain %s" % sub)
        downs = [x for x in msgs if x[0] == "/touch/t/down"]
        check(downs and downs[0][1] == ",iffi", "a plain down %s" % downs)
        counts = [x for x in msgs if x[0] == "/touch/device/t/counts"]
        check(counts and counts[0][1] == ",iiiiii", "plain counts %s" % counts[:1])
        check(not any("h" in x[1] for x in msgs), "a plain lease got an h argument: %s" % [x[:2] for x in msgs if "h" in x[1]][:3])
        bad = c.receiver(subscribe=False)
        bad.send("/touch/subscribe", bad.port, 10, "everything")
        check("is not one of all, touches, status, plain" in bad.wait("/touch/error").args[1], "a bad what")
        plain.close()


@test()
def doubles_work_and_other_argument_types_are_answered():
    with Ctx("types") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        m = r.mark()
        r.send("/touch/request", ("d", 7.0), "/touch/device/t/rotation", ("d", 90.0))
        check(r.wait("/touch/reply", lambda x: x.args[0] == 7, since=m).args == [7, "ok", ""], "doubles")
        r.wait("/touch/device/t/rotation", lambda x: x.args == [90], since=m)
        r.send("/touch/device/t/label", ("b", b"\x01\x02\x03"))
        e = r.wait("/touch/error", since=m)
        check(e.args == ["/touch/device/t/label", "argument 1 is a blob (b): commands take numbers (i, h, f, d, T, F) and text (s)"], "blob %s" % e.args)


@test()
def hello_is_answered_for_any_host():
    with Ctx("hello") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)])
        r = c.receiver(subscribe=False)
        r.send("/touch/hello")
        here = r.wait("/touch/here")
        with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "CMakeLists.txt")) as f:
            version = f.read().split("project(touch-to-osc VERSION ", 1)[1].split()[0]
        check(here.args[0] and here.args[1:] == [version, OSC_API, DAEMON_PORT, 1, 1], "here %s" % here.args)
        out = raw_receiver(c.next_port, "127.0.0.2")
        out.sendto(watch.encode("/touch/hello"), ("127.0.0.1", DAEMON_PORT))
        got = raw_messages(out, 1.0)
        check([x[2][2:] for x in got if x[0] == "/touch/here"] == [[OSC_API, DAEMON_PORT, 1, 0]], "here for an outsider %s" % got)
        out.sendto(watch.encode("/touch/ping"), ("127.0.0.1", DAEMON_PORT))
        got = raw_messages(out, 1.0)
        check([x[0] for x in got] == ["/touch/error"] and "may not send commands here" in got[0][2][1], "an outsider's ping %s" % got)
        out.close()


@test()
def describe_lists_every_setting_action_and_device_with_its_values():
    with Ctx("describe") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p, label="front")])
        r = c.receiver()
        connected(r)
        d = description(r)
        rot = d[("setting", "device/t/rotation")]
        check(rot["type"] == "int" and rot["values"] == [0, 90, 180, 270] and rot["value"] == 0 and rot["config"] == 0 and rot["source"] == "config" and
              rot["effect"] == "cancels" and rot["device"] == "t", "rotation %s" % rot)
        check(d[("device", "t")]["label"] == "front", "device %s" % d[("device", "t")])
        check(d[("action", "device/t/usb_reset")]["confirm"].startswith("Every device on"), "usb_reset %s" % d[("action", "device/t/usb_reset")])
        check(d[("action", "identify")]["args"] == [{"name": "seconds", "type": "int", "range": [0, 60]}], "identify %s" % d[("action", "identify")])
        for key in [("setting", "device/t/%s" % k) for k in ("label", "enabled", "mirror", "calibration", "aspect", "silence_ms", "grab", "match_usb",
                                                                   "match_serial", "match_port", "usb_recovery")] + \
                   [("setting", k) for k in ("log_level", "allowed_ips", "saved_destinations", "listen", "prefix")] + \
                   [("action", k) for k in ("restart", "devices/add", "devices/remove", "settings/forget", "device/t/calibrate", "device/t/calibration/fit")]:
            check(key in d, "describe misses %s" % (key,))
        check(d[("setting", "listen")]["effect"] == "restart" and d[("setting", "listen")]["value"] == "127.0.0.1:%d" % DAEMON_PORT, "listen %s" % d[("setting", "listen")])
        check(req(r, "/touch/device/t/rotation", 90) == ["ok", ""], "rotation 90")
        time.sleep(0.6)
        d = description(r)
        rot = d[("setting", "device/t/rotation")]
        check(rot["value"] == 90 and rot["config"] == 0 and rot["source"] == "saved", "rotation after a change %s" % rot)
        m = r.mark()
        r.send("/touch/describe")
        r.send("/touch/describe")
        r.wait("/touch/error", lambda x: "at most 2 descriptions a second" in x.args[1], since=m)


@test()
def a_destination_that_cannot_be_sent_to_costs_no_touch_and_is_counted():
    with Ctx("drops") as c:
        p = test_product()
        s = c.screen(p)
        far_away("add")
        c.daemon([device(p)], destinations=(FAR_AWAY + ":9",))
        r = c.receiver()
        connected(r)
        r.wait("/touch/destinations", lambda x: FAR_AWAY + ":9 ok" in x.args, timeout=3)
        before = r.wait("/touch/device/t/counts", timeout=2.5).args[3]
        m = r.mark()
        far_away("del")
        for k in range(5):
            s.touch(0, k + 1, 100 + 10 * k, 100)
            s.frame()
            s.lift(0)
            s.frame()
        ups = r.wait("/touch/t/up", since=m, count=5)
        check(len({x.args[0] for x in ups}) == 5, "ups %s" % ups)
        r.wait("/touch/device/t/counts", lambda x: x.args[3] == before + 10, since=m, timeout=3)
        r.wait("/touch/reasons", lambda x: any("could not be sent in the last minute" in a for a in x.args), timeout=3)
        r.wait("/touch/destinations", lambda x: FAR_AWAY + ":9 failing" in x.args and any(a.endswith(":%d ok" % r.port) for a in x.args), timeout=3)


@test()
def a_lease_that_runs_out_mid_touch_stops_its_touches_and_leaves_the_others_theirs():
    with Ctx("leasemid") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        short = c.receiver(subscribe=False)
        short.subscribe(2)
        short.wait("/touch/osc_api", timeout=2)
        s.touch(0, 1, 100, 100)
        s.frame()
        cid = r.wait("/touch/t/down").args[0]
        short.wait("/touch/t/down")
        r.wait("/touch/event", lambda x: x.args[0] == "subscriber" and "%d ended (its lease ran out)" % short.port in x.args[1], timeout=6)
        ms, m = short.mark(), r.mark()
        for k in range(5):
            s.touch(0, 1, 200 + k, 200)
            s.frame()
        s.lift(0)
        s.frame()
        up = r.wait("/touch/t/up", since=m)
        check(up.args[0] == cid and len(r.all(m, "/touch/t/move")) == 5, "the renewing receiver missed part of the touch: %s" % r.all(m))
        time.sleep(1.3)
        late = short.all(ms)
        check(not late, "a receiver whose lease ran out still got %s" % late)
        r.wait("/touch/subscribers", lambda x: len(x.args) == 1, since=m, timeout=2.5)


@test()
def numbers_come_in_every_osc_type_and_an_unsubscribe_ends_the_lease():
    with Ctx("types") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)])
        r = c.receiver(subscribe=False)
        r.send("/touch/subscribe", ("h", r.port), 30.0, "all")
        check(r.wait("/touch/subscribed").args == [r.port, 30, "all"], "subscribed %s" % r.all(0, "/touch/subscribed"))
        connected(r)
        for seq, value, want in ((("d", 7.0), ("F",), 0), (8, ("T",), 1), (9.0, ("h", 0), 0), (("h", 10), 1.0, 1)):
            m = r.mark()
            r.send("/touch/request", seq, "/touch/device/t/enabled", value)
            reply = r.wait("/touch/reply", since=m)
            check(reply.args[1:] == ["ok", ""], "enabled as %s with seq %s: %s" % (value, seq, reply.args))
            r.wait("/touch/device/t/enabled", lambda x, w=want: x.args == [w], since=m)
        m = r.mark()
        r.send("/touch/request", 11, "/touch/device/t/rotation", 90.5)
        check(r.wait("/touch/reply", since=m).args[1] == "refused", "a fraction for a whole number was taken")
        r.send("/touch/request", 12, "/touch/device/t/silence_ms", ("h", 300))
        r.wait("/touch/device/t/silence_ms", lambda x: x.args == [300], since=m)
        other = c.receiver(subscribe=False)
        other.send("/touch/subscribe", other.port)
        check(other.wait("/touch/subscribed").args == [other.port, 10, "all"], "the default lease %s" % other.all(0, "/touch/subscribed"))
        mo = other.mark()
        other.send("/touch/subscribe", other.port, "status")
        check(other.wait("/touch/subscribed", since=mo).args == [other.port, 10, "status"], "what without seconds %s" % other.all(mo, "/touch/subscribed"))
        alives = other.wait("/touch/alive", count=3, timeout=4)
        check([x.args[0] for x in alives] == [alives[0].args[0] + k for k in range(3)], "the alive counter %s" % [x.args[0] for x in alives])
        m = r.mark()
        r.send("/touch/unsubscribe", r.port)
        check(r.wait("/touch/unsubscribed", since=m).args == [r.port], "unsubscribed %s" % r.all(m, "/touch/unsubscribed"))
        other.wait("/touch/event", lambda x: x.args[0] == "subscriber" and "%d ended (it unsubscribed)" % r.port in x.args[1], since=mo, timeout=3)
        m = r.mark()
        time.sleep(2.2)
        check(not r.all(m), "after unsubscribing it still got %s" % r.all(m))
        other.wait("/touch/subscribers", lambda x: len(x.args) == 1, since=mo, timeout=2.5)


@test()
def a_new_subscriber_hears_the_run_before_it_can_get_a_touch():
    with Ctx("alivefirst") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p)])
        first = c.receiver()
        connected(first)
        run = first.wait("/touch/alive", timeout=2.5).args[1]
        for what in ("all", "touches"):
            r = c.receiver(subscribe=False)
            t0 = time.time()
            r.send("/touch/subscribe", r.port, 10, what)
            # tapping all the while, so that the first touch comes as early as it can
            while not r.all(0, "/touch/t/up"):
                check(time.time() - t0 < 3, "no touch in 3 s")
                s.touch(0, 1, 100, 100)
                s.frame()
                s.lift(0)
                s.frame()
                time.sleep(0.001)
            order = [x.address for x in r.all(0) if x.address in ("/touch/alive", "/touch/t/down", "/touch/osc_api")]
            check(order[0] == "/touch/alive", "subscribed for %s, the first of alive, status and touch was %s" % (what, order[0]))
            alive = r.all(0, "/touch/alive")[0]
            check(alive.args[1] == run and alive.at - t0 < 0.5, "the alive for a new subscriber: run %s after %.2f s" % (alive.args[1], alive.at - t0))
            lists = [x for x in r.all(0, "/touch/device/t/active") if x.bundle == alive.bundle]
            check(len(lists) == 1, "the alive for a new subscriber came without the list of contacts down")


@test()
def nobody_gets_a_touch_before_the_run_it_belongs_to():
    with Ctx("runfirst") as c:
        p = test_product()
        s = c.screen(p)
        saved, leased = c.receiver(subscribe=False), c.receiver(subscribe=False)
        stop = threading.Event()

        def tap():
            k = 0
            while not stop.is_set():
                k = k % 60000 + 1
                s.touch(0, k, 100 + k % 50, 100)
                s.frame()
                s.lift(0)
                s.frame()
                time.sleep(0.002)

        taps = threading.Thread(target=tap)
        taps.start()
        try:
            c.daemon([device(p)], destinations=["127.0.0.1:%d" % saved.port])
            leased.subscribe(30)
            for r in (saved, leased):
                r.wait("/touch/t/down", timeout=5, count=5)
            for _ in range(2):
                marks = [(r, r.mark()) for r in (saved, leased)]
                check(req(leased, "/touch/restart") == ["ok", ""], "restart")
                for r, m in marks:
                    bye = r.wait("/touch/bye", since=m, timeout=3)
                    r.wait("/touch/t/down", lambda x: x.at > bye.at, since=m, timeout=5, count=5)
        finally:
            stop.set()
            taps.join()
        for r in (saved, leased):
            run, early = None, []
            for m in r.all(0):
                if m.address == "/touch/alive":
                    run = m.args[1]
                elif m.address == "/touch/bye":
                    run = None
                elif watch.touch_parts(m.address[len("/touch"):]) and run is None:
                    early.append(m)
            check(not early, "%d touches came before the alive of their run, the first %s" % (len(early), early[:1]))


@test()
def an_app_that_subscribes_where_a_saved_destination_points_hears_everything_at_once():
    with Ctx("leasedest") as c:
        p = test_product()
        c.screen(p)
        r = c.receiver(subscribe=False)
        c.daemon([device(p)], destinations=["127.0.0.1:%d" % r.port])
        connected(r)
        time.sleep(1.5)
        m = r.mark()
        r.subscribe(30)
        at = r.wait("/touch/subscribed", since=m).at
        r.wait("/touch/alive", since=m, timeout=1.5)
        whole = r.wait("/touch/version", since=m, timeout=1)
        check(whole.at - at < 0.5, "the whole status came %.2f s after the subscribe" % (whole.at - at))


@test()
def a_destination_that_comes_up_late_hears_of_the_run_before_a_touch():
    with Ctx("latedest") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p)], destinations=[FAR_AWAY + ":19490"])
        r = c.receiver()
        connected(r)
        # it listens before its address is there, as a program on a machine whose network is still down
        late = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        late.setsockopt(socket.IPPROTO_IP, 15, 1)
        late.bind((FAR_AWAY, 19490))
        late.settimeout(0.2)
        stop = threading.Event()

        def tap():
            k = 0
            while not stop.is_set():
                k += 1
                s.touch(0, k, 100, 100)
                s.frame()
                time.sleep(0.005)
                s.lift(0)
                s.frame()
                time.sleep(0.005)

        taps = threading.Thread(target=tap)
        taps.start()
        try:
            r.wait("/touch/destinations", lambda x: FAR_AWAY + ":19490 failing" in x.args, timeout=3)
            far_away("add")
            got = [address for address, _, _ in raw_messages(late, 2.5)]
        finally:
            stop.set()
            taps.join()
            late.close()
        check("/touch/t/down" in got and "/touch/alive" in got, "it got %s" % sorted(set(got)))
        check(got.index("/touch/alive") < got.index("/touch/t/down"), "%d touches came before the alive" % got[:got.index("/touch/alive")].count("/touch/t/down"))
        check("/touch/version" in got, "the whole status did not come")


@test()
def a_receiver_that_sends_back_what_it_gets_is_not_answered_and_undoes_nothing():
    with Ctx("sentback") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        port = c.next_port
        back = raw_receiver(port)
        stop, packets = threading.Event(), [0]

        def send_back():
            # a while later, so that a status that says 90 comes back when the rotation is 180 by then
            waiting = collections.deque()
            back.settimeout(0.02)
            while not stop.is_set():
                try:
                    waiting.append((time.time() + 0.25, back.recvfrom(65536)[0]))
                    packets[0] += 1
                except socket.timeout:
                    pass
                while waiting and waiting[0][0] <= time.time():
                    back.sendto(waiting.popleft()[1], ("127.0.0.1", DAEMON_PORT))

        echo = threading.Thread(target=send_back)
        echo.start()
        try:
            back.sendto(watch.encode("/touch/subscribe", port, 30), ("127.0.0.1", DAEMON_PORT))
            r.wait("/touch/event", lambda x: x.args[0] == "subscriber" and str(port) in x.args[1])
            time.sleep(1.2)
            m, before, began = r.mark(), packets[0], time.time()
            for angle in (90, 180, 270, 0, 90):
                check(req(r, "/touch/device/t/rotation", angle)[0] == "ok", "rotation %d" % angle)
                time.sleep(0.2)
            time.sleep(1.2)
            changes = [x.args[1] for x in r.all(m, "/touch/event") if x.args[0] == "settings"]
            check(len(changes) == 5, "what came back changed the rotation again: %s" % changes)
            check(r.all(m, "/touch/device/t/rotation")[-1].args == [90], "the rotation is %s" % r.all(m, "/touch/device/t/rotation")[-1])
            rate = (packets[0] - before) / (time.time() - began)
            MEASURED.append("a receiver that sends back what it gets: %.0f packets a second" % rate)
            check(rate < 40, "%.0f packets a second go round" % rate)
            check(len(log_lines(d, "sends what only touch-to-osc sends")) == 1, "the journal: %s" % log_lines(d, "WARN"))
            back.sendto(watch.encode("/touch/request", 5, "/touch/device/t/label", "asked for"), ("127.0.0.1", DAEMON_PORT))
            r.wait("/touch/device/t/label", lambda x: x.args == ["asked for"], since=m)
        finally:
            stop.set()
            echo.join()
            back.close()
        got = req(r, "/touch/subscribe", DAEMON_PORT)
        check(got[0] == "refused" and "touch-to-osc's own" in got[1], "a lease on the daemon's own port: %s" % got)


@test()
def a_subscriber_gets_the_whole_status_once():
    with Ctx("statusonce") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)])
        time.sleep(0.5)
        for k in range(2):
            s = raw_receiver(c.next_port + k)
            s.sendto(watch.encode("/touch/subscribe", c.next_port + k, 5), ("127.0.0.1", DAEMON_PORT))
            got = [a for a, _, _ in raw_messages(s, 0.5)]
            check(got.count("/touch/osc_api") == 1 and got.count("/touch/device/t/label") == 1, "subscriber %d got the status %d times" % (k + 1, got.count("/touch/osc_api")))
            s.close()


@test(slow=True)
def the_whole_status_comes_again_every_ten_seconds():
    with Ctx("tenseconds") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        first = r.wait("/touch/version")
        whole = {x.address for x in r.all(0)} - {x.address for x in r.all(0, "/touch/event")}
        m = r.mark()
        again = r.wait("/touch/version", since=m, timeout=13)
        time.sleep(0.2)
        check(again.at - first.at > 5, "the whole status came again after %.1f s" % (again.at - first.at))
        missing = whole - {x.address for x in r.all(m)} - {"/touch/subscribed"}
        check(not missing, "the whole status came again without %s" % sorted(missing))


@test()
def the_heartbeat_fits_a_network_frame_however_many_screens_there_are():
    with Ctx("manyscreens") as c:
        ids = ["s%d" % k for k in range(8)]
        c.daemon([device(test_product(), id=i) for i in ids])
        s = raw_receiver(c.next_port)
        s.sendto(watch.encode("/touch/subscribe", c.next_port, 10), ("127.0.0.1", DAEMON_PORT))
        sizes, seen, end = [], collections.Counter(), time.time() + 3.3
        while True:
            try:
                data, _ = s.recvfrom(65536)
            except socket.timeout:
                # in a pause between two heartbeats, since one takes several packets
                if time.time() > end:
                    break
                continue
            sizes.append(len(data))
            seen.update(a for a, _ in watch.decode_packet(data, strict=True)[1])
        s.close()
        check(max(sizes) <= 1200, "a packet of %d bytes" % max(sizes))
        alives = seen["/touch/alive"]
        check(alives >= 3, "%d alives" % alives)
        for i in ids:
            for part in ("active", "counts"):
                check(seen["/touch/device/%s/%s" % (i, part)] == alives, "%d alives came with %d x %s of %s" % (alives, seen["/touch/device/%s/%s" % (i, part)], part, i))


def osc_text(s):
    b = s.encode()
    return b + b"\0" * (4 - len(b) % 4)


@test()
def what_cannot_be_read_is_answered_and_takes_nothing_with_it():
    with Ctx("unreadable") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        blob = struct.pack(">I", 4) + b"blob"
        label = osc_text("/touch/device/t/label")
        m = r.mark()
        r.sock.sendto(osc_text("/touch/request") + osc_text(",isb") + struct.pack(">i", 801) + label + blob, r.target)
        got = r.wait("/touch/reply", lambda x: x.args[0] == 801, since=m).args
        check(got[1] == "refused" and "argument 3 is a blob (b)" in got[2], "a request with a blob: %s" % got)
        got = req(r, "/touch/device/t/label", "x" * 5000)
        check(got[0] == "refused" and "at most 4096 are read" in got[1], "a request with a text of 5,000 characters: %s" % got)
        m = r.mark()
        r.sock.sendto(watch.encode_bundle([watch.encode("/touch/request", 802, "/touch/device/t/label", "one"), label + osc_text(",b") + blob,
                                           watch.encode("/touch/device/t/silence_ms", 100)]), r.target)
        check(r.wait("/touch/reply", lambda x: x.args[0] == 802, since=m).args[1:] == ["ok", ""], "the good request of a bundle")
        r.wait("/touch/error", lambda x: x.args[0] == "/touch/device/t/label" and "blob" in x.args[1], since=m)
        r.wait("/touch/device/t/label", lambda x: x.args == ["one"], since=m)
        r.wait("/touch/device/t/silence_ms", lambda x: x.args == [100], since=m)
        m = r.mark()
        r.sock.sendto(osc_text("/touch/ping"), r.target)
        r.wait("/touch/pong", since=m)
        m = r.mark()
        r.send("/touch/device/*/enabled", 0)
        r.wait("/touch/error", lambda x: x.args[0] == "/touch/device/*/enabled" and "patterns" in x.args[1], since=m)
        r.none("/touch/device/t/enabled", lambda x: x.args == [0], during=0.3, since=m)
        points = [v for k in range(16) for v in (k % 4 / 3.0, k // 4 / 3.0) * 2]
        got = req(r, "/touch/device/t/calibration/fit", *points)
        check(got[0] == "ok" and "fitted from 16 points" in got[1], "a fit to the most points there can be: %s" % got)


@test()
def a_button_that_sends_a_number_is_answered_where_it_is():
    with Ctx("buttons") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)])
        own, other = raw_receiver(c.next_port), raw_receiver(c.next_port + 1)
        time.sleep(0.5)
        for address, answer in (("/touch/ping", "/touch/pong"), ("/touch/hello", "/touch/here"), ("/touch/status/send", "/touch/osc_api"),
                                ("/touch/describe", "/touch/describe/done")):
            for args in ((), (1.0,), (0,)):
                own.sendto(watch.encode(address, *args), ("127.0.0.1", DAEMON_PORT))
                check(answer in [a for a, _, _ in raw_messages(own, 0.55)], "%s %s from a button got no %s" % (address, args, answer))
            own.sendto(watch.encode(address, c.next_port + 1), ("127.0.0.1", DAEMON_PORT))
            check(answer in [a for a, _, _ in raw_messages(other, 0.55)], "%s with a port to answer to" % address)
        for wrong in ("x", 70000, -1, 1.5):
            own.sendto(watch.encode("/touch/ping", wrong), ("127.0.0.1", DAEMON_PORT))
            got = raw_messages(own, 0.25)
            check([a for a, _, _ in got] == ["/touch/error"] and "2-65535" in got[0][2][1], "ping %s: %s" % (wrong, got))
        # a lease needs a port, and 1 is none
        own.sendto(watch.encode("/touch/subscribe", 1), ("127.0.0.1", DAEMON_PORT))
        got = raw_messages(own, 0.25)
        check([a for a, _, _ in got] == ["/touch/error"] and "subscribe needs a port (2-65535)" in got[0][2][1], "subscribe 1: %s" % got)
        own.close()
        other.close()


@test()
def everything_it_reports_is_known_to_it_and_a_slip_gets_a_suggestion():
    with Ctx("known") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        r.wait("/touch/uptime_s", timeout=2.5)
        settable = {"/touch/" + i["address"] for i in description(r).values() if i["kind"] == "setting"}
        reported = sorted({m.address for m in r.all(0)} - settable)
        check(len(reported) > 35, "only %s" % reported)
        for address in reported:
            got = req(r, address, 1)
            check(got[0] == "refused" and "is reported by touch-to-osc and cannot be set" in got[1], "%s: %s" % (address, got))
        for slip, meant in (("identfy", "identify"), ("listn", "listen"), ("helo", "hello"), ("device/add", "devices/add"), ("device/t/usb_rest", "device/t/usb_reset"),
                            ("status/sent", "status/send"), ("log_levl", "log_level")):
            got = req(r, "/touch/" + slip, 1)
            check(got == ["refused", "unknown address (did you mean /touch/%s?)" % meant], "%s: %s" % (slip, got))


@test()
def one_host_uses_up_no_other_hosts_requests():
    with Ctx("perhost") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)], allowed=("127.0.0.1", "127.0.0.2"))
        a, b = c.receiver(subscribe=False), c.receiver(subscribe=False, host="127.0.0.2")
        for address, limit in (("/touch/describe", "at most 2 descriptions a second"), ("/touch/status/send", "at most 5 status requests a second")):
            check(req(a, address) == ["ok", ""], "%s from the first host" % address)
            check(req(a, address) == ["refused", limit], "%s again" % address)
            check(req(b, address) == ["ok", ""], "%s from another host" % address)


@test()
def a_host_taken_off_the_allowed_hosts_loses_its_lease_at_once():
    with Ctx("leasegone") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)], allowed=("127.0.0.1", "127.0.0.2"))
        r, other = c.receiver(), c.receiver(host="127.0.0.2")
        connected(r)
        connected(other)
        m = r.mark()
        check(req(r, "/touch/allowed_ips/remove", "127.0.0.2") == ["ok", ""], "remove")
        r.wait("/touch/event", lambda x: x.args[:2] == ["subscriber", "127.0.0.2:%d ended (its host is no longer allowed)" % other.port], since=m)
        r.wait("/touch/subscribers", lambda x: len(x.args) == 1, since=m, timeout=2.5)
        time.sleep(0.2)
        other.none("/touch/alive", during=1.3)


@test()
def an_outside_hosts_subscribe_is_told_why_not_whatever_else_it_sends():
    with Ctx("outsidesub") as c:
        p = test_product()
        c.screen(p)
        c.daemon([device(p)])
        out = c.receiver(subscribe=False, host="127.0.0.2")
        out.send("/touch/ping")
        out.wait("/touch/error", lambda x: x.args[0] == "/touch/ping")
        out.subscribe()
        out.wait("/touch/error", lambda x: x.args[0] == "/touch/subscribe" and "may not send commands here" in x.args[1])
        m = out.mark()
        for _ in range(5):
            out.send("/touch/ping")
            out.subscribe()
        out.none("/touch/error", during=0.5, since=m)
