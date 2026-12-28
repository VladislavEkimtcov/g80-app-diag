#!/usr/bin/env python3
"""The Bluetooth path against tests/fake_module.py: pairing, connecting, a scan, clearing, and above all that the phone app is
never left paused and loses nothing. The cases run at the same time.   python3 tests/test_bt.py <build dir>"""
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

B = Path(sys.argv[1]).resolve()
HERE = Path(__file__).resolve().parent
OBD = "00197D0A1B2C"


def state(pid):
    return subprocess.run(["ps", "-o", "state=", "-p", str(pid)], capture_output=True, text=True).stdout.strip()[:1]


ALL = []


class Bench:
    def __init__(self, *sc):
        self.d = Path(tempfile.mkdtemp(prefix="dgbt"))
        self.mod = subprocess.Popen([sys.executable, str(HERE / "fake_module.py"), str(self.d), str(B / "t_elm"), *sc])
        for _ in range(400):
            if (self.d / "uart").exists():
                break
            time.sleep(0.02)
        self.uart, p = (self.d / "uart").read_text().split()
        self.phone = int(p)
        env = dict(os.environ, G80_DIAG_UART=self.uart, G80_DIAG_PHONE_PID=p)
        self.e = subprocess.Popen([str(B / "t_engine"), str(self.d / "data")], stdin=subprocess.PIPE, stdout=subprocess.PIPE, env=env)
        os.set_blocking(self.e.stdout.fileno(), False)
        self.text, self.pos = "", 0
        ALL.append(self)

    def say(self, t):
        self.e.stdin.write((t + "\n").encode())
        self.e.stdin.flush()

    def wait(self, rx, secs=20):
        end = time.time() + secs
        while time.time() < end:
            try:
                self.text += (self.e.stdout.read() or b"").decode()
            except OSError:
                pass
            m = re.compile(rx, re.M).search(self.text, self.pos)
            if m:
                self.pos = m.end()
                return m
            time.sleep(0.01)
        raise AssertionError(f"no {rx!r} in:\n{self.text[-1500:]}\nlog: {self.log()[-600:]}")

    def awake(self, secs=3):
        end = time.time() + secs
        while time.time() < end:
            if state(self.phone) in ("S", "R", "I"):
                return True
            time.sleep(0.02)
        return False

    def log(self):
        return (self.d / "log").read_text()

    def stolen(self):
        p = self.d / "stolen"
        return p.read_bytes() if p.exists() else b""

    def find(self, pin="auto"):
        self.say("search")
        m = self.wait(r"^dev\t(\d+)\t" + OBD + r"\t1\t\d+\tOBDII$")
        assert state(self.phone) == "T", "the phone app must be paused while we use the line"
        self.wait(r"^devend\t1")
        self.say(f"pair\t{m[1]}\t{OBD}\tOBDII\t{pin}")

    def close(self):
        self.e.stdin.close()
        self.e.wait(10)
        assert self.awake(), "the phone app was left paused"
        assert "!!" not in self.log(), "another device's link was touched"
        self.mod.send_signal(signal.SIGTERM)
        self.mod.wait(10)
        shutil.rmtree(self.d)


def normal():
    b = Bench()
    b.find()
    b.wait(r"^linked\tOBDII\t" + OBD + r"\t12.4\t|^linked\tOBDII\t" + OBD + r"\tELM327[^\t]*\t12.4\t1$")
    b.say("scan")
    b.wait(r"^dtc\t0\tP0128")
    b.wait(r"^dtc\t2\tC0034")
    b.wait(r"^dtc\t9\tU0121-87")
    b.wait(r"^scanend\t1")
    b.say("live\t4")
    b.wait(r"^v\t\d+\t\d")
    b.wait(r"^round\t2")
    b.say("clear\tall")
    b.wait(r"^clr\t0\t1")
    b.wait(r"^scanend\t1")
    assert not b.stolen(), f"the phone app read during the session: {b.stolen()[:80]}"
    b.say("release")
    b.wait(r"^released")
    assert b.awake(0.5), "release must wake the phone app"
    assert "AT&BSCQ=P1,1,32" in b.log(), "our own link must be closed"
    t = (b.d / "data/last_session.txt").read_text()
    assert "Some" not in t and "A4C3F0112233" not in t and "Mazda" not in t, "the trace names other people's devices"
    b.say(f"connect\t{OBD}\tOBDII")         # known now: no pairing, no search
    b.wait(r"^linked\t")
    b.close()


def slow_person():      # looks at the list for a while before picking; the engine idles with the line open
    b = Bench()
    b.say("search")
    b.wait(r"^devend\t1")
    time.sleep(23)          # longer than the guardian's patience
    assert state(b.phone) == "T"
    b.say(f"pair\t1\t{OBD}\tOBDII\tauto")
    b.wait(r"^linked\t")
    time.sleep(2)
    b.say("scan\t0")
    b.wait(r"^dtc\t0\tP0128")
    b.wait(r"^scanend\t1")
    b.close()


def wrong_pin():
    b = Bench("pin")
    b.find()
    b.wait(r"^pin\t1\t" + OBD + r"\tOBDII")
    b.say(f"pair\t1\t{OBD}\tOBDII\t9876")
    b.wait(r"^linked\t")
    assert b.log().count("PAIRQ") == 3
    b.say(f"forget\t{OBD}")
    b.wait(r"^forgot")
    assert "AT&DPA=P1" in b.log() and "AT&DPA=P0" not in b.log()
    b.close()


def refusals():
    for sc, rx in (("full", r"^fail\tfull"), ("noserial", r"^fail\tnoserial")):
        b = Bench(sc)
        b.find()
        b.wait(rx)
        assert b.awake(1)
        b.close()


def second_try():
    b = Bench("busy", "old")
    b.find()
    b.wait(r"^linked\t.*\t1$")
    b.say("scan")
    b.wait(r"^dtc\t9\tU0121-87")
    b.wait(r"^scanend\t1")
    b.close()


def ring():
    b = Bench("call")
    b.find()
    b.wait(r"^linked\t")
    b.say("live\t0")
    b.wait(r"^lost\tcall")
    assert b.awake(1), "a call must wake the phone app at once"
    b.close()


def lost():
    b = Bench("drop")
    b.find()
    b.wait(r"^linked\t")
    b.say("live\t0")
    b.wait(r"^lost\tlink")
    assert b.awake(1)
    b.close()


def dead():
    b = Bench("dead")
    b.say("search")
    b.wait(r"^fail\tmodule")
    assert b.awake(1)
    b.close()


def prompt():
    b = Bench("prompt")
    b.find()
    b.wait(r"^code\t123456")
    b.wait(r"^linked\t")
    assert "PAIRP=" not in b.log(), "another device's PIN question was answered"
    b.close()


def killed():       # the launcher kills the app: the engine still says goodbye
    b = Bench()
    b.find()
    b.wait(r"^linked\t")
    b.say("live\t0")
    b.wait(r"^round")
    b.e.kill()
    b.e.wait()
    assert b.awake(2), "the app was killed: the phone app must wake"
    time.sleep(0.6)
    assert "AT&BSCQ=P1,1,32" in b.log()
    b.e = subprocess.Popen(["cat"], stdin=subprocess.PIPE, stdout=subprocess.DEVNULL)
    b.close()


def engine_killed():        # the worst case: the engine itself dies; the guardian wakes the phone app
    b = Bench()
    b.find()
    b.wait(r"^linked\t")
    kids = subprocess.run(["pgrep", "-P", str(b.e.pid)], capture_output=True, text=True).stdout.split()
    assert len(kids) == 1
    os.kill(int(kids[0]), signal.SIGKILL)
    assert b.awake(2), "the engine died: the guardian must wake the phone app"
    assert b.e.wait(5) == 3
    b.e = subprocess.Popen(["cat"], stdin=subprocess.PIPE, stdout=subprocess.DEVNULL)
    b.close()


def engine_hung():          # stopped, not dead: 20 s of silence, then the guardian ends it
    b = Bench()
    b.find()
    b.wait(r"^linked\t")
    kid = int(subprocess.run(["pgrep", "-P", str(b.e.pid)], capture_output=True, text=True).stdout)
    os.kill(kid, signal.SIGSTOP)
    assert b.awake(24), "the engine hangs: the guardian must wake the phone app"
    assert b.e.wait(5) == 3
    b.e = subprocess.Popen(["cat"], stdin=subprocess.PIPE, stdout=subprocess.DEVNULL)
    b.close()


CASES = [engine_hung, normal, slow_person, wrong_pin, refusals, second_try, ring, lost, dead, prompt, killed, engine_killed]
with ThreadPoolExecutor(7) as ex:
    def one(f):
        t = time.time()
        try:
            f()
            return f.__name__, None, time.time() - t
        except Exception as e:      # noqa: BLE001
            return f.__name__, f"{type(e).__name__}: {e}", time.time() - t
    res = list(ex.map(one, CASES))
for b in ALL:                   # what a failed case left running
    for p in (b.e, b.mod):
        if p.poll() is None:
            p.terminate()
            p.wait(10)
for n, e, t in res:
    print(f"{'FAIL' if e else 'ok  '} {n} ({t:.1f} s)" + (f"\n     {e}" if e else ""))
sys.exit(any(e for _, e, _ in res))
