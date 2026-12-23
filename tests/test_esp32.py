#!/usr/bin/env python3
"""ESP32 lab test: boots examples/esp32/esp32_demo.bin in QEMU through the web server.

    python3 tests/test_esp32.py      (run from the attiny85-emu folder; also part of `make test`)

Skipped (exit 0) when no ESP32 QEMU is found. GPIO checks need the patched QEMU
(tools/build_qemu_esp32.sh); with stock QEMU only the serial checks run.
"""
import json
import socket
import subprocess
import sys
import time
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "server"))
from esp32_lab import find_qemu  # noqa: E402

qemu = find_qemu()
if not qemu:
    print("skipped: no ESP32 QEMU (run tools/build_qemu_esp32.sh)")
    sys.exit(0)

with socket.socket() as s:
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
base = f"http://127.0.0.1:{port}"
(ROOT / "build").mkdir(exist_ok=True)
server = subprocess.Popen([sys.executable, str(ROOT / "server" / "attiny85_server.py"), "--board", "esp32",
                           "--port", str(port), "--circuit", str(ROOT / "build" / "test-circuit.json")],
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
failures = 0


def get(path):
    with urllib.request.urlopen(base + path, timeout=5) as r:
        return json.loads(r.read())


def post(path, body):
    req = urllib.request.Request(base + path, data=json.dumps(body).encode(),
                                 headers={"X-Lab": "1", "Content-Type": "application/json"})
    with urllib.request.urlopen(req, timeout=10) as r:
        return json.loads(r.read())


def check(name, ok, detail=""):
    global failures
    print(f"{'ok  ' if ok else 'FAIL'} {name}{'  (' + detail + ')' if detail else ''}")
    failures += not ok


def uart_wait(text, timeout=8.0, count=1):
    t0 = time.time()
    while time.time() - t0 < timeout:
        out = get("/api/uart?since=-1")["text"]
        if out.count(text) >= count:
            return True, out
        time.sleep(0.1)
    return False, out


def pin(state, g):
    return state["sim"]["devices"][0]["pins"][g]


try:
    for _ in range(100):
        try:
            lab = get("/api/lab")
            break
        except OSError:
            time.sleep(0.1)
    check("server starts in the ESP32 lab", lab["board"] == "esp32", lab.get("qemu", ""))
    ok, out = uart_wait("esKema ESP32 demo ready")
    check("firmware boots (serial)", ok, out.strip().splitlines()[-1] if out.strip() else "no output")
    post("/api/uart", {"text": "z"})
    ok, _ = uart_wait("echo: z")
    check("serial input reaches the firmware", ok)

    st = get("/api/state")
    if not st["sim"]["gpio"]:
        print("note: stock QEMU (no GPIO model): GPIO checks skipped")
    else:
        seen = set()
        t0 = time.time()
        while time.time() - t0 < 2.5:
            p = pin(get("/api/state"), 2)
            if p:
                seen.add(p["out"])
            time.sleep(0.05)
        check("IO2 blinks", seen == {0, 1}, f"levels seen {sorted(seen)}")
        check("IO4 pull-up: not pressed at boot", "button pressed" not in get("/api/uart?since=-1")["text"])
        dev = st["sim"]["devices"][0]["id"]
        post("/api/devpin", {"id": dev, "pin": 4, "drive": "low"})
        ok, _ = uart_wait("button pressed (1)", 3)
        time.sleep(0.2)
        p5 = pin(get("/api/state"), 5)
        check("button on IO4 -> firmware sees it, IO5 high", ok and p5 and p5["out"] == 1)
        post("/api/devpin", {"id": dev, "pin": 4, "drive": "float"})
        time.sleep(0.3)
        p5 = pin(get("/api/state"), 5)
        check("released -> IO5 low", p5 and p5["out"] == 0)
        boots = get("/api/uart?since=-1")["text"].count("esKema ESP32 demo ready")
        post("/api/devpin", {"id": dev, "pin": 40, "drive": "low"})     # EN low: held in reset
        time.sleep(0.2)
        check("EN low holds reset", get("/api/state")["sim"]["devices"][0]["status"] == "reset")
        post("/api/devpin", {"id": dev, "pin": 40, "drive": "float"})
        ok, _ = uart_wait("esKema ESP32 demo ready", count=boots + 1)
        check("EN released -> boots again", ok and get("/api/state")["sim"]["devices"][0]["status"] == "running")

    r = post("/api/lab", {"board": "attiny85"})
    check("switch to the ATtiny85 lab", r["ok"] and get("/api/state")["board"] == "attiny85")
    r = post("/api/lab", {"board": "esp32"})
    ok, _ = uart_wait("esKema ESP32 demo ready")
    check("and back to the ESP32 lab", r["ok"] and ok)
finally:
    server.terminate()
    server.wait(timeout=10)
    for f in ("test-circuit.json", "test-circuit-esp32.json"):
        (ROOT / "build" / f).unlink(missing_ok=True)

print(f"{'all' if not failures else failures} ESP32 checks {'passed' if not failures else 'FAILED'}")
sys.exit(1 if failures else 0)
