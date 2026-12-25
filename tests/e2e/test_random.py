"""Random commands, touches and unplugs. Whatever they are, every request is answered once, the rules of a contact's life hold, and
the next run has every setting as this one left it. TTO_SEED repeats a run that failed."""

import os
import random
import string
import time

from harness import MEASURED, Ctx, Failure, check, device, next_seq, test, test_product
import watch

SETTINGS = ("label", "enabled", "rotation", "mirror", "calibration", "aspect", "silence_ms", "grab", "match_usb", "match_serial", "match_port", "usb_recovery")
LISTS = ("log_level", "allowed_ips", "saved_destinations", "overrides", "devices", "listen", "prefix")
DESTINATIONS = ("127.0.0.1:19490", "127.0.0.1:19491", "127.0.0.1:19492", "10.0.0.7:9000")
HOSTS = ("10.0.0.9", "10.0.0.10", "192.168.7.7", "127.0.0.2")


class Round:
    def __init__(self, rnd, c):
        self.rnd = rnd
        self.ctx = c
        self.p, self.q = test_product(), test_product()
        self.screen = c.screen(self.p)
        self.fingers = {}
        self.asked = 0
        self.restarts = 0
        self.run_number = None
        self.kw = dict(name="random", destinations=rnd.sample(DESTINATIONS, rnd.randint(0, 2)), allowed=("127.0.0.1", "10.0.0.9"))
        self.devices = [device(self.p, rotation=rnd.choice([0, 90, 180, 270]), silence_ms=rnd.choice([0, 200])),
                        device(self.q, id="u", enabled=rnd.random() < 0.7, label="the other")]
        self.d = c.daemon(self.devices, **self.kw)
        self.r = c.receiver(lease=20)
        self.r.wait("/touch/device/u/usb_recovery", timeout=5)
        self.run_number = self.last("/touch/alive")[1]

    def last(self, address):
        got = self.r.all(0, address)
        return got[-1].args if got else []

    def ask(self, address, *args):
        seq, m = next_seq(), self.r.mark()
        self.asked += 1
        self.r.send("/touch/request", seq, address, *args)
        got = self.r.wait("/touch/reply", lambda x: x.args[0] == seq, since=m, timeout=6).args[1:]
        if got[0] == "ok" and (address == "/touch/restart" or got[1].startswith("restarting")):
            alive = self.r.wait("/touch/alive", lambda x: x.args[1] != self.run_number, since=m, timeout=8)
            self.run_number = alive.args[1]
            self.r.wait("/touch/devices", since=self.r.items.index(alive), timeout=4)
        return got

    def text(self, longest):
        return "".join(self.rnd.choice(string.ascii_letters + string.digits + " \"'\\#[]=.,{}%$") for _ in range(self.rnd.randint(0, longest)))

    def value(self, name, product):
        rnd = self.rnd
        good = rnd.random() > 0.15
        if name == "label":
            return [self.text(64) + ("" if good else "\x07")]
        if name in ("enabled", "grab", "usb_recovery"):
            return [rnd.randint(0, 1) if good else 2]
        if name == "rotation":
            return [rnd.choice([0, 90, 180, 270]) if good else 45]
        if name == "mirror":
            return [rnd.choice(["", "x", "y", "xy"]) if good else "yx"]
        if name == "calibration":
            if not good:
                return rnd.choice([[1.0, 2.0], [0.0] * 6, [float("nan")] * 6, ["a"] * 6])
            return rnd.choice([[], [round(rnd.uniform(-2, 2), 4) for _ in range(6)], [1, 0, 0, 0, 1, 0], [1.05, 0.001, -0.02, 1e-5, 0.97, 3e-7]])
        if name == "aspect":
            return [rnd.choice([0, 1.778, 0.1, 10.0, round(rnd.uniform(0.1, 10), 5)]) if good else 55.0]
        if name == "silence_ms":
            return [rnd.choice([0, 50, 200, 10000, rnd.randint(50, 10000)]) if good else 10]
        if name == "match_usb":
            return [rnd.choice(["7470:%04x" % product, "7470:%04X" % product, "7470:0001", ""]) if good else "zz"]
        return [rnd.choice(["", "", "3-3", self.text(12)])]

    def step(self):
        rnd, op = self.rnd, self.rnd.random()
        ids = [str(i) for i in self.last("/touch/devices") or ["t"]]
        if op < 0.50:
            name, on = rnd.choice(SETTINGS), rnd.choice(ids)
            self.ask("/touch/device/%s/%s" % (on, name), *self.value(name, self.p if on == "t" else self.q))
        elif op < 0.58:
            self.ask("/touch/allowed_ips/" + rnd.choice(["add", "remove"]), rnd.choice(HOSTS))
        elif op < 0.64:
            self.ask("/touch/saved_destinations/add", rnd.choice(DESTINATIONS), *rnd.choice([[], [1, 0], [0, 1], [1, 1, 1], [0, 0]]))
        elif op < 0.68:
            self.ask("/touch/saved_destinations/remove", rnd.choice(DESTINATIONS))
        elif op < 0.71:
            self.ask("/touch/log_level", rnd.choice(["debug", "info", "notice", "loud"]))
        elif op < 0.76:
            saved = self.last("/touch/overrides")
            self.ask("/touch/settings/forget", rnd.choice(saved) if saved and rnd.random() < 0.85 else "device/" + rnd.choice(ids))
        elif op < 0.79 and self.restarts < 2:
            self.restarts += 1
            self.ask(*rnd.choice([("/touch/devices/add", rnd.choice(["b", "c", "t"]), "7470:%04x" % rnd.choice([self.p, self.q, 2]), rnd.choice(["", "3-4"])),
                                  ("/touch/devices/remove", rnd.choice(ids)), ("/touch/settings/forget",), ("/touch/restart",)]))
        elif op < 0.82:
            self.ask("/touch/device/%s/calibrate" % rnd.choice(ids), rnd.choice([0, 1, 61]))
            self.ask("/touch/identify", rnd.choice([0, 1]))
        elif op < 0.85:
            self.r.sock.sendto(watch.encode_bundle([watch.encode("/touch/device/t/label", self.text(20)), watch.encode("/touch/device/u/rotation", rnd.choice([0, 90]))]),
                               self.r.target)
            self.r.sock.sendto(bytes(rnd.getrandbits(8) for _ in range(rnd.randint(0, 80))), self.r.target)
        elif op < 0.88 and self.screen:
            self.screen.destroy()
            self.screen = None
            self.fingers.clear()
        elif not self.screen:
            self.screen = self.ctx.screen(self.p)
        else:
            slot = rnd.randint(0, 3)
            if slot in self.fingers and rnd.random() < 0.5:
                self.screen.lift(slot)
                del self.fingers[slot]
            else:
                self.fingers[slot] = self.fingers.get(slot, rnd.randint(1, 60000))
                self.screen.touch(slot, self.fingers[slot], rnd.randint(0, 1920), rnd.randint(0, 1080))
            self.screen.frame()

    def settings(self, ids):
        m = self.r.mark()
        self.ask("/touch/status/send")
        self.r.wait("/touch/device/%s/usb_recovery" % ids[-1], since=m)
        time.sleep(0.15)
        out = {a: self.last("/touch/" + a) for a in LISTS}
        for i in ids:
            for name in SETTINGS:
                address = "device/%s/%s" % (i, name)
                # one taken from the screen is only known while there is one, and out of date while that is being closed for a change
                if name != "aspect" or (self.last("/touch/device/%s/connected" % i) == [1] and self.last("/touch/device/%s/state" % i) != ["restarting"]):
                    out[address] = self.last("/touch/" + address)
        return out

    def run(self, steps):
        for _ in range(steps):
            self.step()
        self.ask("/touch/identify", 0)
        ids = [str(i) for i in self.last("/touch/devices")]
        for i in ids:
            self.ask("/touch/device/%s/calibrate" % i, 0)
        time.sleep(self.rnd.choice([0.3, 1.4]))
        before = self.settings(ids)
        check(self.d.stop() == 0, "exit code %s" % self.d.proc.returncode)
        said = self.d.log_text()
        check("internal error" not in said and "CRIT" not in said, "the log: %s" % [x for x in said.split("\n") if "internal error" in x or "CRIT" in x][:2])
        self.ctx.daemons.remove(self.d)
        m = self.r.mark()
        self.d = self.ctx.daemon(self.devices, keep_settings=True, **self.kw)
        self.r.wait("/touch/device/%s/usb_recovery" % ids[-1], since=m, timeout=5)
        time.sleep(0.5)
        after = self.settings(ids)
        changed = {k: (v, after[k]) for k, v in before.items() if k in after and after[k] != v}
        check(not changed, "not the same after a restart: %s" % changed)
        said = self.d.log_text()
        check(not any(w in said for w in ("was refused", "set aside", "cannot be read back")), "the next start refused what was saved: %s" % said[-900:])


@test(slow=True)
def random_commands_touches_and_unplugs_break_nothing_and_survive_a_restart():
    seed = int(os.environ.get("TTO_SEED") or random.randrange(1 << 30))
    rnd = random.Random(seed)
    began, rounds, asked = time.time(), 0, 0
    while time.time() - began < 25:
        rounds += 1
        try:
            with Ctx("random") as c:
                one = Round(rnd, c)
                one.run(rnd.randint(25, 60))
                asked += one.asked
        except Failure as e:
            raise Failure("TTO_SEED=%d, round %d: %s" % (seed, rounds, e)) from e
    MEASURED.append("random commands: %d rounds, %d requests, seed %d" % (rounds, asked, seed))
