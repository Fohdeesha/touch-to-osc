#!/usr/bin/env python3
"""End-to-end tests: the daemon, virtual touchscreens through uinput, a receiver that subscribes like a real one.

usage: tests/e2e/run.py [--quick] [--jobs=N] [--once] [NAME ...]   (as root, on a machine with /dev/uinput)

Several tests run side by side, each in a process and a network namespace of its own: every one has
127.0.0.1:19480-19499 to itself, and a running service is never in the way. Their virtual screens have
USB vendor 7470, never a real screen's id. A test that fails is tried once more with nothing beside it,
since other work on the machine can break a time limit; --once leaves that out. --quick skips the tests
that wait more than 10 s. NAME picks the tests with that in their name. TTO_BUILD is the build directory,
TTO_E2E_DIR where each test keeps its logs (the folder e2e in the build directory by default).
"""

import collections
import ctypes
import fcntl
import importlib
import io
import json
import os
import shutil
import signal
import socket
import struct
import subprocess
import sys
import threading
import time
import traceback

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.dont_write_bytecode = True
import harness  # noqa: E402

DEFAULT_JOBS = min(7, os.cpu_count() or 1)
LONGEST = 400


def load():
    for name in sorted(os.listdir(HERE)):
        if name.startswith("test_") and name.endswith(".py"):
            importlib.import_module(name[:-3])
    names = [t.__name__ for t in harness.TESTS]
    twice = sorted(n for n, count in collections.Counter(names).items() if count > 1)
    if twice:
        raise SystemExit("two tests with the same name: %s" % ", ".join(twice))
    return harness.TESTS


def own_network():
    """A network namespace with nothing but a loopback, for this process and all it starts."""
    libc = ctypes.CDLL(None, use_errno=True)
    if libc.unshare(0x40000000) != 0:
        raise OSError(ctypes.get_errno(), "a network namespace: " + os.strerror(ctypes.get_errno()))
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        flags = struct.unpack("16sh", fcntl.ioctl(s, 0x8913, struct.pack("16sh", b"lo", 0)))[1]
        fcntl.ioctl(s, 0x8914, struct.pack("16sh", b"lo", flags | 1))


def run_one(name):
    """One test in this process; the result goes out as one line of JSON."""
    out, sys.stdout = sys.stdout, io.StringIO()
    problem = None
    try:
        own_network()
        next(t for t in load() if t.__name__ == name)()
    except harness.Failure as e:
        problem = str(e)
    except BaseException:  # noqa: BLE001
        problem = traceback.format_exc()
    out.write(json.dumps({"problem": problem, "said": sys.stdout.getvalue(), "measured": harness.MEASURED}) + "\n")
    out.flush()
    # daemon threads of a failed test may still hold sockets and locks: nothing is left to tidy up
    os._exit(0)


class Runner:
    def __init__(self, folder):
        self.folder = folder
        self.lock = threading.Lock()
        self.running = set()
        self.measured = []

    def start(self, name):
        logs = os.path.join(self.folder, name)
        shutil.rmtree(logs, ignore_errors=True)
        os.makedirs(logs)
        proc = subprocess.Popen([sys.executable, os.path.abspath(__file__), "--one", name], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                universal_newlines=True, env=dict(os.environ, TTO_E2E_DIR=logs), start_new_session=True)
        with self.lock:
            self.running.add(proc)
        return proc

    def run(self, name):
        began = time.time()
        proc = self.start(name)
        try:
            text, _ = proc.communicate(timeout=LONGEST)
        except subprocess.TimeoutExpired:
            self.end(proc)
            return "still running after %d s" % LONGEST, time.time() - began
        with self.lock:
            self.running.discard(proc)
        try:
            result = json.loads(text.strip().split("\n")[-1])
        except ValueError:
            return "ended without a result: %s" % text[-3000:], time.time() - began
        with self.lock:
            self.measured += result["measured"]
        problem = result["problem"]
        if problem and result["said"].strip():
            problem += "\n" + result["said"].rstrip()
        return problem, time.time() - began

    def end(self, proc):
        with self.lock:
            self.running.discard(proc)
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        proc.communicate()

    def side_by_side(self, tests, jobs, report):
        """Runs the tests, `jobs` at a time, the ones that take longest first."""
        waiting = collections.deque(sorted(tests, key=lambda t: not t.slow))
        errors = []

        def work():
            while not errors:
                with self.lock:
                    if not waiting:
                        return
                    t = waiting.popleft()
                try:
                    report(t, *self.run(t.__name__))
                except BaseException as e:  # noqa: BLE001
                    errors.append(e)

        threads = [threading.Thread(target=work, daemon=True) for _ in range(max(1, min(jobs, len(tests))))]
        for t in threads:
            t.start()
        for t in threads:
            while t.is_alive():
                t.join(0.5)
        if errors:
            raise errors[0]


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    options = [a for a in sys.argv[1:] if a.startswith("--")]
    if options == ["--one"] and len(args) == 1:
        run_one(args[0])
    jobs = DEFAULT_JOBS
    for o in options:
        if o.startswith("--jobs=") and o[7:].isdigit() and int(o[7:]) > 0:
            jobs = int(o[7:])
        elif o not in ("--quick", "--once"):
            print("unknown option %s (--quick, --jobs=N, --once, and test names)" % o)
            return 2
    if os.geteuid() != 0:
        print("run as root (uinput, the input devices and the network namespaces need it)")
        return 2
    tests = [t for t in load() if (not args or any(a in t.__name__ for a in args)) and not ("--quick" in options and t.slow)]
    if not tests:
        print("no test matches %s" % " ".join(args))
        return 2
    runner = Runner(harness.RUN_DIR)
    failed, again = [], []
    screen = threading.Lock()

    def report(t, problem, took, second=False):
        with screen:
            if problem is None:
                print("ok    %s (%.1f s)%s" % (t.__name__, took, ", alone, after it failed beside others" if second else ""), flush=True)
                return
            last = second or "--once" in options
            print("%s  %s (%.1f s): %s" % ("FAIL" if last else "again", t.__name__, took, problem), flush=True)
            (failed if last else again).append(t)

    began = time.time()
    try:
        together = [t for t in tests if not t.alone]
        if together:
            runner.side_by_side(together, jobs, report)
        runner.side_by_side([t for t in tests if t.alone], 1, report)
        second = list(again)
        runner.side_by_side(second, 1, lambda t, problem, took: report(t, problem, took, True))
    except KeyboardInterrupt:
        for proc in list(runner.running):
            runner.end(proc)
        print("interrupted")
        return 130
    for m in runner.measured:
        print("measured: " + m)
    passed_later = [t.__name__ for t in again if t not in failed]
    print("%d of %d passed in %.0f s%s" % (len(tests) - len(failed), len(tests), time.time() - began,
                                           ", %d of them only alone: %s" % (len(passed_later), ", ".join(passed_later)) if passed_later else ""))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
