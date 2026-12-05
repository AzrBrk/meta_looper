#pragma once

// ============================================================================
// meta_execution_context: coroutine execution contexts that switch to a real
// function stack through naked functions.
//
// A naked swap_context (callee-saved GPR/FP state + rsp), one
// bump-allocated stack and an entry trampoline are all this needs - no
// Boost.Context. The trade-off is that it is platform-locked: frame layout,
// callee-saved set, entry alignment and exception unwinding are all bound to
// the ABI. Only x86-64 Win64 and SysV are implemented; every other target
// #errors out instead of degrading silently.
//
// Fiber frames come from stack_arena (released together on reset).
// A bound entry uses one separate allocation for its callable and arguments.
//
// Usage:
//   // On Linux, stack_arena arena{256 * 1024} supplies guarded stacks.
//   // On other platforms, supply the backing buffer:
//   std::byte memory[256 * 1024];
//   meta_execution::stack_arena arena{memory, sizeof(memory)};
//   using task_fiber = meta_execution::fiber<64 * 1024, true>;
//   task_fiber f{arena, [](task_fiber& self) {
//     ...
//     self.yield<int>(42);         // value survives until the next resume
//   }};
//   while (f.resume()) { ... }     // false once the fiber has finished
//
// Design notes: meta_execution_context.md.
// ============================================================================

#include "meta_abi_range.hpp"
#include "type_safe_aligned_iterator.hpp"

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <type_traits>
#include <utility>

#if defined(__linux__)
#include <cerrno>
#include <forward_list>
#include <stdexcept>
#include <system_error>
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace meta_execution {

namespace detail {

#if defined(_WIN64)
using native_abi = meta_abi::win_x64;
#else
using native_abi = meta_abi::sysv_x64;
#endif

using context_layout = meta_abi::meta_abi_range<320, native_abi>;
inline constexpr std::size_t stack_marker_bytes = sizeof(std::uint64_t);

static_assert(context_layout::ret_address_offset -
                  context_layout::frame_offset ==
              0);
static_assert(context_layout::return_address_offset -
                  context_layout::frame_offset ==
              8);

#if defined(_WIN64)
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
#if defined(_WIN64) && (defined(__GNUC__) || defined(__clang__))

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

#else
#error "meta_execution_context: only x86-64 Win64/SysV context switching is implemented"
#endif

}  // namespace detail

using context = detail::context;

class fiber_control;
template <std::size_t StackBytes, bool HasYieldValue = false>
class fiber;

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

}  // namespace detail

// ---------------------------------------------------------------------------
// stack_arena: accounts for stack allocations until reset(). On Linux each
// stack has its own mapping; elsewhere, stacks come from the caller's buffer.
// ---------------------------------------------------------------------------
class stack_arena {
 public:
  struct bounds {
    std::byte* low;
    std::byte* high;
  };

#if defined(__linux__)
  explicit stack_arena(std::size_t bytes)
      : size_(bytes), page_size_(page_size()) {}

  // Keep existing call sites working without protecting any caller-owned pages.
  stack_arena(void*, std::size_t bytes) : stack_arena(bytes) {}

  stack_arena(stack_arena const&) = delete;
  stack_arena& operator=(stack_arena const&) = delete;

  bounds allocate(std::size_t bytes) {
    const auto padding = (alignment - used_ % alignment) % alignment;
    if (padding > size_ - used_ || bytes > size_ - used_ - padding)
      std::abort();
    if (bytes < detail::stack_marker_bytes)
      throw std::invalid_argument("fiber stack cannot fit its low-end marker");

    const auto pages = (bytes - 1) / page_size_ + 1;
    if (pages >= std::numeric_limits<std::size_t>::max() / page_size_)
      throw std::length_error("fiber stack mapping is too large");
    const auto mapping_bytes = (pages + 1) * page_size_;
    void* base = ::mmap(nullptr, mapping_bytes, PROT_NONE,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED)
      throw std::system_error(errno, std::generic_category(), "mmap fiber stack");

    stack_mapping mapping{static_cast<std::byte*>(base), unmap{mapping_bytes}};
    auto* low = mapping.get() + page_size_;
    if (::mprotect(low, mapping_bytes - page_size_, PROT_READ | PROT_WRITE) != 0)
      throw std::system_error(errno, std::generic_category(),
                              "mprotect fiber stack");

    // Keep the low bound adjacent to the guard; any rounding is above high.
    mappings_.push_front(std::move(mapping));
    used_ += padding + bytes;
    return {low, low + bytes};
  }

  std::size_t used() const noexcept { return used_; }
  std::size_t size() const noexcept { return size_; }
  void reset() noexcept {
    mappings_.clear();
    used_ = 0;
  }

 private:
  static constexpr std::size_t alignment = 64;

  struct unmap {
    std::size_t bytes;

    void operator()(std::byte* base) const noexcept {
      if (::munmap(base, bytes) != 0) std::abort();
    }
  };
  using stack_mapping = std::unique_ptr<std::byte, unmap>;

  static std::size_t page_size() {
    const auto bytes = ::sysconf(_SC_PAGESIZE);
    if (bytes <= 0 || bytes % alignment != 0)
      throw std::runtime_error("invalid Linux page size for a fiber stack");
    return static_cast<std::size_t>(bytes);
  }

  std::size_t size_;
  std::size_t page_size_;
  std::size_t used_ = 0;
  std::forward_list<stack_mapping> mappings_;
#else
  stack_arena(void* memory, std::size_t bytes) noexcept
      : base_(static_cast<std::byte*>(memory)),
        size_(bytes),
        cursor_(static_cast<std::byte*>(memory)) {}

  // Stacks are 64-byte aligned. The low-end marker is not a guard page.
  bounds allocate(std::size_t bytes) noexcept {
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
    std::memset(base_, 0, size_);
    cursor_ = base_;
  }

 private:
  std::byte* base_;
  std::size_t size_;
  std::byte* cursor_;
#endif
};

class fiber_control {
 public:
  fiber_control(fiber_control const&) = delete;
  fiber_control& operator=(fiber_control const&) = delete;

  // Returns true while the fiber keeps running after this resume. An exception
  // thrown inside the fiber is rethrown here, on the caller's stack.
  bool resume() {
    if (finished_) {
      if (failure_ != nullptr) {
        std::exception_ptr failure = std::exchange(failure_, nullptr);
        std::rethrow_exception(failure);
      }
      return false;
    }
    void* empty = nullptr;
    std::memcpy(yield_slot_, &empty, sizeof(empty));
    fiber_control* previous = running_fiber;
    running_fiber = this;
    detail::swap_context(caller_.frame.data(), stack_frame_);
    running_fiber = previous;
    if (finished_ && failure_ != nullptr) {
      std::exception_ptr failure = std::exchange(failure_, nullptr);
      std::rethrow_exception(failure);
    }
    return !finished_;
  }

  void suspend() { detail::swap_context(stack_frame_, caller_.frame.data()); }

  bool finished() const noexcept { return finished_; }
  __attribute__((always_inline)) std::byte* stack_low() const noexcept {
    return stack_.low;
  }
  __attribute__((always_inline)) std::byte* stack_high() const noexcept {
    return stack_.high;
  }
  bool owns(std::byte const* pointer) const noexcept {
#if defined(__linux__)
    const auto address = reinterpret_cast<std::uintptr_t>(pointer);
    return address >= reinterpret_cast<std::uintptr_t>(stack_.low) &&
           address < reinterpret_cast<std::uintptr_t>(stack_.high);
#else
    return pointer >= stack_.low && pointer < stack_.high;
#endif
  }

  [[noreturn]] void run() {
    try {
      entry_(entry_object_);
    } catch (...) {
      failure_ = std::current_exception();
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

 private:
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

    std::uint32_t mxcsr = 0;
    std::uint16_t fpucw = 0;
    __asm__ __volatile__("stmxcsr %0" : "=m"(mxcsr));
    __asm__ __volatile__("fnstcw %0" : "=m"(fpucw));
    std::memcpy(layout.fp_control(), &mxcsr, sizeof(mxcsr));
    std::memcpy(layout.fp_control() + sizeof(mxcsr), &fpucw, sizeof(fpucw));
  }

  detail::context caller_{};
  void* unused_yield_slot_storage_ = nullptr;
  void* entry_object_;
  void (*entry_)(void*);
  stack_arena::bounds stack_{};
  std::byte* stack_frame_ = nullptr;
  std::byte* yield_slot_ = nullptr;
  bool finished_ = false;
  std::exception_ptr failure_{};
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

  void yield() { suspend(); }

  template <class T>
    requires(HasYieldValue && std::is_object_v<T> &&
             !std::is_array_v<T> && std::is_same_v<T, std::remove_cv_t<T>>)
  void yield(std::type_identity_t<T> value) {
    publish_yielded_address(std::addressof(value));
    suspend();
  }

  template <class T>
    requires(HasYieldValue && std::is_object_v<T> &&
             !std::is_array_v<T> && std::is_same_v<T, std::remove_cv_t<T>>)
  T const* yielded_value() const noexcept {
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
  self->run();
  std::abort();
}

}  // namespace detail

// Suspend the current fiber; a no-op outside a fiber.
inline void yield() {
  if (running_fiber != nullptr) running_fiber->suspend();
}

inline fiber_control* current_fiber() noexcept { return running_fiber; }

// Current rsp. With always_inline this reads the caller's stack pointer,
// which is how the smoke test proves a fiber really runs on its own stack.
__attribute__((always_inline)) inline void* stack_pointer() noexcept {
  void* sp = nullptr;
#if defined(__x86_64__)
  __asm__ __volatile__("movq %%rsp, %0" : "=r"(sp));
#else
#error "stack_pointer: only x86-64 is implemented"
#endif
  return sp;
}

namespace detail {

__attribute__((always_inline)) inline std::uintptr_t sample_stack_pointer(
    const fiber_control* fiber) noexcept {
  if (fiber == nullptr) return 0;
  const auto sp = reinterpret_cast<std::uintptr_t>(stack_pointer());
  const auto low = reinterpret_cast<std::uintptr_t>(fiber->stack_low());
  const auto high = reinterpret_cast<std::uintptr_t>(fiber->stack_high());
  return low <= sp && sp < high ? sp : 0;
}

}  // namespace detail

[[nodiscard]] __attribute__((always_inline)) inline std::optional<std::size_t>
current_stack_depth() noexcept {
  const auto* fiber = running_fiber;
  const auto sp = detail::sample_stack_pointer(fiber);
  if (sp == 0) return std::nullopt;
  return reinterpret_cast<std::uintptr_t>(fiber->stack_high()) - sp;
}

[[nodiscard]] __attribute__((always_inline)) inline bool is_at_safe_depth(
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
