#!/usr/bin/env python3
"""Regression test of script parts (mmcode devices) through the --serve protocol.

    python3 tests/test_devices.py      (run from the attiny85-emu folder; also part of `make test`)
"""
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
proc = subprocess.Popen([str(ROOT / "build" / "attiny85"), "--serve"], stdin=subprocess.PIPE,
                        stdout=subprocess.PIPE, text=True, bufsize=1, cwd=ROOT)
failures = 0


def cmd(line):
    proc.stdin.write(line + "\n")
    proc.stdin.flush()
    return json.loads(proc.stdout.readline())


def dev_set(dev_id, n, src):
    body = "\n".join("|" + line for line in src.strip("\n").split("\n"))
    return cmd(f"dev_set {dev_id} {n}\n{body}\n.end")


def device(state, dev_id):
    return next(d for d in state["devices"] if d["id"] == dev_id)


def check(name, ok, detail=""):
    global failures
    print(f"{'ok  ' if ok else 'FAIL'} {name}{'  (' + detail + ')' if detail else ''}")
    failures += not ok


# 1) a script blinks P0: 100 ms high, 100 ms low -> 50 % duty over 1 s
cmd("load examples/build/blink.elf")
check("dev_set compiles", dev_set("X1", 2, """
res P0 0
tag loop
  mov [P0] $1
  mov [arg0] $100
  cll wait_ms
  mov [P0] $0
  mov [arg0] $100
  cll wait_ms
  jmp loop
""")["ok"])
cmd("run_us 50000")
st = cmd("run_us 1000000")
duty = device(st, "X1")["pins"][0]["hi"]
check("script blink duty is 50 %", abs(duty - 0.5) < 0.01, f"{duty:.3f}")
cmd("dev_del X1")

# 2) a script output wired to PB3 presses the button_toggle firmware's button 5 times
cmd("load examples/build/button_toggle.elf")
dev_set("X2", 1, """
res P0 0
res n 100
tag loop
  mov [arg0] $50
  cll wait_ms
  mov [P0] $0
  mov [arg0] $20
  cll wait_ms
  mov [P0] $-1
  add [n] $1
  cmp [n] $5
  jl loop
mov [arg0] [n]
cll print
""")
cmd("links 0 0 0 1 0 0")
cmd("dev_links X2 1")
st = cmd("run_us 600000")
presses = next(v for v in st["vars"] if v["name"] == "presses")["bytes"][0]
check("firmware sees 5 presses from the script (pin-change interrupt)", presses == 5, f"presses={presses}")
check("script finished and printed", device(st, "X2")["status"] == "stopped" and device(st, "X2")["console"] == "5\n")
cmd("dev_del X2")

# 3) wait_change wakes on the chip output (blink toggles PB0 every 500 ms)
cmd("load examples/build/blink.elf")
cmd("links 1 0 0 0 0 0")
dev_set("W1", 1, """
tag loop
  cll time_ms
  cll print
  mov [arg0] $0
  cll wait_change
  jmp loop
""")
cmd("dev_links W1 1")
t0 = cmd("state")["time_us"] / 1000
st = cmd("run_us 1600000")
times = [int(x) - int(t0) for x in device(st, "W1")["console"].split()]
check("wait_change follows the chip's 500 ms edges", times[-3:] == [500, 1000, 1500], str(times))
cmd("dev_del W1")
cmd("links 0 0 0 0 0 0")

# 4) compile errors come back with their line; the old program keeps running
dev_set("E1", 1, "res P0 0\ntag l\n  mov [arg0] $10\n  cll wait_ms\n  jmp l")
r = dev_set("E1", 1, "res P0 0\nmov [P0] [nope]")
check("compile error reported with line", not r["ok"] and "line: 2" in r["error"], r.get("error", ""))
check("previous program still runs", device(cmd("run_us 1000"), "E1")["status"] == "running")
cmd("dev_del E1")

# 5) a loop without waits is throttled and doesn't stall the simulation
dev_set("B1", 1, "res P0 0\ntag spin\n  add [P0] $0\n  jmp spin")
t0 = cmd("state")["time_us"]
st = cmd("run_us 100000")
check("busy script throttled, time advances", st["time_us"] - t0 >= 99999 and device(st, "B1")["status"] == "busy")

proc.stdin.close()
proc.wait(timeout=5)
print(f"devices: {failures} failure(s)")
sys.exit(1 if failures else 0)
