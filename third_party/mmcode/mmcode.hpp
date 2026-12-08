#pragma once
// mmcode: a tiny memory-to-memory assembly language and interpreter.
// Designed to run on microcontrollers (ESP32 class): no heap at runtime,
// no exceptions, no RTTI, fixed-size storage. See AI_OPTIM.md.

#include <array>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <type_traits>

#ifndef MMCODE_NO_COMPILER
#include <charconv>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#endif

// ---- Configuration flags (define them before including this header) -----
//  MMCODE_NO_COMPILER       remove the text compiler (runtime only, for MCUs)
//  MMCODE_NO_LOG            remove all error messages (no stdio use)
//  MMCODE_NO_COMPUTED_GOTO  use a portable switch instead of computed goto
//  MMCODE_HOT               attribute for run(), e.g. IRAM_ATTR on the ESP32

#ifndef MMCODE_HOT
#  if defined(__GNUC__)
#    define MMCODE_HOT __attribute__((hot))
#  else
#    define MMCODE_HOT
#  endif
#endif

#ifdef MMCODE_NO_LOG
#  define MMCODE_LOG(...) ((void)0)
#else
#  define MMCODE_LOG(...) std::fprintf(stderr, __VA_ARGS__)
#endif

#if defined(__GNUC__) && !defined(MMCODE_NO_COMPUTED_GOTO)
#  define MMCODE_COMPUTED_GOTO 1
#else
#  define MMCODE_COMPUTED_GOTO 0
#endif

constexpr char        MMCODE_COMMENT_CHAR = '#';
constexpr std::size_t MMCODE_ARGS = 8;   // [arg0]..[arg7]

namespace mm
{
  // Binary operations. Opcode = op * MODES + addressing mode.
  enum class op : std::uint8_t
    {MOV, ADD, SUB, MUL, DIV, MOD, SHL, SHR, AND, AOR, XOR, CMP, COUNT};

  // Addressing modes: destination {Direct, Indirect} x source {Direct, Raw, Indirect}.
  enum mode : std::uint8_t {DD, DR, DI, ID, IR, II, MODES};

  // Jump conditions (signed comparison of the last cmp).
  enum class cond : std::uint8_t {EQ, NE, LT, GT, LE, GE, COUNT};

  // Opcode map (one byte).
  constexpr int OP_CMPJ  = static_cast<int>(op::COUNT) * MODES;              // fused cmp+jump
  constexpr int OP_JMP   = OP_CMPJ + static_cast<int>(cond::COUNT) * MODES;
  constexpr int OP_JCC   = OP_JMP + 1;                                       // + cond
  constexpr int OP_CALL  = OP_JCC + static_cast<int>(cond::COUNT);
  constexpr int OP_JSR   = OP_CALL + 1;
  constexpr int OP_RET   = OP_JSR + 1;
  constexpr int OP_HLT   = OP_RET + 1;
  constexpr int OP_COUNT = OP_HLT + 1;
  static_assert(OP_COUNT <= 256, "opcodes must fit in one byte");

  // Result of run().
  enum class status : std::uint8_t
    {no_code,                       // 0: an all-zero VM is a valid empty VM
     ok, halted, suspended, running,
     bounds, div_zero, stack_overflow, stack_underflow, bad_code, native_error};

  // (status)
  // Returns a short English name of the status (for messages).
  constexpr const char* status_str(status s)
  {
    switch (s)
      {
      case status::ok:              return "ok";
      case status::halted:          return "halted";
      case status::suspended:       return "suspended";
      case status::running:         return "running";
      case status::bounds:          return "address out of memory";
      case status::div_zero:        return "division by zero";
      case status::stack_overflow:  return "call stack overflow (jsr)";
      case status::stack_underflow: return "ret without jsr";
      case status::bad_code:        return "invalid bytecode";
      case status::no_code:         return "no program loaded";
      case status::native_error:    return "native function error";
      }
    return "?";
  }
}


// T = cell type, N = data cells, C = max instructions,
// F = max native functions, S = jsr/ret stack depth,
// A = first cell of [arg0]..[arg7] (default: the last 8 cells).
template <typename T, std::size_t N, std::size_t C = 256,
          std::size_t F = 16, std::size_t S = 16,
          std::size_t A = N - MMCODE_ARGS>
class mmcode
{
  static_assert(std::is_integral_v<T> && !std::is_same_v<T, bool>,
                "T must be an integral type!");
  static_assert(N > MMCODE_ARGS, "N is too small!");
  static_assert(C >= 2, "C is too small!");
  static_assert(C <= static_cast<std::size_t>(std::numeric_limits<T>::max()),
                "T can't hold a jump target: lower C or use a bigger T");
  static_assert(N - 1 <= static_cast<std::size_t>(std::numeric_limits<T>::max()),
                "T can't hold every address: lower N or use a bigger T");
  static_assert(F >= 1 && F <= 255, "F must be between 1 and 255");
  static_assert(A + MMCODE_ARGS <= N, "A leaves no room for [arg0]..[arg7]");

public:
  // Smallest unsigned type that can index the data memory.
  using addr_t = std::conditional_t<(N <= 0x10000), std::uint16_t, std::uint32_t>;

  // One instruction: 8 bytes for T = int32_t (6 for int16_t).
  //  op  : opcode (see mm::OP_*)
  //  aux : padding, always 0
  //  a   : destination address / pointer cell / function index
  //  b   : source address, immediate value or jump target
  struct instr
  {
    std::uint8_t op;
    std::uint8_t aux;
    addr_t       a;
    T            b;
  };

  // Signature of a C++ function callable with "cll name".
  // Use the "user" pointer to pass context (no captures, no heap).
  using native_fn = void (*)(mmcode&);

  // Data memory (zero-initialized). Code is stored apart, so every
  // address from 0 to N-1 is free for the program's data.
  std::array<T, N> memory{};

  // First cell of the [arg0]..[arg7] area (template parameter A).
  static constexpr std::size_t args_base = A;

  // Free pointer for native functions (context, counters, devices...).
  void* user = nullptr;

  // ()
  // Creates an empty VM: memory at 0, no program, no functions.
  mmcode() = default;

#ifndef MMCODE_NO_COMPILER
  // (file_name)
  // Reads the file and compiles it. Returns false on any error.
  bool initialize(const std::string& filename);

  // (source_text)
  // Compiles mmcode source text into the internal code buffer.
  // Returns false (and logs every error with its line) on failure.
  bool compile(std::string_view source);

  // (FILE*, array_name)
  // Writes the compiled bytecode as a C array, to embed it in firmware
  // and run it with load(). Returns false if there is no program.
  bool export_c(std::FILE* out, const char* name) const;
#endif

  // (code, count)
  // Uses an external, already compiled program (it can live in flash).
  // It is validated once; returns false if it is not safe to run.
  bool load(const instr* code, std::size_t count);

  // (max_jumps)
  // Runs (or resumes) the program. With max_jumps > 0 it returns
  // status::suspended after that many taken jumps; call it again to resume.
  mm::status run(std::uint32_t max_jumps = 0);

  // ()
  // Runs the program to the end. Returns true if it finished without
  // errors, otherwise logs the error and returns false.
  bool run_code();

  // ()
  // Restarts execution from the first instruction (memory is kept).
  void reset();

  // (name, function)
  // Registers a native function for "cll name". Register before compile()
  // or load(); the name must outlive the VM (use a string literal).
  // Returns false if the table is full or the name is repeated.
  bool register_fun(const char* name, native_fn fn);

  // (i)
  // Reference to argument i (memory[args_base + i]), for native functions.
  T& arg(std::size_t i) { return memory[args_base + (i % MMCODE_ARGS)]; }

  // (address)
  // Bounds-checked access for native functions. Out of range: stops the
  // program with status::bounds and returns a scratch cell.
  template <typename I>
  T& at(I addr);

  // ()
  // Stops the program after the current native function (status::halted).
  void halt() { status_ = mm::status::halted; }

  // (status)
  // Stops the program with an error status from a native function.
  void trap(mm::status s = mm::status::native_error) { status_ = s; }

  // ()
  // Status of the last run().
  mm::status status() const { return status_; }

  // ()
  // Index of the instruction that caused the last error.
  std::size_t error_pc() const { return error_pc_; }

  // ()
  // Pointer to the loaded program (nullptr if there is none).
  const instr* code() const { return code_; }

  // ()
  // Number of instructions of the loaded program (with the final hlt).
  std::size_t code_size() const { return code_len_; }

private:
  using UT = std::make_unsigned_t<T>;
  // Unsigned type used for wrapping arithmetic (avoids int promotion UB).
  using UW = std::conditional_t<(sizeof(T) < sizeof(unsigned)), unsigned, UT>;
  // Smallest unsigned type that can hold an instruction index.
  using pc_t = std::conditional_t<(C <= 0xFFFF), std::uint16_t, std::uint32_t>;

  static constexpr UW SHIFT_MASK = sizeof(T) * 8 - 1;

  const instr*  code_ = nullptr;       // program being run (buffer or external)
  std::size_t   code_len_ = 0;
  std::size_t   pc_ = 0;               // saved state for suspend/resume
  std::size_t   sp_ = 0;
  std::size_t   error_pc_ = 0;
  T             ca_ = 0, cb_ = 0;      // operands of the last cmp
  T             scratch_ = 0;          // returned by at() when out of range
  mm::status    status_ = mm::status::no_code;  // = 0
  std::uint8_t  nfuns_ = 0;

  std::array<native_fn, F> funs_{};    // native functions
  std::array<pc_t, S>      stack_{};   // jsr return addresses

  // (value)
  // True if value is a valid data address (0 <= value < N).
  static constexpr bool in_mem(T v);

  // (code, count, bad_index)
  // Checks that a program can run without runtime checks on its direct
  // addresses and jump targets. Sets bad_index on failure.
  bool validate(const instr* code, std::size_t count, std::size_t& bad) const;

#ifndef MMCODE_NO_COMPILER
  std::array<instr, C>       code_buf_{};   // compiled program (not in runtime-only builds)
  std::array<const char*, F> fun_names_{};  // names for "cll"
  std::vector<std::uint32_t> lines_;        // source line of each instruction

  // Compiler state, only alive while compile() runs.
  struct cctx
  {
    struct fixup { std::size_t at; std::string tag; int line; };
    std::unordered_map<std::string, std::size_t> names;  // res name -> address
    std::unordered_map<std::string, std::size_t> tags;   // tag -> instruction
    std::vector<fixup> fixups;                           // jumps to resolve
    std::size_t n = 0;                                   // instructions emitted
    std::size_t last_cmp = SIZE_MAX;                     // index of a fusable cmp
    std::size_t last_tag = SIZE_MAX;                     // index of the last tag
    int  line = 0;
    bool ok = true;
  };

  // (ctx, format, ...)
  // Logs "ERROR: ... --in line: n" and marks the compilation as failed.
  // Always returns false.
  bool c_error(cctx& c, const char* fmt, ...);

  // (ctx, line_text)
  // Tokenizes and compiles one source line. Returns false on error.
  bool c_line(cctx& c, std::string_view line);

  // (ctx, token, kind, value)
  // Parses an operand: kind = 'D' (address), 'R' ($ value) or 'I' (*pointer).
  // Checks addresses against N. Returns false on error.
  bool c_operand(cctx& c, std::string_view tok, char& kind, T& value);

  // (ctx, token, value)
  // Parses a number: decimal, 0x hex or 'c' char literal, into T.
  bool c_number(cctx& c, std::string_view tok, T& value);

  // (ctx, opcode, a, b)
  // Appends one instruction (keeps one slot for the final hlt).
  bool c_emit(cctx& c, int opc, std::size_t a, T b);

  // (ctx, opcode, tag)
  // Appends a jump whose target is resolved at the end of compile().
  bool c_emit_jump(cctx& c, int opc, std::string_view tag);
#endif
};


#include "mmcode_defs.hpp"
