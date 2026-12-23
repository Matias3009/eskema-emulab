"""ESP32 lab: real ESP32 firmware (a flash image) running in Espressif's QEMU.

Stock Espressif QEMU emulates the ESP32's CPU, timers, flash and UART but not
its GPIO pins. With the esKema patch (tools/qemu-esp32-gpio.patch, built by
tools/build_qemu_esp32.sh) the esp32.gpio device exposes its pins as QOM
properties, which this lab reads and drives over QMP:

    out, enable, out1, enable1     (read)   GPIO0-31 / GPIO32-39 outputs
    ext-in, ext-mask, ...1         (write)  levels the circuit drives on inputs

The page talks to it through the same HTTP API as the ATtiny85 lab: the ESP32
appears as a device (pin = GPIO number, EN = 40) in the "devices" list.
Only the Python standard library is used.
"""

from __future__ import annotations

import json
import os
import queue
import shutil
import socket
import subprocess
import tempfile
import threading
import time
from collections import deque
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FLASH_SIZES = (2 << 20, 4 << 20, 8 << 20, 16 << 20)
EN_PIN = 40
NPINS = 41


class Esp32Error(RuntimeError):
    pass


def find_qemu(explicit: str | None = None) -> str | None:
    """qemu-system-xtensa with the ESP32 machine: the patched build first."""
    candidates = [explicit, os.environ.get("ESKEMA_QEMU"),
                  str(ROOT / "third_party" / "qemu-esp32" / "bin" / "qemu-system-xtensa"),
                  shutil.which("qemu-system-xtensa")]
    espressif = Path.home() / ".espressif" / "tools" / "qemu-xtensa"
    candidates += sorted(str(p) for p in espressif.glob("*/qemu/bin/qemu-system-xtensa"))
    for c in candidates:
        if c and Path(c).is_file() and os.access(c, os.X_OK):
            return c
    return None


def _die_with_parent() -> None:
    """Linux: QEMU gets SIGTERM if the server dies without stopping it (kill -9, crash)."""
    try:
        import ctypes
        import signal
        ctypes.CDLL(None).prctl(1, signal.SIGTERM)            # PR_SET_PDEATHSIG
    except (OSError, AttributeError):
        pass


_spawn_q: "queue.Queue" = queue.Queue()


def _spawner() -> None:
    while True:
        cmd, box, done = _spawn_q.get()
        try:
            box.append(subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                        stderr=subprocess.STDOUT, text=True, preexec_fn=_die_with_parent))
        except OSError as e:
            box.append(e)
        done.set()


def _spawn(cmd: list[str]) -> subprocess.Popen:
    """Start QEMU from one long-lived thread: the parent-death signal fires when the thread
    that forked the child ends, and HTTP request threads end right after the request."""
    if not any(t.name == "esp32-spawner" for t in threading.enumerate()):
        threading.Thread(target=_spawner, name="esp32-spawner", daemon=True).start()
    box: list = []
    done = threading.Event()
    _spawn_q.put((cmd, box, done))
    done.wait()
    if isinstance(box[0], OSError):
        raise Esp32Error(f"cannot start QEMU: {box[0]}")
    return box[0]


def free_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def prepare_flash(src: Path, workdir: Path) -> Path:
    """Copy a merged flash image (bootloader at 0x1000) padded to a flash size QEMU accepts."""
    data = src.read_bytes()
    if len(data) > FLASH_SIZES[-1]:
        raise Esp32Error("flash image larger than 16 MB")
    if len(data) < 0x1001 or data[0x1000] != 0xE9:
        raise Esp32Error("not a merged ESP32 flash image (no bootloader at 0x1000): "
                         "use a factory image, esptool merge-bin, or the lab's PlatformIO build")
    # the bootloader header names the flash chip size (byte 3, high nibble: 1/2/4/8/16 MB);
    # the app checks it, so the emulated flash must be at least that big
    header_size = {0: 1 << 20, 1: 2 << 20, 2: 4 << 20, 3: 8 << 20, 4: 16 << 20}.get(data[0x1003] >> 4, 4 << 20)
    size = next(s for s in FLASH_SIZES if s >= max(len(data), header_size))
    dst = workdir / "flash.bin"
    dst.write_bytes(data + b"\xff" * (size - len(data)))
    return dst


def find_esptool() -> list[str] | None:
    pkgs = Path.home() / ".platformio" / "packages"
    for c in (pkgs / "tool-esptool" / "esptool", pkgs / "tool-esptoolpy" / "esptool.py"):
        if c.is_file():
            return ["python3", str(c)] if c.suffix == ".py" else [str(c)]
    if w := shutil.which("esptool") or shutil.which("esptool.py"):
        return [w]
    return None


def merge_pio_build(build_dir: Path) -> Path:
    """bootloader + partitions (+ boot_app0) + app of a PlatformIO build -> one flash image."""
    boot, parts, app = build_dir / "bootloader.bin", build_dir / "partitions.bin", build_dir / "firmware.bin"
    for f in (boot, parts, app):
        if not f.is_file():
            raise Esp32Error(f"missing {f.name} in {build_dir} (build the project first)")
    tool = find_esptool()
    if not tool:
        raise Esp32Error("esptool not found (it comes with PlatformIO's espressif32 platform)")
    out = build_dir / "eskema-flash.bin"
    regions = ["0x1000", str(boot), "0x8000", str(parts)]
    boot_app0 = Path.home() / ".platformio" / "packages" / "framework-arduinoespressif32" / "tools" / "partitions" / "boot_app0.bin"
    if boot_app0.is_file():
        regions += ["0xe000", str(boot_app0)]
    regions += ["0x10000", str(app)]
    for cmd in ([*tool, "--chip", "esp32", "merge-bin", "-o", str(out), "--flash-mode", "dio", "--flash-size", "4MB", *regions],
                [*tool, "--chip", "esp32", "merge_bin", "-o", str(out), "--flash_mode", "dio", "--flash_size", "4MB", *regions]):
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode == 0 and out.is_file():
            return out
    raise Esp32Error("esptool merge failed: " + (r.stderr or r.stdout).strip()[-300:])


class Qmp:
    """Minimal QMP client (QEMU's JSON control protocol)."""

    def __init__(self, port: int):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=5)
        self.f = self.sock.makefile("rw", encoding="utf-8")
        self.lock = threading.Lock()
        self.f.readline()                                     # greeting
        self.cmd("qmp_capabilities")

    def cmd(self, execute: str, **args):
        with self.lock:
            self.f.write(json.dumps({"execute": execute, "arguments": args} if args else {"execute": execute}) + "\n")
            self.f.flush()
            while True:
                line = self.f.readline()
                if not line:
                    raise Esp32Error("QEMU closed the control connection")
                r = json.loads(line)
                if "return" in r:
                    return r["return"]
                if "error" in r:
                    raise Esp32Error(r["error"].get("desc", "QMP error"))
                # asynchronous events are ignored

    def close(self) -> None:
        try:
            self.sock.close()
        except OSError:
            pass


class Esp32Lab:
    """The ESP32 lab. Offers the methods the HTTP handler uses on the ATtiny85 lab."""

    board = "esp32"
    POLL_S = 0.005                                            # GPIO poll period (200 Hz)

    def __init__(self, qemu: str | None, store, builder, extra_programs: dict | None = None):
        self.qemu = qemu
        self.extra_programs = extra_programs if extra_programs is not None else {}   # name -> path (projects)
        self.store = store
        self.builder = builder
        self.lock = threading.RLock()
        self.running = False
        self.speed = 1.0                                      # QEMU runs in real time
        self.program: str | None = None
        self.program_path: Path | None = None
        self.proc: subprocess.Popen | None = None
        self.qmp: Qmp | None = None
        self.serial: socket.socket | None = None
        self.gpio_path: str | None = None                     # QOM path of the patched esp32.gpio
        self.error = ""
        self.workdir = Path(tempfile.mkdtemp(prefix="eskema-esp32-"))
        self.uart: list[str] = []
        self.uart_base = 0
        self.samples: deque = deque(maxlen=24)                # recent (out, enable, out1, enable1)
        self.gpio = (0, 0, 0, 0)
        self.ext_in = self.ext_mask = self.ext_in1 = self.ext_mask1 = 0
        self.drive: dict[int, tuple[str, float]] = {}
        self.in_reset = False
        self.t_boot = time.monotonic()
        self.t_paused = 0.0
        self.t_pause_start: float | None = None
        self.achieved = 0.0
        self.dev_errors: dict[str, str] = {}
        self.qemu_log: deque = deque(maxlen=40)
        self.emu = self                                       # /api/disasm calls sim.emu.cmd(...)
        self._stop = threading.Event()
        threading.Thread(target=self._poll, daemon=True).start()

    # ------------------------------------------------------------ process
    def load(self, path: Path) -> dict:
        """Boot a flash image (or a PlatformIO build's firmware.bin/.elf, merged first)."""
        with self.lock:
            if not self.qemu:
                return {"ok": False, "error": "ESP32 QEMU not found: run tools/build_qemu_esp32.sh, "
                                              "install it with ESP-IDF (idf_tools.py install qemu-xtensa) or pass --qemu"}
            try:
                image = path
                if path.suffix == ".elf" or (path.name == "firmware.bin" and (path.parent / "bootloader.bin").is_file()):
                    image = merge_pio_build(path.parent)
                flash = prepare_flash(image, self.workdir)
            except (Esp32Error, OSError) as e:
                return {"ok": False, "error": str(e)}
            self._kill()
            self.program_path = path
            self.program = next((k for k, v in self.extra_programs.items() if v == path), path.name)
            self.error = ""
            self.uart = []
            self.uart_base += 1 << 20                         # a new boot: the page clears its terminal
            self.samples.clear()
            self.gpio = (0, 0, 0, 0)
            serial_port, qmp_port = free_port(), free_port()
            cmd = [self.qemu, "-nographic", "-machine", "esp32",
                   "-drive", f"file={flash},if=mtd,format=raw",
                   "-serial", f"tcp:127.0.0.1:{serial_port},server=on,wait=on",
                   "-qmp", f"tcp:127.0.0.1:{qmp_port},server=on,wait=off",
                   "-monitor", "none",
                   "-global", "driver=timer.esp32.timg,property=wdt_disable,value=true"]
            share = Path(self.qemu).resolve().parent.parent / "share" / "qemu"
            if (share / "esp32-v3-rom.bin").is_file():          # ROMs installed next to the binary
                cmd += ["-L", str(share)]
            try:
                self.proc = _spawn(cmd)
            except Esp32Error as e:
                return {"ok": False, "error": str(e)}
            try:
                self.serial = self._connect(serial_port)      # QEMU waits for this before booting
                self.qmp = Qmp(qmp_port)
            except (OSError, Esp32Error) as e:
                out = self.proc.stdout.read() if self.proc.poll() is not None and self.proc.stdout else ""
                self._kill()
                return {"ok": False, "error": f"QEMU did not start: {e} {out.strip()[-300:]}"}
            threading.Thread(target=self._read_uart, args=(self.serial,), daemon=True).start()
            threading.Thread(target=self._drain, args=(self.proc,), daemon=True).start()
            self.gpio_path = self._find_gpio()
            self.t_boot, self.t_paused, self.t_pause_start = time.monotonic(), 0.0, None
            self.running = True
            self.in_reset = False
            self._push_inputs()
            if self._en_low():
                self._hold_reset()
            return {"ok": True, "gpio": self.gpio_path is not None}

    def _drain(self, proc: subprocess.Popen) -> None:
        """Keep QEMU's own messages (warnings, crash reasons) without letting its pipe fill."""
        for line in proc.stdout or ():
            self.qemu_log.append(line.rstrip())

    def _connect(self, port: int) -> socket.socket:
        for _ in range(100):
            try:
                sock = socket.create_connection(("127.0.0.1", port), timeout=1)
                sock.settimeout(None)                         # the firmware may stay quiet for long
                return sock
            except OSError:
                if self.proc and self.proc.poll() is not None:
                    raise Esp32Error("QEMU exited")
                time.sleep(0.05)
        raise Esp32Error("no serial port")

    def _find_gpio(self) -> str | None:
        """QOM path of the esp32.gpio device if this QEMU has the GPIO patch."""
        queue, seen = ["/machine"], 0
        while queue and seen < 400:
            path = queue.pop(0)
            seen += 1
            try:
                children = self.qmp.cmd("qom-list", path=path)
            except Esp32Error:
                continue
            for c in children:
                t = c.get("type", "")
                if not t.startswith("child<"):
                    continue
                sub = f"{path}/{c['name']}"
                if t == "child<esp32.gpio>":
                    try:
                        self.qmp.cmd("qom-get", path=sub, property="ext-mask")
                        return sub
                    except Esp32Error:
                        return None                           # stock QEMU: no GPIO properties
                queue.append(sub)
        return None

    def _kill(self) -> None:
        if self.qmp:
            self.qmp.close()
        if self.serial:
            try:
                self.serial.close()
            except OSError:
                pass
        if self.proc and self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                self.proc.kill()
        self.proc = self.qmp = self.serial = None
        self.gpio_path = None
        self.running = False

    def stop(self) -> None:
        self._stop.set()
        with self.lock:
            self._kill()
        shutil.rmtree(self.workdir, ignore_errors=True)

    # ------------------------------------------------------------- serial
    def _read_uart(self, sock: socket.socket) -> None:
        while True:
            try:
                data = sock.recv(4096)
            except OSError:
                return
            if not data:
                return
            with self.lock:
                self.uart.append(data.decode("utf-8", errors="replace"))
                if len(self.uart) > 4000:                     # keep the last ~4000 chunks
                    drop = len(self.uart) - 3000
                    del self.uart[:drop]
                    self.uart_base += drop

    def uart_since(self, since: int) -> dict:
        with self.lock:
            end = self.uart_base + len(self.uart)
            reset = since < self.uart_base or since > end
            start = self.uart_base if reset else since
            return {"ok": True, "reset": reset, "next": end, "text": "".join(self.uart[start - self.uart_base:])}

    def uart_send(self, text: str) -> dict:
        with self.lock:
            if not self.serial:
                return {"ok": False, "error": "no firmware running"}
            try:
                self.serial.sendall(text.encode("utf-8"))
            except OSError as e:
                return {"ok": False, "error": str(e)}
            return {"ok": True}

    # --------------------------------------------------------------- GPIO
    def _poll(self) -> None:
        last_t, last_sim = time.monotonic(), 0.0
        while not self._stop.is_set():
            time.sleep(self.POLL_S)
            with self.lock:
                if self.proc and self.proc.poll() is not None and self.running:
                    self.running = False
                    self.error = f"QEMU exited (code {self.proc.returncode})"
                if not (self.qmp and self.gpio_path and self.running and not self.in_reset):
                    continue
                try:
                    vals = tuple(int(self.qmp.cmd("qom-get", path=self.gpio_path, property=p))
                                 for p in ("out", "enable", "out1", "enable1"))
                except (Esp32Error, OSError, ValueError):
                    continue
                self.gpio = vals
                self.samples.append(vals)
                now = time.monotonic()
                if now - last_t >= 0.5:
                    sim = self._sim_time()
                    self.achieved = (sim - last_sim) / (now - last_t)
                    last_t, last_sim = now, sim

    def _push_inputs(self) -> None:
        if not (self.qmp and self.gpio_path):
            return
        try:
            for prop, val in (("ext-in", self.ext_in), ("ext-mask", self.ext_mask),
                              ("ext-in1", self.ext_in1), ("ext-mask1", self.ext_mask1)):
                self.qmp.cmd("qom-set", path=self.gpio_path, property=prop, value=val)
        except Esp32Error as e:
            self.error = f"GPIO input: {e}"

    def set_input(self, pin: int, drive: str, volts: float) -> dict:
        """What the circuit drives on a GPIO (buttons, pots, other parts) or on EN."""
        with self.lock:
            if not 0 <= pin < NPINS:
                return {"ok": False, "error": "bad pin"}
            if drive == "float":
                self.drive.pop(pin, None)
            else:
                self.drive[pin] = (drive, volts)
            if pin == EN_PIN:                                 # EN low holds the module in reset
                if self._en_low():
                    self._hold_reset()
                elif self.in_reset:
                    self._release_reset()
                return {"ok": True}
            level = drive == "high" or (drive == "analog" and volts > 1.65)
            bank, bit = (0, pin) if pin < 32 else (1, pin - 32)
            m = 1 << bit
            if bank == 0:
                self.ext_mask = (self.ext_mask | m) if drive != "float" else (self.ext_mask & ~m)
                self.ext_in = (self.ext_in | m) if level else (self.ext_in & ~m)
            else:
                self.ext_mask1 = (self.ext_mask1 | m) if drive != "float" else (self.ext_mask1 & ~m)
                self.ext_in1 = (self.ext_in1 | m) if level else (self.ext_in1 & ~m)
            self._push_inputs()
            return {"ok": True, "gpio": self.gpio_path is not None}

    def _en_low(self) -> bool:
        d = self.drive.get(EN_PIN)
        return bool(d) and (d[0] == "low" or (d[0] == "analog" and d[1] < 0.6))

    def _hold_reset(self) -> None:
        if self.qmp and not self.in_reset:
            try:
                self.qmp.cmd("stop")
            except Esp32Error:
                pass
            self.in_reset = True
            self.gpio = (0, 0, 0, 0)
            self.samples.clear()

    def _release_reset(self) -> None:
        if self.qmp:
            try:
                self.qmp.cmd("system_reset")
                self.qmp.cmd("cont")
            except Esp32Error:
                pass
        self.in_reset = False

    # ------------------------------------------------------- the page's API
    def _sim_time(self) -> float:
        now = time.monotonic()
        paused = self.t_paused + (now - self.t_pause_start if self.t_pause_start else 0.0)
        return max(0.0, now - self.t_boot - paused)

    def control(self, action: str, count: int = 1) -> dict:
        with self.lock:
            if not self.qmp:
                return {"ok": False, "error": "no firmware running"}
            try:
                if action == "pause" and self.running:
                    self.qmp.cmd("stop")
                    self.running = False
                    self.t_pause_start = time.monotonic()
                elif action == "run" and not self.running and not self.in_reset:
                    self.qmp.cmd("cont")
                    self.running = True
                    if self.t_pause_start:
                        self.t_paused += time.monotonic() - self.t_pause_start
                        self.t_pause_start = None
                elif action == "reset":
                    self.qmp.cmd("system_reset")
                    self.samples.clear()
                elif action == "step":
                    return {"ok": False, "error": "single-stepping is not available in the ESP32 lab"}
            except Esp32Error as e:
                return {"ok": False, "error": str(e)}
            return {"ok": True}

    def device_id(self) -> str:
        parts = (self.store.data or {}).get("parts", [])
        return next((p["id"] for p in parts if p.get("type") == "esp32"), "U1")

    @property
    def dev_cache(self) -> dict:
        return {self.device_id(): True}

    def device_cmd(self, line: str) -> dict:
        words = line.split()
        if words[:1] == ["dev_pin"] and len(words) >= 4:
            drive = words[3]
            if drive in ("high", "low", "float"):
                return self.set_input(int(words[2]), drive, 0.0)
            return self.set_input(int(words[2]), "analog", float(drive))
        if words[:1] == ["dev_reset"]:
            return self.control("reset")
        return {"ok": False, "error": "not available in the ESP32 lab"}

    def snapshot(self) -> dict:
        with self.lock:
            out, en, out1, en1 = self.gpio
            n = len(self.samples) or 1
            pins: list = []
            for g in range(NPINS):
                enabled = g < 32 and (en >> g) & 1 or g >= 32 and g < 40 and (en1 >> (g - 32)) & 1
                d = self.drive.get(g)
                if not enabled and not d:
                    pins.append(None)
                    continue
                if enabled:
                    bit = (out >> g) & 1 if g < 32 else (out1 >> (g - 32)) & 1
                    hi = sum(((s[0] >> g) & 1) if g < 32 else ((s[2] >> (g - 32)) & 1) for s in self.samples) / n if self.samples else bit
                    lo = (sum(((s[1] >> g) & 1) if g < 32 else ((s[3] >> (g - 32)) & 1) for s in self.samples) / n if self.samples else 1) - hi
                    pins.append({"out": bit, "level": bit, "mv": 3300 if bit else 0, "drive": d[0] if d else "float",
                                 "volts": d[1] if d else 0.0, "hi": round(hi, 4), "lo": round(max(lo, 0.0), 4), "group": 0})
                else:
                    lvl = 1 if d[0] == "high" or (d[0] == "analog" and d[1] > 1.65) else 0
                    pins.append({"out": -1, "level": lvl, "mv": int((3.3 if d[0] == "high" else d[1]) * 1000),
                                 "drive": d[0], "volts": d[1], "hi": 0.0, "lo": 0.0, "group": 0})
            if not self.proc:
                status = "no firmware"
            elif self.proc.poll() is not None:
                status = "stopped"
            elif self.in_reset:
                status = "reset"
            elif not self.running:
                status = "paused"
            else:
                status = "running"
            device = {"id": self.device_id(), "n": NPINS, "vcc": 3.3, "status": status, "error": self.error,
                      "runs": 0, "console": "", "pins": pins}
            sim = {"ok": True, "board": "esp32", "time_us": self._sim_time() * 1e6, "cpu_hz": 160e6,
                   "cycles": 0, "instructions": 0, "pc": 0, "sp": 0, "sreg": 0, "insn": "", "func": "",
                   "sleeping": False, "halted": status in ("stopped", "no firmware"), "break": False,
                   "error": self.error, "vcc": 3.3, "pins": [], "regs": [], "io": {}, "vars": [],
                   "program_bytes": 0, "devices": [device], "gpio": self.gpio_path is not None,
                   "qemu": bool(self.qemu)}
            return {"sim": sim, "running": self.running, "speed": 1.0, "achieved": round(self.achieved, 3),
                    "program": self.program, "breakpoints": [], "build": self.builder.summary(),
                    "dev_errors": {}, "board": "esp32"}

    def build(self) -> dict:
        path = self.program_path
        return self.builder.start(lambda: self.load(path) if path else {"ok": False, "error": "no firmware file"})

    # things the ATtiny85 lab does that don't apply here
    def cmd(self, line: str) -> dict:                         # (sim.emu.cmd: disassembly)
        return {"ok": False, "error": "not available in the ESP32 lab"}

    def set_pin(self, *a, **k) -> dict:
        return {"ok": False, "error": "the ESP32 lab has no ATtiny85 pins"}

    def set_links(self, *a, **k) -> dict:
        return {"ok": True}

    def set_device(self, *a, **k) -> dict:
        return {"ok": False, "error": "script parts run in the ATtiny85 lab"}

    def sync_devices(self, circuit) -> None:
        pass

    def toggle_break(self, *a) -> dict:
        return {"ok": False, "error": "not available in the ESP32 lab"}

    poke = toggle_break

    def set_trace(self, on: bool) -> dict:
        return {"ok": True, "on": False}

    def trace_since(self, since: int) -> dict:
        return {"ok": True, "on": False, "reset": True, "base": 0, "t0": 0, "levels": [], "next": 0,
                "more": False, "now_ns": 0, "lost": 0, "edges": []}
