#pragma once

// ============================================================================
// meta_execution_context: coroutine execution contexts that switch to a real
// function stack.
//
// One swap_context (callee-saved GPR/FP state + stack pointer), one
// bump-allocated stack and an entry trampoline are all this needs - no
// Boost.Context. GCC/Clang use a naked inline-asm swap_context and the header
// stays header-only; MSVC x64 has neither inline asm nor naked functions, so
// Win64 builds take the switch from
// assemble/meta_execution_context_win64.{s,asm} (GNU as or MASM) and the
// header only declares the entry points. AArch64 links through a small
// file-scope asm block (GCC ignores __attribute__((naked)) there and still
// emits a prologue), following the same meta_abi::aapcs64 frame. The
// trade-off is that it is platform-locked: frame layout, callee-saved set,
// entry alignment and exception unwinding are all bound to the ABI. x86-64
// Win64/SysV and AArch64 AAPCS64 are implemented; every other target #errors
// out instead of degrading silently.
//
// Fiber frames come from stack_arena (bump, never freed, whole-arena reset).
// A bound entry uses one separate allocation for its callable and arguments.
//
// Usage:
//   std::byte memory[256 * 1024];
//   meta_execution::stack_arena arena{memory, sizeof(memory)};
//   using task_fiber = meta_execution::fiber<64 * 1024, true>;
//   task_fiber f{arena, [](task_fiber& self) {
//     ...
//     self.yield<int>(42);         // value survives until the next resume
//   }};
//   while (f.resume()) { ... }     // true for each suspension or final value
//
// A fiber has exactly one owning thread at a time. release() / handoff_to() /
// claim() move a suspended fiber to another thread without copying its stack;
// see fiber_control and "跨线程交接" in the design notes.
//
// Design notes: meta_execution_context.md.
// ============================================================================

#include "meta_abi_range.hpp"
#include "type_safe_aligned_iterator.hpp"

#include <array>
#include <atomic>
#include <concepts>
#include <cstddef>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>


#if defined(_MSC_VER) && defined(_WIN64)
#include <intrin.h>
#endif

#if defined(_WIN64)
#ifndef NOMINMAX
#define NOMINMAX
#endif // !NOMINMAX
#include<windows.h>
#elif defined(__linux__)
#include <cerrno>
#include <sys/mman.h>
#include <unistd.h>
#endif

// MSVC has no GNU inline asm and no naked function on x64. When this macro is
// defined (and whenever MSVC is used) the six low-level entry points below are
// declared extern "C" and implemented in assemble/meta_execution_context_win64.s
// (GNU as, AT&T) or assemble/meta_execution_context_win64.asm (MASM, for the
// MSVC toolset). A build links exactly one of the two. GCC/Clang keep the
// inline versions and stay header-only.
#if defined(META_EXECUTION_CONTEXT_EXTERNAL_ASM) && !defined(_WIN64)
#error "meta_execution_context: external asm is only implemented for Win64"
#endif
#if defined(_MSC_VER) && !defined(_M_X64)
#error "meta_execution_context: MSVC is only supported on x64"
#endif
#if defined(_M_ARM64)
#error "meta_execution_context: MSVC ARM64 context switching is not implemented; use GCC or Clang"
#endif

#if defined(_MSC_VER)
#define META_EXECUTION_ALWAYS_INLINE __forceinline
#else
#define META_EXECUTION_ALWAYS_INLINE inline __attribute__((always_inline))
#endif

// AArch64 support is implemented for GCC and Clang only. MSVC ARM64 has no
// GNU inline asm (and GCC's AArch64 backend ignores __attribute__((naked))),
// so keep every AArch64 branch behind this one macro: x86-64 builds must not
// see any of that code, and an unsupported ARM64 toolchain falls through to
// the clear #error instead of mis-selecting a frame layout.
#if defined(__aarch64__) && (defined(__GNUC__) || defined(__clang__))
#define META_EXECUTION_CONTEXT_AAPCS64 1
#else
#define META_EXECUTION_CONTEXT_AAPCS64 0
#endif

namespace meta_execution {

namespace detail {

#if defined(_WIN64)
using native_abi = meta_abi::win_x64;
#elif META_EXECUTION_CONTEXT_AAPCS64
using native_abi = meta_abi::aapcs64;
#else
using native_abi = meta_abi::sysv_x64;
#endif

using context_layout = meta_abi::meta_abi_range<320, native_abi>;
inline constexpr std::size_t stack_marker_bytes = sizeof(std::uint64_t);

#if META_EXECUTION_CONTEXT_AAPCS64
static_assert(context_layout::ret_address_offset -
                  context_layout::frame_offset ==
              200);
static_assert(context_layout::return_address_offset -
                  context_layout::frame_offset ==
              96);
static_assert(context_layout::fp_offset - context_layout::frame_offset == 112);
static_assert(context_layout::gpr_offset - context_layout::frame_offset == 0);
static_assert(context_layout::sp_offset - context_layout::frame_offset == 192);
static_assert(offsetof(meta_abi::aapcs64_fp_state, d8_d15) == 0);
static_assert(offsetof(meta_abi::aapcs64_fp_state, fpcr) == 64);
static_assert(offsetof(meta_abi::aapcs64_fp_state, fpsr) == 68);
static_assert(offsetof(meta_abi::aapcs64_gpr_state, x18_x30) == 0);
#elif defined(_WIN64)
static_assert(context_layout::ret_address_offset -
                  context_layout::frame_offset ==
              0);
static_assert(context_layout::return_address_offset -
                  context_layout::frame_offset ==
              8);
static_assert(context_layout::fp_offset - context_layout::frame_offset == 48);
static_assert(context_layout::gpr_offset - context_layout::frame_offset == 224);
static_assert(context_layout::sp_offset - context_layout::frame_offset == 288);
static_assert(offsetof(meta_abi::win_x64_fp_state, xmm6_xmm15) == 0);
static_assert(offsetof(meta_abi::win_x64_fp_state, control) == 160);
static_assert(offsetof(meta_abi::win_x64_gpr_state, rbx) == 0);
static_assert(offsetof(meta_abi::win_x64_gpr_state, rbp) == 8);
static_assert(offsetof(meta_abi::win_x64_gpr_state, rdi) == 16);
static_assert(offsetof(meta_abi::win_x64_gpr_state, rsi) == 24);
static_assert(offsetof(meta_abi::win_x64_gpr_state, r12) == 32);
static_assert(offsetof(meta_abi::win_x64_gpr_state, r13) == 40);
static_assert(offsetof(meta_abi::win_x64_gpr_state, r14) == 48);
static_assert(offsetof(meta_abi::win_x64_gpr_state, r15) == 56);
#else
static_assert(context_layout::fp_offset - context_layout::frame_offset == 16);
static_assert(context_layout::gpr_offset - context_layout::frame_offset == 32);
static_assert(context_layout::sp_offset - context_layout::frame_offset == 80);
static_assert(offsetof(meta_abi::x86_fp_state, control) == 0);
static_assert(offsetof(meta_abi::sysv_x64_gpr_state, rbx) == 0);
static_assert(offsetof(meta_abi::sysv_x64_gpr_state, rbp) == 8);
static_assert(offsetof(meta_abi::sysv_x64_gpr_state, r12) == 16);
static_assert(offsetof(meta_abi::sysv_x64_gpr_state, r13) == 24);
static_assert(offsetof(meta_abi::sysv_x64_gpr_state, r14) == 32);
static_assert(offsetof(meta_abi::sysv_x64_gpr_state, r15) == 40);
#endif
static_assert(offsetof(meta_abi::x86_control, x87_control_word) == 4);

struct context {
  alignas(16) std::array<std::byte, context_layout::frame_bytes> frame{};
};

// ---------------------------------------------------------------------------
// swap_context(from, to)
//
// The arguments are frame bases using meta_abi_range's fixed layout. The
// current RSP is saved in the frame's SP slot; restoring a context loads its
// nonvolatile registers and then returns through the saved stack address.
// ---------------------------------------------------------------------------
#if defined(_MSC_VER) || (defined(META_EXECUTION_CONTEXT_EXTERNAL_ASM) && defined(_WIN64))

// MSVC x64 has neither GNU inline asm nor a naked function, so Win64 builds
// take the switch from assemble/meta_execution_context_win64.s (GNU as, AT&T)
// or assemble/meta_execution_context_win64.asm (MASM, ml64): only the entry
// points are declared here with C linkage, the call sites stay the same.
// Both files implement the identical contract - offsets are pinned by the
// static_asserts above and in meta_abi_range.
extern "C" {
void meta_execution_context_swap(std::byte* from, std::byte* to) noexcept;
void* meta_execution_context_stack_pointer() noexcept;
std::uint32_t meta_execution_context_read_mxcsr() noexcept;
void meta_execution_context_write_mxcsr(std::uint32_t value) noexcept;
std::uint16_t meta_execution_context_read_fpucw() noexcept;
void meta_execution_context_write_fpucw(std::uint16_t value) noexcept;
}

inline void swap_context(std::byte* from, std::byte* to) noexcept {
  meta_execution_context_swap(from, to);
}

#elif defined(_WIN64) && (defined(__GNUC__) || defined(__clang__))

// Win64: xmm6..xmm15 are callee-saved. These offsets are pinned to win_x64.
__attribute__((naked, noinline, used)) void swap_context(std::byte* /*from*/,
                                                          std::byte* /*to*/) {
  __asm__ volatile(
      "movq %rbx, 224(%rcx)\n\t"
      "movq %rbp, 232(%rcx)\n\t"
      "movq %rdi, 240(%rcx)\n\t"
      "movq %rsi, 248(%rcx)\n\t"
      "movq %r12, 256(%rcx)\n\t"
      "movq %r13, 264(%rcx)\n\t"
      "movq %r14, 272(%rcx)\n\t"
      "movq %r15, 280(%rcx)\n\t"
      "movups %xmm6, 48(%rcx)\n\t"
      "movups %xmm7, 64(%rcx)\n\t"
      "movups %xmm8, 80(%rcx)\n\t"
      "movups %xmm9, 96(%rcx)\n\t"
      "movups %xmm10, 112(%rcx)\n\t"
      "movups %xmm11, 128(%rcx)\n\t"
      "movups %xmm12, 144(%rcx)\n\t"
      "movups %xmm13, 160(%rcx)\n\t"
      "movups %xmm14, 176(%rcx)\n\t"
      "movups %xmm15, 192(%rcx)\n\t"
      "stmxcsr 208(%rcx)\n\t"
      "fnstcw 212(%rcx)\n\t"
      "movq %rsp, 288(%rcx)\n\t"
      "movq 288(%rdx), %rax\n\t"
      "ldmxcsr 208(%rdx)\n\t"
      "fldcw 212(%rdx)\n\t"
      "movups 48(%rdx), %xmm6\n\t"
      "movups 64(%rdx), %xmm7\n\t"
      "movups 80(%rdx), %xmm8\n\t"
      "movups 96(%rdx), %xmm9\n\t"
      "movups 112(%rdx), %xmm10\n\t"
      "movups 128(%rdx), %xmm11\n\t"
      "movups 144(%rdx), %xmm12\n\t"
      "movups 160(%rdx), %xmm13\n\t"
      "movups 176(%rdx), %xmm14\n\t"
      "movups 192(%rdx), %xmm15\n\t"
      "movq 224(%rdx), %rbx\n\t"
      "movq 232(%rdx), %rbp\n\t"
      "movq 240(%rdx), %rdi\n\t"
      "movq 248(%rdx), %rsi\n\t"
      "movq 256(%rdx), %r12\n\t"
      "movq 264(%rdx), %r13\n\t"
      "movq 272(%rdx), %r14\n\t"
      "movq 280(%rdx), %r15\n\t"
      "movq %rax, %rsp\n\t"
      "ret\n\t");
}

#elif defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))

// SysV AMD64: rdi = from, rsi = to; six callee-saved GPRs and no callee-saved
// XMM. MXCSR control bits and the x87 control word are callee-saved as well.
__attribute__((naked, noinline, used)) void swap_context(std::byte* /*from*/,
                                                          std::byte* /*to*/) {
  __asm__ volatile(
      "movq %rbx, 32(%rdi)\n\t"
      "movq %rbp, 40(%rdi)\n\t"
      "movq %r12, 48(%rdi)\n\t"
      "movq %r13, 56(%rdi)\n\t"
      "movq %r14, 64(%rdi)\n\t"
      "movq %r15, 72(%rdi)\n\t"
      "stmxcsr 16(%rdi)\n\t"
      "fnstcw 20(%rdi)\n\t"
      "movq %rsp, 80(%rdi)\n\t"
      "movq 80(%rsi), %rax\n\t"
      "ldmxcsr 16(%rsi)\n\t"
      "fldcw 20(%rsi)\n\t"
      "movq 32(%rsi), %rbx\n\t"
      "movq 40(%rsi), %rbp\n\t"
      "movq 48(%rsi), %r12\n\t"
      "movq 56(%rsi), %r13\n\t"
      "movq 64(%rsi), %r14\n\t"
      "movq 72(%rsi), %r15\n\t"
      "movq %rax, %rsp\n\t"
      "ret\n\t");
}

#elif META_EXECUTION_CONTEXT_AAPCS64

// AAPCS64: x19..x29, x30, d8..d15 and FPCR/FPSR are the callee-saved state a
// public call boundary carries. x18 is the platform register, so its slot in
// the frame exists (aapcs64_gpr_state starts at x18) but it is neither saved
// nor restored. Offsets follow meta_abi::aapcs64, pinned by the static_asserts
// above: GPR block @0 (x18..x30), FP block @112 (d8..d15 at 112..175,
// FPCR @176, FPSR @180), saved SP @192, resume PC @200.
//
// GCC on AArch64 ignores __attribute__((naked)) (it warns and still emits a
// prologue/epilogue), so the switch is a file-scope asm function marked weak
// to keep the header usable from several TUs. Clang would accept a naked
// function, but sharing one form avoids a second, divergent copy. The LR of
// the call is stored in the independent resume-PC slot; restoring always
// jumps through it with `br`, so the initial entry trampoline and every later
// resume take the same path (meta_abi_range.md §5, ARM/RISC-V link-register
// ABIs).
extern "C" void swap_context(std::byte* /*from*/, std::byte* /*to*/) noexcept;

__asm__(
    ".text\n"
    ".p2align 2\n"
    ".weak swap_context\n"
    ".type swap_context, %function\n"
    "swap_context:\n"
    "stp x19, x20, [x0, #8]\n"
    "stp x21, x22, [x0, #24]\n"
    "stp x23, x24, [x0, #40]\n"
    "stp x25, x26, [x0, #56]\n"
    "stp x27, x28, [x0, #72]\n"
    "str x29, [x0, #88]\n"
    "str x30, [x0, #200]\n"
    "stp d8, d9, [x0, #112]\n"
    "stp d10, d11, [x0, #128]\n"
    "stp d12, d13, [x0, #144]\n"
    "stp d14, d15, [x0, #160]\n"
    "mrs x2, fpcr\n"
    "str w2, [x0, #176]\n"
    "mrs x3, fpsr\n"
    "str w3, [x0, #180]\n"
    "mov x2, sp\n"
    "str x2, [x0, #192]\n"
    "ldr x16, [x1, #200]\n"
    "ldp d8, d9, [x1, #112]\n"
    "ldp d10, d11, [x1, #128]\n"
    "ldp d12, d13, [x1, #144]\n"
    "ldp d14, d15, [x1, #160]\n"
    "ldr w2, [x1, #176]\n"
    "msr fpcr, x2\n"
    "ldr w2, [x1, #180]\n"
    "msr fpsr, x2\n"
    "ldp x19, x20, [x1, #8]\n"
    "ldp x21, x22, [x1, #24]\n"
    "ldp x23, x24, [x1, #40]\n"
    "ldp x25, x26, [x1, #56]\n"
    "ldp x27, x28, [x1, #72]\n"
    "ldr x29, [x1, #88]\n"
    "ldr x30, [x1, #96]\n"
    "ldr x2, [x1, #192]\n"
    "mov sp, x2\n"
    "br x16\n"
    ".size swap_context, .-swap_context\n");

#else
#error "meta_execution_context: only x86-64 Win64/SysV and AArch64 AAPCS64 context switching is implemented"
#endif

// ---------------------------------------------------------------------------
// MXCSR / x87 control word access.
//
// prepare_stack seeds a fresh stack from the creator's FP control state, and
// the smoke test flips FP modes per fiber. MSVC (and any external-asm build)
// gets these from the assembly file; GNU builds keep the inline version and
// stay header-only.
// ---------------------------------------------------------------------------
#if defined(_MSC_VER) || (defined(META_EXECUTION_CONTEXT_EXTERNAL_ASM) && defined(_WIN64))

inline std::uint32_t read_mxcsr() noexcept {
  return meta_execution_context_read_mxcsr();
}
inline void write_mxcsr(std::uint32_t value) noexcept {
  meta_execution_context_write_mxcsr(value);
}
inline std::uint16_t read_fpucw() noexcept {
  return meta_execution_context_read_fpucw();
}
inline void write_fpucw(std::uint16_t value) noexcept {
  meta_execution_context_write_fpucw(value);
}

#else

#if META_EXECUTION_CONTEXT_AAPCS64

// AArch64 has no MXCSR/x87 control word; the equivalents that a context has to
// carry are FPCR (rounding mode, flush-to-zero, trap enables) and FPSR
// (cumulative exception flags). They keep the same frame slots: the FP control
// block is FPCR followed by FPSR, so read_mxcsr/read_fpucw keep the meaning
// "first/second control word of this ABI" for prepare_stack.
inline std::uint32_t read_fpcr() noexcept {
  std::uint64_t value = 0;
  __asm__ __volatile__("mrs %0, fpcr" : "=r"(value));
  return static_cast<std::uint32_t>(value);
}
inline void write_fpcr(std::uint32_t value) noexcept {
  __asm__ __volatile__("msr fpcr, %0"
                       :
                       : "r"(static_cast<std::uint64_t>(value)));
}
inline std::uint32_t read_fpsr() noexcept {
  std::uint64_t value = 0;
  __asm__ __volatile__("mrs %0, fpsr" : "=r"(value));
  return static_cast<std::uint32_t>(value);
}
inline void write_fpsr(std::uint32_t value) noexcept {
  __asm__ __volatile__("msr fpsr, %0"
                       :
                       : "r"(static_cast<std::uint64_t>(value)));
}

inline std::uint32_t read_mxcsr() noexcept { return read_fpcr(); }
inline void write_mxcsr(std::uint32_t value) noexcept { write_fpcr(value); }
inline std::uint16_t read_fpucw() noexcept {
  return static_cast<std::uint16_t>(read_fpsr() & 0xffffu);
}
inline void write_fpucw(std::uint16_t value) noexcept {
  const std::uint32_t fpsr = read_fpsr();
  write_fpsr((fpsr & 0xffff0000u) | value);
}

#else

inline std::uint32_t read_mxcsr() noexcept {
  std::uint32_t value = 0;
  __asm__ __volatile__("stmxcsr %0" : "=m"(value));
  return value;
}
inline void write_mxcsr(std::uint32_t value) noexcept {
  __asm__ __volatile__("ldmxcsr %0" : : "m"(value));
}
inline std::uint16_t read_fpucw() noexcept {
  std::uint16_t value = 0;
  __asm__ __volatile__("fnstcw %0" : "=m"(value));
  return value;
}
inline void write_fpucw(std::uint16_t value) noexcept {
  __asm__ __volatile__("fldcw %0" : : "m"(value));
}

#endif
#endif

// ---------------------------------------------------------------------------
// TEB stack limits (Win64)
//
// x64 Windows decides whether a frame belongs to the current thread by checking
// the active rsp against the TEB's StackBase / StackLimit. A hand-rolled swap
// that only moves rsp therefore leaves the old limits in place: a fiber stack
// carved out of the thread stack keeps working by accident (its addresses are
// inside the thread stack range), but a fiber stack on the heap or in static
// storage makes throw/catch miss every handler - even a `catch` in the same
// function - and the process dies on an unhandled C++ exception. resume() and
// suspend() therefore publish the target stack's limits around the swap. SysV
// needs none of this: unwinding is FDE based and has no stack-bound check.
// ---------------------------------------------------------------------------
#if defined(_WIN64) && defined(_MSC_VER)

struct stack_limits {
  void* base = nullptr;
  void* limit = nullptr;
};

inline stack_limits read_stack_limits() noexcept {
  return stack_limits{reinterpret_cast<void*>(__readgsqword(0x08)),
                      reinterpret_cast<void*>(__readgsqword(0x10))};
}
inline void write_stack_limits(stack_limits limits) noexcept {
  __writegsqword(0x08, reinterpret_cast<std::uint64_t>(limits.base));
  __writegsqword(0x10, reinterpret_cast<std::uint64_t>(limits.limit));
}
inline void write_stack_limits(void* base, void* limit) noexcept {
  write_stack_limits(stack_limits{base, limit});
}

#elif defined(_WIN64)

struct stack_limits {
  void* base = nullptr;
  void* limit = nullptr;
};

inline stack_limits read_stack_limits() noexcept {
  stack_limits limits{};
  __asm__ __volatile__("movq %%gs:0x08, %0" : "=r"(limits.base));
  __asm__ __volatile__("movq %%gs:0x10, %0" : "=r"(limits.limit));
  return limits;
}
inline void write_stack_limits(stack_limits limits) noexcept {
  __asm__ __volatile__("movq %0, %%gs:0x08" : : "r"(limits.base) : "memory");
  __asm__ __volatile__("movq %0, %%gs:0x10" : : "r"(limits.limit) : "memory");
}
inline void write_stack_limits(void* base, void* limit) noexcept {
  write_stack_limits(stack_limits{base, limit});
}

#else

struct stack_limits {
  void* base = nullptr;
  void* limit = nullptr;
};

inline constexpr stack_limits read_stack_limits() noexcept { return {}; }
inline constexpr void write_stack_limits(stack_limits) noexcept {}
inline constexpr void write_stack_limits(void*, void*) noexcept {}

#endif

}  // namespace detail

using context = detail::context;

class fiber_control;
template <std::size_t StackBytes, bool HasYieldValue = false>
class fiber;

// A C++ throw never crosses a swap_context: it unwinds the stack it is thrown
// on. On Win64 the OS exception dispatcher therefore runs on the fiber's own
// stack, and it needs several KiB before any handler - our catch(...) in
// fiber_control::run() included - can run. Under that budget the dispatch
// itself faults inside ntdll!chkstk (KiUserExceptionDispatcher -> stack probe),
// and the resulting access violation cannot be caught at all: the process dies
// with no handler reached. The floor is runtime-dependent, measured on
// x86-64 Win64 with a trivial throw/catch body: 8 KiB for GCC 16.2 +
// libstdc++/libgcc_s (7 KiB faults), 18 KiB for clang 23 + libc++/libunwind
// (17 KiB faults), -O0 and -O2 alike. Catching inside the fiber body does not
// lower it: the cost is entering the dispatcher, not finding a handler. This
// constant takes the safe upper bound so it holds whatever a TU links; a fiber
// below it is an exception-free zone, give it at least this much if its body
// may throw.
inline constexpr std::size_t min_stack_for_exceptions = 24 * 1024;

// Currently running fiber, or nullptr on the main flow.
inline thread_local fiber_control* running_fiber = nullptr;

namespace detail {

// First landing point when a fresh stack is ret'ed into: an ordinary C++
// function whose entry rsp already satisfies the ABI "just called" alignment
// (see prepare_stack), so it may run a normal prologue. Defined after fiber
// because it needs the complete type.
[[noreturn]] void fiber_trampoline();

template <class T>
decltype(auto) forward_entry_arg(T& arg) {
  if constexpr (std::is_reference_v<std::unwrap_reference_t<T>>) {
    return arg.get();
  } else {
    return std::move(arg);
  }
}

template <class Fiber, class Fn, class... Args>
  requires std::invocable<Fn&, Fiber&,
                          decltype(forward_entry_arg(std::declval<Args&>()))...>
class bound_fiber_entry {
  using range_type = type_safe_aligned::type_safe_aligned_range<0, Fn, Args...>;
  using indices = typename meta_states::run<
      meta_ios::stream_states_co<>, meta_iostream::meta_ostream<>,
      meta_iostream::index_sequence_istream<1 + sizeof...(Args)>>::type::to_t;

 public:
  template <class F, class... A>
  explicit bound_fiber_entry(F&& fn, A&&... args) {
    type_safe_aligned::initialize(range_type{storage_}, std::forward<F>(fn),
                                  std::forward<A>(args)...);
  }

  ~bound_fiber_entry() {
    type_safe_aligned::destroy_range(range_type{storage_});
  }

  void invoke(Fiber& self) { invoke(self, indices{}); }

 private:
  template <class F, class... I>
  void invoke(Fiber& self, exp_utilities::exp_list<F, I...>) {
    range_type range{storage_};
    std::invoke(range.template get<F::value>(), self,
                forward_entry_arg(range.template get<I::value>())...);
  }

  alignas(type_safe_aligned::max_alignof_v<Fn, Args...>)
      std::byte storage_[range_type::bytes];
};

#if defined(_WIN64)
  class virtual_stack_reservation{
    public:
     explicit virtual_stack_reservation(std::size_t bytes)
      : base_(static_cast<std::byte*>(
            ::VirtualAlloc(nullptr, bytes, MEM_RESERVE, PAGE_NOACCESS))){
              if(base_ == nullptr){
                const auto error = ::GetLastError();
                throw std::system_error(static_cast<int>(error), std::system_category(),
                                        "VirtualAlloc(MEM_RESERVE)");
              }

     }

     virtual_stack_reservation(const virtual_stack_reservation&) = delete;
     virtual_stack_reservation& operator=(const virtual_stack_reservation&) = delete;

     ~virtual_stack_reservation() noexcept{
      if(!::VirtualFree(base_, 0, MEM_RELEASE)) std::abort();
     }
    
     std::byte* data() const noexcept{ return base_; }
    
    private:
     std::byte* base_;
  };

  inline std::size_t windows_page_size() noexcept{
    SYSTEM_INFO info{};
    ::GetSystemInfo(&info);
    return info.dwPageSize;
  }
#elif defined(__linux__)
class virtual_stack_reservation {
 public:
  explicit virtual_stack_reservation(std::size_t bytes) : bytes_(bytes) {
    void* base = ::mmap(nullptr, bytes_, PROT_NONE,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED)
      throw std::system_error(errno, std::generic_category(), "mmap fiber arena");
    base_ = static_cast<std::byte*>(base);
  }

  virtual_stack_reservation(virtual_stack_reservation const&) = delete;
  virtual_stack_reservation& operator=(virtual_stack_reservation const&) = delete;

  ~virtual_stack_reservation() noexcept {
    if (::munmap(base_, bytes_) != 0) std::abort();
  }

  std::byte* data() const noexcept { return base_; }

 private:
  std::size_t bytes_;
  std::byte* base_;
};

inline std::size_t linux_page_size() {
  const auto bytes = ::sysconf(_SC_PAGESIZE);
  if (bytes <= 0)
    throw std::runtime_error("could not determine Linux page size");
  return static_cast<std::size_t>(bytes);
}
#endif

#if defined(_WIN64) || defined(__linux__)
  struct guarded_stack_layout{
    std::size_t stack_begin;
    std::size_t stack_end;
    std::size_t next_offset;
  };

  inline std::optional<guarded_stack_layout> plan_guarded_stack(
    std::size_t arena_bytes, std::size_t cursor,
    std::size_t stack_bytes, std::size_t page_size)noexcept{
      if (page_size == 0 || cursor % page_size != 0 ||
         cursor > arena_bytes || stack_bytes < stack_marker_bytes){
          return std::nullopt;
         }
      const auto remaining = arena_bytes - cursor;
      if (remaining < page_size) return std::nullopt;

      const auto available = remaining - page_size;
      if (stack_bytes > available) return std::nullopt;
      
      const auto tail = stack_bytes % page_size;
      const auto padding = tail == 0 ? 0 : page_size - tail;
      if (padding > available - stack_bytes) return std::nullopt;

      const auto stack_begin = cursor + page_size;
      const auto stack_end = stack_begin + stack_bytes;
      return guarded_stack_layout{ stack_begin, stack_end, stack_end + padding};
    }
#endif

}  // namespace detail

// ---------------------------------------------------------------------------
// stack_arena: bump-allocates downward-growing fiber stacks from one block.
// Stacks are not individually freed; reset() rewinds the whole arena.
// ---------------------------------------------------------------------------
class stack_arena {
 public:
  struct bounds {
    std::byte* low;
    std::byte* high;
  };

  stack_arena(void* memory, std::size_t bytes) noexcept
      : base_(static_cast<std::byte*>(memory)),
        size_(bytes),
        cursor_(static_cast<std::byte*>(memory)) {}
#if defined(_WIN64) || defined(__linux__)
  explicit stack_arena(std::size_t bytes)
    : reservation_(std::in_place, bytes),
#if defined(_WIN64)
      page_size_(detail::windows_page_size()),
#else
      page_size_(detail::linux_page_size()),
#endif
      base_(reservation_->data()),
      size_(bytes),
      cursor_(base_){}
#endif

  // Owned arenas leave a guard page below each stack's writable span.
  bounds allocate(std::size_t bytes) {
#if defined(_WIN64) || defined(__linux__)
    if (reservation_) {
      const auto layout = detail::plan_guarded_stack(size_, used(), bytes, page_size_);
      if (!layout) std::abort();

      auto * low = base_ + layout->stack_begin;
      const auto commit_bytes = layout->next_offset - layout->stack_begin;
#if defined(_WIN64)
      if (::VirtualAlloc(low, commit_bytes, MEM_COMMIT, PAGE_READWRITE) == nullptr) {
        const auto error = GetLastError();
        throw std::system_error(static_cast<int>(error), std::system_category(),
                                "VirtualAlloc(MEMC_COMMIT)");
      }
#else
      if (::mprotect(low, commit_bytes, PROT_READ | PROT_WRITE) != 0)
        throw std::system_error(errno, std::generic_category(),
                                "mprotect fiber stack");
#endif

      std::memset(low, 0, detail::stack_marker_bytes);
      cursor_ = base_ + layout->next_offset;
      return {low, base_ + layout->stack_end};
    }
#endif
    constexpr std::size_t alignment = 64;
    auto* low = reinterpret_cast<std::byte*>(
        (reinterpret_cast<std::uintptr_t>(cursor_) + alignment - 1) &
        ~std::uintptr_t{alignment - 1});
    auto* high = low + bytes;
    if (high > base_ + size_) std::abort();
    std::memset(low, 0, detail::stack_marker_bytes);
    cursor_ = high;
    return {low, high};
  }

  std::size_t used() const noexcept {
    return static_cast<std::size_t>(cursor_ - base_);
  }
  std::size_t size() const noexcept { return size_; }
  void reset() noexcept {
#if defined(_WIN64) || defined(__linux__)
    if (reservation_) {
      const auto bytes = used();
#if defined(_WIN64)
      if (bytes != 0 && !::VirtualFree(base_, bytes, MEM_DECOMMIT)) {
        std::abort();
      }
#else
      if (bytes != 0 &&
          (::mprotect(base_, bytes, PROT_NONE) != 0 ||
           ::madvise(base_, bytes, MADV_DONTNEED) != 0))
        std::abort();
#endif
      cursor_ = base_;
      return;
    } 
#endif
    std::memset(base_, 0, size_);
    cursor_ = base_;
  }

 private:
#if defined(_WIN64) || defined(__linux__)
  std::optional<detail::virtual_stack_reservation> reservation_;
  std::size_t page_size_ = 0;
#endif
  std::byte* base_;
  std::size_t size_;
  std::byte* cursor_;
};

class fiber_control {
 public:
  fiber_control(fiber_control const&) = delete;
  fiber_control& operator=(fiber_control const&) = delete;

  // -------------------------------------------------------------------------
  // 跨线程交接 / cross-thread handoff
  //
  // A fiber has exactly one owning thread at a time. The creating thread owns
  // it first, and every resume()/resume_with() leaves ownership on the thread
  // that issued the call. Only the owner may resume the fiber, read its
  // yielded value, hand it off, or destroy it; every other thread gets a
  // std::logic_error instead of a silent data race.
  //
  // Moving a suspended fiber to another thread:
  //
  //   owner:     fiber.release();            // or fiber.handoff_to(next_id)
  //   receiver:  fiber.claim();              // not needed after handoff_to
  //              fiber.resume();
  //
  // release()/handoff_to() store the owner with release ordering and
  // claim()/resume() load it with acquire ordering, so everything the previous
  // owner wrote - a yielded value, a pending yield_for() request, objects on
  // the fiber stack - is visible to the next owner. Everything else still has
  // to be synchronized by the caller: pass the pointer through your own queue
  // or lock, and keep the arena and every borrowed argument alive for the whole
  // handoff. Only a fiber that is not running may be handed off.
  // -------------------------------------------------------------------------
  // Bytes left between the stack we are standing on and its low end. On an
  // ordinary thread stack (no running fiber) this is meaningless and huge;
  // callers use it only to judge whether a throw can be dispatched.
  std::size_t stack_headroom() const noexcept {
    std::byte probe{};
    const auto sp = reinterpret_cast<std::uintptr_t>(std::addressof(probe));
    const fiber_control* active = running_fiber;
    const auto low = active != nullptr
                         ? reinterpret_cast<std::uintptr_t>(active->stack_.low)
                         : std::uintptr_t{0};
    return static_cast<std::size_t>(sp - low);
  }

  // Whether a throw on this stack can reach a handler at all; see
  // min_stack_for_exceptions. False means "do not throw here".
  bool throw_fits_on_this_stack() const noexcept {
    return stack_headroom() >= min_stack_for_exceptions;
  }

  // Error path used instead of `throw std::logic_error`. On a stack that is too
  // small to dispatch an exception, the throw would fault inside the Win64
  // dispatcher and kill the process with an uncatchable access violation (see
  // min_stack_for_exceptions). There the running fiber records the message and
  // stops for good; whoever resumed it rethrows on its own stack, so a misuse is
  // still a catchable logic_error at the resume()/release() call site. Such a
  // fiber does not unwind its body - acceptable for a programming error, and
  // unavoidable below the dispatcher budget.
  [[noreturn]] void raise(std::string message) const {
    fiber_control* active = running_fiber;
    if (active != nullptr &&
        active->stack_headroom() < min_stack_for_exceptions) {
      active->pending_error_.emplace(std::move(message));
      active->final_yield_.reset();
      active->pending_yield_ = nullptr;
      active->finished_ = true;
      active->suspend();
      std::abort();  // suspend() does not return for a finished fiber
    }
    throw std::logic_error(std::move(message));
  }

  std::thread::id owner_thread() const noexcept {
    return owner_.load(std::memory_order_acquire);
  }
  bool owned_by_this_thread() const noexcept {
    return owner_thread() == std::this_thread::get_id();
  }
  // Owner-only observation of the scheduler state.
  bool running() const noexcept { return running_; }
  bool suspended() const noexcept {
    return started_ && !running_ && !finished_;
  }

  // Drop ownership without naming the next owner; any thread may claim().
  void release() {
    require_owner("release");
    require_not_running("release");
    owner_.store(std::thread::id{}, std::memory_order_release);
  }

  // Give ownership directly to `next`; that thread may resume() right away.
  void handoff_to(std::thread::id next) {
    require_owner("handoff_to");
    require_not_running("handoff_to");
    if (next == std::thread::id{}) {
      raise("handoff_to: destination thread id is empty");
    }
    owner_.store(next, std::memory_order_release);
  }

  // Take ownership of a released fiber. Exactly one racer wins.
  void claim() {
    std::thread::id expected{};
    if (!owner_.compare_exchange_strong(expected, std::this_thread::get_id(),
                                        std::memory_order_acq_rel,
                                        std::memory_order_relaxed)) {
      raise("claim: fiber is still owned by another thread");
    }
  }

  bool resume() {
    return resume_impl(nullptr, nullptr);
  }

  template<class T>
    requires(std::same_as<T, std::remove_cvref_t<T>> &&
             std::constructible_from<T, T&&>)
  bool resume_with(T value) {
    return resume_impl(&yield_type_token<T>, std::addressof(value));
  }

  //Runs target until it yields or finishes, then return to this fiber
  bool yield_to(fiber_control& target) {
    if (running_fiber != this) {
      raise("yield_to requires the currently running fiber");
    }
    return target.resume();
  }
  void suspend() {
    // Same TEB switch in the other direction. The trailing write is redundant
    // after resume() restored the fiber limits before swapping in, but keeps
    // the invariant local to this function.
    detail::write_stack_limits(caller_limits_);
    detail::swap_context(stack_frame_, caller_.frame.data());
    detail::write_stack_limits(stack_.high, stack_.low);
  }

  bool finished() const noexcept { return finished_; }
  META_EXECUTION_ALWAYS_INLINE std::byte* stack_low() const noexcept {
    return stack_.low;
  }
  META_EXECUTION_ALWAYS_INLINE std::byte* stack_high() const noexcept {
    return stack_.high;
  }
  bool owns(std::byte const* pointer) const noexcept {
    return pointer >= stack_.low && pointer < stack_.high;
  }

  [[noreturn]] void run() {
    try {
      entry_(entry_object_);
    } catch (...) {
      failure_ = std::current_exception();
      final_yield_.reset();
    }
    finished_ = true;
    suspend();
    std::abort();
  }

 protected:
  template <std::size_t StackBytes, bool HasYieldValue>
  fiber_control(stack_arena& arena,
                std::integral_constant<std::size_t, StackBytes>,
                std::bool_constant<HasYieldValue>,
                void* entry_object,
                void (*entry)(void*))
      : entry_object_(entry_object), entry_(entry) {
    static_assert(
        !HasYieldValue ||
            (StackBytes % 16 == 0 &&
             StackBytes <= std::numeric_limits<std::size_t>::max() -
                               sizeof(void*)),
        "value-yield fibers require a 16-byte-sized range and room for a pointer");
    constexpr std::size_t storage_bytes =
        StackBytes + (HasYieldValue ? sizeof(void*) : 0);
    using layout_type =
        meta_abi::meta_abi_range<storage_bytes, detail::native_abi>;
    static_assert(!HasYieldValue ||
                  storage_bytes - layout_type::layout_bytes == sizeof(void*));
    stack_ = arena.allocate(storage_bytes);
    layout_type layout{std::span<std::byte>{stack_.low, storage_bytes}};
    stack_frame_ = layout.frame();
    if constexpr (HasYieldValue) {
      yield_slot_ = layout.layout_end();
      std::memset(yield_slot_, 0, sizeof(void*));
    } else {
      yield_slot_ =
          reinterpret_cast<std::byte*>(&unused_yield_slot_storage_);
    }
    prepare_stack(layout);
  }

  void publish_yielded_address(void* value) noexcept {
    std::memcpy(yield_slot_, &value, sizeof(value));
  }

  void* yielded_address() const noexcept {
    void* value = nullptr;
    std::memcpy(&value, yield_slot_, sizeof(value));
    return value;
  }
  struct yield_request {
    const void* expected_type;
    void* incoming_value = nullptr;
  };

  template<class T>
  static inline constexpr std::byte yield_type_token{};

  template<class T>
  void stage_final_yield(T&& value) {
    if (running_fiber != this) {
      raise("yield_final requires the currently running fiber");
    }
    if (final_yield_) {
      raise("a final yield is already pending");
    }
    final_yield_ = std::make_unique<stored_final_yield<T>>(std::move(value));
  }

  template<class T>
  T const* final_yielded_value() const noexcept {
    if (final_yield_ && final_yield_->token == &yield_type_token<T>) {
      return std::addressof(static_cast<stored_final_yield<T> const&>(*final_yield_).value);
    }
    return nullptr;
  }

  void* suspend_for(const void* expected_type) {
    if (running_fiber != this) {
      raise("yield_for requires the currently running fiber");
    }

    yield_request request{expected_type};
    pending_yield_ = &request;
    suspend();
    pending_yield_ = nullptr;
    return request.incoming_value;
  }

 private:
  struct final_yield_storage {
    explicit final_yield_storage(const void* type_token) noexcept : token(type_token) {}
    virtual ~final_yield_storage() = default;
    const void* const token;
  };

  template<class T>
  struct stored_final_yield final : final_yield_storage {
    explicit stored_final_yield(T&& item)
        : final_yield_storage(&yield_type_token<T>), value(std::move(item)) {}
    T value;
  };

  template <std::size_t StackBytes>
  void prepare_stack(
      meta_abi::meta_abi_range<StackBytes, detail::native_abi> const& layout) {
    std::memset(layout.frame(), 0,
                meta_abi::meta_abi_range<StackBytes,
                                         detail::native_abi>::frame_bytes);
    auto* trampoline = reinterpret_cast<void*>(&detail::fiber_trampoline);
    std::memcpy(layout.ret_address(), &trampoline, sizeof(trampoline));
    auto* initial_sp = layout.initial_sp();
    std::memcpy(layout.sp(), &initial_sp, sizeof(initial_sp));

    const std::uint32_t mxcsr = detail::read_mxcsr();
    const std::uint16_t fpucw = detail::read_fpucw();
    std::memcpy(layout.fp_control(), &mxcsr, sizeof(mxcsr));
    std::memcpy(layout.fp_control() + sizeof(mxcsr), &fpucw, sizeof(fpucw));
  }
  bool resume_impl(const void* supplied_type, void* incomming_value) {
    require_owner("resume");
    if (running_) {
      raise("resume: fiber is already running");
    }
    for(auto* active = running_fiber; active != nullptr; 
      active = active->active_caller_){
      if(active == this){
        raise("cannot resume a fiber on the active caller chain");
      }
    }
    if (pending_yield_ != nullptr) {
      if (supplied_type == nullptr) {
        raise("fiber is waiting for a value; use resume_with");
      }
      if (supplied_type != pending_yield_->expected_type) {
        raise("resume_with value type does not match yield_for");
      }
      pending_yield_->incoming_value = incomming_value;
    } else if (supplied_type != nullptr) {
      raise("fiber is not waiting for a value");
    }
    if (finished_) {
      final_yield_.reset();
      rethrow_pending_error();
      if (failure_ != nullptr) {
        std::exception_ptr failure = std::exchange(failure_, nullptr);
        std::rethrow_exception(failure);
      }
      return false;
    }
    void* empty = nullptr;
    std::memcpy(yield_slot_, &empty, sizeof(empty));
    fiber_control* previous = running_fiber;
    active_caller_ = previous;
    running_fiber = this;
    // Publish the fiber's stack as the active stack for the TEB, or a thrown
    // exception will not find any handler (Win64 only; no-op elsewhere). The
    // window between this write and the swap only runs a few instructions with
    // no stack traffic, so it is safe on either stack.
    caller_limits_ = detail::read_stack_limits();
    detail::write_stack_limits(stack_.high, stack_.low);
    started_ = true;
    running_ = true;
    detail::swap_context(caller_.frame.data(), stack_frame_);
    running_ = false;
    detail::write_stack_limits(caller_limits_);
    running_fiber = previous;
    active_caller_ = nullptr;
    if (finished_) {
      rethrow_pending_error();
      if (failure_ != nullptr) {
        std::exception_ptr failure = std::exchange(failure_, nullptr);
        std::rethrow_exception(failure);
      }
    }
    return !finished_ || final_yield_ != nullptr;
  }

  void rethrow_pending_error() {
    if (!pending_error_.has_value()) return;
    std::string message = std::move(*pending_error_);
    pending_error_.reset();
    raise(std::move(message));  // bounces once more on a small resumer stack
  }

  void require_owner(char const* operation) const {
    if (!owned_by_this_thread()) {
      raise(std::string(operation) +
            ": fiber is not owned by the calling thread; "
            "claim() it or wait for a handoff");
    }
  }

  void require_not_running(char const* operation) const {
    if (running_) {
      raise(std::string(operation) +
            ": fiber is running; only a suspended fiber can "
            "be handed off");
    }
  }

 protected:
  // -------------------------------------------------------------------------
  // Restart support (see fiber::restart_with). A finished fiber can run a new
  // entry on the same stack, so reusing a slot does not consume the arena.
  //
  // rearm_stack rebuilds the frame exactly the way the constructor seeded it:
  // the same memset, trampoline return address, initial SP and FP control
  // words. reset_for_restart clears everything an earlier run left behind -
  // a pending failure would otherwise be rethrown by the next resume(), and a
  // stale yield slot would hand out a dangling pointer.
  //
  // The entry object itself is installed by the derived class. It travels as a
  // type-erased pointer whose deleter was instantiated at the installing call
  // site, so this class never needs to know the callable or argument types.
  // -------------------------------------------------------------------------
  template <std::size_t StorageBytes>
  void rearm_stack() noexcept {
    using layout_type =
        meta_abi::meta_abi_range<StorageBytes, detail::native_abi>;
    layout_type layout{std::span<std::byte>{stack_low(), StorageBytes}};
    prepare_stack(layout);
  }

  void reset_for_restart() noexcept {
    finished_ = false;
    started_ = false;
    failure_ = nullptr;
    pending_error_.reset();
    pending_yield_ = nullptr;
    final_yield_.reset();
    void* empty = nullptr;
    std::memcpy(yield_slot_, &empty, sizeof(empty));
  }

  detail::context caller_{};
  detail::stack_limits caller_limits_{};
  void* unused_yield_slot_storage_ = nullptr;
  void* entry_object_;
  void (*entry_)(void*);
  stack_arena::bounds stack_{};
  std::byte* stack_frame_ = nullptr;
  std::byte* yield_slot_ = nullptr;
  std::atomic<std::thread::id> owner_{std::this_thread::get_id()};
  bool started_ = false;
  bool running_ = false;
  bool finished_ = false;
  std::exception_ptr failure_{};
  // Set when raise() could not dispatch an exception on this fiber's stack; the
  // next resume() of the finished fiber rethrows it on the caller's stack.
  std::optional<std::string> pending_error_{};
  std::unique_ptr<final_yield_storage> final_yield_;
  fiber_control* active_caller_ = nullptr;
  yield_request* pending_yield_ = nullptr;
};

// ---------------------------------------------------------------------------
// fiber: one real stack plus one save point. Yield-value storage is opt-in and
// part of the type so a fiber without that slot cannot publish a value.
// ---------------------------------------------------------------------------
template <std::size_t StackBytes, bool HasYieldValue>
class fiber : public fiber_control {
 public:
  using entry_type = void (*)(fiber&);

  fiber(stack_arena& arena, entry_type entry)
      : fiber_control(arena,
                      std::integral_constant<std::size_t, StackBytes>{},
                      std::bool_constant<HasYieldValue>{}, this, &invoke_entry),
        entry_(entry) {}

  template <class Fn, class... Args>
    requires((sizeof...(Args) != 0 || !std::convertible_to<Fn, entry_type>) &&
             (!std::is_lvalue_reference_v<Args> && ...) &&
             std::constructible_from<std::decay_t<Fn>, Fn> &&
             (std::constructible_from<std::decay_t<Args>, Args> && ...) &&
             std::invocable<std::decay_t<Fn>&, fiber&,
                            decltype(detail::forward_entry_arg(
                                std::declval<std::decay_t<Args>&>()))...>)
  fiber(stack_arena& arena, Fn&& fn, Args&&... args)
      : fiber(arena, std::make_unique<detail::bound_fiber_entry<
                         fiber, std::decay_t<Fn>, std::decay_t<Args>...>>(
                         std::forward<Fn>(fn), std::forward<Args>(args)...)) {}

  // Replace the entry callable (and its bound arguments), then rewind the stack
  // so the fiber runs the new entry from the top. The previous entry is
  // destroyed, arguments included; that is what lets one fixed slot reuse a
  // single fiber (and its one stack) instead of allocating per task.
  //
  // Allowed only for a finished or never-started fiber. A suspended fiber would
  // skip the destructors of its live locals, so that path raises
  // std::logic_error; so does a running fiber or a foreign thread.
  //
  // The callable and arguments live in a heap entry of this call site's type;
  // the fiber keeps a pointer plus that deleter, so restarting with a different
  // callable/argument type is fine and the fiber object does not grow. The new
  // entry is built before the old one is replaced: if construction throws, the
  // fiber and its prepared frame are untouched.
  template <class Fn, class... Args>
    requires((!std::is_lvalue_reference_v<Args> && ...) &&
             std::constructible_from<std::decay_t<Fn>, Fn> &&
             (std::constructible_from<std::decay_t<Args>, Args> && ...) &&
             std::invocable<std::decay_t<Fn>&, fiber&,
                            decltype(detail::forward_entry_arg(
                                std::declval<std::decay_t<Args>&>()))...>)
  void restart_with(Fn&& fn, Args&&... args) {
    if (!owned_by_this_thread()) {
      raise("restart_with: fiber is not owned by the calling thread");
    }
    if (running()) {
      raise("restart_with: fiber is running");
    }
    if (suspended()) {
      raise("restart_with: only a finished fiber can be restarted");
    }
    using bound_type = detail::bound_fiber_entry<fiber, std::decay_t<Fn>,
                                                 std::decay_t<Args>...>;
    auto next = std::make_unique<bound_type>(std::forward<Fn>(fn),
                                             std::forward<Args>(args)...);
    fiber_control::entry_ = &invoke_bound<bound_type>;
    bound_ = {next.release(), [](void* object) {
                delete static_cast<bound_type*>(object);
              }};
    reset_for_restart();
    rearm_stack<StackBytes + (HasYieldValue ? sizeof(void*) : 0)>();
  }

  void yield() { suspend(); }

  template <class T>
    requires(std::same_as<T, std::remove_cvref_t<T>> &&
             std::constructible_from<T, T&&>)
  T yield_for() {
    auto* value = static_cast<T*>(suspend_for(&yield_type_token<T>));
    return T(std::move(*value));
  }

  template <class T>
    requires(HasYieldValue && std::is_object_v<T> &&
             !std::is_array_v<T> && std::is_same_v<T, std::remove_cv_t<T>>)
  void yield(std::type_identity_t<T> value) {
    publish_yielded_address(std::addressof(value));
    suspend();
  }

  template <class T>
    requires(HasYieldValue && std::same_as<T, std::remove_cvref_t<T>> &&
             !std::is_array_v<T> && std::constructible_from<T, T&&>)
  void yield_final(std::type_identity_t<T> value) {
    stage_final_yield<T>(std::move(value));
  }

  template <class T>
    requires(HasYieldValue && std::is_object_v<T> &&
             !std::is_array_v<T> && std::is_same_v<T, std::remove_cv_t<T>>)
  T const* yielded_value() const noexcept {
    if (finished()) {
      return final_yielded_value<T>();
    }
    return static_cast<T const*>(yielded_address());
  }

 private:
  template <class Bound>
  fiber(stack_arena& arena, std::unique_ptr<Bound> bound)
      : fiber_control(arena,
                      std::integral_constant<std::size_t, StackBytes>{},
                      std::bool_constant<HasYieldValue>{}, this,
                      &invoke_bound<Bound>),
        bound_(bound.release(),
               [](void* object) { delete static_cast<Bound*>(object); }) {}

  static void invoke_entry(void* object) {
    auto& self = *static_cast<fiber*>(object);
    self.entry_(self);
  }

  template <class Bound>
  static void invoke_bound(void* object) {
    auto& self = *static_cast<fiber*>(object);
    static_cast<Bound*>(self.bound_.get())->invoke(self);
  }

  entry_type entry_ = nullptr;
  std::unique_ptr<void, void (*)(void*)> bound_{nullptr, nullptr};
};

namespace detail {

[[noreturn]] inline void fiber_trampoline() {
  fiber_control* self = running_fiber;
  self->run();  // run() is [[noreturn]] too; it aborts after the fiber finishes.
}

}  // namespace detail

// Suspend the current fiber; a no-op outside a fiber.
inline void yield() {
  if (running_fiber != nullptr) running_fiber->suspend();
}

inline fiber_control* current_fiber() noexcept { return running_fiber; }

// Current rsp. With always_inline this reads the caller's stack pointer,
// which is how the smoke test proves a fiber really runs on its own stack.
META_EXECUTION_ALWAYS_INLINE void* stack_pointer() noexcept {
#if defined(_MSC_VER) || (defined(META_EXECUTION_CONTEXT_EXTERNAL_ASM) && defined(_WIN64))
  // The asm entry point returns its caller's rsp: leaq 8(%rsp) at function
  // entry. With __forceinline / always_inline that is this inline site.
  return detail::meta_execution_context_stack_pointer();
#elif defined(__x86_64__)
  void* sp = nullptr;
  __asm__ __volatile__("movq %%rsp, %0" : "=r"(sp));
  return sp;
#elif META_EXECUTION_CONTEXT_AAPCS64
  void* sp = nullptr;
  __asm__ __volatile__("mov %0, sp" : "=r"(sp));
  return sp;
#else
#error "stack_pointer: only x86-64 and AArch64 are implemented"
#endif
}

namespace detail {

META_EXECUTION_ALWAYS_INLINE std::uintptr_t sample_stack_pointer(
    const fiber_control* fiber) noexcept {
  if (fiber == nullptr) return 0;
  const auto sp = reinterpret_cast<std::uintptr_t>(stack_pointer());
  const auto low = reinterpret_cast<std::uintptr_t>(fiber->stack_low());
  const auto high = reinterpret_cast<std::uintptr_t>(fiber->stack_high());
  return low <= sp && sp < high ? sp : 0;
}

}  // namespace detail

[[nodiscard]] META_EXECUTION_ALWAYS_INLINE std::optional<std::size_t>
current_stack_depth() noexcept {
  const auto* fiber = running_fiber;
  const auto sp = detail::sample_stack_pointer(fiber);
  if (sp == 0) return std::nullopt;
  return reinterpret_cast<std::uintptr_t>(fiber->stack_high()) - sp;
}

[[nodiscard]] META_EXECUTION_ALWAYS_INLINE bool is_at_safe_depth(
    std::size_t required_bytes) noexcept {
  const auto* fiber = running_fiber;
  const auto sp = detail::sample_stack_pointer(fiber);
  if (sp == 0) return false;
  const auto headroom =
      sp - reinterpret_cast<std::uintptr_t>(fiber->stack_low());
  constexpr auto reserved =
      detail::stack_marker_bytes + detail::native_abi::red_zone_bytes;
  return headroom >= reserved && required_bytes <= headroom - reserved;
}

}  // namespace meta_execution

#undef META_EXECUTION_CONTEXT_AAPCS64
#undef META_EXECUTION_ALWAYS_INLINE
