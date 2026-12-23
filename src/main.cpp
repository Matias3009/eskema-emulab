// attiny85: command line front end of the ATtiny85 emulator.
//
//   attiny85 <program.hex|.elf|.bin> [options]
//
// Modes:
//   (default)        run for --ms milliseconds and print pin changes
//   --serve          line protocol on stdin/stdout (used by the HTTP server)
//   --script tb.mm   run a testbench written in mmcode (the memory-to-memory
//                    language from gitlab.com/matsuori/mm-code)

#include "attiny85.hpp"
#include "devices.hpp"

#include <algorithm>
#include <cctype>
#include <cinttypes>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>

#include "mmcode.hpp"

using t85::ATtiny85;
using t85::Drive;

namespace {

void usage(const char* argv0)
{
  std::fprintf(stderr,
    "ATtiny85 emulator\n"
    "usage: %s <program.hex|.elf|.bin> [options]\n"
    "  --freq HZ         base clock (default 8000000, internal RC)\n"
    "  --ckdiv8          start with the CKDIV8 fuse programmed (clock / 8)\n"
    "  --ms N            run for N simulated milliseconds (default 1000)\n"
    "  --cycles N        run for N CPU cycles instead\n"
    "  --pin PBn=STATE   drive an input: high, low, float or a voltage (e.g. PB3=low, PB2=2.5)\n"
    "  --vcc V           supply voltage (default 5.0)\n"
    "  --trace           print every executed instruction\n"
    "  --quiet           don't print pin changes\n"
    "  --vcd FILE        write the pin waveforms as a VCD file (GTKWave)\n"
    "  --dump            print CPU state and variables at the end\n"
    "  --serve           stdin/stdout command protocol (see README)\n"
    "  --script FILE.mm  run an mmcode testbench (see README)\n",
    argv0);
}

int parse_pin(const std::string& s)
{
  // "PB3", "pb3", "3"
  std::string t = s;
  if (t.size() >= 2 && (t[0] == 'P' || t[0] == 'p') && (t[1] == 'B' || t[1] == 'b')) t = t.substr(2);
  if (t.size() != 1 || t[0] < '0' || t[0] > '5') return -1;
  return t[0] - '0';
}

bool apply_drive(ATtiny85& dev, int pin, const std::string& state)
{
  if (state == "high" || state == "1") dev.set_drive(pin, Drive::High);
  else if (state == "low" || state == "0") dev.set_drive(pin, Drive::Low);
  else if (state == "float" || state == "z") dev.set_drive(pin, Drive::Float);
  else
    {
      char* end = nullptr;
      const double v = std::strtod(state.c_str(), &end);
      if (end == state.c_str()) return false;
      dev.set_drive(pin, Drive::Analog, v);
    }
  return true;
}

// ------------------------------------------------------------------- VCD

struct Vcd
{
  std::FILE* f = nullptr;
  bool ok() const { return f != nullptr; }
  void open(const char* path, const ATtiny85& dev)
  {
    f = std::fopen(path, "w");
    if (!f) return;
    std::fprintf(f, "$timescale 1ns $end\n$scope module attiny85 $end\n");
    for (int i = 0; i < t85::NPINS; i++) std::fprintf(f, "$var wire 1 %c PB%d $end\n", '!' + i, i);
    std::fprintf(f, "$upscope $end\n$enddefinitions $end\n#0\n$dumpvars\n");
    for (int i = 0; i < t85::NPINS; i++) std::fprintf(f, "%d%c\n", dev.level(i) ? 1 : 0, '!' + i);
    std::fprintf(f, "$end\n");
  }
  void change(int pin, bool lv, uint64_t ps)
  {
    if (!f) return;
    const uint64_t ns = ps / 1000;
    if (ns != last) { std::fprintf(f, "#%" PRIu64 "\n", ns); last = ns; }
    std::fprintf(f, "%d%c\n", lv ? 1 : 0, '!' + pin);
  }
  void close(uint64_t ps) { if (f) { std::fprintf(f, "#%" PRIu64 "\n", ps / 1000); std::fclose(f); f = nullptr; } }
  uint64_t last = UINT64_MAX;
};

void print_state(const ATtiny85& dev)
{
  std::printf("PC=0x%04x %s  SP=0x%03x  SREG=", dev.pc * 2, dev.symbol_for(dev.pc).c_str(), dev.sp());
  const char* flags = "CZNVSHTI";
  for (int b = 7; b >= 0; b--) std::putchar((dev.sreg() >> b) & 1 ? flags[b] : '-');
  std::printf("  cycles=%" PRIu64 "  t=%.3f ms\n", dev.cycles, static_cast<double>(dev.time_ps) / 1e9);
  for (int r = 0; r < 32; r++) std::printf("r%-2d=%02x%s", r, dev.data[r], (r % 8 == 7) ? "\n" : "  ");
  std::printf("PORTB=%02x DDRB=%02x PINB=%02x\n", dev.peek(0x38), dev.peek(0x37), dev.peek(0x36));
  for (const auto& v : dev.variables())
    {
      std::printf("  %-20s @0x%03x =", v.name.c_str(), v.addr);
      for (uint32_t k = 0; k < v.size && k < 16; k++) std::printf(" %02x", dev.peek(static_cast<uint16_t>(v.addr + k)));
      if (v.size <= 4)
        {
          uint32_t val = 0;
          for (uint32_t k = 0; k < v.size; k++) val |= static_cast<uint32_t>(dev.peek(static_cast<uint16_t>(v.addr + k))) << (8 * k);
          std::printf("  (%u)", val);
        }
      std::printf("\n");
    }
}

// --------------------------------------------------------- serve protocol
//
// One command per line, one JSON line per answer:
//   load PATH | reset | state | run_us US | run_cycles N | step [N]
//   pin N high|low|float|VOLTS | links G0..G5 | vcc V | peek ADDR LEN | poke ADDR VAL
//   disasm WORDADDR COUNT | break WORDADDR on|off | clearbreaks | quit
//   dev_set ID NPINS (+ '|'-prefixed source lines + ".end") | dev_del ID
//   dev_reset ID | dev_links ID G0.. | dev_pin ID PIN high|low|float|VOLTS
//   trace on|off  (pin edges with exact times, returned in "trace" by the next state)

std::string esc(const std::string& s)
{
  std::string o;
  for (char c : s)
    {
      if (c == '"' || c == '\\') o += '\\';
      if (static_cast<unsigned char>(c) >= 0x20) o += c;
    }
  return o;
}

int serve(ATtiny85& dev)
{
  std::ios::sync_with_stdio(false);
  std::string line;
  auto err = [](const std::string& m) { std::cout << "{\"ok\":false,\"error\":\"" << esc(m) << "\"}\n" << std::flush; };
  // Script parts (mmcode devices) live here, next to the chip: they run on its
  // clock and their pins are resolved against the chip pins cycle by cycle.
  t85::DeviceManager devices(dev);
  // Logic analyzer: while tracing, every pin edge is recorded with its exact
  // simulated time and handed out with the next state (then cleared).
  bool trace_on = false;
  std::vector<uint64_t> trace;                      // t_ns, pin, level, t_ns, pin, level, ...
  uint64_t trace_lost = 0;
  constexpr size_t kTraceMax = 3 * 200000;          // per state call
  dev.on_pin_change = [&](int pin, bool lv, uint64_t ps) {
    devices.chip_pin_changed(pin);
    if (!trace_on) return;
    if (trace.size() >= kTraceMax) { ++trace_lost; return; }
    trace.push_back(ps / 1000);
    trace.push_back(static_cast<uint64_t>(pin));
    trace.push_back(lv ? 1 : 0);
  };
  auto state = [&]() {
    std::string s = dev.state_json();
    s.pop_back();                                   // the closing '}'
    s += ",\"devices\":" + devices.json();
    if (trace_on)
      {
        s += ",\"trace_lost\":" + std::to_string(trace_lost) + ",\"trace\":[";
        for (size_t i = 0; i < trace.size(); i++) { if (i) s += ','; s += std::to_string(trace[i]); }
        s += ']';
        trace.clear();
        trace_lost = 0;
      }
    return s + "}";
  };
  auto ok = []() { std::cout << "{\"ok\":true}\n" << std::flush; };
  while (std::getline(std::cin, line))
    {
      std::istringstream ss(line);
      std::string cmd;
      ss >> cmd;
      if (cmd.empty()) continue;
      if (cmd == "quit") break;
      if (cmd == "load")
        {
          std::string path;
          std::getline(ss >> std::ws, path);
          std::string e;
          if (!dev.load_file(path, e)) { err(e); continue; }
          dev.window_begin(); devices.window_begin();
          std::cout << "{\"ok\":true,\"bytes\":" << dev.program_bytes << ",\"functions\":" << dev.functions().size()
                    << ",\"variables\":" << dev.variables().size() << "}\n" << std::flush;
        }
      else if (cmd == "reset") { dev.reset(0x02); dev.window_begin(); devices.window_begin(); std::cout << state() << '\n' << std::flush; }
      else if (cmd == "state") std::cout << state() << '\n' << std::flush;
      else if (cmd == "run_us")
        {
          double us = 0;
          ss >> us;
          dev.window_begin(); devices.window_begin();
          dev.run_us(us);
          std::cout << state() << '\n' << std::flush;
        }
      else if (cmd == "run_cycles")
        {
          uint64_t n = 0;
          ss >> n;
          dev.window_begin(); devices.window_begin();
          dev.run_cycles(n);
          std::cout << state() << '\n' << std::flush;
        }
      else if (cmd == "step")
        {
          int n = 1;
          ss >> n;
          dev.window_begin(); devices.window_begin();
          for (int i = 0; i < n && !dev.halted(); i++)
            {
              dev.step();
              // A step runs until the CPU wakes up, but at most 1 simulated
              // second: sleeping with interrupts off never wakes (dead chip).
              const uint64_t limit = dev.time_ps + 1000000000000ULL;
              while (dev.sleeping() && !dev.halted() && dev.time_ps < limit) dev.step();
              if (dev.sleeping()) break;   // still asleep: don't repeat the wait
            }
          std::cout << state() << '\n' << std::flush;
        }
      else if (cmd == "pin")
        {
          int n = -1;
          std::string st;
          ss >> n >> st;
          if (n < 0 || n >= t85::NPINS || !apply_drive(dev, n, st)) { err("usage: pin 0..5 high|low|float|VOLTS"); continue; }
          std::cout << "{\"ok\":true}\n" << std::flush;
        }
      else if (cmd == "trace")
        {
          std::string on;
          ss >> on;
          trace_on = on == "on";
          trace.clear();
          trace_lost = 0;
          std::cout << "{\"ok\":true,\"time_ns\":" << dev.time_ps / 1000 << "}\n" << std::flush;
        }
      else if (cmd == "dev_set")
        {
          // dev_set ID NPINS, then the source: every line prefixed with '|', ending with ".end"
          // options: in=N mv=N vcc=V reset=PIN noout=a,b,.. adc=a,b,..
          std::string id, src, ln, kv;
          int n = 0;
          ss >> id >> n;
          t85::DeviceOptions opt;
          auto mask = [](const std::string& list) {
            uint64_t m = 0;
            std::stringstream ls(list);
            std::string item;
            while (std::getline(ls, item, ','))
              if (!item.empty()) { const int b = std::atoi(item.c_str()); if (b >= 0 && b < 64) m |= 1ULL << b; }
            return m;
          };
          while (ss >> kv)
            {
              const size_t eq = kv.find('=');
              if (eq == std::string::npos) continue;
              const std::string k = kv.substr(0, eq), v = kv.substr(eq + 1);
              if (k == "in") opt.in_base = std::atoi(v.c_str());
              else if (k == "mv") opt.mv_base = std::atoi(v.c_str());
              else if (k == "vcc") opt.vcc = std::strtod(v.c_str(), nullptr);
              else if (k == "reset") opt.reset_pin = std::atoi(v.c_str());
              else if (k == "noout") opt.no_out = mask(v);
              else if (k == "adc") opt.adc = mask(v);
            }
          while (std::getline(std::cin, ln) && ln != ".end")
            {
              if (!ln.empty() && ln.back() == '\r') ln.pop_back();
              src += (ln.empty() ? ln : ln.substr(1)) + "\n";
            }
          std::string e;
          if (id.empty() || !devices.set(id, n, src, e, opt)) err(e.empty() ? "usage: dev_set ID NPINS [in= mv= vcc= reset= noout= adc=]" : e);
          else ok();
        }
      else if (cmd == "dev_del" || cmd == "dev_reset")
        {
          std::string id;
          ss >> id;
          const bool done = cmd == "dev_del" ? devices.remove(id) : devices.restart(id);
          if (done) ok(); else err("no device " + id);
        }
      else if (cmd == "dev_links")
        {
          std::string id;
          ss >> id;
          std::vector<uint8_t> g;
          unsigned v;
          while (ss >> v) g.push_back(static_cast<uint8_t>(v));
          if (devices.set_links(id, g)) ok(); else err("no device " + id);
        }
      else if (cmd == "dev_pin")
        {
          std::string id, st;
          int pin = -1;
          ss >> id >> pin >> st;
          Drive d = Drive::Float;
          double v = 0;
          if (st == "high") d = Drive::High;
          else if (st == "low") d = Drive::Low;
          else if (st != "float") { d = Drive::Analog; v = std::strtod(st.c_str(), nullptr); }
          if (devices.set_drive(id, pin, d, v)) ok(); else err("bad device pin");
        }
      else if (cmd == "links")
        {
          std::array<uint8_t, t85::NPINS> g{};
          for (auto& x : g) { unsigned v = 0; ss >> v; x = static_cast<uint8_t>(v); }
          dev.set_links(g);
          std::cout << "{\"ok\":true}\n" << std::flush;
        }
      else if (cmd == "vcc")
        {
          double v = 5;
          ss >> v;
          dev.set_vcc(v);
          std::cout << "{\"ok\":true}\n" << std::flush;
        }
      else if (cmd == "peek")
        {
          unsigned a = 0, n = 1;
          ss >> a >> n;
          std::cout << "{\"ok\":true,\"data\":[";
          for (unsigned i = 0; i < n && i < 1024; i++) std::cout << (i ? "," : "") << unsigned(dev.peek(static_cast<uint16_t>(a + i)));
          std::cout << "]}\n" << std::flush;
        }
      else if (cmd == "poke")
        {
          unsigned a = 0, v = 0;
          ss >> a >> v;
          dev.poke(static_cast<uint16_t>(a), static_cast<uint8_t>(v));
          std::cout << "{\"ok\":true}\n" << std::flush;
        }
      else if (cmd == "disasm")
        {
          int a = 0, n = 16;
          ss >> a >> n;
          std::cout << "{\"ok\":true,\"lines\":[";
          for (int i = 0; i < n && i < 512; i++)
            {
              int w = 1;
              const uint16_t addr = static_cast<uint16_t>(a & t85::PC_MASK);
              const std::string text = dev.disasm(addr, &w);
              const std::string sym = dev.symbol_for(addr);
              char hex[16];
              std::snprintf(hex, sizeof hex, w == 2 ? "%04x %04x" : "%04x", dev.flash_word(addr), dev.flash_word(addr + 1));
              std::cout << (i ? "," : "") << "{\"addr\":" << addr << ",\"hex\":\"" << hex << "\",\"text\":\"" << esc(text)
                        << "\",\"label\":\"" << (sym.find('+') == std::string::npos ? esc(sym) : "") << "\"}";
              a += w;
            }
          std::cout << "]}\n" << std::flush;
        }
      else if (cmd == "disasm_around")
        {
          // Lines around PC, decoded forward from an aligned start (the
          // enclosing function if symbols are known) so 2-word
          // instructions never get split.
          int at = 0, before = 8, after = 16;
          ss >> at >> before >> after;
          at &= t85::PC_MASK;
          before = std::clamp(before, 0, 64);
          after = std::clamp(after, 1, 128);
          int start = std::max(0, at - 96);
          for (const auto& f : dev.functions())
            {
              const int w = static_cast<int>(f.addr / 2);
              if (w <= at && at - w <= 512) start = std::max(start, w);
            }
          std::vector<int> addrs;
          for (int a = start; a < at;)
            {
              int w = 1;
              dev.disasm(static_cast<uint16_t>(a), &w);
              addrs.push_back(a);
              a += w;
              if (a > at) { addrs.clear(); break; }  // misaligned: start at PC
            }
          if (static_cast<int>(addrs.size()) > before) addrs.erase(addrs.begin(), addrs.end() - before);
          int a = at;
          for (int i = 0; i < after && a < t85::FLASH_WORDS; i++)
            {
              int w = 1;
              dev.disasm(static_cast<uint16_t>(a), &w);
              addrs.push_back(a);
              a += w;
            }
          std::cout << "{\"ok\":true,\"lines\":[";
          for (size_t i = 0; i < addrs.size(); i++)
            {
              int w = 1;
              const uint16_t addr = static_cast<uint16_t>(addrs[i]);
              const std::string text = dev.disasm(addr, &w);
              const std::string sym = dev.symbol_for(addr);
              char hex[16];
              std::snprintf(hex, sizeof hex, w == 2 ? "%04x %04x" : "%04x", dev.flash_word(addr), dev.flash_word(addr + 1));
              std::cout << (i ? "," : "") << "{\"addr\":" << addr << ",\"hex\":\"" << hex << "\",\"text\":\"" << esc(text)
                        << "\",\"label\":\"" << (sym.find('+') == std::string::npos ? esc(sym) : "") << "\"}";
            }
          std::cout << "]}\n" << std::flush;
        }
      else if (cmd == "break")
        {
          int a = 0;
          std::string on = "on";
          ss >> a >> on;
          dev.set_breakpoint(static_cast<uint16_t>(a), on != "off");
          std::cout << "{\"ok\":true}\n" << std::flush;
        }
      else if (cmd == "clearbreaks") { dev.clear_breakpoints(); std::cout << "{\"ok\":true}\n" << std::flush; }
      else err("unknown command: " + cmd);
    }
  return 0;
}

// -------------------------------------------------------- mmcode testbench
//
// Native functions available to the .mm script (arguments in [arg0]..):
//   wait_us N | wait_ms N | wait_cycles N   run the emulator
//   pin_set PIN STATE        STATE: 1 high, 0 low, -1 float
//   pin_mv PIN MILLIVOLTS    analog voltage on an input pin
//   pin_get PIN    -> level (0/1)          pin_dir PIN -> 1 if output
//   duty PIN       -> per-mille of time driven high since the last wait
//   edges PIN      -> level changes since the last wait
//   peek ADDR      -> byte of data memory  peek16 ADDR -> little-endian word
//   poke ADDR VAL                         time_us -> simulated time
//   expect ACTUAL EXPECTED                 counts a failure if different
//   print N | putc C | reset | halt

using tb_vm = mmcode<std::int32_t, 4096, 4096, 32>;

struct Testbench
{
  ATtiny85* dev = nullptr;
  int failures = 0;
  int checks = 0;
};

Testbench g_tb;

void tb_wait_ps(uint64_t ps) { g_tb.dev->window_begin(); g_tb.dev->run_ps(ps); }
void fn_wait_us(tb_vm& m)     { tb_wait_ps(static_cast<uint64_t>(m.arg(0)) * 1000000ULL); }
void fn_wait_ms(tb_vm& m)     { tb_wait_ps(static_cast<uint64_t>(m.arg(0)) * 1000000000ULL); }
void fn_wait_cycles(tb_vm& m) { g_tb.dev->window_begin(); g_tb.dev->run_cycles(static_cast<uint64_t>(m.arg(0))); }
void fn_pin_set(tb_vm& m)
{
  const int p = m.arg(0), s = m.arg(1);
  if (p < 0 || p >= t85::NPINS) { m.trap(); return; }
  g_tb.dev->set_drive(p, s > 0 ? Drive::High : s == 0 ? Drive::Low : Drive::Float);
}
void fn_pin_mv(tb_vm& m)
{
  const int p = m.arg(0);
  if (p < 0 || p >= t85::NPINS) { m.trap(); return; }
  g_tb.dev->set_drive(p, Drive::Analog, m.arg(1) / 1000.0);
}
void fn_pin_get(tb_vm& m) { const int p = m.arg(0); if (p < 0 || p >= t85::NPINS) { m.trap(); return; } m.arg(0) = g_tb.dev->level(p); }
void fn_pin_dir(tb_vm& m) { const int p = m.arg(0); if (p < 0 || p >= t85::NPINS) { m.trap(); return; } m.arg(0) = g_tb.dev->is_output(p); }
void fn_duty(tb_vm& m)    { const int p = m.arg(0); if (p < 0 || p >= t85::NPINS) { m.trap(); return; } m.arg(0) = static_cast<int32_t>(g_tb.dev->duty_high(p) * 1000.0 + 0.5); }
void fn_edges(tb_vm& m)   { const int p = m.arg(0); if (p < 0 || p >= t85::NPINS) { m.trap(); return; } m.arg(0) = static_cast<int32_t>(g_tb.dev->edges(p)); }
void fn_peek(tb_vm& m)    { m.arg(0) = g_tb.dev->peek(static_cast<uint16_t>(m.arg(0))); }
void fn_peek16(tb_vm& m)
{
  const uint16_t a = static_cast<uint16_t>(m.arg(0));
  m.arg(0) = g_tb.dev->peek(a) | (g_tb.dev->peek(static_cast<uint16_t>(a + 1)) << 8);
}
void fn_poke(tb_vm& m)    { g_tb.dev->poke(static_cast<uint16_t>(m.arg(0)), static_cast<uint8_t>(m.arg(1))); }
void fn_time_us(tb_vm& m) { m.arg(0) = static_cast<int32_t>(g_tb.dev->time_ps / 1000000ULL); }
void fn_expect(tb_vm& m)
{
  ++g_tb.checks;
  if (m.arg(0) != m.arg(1))
    {
      ++g_tb.failures;
      std::printf("FAIL: got %" PRId32 ", expected %" PRId32 " (t=%.3f ms)\n", m.arg(0), m.arg(1),
                  static_cast<double>(g_tb.dev->time_ps) / 1e9);
    }
}
void fn_print(tb_vm& m)   { std::printf("%" PRId32 "\n", m.arg(0)); }
void fn_putc(tb_vm& m)    { std::putchar(static_cast<char>(m.arg(0))); }
void fn_reset(tb_vm&)     { g_tb.dev->reset(0x02); }
void fn_halt(tb_vm& m)    { m.halt(); }

int run_script(ATtiny85& dev, const char* path)
{
  static tb_vm vm;  // static: keeps the VM off the stack
  g_tb.dev = &dev;
  vm.register_fun("wait_us", fn_wait_us);
  vm.register_fun("wait_ms", fn_wait_ms);
  vm.register_fun("wait_cycles", fn_wait_cycles);
  vm.register_fun("pin_set", fn_pin_set);
  vm.register_fun("pin_mv", fn_pin_mv);
  vm.register_fun("pin_get", fn_pin_get);
  vm.register_fun("pin_dir", fn_pin_dir);
  vm.register_fun("duty", fn_duty);
  vm.register_fun("edges", fn_edges);
  vm.register_fun("peek", fn_peek);
  vm.register_fun("peek16", fn_peek16);
  vm.register_fun("poke", fn_poke);
  vm.register_fun("time_us", fn_time_us);
  vm.register_fun("expect", fn_expect);
  vm.register_fun("print", fn_print);
  vm.register_fun("putc", fn_putc);
  vm.register_fun("reset", fn_reset);
  vm.register_fun("halt", fn_halt);
  // Firmware variables (from the ELF symbols) become mmcode names: the cell
  // [&name] holds the variable's data address, e.g.
  //   mov [arg0] [&presses]
  //   cll peek
  std::ifstream in(path);
  if (!in) { std::fprintf(stderr, "testbench: cannot read %s\n", path); return 2; }
  std::string user_src((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  std::string src;
  constexpr int kSymBase = 3800, kSymMax = 280;   // cells 3800..4079 (args are 4088..4095)
  std::vector<int32_t> addrs;
  for (const auto& v : dev.variables())
    {
      if (static_cast<int>(addrs.size()) == kSymMax) break;
      bool ok = !v.name.empty();
      for (char c : v.name) ok = ok && (std::isalnum(static_cast<unsigned char>(c)) || c == '_');
      if (!ok) continue;
      src += "res &" + v.name + " " + std::to_string(kSymBase + static_cast<int>(addrs.size())) + "\n";
      addrs.push_back(static_cast<int32_t>(v.addr));
    }
  const int nsym = static_cast<int>(addrs.size());
  src += user_src;
  if (!vm.compile(src))
    {
      std::fprintf(stderr, "testbench: cannot compile %s", path);
      if (nsym) std::fprintf(stderr, " (subtract %d from the line numbers above: generated [&var] names)", nsym);
      std::fprintf(stderr, "\n");
      return 2;
    }
  for (int i = 0; i < nsym; i++) vm.memory[kSymBase + i] = addrs[i];
  if (!vm.run_code()) { std::fprintf(stderr, "testbench: runtime error\n"); return 2; }
  if (dev.halted()) std::printf("emulator halted: %s\n", dev.error().c_str());
  std::printf("testbench: %d check(s), %d failure(s)\n", g_tb.checks, g_tb.failures);
  return g_tb.failures ? 1 : 0;
}

}  // namespace

int main(int argc, char* argv[])
{
  if (argc < 2) { usage(argv[0]); return 2; }

  const char* program = nullptr;
  const char* vcd_path = nullptr;
  const char* script = nullptr;
  uint32_t freq = 8000000;
  bool ckdiv8 = false, trace = false, quiet = false, dump = false, serve_mode = false;
  double ms = 1000.0, vcc = 5.0;
  uint64_t cycles = 0;
  std::vector<std::pair<int, std::string>> drives;

  for (int i = 1; i < argc; i++)
    {
      const std::string a = argv[i];
      auto next = [&]() -> const char* {
        if (i + 1 >= argc) { std::fprintf(stderr, "missing value for %s\n", a.c_str()); std::exit(2); }
        return argv[++i];
      };
      if (a == "--freq") freq = static_cast<uint32_t>(std::strtoul(next(), nullptr, 0));
      else if (a == "--ckdiv8") ckdiv8 = true;
      else if (a == "--ms") ms = std::strtod(next(), nullptr);
      else if (a == "--cycles") cycles = std::strtoull(next(), nullptr, 0);
      else if (a == "--vcc") vcc = std::strtod(next(), nullptr);
      else if (a == "--trace") trace = true;
      else if (a == "--quiet") quiet = true;
      else if (a == "--dump") dump = true;
      else if (a == "--vcd") vcd_path = next();
      else if (a == "--serve") serve_mode = true;
      else if (a == "--script") script = next();
      else if (a == "--pin")
        {
          const std::string s = next();
          const size_t eq = s.find('=');
          const int p = eq == std::string::npos ? -1 : parse_pin(s.substr(0, eq));
          if (p < 0) { std::fprintf(stderr, "bad --pin %s (use PB3=low)\n", s.c_str()); return 2; }
          drives.emplace_back(p, s.substr(eq + 1));
        }
      else if (a == "-h" || a == "--help") { usage(argv[0]); return 0; }
      else if (a[0] == '-') { std::fprintf(stderr, "unknown option %s\n", a.c_str()); return 2; }
      else program = argv[i];
    }

  if (freq < 1000 || freq > 32000000) { std::fprintf(stderr, "--freq out of range\n"); return 2; }
  auto dev = std::make_unique<ATtiny85>(freq, ckdiv8);
  dev->set_vcc(vcc);

  if (program)
    {
      std::string err;
      if (!dev->load_file(program, err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 2; }
    }
  else if (!serve_mode) { usage(argv[0]); return 2; }

  for (auto& [p, st] : drives)
    if (!apply_drive(*dev, p, st)) { std::fprintf(stderr, "bad pin state %s\n", st.c_str()); return 2; }

  if (serve_mode) return serve(*dev);

  Vcd vcd;
  if (vcd_path)
    {
      vcd.open(vcd_path, *dev);
      if (!vcd.ok()) { std::fprintf(stderr, "cannot write %s\n", vcd_path); return 2; }
    }
  dev->on_pin_change = [&](int pin, bool lv, uint64_t ps) {
    vcd.change(pin, lv, ps);
    if (!quiet && !script)
      std::printf("%12.3f us  PB%d -> %d\n", static_cast<double>(ps) / 1e6, pin, lv ? 1 : 0);
  };

  int rc = 0;
  if (script) rc = run_script(*dev, script);
  else if (trace)
    {
      const uint64_t end_c = cycles ? cycles : 0;
      const uint64_t end_ps = static_cast<uint64_t>(ms * 1e9);
      while (!dev->halted() && (cycles ? dev->cycles < end_c : dev->time_ps < end_ps))
        {
          if (!dev->sleeping())
            std::printf("%10" PRIu64 "  %04x: %-28s %s\n", dev->cycles, dev->pc * 2,
                        dev->disasm(dev->pc).c_str(), dev->symbol_for(dev->pc).c_str());
          dev->step();
        }
    }
  else if (cycles) dev->run_cycles(cycles);
  else dev->run_us(ms * 1000.0);

  vcd.close(dev->time_ps);
  if (dev->halted()) { std::fprintf(stderr, "halted: %s\n", dev->error().c_str()); rc = rc ? rc : 3; }
  if (dump) print_state(*dev);
  return rc;
}
