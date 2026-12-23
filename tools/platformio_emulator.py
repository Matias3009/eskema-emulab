# PlatformIO extra script: run the firmware in the esKema lab.
# Works for ATtiny85 projects (atmelavr, the C++ emulator) and ESP32 projects
# (espressif32, Espressif's QEMU; build it once with tools/build_qemu_esp32.sh).
#
# In your project's platformio.ini:
#
#   [env:attiny85]
#   platform = atmelavr
#   board = attiny85
#   framework = arduino
#   extra_scripts = post:/path/to/attiny85-emu/tools/platformio_emulator.py
#   ; optional:
#   ; custom_emu_ms = 2000                 ; run time for "emulate"
#   ; custom_emu_args = --pin PB3=low      ; extra emulator options
#   ; custom_emu_script = test/tb_main.mm  ; testbench for "emutest"
#   ; custom_emu_port = 8085               ; web lab port
#   ; custom_emu_open = yes                ; open the browser when the lab starts
#   ; custom_emu_root = ~/attiny85-emu     ; if this script is copied elsewhere
#
#   [env:esp32]                            ; an ESP32 project: same line, same targets
#   platform = espressif32
#   board = esp32dev
#   framework = arduino
#   extra_scripts = post:/path/to/attiny85-emu/tools/platformio_emulator.py
#   ; custom_emu_qemu = /path/to/qemu-system-xtensa   ; default: the patched build
#
# Then:
#   pio run -t lab        build, start the web lab in the background and open the
#                         browser. Run it again after editing: it rebuilds and the
#                         open page reloads the firmware with the same circuit.
#                         (The page's "Build" button does the same.)
#   pio run -t labstop    stop the background lab
#   pio run -t emulate    build, run headless, print pin changes + variables (ATtiny85)
#   pio run -t emutest    build and run an mmcode testbench (ATtiny85; fails the build on errors)
#
# The circuit is saved in <project>/attiny85-lab.json (esp32-lab.json for ESP32
# projects); the lab's output goes to <project>/.pio/attiny85-lab.log. The emulator is built automatically the
# first time (needs make + g++).

import inspect
import json
import os
import shlex
import subprocess
import sys
import time
import urllib.error
import urllib.request

Import("env")  # noqa: F821  (provided by PlatformIO/SCons)


def opt(name, default=""):
    return env.GetProjectOption(name, default)  # noqa: F821


# SCons runs this file without __file__; find it through a code object.
_here = os.path.dirname(os.path.realpath(inspect.getfile(lambda: None)))
ROOT = os.path.expanduser(opt("custom_emu_root", os.environ.get("ATTINY85_EMU", os.path.dirname(_here))))
EMU = os.path.join(ROOT, "build", "attiny85")
SERVER = os.path.join(ROOT, "server", "attiny85_server.py")
PROJECT = env.subst("$PROJECT_DIR")  # noqa: F821
PIOENV = env.subst("$PIOENV")  # noqa: F821

IS_ESP32 = "espressif32" in str(env.get("PIOPLATFORM", "")) and \
    str(env.BoardConfig().get("build.mcu", "esp32")).lower() == "esp32"  # noqa: F821
LAB_NAME = "ESP32 lab" if IS_ESP32 else "ATtiny85 lab"
f_cpu = str(env.BoardConfig().get("build.f_cpu", "8000000L")).rstrip("Ll")  # noqa: F821
elf = "$BUILD_DIR/${PROGNAME}.elf"
# ESP32: the lab merges bootloader + partitions + app from the build folder
firmware_file = "$BUILD_DIR/${PROGNAME}.bin" if IS_ESP32 else elf
extra = opt("custom_emu_args")
ms = opt("custom_emu_ms", "2000")
script = opt("custom_emu_script", "test/tb_main.mm")
port = int(opt("custom_emu_port", "8085"))
open_browser = str(opt("custom_emu_open", "yes")).lower() in ("1", "yes", "true", "on")
url = f"http://127.0.0.1:{port}/"
q = shlex.quote


def ensure_emulator(*_args, **_kwargs):
    if IS_ESP32:
        return
    if not os.path.exists(EMU):
        print("Building the ATtiny85 emulator in", ROOT)
        subprocess.check_call(["make", "-C", ROOT])


def lab_request(path, data=None, timeout=1.5):
    req = urllib.request.Request(url + path.lstrip("/"), data=data,
                                 headers={"X-Lab": "1", "Content-Type": "application/json"} if data is not None else {})
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.loads(r.read())


def lab_action(target, source, env):  # noqa: ARG001 (SCons signature)
    ensure_emulator()
    firmware = os.path.realpath(str(source[0]))
    try:
        info = lab_request("api/info")
    except (urllib.error.URLError, OSError, ValueError):
        info = None
    if info:
        if os.path.realpath(info.get("program_path") or "") == firmware:
            print(f"{LAB_NAME} already running at {url} - the page reloads the new firmware by itself.")
        else:
            print(f"Port {port} is used by another esKema lab ({info.get('program_path')}).\n"
                  f"Stop it with `pio run -t labstop` in that project, or set custom_emu_port.")
        return 0

    log_path = os.path.join(PROJECT, ".pio", "attiny85-lab.log")
    cmd = [sys.executable, SERVER, "--program", firmware, "--freq", f_cpu, "--port", str(port),
           "--project", PROJECT, "--env", PIOENV, "--pio", f"{q(sys.executable)} -m platformio",
           "--board", "esp32" if IS_ESP32 else "attiny85"]
    if IS_ESP32 and opt("custom_emu_qemu"):
        cmd += ["--qemu", os.path.expanduser(opt("custom_emu_qemu"))]
    if open_browser:
        cmd.append("--open")
    kwargs = {}
    if os.name == "nt":
        kwargs["creationflags"] = 0x00000008 | 0x00000200   # DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP
    else:
        kwargs["start_new_session"] = True                    # keeps running after pio exits
    with open(log_path, "a") as log:
        subprocess.Popen(cmd, cwd=PROJECT, stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT, **kwargs)
    for _ in range(50):                                       # wait up to 5 s for it to answer
        time.sleep(0.1)
        try:
            lab_request("api/info")
            print(f"{LAB_NAME} started at {url}  (log: {log_path}, stop: pio run -t labstop)")
            return 0
        except (urllib.error.URLError, OSError, ValueError):
            pass
    print(f"The lab did not start; see {log_path}")
    return 1


def labstop_action(target, source, env):  # noqa: ARG001
    try:
        lab_request("api/shutdown", data=b"{}")
        print(f"Stopped the esKema lab on port {port}.")
    except (urllib.error.URLError, OSError, ValueError):
        print(f"No esKema lab is running on port {port}.")
    return 0


env.AddCustomTarget(  # noqa: F821
    name="lab",
    dependencies=firmware_file,
    actions=[lab_action],
    title="Emulator lab",
    description=f"Build and open the {LAB_NAME} (reuses a running one)",
)

env.AddCustomTarget(  # noqa: F821
    name="labstop",
    dependencies=None,
    actions=[labstop_action],
    title="Stop emulator lab",
    description="Stop the background esKema lab",
)


def avr_only(target, source, env):  # noqa: ARG001
    print("emulate / emutest run ATtiny85 firmware; for ESP32 use `pio run -t lab` (QEMU + serial terminal).")
    return 1


if IS_ESP32:
    for name in ("emulate", "emutest"):
        env.AddCustomTarget(name=name, dependencies=None, actions=[avr_only],  # noqa: F821
                            title=name.capitalize(), description="ATtiny85 only")
    Return()  # noqa: F821  (SCons: stop reading this script)

env.AddCustomTarget(  # noqa: F821
    name="emulate",
    dependencies=elf,
    actions=[ensure_emulator, f"{q(EMU)} {elf} --freq {f_cpu} --ms {ms} --dump {extra}"],
    title="Emulate",
    description="Run the firmware in the ATtiny85 emulator",
)

env.AddCustomTarget(  # noqa: F821
    name="emutest",
    dependencies=elf,
    actions=[ensure_emulator,
             f"{q(EMU)} {elf} --freq {f_cpu} {extra} --script {q(os.path.join(PROJECT, script))}"],
    title="Emulator test",
    description="Run an mmcode testbench against the firmware",
)
