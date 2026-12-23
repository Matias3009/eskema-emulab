// Script parts: mmcode programs running as circuit devices (see devices.hpp).

#include "devices.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "mmcode.hpp"

#ifdef _WIN32
#  include <io.h>
#  define DUP _dup
#  define DUP2 _dup2
#  define FILENO _fileno
#  define CLOSE _close
#else
#  include <unistd.h>
#  define DUP dup
#  define DUP2 dup2
#  define FILENO fileno
#  define CLOSE close
#endif

namespace t85 {

namespace {

using dev_vm = mmcode<std::int32_t, 1024, 4096, 32>;

constexpr uint64_t kPsPerUs      = 1000000ULL;
constexpr uint32_t kJumpBudget   = 20000;          // per wake-up, then ...
constexpr uint64_t kBusySlicePs  = 1000 * kPsPerUs; // ... a busy loop costs 1 ms (keeps the chip fast)
constexpr uint64_t kMinWaitPs    = 250000ULL;       // 250 ns: always make progress
constexpr size_t   kConsoleBytes = 4096;

// mmcode reports compile errors on stderr; capture them for the web page.
template <typename F>
std::string capture_stderr(F&& f)
{
  std::fflush(stderr);
  std::FILE* tmp = std::tmpfile();
  if (!tmp) { f(); return {}; }
  const int saved = DUP(2);
  DUP2(FILENO(tmp), 2);
  f();
  std::fflush(stderr);
  DUP2(saved, 2);
  CLOSE(saved);
  std::string out;
  std::rewind(tmp);
  char buf[512];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof buf, tmp)) > 0) out.append(buf, n);
  std::fclose(tmp);
  return out;
}

std::string json_escape(const std::string& s)
{
  std::string o;
  o.reserve(s.size());
  for (unsigned char c : s)
    {
      if (c == '"' || c == '\\') { o += '\\'; o += static_cast<char>(c); }
      else if (c == '\n') o += "\\n";
      else if (c == '\t') o += "\\t";
      else if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); o += b; }
      else o += static_cast<char>(c);
    }
  return o;
}

}  // namespace

struct DeviceManager::Device {
  std::string id;
  int n = 0;
  DeviceOptions opt;
  double vcc = 5.0;
  bool in_reset = false;
  uint64_t warned = 0;                          // input-only pins already warned about
  std::unique_ptr<dev_vm> vm;
  DeviceManager* mgr = nullptr;
  std::array<int8_t, DEV_MAX_PINS>   out{};      // -1 released, 0, 1
  std::array<uint8_t, DEV_MAX_PINS>  group{};    // net group (0 = none)
  std::array<Drive, DEV_MAX_PINS>    drive{};    // what the circuit drives (buttons, pots)
  std::array<double, DEV_MAX_PINS>   volts{};
  std::array<uint64_t, DEV_MAX_PINS> hi_ps{}, lo_ps{};
  uint64_t acc_ps = 0, window_ps = 0;
  uint64_t wake_ps = 0, timeout_ps = 0;
  bool waiting_change = false;
  bool yielded = false;
  std::array<int, DEV_MAX_PINS> snap{};          // inputs when wait_change started
  std::string status = "running", error, console;
  uint32_t rng = 0x2545F491u;
  uint64_t runs = 0;
};

// ------------------------------------------------------- native functions

namespace {

ATtiny85* g_chip = nullptr;    // the chip whose clock the devices follow (one per process)

DeviceManager::Device& DEV(dev_vm& m) { return *static_cast<DeviceManager::Device*>(m.user); }
uint64_t now_ps(dev_vm&) { return g_chip ? g_chip->time_ps : 0; }

void sleep_for(dev_vm& m, uint64_t ps)
{
  auto& d = DEV(m);
  d.wake_ps = now_ps(m) + std::max(ps, kMinWaitPs);
  d.yielded = true;
  m.trap(mm::status::suspended);            // resume after the cll when woken
}

void fn_wait_us(dev_vm& m) { sleep_for(m, static_cast<uint64_t>(std::max<std::int32_t>(0, m.arg(0))) * kPsPerUs); }
void fn_wait_ms(dev_vm& m) { sleep_for(m, static_cast<uint64_t>(std::max<std::int32_t>(0, m.arg(0))) * 1000 * kPsPerUs); }
void fn_wait_change(dev_vm& m)
{
  auto& d = DEV(m);
  const std::int32_t ms = m.arg(0);
  d.waiting_change = true;
  d.timeout_ps = ms > 0 ? now_ps(m) + static_cast<uint64_t>(ms) * 1000 * kPsPerUs : UINT64_MAX;
  d.wake_ps = d.timeout_ps;
  d.yielded = true;
  m.trap(mm::status::suspended);
}
void fn_time_us(dev_vm& m) { m.arg(0) = static_cast<std::int32_t>(now_ps(m) / kPsPerUs); }
void fn_time_ms(dev_vm& m) { m.arg(0) = static_cast<std::int32_t>(now_ps(m) / (1000 * kPsPerUs)); }
void con_append(DeviceManager::Device& d, const std::string& s)
{
  d.console += s;
  if (d.console.size() > kConsoleBytes) d.console.erase(0, d.console.size() - kConsoleBytes);
}
void fn_print(dev_vm& m) { con_append(DEV(m), std::to_string(m.arg(0)) + "\n"); }
void fn_putc(dev_vm& m) { con_append(DEV(m), std::string(1, static_cast<char>(m.arg(0)))); }
void fn_analog_read(dev_vm& m)              // 12-bit ADC: 0..4095 over 0..vcc
{
  auto& d = DEV(m);
  const std::int32_t pin = m.arg(0);
  if (pin < 0 || pin >= d.n || !((d.opt.adc >> pin) & 1)) { m.arg(0) = -1; return; }
  const double mv = d.vm->memory[d.opt.mv_base + pin];
  m.arg(0) = static_cast<std::int32_t>(std::clamp(mv / (d.vcc * 1000.0) * 4095.0 + 0.5, 0.0, 4095.0));
}
void fn_rand(dev_vm& m)
{
  auto& d = DEV(m);
  d.rng ^= d.rng << 13; d.rng ^= d.rng >> 17; d.rng ^= d.rng << 5;   // xorshift32
  const std::int32_t max = m.arg(0);
  m.arg(0) = max > 0 ? static_cast<std::int32_t>(d.rng % static_cast<uint32_t>(max)) : static_cast<std::int32_t>(d.rng & 0x7FFFFFFF);
}

}  // namespace

// ---------------------------------------------------------------- manager

DeviceManager::DeviceManager(ATtiny85& chip) : chip_(chip)
{
  g_chip = &chip;
  chip_.on_event = [this] { service(); };
}

DeviceManager::~DeviceManager()
{
  chip_.on_event = nullptr;
  chip_.event_ps = UINT64_MAX;
}

DeviceManager::Device* DeviceManager::find(const std::string& id) const
{
  for (const auto& d : devs_)
    if (d->id == id) return d.get();
  return nullptr;
}

bool DeviceManager::set(const std::string& id, int npins, const std::string& source, std::string& err,
                        const DeviceOptions& opt)
{
  if (npins < 1 || npins > DEV_MAX_PINS) { err = "pins must be 1..64"; return false; }
  if (opt.in_base < npins || opt.mv_base < opt.in_base + npins || opt.mv_base + npins > 1016)
    { err = "bad memory map (in/mv bases)"; return false; }
  auto vm = std::make_unique<dev_vm>();
  vm->register_fun("wait_us", fn_wait_us);
  vm->register_fun("wait_ms", fn_wait_ms);
  vm->register_fun("wait_change", fn_wait_change);
  vm->register_fun("time_us", fn_time_us);
  vm->register_fun("time_ms", fn_time_ms);
  vm->register_fun("print", fn_print);
  vm->register_fun("putc", fn_putc);
  vm->register_fun("rand", fn_rand);
  vm->register_fun("analog_read", fn_analog_read);
  bool ok = false;
  std::string log = capture_stderr([&] { ok = vm->compile(source); });
  if (!ok)
    {
      // "ERROR: Name not defined: x --in line: 12" -> keep the messages
      while (!log.empty() && (log.back() == '\n' || log.back() == '\r')) log.pop_back();
      err = log.empty() ? "compile error" : log;
      return false;
    }

  Device* d = find(id);
  if (!d)
    {
      devs_.push_back(std::make_unique<Device>());
      d = devs_.back().get();
      d->id = id;
      d->mgr = this;
      d->drive.fill(Drive::Float);
    }
  account(*d);
  d->vm = std::move(vm);
  d->vm->user = d;
  d->n = npins;
  d->opt = opt;
  d->vcc = opt.vcc > 0 ? opt.vcc : chip_.vcc();
  for (int i = npins; i < DEV_MAX_PINS; i++) d->group[i] = 0;
  restart(id);
  return true;
}

bool DeviceManager::restart(const std::string& id)
{
  Device* d = find(id);
  if (!d || !d->vm) return false;
  account(*d);
  d->vm->memory.fill(0);
  for (int i = 0; i < d->n; i++) d->vm->memory[DEV_OUT + i] = -1;          // pins start released
  d->vm->reset();
  d->out.fill(-1);
  d->waiting_change = false;
  d->wake_ps = chip_.time_ps;          // run at once
  d->status = "running";
  d->error.clear();
  d->console.clear();
  d->runs = 0;
  d->in_reset = false;
  d->warned = 0;
  update_chip();
  schedule();
  return true;
}

bool DeviceManager::remove(const std::string& id)
{
  const auto it = std::find_if(devs_.begin(), devs_.end(), [&](const auto& d) { return d->id == id; });
  if (it == devs_.end()) return false;
  devs_.erase(it);
  update_chip();
  schedule();
  return true;
}

bool DeviceManager::set_links(const std::string& id, const std::vector<uint8_t>& groups)
{
  Device* d = find(id);
  if (!d) return false;
  for (int i = 0; i < DEV_MAX_PINS; i++) d->group[i] = i < static_cast<int>(groups.size()) && i < d->n ? groups[i] : 0;
  update_chip();
  return true;
}

bool DeviceManager::set_drive(const std::string& id, int pin, Drive dr, double volts)
{
  Device* d = find(id);
  if (!d || pin < 0 || pin >= d->n) return false;
  d->drive[pin] = dr;
  d->volts[pin] = dr == Drive::Analog ? volts : dr == Drive::High ? d->vcc : 0.0;
  if (d->waiting_change || d->in_reset || pin == d->opt.reset_pin) { d->wake_ps = chip_.time_ps; schedule(); }
  return true;
}

// Level (0/1) and millivolts a device pin sees: its own output, then a chip
// output or another device output on the same net, then the circuit drive.
int DeviceManager::input_level(const Device& d, int pin, int* mv) const
{
  const double vcc = d.vcc;
  auto ret = [&](int lvl, double v) { if (mv) *mv = static_cast<int>(v * 1000.0 + 0.5); return lvl; };
  if (d.out[pin] >= 0) return ret(d.out[pin], d.out[pin] ? vcc : 0.0);
  const uint8_t g = d.group[pin];
  if (g)
    {
      for (int j = 0; j < NPINS; j++)                  // a chip output: the chip's supply (5 V)
        if (chip_.link(j) == g && chip_.is_output(j)) return ret(chip_.level(j), chip_.level(j) ? chip_.vcc() : 0.0);
      for (const auto& e : devs_)                      // another device: its own supply
        for (int k = 0; k < e->n; k++)
          if ((e.get() != &d || k != pin) && e->group[k] == g && e->out[k] >= 0)
            return ret(e->out[k], e->out[k] ? e->vcc : 0.0);
    }
  switch (d.drive[pin])
    {
    case Drive::High:   return ret(1, vcc);
    case Drive::Low:    return ret(0, 0.0);
    case Drive::Analog: return ret(d.volts[pin] > vcc / 2 ? 1 : 0, d.volts[pin]);
    default:            return ret(0, 0.0);             // floating: reads 0
    }
}

void DeviceManager::refresh_inputs(Device& d)
{
  for (int i = 0; i < d.n; i++)
    {
      int mv = 0;
      d.vm->memory[d.opt.in_base + i] = input_level(d, i, &mv);
      d.vm->memory[d.opt.mv_base + i] = mv;
    }
}

// duty-cycle statistics (for LEDs driven by a device)
void DeviceManager::account(Device& d)
{
  const uint64_t now = chip_.time_ps;
  const uint64_t dt = now > d.acc_ps ? now - d.acc_ps : 0;
  for (int i = 0; i < d.n; i++)
    {
      if (d.out[i] == 1) d.hi_ps[i] += dt;
      else if (d.out[i] == 0) d.lo_ps[i] += dt;
    }
  d.acc_ps = now;
}

bool DeviceManager::apply_outputs(Device& d)
{
  bool changed = false;
  for (int i = 0; i < d.n; i++)
    {
      const std::int32_t v = d.vm->memory[DEV_OUT + i];
      int8_t o = v > 0 ? 1 : v == 0 ? 0 : -1;
      if (o >= 0 && ((d.opt.no_out >> i) & 1))      // input-only pin: the write has no effect
        {
          if (!((d.warned >> i) & 1))
            {
              con_append(d, "warning: pin " + std::to_string(i) + " is input-only\n");
              d.warned |= 1ULL << i;
            }
          o = -1;
        }
      if (o != d.out[i])
        {
          if (!changed) account(d);
          d.out[i] = o;
          changed = true;
        }
    }
  return changed;
}

// Tell the chip which nets the devices drive.
void DeviceManager::update_chip()
{
  std::array<int8_t, 256> g;
  g.fill(-1);
  for (const auto& d : devs_)
    for (int i = 0; i < d->n; i++)
      if (d->group[i] && d->out[i] >= 0 && g[d->group[i]] < 0) g[d->group[i]] = d->out[i];
  chip_.set_group_drives(g);
}

void DeviceManager::schedule()
{
  uint64_t t = UINT64_MAX;
  for (const auto& d : devs_)
    if (d->vm) t = std::min(t, d->wake_ps);
  chip_.event_ps = t;
}

void DeviceManager::run_device(Device& d)
{
  refresh_inputs(d);
  d.yielded = false;
  const mm::status st = d.vm->run(kJumpBudget);
  ++d.runs;
  const uint64_t now = chip_.time_ps;
  if (st == mm::status::suspended)
    {
      if (!d.yielded) { d.wake_ps = now + kBusySlicePs; d.status = "busy"; }   // ran out of budget
      else d.status = d.waiting_change ? "waiting" : "running";
    }
  else if (st == mm::status::ok || st == mm::status::halted)
    {
      d.status = "stopped";
      d.wake_ps = UINT64_MAX;
    }
  else
    {
      d.status = "error";
      d.error = std::string("runtime error: ") + mm::status_str(st) + " (instruction " + std::to_string(d.vm->error_pc()) + ")";
      d.wake_ps = UINT64_MAX;
    }
  apply_outputs(d);
  if (d.waiting_change)                       // inputs to compare against, after our own outputs
    for (int i = 0; i < d.n; i++) d.snap[i] = input_level(d, i, nullptr);
}

void DeviceManager::service()
{
  if (in_service_) return;
  in_service_ = true;
  const uint64_t now = chip_.time_ps;
  bool any = false;
  for (auto& dp : devs_)
    {
      Device& d = *dp;
      if (!d.vm || d.wake_ps > now) continue;
      if (d.opt.reset_pin >= 0)
        {
          const bool held = reset_held(d);
          if (held)
            {
              if (!d.in_reset)                       // EN went low: release every pin, stop
                {
                  account(d);
                  d.out.fill(-1);
                  d.in_reset = true;
                  d.status = "reset";
                  any = true;
                }
              d.wake_ps = UINT64_MAX;               // woken again when EN changes
              continue;
            }
          if (d.in_reset)                            // EN released: boot again from the top
            {
              in_service_ = false;
              restart(d.id);
              in_service_ = true;
            }
        }
      if (d.waiting_change && now < d.timeout_ps)
        {
          bool changed = false;
          for (int i = 0; i < d.n && !changed; i++) changed = input_level(d, i, nullptr) != d.snap[i];
          if (!changed) { d.wake_ps = d.timeout_ps; continue; }   // false alarm: sleep on
        }
      d.waiting_change = false;
      std::array<int8_t, DEV_MAX_PINS> before = d.out;
      run_device(d);
      any |= before != d.out;
    }
  if (any)
    {
      update_chip();
      for (const auto& dp : devs_)                  // outputs may drive another device's reset pin
        for (int i = 0; i < dp->n; i++)
          if (dp->group[i]) wake_on_group(dp->group[i]);
    }
  in_service_ = false;
  schedule();
}

// The reset pin is held low by the circuit (floating counts as released:
// boards pull their enable pin up).
bool DeviceManager::reset_held(const Device& d) const
{
  const int r = d.opt.reset_pin;
  if (r < 0 || r >= d.n) return false;
  const uint8_t g = d.group[r];
  if (g)
    {
      for (int j = 0; j < NPINS; j++)
        if (chip_.link(j) == g && chip_.is_output(j)) return !chip_.level(j);
      for (const auto& e : devs_)
        for (int k = 0; k < e->n; k++)
          if ((e.get() != &d || k != r) && e->group[k] == g && e->out[k] >= 0) return e->out[k] == 0;
    }
  switch (d.drive[r])
    {
    case Drive::Low:    return true;
    case Drive::Analog: return d.volts[r] < 0.25 * d.vcc;
    default:            return false;
    }
}

void DeviceManager::wake_on_group(uint8_t g)
{
  for (auto& d : devs_)
    if (d->opt.reset_pin >= 0 && d->opt.reset_pin < d->n && d->group[d->opt.reset_pin] == g)
      d->wake_ps = std::min(d->wake_ps, chip_.time_ps + kMinWaitPs);
}

void DeviceManager::chip_pin_changed(int pin)
{
  const uint8_t g = chip_.link(pin);
  if (!g) return;
  wake_on_group(g);                               // a reset pin on this net may have changed
  bool woke = false;
  for (auto& d : devs_)
    {
      if (!d->waiting_change) continue;
      for (int i = 0; i < d->n; i++)
        if (d->group[i] == g)
          {
            d->wake_ps = std::min(d->wake_ps, chip_.time_ps + kMinWaitPs);
            woke = true;
            break;
          }
    }
  if (!in_service_) schedule();
  (void)woke;
}

void DeviceManager::window_begin()
{
  for (auto& d : devs_)
    {
      account(*d);
      d->window_ps = chip_.time_ps;
      d->hi_ps.fill(0);
      d->lo_ps.fill(0);
    }
}

std::string DeviceManager::json() const
{
  std::string j = "[";
  const uint64_t now = chip_.time_ps;
  char buf[160];
  for (size_t k = 0; k < devs_.size(); k++)
    {
      const Device& d = *devs_[k];
      if (k) j += ',';
      std::snprintf(buf, sizeof buf, ",\"vcc\":%.2f", d.vcc);
      j += "{\"id\":\"" + json_escape(d.id) + "\",\"n\":" + std::to_string(d.n) + buf +
           ",\"status\":\"" + d.status + "\",\"error\":\"" + json_escape(d.error) +
           "\",\"runs\":" + std::to_string(d.runs);
      const size_t tail = d.console.size() > 600 ? d.console.size() - 600 : 0;
      j += ",\"console\":\"" + json_escape(d.console.substr(tail)) + "\",\"pins\":[";
      const uint64_t span = now - d.window_ps;
      const uint64_t extra = now > d.acc_ps ? now - d.acc_ps : 0;
      for (int i = 0; i < d.n; i++)
        {
          if (d.out[i] < 0 && !d.group[i] && d.drive[i] == Drive::Float && d.hi_ps[i] == 0 && d.lo_ps[i] == 0)
            { j += i ? ",null" : "null"; continue; }      // idle pin: keeps big boards' JSON small
          int mv = 0;
          const int lvl = input_level(d, i, &mv);
          const uint64_t h = d.hi_ps[i] + (d.out[i] == 1 ? extra : 0);
          const uint64_t l = d.lo_ps[i] + (d.out[i] == 0 ? extra : 0);
          const double hi = span ? static_cast<double>(h) / span : (d.out[i] == 1);
          const double lo = span ? static_cast<double>(l) / span : (d.out[i] == 0);
          std::snprintf(buf, sizeof buf, "%s{\"out\":%d,\"level\":%d,\"mv\":%d,\"drive\":\"%s\",\"volts\":%.3f,\"hi\":%.4f,\"lo\":%.4f,\"group\":%u}",
                        i ? "," : "", d.out[i], lvl, mv, drive_name(d.drive[i]), d.volts[i], hi, lo, d.group[i]);
          j += buf;
        }
      j += "]}";
    }
  return j + "]";
}

}  // namespace t85
