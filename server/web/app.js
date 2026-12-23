'use strict';
// ATtiny85 Lab front end: polls /api/state and renders the workbench.

const $ = (s) => document.querySelector(s);
const SVGNS = 'http://www.w3.org/2000/svg';

const app = {
  snap: null,
  circuitPins: new Set(),   // pins whose input comes from the schematic
  sentPin: {},
  sentDev: {},
  linksAt: 0,
  codeId: null,
  linksKey: undefined,
  checksKey: undefined,
  pinRows: [],
  prevRegs: [],
  prevIo: {},
  prevVars: {},
  disasmPc: -1,
  disasmAt: 0,
  disasmBps: '',
  ioBuilt: false,
  lab: 'attiny85',          // one microcontroller per lab: 'attiny85' or 'esp32'
  uartNext: -1,
};

// ------------------------------------------------------------------ utils
const api = async (path, body) => {
  const opt = body === undefined ? {} : {
    method: 'POST',
    headers: { 'Content-Type': 'application/json', 'X-Lab': '1' },   // the server rejects POSTs without it
    body: JSON.stringify(body),
  };
  const r = await fetch(path, opt);
  return r.json();
};
const hex = (v, w = 2) => v.toString(16).toUpperCase().padStart(w, '0');
const el = (tag, attrs = {}, parent) => {
  const n = tag.startsWith('svg:') ? document.createElementNS(SVGNS, tag.slice(4)) : document.createElement(tag);
  for (const [k, v] of Object.entries(attrs)) {
    if (k === 'text') n.textContent = v;
    else if (k === 'class') n.setAttribute('class', v);
    else n.setAttribute(k, v);
  }
  if (parent) parent.appendChild(n);
  return n;
};

// DOM writers that skip no-op updates: Firefox re-syncs layout (and open
// <select> popups) on every mutation, even when the value is the same.
function setText(node, s) {
  const t = node.firstChild;
  if (t && t.nodeType === 3 && !t.nextSibling) { if (t.data !== s) t.data = s; }   // edit in place
  else if (node.textContent !== s) node.textContent = s;
}
function setAttr(node, k, v) { v = String(v); if (node.getAttribute(k) !== v) node.setAttribute(k, v); }
function setClass(node, c) { if (node.getAttribute('class') !== c) node.setAttribute('class', c); }
function setHidden(node, h) { if (node.hidden !== h) node.hidden = h; }

// Never touch a <select> the user is interacting with. Focus alone is not a
// reliable signal (Firefox does not always focus a <select> on click), so we
// also track the pointer and keep it "busy" for a moment after it closes.
function guardSelect(sel) {
  // Busy from the press until a choice is made or focus leaves, at most 1.5 s
  // (closing the popup without choosing may fire neither change nor blur).
  const busy = () => { sel._busyUntil = performance.now() + 1500; };
  const idle = () => { sel._busyUntil = 0; };
  for (const ev of ['pointerdown', 'mousedown', 'keydown']) sel.addEventListener(ev, busy);
  for (const ev of ['change', 'input', 'blur']) sel.addEventListener(ev, idle);
}
function setSelect(sel, value) {
  if ((sel._busyUntil ?? 0) > performance.now() || document.activeElement === sel) return;
  if (sel.value === value) return;
  if (![...sel.options].some((o) => o.value === value)) return;   // never write an unknown value
  sel.value = value;
}

// -------------------------------------------------------------- schematic
let sch = null;

function setupSchematic() {
  sch = new Schematic($('#board'), {
    onChange: (circuit, viewOnly) => saveCircuit(circuit, viewOnly),
    onLive: () => { if (app.snap?.sim) applyCircuit(app.snap.sim); },
    onSelect: (sel) => renderInspector(sel),
    onView: (v) => setText($('#zoom-label'), `${Math.round(v.k * 100)}%`),
    onNotice: (msg) => toast(msg),
    onTool: (t) => {
      $('#tool-move').setAttribute('aria-pressed', String(t === 'move'));
      $('#tool-hand').setAttribute('aria-pressed', String(t === 'hand'));
    },
  });
  setupPalette();
  $('#tool-move').addEventListener('click', () => sch.setTool('move'));
  $('#tool-hand').addEventListener('click', () => sch.setTool('hand'));
  $('#zoom-in').addEventListener('click', () => sch.zoomBy(1.25));
  $('#zoom-out').addEventListener('click', () => sch.zoomBy(0.8));
  $('#fit').addEventListener('click', () => sch.fit());
  $('#export').addEventListener('click', exportCircuit);
  $('#import').addEventListener('click', () => $('#import-file').click());
  $('#import-file').addEventListener('change', importCircuit);
  $('#clear').addEventListener('click', () => { if (confirm(`Remove every part except the ${app.lab === 'esp32' ? 'ESP32' : 'ATtiny85'}?`)) sch.clear(); });
  renderInspector(null);
}

// Parts are dragged from the palette onto the schematic. A ghost follows the
// pointer; over the drawing it turns into the real part, snapped to the grid.
// (Keyboard: Enter/Space on a palette button adds the part at the centre.)
function setupPalette() {
  for (const btn of document.querySelectorAll('[data-add]')) {
    const name = btn.textContent.trim();
    btn.title = `Drag ${/^(LED|ESP|AT)/.test(name) ? 'an' : 'a'} ${name} onto the schematic`;
    btn.addEventListener('pointerdown', (e) => startPaletteDrag(e, btn));
    btn.addEventListener('click', (e) => { if (e.detail === 0) sch.add(btn.dataset.add); });
  }
}

function startPaletteDrag(e, btn) {
  if (e.button !== 0) return;
  e.preventDefault();
  btn.setPointerCapture(e.pointerId);
  const type = btn.dataset.add;
  const ghost = el('div', { class: 'drag-ghost', hidden: '' }, document.body);
  ghost.innerHTML = btn.innerHTML;          // icon + name (our own markup)
  const sx = e.clientX, sy = e.clientY;
  let moved = false, placed = false;
  const move = (ev) => {
    if (!moved && Math.hypot(ev.clientX - sx, ev.clientY - sy) < 4) return;
    moved = true;
    ghost.style.left = `${ev.clientX}px`;
    ghost.style.top = `${ev.clientY}px`;
    const over = sch.isOver(ev.clientX, ev.clientY);
    if (over && !placed) { sch.beginPlace(type, ev.clientX, ev.clientY); placed = true; }
    else if (!over && placed) { sch.cancelPlace(); placed = false; }
    if (placed) sch.movePlace(ev.clientX, ev.clientY);
    ghost.hidden = placed;
  };
  const end = (ev) => {
    btn.removeEventListener('pointermove', move);
    btn.removeEventListener('pointerup', end);
    btn.removeEventListener('pointercancel', end);
    ghost.remove();
    if (placed && ev.type === 'pointerup') { sch.commitPlace(); sch.setTool('move'); }
    else if (placed) sch.cancelPlace();
    else if (!moved) toast('Drag the part onto the schematic');
  };
  btn.addEventListener('pointermove', move);
  btn.addEventListener('pointerup', end);
  btn.addEventListener('pointercancel', end);
}

// ------------------------------------------------------------------ build
// The Build button runs `pio run` on the server; the new firmware is loaded
// into the same circuit when it succeeds. Errors open the build log.
async function startBuild() {
  if (app.snap?.build?.state === 'running') return;
  const r = await api('/api/build', {});
  if (!r.ok) { showError(r.error, true); return; }
  app.buildWatch = r.seq;                 // report when this build finishes
  updateBuild({ ...app.snap.build, state: 'running', seq: r.seq, seconds: 0 });
}

function updateBuild(b) {
  if (!b) return;
  const btn = $('#build');
  setHidden(btn, !b.available);
  setHidden($('#build-log-btn'), !b.available || !b.seq);
  const running = b.state === 'running';
  setText(btn, running ? `⏳ Building… ${b.seconds.toFixed(0)}s` : '⚒ Build');
  if (btn.disabled !== running) btn.disabled = running;
  setClass(btn, 'btn build-btn' + (b.state === 'error' ? ' failed' : ''));
  if (app.buildWatch && b.seq === app.buildWatch && !running) {
    app.buildWatch = 0;
    if (b.state === 'ok') { toast(`Build OK in ${b.seconds.toFixed(1)} s · firmware reloaded`); app.prevVars = {}; }
    else showBuildLog();
  }
  const now = performance.now();
  if ($('#build-dialog').open && (app.buildLogSeq !== b.seq || app.buildLogState !== b.state || (running && now - (app.buildLogAt || 0) > 500))) {
    app.buildLogAt = now;                 // live log at most twice a second
    refreshBuildLog();
  }
}

async function showBuildLog() {
  await refreshBuildLog();
  const d = $('#build-dialog');
  if (!d.open) d.showModal();
  const out = $('#build-output');
  const err = out.querySelector('.err');
  if (err) err.scrollIntoView({ block: 'center' }); else out.scrollTop = out.scrollHeight;
}

async function refreshBuildLog() {
  if (app.buildLogBusy) return;
  app.buildLogBusy = true;
  try {
    const r = await api('/api/build');
    if (!r.ok) return;
    app.buildLogSeq = r.seq;
    app.buildLogState = r.state;
    const title = { running: 'Building…', ok: 'Build succeeded', error: 'Build failed', idle: 'Build' }[r.state];
    setText($('#build-title'), title);
    $('#build-title').className = r.state === 'error' ? 'bad' : r.state === 'ok' ? 'good' : '';
    setText($('#build-meta'), `${r.project || ''} · ${r.seconds.toFixed(1)} s`);
    const out = $('#build-output');
    if (out._log === r.log) return;
    out._log = r.log;
    const atEnd = out.scrollTop + out.clientHeight >= out.scrollHeight - 20;
    out.replaceChildren();
    for (const line of r.log.split('\n')) {
      const cls = /\berror\b|Error|FAILED/.test(line) ? 'err' : /\bwarning\b/i.test(line) ? 'warnl' : /SUCCESS/.test(line) ? 'okl' : '';
      el('span', cls ? { class: cls, text: line + '\n' } : { text: line + '\n' }, out);
    }
    if (atEnd) out.scrollTop = out.scrollHeight;
  } finally {
    app.buildLogBusy = false;
  }
}

function setupBuild() {
  $('#build').addEventListener('click', startBuild);
  $('#build-again').addEventListener('click', startBuild);
  $('#build-log-btn').addEventListener('click', showBuildLog);
  $('#build-close').addEventListener('click', () => $('#build-dialog').close());
}

// ------------------------------------------------------------ code editor
function openCode(id) {
  const p = sch.part(id);
  if (!p) return;
  app.codeId = id;
  const ta = $('#code-text');
  ta.value = p.code || '';
  setText($('#code-title'), `${p.id} · ${p.type === 'esp32' ? 'ESP32-WROOM-32' : p.name || 'script'} — mmcode`);
  updateGutter();
  showCodeError(app.snap?.dev_errors?.[id] || '');
  $('#code-dialog').showModal();
  ta.focus();
}

function updateGutter() {
  const ta = $('#code-text');
  const n = ta.value.split('\n').length;
  if (app.gutterLines !== n) {
    app.gutterLines = n;
    $('#code-gutter').textContent = Array.from({ length: n }, (_, i) => i + 1).join('\n');
  }
  $('#code-gutter').scrollTop = ta.scrollTop;
}

function showCodeError(msg) {
  const e = $('#code-error');
  setText(e, msg || '');
  setHidden(e, !msg);
}

async function runCode() {
  const p = sch.part(app.codeId);
  if (!p) return;
  const code = $('#code-text').value;
  sch.setProp(p.id, 'code', code);              // kept in the circuit file
  const r = await api('/api/device', { id: p.id, type: p.type, pins: p.pins, code });
  showCodeError(r.ok ? '' : r.error);
  toast(r.ok ? `${p.id}: compiled, running` : `${p.id}: compile error (the previous program keeps running)`);
}

function closeCode(e) {
  const p = sch.part(app.codeId);
  if (p && $('#code-text').value !== (p.code || '') && !confirm('Discard the changes you did not run?')) {
    e?.preventDefault();
    return;
  }
  $('#code-dialog').close();
  app.codeId = null;
}

// live status / console of the open editor and of the inspector
function updateScriptViews(snap) {
  const devs = snap.sim.devices || [];
  if (app.codeId && $('#code-dialog').open) {
    const d = devs.find((x) => x.id === app.codeId);
    const err = snap.dev_errors?.[app.codeId];
    setText($('#code-status'), d ? `${d.status}${d.error ? ' — ' + d.error : ''} · ${d.runs} steps` : err ? 'not running (compile error)' : 'starting…');
    const out = $('#code-console');
    const txt = d?.console || '';
    if (out._t !== txt) { out._t = txt; out.textContent = txt; out.scrollTop = out.scrollHeight; }
  }
  if (app.inspConsole) {
    const d = devs.find((x) => x.id === app.inspConsoleId);
    const lines = (d?.console || '').trimEnd().split('\n').slice(-6).join('\n');
    setText(app.inspConsole, d ? `[${d.status}]${d.error ? ' ' + d.error : ''}\n${lines}` : snap.dev_errors?.[app.inspConsoleId] || 'starting…');
  }
}

function setupCode() {
  const ta = $('#code-text');
  ta.addEventListener('input', updateGutter);
  ta.addEventListener('scroll', updateGutter);
  ta.addEventListener('keydown', (e) => {
    if (e.key === 'Tab' && !e.shiftKey) {                   // indent instead of leaving the editor
      e.preventDefault();
      const { selectionStart: a, selectionEnd: b, value } = ta;
      ta.value = value.slice(0, a) + '  ' + value.slice(b);
      ta.selectionStart = ta.selectionEnd = a + 2;
      updateGutter();
    } else if (e.key === 'Enter' && (e.ctrlKey || e.metaKey)) { e.preventDefault(); runCode(); }
  });
  $('#code-run').addEventListener('click', runCode);
  $('#code-restart').addEventListener('click', () => app.codeId && api('/api/devreset', { id: app.codeId }));
  $('#code-template').addEventListener('click', () => {
    const p = sch.part(app.codeId);
    if (p && confirm('Replace the code with the template?')) { ta.value = Schematic.templateFor(p); updateGutter(); }
  });
  $('#code-close').addEventListener('click', () => closeCode());
  $('#code-dialog').addEventListener('cancel', (e) => closeCode(e));   // Esc
}

function toast(msg) {
  const t = $('#toast');
  t.textContent = msg;
  t.classList.add('show');
  clearTimeout(t._t);
  t._t = setTimeout(() => t.classList.remove('show'), 1800);
}

// Theme: auto (system) -> light -> dark, remembered in this browser.
function setupTheme() {
  const btn = $('#theme');
  const apply = (mode) => {
    if (mode === 'auto') delete document.documentElement.dataset.theme;
    else document.documentElement.dataset.theme = mode;
    btn.title = `Theme: ${mode} (click to change)`;
    btn.textContent = mode === 'light' ? '☀' : mode === 'dark' ? '☾' : '◐';
    sch?.refreshColors();
  };
  let mode = 'auto';
  try { mode = localStorage.getItem('attiny85-theme') || 'auto'; } catch { /* storage blocked */ }
  apply(mode);
  btn.addEventListener('click', () => {
    mode = { auto: 'light', light: 'dark', dark: 'auto' }[mode];
    try { localStorage.setItem('attiny85-theme', mode); } catch { /* storage blocked */ }
    apply(mode);
  });
  matchMedia('(prefers-color-scheme: dark)').addEventListener('change', () => sch?.refreshColors());
}

function saveCircuit(circuit, viewOnly) {
  clearTimeout(app.saveTimer);
  app.saveTimer = setTimeout(() => api('/api/circuit', { circuit }), viewOnly ? 800 : 250);
}

// Solve the circuit and push pin drives / pin-to-pin links to the emulator.
// Only changes are sent; a request is repeated if the emulator hasn't
// picked it up after 400 ms.
function applyCircuit(sim) {
  const r = sch.update(sim);
  const now = performance.now();
  const driven = new Set();
  r.drives.forEach((d, n) => {
    if (!d) {
      if (app.circuitPins.has(n)) api('/api/pin', { pin: n, drive: 'float' });   // just unwired
      return;
    }
    driven.add(n);
    const key = d.drive === 'analog' ? `analog:${d.volts.toFixed(2)}` : d.drive;
    const p = sim.pins[n];
    const cur = p.drive === 'analog' ? `analog:${p.volts.toFixed(2)}` : p.drive;
    if (key === cur) { app.sentPin[n] = { key, t: now }; return; }
    const last = app.sentPin[n];
    if (last && last.key === key && now - last.t < 400) return;
    app.sentPin[n] = { key, t: now };
    api('/api/pin', { pin: n, drive: d.drive, volts: d.volts });
  });
  app.circuitPins = driven;

  // Links (chip pins and script pins on one net) are resolved in the emulator.
  // Resend when what it reports differs from the circuit (e.g. a script part
  // that the server has only just started).
  const devs = sim.devices || [];
  const linkKey = JSON.stringify([r.links, r.devLinks]);
  const mismatch = r.links.some((g, n) => sim.pins[n] && (sim.pins[n].link || 0) !== g)
    || devs.some((d) => (r.devLinks[d.id] || []).some((g, i) => ((d.pins[i] && d.pins[i].group) || 0) !== g));
  if (app.lab === 'attiny85' && (linkKey !== app.linksKey || (mismatch && now - app.linksAt > 400))) {
    app.linksKey = linkKey;
    app.linksAt = now;
    api('/api/links', { groups: r.links, devices: r.devLinks });
  }

  // Script part inputs driven by the circuit (buttons, pots, rails).
  for (const d of devs) {
    (r.devDrives[d.id] || []).forEach((want, i) => {
      const dp = d.pins[i] || { drive: 'float', volts: 0 };   // null = idle pin
      want = want || { drive: 'float', volts: 0 };
      const key = want.drive === 'analog' ? `analog:${want.volts.toFixed(2)}` : want.drive;
      const cur = dp.drive === 'analog' ? `analog:${dp.volts.toFixed(2)}` : dp.drive;
      const k = `${d.id}:${i}`;
      if (key === cur) { app.sentDev[k] = { key, t: now }; return; }
      const last = app.sentDev[k];
      if (last && last.key === key && now - last.t < 400) return;
      app.sentDev[k] = { key, t: now };
      api('/api/devpin', { id: d.id, pin: i, drive: want.drive, volts: want.volts });
    });
  }
  renderChecks(r.warnings);
}

function renderChecks(warnings) {
  const key = warnings.join('|');
  if (key === app.checksKey) return;
  app.checksKey = key;
  const box = $('#checks');
  box.replaceChildren();
  setHidden(box, !warnings.length);
  for (const w of warnings) el('div', { class: 'check', text: '⚠ ' + w }, box);
}

function exportCircuit() {
  const blob = new Blob([JSON.stringify(sch.toJSON(), null, 2)], { type: 'application/json' });
  const a = el('a', { href: URL.createObjectURL(blob), download: 'circuit.json' });
  a.click();
  setTimeout(() => URL.revokeObjectURL(a.href), 1000);
}

async function importCircuit(e) {
  const f = e.target.files[0];
  e.target.value = '';
  if (!f) return;
  try {
    const c = JSON.parse(await f.text());
    if (!Array.isArray(c.parts) || !Array.isArray(c.wires)) throw new Error('not a circuit file');
    sch.load(c);
    saveCircuit(sch.toJSON(), false);
  } catch (err) {
    showError('Import failed: ' + err.message, true);
  }
}

// ---------------------------------------------------------------- inspector
const HELP = [
  ['Drag from the palette', 'add a part'],
  ['Drag empty space · wheel', 'pan · zoom'],
  ['Move tool (V)', 'drag parts, drag terminal ○ → terminal to wire'],
  ['Hand tool (H)', 'press buttons, flip switches, drag or wheel pots'],
  ['R · Delete', 'rotate · remove the selection'],
  ['F · Esc', 'fit view · cancel'],
  ['Script part', 'drag it in, set its pins, then ✎ Edit code (mmcode)'],
];

function helpRows() {
  if (app.lab === 'esp32') {
    return HELP.filter(([k]) => k !== 'Script part').concat([
      ['ESP32', 'real firmware in QEMU: pick or upload a merged .bin, or Build an espressif32 project'],
      ['Serial', 'UART0 terminal below: type a line and Send'],
    ]);
  }
  return HELP.concat([['Labs', 'one microcontroller per lab: switch to the ESP32 lab at the top left']]);
}

function renderInspector(sel) {
  const box = $('#inspector');
  box.replaceChildren();
  app.inspConsole = null;
  const actions = (p) => {
    const row = el('div', { class: 'insp-actions' }, box);
    if (!p || !Schematic.DEFS[p.type].fixedRot) el('button', { class: 'btn', type: 'button', text: '⟳ Rotate' }, row).addEventListener('click', () => sch.rotateSelected());
    el('button', { class: 'btn danger', type: 'button', text: 'Delete' }, row).addEventListener('click', () => sch.deleteSelected());
  };
  if (!sel) {
    const dl = el('dl', { class: 'help' }, box);
    for (const [k, v] of helpRows()) { el('dt', { text: k }, dl); el('dd', { text: v }, dl); }
    return;
  }
  if (sel.kind === 'wire') {
    const w = sch.wire(sel.id);
    if (!w) return;
    el('div', { class: 'insp-title', text: 'Wire' }, box);
    el('div', { class: 'mono small', text: `${w.a.part}.${w.a.term} → ${w.b.part}.${w.b.term}` }, box);
    const row = el('div', { class: 'insp-actions' }, box);
    el('button', { class: 'btn danger', type: 'button', text: 'Delete wire' }, row).addEventListener('click', () => sch.deleteSelected());
    return;
  }
  const p = sch.part(sel.id);
  if (!p) return;
  const def = Schematic.DEFS[p.type];
  const title = el('div', { class: 'insp-title' }, box);
  el('b', { text: p.id }, title);
  el('span', { class: 'muted', text: ` · ${def.name}` }, title);
  const field = (label) => { const f = el('label', { class: 'insp-field' }, box); el('span', { text: label }, f); return f; };
  switch (p.type) {
    case 'mcu':
      el('p', { class: 'muted small', text: 'The emulated chip: pin states update live. Wire its pins to parts; VCC and GND pins are powered. You can delete it for circuits without an ATtiny85 and drag it back from the palette.' }, box);
      break;
    case 'esp32': {
      if (app.lab === 'esp32') { renderEsp32Inspector(p, box); break; }
      el('p', { class: 'muted small', text: 'ESP32 parts belong to the ESP32 lab (choose it at the top left).' }, box);
      break;
    }
    case 'led': {
      const f = field('Color');
      const sw = el('div', { class: 'swatches' }, f);
      for (const c of Schematic.LED_COLORS) {
        const b = el('button', { type: 'button', class: 'swatch', 'aria-label': c, 'aria-checked': String(c === p.color) }, sw);
        b.style.background = c;
        b.addEventListener('click', () => { sch.setProp(p.id, 'color', c); renderInspector(sel); });
      }
      el('p', { class: 'muted small', text: 'Anode (A, left) to the high side, cathode (K) to the low side. Brightness follows the PWM duty.' }, box);
      break;
    }
    case 'res': {
      const s = el('select', {}, field('Value'));
      for (const v of ['100Ω', '220Ω', '330Ω', '1kΩ', '4.7kΩ', '10kΩ', '100kΩ']) el('option', { value: v, text: v }, s);
      s.value = p.value || '220Ω';
      s.addEventListener('change', () => sch.setProp(p.id, 'value', s.value));
      el('p', { class: 'muted small', text: 'Use one in series with each LED, or as an external pull-up / pull-down.' }, box);
      break;
    }
    case 'pot': {
      const f = field('Position');
      const r = el('input', { type: 'range', min: 0, max: 100, step: 1, value: Math.round((p.pos ?? 0.5) * 100) }, f);
      const out = el('span', { class: 'mono small', text: `${r.value}%` }, f);
      r.addEventListener('input', () => { out.textContent = `${r.value}%`; sch.setProp(p.id, 'pos', Number(r.value) / 100); });
      el('p', { class: 'muted small', text: app.lab === 'esp32'
        ? 'Ends to 3V3 and GND, wiper (W) to a GPIO. QEMU has no ESP32 ADC model, so the pin reads the wiper as a digital level (above 1.65 V = 1).'
        : 'Ends to VCC and GND, wiper (W) to an ADC pin: PB2, PB3, PB4 or PB5.' }, box);
      break;
    }
    case 'switch': {
      const f = field('State');
      const c = el('input', { type: 'checkbox' }, f);
      c.checked = !!p.on;
      el('span', { text: p.on ? 'closed (ON)' : 'open (OFF)' }, f);
      c.addEventListener('change', () => { sch.setProp(p.id, 'on', c.checked); renderInspector(sel); });
      break;
    }
    case 'script': {
      const nf = field('Name');
      const ni = el('input', { type: 'text', maxlength: 14, value: p.name || 'script' }, nf);
      ni.addEventListener('change', () => sch.setProp(p.id, 'name', ni.value.trim() || 'script'));
      const pf = field('Pins');
      const pi = el('input', { type: 'number', min: 1, max: 16, step: 1, value: p.pins }, pf);
      pi.addEventListener('change', () => { sch.setPins(p.id, Number(pi.value)); renderInspector(sel); });
      const row = el('div', { class: 'insp-actions' }, box);
      el('button', { class: 'btn primary', type: 'button', text: '✎ Edit code' }, row).addEventListener('click', () => openCode(p.id));
      el('button', { class: 'btn', type: 'button', text: '⟲ Restart' }, row).addEventListener('click', () => api('/api/devreset', { id: p.id }));
      app.inspConsole = el('pre', { class: 'insp-console' }, box);
      app.inspConsoleId = p.id;
      el('p', { class: 'muted small', text: 'Each pin is a memory cell of the program: write 1 / 0 to P0.. to drive it, -1 to release it, read IN0.. for what it sees. Waits use simulated time.' }, box);
      break;
    }
    case 'button': {
      const b = el('button', { class: 'btn primary hold-big', type: 'button', text: 'Hold to press' }, box);
      b.addEventListener('pointerdown', (e) => { e.preventDefault(); sch._setPressed(p.id, true); });
      for (const ev of ['pointerup', 'pointerleave']) b.addEventListener(ev, () => { if (sch.pressed.has(p.id)) sch._setPressed(p.id, false); });
      el('p', { class: 'muted small', text: 'Or use the Hand tool (H) and click the button cap. Wire it from a pin to GND and enable the pull-up in your code.' }, box);
      break;
    }
    default: break;
  }
  actions(p);
}


// The ESP32 of the ESP32 lab: real firmware in Espressif's QEMU.
function renderEsp32Inspector(p, box) {
  const sim = app.snap?.sim || {};
  const dv = (sim.devices || [])[0];
  const dl = el('dl', { class: 'help' }, box);
  const row = (k, v) => { el('dt', { text: k }, dl); el('dd', { class: 'mono', text: v }, dl); };
  row('Firmware', app.snap?.program || '—');
  row('Status', dv ? dv.status : '—');
  row('GPIO', sim.gpio ? 'live (patched QEMU)' : 'not available');
  const acts = el('div', { class: 'insp-actions' }, box);
  el('button', { class: 'btn', type: 'button', text: '⟲ Reset (EN)' }, acts).addEventListener('click', () => api('/api/control', { action: 'reset' }));
  if (!sim.qemu) {
    el('p', { class: 'esp-note', text: 'Espressif QEMU was not found. Build it with tools/build_qemu_esp32.sh (it adds the GPIO model), or pass --qemu to the server.' }, box);
  } else if (!sim.gpio) {
    el('p', { class: 'esp-note', text: 'This QEMU has no ESP32 GPIO model, so the firmware runs and talks on the serial terminal but its pins do not move. Build the patched QEMU with tools/build_qemu_esp32.sh to wire LEDs and buttons.' }, box);
  }
  el('p', { class: 'muted small', text: 'Runs a merged flash image (bootloader at 0x1000) or the PlatformIO build of an espressif32 project, in real time. Pins update about 200 times a second; LED brightness follows the recent duty. Wi-Fi, Bluetooth, ADC and touch are not emulated. EN low holds the chip in reset. GPIO34–39 are input-only; GPIO6–11 are the module\'s flash.' }, box);
}

// ------------------------------------------------------------------- serial
// UART0 of the ESP32 lab: polled from /api/uart, typed lines sent back.
const UART_MAX = 200000;          // characters kept in the terminal
async function uartPoll() {
  if (app.lab !== 'esp32') return;
  try {
    const r = await api(`/api/uart?since=${app.uartNext}`);
    if (r.ok) {
      const out = $('#uart-out');
      if (r.reset) out.textContent = '';
      if (r.text) uartAppend(r.text.replace(/\r\n?/g, '\n'));
      app.uartNext = r.next;
    }
  } catch (err) { /* the state poll reports a lost connection */ }
  setTimeout(uartPoll, document.hidden ? 1000 : 150);
}

function uartAppend(text, cls) {
  const out = $('#uart-out');
  const atEnd = out.scrollHeight - out.scrollTop - out.clientHeight < 24;
  if (cls) el('span', { class: cls, text }, out);
  else out.append(text);
  if (out.textContent.length > UART_MAX) out.textContent = out.textContent.slice(-UART_MAX * 0.8);
  if (atEnd) out.scrollTop = out.scrollHeight;
}

function setupSerial() {
  $('#uart-clear').addEventListener('click', () => { $('#uart-out').textContent = ''; });
  $('#uart-form').addEventListener('submit', async (e) => {
    e.preventDefault();
    const input = $('#uart-in');
    const text = input.value + ({ lf: '\n', crlf: '\r\n', cr: '\r' }[$('#uart-eol').value] || '');
    if (!text) return;
    const r = await api('/api/uart', { text });
    if (!r.ok) { showError(r.error, true); return; }
    uartAppend(`» ${input.value}\n`, 'sent');
    input.value = '';
  });
}

// ------------------------------------------------------------------- labs
async function setupLab() {
  const r = await api('/api/lab');
  app.lab = r.board === 'esp32' ? 'esp32' : 'attiny85';
  document.body.classList.add(`lab-${app.lab}`);
  Schematic.setLab(app.lab);
  const sel = $('#lab');
  sel.value = app.lab;
  sel.addEventListener('change', async () => {
    sel.disabled = true;
    toast(`Starting the ${sel.value === 'esp32' ? 'ESP32' : 'ATtiny85'} lab…`);
    const res = await api('/api/lab', { board: sel.value });
    if (!res.ok) { showError(res.error, true); sel.value = app.lab; sel.disabled = false; return; }
    location.reload();
  });
  $('#upload').accept = app.lab === 'esp32' ? '.bin' : '.hex,.elf,.bin';
  $('#upload-btn').title = app.lab === 'esp32' ? 'Load a merged ESP32 flash image (.bin)' : 'Load your own .hex / .elf';
}

// ------------------------------------------------------------------- pins
function buildPinTable() {
  const tb = $('#pins');
  for (let n = 0; n < 6; n++) {
    const tr = el('tr', {}, tb);
    const phys = [5, 6, 7, 2, 3, 1][n];
    const tdPin = el('td', {}, tr);
    el('b', { text: `PB${n}` }, tdPin);
    el('span', { class: 'muted small', text: ` ·${phys}` }, tdPin);
    const fn = el('span', { class: 'fn' }, tdPin);
    const mode = el('td', {}, tr);
    const lvl = el('span', { class: 'lvl' }, el('td', {}, tr));
    const duty = el('td', { class: 'duty' }, tr);
    const tdIn = el('td', {}, tr);
    const box = el('div', { class: 'inp' }, tdIn);
    const sel = el('select', { 'aria-label': `PB${n} input` }, box);
    for (const o of ['float', 'low', 'high', 'analog']) el('option', { value: o, text: o === 'low' ? 'GND' : o === 'high' ? 'VCC' : o }, sel);
    guardSelect(sel);
    const range = el('input', { type: 'range', min: 0, max: 5, step: 0.01, value: 2.5, hidden: '' }, box);
    const volts = el('span', { class: 'volts', hidden: '' }, box);
    const hold = el('button', { class: 'btn hold', type: 'button', title: 'Momentary push button to GND' , text: 'Press' }, box);

    sel.addEventListener('change', () => {
      const d = sel.value;
      api('/api/pin', { pin: n, drive: d, volts: Number(range.value) });
    });
    let t = 0;
    range.addEventListener('input', () => {
      volts.textContent = `${Number(range.value).toFixed(2)} V`;
      const now = performance.now();
      if (now - t > 30) { t = now; api('/api/pin', { pin: n, drive: 'analog', volts: Number(range.value) }); }
    });
    range.addEventListener('change', () => api('/api/pin', { pin: n, drive: 'analog', volts: Number(range.value) }));
    range.addEventListener('pointerdown', () => { range._dragging = true; });
    range.addEventListener('pointerup', () => { range._dragging = false; });
    let before = 'float';
    const press = (e) => {
      e.preventDefault();
      before = app.snap?.sim?.pins?.[n]?.drive || 'float';
      hold.classList.add('primary');
      api('/api/pin', { pin: n, drive: 'low' });
    };
    const release = () => {
      if (!hold.classList.contains('primary')) return;
      hold.classList.remove('primary');
      api('/api/pin', { pin: n, drive: before === 'low' ? 'float' : before, volts: Number(range.value) });
    };
    hold.addEventListener('pointerdown', press);
    hold.addEventListener('pointerup', release);
    hold.addEventListener('pointerleave', release);
    app.pinRows.push({ mode, lvl, duty, sel, range, volts, fn, hold, tr });
  }
}

function updatePins(sim) {
  sim.pins.forEach((p, n) => {
    const r = app.pinRows[n];
    const pull = !p.ddr && p.port && p.drive === 'float';
    setText(r.mode, p.ddr ? 'out' : pull ? 'in ↑' : 'in');
    setClass(r.lvl, 'lvl' + (p.level ? ' h' : '') + (p.ddr ? '' : ' in'));
    setText(r.duty, p.ddr ? `${(p.hi * 100).toFixed(0)}%` : '');
    setText(r.fn, p.link ? (p.fn ? p.fn + ' · ' : '') + 'wired' : (p.fn || ''));
    setSelect(r.sel, p.drive);
    const circ = app.circuitPins.has(n);
    if (r.sel.disabled !== circ) {
      r.sel.disabled = r.hold.disabled = r.range.disabled = circ;
      r.tr.title = circ ? 'Driven by the schematic' : '';
      r.tr.classList.toggle('circ', circ);
    }

    const analog = p.drive === 'analog';
    setHidden(r.range, !analog);
    setHidden(r.volts, !analog);
    if (analog && document.activeElement !== r.range && !r.range._dragging) {
      if (Math.abs(Number(r.range.value) - p.volts) > 0.005) r.range.value = p.volts;
      setText(r.volts, `${p.volts.toFixed(2)} V`);
    }
  });
}

// ----------------------------------------------------------- Logic analyzer
// Exact pin edges (ns, from the emulator) drawn as waveforms. Tracing runs only
// while the analyzer is shown; the server keeps the edges and the levels at
// the start of its buffer, and this page fetches them incrementally.
const LA_PHYS = [5, 6, 7, 2, 3, 1];
const la = {
  on: false, next: -1, ch: [], nowNs: 0, lost: 0,
  span: 1e7, hold: false, end: 0, hover: null, drag: null,
  busy: false, dirty: true, colors: null, timer: 0,
};

function laColors() {
  const probe = el('span', {}, document.body);
  const get = (v) => { probe.style.color = `var(${v})`; return getComputedStyle(probe).color; };
  const c = { bg: get('--la-bg'), grid: get('--la-grid'), text: get('--la-text'), cursor: get('--la-cursor'),
              ch: [0, 1, 2, 3, 4, 5].map((i) => get(`--la-ch${i}`)) };
  probe.remove();
  return c;
}

function laReset(levels, t0) {
  la.ch = levels.map((v) => ({ t: [t0], v: [v] }));   // each channel starts with its level at t0
}

function laShow(on) {
  la.on = on;
  setHidden($('#la-body'), !on);
  $('#la-toggle').textContent = on ? 'Hide' : 'Show';
  $('#la-toggle').setAttribute('aria-expanded', String(on));
  clearInterval(la.timer);
  if (on) {
    la.next = -1;
    la.colors = laColors();
    api('/api/trace', { on: true }).then(laFetch);
    la.timer = setInterval(laFetch, 100);
    requestAnimationFrame(laDraw);
  } else {
    api('/api/trace', { on: false });
  }
}

async function laFetch() {
  if (!la.on || la.busy) return;
  la.busy = true;
  try {
    for (let more = true; more;) {
      const r = await api(`/api/trace?since=${la.next}`);
      if (!r.ok) return;
      if (!r.on) { await api('/api/trace', { on: true }); la.next = -1; return; }  // server switched it off
      if (r.reset) laReset(r.levels, r.t0);
      const e = r.edges;
      for (let i = 0; i < e.length; i += 3) {
        const c = la.ch[e[i + 1]];
        if (c && e[i] >= c.t[c.t.length - 1]) { c.t.push(e[i]); c.v.push(e[i + 2]); }
      }
      la.next = r.next;
      la.nowNs = Math.max(r.now_ns, la.nowNs);
      la.lost = r.lost;
      more = r.more;
      la.dirty = true;
    }
    for (const c of la.ch) if (c.t.length > 400000) { c.t.splice(0, 100000); c.v.splice(0, 100000); }
  } finally {
    la.busy = false;
  }
}

// index of the last edge at or before t
function laFind(arr, t) {
  let lo = 0, hi = arr.length - 1;
  if (hi < 0 || arr[0] > t) return -1;
  while (lo < hi) { const m = (lo + hi + 1) >> 1; if (arr[m] <= t) lo = m; else hi = m - 1; }
  return lo;
}

function laFmtTime(ns) {
  const a = Math.abs(ns);
  if (a >= 1e9) return `${(ns / 1e9).toFixed(a >= 1e10 ? 1 : 2)} s`;
  if (a >= 1e6) return `${(ns / 1e6).toFixed(a >= 1e7 ? 1 : 2)} ms`;
  if (a >= 1e3) return `${(ns / 1e3).toFixed(a >= 1e4 ? 1 : 2)} µs`;
  return `${Math.round(ns)} ns`;
}
function laFmtHz(hz) { return hz >= 1e6 ? `${(hz / 1e6).toFixed(2)} MHz` : hz >= 1e3 ? `${(hz / 1e3).toFixed(2)} kHz` : `${hz.toFixed(1)} Hz`; }

function laDraw() {
  if (!la.on) return;
  requestAnimationFrame(laDraw);
  // (the live view ends where the fetched edges are complete: la.nowNs from /api/trace)
  if (!la.dirty || !la.ch.length) return;
  la.dirty = false;

  const cv = $('#la-canvas'), ctx = cv.getContext('2d');
  const dpr = window.devicePixelRatio || 1, W = cv.clientWidth, H = cv.clientHeight;
  if (cv.width !== Math.round(W * dpr) || cv.height !== Math.round(H * dpr)) { cv.width = Math.round(W * dpr); cv.height = Math.round(H * dpr); }
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  const c = la.colors;
  const L = 46, R = 6, T = 16, plotW = Math.max(10, W - L - R);
  const rowH = (H - T - 4) / la.ch.length;
  const tEnd = la.hold ? la.end : la.nowNs, tStart = tEnd - la.span;
  const nsPerPx = la.span / plotW;
  la.view = { tStart, L, plotW, nsPerPx };

  ctx.fillStyle = c.bg;
  ctx.fillRect(0, 0, W, H);
  ctx.font = '10px ' + getComputedStyle(document.body).getPropertyValue('--font-mono');
  ctx.textBaseline = 'middle';

  // time grid: 10 divisions, labelled relative to the right edge
  ctx.strokeStyle = c.grid;
  ctx.lineWidth = 1;
  ctx.fillStyle = c.text;
  ctx.textAlign = 'center';
  for (let k = 0; k <= 10; k++) {
    const x = Math.round(L + plotW * k / 10) + 0.5;
    ctx.beginPath(); ctx.moveTo(x, T); ctx.lineTo(x, H); ctx.stroke();
    if (k % 2 === 0 && k > 0) ctx.fillText(k === 10 ? (la.hold ? 'held' : 'now') : `-${laFmtTime(la.span * (10 - k) / 10)}`, Math.min(x, W - 18), 7);
  }

  la.ch.forEach((ch, i) => {
    const y0 = T + i * rowH, yHi = y0 + rowH * 0.22, yLo = y0 + rowH * 0.78, col = c.ch[i];
    ctx.strokeStyle = c.grid;
    ctx.beginPath(); ctx.moveTo(0, Math.round(y0) + 0.5); ctx.lineTo(W, Math.round(y0) + 0.5); ctx.stroke();
    ctx.textAlign = 'left';
    ctx.fillStyle = col;
    ctx.fillText(`PB${i}`, 4, (yHi + yLo) / 2 - 5);
    ctx.fillStyle = c.text;
    ctx.fillText(`pin ${LA_PHYS[i]}`, 4, (yHi + yLo) / 2 + 7);

    // waveform, one pass over the edges with a pointer per pixel column
    let j = laFind(ch.t, tStart);
    let lvl = j >= 0 ? ch.v[j] : ch.v[0];
    j = Math.max(j + 1, 0);
    let high = 0, rises = 0, tPrev = tStart, firstRise = 0, lastRise = 0;
    const fill = [];                       // [x0, x1] spans at level 1
    ctx.strokeStyle = col;
    ctx.lineWidth = 1.5;
    ctx.beginPath();
    let x = L, runLevel = lvl, runStart = L;
    ctx.moveTo(L, lvl ? yHi : yLo);
    for (let px = 0; px < plotW; px++) {
      const te = tStart + (px + 1) * nsPerPx;
      let edges = 0;
      while (j < ch.t.length && ch.t[j] <= te) {
        if (ch.t[j] >= tStart) {
          if (lvl) high += ch.t[j] - tPrev;
          tPrev = ch.t[j];
          if (!lvl && ch.v[j]) { if (!rises) firstRise = ch.t[j]; lastRise = ch.t[j]; rises++; }
          if (ch.v[j] !== lvl) edges++;
        }
        lvl = ch.v[j];
        j++;
      }
      x = L + px + 1;
      if (edges) {
        if (runLevel) fill.push([runStart, x - 1]);
        ctx.lineTo(x - 0.5, runLevel ? yHi : yLo);
        ctx.lineTo(x - 0.5, runLevel ? yLo : yHi);        // the edge (or a burst of edges)
        if (edges > 1) ctx.lineTo(x - 0.5, runLevel ? yHi : yLo);
        ctx.lineTo(x - 0.5, lvl ? yHi : yLo);
        runLevel = lvl;
        runStart = x - 0.5;
      }
      if (te > tEnd) break;
    }
    ctx.lineTo(L + plotW, runLevel ? yHi : yLo);
    ctx.stroke();
    if (runLevel) fill.push([runStart, L + plotW]);
    if (lvl) high += tEnd - tPrev;
    ctx.globalAlpha = 0.14;
    ctx.fillStyle = col;
    for (const [a, b] of fill) ctx.fillRect(a, yHi, b - a, yLo - yHi);
    ctx.globalAlpha = 1;

    // measurements over the visible window
    const duty = Math.max(0, Math.min(1, high / la.span));
    // frequency from the first to the last rising edge in view (exact for steady signals)
    const txt = rises >= 2 ? `${laFmtHz((rises - 1) / ((lastRise - firstRise) / 1e9))} · ${(duty * 100).toFixed(1)}%`
      : rises === 1 || duty % 1 ? `${(duty * 100).toFixed(1)}% high` : (lvl ? 'high' : 'low');
    ctx.textAlign = 'right';
    ctx.fillStyle = c.text;
    ctx.fillText(txt, W - R - 2, y0 + 7);
  });

  // hover cursor
  if (la.hover != null && la.hover >= L) {
    const xh = Math.round(la.hover) + 0.5, th = tStart + (la.hover - L) * nsPerPx;
    ctx.strokeStyle = c.cursor;
    ctx.lineWidth = 1;
    ctx.beginPath(); ctx.moveTo(xh, T); ctx.lineTo(xh, H); ctx.stroke();
    const label = la.hold ? `t = ${laFmtTime(th)}` : `${laFmtTime(th - tEnd)}`;
    ctx.fillStyle = c.cursor;
    ctx.textAlign = xh > W - 80 ? 'right' : 'left';
    ctx.fillText(label, xh + (xh > W - 80 ? -4 : 4), T + 8);
  }
  setText($('#la-info'), la.lost ? `⚠ ${la.lost} edges dropped (too fast to keep up)` : 'Wheel: zoom · drag: pan · exact edge times from the emulator');
}

function setupAnalyzer() {
  $('#la-toggle').addEventListener('click', () => laShow(!la.on));
  $('#la-span').addEventListener('change', (e) => { la.span = Number(e.target.value); la.dirty = true; });
  const setHold = (on) => {
    la.hold = on;
    if (on) la.end = la.nowNs;
    $('#la-hold').setAttribute('aria-pressed', String(on));
    la.dirty = true;
  };
  $('#la-hold').addEventListener('click', () => setHold(!la.hold));
  $('#la-clear').addEventListener('click', () => { la.next = -1; api('/api/trace', { on: false }).then(() => api('/api/trace', { on: true })).then(laFetch); });
  const cv = $('#la-canvas');
  cv.addEventListener('wheel', (e) => {             // zoom around the pointer
    e.preventDefault();
    if (!la.view) return;
    const x = e.offsetX, tAt = la.view.tStart + (x - la.view.L) * la.view.nsPerPx;
    const f = Math.pow(1.0018, e.deltaY);
    const span = Math.min(6e10, Math.max(2e3, la.span * f));
    if (!la.hold && x < la.view.L + la.view.plotW * 0.95) setHold(true);
    if (la.hold) la.end = tAt + (la.span - (x - la.view.L) * la.view.nsPerPx) * (span / la.span);
    la.span = span;
    la.dirty = true;
  }, { passive: false });
  cv.addEventListener('pointerdown', (e) => {
    cv.setPointerCapture(e.pointerId);
    la.drag = { x: e.offsetX, end: la.hold ? la.end : la.nowNs };
    cv.classList.add('dragging');
  });
  cv.addEventListener('pointermove', (e) => {
    la.hover = e.offsetX;
    if (la.drag && la.view && Math.abs(e.offsetX - la.drag.x) > 2) {
      if (!la.hold) setHold(true);
      la.end = Math.min(la.nowNs, la.drag.end - (e.offsetX - la.drag.x) * la.view.nsPerPx);
    }
    la.dirty = true;
  });
  const up = () => { la.drag = null; cv.classList.remove('dragging'); };
  cv.addEventListener('pointerup', up);
  cv.addEventListener('pointercancel', up);
  cv.addEventListener('pointerleave', () => { la.hover = null; la.dirty = true; });
  new ResizeObserver(() => { la.dirty = true; }).observe(cv);
  matchMedia('(prefers-color-scheme: dark)').addEventListener('change', () => { if (la.on) { la.colors = laColors(); la.dirty = true; } });
}

// -------------------------------------------------------------------- cpu
function updateCpu(sim) {
  setText($('#pc'), `0x${hex(sim.pc * 2, 4)}`);
  setText($('#sp'), `0x${hex(sim.sp, 3)}`);
  setText($('#cycles'), sim.cycles.toLocaleString('en-US'));
  setText($('#insn'), sim.insn);
  setText($('#func'), sim.func ? `in ${sim.func}` : '');
  const sreg = $('#sreg');
  if (!sreg.children.length) for (const f of 'ITHSVNZC') el('span', { text: f, title: `SREG.${f}` }, sreg);
  [...sreg.children].forEach((s, i) => { const on = ((sim.sreg >> (7 - i)) & 1) === 1; if (s.classList.contains('on') !== on) s.classList.toggle('on', on); });

  const regs = $('#regs');
  if (!regs.children.length) for (let i = 0; i < 32; i++) { const d = el('div', {}, regs); el('small', { text: `r${i}` }, d); el('span', {}, d); }
  sim.regs.forEach((v, i) => {
    const d = regs.children[i];
    setText(d.lastChild, hex(v));
    if (app.prevRegs.length && app.prevRegs[i] !== v) flash(d);
  });
  app.prevRegs = sim.regs.slice();
}

function flash(node) {
  if (!node.classList.contains('chg')) node.classList.add('chg');
  clearTimeout(node._t);
  node._t = setTimeout(() => node.classList.remove('chg'), 350);
}

// -------------------------------------------------------------- variables
function varValue(v) {
  let u = 0;
  const n = Math.min(v.bytes.length, 4);
  for (let i = n - 1; i >= 0; i--) u = u * 256 + v.bytes[i];
  return u;
}

function updateVars(sim) {
  const tb = $('#vars');
  setHidden($('#novars'), sim.vars.length > 0);
  if (tb.children.length !== sim.vars.length || tb.dataset.key !== sim.vars.map((v) => v.name).join()) {
    tb.replaceChildren();
    tb.dataset.key = sim.vars.map((v) => v.name).join();
    for (const v of sim.vars) {
      const tr = el('tr', {}, tb);
      el('td', { text: v.name, title: `${v.name} (${v.size} byte${v.size > 1 ? 's' : ''})` }, tr);
      el('td', { class: 'muted', text: `0x${hex(v.addr, 3)}` }, tr);
      const val = el('td', { class: 'val' }, tr);
      el('td', { class: 'muted' }, tr);
      val.addEventListener('click', () => editVar(v.name));
    }
  }
  sim.vars.forEach((v, i) => {
    const tr = tb.children[i];
    const scalar = v.size <= 4;
    const u = varValue(v);
    let text;
    if (scalar) {
      const bits = v.size * 8;
      const signed = u >= 2 ** (bits - 1) ? u - 2 ** bits : u;
      text = signed !== u ? `${u} (${signed})` : String(u);
    } else text = `[${v.size} bytes]`;
    const hx = v.bytes.slice(0, scalar ? v.size : 8).slice().reverse().map((b) => hex(b)).join('');
    setText(tr.children[2], text);
    setText(tr.children[3], scalar ? `0x${hx}` : v.bytes.slice(0, 8).map((b) => hex(b)).join(' ') + (v.size > 8 ? ' …' : ''));
    const key = v.bytes.join();
    if (app.prevVars[v.name] !== undefined && app.prevVars[v.name] !== key) {
      flash(tr.children[2]);
      tr.children[2].title = tr.children[2].textContent;
    }
    app.prevVars[v.name] = key;
  });
}

async function editVar(name) {
  const v = app.snap.sim.vars.find((x) => x.name === name);
  if (!v || v.size > 4) return;
  const s = prompt(`New value for ${name} (${v.size} byte${v.size > 1 ? 's' : ''}):`, String(varValue(v)));
  if (s === null) return;
  let n = Number(s.trim());
  if (!Number.isFinite(n)) return;
  n = Math.trunc(n);
  if (n < 0) n += 2 ** (v.size * 8);
  for (let i = 0; i < v.size; i++) await api('/api/poke', { addr: v.addr + i, value: Math.floor(n / 256 ** i) & 255 });
}

// ------------------------------------------------------------ disassembly
async function updateDisasm(snap) {
  const sim = snap.sim;
  const now = performance.now();
  const bps = snap.breakpoints.join();
  const stale = sim.pc !== app.disasmPc || bps !== app.disasmBps;
  if (!stale) return;
  // PC still inside the listing (typical in loops): just move the highlight.
  const rows = app.disasmRows;
  if (rows && bps === app.disasmBps && rows.has(sim.pc)) {
    rows.get(app.disasmPc)?.classList.remove('pc');
    rows.get(sim.pc).classList.add('pc');
    app.disasmPc = sim.pc;
    return;
  }
  if (app.disasmBusy || (snap.running && now - app.disasmAt < 1000)) return;
  app.disasmPc = sim.pc;
  app.disasmBps = bps;
  app.disasmAt = now;
  app.disasmBusy = true;
  let r;
  try { r = await api(`/api/disasm?pc=${sim.pc}`); } finally { app.disasmBusy = false; }
  if (!r.ok) return;
  const key = `${sim.pc}|${bps}|${r.lines.map((l) => l.addr + l.text).join()}`;
  if (key === app.disasmKey) return;
  app.disasmKey = key;
  const box = $('#disasm');
  box.replaceChildren();
  const bpSet = new Set(snap.breakpoints);
  app.disasmRows = new Map();
  for (const ln of r.lines) {
    if (ln.label) el('div', { class: 'label', text: `${ln.label}:` }, box);
    const row = el('div', { class: 'ln' + (ln.addr === sim.pc ? ' pc' : '') }, box);
    app.disasmRows.set(ln.addr, row);
    el('span', { class: 'bp', text: bpSet.has(ln.addr) ? '●' : '' }, row);
    el('span', { class: 'addr', text: hex(ln.addr * 2, 4) }, row);
    el('span', { class: 'hex', text: ln.hex }, row);
    el('span', { text: ln.text }, row);
    row.addEventListener('click', () => api('/api/break', { addr: ln.addr }));
  }
}

// -------------------------------------------------------------- I/O regs
const IO_ORDER = ['PORTB', 'DDRB', 'PINB', 'PCMSK', 'GIMSK', 'GIFR', 'MCUCR', 'MCUSR', 'TCCR0A', 'TCCR0B', 'TCNT0', 'OCR0A', 'OCR0B',
  'TIMSK', 'TIFR', 'TCCR1', 'GTCCR', 'TCNT1', 'OCR1A', 'OCR1B', 'OCR1C', 'PLLCSR', 'ADMUX', 'ADCSRA', 'ADCSRB', 'ADCH', 'ADCL', 'DIDR0',
  'ACSR', 'WDTCR', 'CLKPR', 'PRR', 'EECR', 'EEARL', 'EEDR', 'SPL', 'SPH', 'SREG', 'GPIOR0', 'GPIOR1', 'GPIOR2', 'OSCCAL'];

function updateIo(sim) {
  const box = $('#io');
  if (!app.ioBuilt) {
    for (const name of IO_ORDER) { const d = el('div', {}, box); el('small', { text: name }, d); el('span', {}, d); }
    app.ioBuilt = true;
  }
  IO_ORDER.forEach((name, i) => {
    const v = sim.io[name] ?? 0;
    const d = box.children[i];
    if (app.prevIo[name] === v) return;
    setText(d.lastChild, hex(v));
    d.title = `${name} = 0b${v.toString(2).padStart(8, '0')} (${v})`;
    if (app.prevIo[name] !== undefined) flash(d);
    app.prevIo[name] = v;
  });
}

// ----------------------------------------------------------------- header
function fmtTime(us) {
  if (us < 1000) return `${us.toFixed(1)} µs`;
  if (us < 1e6) return `${(us / 1000).toFixed(2)} ms`;
  return `${(us / 1e6).toFixed(3)} s`;
}

function updateHeader(snap) {
  const sim = snap.sim;
  const run = $('#run');
  setText(run, snap.running ? '❚❚ Pause' : '▶ Run');
  const badge = $('#status');
  let cls, text;
  if (sim.halted) { cls = 'halt'; text = 'HALTED'; }
  else if (sim.break) { cls = 'pause'; text = 'BREAK'; }
  else if (!snap.running) { cls = 'pause'; text = 'PAUSED'; }
  else if (sim.sleeping) { cls = 'sleep'; text = 'SLEEP'; }
  else { cls = 'run'; text = 'RUNNING'; }
  setClass(badge, `badge ${cls}`);
  setText(badge, text);
  setText($('#simtime'), fmtTime(sim.time_us));
  setText($('#achieved'), snap.running ? `${snap.achieved.toFixed(2)}×` : '—');
  setText($('#clock'), `${(sim.cpu_hz / 1e6).toFixed(sim.cpu_hz < 1e6 ? 3 : 2)} MHz`);
  if (sim.error) showError(sim.error); else if (!app.errorSticky) hideError();
  setSelect($('#speed'), String(snap.speed));
}

function showError(msg, sticky = false) {
  const e = $('#error');
  setText(e, msg);
  setHidden(e, false);
  if (sticky) { app.errorSticky = true; setTimeout(() => { app.errorSticky = false; }, 4000); }
}
function hideError() { setHidden($('#error'), true); }

// --------------------------------------------------------------- programs
async function loadPrograms() {
  const r = await api('/api/programs');
  const sel = $('#program');
  sel.replaceChildren();
  for (const p of r.programs) el('option', { value: p.name, text: (p.kind === 'upload' ? '⇪ ' : p.kind === 'project' ? '* ' : '') + p.name }, sel);
  if (r.current) sel.value = r.current;
}

function setupHeader() {
  $('#program').addEventListener('change', async (e) => {
    const r = await api('/api/load', { name: e.target.value });
    if (!r.ok) showError(r.error, true);
    app.prevVars = {};
  });
  $('#upload-btn').addEventListener('click', () => $('#upload').click());
  $('#upload').addEventListener('change', async (e) => {
    const f = e.target.files[0];
    if (!f) return;
    const r = await fetch(`/api/upload?name=${encodeURIComponent(f.name)}`, { method: 'POST', headers: { 'X-Lab': '1' }, body: await f.arrayBuffer() }).then((x) => x.json());
    if (!r.ok) showError(r.error, true);
    e.target.value = '';
    await loadPrograms();
  });
  $('#run').addEventListener('click', () => api('/api/control', { action: app.snap?.running ? 'pause' : 'run' }));
  $('#step').addEventListener('click', () => api('/api/control', { action: 'step', count: 1 }));
  $('#step100').addEventListener('click', () => api('/api/control', { action: 'step', count: 100 }));
  $('#reset').addEventListener('click', () => api('/api/control', { action: 'reset' }));
  $('#speed').addEventListener('change', (e) => api('/api/speed', { speed: Number(e.target.value) }));
  document.addEventListener('keydown', (e) => {
    if (e.target.closest('input, select, textarea') || e.ctrlKey || e.metaKey || e.altKey) return;
    if (e.key === ' ') { e.preventDefault(); $('#run').click(); }
    else if (e.key === 's') { if (app.lab === 'attiny85') $('#step').click(); }
    else if (e.key === 'r' || e.key === 'R') sch.rotateSelected();
    else if (e.key === 'b' || e.key === 'B') { if (app.snap?.build?.available) startBuild(); }
    else if (e.key === 'v' || e.key === 'V') sch.setTool('move');
    else if (e.key === 'h' || e.key === 'H') sch.setTool('hand');
    else if (e.key === 'Delete' || e.key === 'Backspace') { e.preventDefault(); sch.deleteSelected(); }
    else if (e.key === 'Escape') sch.cancel();
    else if (e.key === 'f') sch.fit();
  });
}

// ------------------------------------------------------------------- main
async function poll() {
    try {
	const snap = await api('/api/state');
	app.snap = snap;
	if (snap.board && snap.board !== app.lab) { location.reload(); return; }   // lab switched elsewhere
	const sim = snap.sim;
	if (sim && sim.pins) {
	    updateHeader(snap);
	    updateBuild(snap.build);
	    sch.paintPins(sim);     // schematic: every frame (20 Hz)
	    sch.paintDevices(sim, snap.dev_errors);
	    applyCircuit(sim);
	    if (app.lab === 'attiny85') {           // the ESP32 lab has no AVR panels
		updateScriptViews(snap);
		updatePins(sim);
		// Text panels: 5 Hz while running (unreadable faster anyway), every frame when paused.
		const now = performance.now();
		if (!snap.running || now - (app.panelsAt || 0) > 200) {
		    app.panelsAt = now;
		    updateCpu(sim);
		    updateVars(sim);
		    updateIo(sim);
		}
		updateDisasm(snap);
	    }
	}
	if (snap.program) {
	    const ps = $('#program');
	    if (![...ps.options].some((o) => o.value === snap.program)) {
		const now = performance.now();
		if (!app.programsLoading && now - (app.programsAt || 0) > 3000) {   // at most every 3 s
		    app.programsLoading = true;
		    app.programsAt = now;
		    loadPrograms().finally(() => { app.programsLoading = false; });
		}
	    } else setSelect(ps, snap.program);
	}
    } catch (err) {
	showError('Lost connection to the server: ' + err.message);
    }
    setTimeout(poll, document.hidden ? 500 : 50);   // slow down in background tabs
}

guardSelect($('#program'));
guardSelect($('#speed'));
setupHeader();
setupSchematic();
setupTheme();
setupBuild();
setupCode();
setupAnalyzer();
setupSerial();
buildPinTable();
setupLab()
  .then(() => Promise.all([loadPrograms(), api('/api/circuit').then((r) => sch.load(r.circuit))]))
  .then(() => { poll(); uartPoll(); });
