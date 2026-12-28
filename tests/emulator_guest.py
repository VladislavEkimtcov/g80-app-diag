#!/usr/bin/env python
"""In the emulator (Python 2, as meego): the engine on /dev/ttyPCH0, where tests/fake_module.py ("unit", started by emulator_e2e.sh
early in the boot) plays the Bluetooth module and the unit's REAL phone app is the other reader; then with a stand-in phone app that sits in a blocking read, which must not take a byte while it is paused.
Prints PASS/FAIL lines, then RESULT.   emulator_guest.py [seconds to stay connected]"""
import os
import re
import signal
import subprocess
import sys
import tempfile
import time

H = os.path.dirname(os.path.abspath(__file__))
OBD = "00197D0A1B2C"
BAD = [0]


def say(t):
    sys.stdout.write(t + "\n")
    sys.stdout.flush()


def check(what, ok, more=""):
    say("  %s %s %s" % ("PASS" if ok else "FAIL", what, "" if ok else more))
    BAD[0] += not ok


def stat(path):
    return open(path).read().rsplit(")", 1)[1].split()


def state(pid):
    try:
        return stat("/proc/%d/stat" % pid)[0]
    except IOError:
        return "gone"


def threads(pid):
    return set(stat("/proc/%d/task/%s/stat" % (pid, t))[0] for t in os.listdir("/proc/%d/task" % pid))


def lives(what, start):     # the phone app runs, and it is the process it was
    time.sleep(0.3)
    a = state(real)
    time.sleep(8)
    now = open("/proc/%d/stat" % real).read().rsplit(")", 1)[1].split()[19] if os.path.exists("/proc/%d" % real) else "gone"
    t = threads(real) if now != "gone" else set()
    check(what, a in "SRD" and now == start and not t & set("Tt"), "%s, then %s %s" % (a, "the same process" if now == start else "restarted", t))


def guardian():
    for p in os.listdir("/proc"):
        try:
            if p.isdigit() and stat("/proc/%s/stat" % p)[1] == "1" and "t_engine" in open("/proc/%s/cmdline" % p).read():
                return int(p)
        except IOError:
            pass


def children(pid):
    r = []
    for p in os.listdir("/proc"):
        try:
            if p.isdigit() and stat("/proc/%s/stat" % p)[1] == str(pid):
                r.append(int(p))
        except IOError:
            pass
    return r


MOD = "/tmp/fakebt"     # the module of the unit


def log():
    return open(MOD + "/log").read()


class Bench(object):
    def __init__(self, phone, *sc):
        self.d = tempfile.mkdtemp()
        self.phone, self.m = phone, None
        env = dict(os.environ)
        if not phone:
            self.m = subprocess.Popen([sys.executable, H + "/fake_module.py", self.d, H + "/t_elm"] + list(sc))
            while not os.path.exists(self.d + "/uart"):
                time.sleep(0.05)
            env["G80_DIAG_UART"], own = open(self.d + "/uart").read().split()
            env["G80_DIAG_PHONE_PID"] = own
            self.phone = int(own)
        self.out = open(self.d + "/events", "w")
        self.e = subprocess.Popen([H + "/t_engine", self.d], stdin=subprocess.PIPE, stdout=self.out, env=env)
        self.pos = 0

    def say(self, t):
        self.e.stdin.write(t + "\n")
        self.e.stdin.flush()

    def wait(self, rx, secs=40):
        end = time.time() + secs
        while time.time() < end:
            t = open(self.d + "/events").read()
            m = re.compile(rx, re.M).search(t, self.pos)
            if m:
                self.pos = m.end()
                return m
            time.sleep(0.05)
        check("event " + rx, False, open(self.d + "/events").read()[-600:])
        self.end()
        say("RESULT %d failed" % BAD[0])
        sys.exit(1)

    def pair(self):
        self.say("search")
        self.wait(r"^devend\t1")
        t = threads(self.phone)
        check("every thread of the phone app is stopped", t <= set("Tt"), str(t))
        self.say("pair\t1\t%s\tOBDII\tauto" % OBD)
        self.wait(r"^linked\t.*\t1$")

    def again(self):        # the dongle is known now
        self.say("connect\t%s\tOBDII" % OBD)
        self.wait(r"^linked\t.*\t1$")
        t = threads(self.phone)
        check("every thread of the phone app is stopped", t <= set("Tt"), str(t))

    def end(self):
        if self.e.poll() is None:
            self.e.stdin.close()
            self.e.wait()
        if not self.m:
            return
        self.m.send_signal(signal.SIGTERM)
        self.m.wait()


real = int(subprocess.Popen(["pidof", "AppBtPhone"], stdout=subprocess.PIPE).communicate()[0].split()[0])
say("== the unit's own phone app, pid %d, uid %d; we are uid %d" % (real, os.stat("/proc/%d" % real).st_uid, os.getuid()))
START = open("/proc/%d/stat" % real).read().rsplit(")", 1)[1].split()[19]
STARTS = log().count("ECNRVER=1?")
say("       it told the module: " + " ".join(log().split("\n")[:12]))
b = Bench(real)
t0 = time.time()
b.pair()
say("       found, paired and connected in %.1f s" % (time.time() - t0))
t0 = time.time()
b.say("scan")
b.wait(r"^dtc\t9\tU0121-87")
b.wait(r"^scanend\t1", 90)
say("       a scan of 17 modules in %.1f s" % (time.time() - t0))
hold = int(sys.argv[1]) if len(sys.argv) > 1 else 45      # paused as long as a real session: does anything else on the unit suffer?
b.say("live\t0")
time.sleep(hold)
check("still paused after %d s more" % hold, state(real) in "Tt")
b.say("release")
b.wait(r"^released")
lives("released: the phone app goes on as if nothing had been", START)
check("it did not start again", log().count("ECNRVER=1?") == STARTS)
check("no other link was touched", "!!" not in log())
b.end()

say("== the app is killed while connected")
b = Bench(real)
b.again()
b.e.kill()
lives("the phone app goes on", START)
b.end()

say("== the engine is killed")
b = Bench(real)
b.again()
os.kill(children(b.e.pid)[0], signal.SIGKILL)
lives("the phone app goes on", START)
b.end()

say("== the guardian is killed: the phone app may start again, but it must not stay stopped")
b = Bench(real)
b.again()
os.kill(guardian(), signal.SIGKILL)
b.wait(r"^lost\tlink")
time.sleep(12)
now = subprocess.Popen(["pidof", "AppBtPhone"], stdout=subprocess.PIPE).communicate()[0].split()
check("a phone app runs", len(now) == 1 and state(int(now[0])) in "SRD", str(now))
say("       %s" % ("the same" if now and int(now[0]) == real else "a new one"))
b.end()

say("== a phone app that sits in a blocking read")
b = Bench(0, "blockread")
time.sleep(0.5)
b.pair()
b.say("scan\t0")
b.wait(r"^scanend\t1")
s = b.d + "/stolen"
check("it took nothing while it was paused", not os.path.exists(s) or not os.path.getsize(s), os.path.exists(s) and repr(open(s).read()[:80]))
b.end()
say("RESULT %d failed" % BAD[0])
