#!/usr/bin/env python3
"""HTTP interface for the ATtiny85 emulator.

Starts the C++ emulator (`attiny85 --serve`) as a child process, runs it in
real time (or faster/slower) and serves a web page with a schematic editor:
wire LEDs, buttons, switches and potentiometers to the pins and watch the CPU.

    python3 server/attiny85_server.py [--port 8085] [--program examples/build/blink.elf] [--open]

With a PlatformIO project (--project, or detected from --program
.../.pio/build/<env>/firmware.elf) the page gets a Build button that runs
`pio run` and reloads the new firmware. The circuit is saved to a JSON file
(attiny85-lab.json in the project) so the layout survives rebuilds and
restarts.

Only the Python standard library is used.
"""

from __future__ import annotations

import argparse
import importlib.util
import json
import mimetypes
import os
import re
import shlex
import shutil
import subprocess
import sys
import threading
import time
import webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
WEB = HERE / "web"
DEFAULT_EMU = ROOT / "build" / "attiny85"
EXAMPLES = ROOT / "examples" / "build"
UPLOADS = HERE / "uploads"
PROGRAM_EXT = (".elf", ".hex", ".bin")
SAFE_NAME = re.compile(r"^[A-Za-z0-9_.-]{1,64}$")
DEV_ID = re.compile(r"^[A-Za-z0-9_]{1,16}$")
EXTRA_PROGRAMS: dict[str, Path] = {}   # --program files from outside examples/ (e.g. PlatformIO)
ANSI = re.compile(r"\x1b\[[0-9;]*[A-Za-z]")
CSRF_HEADER = "X-Lab"                  # every POST must carry it (blocks cross-site requests)


class CircuitStore:
    """The page's schematic, kept in memory and saved to a JSON file."""

    def __init__(self, path: Path | None):
        self.path = path
        self.data: dict | None = None
        if path and path.is_file():
            try:
                self.data = json.loads(path.read_text())
            except (OSError, ValueError) as e:
                print(f"ignoring unreadable circuit file {path}: {e}", file=sys.stderr)

    def save(self, circuit: dict | None) -> None:
        self.data = circuit
        if not self.path:
            return
        try:
            if circuit is None:
                self.path.unlink(missing_ok=True)
                return
            tmp = self.path.with_name(self.path.name + ".tmp")
            tmp.write_text(json.dumps(circuit, indent=1))
            os.replace(tmp, self.path)              # atomic: never a half-written file
        except OSError as e:
            print(f"could not save the circuit to {self.path}: {e}", file=sys.stderr)


def find_pio(explicit: str | None) -> list[str] | None:
    """Command that runs PlatformIO, or None if it isn't installed."""
    if explicit:
        return shlex.split(explicit)
    for name in ("pio", "platformio"):
        if path := shutil.which(name):
            return [path]
    penv = Path.home() / ".platformio" / "penv" / ("Scripts" if os.name == "nt" else "bin")
    for name in ("pio", "pio.exe", "platformio", "platformio.exe"):
        if (penv / name).is_file():
            return [str(penv / name)]
    if importlib.util.find_spec("platformio"):
        return [sys.executable, "-m", "platformio"]
    return None


def detect_project(program: Path) -> tuple[Path | None, str | None]:
    """.../<project>/.pio/build/<env>/firmware.elf -> (project dir, env)."""
    p = program.resolve()
    if len(p.parents) > 3 and p.parents[1].name == "build" and p.parents[2].name == ".pio":
        project = p.parents[3]
        if (project / "platformio.ini").is_file():
            return project, p.parent.name
    return None, None


class Builder:
    """Runs `pio run` for a PlatformIO project (the page's Build button)."""

    def __init__(self, project: Path | None, env: str | None, pio: list[str] | None):
        self.project, self.env, self.pio = project, env, pio
        self.state = "idle"          # idle | running | ok | error
        self.log = ""
        self.seq = 0
        self.started = self.finished = 0.0
        self.lock = threading.Lock()

    @property
    def available(self) -> bool:
        return self.project is not None and self.pio is not None

    def command(self) -> list[str]:
        cmd = [*(self.pio or ["pio"]), "run", "-d", str(self.project)]
        return cmd + (["-e", self.env] if self.env else [])

    def start(self, on_success) -> dict:
        with self.lock:
            if self.project is None:
                return {"ok": False, "error": "no PlatformIO project: start the lab with --project DIR or `pio run -t lab`"}
            if self.pio is None:
                return {"ok": False, "error": "PlatformIO (pio) not found: install it or pass --pio"}
            if self.state == "running":
                return {"ok": False, "error": "a build is already running"}
            self.state = "running"
            self.seq += 1
            self.started = time.time()
            self.log = "$ " + " ".join(shlex.quote(a) for a in self.command()) + "\n"
        threading.Thread(target=self._run, args=(on_success,), daemon=True).start()
        return {"ok": True, "seq": self.seq}

    def _run(self, on_success) -> None:
        rc = -1
        try:
            env = {**os.environ, "PLATFORMIO_NO_ANSI": "true"}
            proc = subprocess.Popen(self.command(), cwd=self.project, stdout=subprocess.PIPE,
                                    stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
                                    text=True, errors="replace", env=env)
            assert proc.stdout
            for line in proc.stdout:
                with self.lock:
                    self.log = (self.log + ANSI.sub("", line))[-200_000:]
            rc = proc.wait()
        except OSError as e:
            with self.lock:
                self.log += f"\ncould not run PlatformIO: {e}\n"
        ok = rc == 0
        if ok:
            r = on_success()
            if not r.get("ok"):
                ok = False
                with self.lock:
                    self.log += f"\nbuild succeeded but the firmware could not be loaded: {r.get('error')}\n"
        with self.lock:
            self.state = "ok" if ok else "error"
            self.finished = time.time()

    def summary(self) -> dict:
        with self.lock:
            end = self.finished if self.state in ("ok", "error") else time.time()
            return {
                "available": self.available,
                "state": self.state,
                "seq": self.seq,
                "seconds": round(end - self.started, 1) if self.seq else 0,
                "project": self.project.name if self.project else None,
            }

    def status(self) -> dict:
        d = self.summary()
        with self.lock:
            d["log"] = self.log
        return {"ok": True, **d}


class EmulatorError(RuntimeError):
    pass


class Emulator:
    """Talks to `attiny85 --serve` over stdin/stdout, one JSON line per command."""

    def __init__(self, exe: Path, freq: int, ckdiv8: bool):
        args = [str(exe), "--serve", "--freq", str(freq)]
        if ckdiv8:
            args.append("--ckdiv8")
        self.proc = subprocess.Popen(
            args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1
        )
        self.lock = threading.Lock()

    def cmd(self, line: str) -> dict:
        with self.lock:
            if self.proc.poll() is not None:
                raise EmulatorError("emulator process exited")
            assert self.proc.stdin and self.proc.stdout
            self.proc.stdin.write(line + "\n")
            self.proc.stdin.flush()
            answer = self.proc.stdout.readline()
        if not answer:
            raise EmulatorError("no answer from emulator")
        return json.loads(answer)

    def close(self) -> None:
        try:
            self.cmd("quit")
        except Exception:
            pass
        self.proc.terminate()


class Simulation:
    """Owns the emulator, the run loop and the workbench (LEDs, inputs)."""

    FPS = 50

    def __init__(self, emu: Emulator, store: CircuitStore, builder: Builder):
        self.emu = emu
        self.store = store
        self.builder = builder
        self.lock = threading.RLock()
        self.running = False
        self.speed = 1.0
        self.program: str | None = None
        self.program_path: Path | None = None
        self._mtime = 0.0
        self._changed_at = 0.0
        self._pending = 0.0
        self._last_check = 0.0
        self.state: dict = emu.cmd("state")
        self.links = [0] * 6
        self.dev_cache: dict[str, tuple] = {}      # script part id -> (pins, code) running in the emulator
        self.dev_errors: dict[str, str] = {}       # script part id -> last compile error
        self.breakpoints: set[int] = set()
        self.achieved = 0.0          # simulated seconds per real second
        self._ratio_t = time.monotonic()
        self._ratio_sim = 0.0
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._loop, daemon=True)
        self._thread.start()

    # ------------------------------------------------------------ run loop
    def _loop(self) -> None:
        last = time.monotonic()
        while not self._stop.is_set():
            frame_start = time.monotonic()
            dt = min(frame_start - last, 0.1)  # don't try to catch up after a stall
            last = frame_start
            with self.lock:
                if self.running:
                    try:
                        st = self.emu.cmd(f"run_us {dt * self.speed * 1e6:.3f}")
                    except EmulatorError as e:
                        st = dict(self.state, error=str(e), halted=True)
                    self.state = st
                    if st.get("halted") or st.get("break"):
                        self.running = False
                self._measure()
            self._watch_program()
            spare = 1.0 / self.FPS - (time.monotonic() - frame_start)
            if spare > 0:
                time.sleep(spare)

    def _watch_program(self) -> None:
        """Reload the firmware when its file changes (e.g. after `pio run`)."""
        now = time.monotonic()
        if not self.program_path or now - self._last_check < 0.5 or self.builder.state == "running":
            return                          # (a running build reloads when it finishes)
        self._last_check = now
        try:
            mtime = self.program_path.stat().st_mtime
        except OSError:
            return
        if mtime == self._mtime:
            self._changed_at = 0.0
            return
        if not self._changed_at:            # wait until the file stops changing
            self._changed_at, self._pending = now, mtime
            return
        if mtime != self._pending:
            self._changed_at, self._pending = now, mtime
            return
        print(f"{self.program_path.name} changed on disk: reloading", file=sys.stderr)
        self._changed_at = 0.0
        self.load(self.program_path)

    def _measure(self) -> None:
        now = time.monotonic()
        if now - self._ratio_t >= 0.5:
            sim = self.state.get("time_us", 0.0) / 1e6
            self.achieved = (sim - self._ratio_sim) / (now - self._ratio_t) if self.running else 0.0
            self._ratio_t, self._ratio_sim = now, sim

    def stop(self) -> None:
        self._stop.set()
        self._thread.join(timeout=1)
        self.emu.close()

    # -------------------------------------------------------------- actions
    def load(self, path: Path) -> dict:
        with self.lock:
            r = self.emu.cmd(f"load {path}")
            if not r.get("ok"):
                return r
            self.program = next((k for k, v in EXTRA_PROGRAMS.items() if v == path), path.name)
            self.program_path = path
            try:
                self._mtime = path.stat().st_mtime
            except OSError:
                self._mtime = 0.0
            self.breakpoints.clear()
            self.emu.cmd("clearbreaks")
            self.emu.cmd("links " + " ".join(map(str, self.links)))   # wiring survives a reload
            self.state = self.emu.cmd("state")
            self.running = True
            return r

    def control(self, action: str, count: int = 1) -> dict:
        with self.lock:
            if action == "run":
                self.running = not self.state.get("halted")
            elif action == "pause":
                self.running = False
            elif action == "step":
                self.running = False
                self.state = self.emu.cmd(f"step {max(1, min(count, 100000))}")
            elif action == "reset":
                self.state = self.emu.cmd("reset")
            else:
                return {"ok": False, "error": f"unknown action {action}"}
            return {"ok": True}

    def set_pin(self, pin: int, drive: str, volts: float = 0.0) -> dict:
        if not 0 <= pin <= 5:
            return {"ok": False, "error": "pin must be 0..5"}
        arg = f"{max(0.0, min(volts, 5.5)):.3f}" if drive == "analog" else drive
        if drive not in ("high", "low", "float", "analog"):
            return {"ok": False, "error": "drive must be high, low, float or analog"}
        with self.lock:
            r = self.emu.cmd(f"pin {pin} {arg}")
            if not self.running:
                self.state = self.emu.cmd("state")
            return r

    def toggle_break(self, addr: int) -> dict:
        with self.lock:
            on = addr not in self.breakpoints
            (self.breakpoints.add if on else self.breakpoints.discard)(addr)
            return self.emu.cmd(f"break {addr} {'on' if on else 'off'}")

    def set_links(self, groups: list, devices: dict | None = None) -> dict:
        g = [max(0, min(int(x), 255)) for x in groups][:6]
        g += [0] * (6 - len(g))
        with self.lock:
            self.links = g
            r = self.emu.cmd("links " + " ".join(map(str, g)))
            for dev_id, dg in (devices or {}).items():
                if DEV_ID.match(dev_id) and dev_id in self.dev_cache:
                    self.emu.cmd(f"dev_links {dev_id} " + " ".join(str(max(0, min(int(x), 255))) for x in dg[:16]))
            if not self.running:
                self.state = self.emu.cmd("state")
            return r

    # ---- script parts (mmcode devices running inside the emulator)
    def set_device(self, dev_id: str, pins: int, code: str) -> dict:
        """Compile + start a script part; on a compile error the old program keeps running."""
        if not DEV_ID.match(dev_id or ""):
            return {"ok": False, "error": "bad part id"}
        pins = max(1, min(int(pins), 16))
        code = str(code)[:65536]
        body = "\n".join("|" + line for line in code.replace("\r", "").split("\n"))
        with self.lock:
            r = self.emu.cmd(f"dev_set {dev_id} {pins}\n{body}\n.end")
            self.dev_cache[dev_id] = (pins, code)
            if r.get("ok"):
                self.dev_errors.pop(dev_id, None)
            else:
                self.dev_errors[dev_id] = r.get("error", "compile error")
            if not self.running:
                self.state = self.emu.cmd("state")
            return r

    def sync_devices(self, circuit: dict | None) -> None:
        """Make the emulator's script parts match the circuit (new, changed, removed)."""
        parts = {p.get("id"): p for p in (circuit or {}).get("parts", []) if p.get("type") == "script"}
        for dev_id in list(self.dev_cache):
            if dev_id not in parts:
                with self.lock:
                    self.emu.cmd(f"dev_del {dev_id}")
                    self.dev_cache.pop(dev_id, None)
                    self.dev_errors.pop(dev_id, None)
        for dev_id, p in parts.items():
            key = (max(1, min(int(p.get("pins", 2)), 16)), str(p.get("code", "")))
            if self.dev_cache.get(dev_id) != key:
                self.set_device(dev_id, *key)

    def device_cmd(self, line: str) -> dict:
        with self.lock:
            r = self.emu.cmd(line)
            if not self.running:
                self.state = self.emu.cmd("state")
            return r

    def poke(self, addr: int, value: int) -> dict:
        with self.lock:
            r = self.emu.cmd(f"poke {addr & 0xFFFF} {value & 0xFF}")
            if not self.running:
                self.state = self.emu.cmd("state")
            return r

    def snapshot(self) -> dict:
        with self.lock:
            return {
                "sim": self.state,
                "running": self.running,
                "speed": self.speed,
                "achieved": round(self.achieved, 3),
                "program": self.program,
                "breakpoints": sorted(self.breakpoints),
                "build": self.builder.summary(),
                "dev_errors": self.dev_errors,
            }

    def build(self) -> dict:
        path = self.program_path
        return self.builder.start(lambda: self.load(path) if path else {"ok": False, "error": "no firmware file"})


def list_programs() -> list[dict]:
    progs = [{"name": n, "kind": "project"} for n in EXTRA_PROGRAMS]
    for folder, kind in ((EXAMPLES, "example"), (UPLOADS, "upload")):
        if folder.is_dir():
            for p in sorted(folder.iterdir()):
                if p.suffix in PROGRAM_EXT and p.is_file():
                    progs.append({"name": p.name, "kind": kind})
    return progs


def resolve_program(name: str) -> Path | None:
    if name in EXTRA_PROGRAMS:
        return EXTRA_PROGRAMS[name]
    if not SAFE_NAME.match(name or ""):
        return None
    for folder in (UPLOADS, EXAMPLES):
        p = folder / name
        if p.suffix in PROGRAM_EXT and p.is_file():
            return p
    return None


def make_handler(sim: Simulation):
    class Handler(BaseHTTPRequestHandler):
        server_version = "attiny85-lab/1.0"

        def log_message(self, fmt, *args):  # quieter console
            if "/api/state" not in (str(args[0]) if args else ""):
                sys.stderr.write("%s - %s\n" % (self.address_string(), fmt % args))

        # ---------------------------------------------------------- helpers
        def _json(self, obj, code: int = 200) -> None:
            body = json.dumps(obj, separators=(",", ":")).encode()
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def _body(self) -> bytes:
            n = int(self.headers.get("Content-Length") or 0)
            if n > 1_000_000:
                raise ValueError("request too large")
            return self.rfile.read(n) if n else b""

        def _payload(self) -> dict:
            raw = self._body()
            return json.loads(raw) if raw else {}

        # ------------------------------------------------------------- GET
        def do_GET(self):
            url = urlparse(self.path)
            try:
                if url.path == "/api/state":
                    return self._json(sim.snapshot())
                if url.path == "/api/circuit":
                    return self._json({"ok": True, "circuit": sim.store.data})
                if url.path == "/api/build":
                    return self._json(sim.builder.status())
                if url.path == "/api/info":
                    return self._json({"ok": True, "program_path": str(sim.program_path or ""),
                                       "project": str(sim.builder.project or ""), "pid": os.getpid()})
                if url.path == "/api/programs":
                    return self._json({"programs": list_programs(), "current": sim.program})
                if url.path == "/api/disasm":
                    q = parse_qs(url.query)
                    if "pc" in q:
                        pc = max(0, int(q["pc"][0]))
                        return self._json(sim.emu.cmd(f"disasm_around {pc} 7 19"))
                    addr = max(0, int(q.get("addr", ["0"])[0]))
                    n = max(1, min(int(q.get("n", ["24"])[0]), 128))
                    return self._json(sim.emu.cmd(f"disasm {addr} {n}"))
                return self._static(url.path)
            except (ValueError, EmulatorError) as e:
                return self._json({"ok": False, "error": str(e)}, 400)

        def _static(self, path: str):
            if path in ("", "/"):
                path = "/index.html"
            target = (WEB / path.lstrip("/")).resolve()
            if WEB not in target.parents or not target.is_file():
                self.send_error(404)
                return
            data = target.read_bytes()
            ctype = mimetypes.guess_type(target.name)[0] or "application/octet-stream"
            self.send_response(200)
            self.send_header("Content-Type", ctype + ("; charset=utf-8" if ctype.startswith("text/") or "javascript" in ctype else ""))
            self.send_header("Cache-Control", "no-cache")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        # ------------------------------------------------------------ POST
        def do_POST(self):
            url = urlparse(self.path)
            if self.headers.get(CSRF_HEADER) != "1":
                return self._json({"ok": False, "error": f"missing {CSRF_HEADER} header"}, 403)
            try:
                if url.path == "/api/upload":
                    name = parse_qs(url.query).get("name", [""])[0]
                    name = Path(name).name
                    if not SAFE_NAME.match(name) or Path(name).suffix not in PROGRAM_EXT:
                        return self._json({"ok": False, "error": "file must be .hex, .elf or .bin"}, 400)
                    data = self._body()
                    UPLOADS.mkdir(exist_ok=True)
                    (UPLOADS / name).write_bytes(data)
                    return self._json(sim.load(UPLOADS / name))

                p = self._payload()
                if url.path == "/api/load":
                    path = resolve_program(p.get("name", ""))
                    if not path:
                        return self._json({"ok": False, "error": "unknown program"}, 404)
                    return self._json(sim.load(path))
                if url.path == "/api/control":
                    return self._json(sim.control(p.get("action", ""), int(p.get("count", 1))))
                if url.path == "/api/speed":
                    sim.speed = max(0.001, min(float(p.get("speed", 1)), 100.0))
                    return self._json({"ok": True, "speed": sim.speed})
                if url.path == "/api/pin":
                    return self._json(sim.set_pin(int(p["pin"]), str(p["drive"]), float(p.get("volts", 0))))
                if url.path == "/api/circuit":
                    c = p.get("circuit")
                    if c is None:                     # reset: the page creates the default circuit
                        sim.store.save(None)
                        return self._json({"ok": True})
                    if not isinstance(c, dict) or len(c.get("parts", [])) > 300 or len(c.get("wires", [])) > 1000:
                        return self._json({"ok": False, "error": "bad circuit"}, 400)
                    sim.store.save(c)
                    sim.sync_devices(c)
                    return self._json({"ok": True})
                if url.path == "/api/build":
                    return self._json(sim.build())
                if url.path == "/api/shutdown":
                    threading.Thread(target=self.server.shutdown, daemon=True).start()
                    return self._json({"ok": True})
                if url.path == "/api/links":
                    devs = p.get("devices") or {}
                    return self._json(sim.set_links(list(p.get("groups", [])), devs if isinstance(devs, dict) else {}))
                if url.path == "/api/device":
                    return self._json(sim.set_device(str(p["id"]), int(p.get("pins", 2)), str(p.get("code", ""))))
                if url.path in ("/api/devreset", "/api/devpin"):
                    dev_id = str(p.get("id", ""))
                    if dev_id not in sim.dev_cache:
                        return self._json({"ok": False, "error": "unknown part"}, 404)
                    if url.path == "/api/devreset":
                        return self._json(sim.device_cmd(f"dev_reset {dev_id}"))
                    drive = str(p.get("drive", "float"))
                    if drive not in ("high", "low", "float", "analog"):
                        return self._json({"ok": False, "error": "bad drive"}, 400)
                    arg = f"{max(0.0, min(float(p.get('volts', 0)), 5.5)):.3f}" if drive == "analog" else drive
                    return self._json(sim.device_cmd(f"dev_pin {dev_id} {int(p['pin'])} {arg}"))
                if url.path == "/api/break":
                    return self._json(sim.toggle_break(int(p["addr"])))
                if url.path == "/api/poke":
                    return self._json(sim.poke(int(p["addr"]), int(p["value"])))
                return self._json({"ok": False, "error": "not found"}, 404)
            except (ValueError, KeyError, TypeError, EmulatorError) as e:
                return self._json({"ok": False, "error": str(e)}, 400)

    return Handler


def main() -> int:
    ap = argparse.ArgumentParser(description="Web interface for the ATtiny85 emulator")
    ap.add_argument("--host", default="127.0.0.1", help="address to bind (default 127.0.0.1)")
    ap.add_argument("--port", type=int, default=8085)
    ap.add_argument("--emulator", type=Path, default=DEFAULT_EMU, help="path to the attiny85 binary")
    ap.add_argument("--program", type=Path, help="firmware to load at start (.elf/.hex/.bin)")
    ap.add_argument("--freq", type=int, default=8_000_000, help="base clock in Hz")
    ap.add_argument("--ckdiv8", action="store_true", help="CKDIV8 fuse programmed")
    ap.add_argument("--project", type=Path, help="PlatformIO project for the Build button (detected from --program)")
    ap.add_argument("--env", help="PlatformIO environment to build (default: from --program, else all)")
    ap.add_argument("--pio", help='command that runs PlatformIO (default: found automatically, e.g. "pio")')
    ap.add_argument("--circuit", type=Path, help="file that keeps the schematic (default: <project>/attiny85-lab.json)")
    ap.add_argument("--open", action="store_true", help="open the page in the web browser")
    args = ap.parse_args()

    if not args.emulator.exists():
        print(f"emulator not found: {args.emulator}\nbuild it first:  make -C {ROOT}", file=sys.stderr)
        return 1

    project, env = args.project, args.env
    if args.program and not project:
        project, detected_env = detect_project(args.program)
        env = env or detected_env
    if project:
        project = project.resolve()
    circuit_file = args.circuit or (project / "attiny85-lab.json" if project else HERE / "circuit.json")
    builder = Builder(project, env, find_pio(args.pio) if project else None)
    sim = Simulation(Emulator(args.emulator, args.freq, args.ckdiv8), CircuitStore(circuit_file), builder)
    program = args.program or (EXAMPLES / "blink.elf")
    if program.exists():
        program = program.resolve()
        if EXAMPLES not in program.parents and UPLOADS not in program.parents:
            # e.g. .pio/build/attiny85/firmware.elf -> "attiny85/firmware.elf"
            EXTRA_PROGRAMS[f"{program.parent.name}/{program.name}"] = program
        r = sim.load(program)
        if not r.get("ok"):
            print(f"could not load {program}: {r.get('error')}", file=sys.stderr)
    sim.sync_devices(sim.store.data)          # script parts of the saved circuit

    try:
        httpd = ThreadingHTTPServer((args.host, args.port), make_handler(sim))
    except OSError as e:
        print(f"cannot listen on {args.host}:{args.port}: {e}", file=sys.stderr)
        sim.stop()
        return 1
    url = f"http://{'127.0.0.1' if args.host in ('0.0.0.0', '::') else args.host}:{args.port}/"
    print(f"ATtiny85 lab running on {url}  (Ctrl+C to stop)")
    print(f"circuit saved to {circuit_file}")
    if builder.available:
        print(f"Build button: {' '.join(builder.command())}")
    elif project:
        print("PlatformIO not found: the Build button is disabled (use --pio)", file=sys.stderr)
    if args.open:
        threading.Timer(0.4, lambda: webbrowser.open(url)).start()
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        httpd.server_close()
        sim.stop()
    return 0


if __name__ == "__main__":
    sys.exit(main())
