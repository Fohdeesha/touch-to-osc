"""Contacts: down, move, up, cancel, the active list, and what ends them."""

import os
import signal
import time

from harness import MEASURED, Ctx, Failure, by_the_rules, check, connected, device, exit_code, freeze_thread, req, test, test_product
from uinput import BTN_TOUCH, EV_KEY, EV_SYN, SYN_REPORT
import watch


@test()
def tap_move_lift():
    with Ctx("tap") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        s.touch(0, 1, 960, 540)
        s.frame()
        down = r.wait("/touch/t/down")
        cid, x, y, frame, t_us = down.args
        check(abs(x - 0.5) < 1e-3 and abs(y - 0.5) < 1e-3, "down at %s,%s, not the centre" % (x, y))
        check(abs(down.at * 1e6 - t_us) < 200000, "t_us is %.1f ms off the arrival" % ((down.at * 1e6 - t_us) / 1000))
        s.touch(0, 1, 1056, 540)
        s.frame()
        move = r.wait("/touch/t/move")
        check(move.args[0] == cid and move.args[3] == frame + 1, "move %s after down %s" % (move.args, down.args))
        check(abs(move.args[1] - 0.55) < 1e-3, "move x %s" % move.args[1])
        s.tick()
        s.lift(0)
        s.frame()
        up = r.wait("/touch/t/up")
        check(up.args[0] == cid and up.args[3] == frame + 2, "up %s: still frames must not use frame numbers" % up.args)
        check(len({down.bundle, move.bundle, up.bundle}) == 3, "each frame is its own bundle")
        r.none("/touch/t/cancel", during=0.2, since=0)


@test()
def ten_fingers_one_bundle():
    with Ctx("ten") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        for i in range(10):
            s.touch(i, 100 + i, 100 + 150 * i, 100 + 80 * i)
        s.frame()
        downs = r.wait("/touch/t/down", count=10)
        check(len({m.bundle for m in downs}) == 1, "ten downs in %d bundles" % len({m.bundle for m in downs}))
        check(len({m.args[3] for m in downs}) == 1, "ten downs with different frame numbers")
        check(len({m.args[0] for m in downs}) == 10, "contact ids repeat")
        alive = r.wait("/touch/device/t/active", lambda m: len(m.args) == 11, timeout=2.5)
        check(sorted(alive.args[1:]) == sorted(m.args[0] for m in downs), "active list %s" % alive.args)
        for i in range(10):
            s.lift(i)
        s.frame()
        ups = r.wait("/touch/t/up", count=10)
        check(len({m.bundle for m in ups}) == 1, "ten ups in more than one bundle")


@test()
def unplug_mid_touch_cancels_at_once():
    with Ctx("unplug") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        s.touch(0, 1, 100, 100)
        s.touch(1, 2, 300, 300)
        s.frame()
        r.wait("/touch/t/down", count=2)
        before = r.mark()
        t0 = time.time()
        s.destroy()
        cancels = r.wait("/touch/t/cancel", count=2, timeout=1)
        delay = max(m.at for m in cancels) - t0
        MEASURED.append("unplug to cancel: %.1f ms" % (delay * 1000))
        check(all(m.args[1] == "device lost" for m in cancels), "cancel reasons %s" % [m.args for m in cancels])
        check(delay < 0.05, "the cancels took %.1f ms" % (delay * 1000))
        connected(r, value=0, since=before)
        r.wait("/touch/device/t/state", lambda m: m.args == ["not connected"], since=before)
        r.wait("/touch/event", lambda m: m.args[0] == "device" and "lost" in m.args[1], since=before)
        r.none("/touch/t/up", during=0.2, since=0)
        check(sorted(m.args[0] for m in cancels) == sorted(m.args[0] for m in r.all(0, "/touch/t/down")), "the cancels %s are not one for each contact" % cancels)


@test()
def unplug_without_a_kernel_release_still_cancels():
    with Ctx("unplugread") as c:
        p = test_product()
        s = c.screen(p, btn_touch=False)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        s.touch(0, 1, 100, 100)
        s.frame()
        r.wait("/touch/t/down")
        t0 = time.time()
        s.destroy()
        cancel = r.wait("/touch/t/cancel", timeout=3)
        check(cancel.args[1] == "device lost", "cancel %s" % cancel.args)
        MEASURED.append("unplug without a kernel release to cancel: %.1f ms (the kernel's own time to end the device is most of it)" % ((cancel.at - t0) * 1000))
        ev = r.wait("/touch/event", lambda m: m.args[0] == "device" and "lost" in m.args[1])
        check("unplugged" in ev.args[1] and "1 contact cancelled" in ev.args[1], "the read error path did not cancel: %s" % ev.args)


@test()
def sigterm_cancels_then_bye():
    with Ctx("sigterm") as c:
        p = test_product()
        s = c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        run = r.wait("/touch/alive", timeout=2.5).args[1]
        s.touch(0, 1, 100, 100)
        s.touch(1, 2, 300, 300)
        s.frame()
        r.wait("/touch/t/down", count=2)
        m = r.mark()
        rc = d.stop(signal.SIGTERM)
        check(rc == 0, "exit code %s" % rc)
        cancels = r.wait("/touch/t/cancel", count=2, since=m)
        bye = r.wait("/touch/bye", since=m)
        check(all(x.args[1] == "stopping" for x in cancels), "cancel reasons %s" % [x.args for x in cancels])
        check(len({x.args[0] for x in cancels}) == 2, "the cancels are not for two contacts: %s" % cancels)
        check(bye.args == [run], "bye %s for run %s" % (bye.args, run))
        order = [x.address for x in r.all(m) if x.address in ("/touch/t/cancel", "/touch/bye")]
        check(order == ["/touch/t/cancel", "/touch/t/cancel", "/touch/bye"], "the bye did not come after the cancels: %s" % order)


@test()
def sigstop_is_lost_and_sigcont_resumes():
    with Ctx("sigstop") as c:
        p = test_product()
        s = c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        s.touch(0, 1, 100, 100)
        s.frame()
        cid = r.wait("/touch/t/down").args[0]
        run = r.wait("/touch/alive", timeout=2.5).args[1]
        d.pause()
        t0 = time.time()
        time.sleep(3.5)
        late = r.all(0, "/touch/alive", lambda m: m.at > t0 + 0.05)
        check(not late, "alive while stopped: %s" % late)
        d.resume()
        alive = r.wait("/touch/alive", lambda m: m.at > t0 + 3.5, timeout=2.5)
        check(alive.args[1] == run, "run changed over SIGSTOP")
        active = r.wait("/touch/device/t/active", lambda m: m.at > t0 + 3.5, timeout=2)
        check(cid in active.args[1:], "the held contact is missing from %s" % active.args)


@test()
def kernel_drop_resyncs_and_cancels():
    with Ctx("resync") as c:
        p = test_product()
        s = c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        s.touch(0, 1, 100, 200)
        s.frame()
        c1 = r.wait("/touch/t/down").args[0]
        d.pause()
        for i in range(3000):
            s.touch(0, 1, 100 + i % 700, 200)
            s.frame()
        d.resume()
        cancel = r.wait("/touch/t/cancel", timeout=3)
        check(cancel.args[0] == c1 and cancel.args[1] == "resync", "cancel %s" % cancel.args)
        r.wait("/touch/event", lambda m: m.args[0] == "resync", timeout=2)
        r.wait("/touch/device/t/reasons", lambda m: any("the kernel dropped touch events 1 time in the last minute" in a for a in m.args), timeout=3)
        m = r.mark()
        s.touch(0, 1, 800, 800)
        s.frame()
        r.none("/touch/t/move", during=0.3, since=m)
        r.none("/touch/t/down", during=0.01, since=m)
        s.lift(0)
        s.frame()
        s.touch(0, 2, 300, 300)
        s.frame()
        c2 = r.wait("/touch/t/down", since=m).args[0]
        check(c2 != c1, "contact id reused")
        r.none("/touch/t/up", lambda x: x.args[0] == c1, during=0.2, since=0)


@test()
def lost_up_is_ended_by_the_active_list():
    with Ctx("lostup") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        r.discard = lambda address, args: address == "/touch/t/up"
        s.touch(0, 1, 100, 100)
        s.frame()
        down = r.wait("/touch/t/down")
        cid, frame = down.args[0], down.args[3]
        s.lift(0)
        s.frame()
        t0 = time.time()
        active = r.wait("/touch/device/t/active", lambda m: m.at > t0 and m.args[0] > frame, timeout=1.5)
        check(cid not in active.args[1:], "the lifted contact is still listed: %s" % active.args)
        check(active.at - t0 <= 1.1, "the list took %.2f s" % (active.at - t0))
        ended, held = by_the_rules(r.all(0))
        check(ended == [("t", cid)] and not held, "a receiver following the rules ended %s and holds %s" % (ended, held))
        r.discard = None
        s.touch(0, 2, 300, 300)
        s.frame()
        again = r.wait("/touch/t/down", lambda m: m.args[0] != cid)
        early = r.wait("/touch/device/t/active", lambda m: m.args[0] >= again.args[3], timeout=1.5)
        s.lift(0)
        s.frame()
        r.wait("/touch/t/up", lambda m: m.args[0] == again.args[0])
        ended, held = by_the_rules(r.all(0))
        check(ended == [("t", cid)] and not held and again.args[0] in early.args[1:],
              "with nothing lost the rules ended %s, hold %s, and the list was %s" % (ended, held, early.args))
        r.story = False


@test()
def active_list_frame_guards_a_new_touch():
    with Ctx("activeframe") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        for k in range(3):
            s.touch(0, 100 + k, 300 + k, 300)
            s.frame()
            time.sleep(1.2)
            s.lift(0)
            s.frame()
        for k in range(30):
            s.touch(0, k + 1, 100 + k, 100)
            s.frame()
            time.sleep(0.05)
            s.lift(0)
            s.frame()
            time.sleep(0.02)
        downs = {m.args[0]: m.args[3] for m in r.all(0, "/touch/t/down")}
        listed = 0
        for a in r.all(0, "/touch/device/t/active"):
            for cid in a.args[1:]:
                listed += 1
                check(cid in downs and downs[cid] <= a.args[0], "active list %s names contact %d whose down came in a later bundle" % (a.args, cid))
        check(listed >= 3, "only %d listings: the check proved nothing" % listed)


@test()
def rotation_and_mirror_map_the_corners():
    with Ctx("rotation") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p, rotation=90, mirror="x")])
        r = c.receiver()
        connected(r)
        expect = {(0, 0): (0, 0), (1920, 0): (0, 1), (1920, 1080): (1, 1), (0, 1080): (1, 0)}
        for k, ((px, py), (ex, ey)) in enumerate(expect.items()):
            m = r.mark()
            s.touch(0, k + 1, px, py)
            s.frame()
            down = r.wait("/touch/t/down", since=m)
            check(abs(down.args[1] - ex) < 1e-3 and abs(down.args[2] - ey) < 1e-3, "panel %s,%s -> %s,%s, expected %s,%s" % (px, py, down.args[1], down.args[2], ex, ey))
            s.lift(0)
            s.frame()
            r.wait("/touch/t/up", since=m)
        r.wait("/touch/device/t/aspect", lambda m: abs(m.args[0] - 9 / 16) < 1e-3)


@test()
def plain_rotation_90_turns_clockwise():
    with Ctx("rot90") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p, rotation=90)])
        r = c.receiver()
        connected(r)
        s.touch(0, 1, 0, 0)
        s.frame()
        down = r.wait("/touch/t/down")
        check(abs(down.args[1] - 1) < 1e-3 and abs(down.args[2]) < 1e-3, "the panel's top left landed at %s,%s" % (down.args[1], down.args[2]))


@test()
def silence_cancels_a_held_contact():
    with Ctx("silence") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p, silence_ms=200)])
        r = c.receiver()
        connected(r)
        s.touch(0, 1, 100, 100)
        s.frame()
        c1 = r.wait("/touch/t/down").args[0]
        t0 = time.time()
        cancel = r.wait("/touch/t/cancel", timeout=2)
        delay = cancel.at - t0
        MEASURED.append("silence 200 ms -> cancel after %.0f ms" % (delay * 1000))
        check(cancel.args[:2] == [c1, "device silent"], "cancel %s" % cancel.args)
        check(0.18 < delay < 0.5, "cancelled after %.0f ms" % (delay * 1000))
        r.wait("/touch/event", lambda m: m.args[0] == "silence")
        m = r.mark()
        s.touch(0, 1, 500, 500)
        s.frame()
        r.none("/touch/t/move", during=0.3, since=m)
        s.lift(0)
        s.frame()
        s.touch(0, 2, 600, 600)
        s.frame()
        c2 = r.wait("/touch/t/down", since=m).args[0]
        for _ in range(60):
            s.tick()
            time.sleep(0.016)
        r.none("/touch/t/cancel", lambda x: x.args[0] == c2, during=0.05, since=m)


@test()
def held_finger_at_connect_is_not_announced():
    with Ctx("heldatconnect") as c:
        p = test_product()
        s = c.screen(p)
        s.touch(0, 1, 100, 100)
        s.frame()
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        s.touch(0, 1, 200, 200)
        s.frame()
        r.none("/touch/t/down", during=0.3, since=0)
        s.lift(0)
        s.frame()
        r.none("/touch/t/up", during=0.2, since=0)
        s.touch(0, 2, 300, 300)
        s.frame()
        r.wait("/touch/t/down")


@test()
def a_finger_reported_again_after_a_silence_cancel_gets_a_hint_once():
    with Ctx("quiethint") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p, silence_ms=200)])
        r = c.receiver()
        connected(r)
        hint = lambda x: x.args[0] == "silence" and "reported the same finger again" in x.args[1]
        m = r.mark()
        s.touch(0, 1, 100, 100)
        s.frame()
        c1 = r.wait("/touch/t/down", since=m).args[0]
        r.wait("/touch/t/cancel", lambda x: x.args[:2] == [c1, "device silent"], since=m, timeout=2)
        r.none("/touch/event", hint, during=0.2, since=m)
        s.touch(0, 1, 140, 100)
        s.frame()
        got = r.wait("/touch/event", hint, since=m, timeout=2)
        check("set silence_ms = 0 for it" in got.args[1] and "check its USB cable" in got.args[1] and got.args[2] == "warning", "hint %s" % got.args)
        s.lift(0)
        s.frame()
        m2 = r.mark()
        s.touch(0, 2, 100, 100)
        s.frame()
        c2 = r.wait("/touch/t/down", since=m2).args[0]
        r.wait("/touch/t/cancel", lambda x: x.args[:2] == [c2, "device silent"], since=m2, timeout=2)
        s.touch(0, 2, 150, 100)
        s.frame()
        r.none("/touch/event", hint, during=0.5, since=m2)
    with Ctx("quietlift") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p, silence_ms=200)])
        r = c.receiver()
        connected(r)
        m = r.mark()
        s.touch(0, 1, 100, 100)
        s.frame()
        c1 = r.wait("/touch/t/down", since=m).args[0]
        r.wait("/touch/t/cancel", lambda x: x.args[:2] == [c1, "device silent"], since=m, timeout=2)
        s.lift(0)
        s.frame()
        s.touch(0, 2, 140, 100)
        s.frame()
        r.wait("/touch/t/down", since=m)
        r.none("/touch/event", lambda x: "reported the same finger again" in x.args[1], during=0.5, since=m)


@test()
def the_reference_receiver_keeps_contacts_by_the_rules():
    c = watch.Contacts()
    check(c.alive(5) == [], "the first alive ended something")
    check(c.touch("a", "down", 1, 10) and c.touch("a", "move", 1, 11), "a down and its move do not count")
    check(not c.touch("a", "up", 9, 12) and not c.touch("a", "move", 9, 12) and not c.touch("b", "cancel", 1, 12), "rule 4: a contact never seen down counted")
    check(c.touch("a", "down", 2, 12), "a second down")
    check(c.active("a", 11, {1}) == [], "rule 3: a list older than the contact's last message ended it")
    check(sorted(c.held) == [("a", 1), ("a", 2)], "held %s" % sorted(c.held))
    gone = c.active("a", 12, {2})
    check([g[:2] for g in gone] == [("a", 1)], "rule 3: the list did not end the contact it leaves out: %s" % gone)
    deep = watch.encode("/touch/alive", 1, 2)
    for _ in range(3000):
        deep = watch.encode_bundle([deep])
        if len(deep) > 60000:
            break
    for strict in (False, True):
        try:
            got = watch.decode_packet(deep, strict)[1]
            check(got == [], "bundles nested %d bytes deep were unpacked: %s" % (len(deep), got))
        except ValueError:
            pass
    check(not c.touch("a", "up", 1, 13), "an up for a contact the list ended counted as a lift")
    check(c.touch("b", "down", 1, 3), "another device")
    check([g[:2] for g in c.active("a", 13, set())] == [("a", 2)] and sorted(c.held) == [("b", 1)], "a list for one device touched another's contacts")
    check(c.alive(5) == [] and sorted(c.held) == [("b", 1)], "the same run ended something")
    check([g[:2] for g in c.alive(6)] == [("b", 1)] and not c.held, "rule 2: a new run kept contacts")
    c.touch("a", "down", 1, 1)
    check([g[:2] for g in c.bye()] == [("a", 1)], "rule 2: a bye kept contacts")
    c.touch("a", "down", 2, 2)
    check([g[:2] for g in c.lost()] == [("a", 2)] and not c.held, "rule 2: a lost daemon kept contacts")
    c.touch("a", "down", 3, 5)
    check(c.touch("a", "cancel", 3, 6) and not c.held, "a cancel does not end its contact")
    for bad in (b"", b"\0\0\0\0", b"/x\0\0", b"/x\0\0,i\0\0", b"#bundle\0", b"#bundle\0" + b"\0" * 8 + b"\xff\xff\xff\xff", b"/x\0\0,q\0\0\0\0\0\0"):
        try:
            watch.decode_packet(bad, strict=True)
            raise Failure("the strict decoder took %r" % bad)
        except (ValueError, IndexError, __import__("struct").error):
            pass
    newer = watch.encode_bundle([watch.encode("/touch/x", ("b", b"abc")), watch.encode("/touch/alive", 1, 2)])
    check(watch.decode_packet(newer)[1] == [("/touch/alive", [1, 2])], "a message of an unknown type took the rest of its bundle with it")
    check(watch.touch_frame("down", [1, 0.5, 0.5, 7, 99]) == 7 and watch.touch_frame("cancel", [1, "palm", 8]) == 8 and watch.touch_frame("up", [1]) is None,
          "frame numbers of full and plain touches")
    check(watch.touch_parts("/t/down") == ("t", "down") and watch.touch_parts("/device/t/active") is None and watch.touch_parts("/alive") is None, "touch addresses")


@test()
def single_touch_screen_taps_moves_and_lifts():
    with Ctx("single") as c:
        p = test_product()
        s = c.screen(p, multitouch=False)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        r.wait("/touch/device/t/slots", lambda m: m.args == [1])
        s.touch(0, 0, 960, 540)
        s.frame()
        down = r.wait("/touch/t/down")
        check(abs(down.args[1] - 0.5) < 1e-3 and abs(down.args[2] - 0.5) < 1e-3, "down at %s" % down.args)
        s.touch(0, 0, 1056, 540)
        s.frame()
        move = r.wait("/touch/t/move")
        check(move.args[0] == down.args[0] and abs(move.args[1] - 0.55) < 1e-3, "move %s after down %s" % (move.args, down.args))
        s.tick()
        s.lift(0)
        s.frame()
        up = r.wait("/touch/t/up")
        check(up.args[0] == down.args[0] and abs(up.args[1] - 0.55) < 1e-3, "up %s" % up.args)
        m = r.mark()
        s.touch(0, 0, 192, 108)
        s.frame()
        again = r.wait("/touch/t/down", since=m)
        check(again.args[0] > down.args[0] and abs(again.args[1] - 0.1) < 1e-3, "the second tap %s after %s" % (again.args, down.args))
        active = r.wait("/touch/device/t/active", lambda x: x.args[0] >= again.args[3], since=m, timeout=2.5)
        check(active.args[1:] == [again.args[0]], "the active list %s" % active.args)
        s.lift(0)
        s.frame()
        r.wait("/touch/t/up", lambda x: x.args[0] == again.args[0], since=m)
        r.none("/touch/t/cancel", during=0.2, since=0)


@test()
def fingers_the_kernel_releases_while_the_screen_stays_are_cancelled_at_once():
    with Ctx("released") as c:
        p, q = test_product(), test_product()
        many, single = c.screen(p), c.screen(q, multitouch=False)
        c.daemon([device(p), device(q, id="one")])
        r = c.receiver()
        connected(r)
        connected(r, "one")
        many.touch(0, 1, 100, 100)
        many.touch(1, 2, 300, 300)
        many.frame()
        single.touch(0, 0, 500, 500)
        single.frame()
        r.wait("/touch/t/down", count=2)
        r.wait("/touch/one/down")
        # what the kernel does when a screen is reset: it lets go of every key itself, in a frame it marks with a 1
        for s in (many, single):
            s.emit(EV_KEY, BTN_TOUCH, 0)
            s.emit(EV_SYN, SYN_REPORT, 1)
        cancels = r.wait("/touch/t/cancel", count=2, timeout=1) + [r.wait("/touch/one/cancel", timeout=1)]
        check(all(x.args[1] == "device lost" for x in cancels), "cancels %s" % cancels)
        m = r.mark()
        many.touch(0, 1, 140, 140)
        many.frame()
        r.none("/touch/t/down", during=0.3, since=m)
        check(not r.all(0, "/touch/t/up") and not r.all(0, "/touch/one/up"), "the kernel's own release went out as a lift")
        # a screen of one touch only tells whether it is touched, so the next press is a new one
        single.touch(0, 0, 600, 600)
        single.frame()
        r.wait("/touch/one/down", since=m)
        single.lift(0)
        single.frame()
        many.lift(0)
        many.lift(1)
        many.frame()
        many.touch(0, 3, 100, 100)
        many.frame()
        r.wait("/touch/t/down", since=m)
        many.lift(0)
        many.frame()


@test()
def single_touch_screen_unplugged_mid_touch_is_cancelled_and_never_lifts():
    with Ctx("singleunplug") as c:
        p = test_product()
        s = c.screen(p, multitouch=False)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        s.touch(0, 0, 500, 500)
        s.frame()
        cid = r.wait("/touch/t/down").args[0]
        before = r.mark()
        s.destroy()
        cancel = r.wait("/touch/t/cancel", timeout=3)
        check(cancel.args[:2] == [cid, "device lost"], "cancel %s" % cancel.args)
        connected(r, value=0, since=before)
        r.wait("/touch/event", lambda m: m.args[0] == "device" and "lost" in m.args[1])
        ups = r.all(0, "/touch/t/up")
        check(not ups, "the kernel's release of the touch at the unplug went out as a lift: %s" % ups)
        check(len(r.all(0, "/touch/t/cancel")) == 1, "cancels %s" % r.all(0, "/touch/t/cancel"))


@test()
def single_touch_screen_that_goes_silent_is_cancelled_and_its_finger_waits_for_a_lift():
    with Ctx("singlesilent") as c:
        p = test_product()
        s = c.screen(p, multitouch=False)
        c.daemon([device(p, silence_ms=200)])
        r = c.receiver()
        connected(r)
        s.touch(0, 0, 500, 500)
        s.frame()
        cid = r.wait("/touch/t/down").args[0]
        cancel = r.wait("/touch/t/cancel", timeout=2)
        check(cancel.args[:2] == [cid, "device silent"], "cancel %s" % cancel.args)
        m = r.mark()
        s.touch(0, 0, 600, 600)
        s.frame()
        s.lift(0)
        s.frame()
        time.sleep(0.3)
        check(not [x for x in r.all(m) if x.address.startswith("/touch/t/")], "the cancelled finger sent %s" % [x for x in r.all(m) if x.address.startswith("/touch/t/")])
        s.touch(0, 0, 700, 700)
        s.frame()
        s.tick()
        down = r.wait("/touch/t/down", since=m)
        check(down.args[0] > cid, "contact id %d after %d" % (down.args[0], cid))
        s.lift(0)
        s.frame()
        r.wait("/touch/t/up", lambda x: x.args[0] == down.args[0], since=m)


@test()
def nothing_sent_to_the_daemon_becomes_a_touch():
    with Ctx("inject") as c:
        p = test_product()
        s = c.screen(p)
        c.daemon([device(p)])
        r = c.receiver()
        other = c.receiver()
        connected(r)
        connected(other)
        m, mo = r.mark(), other.mark()
        forged = [("/touch/t/down", 7, 0.5, 0.5, 1, ("h", 1)), ("/touch/t/move", 7, 0.6, 0.5, 2, ("h", 2)), ("/touch/t/up", 7, 0.6, 0.5, 3, ("h", 3)),
                  ("/touch/t/cancel", 7, "palm", 3, ("h", 3)), ("/touch/t/down", 7, 0.5, 0.5, 1), ("/touch/device/t/active", 1, 7),
                  ("/touch/alive", 1, 2, "9.9.9", "ok", 1, 1, 1, 1), ("/touch/bye", 5), ("/touch/device/t/contacts", 3), ("/touch/identified", "t", "t", "", 0.5, 0.5),
                  ("/touch/device/t/calibration/touch", 7, "down", 0.5, 0.5)]
        for f in forged:
            r.send(*f)
            got = req(r, *f)
            check(got[0] == "refused", "%s inside a request was taken: %s" % (f[0], got))
        r.sock.sendto(watch.encode_bundle([watch.encode(*f) for f in forged]), r.target)
        r.sock.sendto(watch.encode_bundle([watch.encode_bundle([watch.encode(*forged[0])])]), r.target)
        time.sleep(2.2)
        for who, since in ((r, m), (other, mo)):
            touches = [x for x in who.all(since) if watch.touch_parts(x.address[len("/touch"):])]
            check(not touches, "a touch went out that no screen made: %s" % touches)
            lists = who.all(since, "/touch/device/t/active")
            check(len(lists) >= 2 and all(x.args[1:] == [] for x in lists), "active lists %s" % lists)
            alives = who.all(since, "/touch/alive")
            check(alives and all(x.args[6] == 0 and x.args[2] != "9.9.9" for x in alives), "alives %s" % alives)
            check(not who.all(since, "/touch/bye") and not who.all(since, "/touch/identified"), "a forged bye or identified went out")
            check(all(x.args == [0] for x in who.all(since, "/touch/device/t/contacts")), "contacts %s" % who.all(since, "/touch/device/t/contacts"))
            # something that sends back all it gets would send the answer back too, for ever
            check(not who.all(since, "/touch/error"), "a message that only the daemon sends was answered: %s" % who.all(since, "/touch/error"))
        s.touch(0, 1, 100, 100)
        s.frame()
        down = r.wait("/touch/t/down", since=m)
        check(down.args[0] == 1 and down.args[3] == 1, "the first real touch is contact %d in frame %d: something took a number before it" % (down.args[0], down.args[3]))
        s.lift(0)
        s.frame()
        r.wait("/touch/t/up", since=m)


@test()
def a_palm_cancels_its_contact_and_stays_out_until_it_lifts():
    with Ctx("palm") as c:
        p = test_product()
        s = c.screen(p, tool=True)
        c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        s.touch(0, 1, 100, 100)
        s.frame()
        c1 = r.wait("/touch/t/down").args[0]
        s.palm(0)
        s.frame()
        cancel = r.wait("/touch/t/cancel")
        check(cancel.args[:2] == [c1, "palm"], "cancel %s" % cancel.args)
        m = r.mark()
        s.touch(0, 1, 200, 200)
        s.frame()
        s.palm(0, False)
        s.touch(0, 1, 300, 300)
        s.frame()
        s.touch(1, 5, 500, 500)
        s.palm(1)
        s.frame()
        s.touch(1, 5, 520, 520)
        s.frame()
        s.lift(1)
        s.frame()
        s.lift(0)
        s.frame()
        time.sleep(0.3)
        sent = [x for x in r.all(m) if x.address.startswith("/touch/t/")]
        check(not sent, "a palm, or a finger that had been one, sent %s" % sent)
        active = r.wait("/touch/device/t/active", since=m, timeout=2.5)
        check(active.args[1:] == [], "the active list %s" % active.args)
        s.touch(0, 6, 400, 400)
        s.frame()
        down = r.wait("/touch/t/down", since=m)
        check(down.args[0] > c1, "contact id %d after %d" % (down.args[0], c1))
        s.lift(0)
        s.frame()
        r.wait("/touch/t/up", lambda x: x.args[0] == down.args[0], since=m)


@test()
def a_lift_and_a_new_touch_in_one_frame_are_an_up_then_a_down_in_one_bundle():
    with Ctx("liftdown") as c:
        p = test_product()
        s = c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        s.touch(0, 1, 192, 108)
        s.frame()
        first = r.wait("/touch/t/down")
        m = r.mark()
        s.lift(0)
        s.touch(0, 2, 960, 540)
        s.frame()
        up = r.wait("/touch/t/up", since=m)
        down = r.wait("/touch/t/down", since=m)
        check(up.args[0] == first.args[0] and down.args[0] > first.args[0], "up %s down %s after %s" % (up.args, down.args, first.args))
        check(abs(up.args[1] - 0.1) < 1e-3 and abs(down.args[1] - 0.5) < 1e-3, "the up is not where the first finger was: up %s down %s" % (up.args, down.args))
        both = [x.address for x in r.all(m) if x.bundle == up.bundle]
        check(both == ["/touch/t/up", "/touch/t/down"] and up.args[3] == down.args[3], "one bundle, the up first: %s frames %s %s" % (both, up.args[3], down.args[3]))
        m = r.mark()
        s.emit(3, 0x2F, 0)
        s.emit(3, 0x39, 3)
        s.emit(3, 0x35, 1152)
        s.frame()
        move = r.wait("/touch/t/move", since=m)
        check(move.args[0] == down.args[0] and abs(move.args[1] - 0.6) < 1e-3, "a tracking id changed without a lift: %s" % move.args)
        check(not r.all(m, "/touch/t/down") and not r.all(m, "/touch/t/up"), "a tracking id changed without a lift made a new contact")
        deadline = time.time() + 3
        while "its own description rules out" not in d.log_text() and time.time() < deadline:
            time.sleep(0.05)
        check("its own description rules out" in d.log_text(), "the screen's bad event was not noted in the log")
        s.lift(0)
        s.frame()
        r.wait("/touch/t/up", lambda x: x.args[0] == down.args[0], since=m)


@test()
def two_screens_touched_at_once_keep_their_own_contacts_and_a_stop_cancels_both():
    with Ctx("twobusy") as c:
        pa, pb = test_product(), test_product()
        sa = c.screen(pa)
        sb = c.screen(pb)
        d = c.daemon([device(pa, id="a"), device(pb, id="b")])
        r = c.receiver()
        connected(r, "a")
        connected(r, "b")
        for k in range(3):
            sa.touch(k, k + 1, 100 + 200 * k, 100)
            sb.touch(k, k + 1, 100 + 200 * k, 900)
        sa.frame()
        sb.frame()
        da = r.wait("/touch/a/down", count=3)
        db = r.wait("/touch/b/down", count=3)
        for k in range(20):
            sa.touch(0, 1, 101 + k, 100)
            sa.frame()
            sb.touch(2, 3, 501 + k, 900)
            sb.frame()
        sa.lift(1)
        sa.frame()
        up = r.wait("/touch/a/up")
        check(up.args[0] == da[1].args[0], "the up %s is not a's second contact %s" % (up.args, da[1].args))
        r.wait("/touch/b/move", count=20)
        time.sleep(0.2)
        check(len(r.all(0, "/touch/a/move")) == 20 and len(r.all(0, "/touch/b/move")) == 20, "moves a %d b %d" % (len(r.all(0, "/touch/a/move")), len(r.all(0, "/touch/b/move"))))
        la = r.wait("/touch/device/a/active", lambda x: x.args[0] >= up.args[3], timeout=2.5)
        lb = r.wait("/touch/device/b/active", lambda x: len(x.args) == 4, timeout=2.5)
        check(sorted(la.args[1:]) == sorted([da[0].args[0], da[2].args[0]]), "a's list %s" % la.args)
        check(sorted(lb.args[1:]) == sorted(x.args[0] for x in db), "b's list %s" % lb.args)
        alive = r.wait("/touch/alive", lambda x: x.at >= la.at, timeout=2.5)
        check(alive.args[4:7] == [2, 2, 5], "the alive counts %s" % alive.args)
        m = r.mark()
        check(d.stop() == 0, "exit code")
        ca = r.wait("/touch/a/cancel", since=m, count=2)
        cb = r.wait("/touch/b/cancel", since=m, count=3)
        check(all(x.args[1] == "stopping" for x in ca + cb), "cancel reasons %s" % (ca + cb))
        order = [x.address for x in r.all(m) if x.address == "/touch/bye" or x.address.endswith("/cancel")]
        check(order[-1] == "/touch/bye" and len(order) == 6, "the bye did not come after all five cancels: %s" % order)


@test(slow=True)
def a_reader_that_stops_moving_with_a_contact_down_ends_the_daemon_with_a_bye():
    with Ctx("stall") as c:
        c.expect_rc = 4
        c.story = False
        p, pb = test_product(), test_product()
        s = c.screen(p)
        sb = c.screen(pb)
        d = c.daemon([device(p, silence_ms=1000), device(pb, id="b")])
        r = c.receiver()
        connected(r)
        connected(r, "b")
        run = r.wait("/touch/alive", timeout=2.5).args[1]
        sb.touch(0, 1, 500, 500)
        sb.frame()
        other = r.wait("/touch/b/down").args[0]
        s.touch(0, 1, 100, 100)
        s.frame()
        cid = r.wait("/touch/t/down").args[0]
        release = freeze_thread(d.proc.pid, "touch-t")
        t0 = time.time()
        m = r.mark()
        try:
            bye = r.wait("/touch/bye", since=m, timeout=12)
            took = bye.at - t0
            MEASURED.append("a stalled reader to the bye: %.1f s" % took)
            check(bye.args == [run] and 3.5 <= took <= 10, "the bye %s after %.1f s" % (bye.args, took))
            ev = r.wait("/touch/event", lambda x: x.args[0] == "device" and "has not moved" in x.args[1], since=m)
            check(ev.args[2:] == ["error", "t"] and "1 contact down" in ev.args[1], "the event %s" % ev.args)
            check(not r.all(m, "/touch/t/cancel") and not r.all(m, "/touch/t/up"), "the stalled reader's contact got an end of its own")
            cancel = r.wait("/touch/b/cancel", since=m, timeout=1)
            check(cancel.args[:2] == [other, "stopping"], "the other screen's contact: %s" % cancel.args)
            order = [x.address for x in r.all(m) if x.address in ("/touch/b/cancel", "/touch/bye")]
            check(order == ["/touch/b/cancel", "/touch/bye"], "the other screen's contact was not cancelled before the bye: %s" % order)
            time.sleep(0.3)
            late = [x for x in r.all(m) if x.at > bye.at and x.address.startswith(("/touch/b/", "/touch/t/"))]
            check(not late, "touch messages after the bye: %s" % late)
            listed = [x for x in r.all(m, "/touch/device/t/active") if cid in x.args[1:]]
            check(listed, "the contact was not listed while the reader stood still: the test proved nothing")
            rc = exit_code(d.proc, 10, release)
            check(rc == 4, "exit code %s" % rc)
            check("CRIT" in d.log_text() and "has not moved" in d.log_text(), "the log: %s" % d.log_text()[-600:])
        finally:
            release(2)
        ended, held = by_the_rules(r.all(0))
        check(ended == [("t", cid)] and not held, "a receiver following the rules ended %s and holds %s" % (ended, held))


@test(slow=True)
def a_sigstop_of_the_whole_daemon_is_not_taken_for_a_stalled_reader():
    with Ctx("stopnotstall") as c:
        p = test_product()
        s = c.screen(p)
        d = c.daemon([device(p, silence_ms=1000)])
        r = c.receiver()
        connected(r)
        run = r.wait("/touch/alive", timeout=2.5).args[1]
        s.touch(0, 1, 100, 100)
        s.frame()
        cid = r.wait("/touch/t/down").args[0]
        d.pause()
        time.sleep(5)
        m = r.mark()
        d.resume()
        cancel = r.wait("/touch/t/cancel", since=m, timeout=2)
        check(cancel.args[:2] == [cid, "device silent"], "cancel %s" % cancel.args)
        time.sleep(4.5)
        check(d.proc.poll() is None, "the daemon ended itself after waking from a stop: %s" % d.log_text()[-400:])
        check(not r.all(m, "/touch/bye") and all(x.args[1] == run for x in r.all(m, "/touch/alive")), "a bye or a new run after waking from a stop")
        s.lift(0)
        s.frame()


@test()
def sighup_and_sigquit_stop_like_sigterm():
    for sig, name in ((signal.SIGHUP, "SIGHUP"), (signal.SIGQUIT, "SIGQUIT")):
        with Ctx("stop" + name.lower()) as c:
            p = test_product()
            s = c.screen(p)
            d = c.daemon([device(p)])
            r = c.receiver()
            connected(r)
            run = r.wait("/touch/alive", timeout=2.5).args[1]
            s.touch(0, 1, 100, 100)
            s.frame()
            cid = r.wait("/touch/t/down").args[0]
            m = r.mark()
            d.proc.send_signal(signal.SIGUSR1)
            d.proc.send_signal(signal.SIGUSR2)
            time.sleep(0.3)
            check(d.proc.poll() is None, "SIGUSR1 or SIGUSR2 ended the daemon")
            rc = d.stop(sig)
            check(rc == 0, "%s: exit code %s" % (name, rc))
            cancel = r.wait("/touch/t/cancel", since=m)
            bye = r.wait("/touch/bye", since=m)
            check(cancel.args[:2] == [cid, "stopping"] and bye.args == [run], "%s: cancel %s bye %s" % (name, cancel.args, bye.args))
            check("stopping on " + name in d.log_text(), "%s is not named in the log" % name)
    with Ctx("nohup") as c:
        p = test_product()
        c.screen(p)
        d = c.daemon([device(p)], ignore=(signal.SIGHUP,))
        r = c.receiver()
        connected(r)
        run = r.wait("/touch/alive", timeout=2.5).args[1]
        m = r.mark()
        d.proc.send_signal(signal.SIGHUP)
        time.sleep(1.5)
        check(d.proc.poll() is None and not r.all(m, "/touch/bye"), "a hangup ended a daemon that was started with hangups ignored (nohup)")
        check(all(x.args[1] == run for x in r.all(m, "/touch/alive")), "the run changed")


@test()
def the_reference_receiver_leaves_out_a_down_seen_before_and_keeps_a_touch_that_beats_the_first_alive():
    c = watch.Contacts()
    c.alive(5)
    check(c.touch("a", "down", 1, 1) and c.touch("a", "up", 1, 2), "a tap")
    check(not c.touch("a", "down", 1, 1) and not c.held, "a down that came a second time, after its up, is held again")
    check(c.touch("a", "down", 2, 3) and not c.touch("a", "down", 2, 3) and sorted(c.held) == [("a", 2)], "a down that came twice")
    check(c.touch("b", "down", 1, 1), "ids are counted for each screen by itself")
    c.bye()
    check(c.touch("a", "down", 1, 1), "after a bye the next run's first contact is taken for an old one")
    check(c.alive(6) == [] and sorted(c.held) == [("a", 1)], "the first alive of the new run ended a touch that began just before it")
    c.lost()
    check(c.touch("a", "down", 1, 1) and c.alive(7) == [] and sorted(c.held) == [("a", 1)], "the same after the daemon was lost")
    check([g[:2] for g in c.alive(8)] == [("a", 1)], "a run that changes without a bye keeps contacts")


@test()
def a_stop_does_not_wait_for_a_reader_that_the_kernel_holds_up():
    with Ctx("heldreader") as c:
        p = test_product()
        s = c.screen(p)
        d = c.daemon([device(p), device(test_product(), id="away")])
        r = c.receiver()
        connected(r)
        s.touch(0, 1, 100, 100)
        s.frame()
        cid = r.wait("/touch/t/down").args[0]
        # the one that looks for its screen among the input devices, which can wait for a USB device's lock
        release = freeze_thread(d.proc.pid, "touch-away")
        try:
            check(req(r, "/touch/device/t/label", "saved") == ["ok", ""], "label")
            m, t0 = r.mark(), time.time()
            d.proc.send_signal(signal.SIGTERM)
            check(r.wait("/touch/t/cancel", since=m).args[:2] == [cid, "stopping"], "the cancel")
            bye = r.wait("/touch/bye", since=m, timeout=1.5)
            MEASURED.append("a stop while a reader is held up: the bye after %.0f ms" % ((bye.at - t0) * 1000))
            deadline = time.time() + 2
            while time.time() < deadline and not (os.path.exists(d.settings) and "saved" in open(d.settings).read()):
                time.sleep(0.02)
            check(os.path.exists(d.settings) and "saved" in open(d.settings).read(), "the last setting was not saved")
        finally:
            release(5)
        check(d.stop() == 0, "exit code")


@test()
def a_stop_cancels_and_says_bye_before_it_waits_for_the_thread_that_looks_for_screens():
    with Ctx("stopscreens") as c:
        p = test_product()
        s = c.screen(p)
        d = c.daemon([device(p)])
        r = c.receiver()
        connected(r)
        s.touch(0, 1, 500, 500)
        s.frame()
        cid = r.wait("/touch/t/down").args[0]
        # that thread reads the input devices' descriptions, which can wait on a USB device's lock: held here as a debugger would
        release = freeze_thread(d.proc.pid, "screens")
        try:
            m = r.mark()
            t0 = time.time()
            d.proc.send_signal(signal.SIGTERM)
            cancel = r.wait("/touch/t/cancel", since=m, timeout=1.5)
            check(cancel.args[:2] == [cid, "stopping"], "the cancel %s" % cancel.args)
            bye = r.wait("/touch/bye", since=m, timeout=1.5)
            MEASURED.append("a stop with the screens thread held: cancel after %.0f ms, bye after %.0f ms" % ((cancel.at - t0) * 1000, (bye.at - t0) * 1000))
            time.sleep(0.5)
            check(d.proc.poll() is None, "the daemon ended while one of its threads was held: the test proved nothing")
        finally:
            rc = exit_code(d.proc, 10, release)
        check(rc == 0, "the daemon did not end cleanly once the thread went on: %s" % rc)
        check("stopped" in d.log_text().split("\n")[-2], "the journal does not end with its stop: %s" % d.log_text()[-300:])
