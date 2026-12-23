# esKema: ATtiny85 emulator + ESP32 lab + web workbench

A cycle-counting ATtiny85 emulator in C++ (one executable) and a Python HTTP
server that turns it into an interactive workbench in the browser: draw a
schematic around the chip (LEDs, resistors, buttons, switches, potentiometers),
press the buttons, turn the pots and watch the LEDs, the CPU, registers and the
program's variables live.

There are two **labs**, one microcontroller per lab, chosen at the top left of the page:

| Lab | Runs | Engine |
|---|---|---|
| **ATtiny85** | `.elf` / `.hex` firmware, script parts (mmcode) | the C++ emulator in this folder |
| **ESP32** | real ESP32 firmware (merged flash `.bin` or a PlatformIO build) | Espressif's QEMU + the esKema GPIO patch |

```
attiny85-emu/
├── src/                 emulator (C++23): cpu.cpp periph.cpp loader.cpp disasm.cpp main.cpp
├── third_party/mmcode/  mmcode VM (gitlab.com/matsuori/mm-code), used for testbenches
├── server/              attiny85_server.py + web/ (index.html, app.js, schematic.js, theme.css, style.css)
├── examples/src/        example firmware in C (avr-gcc)
├── examples/build/      prebuilt .elf/.hex of the examples
├── examples/testbench/  mmcode testbenches, one per example
├── examples/esp32/      esp32_demo.bin + its PlatformIO project (ESP32 lab)
├── tools/               platformio_emulator.py (pio run -t lab / emulate / emutest),
│                        build_qemu_esp32.sh + qemu-esp32-gpio.patch (ESP32 lab)
├── third_party/qemu-esp32/  patched QEMU, installed by build_qemu_esp32.sh (not in the zip)
└── tests/               run_tests.sh (make test), test_devices.py, test_esp32.py
```

## Quick start

```bash
make                                   # builds build/attiny85 (g++ 11+ / clang 16+)
python3 server/attiny85_server.py      # http://127.0.0.1:8085/
```

Pick a program in the top bar (or **Upload…** your own `.hex`/`.elf`) and build
the circuit in the **Schematic** editor:

| Do | How |
|---|---|
| Add a part | **drag** it from the palette (LED, Resistor, Button, Switch, Pot, VCC, GND, plus Script and ATtiny85 in the ATtiny85 lab, ESP32 in the ESP32 lab) onto the schematic |
| Move the camera | drag empty space (or middle mouse), mouse wheel to zoom, **Fit** / `F` |
| **Move tool** (`V`) | drag parts to move them, drag from a terminal ○ to another to wire (or click one, then the other; `Esc` cancels), `R` rotate, `Delete` remove |
| **Hand tool** (`H`) | operate the circuit: press buttons (held while pressed), flip switches, drag or mouse-wheel a pot |
| Save / share | stored on the server automatically; **Export** / **Import** as JSON |

The page solves the circuit: chip inputs follow what is wired to them (button to
GND → low, pot wiper → analog voltage, pull-up resistor → high), LEDs light when
the anode side is driven high and the cathode side low (brightness = PWM duty),
wires are coloured by level (red high, blue low, grey undriven) and shorts or
LEDs without a series resistor are flagged. Pins wired to each other (directly
or through a resistor) are linked inside the emulator, so a PWM output wired to
an input is seen cycle by cycle. Pins with nothing wired can still be driven
from the **Pins** table (**Press** is a momentary button to GND).

Keyboard: `space` run/pause, `s` step, `v` move tool, `h` hand tool, `r` rotate, `Delete` remove, `f` fit, `Esc` cancel.

### Script parts (mmcode)

Drag a **Script** part onto the schematic, set its number of pins (1–16) in the
Inspector and press **✎ Edit code**. It runs a program in
[mmcode](https://gitlab.com/matsuori/mm-code) *inside the emulator*, on the
same simulated clock as the ATtiny85, so its waits are exact and the chip sees
its pin changes cycle by cycle (pin-change interrupts included).

Each pin is a memory cell of the program; the starting template names them:

| Cells | Name | Meaning |
|---|---|---|
| 0–15 | `P0`… | **write** 1 = drive high, 0 = drive low, -1 = release (input) |
| 16–31 | `IN0`… | **read** the level the pin sees (0/1) |
| 32–47 | `MV0`… | **read** the voltage the pin sees, in millivolts |

Native functions (`cll name`, argument in `[arg0]`): `wait_ms N`, `wait_us N`,
`wait_change MS` (sleep until an input changes, 0 = no timeout), `time_ms`,
`time_us`, `print N`, `putc C`, `rand MAX`. **Run** (Ctrl+Enter) compiles and
restarts the program; a compile error is shown with its line and the previous
program keeps running. A loop without waits is throttled (20 000 jumps = 1 ms of
simulated time). The code is saved with the circuit.

```
res P0 0          # pin 0
res IN1 17        # what pin 1 sees
tag loop
  mov [P0] $1     # drive P0 high
  mov [arg0] $0
  cll wait_change # sleep until pin 1 changes
  mov [P0] [IN1]  # copy it to P0
  jmp loop
```

### The ESP32 lab (real ESP32 firmware)

Choose **ESP32 lab** at the top left (or start the server with `--board esp32`).
The page switches to an ESP32-WROOM-32, drawn with its datasheet pinout (v3.8,
figure 1 / table 2), and a **Serial** terminal. The ATtiny85, script parts,
CPU, Variables, Disassembly and I/O panels belong to the ATtiny85 lab and are
hidden. Each lab keeps its own circuit (`circuit.json` / `circuit-esp32.json`,
or `attiny85-lab.json` / `esp32-lab.json` in a PlatformIO project).

The firmware runs in **Espressif's QEMU** (`qemu-system-xtensa -machine esp32`):
the real Xtensa cores, boot ROM, flash, timers and UART, in real time. Stock QEMU
has no ESP32 GPIO model, so esKema ships a patch that adds one:

```bash
tools/build_qemu_esp32.sh      # clone espressif/qemu, apply the patch, build (~10 min)
                               # installs third_party/qemu-esp32/bin/qemu-system-xtensa
```

It needs git, python3, ninja, a C compiler, pkg-config, glib2, pixman, libgcrypt
and libslirp (the script's header lists the packages for Debian/Ubuntu, Fedora
and Arch). The lab looks for QEMU in `--qemu`, `$ESKEMA_QEMU`,
`third_party/qemu-esp32/`, `PATH`, then ESP-IDF's `~/.espressif/tools/qemu-xtensa`.
With a stock QEMU the firmware still runs and the serial terminal works, but the
pins don't move (the Inspector says so).

| | |
|---|---|
| Firmware | a **merged flash image** (`.bin` with the bootloader at 0x1000: a factory image, `esptool merge-bin`, or **Upload…**), or the `firmware.bin` of a PlatformIO build (the lab merges bootloader + partitions + app with PlatformIO's esptool) |
| Example | `examples/esp32/esp32_demo.bin`: IO2 blinks, a button on IO4 (to GND, pull-up) lights IO5 and prints `button pressed (n)`, serial input is echoed. Its source is in `examples/esp32/esp32_demo/` |
| GPIO | outputs read ~200 times a second (LED brightness follows the recent duty); buttons, switches, rails and pots drive inputs. Pull-ups and pull-downs from IO_MUX and RTC IO work, so `INPUT_PULLUP` works on every pin |
| Serial | UART0 at the bottom of the side panel: type a line, choose the line ending, **Send** |
| EN | wiring EN low holds the chip in reset; releasing it boots again. **Reset** does the same |
| Not emulated | Wi-Fi, Bluetooth, ADC, DAC, touch, PWM peripherals (LEDC/MCPWM drive pins through the GPIO matrix, which the patch doesn't model) |

**About the ESP-AT firmware** (`ESP32-WROOM-32-AT-V4.1.1.0`, `factory/factory_WROOM-32.bin`):
its bootloader and app start in the lab (the serial terminal shows the partition
table and `at-init`), then it panics on the Wi-Fi/PHY registers (0x6003xxxx),
which QEMU does not emulate, and reboots in a loop. So it can't answer AT
commands here. Firmware that doesn't need the radio runs normally.

How the patch works: the `esp32.gpio` device gets the ESP32's register layout
(OUT/ENABLE with W1TS/W1TC for GPIO0–31 and 32–39, IN, IN1), the IO_MUX and RTC IO
pad registers for pull resistors, and QOM properties `out`, `enable`, `out1`,
`enable1` (read) and `ext-in`, `ext-mask`, `ext-in1`, `ext-mask1` (what the
circuit drives). `server/esp32_lab.py` reads and writes them over QMP.

The earlier **ESP32 mmcode board** (an mmcode program with the ESP32 pinout) is
no longer offered on the page, since an ESP32 now means real firmware in its own
lab. The C++ side still supports board-like script devices (`dev_set` options
`in=`, `mv=`, `vcc=`, `reset=`, `noout=`, `adc=`; `DeviceOptions` in `src/devices.hpp`).

### Logic analyzer

**Show** opens it in the side bar: PB0–PB5 as waveforms built from the exact
edge times the emulator records (nanoseconds), so PWM and short pulses are
never missed. Pick a span (100 µs … 10 s), zoom with the mouse wheel, drag to
pan (it holds the view; **Hold** freezes it too) and hover for a time cursor.
Each channel shows its frequency (first to last rising edge in view) and duty
cycle. Tracing only runs while the analyzer is shown; its colours are the
`--la-*` variables in `theme.css`.

### Restyling

All colours, fonts and sizes are CSS variables in **`server/web/theme.css`**,
each written as `light-dark(LIGHT, DARK)` with a comment saying where it is
used; `style.css` only contains layout and refers to those names. The logic
level colours (`--sig-high`, `--sig-low`, `--sig-short`, `--sig-idle`,
`--led-off`) are also read by the schematic for wires, pins and LEDs. The ◐
button in the top bar switches between system, light and dark theme. The ESP32
lab's serial terminal uses `--uart-*` (height, colours).

Server options: `--port`, `--host`, `--program FILE`, `--freq HZ`, `--ckdiv8`,
`--open` (open the browser), `--project DIR` / `--env NAME` / `--pio CMD`
(PlatformIO Build button), `--circuit FILE` (where the schematic is saved;
default `<project>/attiny85-lab.json`, or `server/circuit.json`; the ESP32 lab
uses the same name with `-esp32` / `esp32-lab.json`), `--board attiny85|esp32`
(which lab to start; default from the project's platform, or a large `.bin`
means ESP32), `--qemu PATH` (ESP32 QEMU). Extra endpoints: `GET/POST /api/lab`
(current lab / switch), `GET /api/uart?since=N`, `POST /api/uart {text}`. POST requests
must carry an `X-Lab: 1` header, so other web pages can't drive the lab.
The server only uses the Python standard library.

## Using it from a PlatformIO project

Add the extra script to your `platformio.ini`:

```ini
[env:attiny85]
platform = atmelavr
board = attiny85
framework = arduino            ; or leave it out for plain avr-libc
extra_scripts = post:/path/to/attiny85-emu/tools/platformio_emulator.py
; optional:
; custom_emu_ms = 2000                 ; run time for "emulate"
; custom_emu_args = --pin PB3=low      ; extra emulator options
; custom_emu_script = test/tb_main.mm  ; testbench for "emutest"
; custom_emu_port = 8085               ; web lab port
; custom_emu_open = yes                ; open the browser when the lab starts
```

```bash
pio run -t lab        # build, start the lab in the background and open the browser
pio run -t labstop    # stop the background lab
pio run -t emulate    # build + run headless, print pin changes and variables
pio run -t emutest    # build + run test/tb_main.mm (mmcode); fails the build on errors
```

**ESP32 projects** use the same line and targets: with `platform = espressif32`
and `board = esp32dev` (any classic ESP32 board), `pio run -t lab` starts the
**ESP32 lab** with the build's `firmware.bin`, and **⚒ Build** rebuilds and
reboots it. `custom_emu_qemu = /path/to/qemu-system-xtensa` picks a QEMU;
`emulate` / `emutest` are ATtiny85-only.

**Edit → rebuild loop:** keep the lab page open and either press **⚒ Build**
in the top bar (or `B`), or run `pio run` / `pio run -t lab` in a terminal. The
new firmware is loaded into the same circuit; if compilation fails the build
log opens with the errors highlighted and the previous firmware keeps running.
The schematic (parts, wires and camera) is saved in
`<project>/attiny85-lab.json`, so it also survives restarts. Commit that file
if you want to keep the layout with the project. The lab's console output goes
to `<project>/.pio/attiny85-lab.log`.

The clock comes from `board_build.f_cpu` (8 MHz for `board = attiny85`) and
the emulator is built automatically the first time. Arduino pin numbers on
the ATtiny85 are the PB numbers (`pinMode(0, OUTPUT)` is PB0), and `millis()`,
`delay()`, `analogWrite()` and `analogRead()` work as on the real chip.

Without the script you can point the tools at the build output; the server
detects the project and environment from the path, so the Build button works too:

```bash
python3 /path/to/attiny85-emu/server/attiny85_server.py --program .pio/build/attiny85/firmware.elf --open
/path/to/attiny85-emu/build/attiny85 .pio/build/attiny85/firmware.elf --ms 2000 --dump
```

## Emulator command line

```bash
./build/attiny85 examples/build/blink.hex --ms 2000           # prints pin changes
./build/attiny85 prog.elf --pin PB3=low --pin PB2=2.5 --dump   # inputs, final state + variables
./build/attiny85 prog.elf --ms 50 --vcd wave.vcd               # waveform for GTKWave
./build/attiny85 prog.elf --trace --cycles 200                 # instruction trace
./build/attiny85 prog.elf --script test.mm                     # mmcode testbench
```

| Option | |
|---|---|
| `--freq HZ` | base clock, default 8 MHz (internal RC) |
| `--ckdiv8` | start with the CKDIV8 fuse programmed (factory default → 1 MHz) |
| `--ms N` / `--cycles N` | run time |
| `--pin PBn=STATE` | `high`, `low`, `float` or a voltage |
| `--vcc V` | supply voltage (ADC reference) |
| `--trace`, `--dump`, `--quiet`, `--vcd FILE` | debugging output |
| `--serve` | line protocol on stdin/stdout (below) |
| `--script FILE.mm` | testbench; exit code 1 if any `expect` failed |

`.elf` files are preferred: their symbols give function names in the
disassembly and the **Variables** panel / `--dump`.

## Testbenches in mmcode

Testbenches are written in [mmcode](https://gitlab.com/matsuori/mm-code).
The emulator registers these native functions (arguments in `[arg0]`,
`[arg1]`, result in `[arg0]`):

| `cll` | does |
|---|---|
| `wait_us` / `wait_ms` / `wait_cycles` N | run the chip |
| `pin_set` PIN STATE | 1 = VCC, 0 = GND, -1 = float |
| `pin_mv` PIN MV | analog voltage in millivolts |
| `pin_get` PIN → level · `pin_dir` PIN → 1 if output | |
| `duty` PIN → ‰ of time driven high during the last wait · `edges` PIN → changes | |
| `peek` ADDR → byte · `peek16` ADDR → word · `poke` ADDR VAL | data memory |
| `time_us` → simulated time · `expect` ACTUAL EXPECTED · `print` · `putc` · `reset` · `halt` | |

Every variable of an `.elf` gets a name `[&variable]` holding its address:

```
mov [arg0] [&presses]   # address of the C variable "presses"
cll peek
mov [arg1] $5
cll expect
```

## `--serve` protocol

One command per line on stdin, one JSON line per answer on stdout:

```
load PATH            reset              state
run_us US            run_cycles N       step [N]
pin N high|low|float|VOLTS              links G0..G5 (pins with the same G≠0 are wired)
dev_set ID NPINS + '|'-prefixed source lines + .end   (script part; dev_del/dev_reset ID)
dev_links ID G0..   dev_pin ID PIN high|low|float|VOLTS
dev_set options: in=N mv=N vcc=V reset=PIN noout=a,b,.. adc=a,b,..   (boards)
trace on|off        (pin edges with exact times in "trace" of the next state)
vcc V
peek ADDR LEN        poke ADDR VAL
disasm WORDADDR N    disasm_around PC BEFORE AFTER
break WORDADDR on|off                   clearbreaks         quit
```

`state` (and every `run_*`/`step`) returns PC, SP, SREG, cycles, registers,
named I/O registers, variables, and per pin: direction, level, external drive,
voltage, the fraction of the last run window driven high/low (used for LED
brightness) and the active alternate function (OC0A, PCINT3, ADC1, …).

## What is emulated

- **CPU**: the full AVR25 instruction set with datasheet cycle counts, interrupts
  with priorities and 4-cycle response, the "one instruction after SEI/RETI" rule,
  SLEEP (idle / ADC noise reduction / power-down), BREAK, WDR. MUL (not present on
  the ATtiny85) and undefined opcodes halt with an error; so does running into
  erased flash (0xFFFF).
- **Port B**: DDRB/PORTB/PINB, toggling via PINB, pull-ups and PUD, DIDR0,
  Schmitt-trigger inputs for analog voltages.
- **Timer/Counter0**: normal, CTC, fast PWM and phase-correct PWM (TOP = 0xFF or
  OCR0A), double-buffered OCR0A/B, OC0A/OC0B outputs, force compare,
  external clock on T0.
- **Timer/Counter1**: CK/1…CK/16384 or the 64 MHz PLL clock (PCK), CTC with
  OCR1C, PWM A/B with OCR1C as TOP and the complementary ~OC1A/~OC1B outputs.
- **Interrupts**: INT0 (level/edge), pin change, timer overflow/compare, ADC,
  analog comparator, EEPROM ready, watchdog.
- **ADC**: single-ended and differential channels, Vcc / 1.1 V / 2.56 V / AREF
  references, ADLAR, free running mode, bandgap and temperature channels,
  datasheet conversion times.
- **Watchdog** (interrupt and reset mode, WDRF behaviour), **EEPROM** (atomic,
  erase-only, write-only, write time), **CLKPR**, **PRR**, **analog comparator**.

Not modelled (yet): USI, SPM self-programming, ADC auto-trigger sources other
than free running, dead-time generators, debugWIRE, fuses other than CKDIV8.
PB5 behaves as a normal I/O pin (as if RSTDISBL were programmed).

## Verification

`make test` runs a testbench for each example. `selftest.c` is compiled both for
the host and the ATtiny85 (CRC32, 8–64-bit arithmetic, float, printf, recursion,
function pointers, jump tables) and the chip checks its checksum against the
host's. Timer frequencies and duties were checked against the datasheet formulas
from VCD waveforms. `tests/test_esp32.py` boots the ESP32 demo in QEMU
through the web server and checks serial in/out, the blinking pin, the button
and pull-up, EN reset and lab switching (skipped when no QEMU is installed). On a typical machine the emulator runs 10–20× faster than the
real chip at 8 MHz.

## Rebuilding the examples

```bash
sudo apt install gcc-avr avr-libc binutils-avr
make examples
```
