#!/usr/bin/env python3
"""The Bluetooth path of the app against the launcher's real helper (tests/bridge.py) and a stand-in module (bt_sim.py of g80-platform)
with the demo dongle behind it: pairing, connecting, a scan, clearing, and what the person is told when something goes wrong. That the
phone app always goes on is the launcher's to prove (its test_btdev.py); here it is only looked at.   python3 tests/test_bt.py <build dir>"""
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

sys.path.insert(0, str(Path(__file__).resolve().parent))
from bridge import SIM, Bridge      # noqa: E402

B = Path(sys.argv[1]).resolve()
HERE = Path(__file__).resolve().parent
OBD = "00197D0A1B2C"


def state(pid):
    return subprocess.run(["ps", "-o", "state=", "-p", str(pid)], capture_output=True, text=True).stdout.strip()[:1]


ALL = []


class Bench:
    def __init__(self, *sc, wait=180, dies=0):       # wait: so many seconds for a phone to go; dies: the ignition goes off so many ms after the first question for the engine speed
        self.d = Path(tempfile.mkdtemp(prefix="dgbt"))
        self.mod = subprocess.Popen([sys.executable, SIM, str(self.d), str(B / "t_elm"), *sc],
                                    env=dict(os.environ, G80_SIM_DIES=str(dies)))
        for _ in range(400):
            if (self.d / "uart").exists():
                break
            time.sleep(0.02)
        self.phone = int((self.d / "uart").read_text().split()[1])
        self.e = subprocess.Popen([str(B / "t_engine"), str(self.d / "data")], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  env=dict(os.environ, G80_DIAG_PHONE_S=str(wait)))
        os.set_blocking(self.e.stdout.fileno(), False)
        self.text, self.pos, self.part = "", 0, ""
        self.br = Bridge(self.d, lambda l: self.say("bt\t" + l))
        ALL.append(self)

    def say(self, t):
        self.e.stdin.write((t + "\n").encode())
        self.e.stdin.flush()

    def wait(self, rx, secs=20):
        end = time.time() + secs
        while time.time() < end:
            self.take()
            m = re.compile(rx, re.M).search(self.text, self.pos)
            if m:
                self.pos = m.end()
                return m
            time.sleep(0.01)
        raise AssertionError(f"no {rx!r} in:\n{self.text[-1500:]}\nlog: {self.log()[-600:]}")

    def take(self):
        self.part += (self.e.stdout.read() or b"").decode()
        while "\n" in self.part:
            l, self.part = self.part.split("\n", 1)
            if l.startswith("bt\t"):
                self.br.line(l[3:])
            else:
                self.text += l + "\n"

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
        m = self.wait(r"^dev\t(\d+)\t" + OBD + r"\t2\t\d+\tOBDII$")
        assert state(self.phone) == "T", "the phone app must be paused while we use the line"
        self.wait(r"^looked\t\d+\t0")
        self.say(f"pair\t{m[1]}\t{OBD}\tOBDII\t{pin}")

    def close(self):
        self.say("release")
        self.wait(r"^released")
        self.e.stdin.close()
        self.e.wait(10)
        self.br.end()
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
    assert b.awake(2), "release must wake the phone app"
    assert "AT&BSCQ=P1,1,32" in b.log(), "our own link must be closed"
    t = (b.d / "data/session_001.txt").read_text()
    assert "Some" not in t and "A4C3F0112233" not in t and "Mazda" not in t, "the trace names other people's devices"
    b.say(f"connect\t{OBD}\tOBDII")         # known now: no pairing, no search
    b.wait(r"^linked\t")
    b.close()


def slow_person():      # looks at the list for a while before picking; the engine idles with the line open
    b = Bench()
    b.say("search")
    b.wait(r"^looked\t\d+\t0")
    time.sleep(8)           # longer than the helper waits for a word of the launcher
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
    b.wait(r"^pin\t0\t" + OBD + r"\tOBDII")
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


def elsewhere():        # the launcher ends it: another screen in front
    b = Bench()
    b.say("search")
    b.wait(r"^searching")
    b.br.say("quit")
    b.wait(r"^lost\tlink")
    b.say("search")
    b.wait(r"^looked\t\d+\t0")
    b.close()


def plugged_in_late():      # nothing, nothing, then it is there: the search goes on by itself, and is picked in the middle of a round
    b = Bench("late")
    b.say("search")
    b.wait(r"^looked\t1\t0")
    assert OBD not in b.text
    b.wait(r"^looked\t2\t0")
    assert OBD not in b.text
    b.wait(r"^dev\t0\t" + OBD)
    b.say(f"pair\t0\t{OBD}\tOBDII\tauto")
    b.wait(r"^linked\t")
    b.close()


def comes_and_goes():       # picked while the running search has not seen it (yet): it is looked for, not given up
    b = Bench("half", "hold")
    b.say("search")
    b.wait(r"^dev\t0\t" + OBD)
    b.wait(r"^looked\t2\t0")
    b.say(f"pair\t0\t{OBD}\tOBDII\tauto")
    b.wait(r"^linked\t")
    b.close()


def logs():                 # a try keeps its log, whatever comes after it
    b = Bench()
    for i in range(3):
        b.say("search")
        b.wait(r"^looked\t1\t0")
        b.say("release")
        b.wait(r"^released")
    b.say("demo")
    b.wait(r"^linked\tDemo")
    f = sorted(p.name for p in (b.d / "data").glob("*.txt"))
    assert f == ["last_demo.txt", "session_001.txt", "session_002.txt", "session_003.txt"], f
    assert "log search: 3 answers" in (b.d / "data/session_001.txt").read_text() or "search: 3 answers" in (b.d / "data/session_001.txt").read_text()
    for i in range(4, 26):
        (b.d / f"data/session_{i:03d}.txt").write_text("x")
    b.say("search")
    b.wait(r"^looked\t1\t0")
    f = sorted(p.name for p in (b.d / "data").glob("session_*"))
    assert f[0] == "session_007.txt" and f[-1] == "session_026.txt" and len(f) == 20, f
    b.close()


def just_started():         # the car has just started: its phone app is not there yet, then the module connects phones by itself. The search waits, and goes on
    b = Bench("boot")
    real, no = b.br.line, [2]

    def line(t):
        if t == "on" and no[0]:
            no[0] -= 1
            b.say("bt\tno phone")
        else:
            real(t)
    b.br.line = line
    b.say("search")
    b.wait(r"^busy\tThe car's Bluetooth is starting")
    b.wait(r"^dev\t0\t" + OBD, 30)
    assert "fail" not in b.text
    assert "bt < &ECA:1004:BDI" in (b.d / "data/session_001.txt").read_text()
    b.close()


def why_not():              # what stands in the way is named, and is in the log
    b = Bench("other", wait=8)               # as on the car on 2026-12-29: a phone is connected, and stays
    b.find()
    b.wait(r"^ask\tTurn off Bluetooth on the phone")
    b.wait(r"^fail\tother\tThe car is still connected to a phone\. .*Bluetooth", 40)
    t = (b.d / "data/session_001.txt").read_text()
    assert "bt pair: P0 is connected" in t and "found OBDII" in t and "&BDIN:I1,5," in t and "Mazda" not in t, t
    assert "PAIRQ" not in b.log()
    b.close()
    b = Bench("mute")
    b.find()
    b.wait(r"^fail\tpair\tThe dongle does not answer\..*nplug it", 40)
    assert "it ended without a word" in (b.d / "data/session_001.txt").read_text()
    assert not re.search(r"^pin", b.text, re.M), "no answer is not a wrong PIN"
    b.close()


def phone_goes():           # the car's phone app runs while the person is asked (it has to see that the phone goes); then all goes on by itself
    b = Bench("other", "leaves=14")
    b.find()
    b.wait(r"^ask\tTurn off Bluetooth on the phone")
    assert b.awake(2), "the phone app stands still while the phone goes"
    b.wait(r"^step\t1\tok", 60)
    b.wait(r"^linked\t")
    assert b.log().count("PAIRQ") == 1
    b.say("release")
    b.wait(r"^released")
    b.close()


def phone_again():          # the dongle is paired, a phone is connected: the same words, the same way on; and a change of mind meanwhile
    b = Bench("other", "leaves=25")
    b.say("search")
    b.wait(r"^looked\t1\t0")
    b.say(f"pair\t0\t{OBD}\tOBDII\tauto")
    b.wait(r"^ask\t")
    b.say("release")
    b.wait(r"^released")
    time.sleep(20)
    b.say("search")
    b.wait(r"^looked\t1\t0")
    b.say(f"pair\t0\t{OBD}\tOBDII\tauto")
    b.wait(r"^linked\t")
    b.close()


def nameless():             # it has not told its name: still in the list, marked as a possible one
    b = Bench("noname")
    b.say("search")
    b.wait(r"^dev\t0\t" + OBD + r"\t1\t7936\tUnknown$")
    b.say(f"pair\t0\t{OBD}\tNo name\tauto")
    b.wait(r"^linked\t")
    b.close()


def changed_mind():     # a new order while it connects or searches
    b = Bench()
    b.say("search")
    b.wait(r"^searching")
    b.say("search")
    b.wait(r"^searching")
    b.wait(r"^looked\t\d+\t0")
    b.say(f"pair\t0\t{OBD}\tOBDII\tauto")
    b.wait(r"^step\t1\trun")
    b.say("release")
    b.wait(r"^released")
    b.say("search")
    b.wait(r"^looked\t\d+\t0")
    b.close()


def checked():              # the car check: only with the ignition on for a while, to the end
    b = Bench()
    b.find()
    b.wait(r"^linked\t")
    b.say("scan")
    b.wait(r"^mod\t11\tok\t0")        # the body computers take other masks only
    b.wait(r"^mod\t12\tok\t0")
    b.wait(r"^scanend\t1")
    b.say("check")
    b.wait(r"^hold\t1[45]$")
    b.wait(r"^chk\t1", 25)
    b.wait(r"^checkend\t1\t", 90)
    assert "== Complete" in (b.d / "data/car_check_001.txt").read_text()
    b.close()


def engine_just_stopped():  # START stops the engine and the ignition: 0 rpm for some seconds, then silence. Nothing may be read
    b = Bench(dies=5000)
    b.find()
    b.wait(r"^linked\t")
    b.say("check")
    b.wait(r"^hold\t")
    b.wait(r"^fail\tcheck", 25)
    assert not (b.d / "data/car_check_001.txt").exists(), "a report of a sleeping car"
    b.close()


def off_in_the_check():     # the ignition goes off later: the report says so
    b = Bench(dies=18000)      # the wait for a lasting ignition is 15 to 16 s
    b.find()
    b.wait(r"^linked\t")
    b.say("check")
    b.wait(r"^chk\t1", 25)
    b.wait(r"^checkend\t0\t", 90)
    t = (b.d / "data/car_check_001.txt").read_text()
    assert "the ignition went off" in t and "Complete" not in t, t[-300:]
    b.close()


def in_a_call():
    b = Bench("incall")
    b.say("search")
    b.wait(r"^fail\tmodule\tA call is on")
    b.close()


def old_launcher():
    b = Bench()
    b.br.line = lambda t: b.say("bt\tno launcher") if t == "on" else None
    b.say("search")
    b.wait(r"^fail\tmodule\tThis needs a newer")
    b.close()


CASES = [checked, engine_just_stopped, off_in_the_check, just_started, why_not, phone_goes, phone_again, nameless, plugged_in_late, comes_and_goes, logs, slow_person, normal, wrong_pin, refusals, second_try, ring, lost, dead, prompt, elsewhere, changed_mind, in_a_call, old_launcher]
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
