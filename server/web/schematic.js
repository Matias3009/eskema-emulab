'use strict';
// Schematic editor and net solver for the ATtiny85 lab.
//
//  - Parts: ATtiny85, LED, resistor, push button, toggle switch,
//    potentiometer, VCC, GND. Drag to move, R to rotate, Delete to remove.
//  - Wires: drag from a terminal to another (or click one, then the other).
//  - Camera: drag the background to pan, mouse wheel to zoom.
//  - Solver: builds nets from the wiring and works out what drives every net
//    (rails, chip outputs, resistors, pot wipers). From that it derives the
//    external drive of each chip input, which pins are wired together (sent
//    to the emulator for cycle-accurate pin-to-pin links), LED brightness,
//    wire colours and warnings (short circuits, LEDs without resistor).

(() => {
  const GRID = 10;
  const SVGNS = 'http://www.w3.org/2000/svg';
  const S = (tag, attrs = {}, parent) => {
    const n = document.createElementNS(SVGNS, tag);
    for (const [k, v] of Object.entries(attrs)) {
      if (k === 'text') n.textContent = v;
      else n.setAttribute(k, v);
    }
    if (parent) parent.appendChild(n);
    return n;
  };
  const snap = (v) => Math.round(v / GRID) * GRID;
  const clamp = (v, a, b) => Math.max(a, Math.min(b, v));
  // "#rrggbb" or "rgb(r, g, b)" -> [r, g, b]
  function rgbOf(c) {
    if (c[0] === '#') { const v = parseInt(c.slice(1), 16); return [(v >> 16) & 255, (v >> 8) & 255, v & 255]; }
    const m = c.match(/[\d.]+/g) || [0, 0, 0];
    return m.slice(0, 3).map(Number);
  }
  function mix(a, b, t) {
    const pa = rgbOf(a), pb = rgbOf(b);
    const ch = (i) => Math.round(pa[i] + (pb[i] - pa[i]) * t);
    return `rgb(${ch(0)},${ch(1)},${ch(2)})`;
  }
  // Signal colours come from theme.css (--sig-high etc.), resolved through a
  // probe element so light-dark() values give the colour of the current theme.
  function readColors() {
    const probe = document.createElement('span');
    probe.style.display = 'none';
    document.body.appendChild(probe);
    const out = {};
    for (const [k, v] of [['high', '--sig-high'], ['low', '--sig-low'], ['short', '--sig-short'], ['ledOff', '--led-off']]) {
      probe.style.color = `var(${v})`;
      out[k] = getComputedStyle(probe).color;
    }
    probe.remove();
    return out;
  }
  const rot = (x, y, r) => {
    switch (((r % 360) + 360) % 360) {
      case 90: return [-y, x];
      case 180: return [-x, -y];
      case 270: return [y, -x];
      default: return [x, y];
    }
  };

  // ------------------------------------------------------------ part library
  const MCU_PINS = [
    { n: 'PB5', x: -90, y: -45, num: 1, alt: 'RESET·ADC0' },
    { n: 'PB3', x: -90, y: -15, num: 2, alt: 'ADC3' },
    { n: 'PB4', x: -90, y: 15, num: 3, alt: 'ADC2·OC1B' },
    { n: 'GND', x: -90, y: 45, num: 4 },
    { n: 'VCC', x: 90, y: -45, num: 8 },
    { n: 'PB2', x: 90, y: -15, num: 7, alt: 'ADC1·INT0' },
    { n: 'PB1', x: 90, y: 15, num: 6, alt: 'OC0B·OC1A' },
    { n: 'PB0', x: 90, y: 45, num: 5, alt: 'OC0A·AREF' },
  ];
  const DEFS = {
    mcu:    { name: 'ATtiny85', prefix: 'U', terms: MCU_PINS, box: [-90, -80, 180, 160], fixedRot: true },
    led:    { name: 'LED', prefix: 'D', terms: [{ n: 'A', x: -30, y: 0 }, { n: 'K', x: 30, y: 0 }], box: [-30, -24, 60, 38] },
    res:    { name: 'Resistor', prefix: 'R', terms: [{ n: '1', x: -30, y: 0 }, { n: '2', x: 30, y: 0 }], box: [-30, -10, 60, 20] },
    button: { name: 'Push button', prefix: 'SW', terms: [{ n: '1', x: -30, y: 0 }, { n: '2', x: 30, y: 0 }], box: [-30, -34, 60, 40] },
    switch: { name: 'Switch', prefix: 'SW', terms: [{ n: '1', x: -30, y: 0 }, { n: '2', x: 30, y: 0 }], box: [-30, -22, 60, 28] },
    pot:    { name: 'Potentiometer', prefix: 'RV', terms: [{ n: '1', x: -30, y: 0 }, { n: '2', x: 30, y: 0 }, { n: 'W', x: 0, y: 30 }], box: [-30, -12, 60, 42] },
    vcc:    { name: 'VCC (+5 V)', prefix: 'P', terms: [{ n: 'VCC', x: 0, y: 20 }], box: [-16, -22, 32, 42] },
    gnd:    { name: 'Ground', prefix: 'G', terms: [{ n: 'GND', x: 0, y: -20 }], box: [-14, -20, 28, 34] },
    script: { name: 'Script part (mmcode)', prefix: 'X', terms: [], box: [-70, -40, 140, 80], fixedRot: true },
  };

  // ESP32-WROOM-32 (datasheet v3.8, figure 1 and table 2): pins 1-14 down the
  // left, 15-24 along the bottom, 25-38 up the right. Device pin = GPIO number,
  // EN = 40. Flash pins (GPIO6-11) and NC are drawn but can't be wired.
  const ESP32_PINS = [
    [1, 'GND', 'gnd'], [2, '3V3', '3v3'], [3, 'EN', 40], [4, 'SENSOR_VP', 36], [5, 'SENSOR_VN', 39],
    [6, 'IO34', 34], [7, 'IO35', 35], [8, 'IO32', 32], [9, 'IO33', 33], [10, 'IO25', 25], [11, 'IO26', 26],
    [12, 'IO27', 27], [13, 'IO14', 14], [14, 'IO12', 12],
    [15, 'GND', 'gnd'], [16, 'IO13', 13], [17, 'SD2', 'flash'], [18, 'SD3', 'flash'], [19, 'CMD', 'flash'],
    [20, 'CLK', 'flash'], [21, 'SD0', 'flash'], [22, 'SD1', 'flash'], [23, 'IO15', 15], [24, 'IO2', 2],
    [25, 'IO0', 0], [26, 'IO4', 4], [27, 'IO16', 16], [28, 'IO17', 17], [29, 'IO5', 5], [30, 'IO18', 18],
    [31, 'IO19', 19], [32, 'NC', 'nc'], [33, 'IO21', 21], [34, 'RXD0', 3], [35, 'TXD0', 1], [36, 'IO22', 22],
    [37, 'IO23', 23], [38, 'GND', 'gnd'],
  ];
  const ESP32_INPUT_ONLY = new Set([34, 35, 36, 37, 38, 39]);
  const ESP32_OUTPUTS = [0, 1, 2, 3, 4, 5, 12, 13, 14, 15, 16, 17, 18, 19, 21, 22, 23, 25, 26, 27, 32, 33];
  function esp32Geo() {
    const terms = [], devPins = [], rails = [], deco = [];
    for (const [no, label, g] of ESP32_PINS) {
      let x, y, side;
      if (no <= 14) { side = 'L'; x = -130; y = -130 + (no - 1) * 20; }
      else if (no <= 24) { side = 'B'; x = -90 + (no - 15) * 20; y = 210; }
      else { side = 'R'; x = 130; y = 130 - (no - 25) * 20; }
      const name = g === 'gnd' ? `GND${no}` : label;
      deco.push({ no, label, g, side, x, y });
      if (g === 'nc' || g === 'flash') continue;
      terms.push({ n: name, x, y });
      if (g === 'gnd') rails.push({ term: name, v: 0 });
      else if (g === '3v3') rails.push({ term: name, v: 3.3 });
      else devPins.push({ term: name, idx: g });
    }
    return { terms, devPins, rails, deco, n: 41, box: [-130, -216, 260, 446], body: [-210, 190] };
  }
  DEFS.esp32 = { name: 'ESP32-WROOM-32', prefix: 'U', fixedRot: true, big: true, ...esp32Geo() };
  DEFS.mcu.big = true;

  // Geometry of a part. Script parts have 1..16 pins: P0.. down the left
  // side, the rest down the right side, 20 apart, under a header.
  function geo(p) {
    const d = DEFS[p.type];
    if (p.type !== 'script') return d;      // fixed geometry (the ESP32's is computed once above)
    const n = clamp(Math.round(p.pins) || 4, 1, 16);
    const left = Math.ceil(n / 2), rows = left;
    const top = -(rows - 1) * 10;                       // first pin row (on the 10 grid)
    const terms = [];
    for (let i = 0; i < n; i++) {
      const L = i < left, r = L ? i : i - left;
      terms.push({ n: 'P' + i, x: L ? -70 : 70, y: top + r * 20 });
    }
    const y0 = top - 36, y1 = top + (rows - 1) * 20 + 16;
    const devPins = terms.map((t, i) => ({ term: t.n, idx: i }));
    return { ...d, terms, devPins, rails: [], box: [-70, y0, 140, y1 - y0], body: [y0, y1], n };
  }

  // Starting program of an ESP32 board: GPIOs as named addresses + a loop.
  function esp32Template(id = 'U2') {
    const L = [];
    L.push(`# ${id}: ESP32-WROOM-32. This mmcode program stands in for its firmware (3.3 V logic).`);
    L.push('# Outputs: write 1 = high, 0 = low, -1 = release (input). Cell = GPIO number.');
    for (const g of ESP32_OUTPUTS) L.push(`res IO${g} ${g}`);
    L.push('# GPIO34-39 are input-only (SENSOR_VP = 36, SENSOR_VN = 39). EN low holds the board in reset.');
    L.push('# Inputs: level of GPIO n at cell 100 + n, millivolts at 200 + n. analog_read N -> 0..4095 (ADC pins).');
    L.push('res IN_IO0 100        # IO0: the BOOT button on most dev boards');
    L.push('res IN_IO34 134');
    L.push('res MV_IO34 234');
    L.push('');
    L.push('tag loop');
    L.push('  mov [IO2] $1         # IO2: the LED on most dev boards');
    L.push('  mov [arg0] $500');
    L.push('  cll wait_ms');
    L.push('  mov [IO2] $0');
    L.push('  mov [arg0] $500');
    L.push('  cll wait_ms');
    L.push('  jmp loop');
    return L.join('\n') + '\n';
  }

  // Starting program of a script part: pin cells as named addresses + a loop.
  function scriptTemplate(n, id = 'X1') {
    const L = [];
    L.push(`# ${id}: script part with ${n} pin${n > 1 ? 's' : ''}, running inside the simulation.`);
    L.push('# Pin cells: write 1 = drive high, 0 = drive low, -1 = release (input).');
    for (let i = 0; i < n; i++) L.push(`res P${i} ${i}`);
    L.push('# Input cells (updated before every step): level 0/1 and millivolts.');
    for (let i = 0; i < n; i++) L.push(`res IN${i} ${16 + i}`);
    for (let i = 0; i < n; i++) L.push(`res MV${i} ${32 + i}`);
    L.push('res count 100');
    L.push('');
    L.push('# Waits use simulated time: wait_ms, wait_us, wait_change (until an input changes).');
    L.push('tag loop');
    L.push('  mov [P0] $1           # P0 high');
    L.push('  mov [arg0] $500');
    L.push('  cll wait_ms');
    L.push('  mov [P0] $0           # P0 low');
    L.push('  mov [arg0] $500');
    L.push('  cll wait_ms');
    L.push('  add [count] $1');
    L.push('  mov [arg0] [count]');
    L.push('  cll print            # shows in the console');
    L.push('  jmp loop');
    return L.join('\n') + '\n';
  }
  const LED_COLORS = ['#ff3b30', '#34c759', '#ffcc00', '#0a84ff', '#ff9500', '#f2f2f7', '#bf5af2'];

  // One microcontroller per lab: the ATtiny85 lab (C++ emulator, script parts)
  // or the ESP32 lab (real firmware in QEMU). Set with Schematic.setLab().
  let LAB = 'attiny85';
  const LAB_CHIP = { attiny85: 'mcu', esp32: 'esp32' };
  const LAB_PARTS = { attiny85: (t) => t !== 'esp32', esp32: (t) => t !== 'mcu' && t !== 'script' };

  function defaultEsp32Circuit() {
    return {
      version: 1,
      parts: [
        { id: 'U1', type: 'esp32', x: 0, y: 0, rot: 0 },
        { id: 'R2', type: 'res', x: 200, y: 50, rot: 0, value: '220Ω' },       // IO5: LED follows the button
        { id: 'D2', type: 'led', x: 290, y: 50, rot: 0, color: '#34c759' },
        { id: 'G2', type: 'gnd', x: 350, y: 95, rot: 0 },
        { id: 'SW1', type: 'button', x: 220, y: 110, rot: 0 },                 // IO4: button to GND
        { id: 'G3', type: 'gnd', x: 290, y: 155, rot: 0 },
        { id: 'R1', type: 'res', x: 170, y: 260, rot: 0, value: '220Ω' },      // IO2: the blinking LED
        { id: 'D1', type: 'led', x: 260, y: 260, rot: 0, color: '#0a84ff' },
        { id: 'G1', type: 'gnd', x: 320, y: 305, rot: 0 },
      ],
      wires: [
        { id: 'w1', a: { part: 'U1', term: 'IO2' }, b: { part: 'R1', term: '1' } },
        { id: 'w2', a: { part: 'R1', term: '2' }, b: { part: 'D1', term: 'A' } },
        { id: 'w3', a: { part: 'D1', term: 'K' }, b: { part: 'G1', term: 'GND' } },
        { id: 'w4', a: { part: 'U1', term: 'IO5' }, b: { part: 'R2', term: '1' } },
        { id: 'w5', a: { part: 'R2', term: '2' }, b: { part: 'D2', term: 'A' } },
        { id: 'w6', a: { part: 'D2', term: 'K' }, b: { part: 'G2', term: 'GND' } },
        { id: 'w7', a: { part: 'U1', term: 'IO4' }, b: { part: 'SW1', term: '1' } },
        { id: 'w8', a: { part: 'SW1', term: '2' }, b: { part: 'G3', term: 'GND' } },
      ],
    };
  }

  function defaultCircuit() {
    if (LAB === 'esp32') return defaultEsp32Circuit();
    return {
      version: 1,
      parts: [
        { id: 'U1', type: 'mcu', x: 0, y: 0, rot: 0 },
        { id: 'R1', type: 'res', x: 160, y: 45, rot: 0, value: '220Ω' },
        { id: 'D1', type: 'led', x: 240, y: 45, rot: 0, color: '#ff3b30' },
        { id: 'G1', type: 'gnd', x: 300, y: 90, rot: 0 },
        { id: 'SW1', type: 'button', x: -170, y: -15, rot: 0 },
        { id: 'G2', type: 'gnd', x: -230, y: 30, rot: 0 },
      ],
      wires: [
        { id: 'w1', a: { part: 'U1', term: 'PB0' }, b: { part: 'R1', term: '1' } },
        { id: 'w2', a: { part: 'R1', term: '2' }, b: { part: 'D1', term: 'A' } },
        { id: 'w3', a: { part: 'D1', term: 'K' }, b: { part: 'G1', term: 'GND' } },
        { id: 'w4', a: { part: 'U1', term: 'PB3' }, b: { part: 'SW1', term: '2' } },
        { id: 'w5', a: { part: 'SW1', term: '1' }, b: { part: 'G2', term: 'GND' } },
      ],
    };
  }

  // ------------------------------------------------------------------ editor
  class Schematic {
    constructor(svg, hooks = {}) {
      this.svg = svg;
      this.hooks = hooks;           // onChange(circuit), onLive(), onSelect(sel), onView(view)
      this.c = defaultCircuit();
      this.view = { x: 0, y: 0, k: 1 };
      this.sel = null;              // { kind: 'part'|'wire', id }
      this.pressed = new Set();     // push buttons held down (not saved)
      this.els = new Map();         // part id -> { g, label, dyn }
      this.wireEls = new Map();     // wire id -> { path, hit }
      this.result = null;           // last solver result
      this.drag = null;
      this.pending = null;          // click-click wiring
      this.placing = null;          // part being dragged in from the palette
      this.tool = 'move';           // 'move': edit · 'hand': operate buttons/switches/pots
      this.col = readColors();
      this._build();
      this.setTool('move');
      this._bind();
    }

    // ---------------------------------------------------------- public API
    load(circuit) {
      const ok = circuit && Array.isArray(circuit.parts) && Array.isArray(circuit.wires);
      this.c = ok ? structuredClone(circuit) : defaultCircuit();
      const before = this.c.parts.length;
      this.c.parts = this.c.parts.filter((p) => DEFS[p.type] && LAB_PARTS[LAB](p.type));
      if (this.c.parts.length < before)
        this.hooks.onNotice?.(`Parts that belong to the other lab were left out (one microcontroller per lab)`);
      const ids = new Set(this.c.parts.map((p) => p.id));
      this.c.wires = this.c.wires.filter((w) => ids.has(w.a?.part) && ids.has(w.b?.part));
      this.sel = null;
      this.pressed.clear();
      this.render();
      if (ok && this.c.view) { this.view = { ...this.c.view }; this._applyView(); } else this.fit();
      this.hooks.onSelect?.(null);
      if (!ok) this._changed();
    }

    toJSON() {
      const wires = this.c.wires.map(({ id, a, b }) => ({ id, a, b }));   // drop internal tags
      const parts = this.c.parts.filter((p) => !p._placing);
      return { version: 1, parts, wires, view: { ...this.view } };
    }

    setTool(tool) {
      this.tool = tool === 'hand' ? 'hand' : 'move';
      this.svg.classList.toggle('tool-move', this.tool === 'move');
      this.svg.classList.toggle('tool-hand', this.tool === 'hand');
      this.pending = null;
      this.temp?.setAttribute('d', '');
      this.hooks.onTool?.(this.tool);
    }

    // re-read --sig-* colours (after a theme change)
    refreshColors() {
      this.col = readColors();
      this.render();
    }

    // ---- placing a part dragged from the palette (client coordinates)
    isOver(cx, cy) {
      const r = this.svg.getBoundingClientRect();
      return cx >= r.left && cx <= r.right && cy >= r.top && cy <= r.bottom;
    }
    clientToWorld(cx, cy) {
      const r = this.svg.getBoundingClientRect();
      return this._toWorld(cx - r.left, cy - r.top);
    }
    beginPlace(type, cx, cy) {
      if (this.placing || !DEFS[type] || !this._canAdd(type)) return;
      const [wx, wy] = this.clientToWorld(cx, cy);
      const p = this._newPart(type, snap(wx), snap(wy));
      p._placing = true;
      this.c.parts.push(p);
      this.placing = p.id;
      this.render();
    }
    movePlace(cx, cy) {
      const p = this.placing && this.part(this.placing);
      if (!p) return;
      const [wx, wy] = this.clientToWorld(cx, cy);
      const nx = snap(wx), ny = snap(wy);
      if (nx !== p.x || ny !== p.y) { p.x = nx; p.y = ny; this._updateGeometry(p.id); }
    }
    commitPlace() {
      const p = this.placing && this.part(this.placing);
      this.placing = null;
      if (!p) return;
      delete p._placing;
      this.render();
      this.select({ kind: 'part', id: p.id });
      this._changed();
      this.hooks.onLive?.();
    }
    cancelPlace() {
      if (!this.placing) return;
      this.c.parts = this.c.parts.filter((q) => q.id !== this.placing);
      this.placing = null;
      this.render();
    }

    _canAdd(type) {
      if (!LAB_PARTS[LAB](type)) {
        this.hooks.onNotice?.(LAB === 'esp32' ? 'The ESP32 lab runs one ESP32: switch to the ATtiny85 lab for that chip and script parts'
          : 'The ATtiny85 lab runs one ATtiny85: switch to the ESP32 lab to run ESP32 firmware');
        return false;
      }
      if (type === LAB_CHIP[LAB] && this.c.parts.some((p) => p.type === type)) {
        this.hooks.onNotice?.(`There is already ${type === 'mcu' ? 'an ATtiny85' : 'an ESP32'} (one microcontroller per lab)`);
        return false;
      }
      return true;
    }

    _newPart(type, x, y) {
      const d = DEFS[type];
      const p = { id: this._nextId(d.prefix), type, x, y, rot: 0 };
      if (type === 'led') p.color = LED_COLORS[this.c.parts.filter((q) => q.type === 'led').length % LED_COLORS.length];
      if (type === 'res') p.value = '220Ω';
      if (type === 'pot') p.pos = 0.5;
      if (type === 'switch') p.on = false;
      if (type === 'script') { p.pins = 4; p.name = 'script'; p.code = scriptTemplate(4, p.id); }
      if (type === 'esp32') p.code = esp32Template(p.id);
      return p;
    }

    // Change the pin count of a script part (wires to removed pins go away;
    // an untouched template is regenerated for the new count).
    setPins(id, n) {
      const p = this.part(id);
      if (!p || p.type !== 'script') return;
      n = clamp(Math.round(n) || 1, 1, 16);
      if (p.code === scriptTemplate(p.pins, p.id)) p.code = scriptTemplate(n, p.id);
      p.pins = n;
      this.c.wires = this.c.wires.filter((w) => [w.a, w.b].every((e) => e.part !== id || Number(e.term.slice(1)) < n));
      this.render();
      this._changed();
      this.hooks.onLive?.();
    }

    add(type) {
      const d = DEFS[type];
      if (!d || !this._canAdd(type)) return;
      const r = this.svg.getBoundingClientRect();
      // place at the view centre, nudged so stacked additions don't overlap
      const [cx, cy] = this._toWorld(r.width / 2, r.height / 2);
      let x = snap(cx), y = snap(cy);
      while (this.c.parts.some((p) => Math.abs(p.x - x) < 30 && Math.abs(p.y - y) < 30)) { x += 40; y += 30; }
      const p = this._newPart(type, x, y);
      this.c.parts.push(p);
      this.render();
      this.select({ kind: 'part', id: p.id });
      this._changed();
    }

    part(id) { return this.c.parts.find((p) => p.id === id); }
    wire(id) { return this.c.wires.find((w) => w.id === id); }

    setProp(id, key, value) {
      const p = this.part(id);
      if (!p) return;
      p[key] = value;
      this.render();
      this._changed();
      this.hooks.onLive?.();
    }

    deleteSelected() {
      if (!this.sel) return;
      if (this.sel.kind === 'wire') this.c.wires = this.c.wires.filter((w) => w.id !== this.sel.id);
      else {
        const p = this.part(this.sel.id);
        if (!p) return;
        this.c.parts = this.c.parts.filter((q) => q.id !== p.id);
        this.c.wires = this.c.wires.filter((w) => w.a.part !== p.id && w.b.part !== p.id);
        this.pressed.delete(p.id);
      }
      this.select(null);
      this.render();
      this._changed();
      this.hooks.onLive?.();
    }

    rotateSelected() {
      if (this.sel?.kind !== 'part') return;
      const p = this.part(this.sel.id);
      if (!p || geo(p).fixedRot) return;
      p.rot = ((p.rot || 0) + 90) % 360;
      this.render();
      this._changed();
    }

    clear() {
      this.c.parts = this.c.parts.filter((p) => p.type === LAB_CHIP[LAB]);
      this.c.wires = [];
      this.select(null);
      this.render();
      this._changed();
      this.hooks.onLive?.();
    }

    select(sel) {
      this.sel = sel;
      this._drawSelection();
      for (const [id, w] of this.wireEls) w.path.classList.toggle('sel', sel?.kind === 'wire' && sel.id === id);
      this.hooks.onSelect?.(sel);
    }

    cancel() {
      this.pending = null;
      this.temp.setAttribute('d', '');
      this.select(null);
    }

    zoomBy(f, sx, sy) {
      const r = this.svg.getBoundingClientRect();
      if (sx === undefined) { sx = r.width / 2; sy = r.height / 2; }
      const k = clamp(this.view.k * f, 0.2, 5);
      this.view.x = sx - (sx - this.view.x) * (k / this.view.k);
      this.view.y = sy - (sy - this.view.y) * (k / this.view.k);
      this.view.k = k;
      this._applyView();
    }

    fit() {
      const r = this.svg.getBoundingClientRect();
      if (!r.width) return;
      let x0 = Infinity, y0 = Infinity, x1 = -Infinity, y1 = -Infinity;
      for (const p of this.c.parts) {
        const [bx, by, bw, bh] = geo(p).box;
        for (const [cx, cy] of [[bx, by], [bx + bw, by], [bx, by + bh], [bx + bw, by + bh]]) {
          const [rx, ry] = rot(cx, cy, p.rot || 0);
          x0 = Math.min(x0, p.x + rx); x1 = Math.max(x1, p.x + rx);
          y0 = Math.min(y0, p.y + ry); y1 = Math.max(y1, p.y + ry);
        }
      }
      const pad = 50;
      const k = clamp(Math.min(r.width / (x1 - x0 + 2 * pad), r.height / (y1 - y0 + 2 * pad)), 0.3, 2.2);
      this.view = { k, x: r.width / 2 - ((x0 + x1) / 2) * k, y: r.height / 2 - ((y0 + y1) / 2) * k };
      this._applyView();
    }

    // ---------------------------------------------------------------- DOM
    _build() {
      const svg = this.svg;
      svg.replaceChildren();
      const defs = S('defs', {}, svg);
      this.defs = defs;
      const pat = S('pattern', { id: 'sch-grid', width: GRID * 2, height: GRID * 2, patternUnits: 'userSpaceOnUse' }, defs);
      S('circle', { cx: 0, cy: 0, r: 1.1, class: 'grid-dot' }, pat);
      S('circle', { cx: GRID * 2, cy: 0, r: 1.1, class: 'grid-dot' }, pat);
      S('circle', { cx: 0, cy: GRID * 2, r: 1.1, class: 'grid-dot' }, pat);
      S('circle', { cx: GRID * 2, cy: GRID * 2, r: 1.1, class: 'grid-dot' }, pat);
      this.cam = S('g', {}, svg);
      this.bg = S('rect', { x: -20000, y: -20000, width: 40000, height: 40000, fill: 'url(#sch-grid)', class: 'bg' }, this.cam);
      this.gWires = S('g', {}, this.cam);
      this.gParts = S('g', {}, this.cam);
      this.gLabels = S('g', { 'pointer-events': 'none' }, this.cam);
      this.gOver = S('g', { 'pointer-events': 'none' }, this.cam);
      this.selBox = S('rect', { class: 'selbox', visibility: 'hidden', rx: 4 }, this.gOver);
      this.temp = S('path', { class: 'wire temp', d: '' }, this.gOver);
      this._applyView();
    }

    _applyView() {
      const { x, y, k } = this.view;
      this.cam.setAttribute('transform', `translate(${x.toFixed(2)} ${y.toFixed(2)}) scale(${k.toFixed(4)})`);
      this.hooks.onView?.(this.view);
    }

    render() {
      this.gWires.replaceChildren();
      this.gParts.replaceChildren();
      this.gLabels.replaceChildren();
      for (const n of [...this.defs.querySelectorAll('radialGradient')]) n.remove();
      this.els.clear();
      this.wireEls.clear();
      for (const p of this.c.parts) this._drawPart(p);
      this._tagWireNets();
      this._placed = [];
      for (const w of this.c.wires) this._drawWire(w);
      this._placed = null;
      this._drawJunctions();
      this._drawSelection();
      if (this.result) this._paint(this.result, true);
    }

    // wires that touch the same terminals belong to one net (may overlap freely)
    _tagWireNets() {
      const par = new Map();
      const f = (k) => { while (par.has(k) && par.get(k) !== k) k = par.get(k); return k; };
      for (const w of this.c.wires) {
        const a = w.a.part + ':' + w.a.term, b = w.b.part + ':' + w.b.term;
        if (!par.has(a)) par.set(a, a);
        if (!par.has(b)) par.set(b, b);
        par.set(f(a), f(b));
      }
      for (const w of this.c.wires) w._net = f(w.a.part + ':' + w.a.term);
    }

    termPos(partId, term) {
      const p = this.part(partId);
      if (!p) return null;
      const t = geo(p).terms.find((q) => q.n === term);
      if (!t) return null;
      const [rx, ry] = rot(t.x, t.y, p.rot || 0);
      return [p.x + rx, p.y + ry];
    }

    // simple elbow, used for the wire being drawn
    _route(a, b) {
      const [ax, ay] = a, [bx, by] = b;
      if (Math.abs(ax - bx) < 0.5 || Math.abs(ay - by) < 0.5) return `M${ax} ${ay} L${bx} ${by}`;
      const mx = snap((ax + bx) / 2);
      return `M${ax} ${ay} H${mx} V${by} H${bx}`;
    }

    // direction a terminal faces (away from its part), after rotation
    termDir(partId, term) {
      const p = this.part(partId);
      const t = geo(p).terms.find((q) => q.n === term);
      const [dx, dy] = Math.abs(t.x) >= Math.abs(t.y) ? [Math.sign(t.x) || 1, 0] : [0, Math.sign(t.y) || 1];
      return rot(dx, dy, p.rot || 0);
    }

    _obstacles() {
      return this.c.parts.map((p) => {
        const [bx, by, bw, bh] = geo(p).box;
        const q = [[bx, by], [bx + bw, by + bh]].map(([x, y]) => rot(x, y, p.rot || 0));
        const big = !!DEFS[p.type].big;
        const shrink = big ? 0 : 4;                // terminals sit on the box edge
        return {
          x0: p.x + Math.min(q[0][0], q[1][0]) + shrink, x1: p.x + Math.max(q[0][0], q[1][0]) - shrink,
          y0: p.y + Math.min(q[0][1], q[1][1]) + shrink, y1: p.y + Math.max(q[0][1], q[1][1]) - shrink,
          w: big ? 5000 : 400, big,
        };
      }).concat(this._labelBoxes());
    }

    // rough boxes of the part labels: wires avoid them when they can (light cost)
    _labelBoxes() {
      const out = [];
      for (const p of this.c.parts) {
        if (p.type === 'mcu' || p.type === 'gnd' || p.type === 'vcc') continue;
        const by = geo(p).box[1];
        if (p.type === 'script' || p.type === 'esp32') continue;   // label sits inside its own box
        const text = p.type === 'res' ? `${p.id} ${p.value || '220Ω'}` : p.type === 'pot' ? `${p.id} 100% · 5.00 V` : p.id;
        const tw = text.length * 6.2, lines = (p.type === 'pot' || p.type === 'switch') ? 2 : 1;
        if ((p.rot || 0) % 180 !== 0) out.push({ x0: p.x + 24, x1: p.x + 24 + tw, y0: p.y - 14, y1: p.y - 2 + (lines - 1) * 12, w: 60 });
        else out.push({ x0: p.x - tw / 2, x1: p.x + tw / 2, y0: p.y + by - 15 - (lines - 1) * 11, y1: p.y + by - 4, w: 60 });
      }
      return out;
    }

    // Manhattan route: leave each terminal outwards, then pick the cheapest of
    // a few candidate shapes (length + heavy penalty for crossing a part).
    _routeWire(w) {
      const a = this.termPos(w.a.part, w.a.term), b = this.termPos(w.b.part, w.b.term);
      const da = this.termDir(w.a.part, w.a.term), db = this.termDir(w.b.part, w.b.term);
      const ST = 20;
      const A = [a[0] + da[0] * ST, a[1] + da[1] * ST], B = [b[0] + db[0] * ST, b[1] + db[1] * ST];
      const obs = this._obstacles();
      // candidate lanes: around the middle and around the chip, a few apart
      const mx = snap((A[0] + B[0]) / 2), my = snap((A[1] + B[1]) / 2);
      const xs = [mx, mx - 10, mx + 10, mx - 20, mx + 20], ys = [my, my - 10, my + 10, my - 20, my + 20];
      for (const o of obs) if (o.big) for (const g of [20, 30, 40, 50]) { xs.push(o.x0 - g, o.x1 + g); ys.push(o.y0 - g, o.y1 + g); }
      const placed = this._placed || [];
      const terms = [];   // other terminals: passing over one looks like a connection
      for (const p of this.c.parts)
        for (const t of geo(p).terms) {
          if ((p.id === w.a.part && t.n === w.a.term) || (p.id === w.b.part && t.n === w.b.term)) continue;
          terms.push(this.termPos(p.id, t.n));
        }
      const cands = [[a, b], [a, A, [B[0], A[1]], B, b], [a, A, [A[0], B[1]], B, b]];
      for (const x of xs) cands.push([a, A, [x, A[1]], [x, B[1]], B, b]);
      for (const y of ys) cands.push([a, A, [A[0], y], [B[0], y], B, b]);
      let best = null, bestCost = Infinity;
      for (const c of cands) {
        let cost = 0, ok = true, prev = null;
        for (let i = 1; i < c.length; i++) {
          const [x0, y0] = c[i - 1], [x1, y1] = c[i];
          if (x0 !== x1 && y0 !== y1) { ok = false; break; }   // diagonal: not Manhattan
          cost += Math.abs(x1 - x0) + Math.abs(y1 - y0);
          const dir = [Math.sign(x1 - x0), Math.sign(y1 - y0)];
          if (dir[0] || dir[1]) {
            if (prev && dir[0] === -prev[0] && dir[1] === -prev[1]) cost += 60;   // U-turn
            if (prev && (dir[0] !== prev[0] || dir[1] !== prev[1])) cost += 4;    // bend
            prev = dir;
          }
          const lx = Math.min(x0, x1), hx = Math.max(x0, x1), ly = Math.min(y0, y1), hy = Math.max(y0, y1);
          for (const o of obs) if (hx > o.x0 && lx < o.x1 && hy > o.y0 && ly < o.y1) cost += o.w;
          for (const [tx, ty] of terms) if (tx >= lx && tx <= hx && ty >= ly && ty <= hy) cost += 250;
          // running on top of another wire would look like a connection
          for (const q of placed) {
            if (q.net === w._net) continue;
            if (ly === hy && q.ly === q.hy && ly === q.ly && Math.min(hx, q.hx) - Math.max(lx, q.lx) > 1) cost += 300;
            else if (lx === hx && q.lx === q.hx && lx === q.lx && Math.min(hy, q.hy) - Math.max(ly, q.ly) > 1) cost += 300;
          }
        }
        if (ok && cost < bestCost) { bestCost = cost; best = c; }
      }
      // drop duplicate and collinear points
      const pts = [];
      for (const pt of best) {
        const l = pts[pts.length - 1];
        if (l && l[0] === pt[0] && l[1] === pt[1]) continue;
        const m = pts[pts.length - 2];
        if (m && ((m[0] === l[0] && l[0] === pt[0]) || (m[1] === l[1] && l[1] === pt[1]))) pts.pop();
        pts.push(pt);
      }
      if (this._placed) for (let i = 1; i < pts.length; i++) {
        const [x0, y0] = pts[i - 1], [x1, y1] = pts[i];
        this._placed.push({ net: w._net, lx: Math.min(x0, x1), hx: Math.max(x0, x1), ly: Math.min(y0, y1), hy: Math.max(y0, y1) });
      }
      return 'M' + pts.map((q) => `${q[0]} ${q[1]}`).join(' L');
    }

    _drawWire(w) {
      if (!this.termPos(w.a.part, w.a.term) || !this.termPos(w.b.part, w.b.term)) return;
      const d = this._routeWire(w);
      const g = S('g', { 'data-wire': w.id }, this.gWires);
      const path = S('path', { d, class: 'wire' }, g);
      const hit = S('path', { d, class: 'wire-hit' }, g);
      if (this.sel?.kind === 'wire' && this.sel.id === w.id) path.classList.add('sel');
      this.wireEls.set(w.id, { path, hit });
    }

    _drawJunctions() {
      this.gWires.querySelectorAll('.junction').forEach((n) => n.remove());
      const count = new Map();
      for (const w of this.c.wires) for (const e of [w.a, w.b]) { const k = e.part + ':' + e.term; count.set(k, (count.get(k) || 0) + 1); }
      for (const [k, n] of count) {
        if (n < 2) continue;
        const [pid, t] = k.split(':');
        const pos = this.termPos(pid, t);
        if (pos) S('circle', { cx: pos[0], cy: pos[1], r: 3.5, class: 'junction' }, this.gWires);
      }
    }

    _updateGeometry(partId) {
      const p = this.part(partId);
      const e = this.els.get(partId);
      if (!p || !e) return;
      e.g.setAttribute('transform', `translate(${p.x} ${p.y}) rotate(${p.rot || 0})`);
      e.label.setAttribute('transform', `translate(${p.x} ${p.y})`);
      for (const w of this.c.wires) {
        if (w.a.part !== partId && w.b.part !== partId) continue;
        const we = this.wireEls.get(w.id);
        const d = this._routeWire(w);
        we.path.setAttribute('d', d);
        we.hit.setAttribute('d', d);
      }
      this._drawJunctions();
      this._drawSelection();
    }

    _drawSelection() {
      const box = this.selBox;
      if (this.sel?.kind !== 'part') { box.setAttribute('visibility', 'hidden'); return; }
      const p = this.part(this.sel.id);
      if (!p) { box.setAttribute('visibility', 'hidden'); return; }
      const [bx, by, bw, bh] = geo(p).box;
      const pts = [[bx, by], [bx + bw, by + bh]].map(([x, y]) => rot(x, y, p.rot || 0));
      const x0 = Math.min(pts[0][0], pts[1][0]) - 6, y0 = Math.min(pts[0][1], pts[1][1]) - 6;
      box.setAttribute('x', p.x + x0);
      box.setAttribute('y', p.y + y0);
      box.setAttribute('width', Math.abs(pts[1][0] - pts[0][0]) + 12);
      box.setAttribute('height', Math.abs(pts[1][1] - pts[0][1]) + 12);
      box.setAttribute('visibility', 'visible');
    }

    // --------------------------------------------------------- part drawing
    _drawPart(p) {
      const d = geo(p);
      const g = S('g', { class: p._placing ? 'part placing' : 'part', 'data-pid': p.id, transform: `translate(${p.x} ${p.y}) rotate(${p.rot || 0})` }, this.gParts);
      const [bx, by, bw, bh] = d.box;
      S('rect', { x: bx, y: by, width: bw, height: bh, class: 'hit' }, g);
      const label = S('g', { transform: `translate(${p.x} ${p.y})` }, this.gLabels);
      const dyn = {};
      const ink = (tag, attrs) => S(tag, { class: 'ink', ...attrs }, g);
      const vertical = (p.rot || 0) % 180 !== 0;
      // label position, kept upright whatever the rotation
      const lab = (text, sub) => {
        const [lx, ly] = vertical ? [26, -4] : [0, by - 6];
        S('text', { x: lx, y: ly, class: 'lbl', 'text-anchor': vertical ? 'start' : 'middle', text }, label);
        if (sub) dyn.sub = S('text', { x: lx, y: ly + (vertical ? 12 : -11), class: 'lbl sub', 'text-anchor': vertical ? 'start' : 'middle', text: sub }, label);
      };

      switch (p.type) {
        case 'mcu': {
          S('rect', { x: -60, y: -75, width: 120, height: 150, rx: 4, class: 'ink body' }, g);
          ink('path', { d: 'M-10 -75 a10 10 0 0 0 20 0' });
          S('text', { x: 0, y: 0, class: 'chipname', transform: 'rotate(-90)', 'text-anchor': 'middle', 'dominant-baseline': 'central', text: 'ATtiny85' }, g);
          S('text', { x: 0, y: -84, class: 'lbl', 'text-anchor': 'middle', text: p.id }, label);
          dyn.pins = {};
          for (const t of MCU_PINS) {
            const left = t.x < 0;
            const stub = S('line', { x1: t.x, y1: t.y, x2: left ? -60 : 60, y2: t.y, class: 'stub' }, g);
            S('text', { x: left ? -66 : 66, y: t.y - 4, class: 'pinnum', 'text-anchor': left ? 'end' : 'start', text: t.num }, g);
            const ix = left ? -55 : 55, anchor = left ? 'start' : 'end';
            S('text', { x: ix, y: t.y - 3, class: 'pinname', 'text-anchor': anchor, text: t.n }, g);
            if (t.n.startsWith('PB')) {
              const st = S('text', { x: ix, y: t.y + 7, class: 'pinstate', 'text-anchor': anchor, text: '' }, g);
              const fn = S('text', { x: ix, y: t.y + 15, class: 'pinfn', 'text-anchor': anchor, text: '' }, g);
              dyn.pins[t.n] = { stub, st, fn, n: Number(t.n[2]) };
            } else {
              stub.style.stroke = t.n === 'VCC' ? this.col.high : this.col.low;
            }
          }
          break;
        }
        case 'led': {
          const gid = `glow-${p.id}`;
          const rg = S('radialGradient', { id: gid }, this.defs);
          S('stop', { offset: '0', 'stop-color': p.color, 'stop-opacity': 0.95 }, rg);
          S('stop', { offset: '0.45', 'stop-color': p.color, 'stop-opacity': 0.45 }, rg);
          S('stop', { offset: '1', 'stop-color': p.color, 'stop-opacity': 0 }, rg);
          dyn.glow = S('circle', { cx: 0, cy: 0, r: 30, fill: `url(#${gid})`, opacity: 0, 'pointer-events': 'none' }, g);
          ink('path', { d: 'M-30 0 H-9 M9 0 H30 M9 -9 V9' });
          dyn.body = S('path', { d: 'M-9 -9 L-9 9 L9 0 Z', class: 'ink ledbody', fill: mix(this.col.ledOff, p.color, 0.25) }, g);
          dyn.body.style.stroke = p.color;
          ink('path', { d: 'M1 -12 L7 -19 M4 -19 H7 V-16 M7 -11 L13 -18 M10 -18 H13 V-15', class: 'ink thin' });
          lab(p.id);
          dyn.warn = S('text', { x: 0, y: 26, class: 'warn', 'text-anchor': 'middle', text: '' }, label);
          break;
        }
        case 'res':
          ink('path', { d: 'M-30 0 H-18 L-15 -6 L-9 6 L-3 -6 L3 6 L9 -6 L15 6 L18 0 H30' });
          lab(`${p.id} ${p.value || '220Ω'}`);   // one line: resistors often sit 30 apart
          break;
        case 'button': {
          ink('path', { d: 'M-30 0 H-14 M14 0 H30' });
          S('circle', { cx: -14, cy: 0, r: 2.5, class: 'ink dotfill' }, g);
          S('circle', { cx: 14, cy: 0, r: 2.5, class: 'ink dotfill' }, g);
          const act = S('g', { 'data-act': p.id, class: 'act' }, g);
          S('rect', { x: -20, y: -34, width: 40, height: 30, class: 'hit' }, act);
          dyn.plunger = S('g', {}, act);
          S('path', { d: 'M-17 -9 H17 M0 -9 V-22', class: 'ink' }, dyn.plunger);
          dyn.cap = S('rect', { x: -9, y: -29, width: 18, height: 7, rx: 2, class: 'ink cap' }, dyn.plunger);
          lab(p.id);
          break;
        }
        case 'switch': {
          ink('path', { d: 'M-30 0 H-14 M14 0 H30' });
          S('circle', { cx: -14, cy: 0, r: 2.5, class: 'ink dotfill' }, g);
          S('circle', { cx: 14, cy: 0, r: 2.5, class: 'ink dotfill' }, g);
          const act = S('g', { 'data-act': p.id, class: 'act' }, g);
          S('rect', { x: -18, y: -22, width: 36, height: 26, class: 'hit' }, act);
          dyn.lever = S('line', { x1: -14, y1: 0, x2: 13, y2: p.on ? -2 : -13, class: 'ink lever' }, act);
          lab(p.id, p.on ? 'ON' : 'OFF');
          break;
        }
        case 'pot': {
          g.classList.add('knob');
          ink('path', { d: 'M-30 0 H-18 L-15 -6 L-9 6 L-3 -6 L3 6 L9 -6 L15 6 L18 0 H30' });
          ink('path', { d: 'M0 30 V10 M-4 15 L0 9 L4 15' });
          lab(p.id, `${Math.round((p.pos ?? 0.5) * 100)}%`);
          break;
        }
        case 'script': {
          const [y0, y1] = d.body;
          S('rect', { x: -50, y: y0, width: 100, height: y1 - y0, rx: 6, class: 'ink body' }, g);
          S('line', { x1: -50, y1: y0 + 26, x2: 50, y2: y0 + 26, class: 'ink thin' }, g);
          dyn.title = S('text', { x: 0, y: y0 + 12, class: 'scrname', 'text-anchor': 'middle', text: (p.name || 'script').slice(0, 14) }, g);
          dyn.status = S('text', { x: 0, y: y0 + 22, class: 'scrstatus', 'text-anchor': 'middle', text: '…' }, g);
          S('text', { x: 0, y: y0 - 6, class: 'lbl', 'text-anchor': 'middle', text: p.id }, label);
          dyn.pins = [];
          for (const t of d.terms) {
            const left = t.x < 0;
            const stub = S('line', { x1: t.x, y1: t.y, x2: left ? -50 : 50, y2: t.y, class: 'stub' }, g);
            S('text', { x: left ? -45 : 45, y: t.y + 3.5, class: 'pinname', 'text-anchor': left ? 'start' : 'end', text: t.n }, g);
            dyn.pins.push(stub);
          }
          break;
        }
        case 'esp32': {
          const [y0, y1] = d.body;
          S('rect', { x: -110, y: y0, width: 220, height: y1 - y0, rx: 4, class: 'ink body' }, g);
          S('rect', { x: -110, y: y0, width: 220, height: 56, class: 'ink antenna' }, g);
          ink('path', { d: 'M-80 -170 V-196 H-60 V-176 H-40 V-196 H-20 V-176 H0 V-196 H20 V-176 H40 V-196 H60 V-176 H80 V-196', class: 'ink thin' });
          S('text', { x: 0, y: y0 + 68, class: 'pinnum', 'text-anchor': 'middle', text: 'antenna keep-out' }, g);
          dyn.title = S('text', { x: 0, y: -6, class: 'scrname', 'text-anchor': 'middle', text: 'ESP32-WROOM-32' }, g);
          dyn.status = S('text', { x: 0, y: 7, class: 'scrstatus', 'text-anchor': 'middle', text: '…' }, g);
          S('text', { x: 0, y: 19, class: 'pinnum', 'text-anchor': 'middle', text: LAB === 'esp32' ? '3.3 V · firmware (QEMU)' : '3.3 V · mmcode' }, g);
          S('text', { x: 0, y: y0 - 6, class: 'lbl', 'text-anchor': 'middle', text: p.id }, label);
          dyn.pins = [];
          for (const q of d.deco) {
            const off = q.g === 'nc' || q.g === 'flash';
            const x2 = q.side === 'L' ? -110 : q.side === 'R' ? 110 : q.x;
            const y2 = q.side === 'B' ? y1 : q.y;
            const stub = S('line', { x1: q.x, y1: q.y, x2, y2, class: 'stub' + (off ? ' off' : '') }, g);
            if (q.g === 'gnd') stub.style.stroke = this.col.low;
            else if (q.g === '3v3') stub.style.stroke = this.col.high;
            else if (typeof q.g === 'number') dyn.pins[q.g] = stub;
            const cls = 'pinname' + (off ? ' off' : ESP32_INPUT_ONLY.has(q.g) ? ' inonly' : '');
            if (q.side === 'B') {
              S('text', { x: q.x + 3.5, y: y1 - 6, class: cls, transform: `rotate(-90 ${q.x + 3.5} ${y1 - 6})`, 'text-anchor': 'start', text: q.label }, g);
              S('text', { x: q.x, y: q.y + 14, class: 'pinnum', 'text-anchor': 'middle', text: q.no }, g);
            } else {
              const left = q.side === 'L';
              S('text', { x: left ? -104 : 104, y: q.y + 3.5, class: cls, 'text-anchor': left ? 'start' : 'end', text: q.label }, g);
              S('text', { x: left ? -114 : 114, y: q.y - 4, class: 'pinnum', 'text-anchor': left ? 'end' : 'start', text: q.no }, g);
            }
          }
          break;
        }
        case 'vcc':
          ink('path', { d: 'M0 20 V2 M-12 2 H12' });
          S('text', { x: 0, y: -6, class: 'lbl power', 'text-anchor': 'middle', text: 'VCC' }, g);
          break;
        case 'gnd':
          ink('path', { d: 'M0 -20 V-4 M-12 -4 H12 M-7 2 H7 M-2.5 8 H2.5' });
          break;
        default: break;
      }

      for (const t of d.terms) {
        S('circle', { cx: t.x, cy: t.y, r: 3, class: 'term' }, g);
        S('circle', { cx: t.x, cy: t.y, r: 8, class: 'term-hit', 'data-part': p.id, 'data-term': t.n }, g)
          .appendChild(S('title', { text: `${p.id}.${t.n}` }));
      }
      this.els.set(p.id, { g, label, dyn });
    }

    _setPressed(id, on) {
      if (on) this.pressed.add(id); else this.pressed.delete(id);
      const e = this.els.get(id);
      if (e?.dyn.plunger) {
        e.dyn.plunger.setAttribute('transform', on ? 'translate(0 6)' : '');
        e.dyn.cap.classList.toggle('on', on);
      }
      this.hooks.onLive?.();
    }

    // ------------------------------------------------------------- solver
    // sim: emulator state (pins). Returns pin drives for the chip, link
    // groups, net states, LED brightness and warnings, and paints them.
    update(sim) {
      const r = this.solve(sim);
      this.result = r;
      this._paint(r, false);
      return r;
    }

    solve(sim) {
      const vcc = sim?.vcc ?? 5;
      const pins = sim?.pins ?? [];
      const parent = new Map();
      const find = (k) => { let r = k; while (parent.get(r) !== r) r = parent.get(r); let n = k; while (parent.get(n) !== r) { const nx = parent.get(n); parent.set(n, r); n = nx; } return r; };
      const union = (a, b) => { const ra = find(a), rb = find(b); if (ra !== rb) parent.set(ra, rb); };
      const K = (p, t) => p + ':' + t;
      for (const p of this.c.parts) for (const t of geo(p).terms) parent.set(K(p.id, t.n), K(p.id, t.n));
      const wired = new Set();
      for (const w of this.c.wires) {
        const a = K(w.a.part, w.a.term), b = K(w.b.part, w.b.term);
        if (!parent.has(a) || !parent.has(b)) continue;
        union(a, b); wired.add(a); wired.add(b);
      }
      for (const p of this.c.parts)
        if ((p.type === 'button' && this.pressed.has(p.id)) || (p.type === 'switch' && p.on)) union(K(p.id, '1'), K(p.id, '2'));

      // nets
      const netId = new Map(), nets = [];
      for (const k of parent.keys()) {
        const r = find(k);
        if (!netId.has(r)) { netId.set(r, nets.length); nets.push({ terms: [], wired: false }); }
        const n = nets[netId.get(r)];
        n.terms.push(k);
        if (wired.has(k)) n.wired = true;
      }
      const net = (p, t) => netId.get(find(K(p, t)));

      // resistive edges (resistor, pot ends) between nets
      const edges = [];
      for (const p of this.c.parts)
        if (p.type === 'res' || p.type === 'pot') edges.push([net(p.id, '1'), net(p.id, '2')]);

      // primary sources
      const mcu = this.c.parts.find((p) => p.type === 'mcu');
      const srcs = [];   // { net, v, hi, lo, kind, pin }
      for (const p of this.c.parts) {
        if (p.type === 'vcc') srcs.push({ net: net(p.id, 'VCC'), v: vcc, hi: 1, lo: 0, kind: 'rail' });
        if (p.type === 'gnd') srcs.push({ net: net(p.id, 'GND'), v: 0, hi: 0, lo: 1, kind: 'rail' });
      }
      const devById = new Map((sim?.devices ?? []).map((d) => [d.id, d]));
      const scripts = this.c.parts.filter((p) => geo(p).devPins);      // script parts and boards
      for (const p of scripts) {
        const gd = geo(p);
        for (const r of gd.rails) srcs.push({ net: net(p.id, r.term), v: r.v, hi: r.v > 0 ? 1 : 0, lo: r.v > 0 ? 0 : 1, kind: 'rail' });
        const dv = devById.get(p.id);
        if (!dv) continue;
        for (const { term, idx } of gd.devPins) {
          const dp = dv.pins[idx];                // null = idle pin
          if (dp && dp.out >= 0) srcs.push({ net: net(p.id, term), v: dp.out ? (dv.vcc ?? vcc) : 0, hi: dp.hi, lo: dp.lo, kind: 'dev' });
        }
      }
      if (mcu) {
        srcs.push({ net: net(mcu.id, 'VCC'), v: vcc, hi: 1, lo: 0, kind: 'rail' });
        srcs.push({ net: net(mcu.id, 'GND'), v: 0, hi: 0, lo: 1, kind: 'rail' });
        for (let n = 0; n < 6; n++) {
          const pin = pins[n];
          if (pin?.ddr) srcs.push({ net: net(mcu.id, 'PB' + n), v: pin.level ? vcc : 0, hi: pin.hi, lo: pin.lo, kind: 'pin', pin: n });
        }
      }

      // spread sources: level 3 on their own net, level 2 through resistors
      const spread = (list, contrib) => {
        for (const s of list) {
          const seen = new Set([s.net]);
          contrib[s.net].push({ ...s, lvl: s.lvl ?? 3 });
          const queue = [s.net];
          while (queue.length) {
            const n = queue.shift();
            for (const [a, b] of edges) {
              const o = a === n ? b : b === n ? a : -1;
              if (o < 0 || seen.has(o)) continue;
              seen.add(o);
              contrib[o].push({ ...s, lvl: 2, via: true });
              queue.push(o);
            }
          }
        }
      };
      const resolve = (list) => {
        if (!list.length) return { lvl: 0 };
        const top = Math.max(...list.map((c) => c.lvl));
        const tops = list.filter((c) => c.lvl === top);
        const vmax = Math.max(...tops.map((c) => c.v)), vmin = Math.min(...tops.map((c) => c.v));
        const avg = (f) => tops.reduce((a, c) => a + c[f], 0) / tops.length;
        const st = { lvl: top, v: avg('v'), hi: avg('hi'), lo: avg('lo'), kind: tops.every((c) => c.kind === tops[0].kind) ? tops[0].kind : 'mixed', pins: tops.filter((c) => c.kind === 'pin').map((c) => c.pin) };
        if (vmax - vmin > vcc / 2) {
          if (top === 3) st.short = true;                   // two hard drivers fighting
          else { st.kind = 'analog'; st.hi = st.lo = 0; }   // resistive divider
        }
        if (st.kind === 'analog') { st.hi = st.v / vcc; st.lo = 1 - st.hi; }
        return st;
      };
      const computeStates = (list) => {
        const contrib = nets.map(() => []);
        spread(list, contrib);
        // potentiometer wipers: a divider between the two ends
        const pots = [];
        for (const p of this.c.parts) {
          if (p.type !== 'pot') continue;
          const a = resolve(contrib[net(p.id, '1')]), b = resolve(contrib[net(p.id, '2')]);
          if (!a.lvl && !b.lvl) continue;
          const va = a.lvl ? a.v : b.v, vb = b.lvl ? b.v : a.v;
          const v = va + (vb - va) * (p.pos ?? 0.5);
          pots.push({ net: net(p.id, 'W'), v, hi: v / vcc, lo: 1 - v / vcc, kind: 'analog', lvl: 2 });
        }
        spread(pots, contrib);
        return contrib.map(resolve);
      };
      const states = computeStates(srcs);
      // for chip inputs: what the *outside* drives, ignoring chip outputs
      // (pin-to-pin wiring is handled by the emulator's links)
      const extStates = computeStates(srcs.filter((s) => s.kind !== 'pin' && s.kind !== 'dev'));

      // logic groups: nets joined by wires, closed switches or resistors
      const gp = nets.map((_, i) => i);
      const gfind = (i) => (gp[i] === i ? i : (gp[i] = gfind(gp[i])));
      for (const [a, b] of edges) gp[gfind(a)] = gfind(b);

      const drives = [null, null, null, null, null, null];
      const links = [0, 0, 0, 0, 0, 0];
      const devLinks = {}, devDrives = {};
      // Chip pins and script pins on the same net (or joined by resistors) are
      // linked inside the emulator, which resolves them cycle by cycle.
      const members = new Map();          // logic group -> [{ mcu: n } | { dev: id, i }]
      const addMember = (g, m) => { if (!members.has(g)) members.set(g, []); members.get(g).push(m); };
      if (mcu) for (let n = 0; n < 6; n++) addMember(gfind(net(mcu.id, 'PB' + n)), { mcu: n });
      for (const p of scripts) {
        const gd = geo(p);
        devLinks[p.id] = new Array(gd.n).fill(0);
        devDrives[p.id] = new Array(gd.n).fill(null);
        for (const { term, idx } of gd.devPins) addMember(gfind(net(p.id, term)), { dev: p.id, i: idx });
      }
      let gid = 1;
      for (const list of members.values()) {
        if (list.length < 2) continue;
        for (const m of list) { if (m.dev) devLinks[m.dev][m.i] = gid; else links[m.mcu] = gid; }
        gid++;
      }
      const driveOf = (ni) => {
        const connected = nets[ni].wired || [...nets.keys()].some((j) => gfind(j) === gfind(ni) && nets[j].wired && j !== ni);
        if (!connected) return null;                       // free pin: manual control
        const s = extStates[ni];
        if (!s.lvl) return { drive: 'float', volts: 0 };
        if (s.short) return { drive: 'low', volts: 0 };
        if (s.kind === 'analog') return { drive: 'analog', volts: Math.round(s.v * 100) / 100 };
        return { drive: s.v >= vcc / 2 ? 'high' : 'low', volts: s.v };
      };
      if (mcu) for (let n = 0; n < 6; n++) drives[n] = driveOf(net(mcu.id, 'PB' + n));
      for (const p of scripts) for (const { term, idx } of geo(p).devPins) devDrives[p.id][idx] = driveOf(net(p.id, term));

      // LEDs
      const leds = {}, warnings = [];
      // 3.3 V boards: more than VDD + 0.3 V on a pin damages them (ESP32 datasheet, table 13)
      const overSeen = new Set();
      for (const p of scripts) {
        if (p.type !== 'esp32') continue;
        for (const term of [...geo(p).devPins.map((d) => d.term), '3V3']) {
          const ni = net(p.id, term), st = states[ni];
          if (st.lvl && !st.short && st.v > 3.6 && !overSeen.has(ni)) {
            overSeen.add(ni);
            warnings.push(`${p.id}.${term}: ${st.v.toFixed(1)} V on a 3.3 V ESP32 pin (max 3.6 V) — use a level shifter or divider`);
          }
        }
      }
      for (const p of this.c.parts) {
        if (p.type !== 'led') continue;
        const a = states[net(p.id, 'A')], k = states[net(p.id, 'K')];
        let b = 0, warn = '';
        if (a.lvl >= 2 && k.lvl >= 2 && !a.short && !k.short) {
          if (a.kind === 'analog' || k.kind === 'analog') b = clamp((a.v - k.v - 1.8) / (vcc - 1.8), 0, 1);
          else b = clamp(a.hi * k.lo, 0, 1);
          if (a.lvl === 3 && k.lvl === 3 && b > 0) { warn = 'no resistor!'; warnings.push(`${p.id}: LED without series resistor (would burn out)`); }
        }
        leds[p.id] = { b, warn };
      }
      states.forEach((s, i) => {
        if (s.short) warnings.push(`Short circuit: ${nets[i].terms.map((t) => t.replace(':', '.')).slice(0, 4).join(', ')}`);
      });
      return { nets, netOf: (p, t) => net(p, t), states, drives, links, devLinks, devDrives, leds, warnings, vcc };
    }

    // paint wire colours, LEDs, chip pins
    _paint(r, force) {
      const { high, low, short } = this.col;
      const colorOf = (s) => {
        if (!s || !s.lvl) return '';
        if (s.short) return short;
        if (s.kind === 'analog') return mix(low, high, clamp(s.v / r.vcc, 0, 1));
        return mix(low, high, clamp(Math.round(s.hi * 20) / 20, 0, 1));
      };
      for (const w of this.c.wires) {
        const we = this.wireEls.get(w.id);
        if (!we) continue;
        const s = r.states[r.netOf(w.a.part, w.a.term)];
        const col = colorOf(s);
        if (force || we.path._col !== col) { we.path.style.stroke = col; we.path._col = col; }
        const dash = s?.short ? '5 4' : '';
        if (we.path.getAttribute('stroke-dasharray') !== dash) we.path.setAttribute('stroke-dasharray', dash);
      }
      for (const p of this.c.parts) {
        const e = this.els.get(p.id);
        if (!e) continue;
        if (p.type === 'led') {
          const L = r.leds[p.id] || { b: 0, warn: '' };
          const v = Math.round(Math.pow(L.b, 0.55) * 50) / 50;
          if (force || e.dyn._v !== v) {
            e.dyn._v = v;
            e.dyn.body.setAttribute('fill', mix(this.col.ledOff, p.color, 0.22 + 0.78 * v));
            e.dyn.glow.setAttribute('opacity', (0.95 * v).toFixed(2));
            e.dyn.glow.setAttribute('r', (18 + 20 * v).toFixed(0));
          }
          if (e.dyn.warn.textContent !== L.warn) e.dyn.warn.textContent = L.warn;
        }
        if (p.type === 'pot' && e.dyn.sub && r.states) {
          const s = r.states[r.netOf(p.id, 'W')];
          const t = `${Math.round((p.pos ?? 0.5) * 100)}%` + (s?.lvl ? ` · ${s.v.toFixed(2)} V` : '');
          if (e.dyn.sub.textContent !== t) e.dyn.sub.textContent = t;
        }
      }
    }

    // script parts: pin states and status line (every frame)
    paintDevices(sim, errors) {
      const devs = new Map((sim?.devices ?? []).map((d) => [d.id, d]));
      const { high, low } = this.col;
      for (const p of this.c.parts) {
        const gd = geo(p);
        if (!gd.devPins) continue;
        const e = this.els.get(p.id);
        if (!e) continue;
        const dv = devs.get(p.id);
        const err = errors?.[p.id];
        const st = err ? 'compile error' : !dv ? 'starting…' : dv.status === 'error' ? 'runtime error'
          : dv.status === 'reset' ? 'reset (EN low)' : dv.status;
        if (e.dyn.status.textContent !== st) {
          e.dyn.status.textContent = st;
          e.dyn.status.classList.toggle('bad', !!err || dv?.status === 'error');
        }
        e.dyn.pins.forEach((stub, i) => {
          if (!stub) return;
          const dp = dv?.pins[i];
          let col = '';
          if (dp && dp.out >= 0) col = dp.hi > 0.01 && dp.hi < 0.99 ? mix(low, high, Math.round(dp.hi * 20) / 20) : (dp.out ? high : low);
          if (stub._col !== col) { stub.style.stroke = col; stub._col = col; }
          const input = !dp || dp.out < 0;
          if (stub._in !== input) { stub.classList.toggle('in', input); stub._in = input; }
        });
      }
    }

    // chip pin states (called every frame with the emulator state)
    paintPins(sim) {
      const mcu = this.c.parts.find((p) => p.type === 'mcu');
      const e = mcu && this.els.get(mcu.id);
      if (!e || !sim?.pins) return;
      for (const ref of Object.values(e.dyn.pins)) {
        const p = sim.pins[ref.n];
        const pwm = p.ddr && p.edges > 2 && p.hi > 0.01 && p.hi < 0.99;
        let col, st;
        const { high, low } = this.col;
        if (p.ddr) { col = pwm ? mix(low, high, Math.round(p.hi * 20) / 20) : (p.level ? high : low); st = pwm ? `PWM ${(p.hi * 100).toFixed(0)}%` : `OUT ${p.level}`; }
        else {
          col = '';
          const pull = p.port && p.drive === 'float' && !p.link;
          st = `IN ${p.level}` + (pull ? ' ↑' : '');
        }
        if (ref.stub._col !== col) { ref.stub.style.stroke = col; ref.stub._col = col; ref.stub.classList.toggle('in', !p.ddr); }
        if (ref.st.textContent !== st) ref.st.textContent = st;
        const fn = p.fn || '';
        if (ref.fn.textContent !== fn) ref.fn.textContent = fn;
      }
    }

    // ------------------------------------------------------------- events
    _toWorld(sx, sy) { return [(sx - this.view.x) / this.view.k, (sy - this.view.y) / this.view.k]; }
    _local(e) { const r = this.svg.getBoundingClientRect(); return [e.clientX - r.left, e.clientY - r.top]; }

    _nearestTerm(wx, wy, exclude) {
      let best = null, bd = 12 / Math.min(this.view.k, 1.5);
      for (const p of this.c.parts)
        for (const t of geo(p).terms) {
          if (exclude && exclude.part === p.id && exclude.term === t.n) continue;
          const [x, y] = this.termPos(p.id, t.n);
          const d = Math.hypot(x - wx, y - wy);
          if (d < bd) { bd = d; best = { part: p.id, term: t.n }; }
        }
      return best;
    }

    _connect(a, b) {
      if (!a || !b || (a.part === b.part && a.term === b.term)) return;
      const same = (w) => (w.a.part === a.part && w.a.term === a.term && w.b.part === b.part && w.b.term === b.term)
        || (w.a.part === b.part && w.a.term === b.term && w.b.part === a.part && w.b.term === a.term);
      if (this.c.wires.some(same)) return;
      const n = Math.max(0, ...this.c.wires.map((w) => Number(String(w.id).replace(/\D/g, '')) || 0)) + 1;
      const w = { id: 'w' + n, a: { ...a }, b: { ...b } };
      this.c.wires.push(w);
      this.render();
      this.select({ kind: 'wire', id: w.id });
      this._changed();
      this.hooks.onLive?.();
    }

    _bind() {
      const svg = this.svg;
      svg.addEventListener('pointerdown', (e) => this._down(e));
      svg.addEventListener('pointermove', (e) => this._move(e));
      svg.addEventListener('pointerup', (e) => this._up(e));
      svg.addEventListener('pointercancel', (e) => this._up(e));
      svg.addEventListener('wheel', (e) => this._wheel(e), { passive: false });
      svg.addEventListener('contextmenu', (e) => e.preventDefault());
      new ResizeObserver(() => this.hooks.onView?.(this.view)).observe(svg);
    }

    _down(e) {
      if (e.button === 2) return;
      e.preventDefault();                 // no text selection / native drag while editing
      const [sx, sy] = this._local(e);
      const [wx, wy] = this._toWorld(sx, sy);
      const t = e.target;
      try { this.svg.setPointerCapture(e.pointerId); } catch { /* ignore */ }
      const base = { sx, sy, moved: false };

      // finishing a click-click wire
      if (this.pending) {
        const term = t.closest?.('[data-term]') ? { part: t.dataset.part, term: t.dataset.term } : this._nearestTerm(wx, wy, this.pending);
        const from = this.pending;
        this.pending = null;
        this.temp.setAttribute('d', '');
        if (term) this._connect(from, term);
        this.drag = null;
        return;
      }
      const pan = () => {
        this.drag = { ...base, mode: 'pan', vx: this.view.x, vy: this.view.y };
        this.svg.classList.add('panning');
      };
      if (e.button === 1) return pan();

      // Hand tool: operate parts, drag anything else to pan
      if (this.tool === 'hand') {
        const actEl = t.closest?.('[data-act]');
        if (actEl) {
          const p = this.part(actEl.dataset.act);
          if (p.type === 'button') { this._setPressed(p.id, true); this.drag = { ...base, mode: 'press', id: p.id }; }
          else this.drag = { ...base, mode: 'toggle', id: p.id };
          return;
        }
        const partEl = t.closest?.('[data-pid]');
        const p = partEl && this.part(partEl.dataset.pid);
        if (p?.type === 'pot') { this.drag = { ...base, mode: 'knob', id: p.id, pos0: p.pos ?? 0.5 }; return; }
        return pan();
      }

      // Move tool: select, move, wire
      const termEl = t.closest?.('[data-term]');
      if (termEl) {
        this.drag = { ...base, mode: 'wire', from: { part: termEl.dataset.part, term: termEl.dataset.term } };
        return;
      }
      const partEl = t.closest?.('[data-pid]');
      if (partEl) {
        const p = this.part(partEl.dataset.pid);
        this.select({ kind: 'part', id: p.id });
        this.drag = { ...base, mode: 'move', id: p.id, px: p.x, py: p.y };
        return;
      }
      const wireEl = t.closest?.('[data-wire]');
      if (wireEl) { this.select({ kind: 'wire', id: wireEl.dataset.wire }); this.drag = null; return; }
      this.select(null);
      pan();
    }

    _move(e) {
      const [sx, sy] = this._local(e);
      if (this.pending) {
        const a = this.termPos(this.pending.part, this.pending.term);
        this.temp.setAttribute('d', this._route(a, this._toWorld(sx, sy).map(snap)));
        return;
      }
      const d = this.drag;
      if (!d) return;
      const dx = sx - d.sx, dy = sy - d.sy;
      if (!d.moved && Math.hypot(dx, dy) > 3) d.moved = true;
      if (!d.moved) return;
      switch (d.mode) {
        case 'pan':
          this.view.x = d.vx + dx; this.view.y = d.vy + dy;
          this._applyView();
          break;
        case 'move': {
          const p = this.part(d.id);
          const nx = snap(d.px + dx / this.view.k), ny = snap(d.py + dy / this.view.k);
          if (nx !== p.x || ny !== p.y) { p.x = nx; p.y = ny; this._updateGeometry(p.id); }
          break;
        }
        case 'knob': {                         // drag right/up to turn the pot up
          const p = this.part(d.id);
          const pos = clamp(Math.round((d.pos0 + (dx - dy) / 160) * 100) / 100, 0, 1);
          if (pos !== p.pos) { p.pos = pos; this.hooks.onLive?.(); }
          break;
        }
        case 'wire': {
          const a = this.termPos(d.from.part, d.from.term);
          const [wx, wy] = this._toWorld(sx, sy);
          const near = this._nearestTerm(wx, wy, d.from);
          this.temp.setAttribute('d', this._route(a, near ? this.termPos(near.part, near.term) : [snap(wx), snap(wy)]));
          break;
        }
        default: break;
      }
    }

    _up(e) {
      const d = this.drag;
      this.drag = null;
      this.svg.classList.remove('panning');
      if (!d) return;
      const [sx, sy] = this._local(e);
      switch (d.mode) {
        case 'move': if (d.moved) { this.render(); this._changed(); } break;   // re-route every wire around the new spot
        case 'pan': if (d.moved) this._changed(true); break;
        case 'press': this._setPressed(d.id, false); break;
        case 'knob':
          if (d.moved) { this._changed(); if (this.sel?.id === d.id) this.hooks.onSelect?.(this.sel); }
          break;
        case 'toggle':
          if (!d.moved) { const p = this.part(d.id); p.on = !p.on; this.render(); this._changed(); this.hooks.onLive?.(); this.hooks.onSelect?.(this.sel); }
          break;
        case 'wire': {
          if (!d.moved) {                      // click: continue with click-click wiring
            this.pending = d.from;
            break;
          }
          this.temp.setAttribute('d', '');
          const [wx, wy] = this._toWorld(sx, sy);
          this._connect(d.from, this._nearestTerm(wx, wy, d.from));
          break;
        }
        default: break;
      }
    }

    _wheel(e) {
      e.preventDefault();
      const [sx, sy] = this._local(e);
      const potEl = e.target.closest?.('[data-pid]');
      const pot = potEl && this.part(potEl.dataset.pid);
      if (pot?.type === 'pot' && this.tool === 'hand' && !e.ctrlKey) {   // turn the knob
        pot.pos = clamp(Math.round(((pot.pos ?? 0.5) - Math.sign(e.deltaY) * 0.05) * 100) / 100, 0, 1);
        this._changed();
        this.hooks.onLive?.();
        if (this.sel?.id === pot.id) this.hooks.onSelect?.(this.sel);
        return;
      }
      const f = Math.pow(1.0015, -e.deltaY * (e.deltaMode === 1 ? 33 : 1));
      this.zoomBy(f, sx, sy);
      this._changed(true);
    }

    _nextId(prefix) {
      let n = 1;
      const used = new Set(this.c.parts.map((p) => p.id));
      while (used.has(prefix + n)) n++;
      return prefix + n;
    }

    _changed(viewOnly = false) { this.hooks.onChange?.(this.toJSON(), viewOnly); }
  }

  Schematic.DEFS = DEFS;
  Schematic.scriptTemplate = scriptTemplate;
  Schematic.setLab = (board) => {
    LAB = LAB_PARTS[board] ? board : 'attiny85';
    DEFS.vcc.name = LAB === 'esp32' ? 'VCC (3.3 V)' : 'VCC (+5 V)';
  };
  Schematic.lab = () => LAB;
  Schematic.templateFor = (p) => (p.type === 'esp32' ? esp32Template(p.id) : scriptTemplate(p.pins, p.id));
  Schematic.LED_COLORS = LED_COLORS;
  window.Schematic = Schematic;
})();
