"""Recordings of a real screen replayed through a virtual one."""

import os
import time

from harness import MEASURED, Ctx, check, connected, contact_phases, device, test, test_product

TRACES = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "traces")


def replay(name, silence_ms=200, after=None):
    with Ctx("trace-" + name) as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p, silence_ms=silence_ms)])
        r = c.receiver()
        connected(r)
        m = r.mark()
        t0 = time.time()
        s.replay(os.path.join(TRACES, "qdtech-%s.evemu" % name))
        time.sleep(0.3)
        msgs = r.all(m)
        phases = contact_phases(msgs)
        extra = after(r) if after else None
        return msgs, phases, t0, extra


@test()
def real_trace_tap_and_doubletap():
    for name, taps in (("tap", 1), ("doubletap", 2)):
        msgs, phases, t0, _ = replay(name)
        check(len(phases) == taps, "%s: %d contacts" % (name, len(phases)))
        check(all(st[-1] == "up" for st in phases.values()), "%s ended %s" % (name, phases))


@test()
def real_trace_corners():
    msgs, phases, t0, _ = replay("corners-top")
    downs = [m.args for m in msgs if m.address == "/touch/t/down"]
    check(len(downs) == 2, "corners-top: %s" % downs)
    check(downs[0][1] < 0.05 and downs[0][2] < 0.06 and downs[1][1] > 0.95 and downs[1][2] < 0.06, "top corners at %s" % downs)


@test()
def real_trace_ten_fingers_and_palm():
    msgs, phases, t0, _ = replay("ten")
    check(len(phases) == 10, "ten: %d contacts" % len(phases))
    msgs, phases, t0, _ = replay("palm")
    check(len(phases) >= 10 and all(st[-1] == "up" for st in phases.values()), "palm: %s" % phases)


@test()
def real_trace_pinch_drag_five():
    for name, n in (("pinch", 2), ("drag", 1), ("five", 5)):
        msgs, phases, t0, _ = replay(name)
        check(len(phases) == n, "%s: %d contacts" % (name, len(phases)))
        check(not [m for m in msgs if m.address == "/touch/t/cancel"], "%s: cancelled" % name)


@test(slow=True)
def real_trace_hold_30_s_is_never_cancelled():
    msgs, phases, t0, _ = replay("hold")
    check(len(phases) == 1 and list(phases.values())[0][-1] == "up", "hold: %s" % phases)


@test(slow=True)
def real_trace_cable_wiggle():
    msgs, phases, t0, lat = replay("wiggle", after=lambda r: r.wait("/touch/device/t/latency_us", lambda m: m.args[0] > 0, timeout=2.5).args)
    check(not [m for m in msgs if m.address == "/touch/t/cancel"], "wiggle: cancelled")
    MEASURED.append("latency on the wiggle replay (frame time to sent): p50 %d us, p99 %d us" % (lat[0], lat[1]))


@test()
def real_trace_extender_pull_with_silence():
    msgs, phases, t0, _ = replay("pull", silence_ms=200)
    cancels = [m for m in msgs if m.address == "/touch/t/cancel"]
    check(len(cancels) == 1 and cancels[0].args[1] == "device silent", "pull: %s" % [m.args for m in cancels])
    at = cancels[0].at - t0
    MEASURED.append("extender pull replay: cancelled %.2f s after the replay began (last frame at 2.67 s, the kernel's release at 6.37 s)" % at)
    check(2.8 < at < 3.3, "cancelled at %.2f s" % at)


@test()
def real_trace_extender_pull_without_silence():
    msgs, phases, t0, _ = replay("pull", silence_ms=0)
    cancels = [m for m in msgs if m.address == "/touch/t/cancel"]
    check(len(cancels) == 1 and cancels[0].args[1] == "device lost", "pull: %s" % [m.args for m in cancels])
    check(not [m for m in msgs if m.address == "/touch/t/up"], "the kernel's release became an up")
    at = cancels[0].at - t0
    check(6.3 < at < 6.7, "cancelled at %.2f s" % at)
