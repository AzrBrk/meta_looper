// 用 assemble/ 里的手写 swap_context 换出真正的函数栈，然后在里面直接套娃调用、任意点挂起。
//
// 验证：
//   1. 协程真的跑在 arena 给的那块内存上（stack_pointer 落在自己那块栈里）；
//   2. 嵌套的普通函数可以在任意深度挂起，恢复后局部变量原样还在；
//   3. 非易失的 XMM6..15 被换栈代码保存/恢复（Win64 上最容易漏的一段）；
//   4. 编译期的 static_function_series 可以整条流水线跑在协程栈上，
//      中途某个 stage 挂起，恢复后从同一个位置继续 —— 参数不再需要
//      “搬进公共缓冲再按段推进”，段与段之间就是一串真实调用；
//   5. MXCSR 控制位与 x87 控制字按 ABI 的非易失语义隔离到各协程；
//   6. 协程内异常在 resumer 的栈上重抛，不穿过裸换栈帧。
#include "meta_execution_context.hpp"

#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#define META_SMOKE_HAS_SSE2 1
#else
#define META_SMOKE_HAS_SSE2 0
#endif

// AArch64（AAPCS64）分支只在本宏为真时参与编译；换栈实现在
// assemble/meta_execution_context_aapcs64.s（GCC 的 AArch64 后端会忽略 naked）。
#if defined(__aarch64__) && (defined(__GNUC__) || defined(__clang__))
#define META_SMOKE_AAPCS64 1
#else
#define META_SMOKE_AAPCS64 0
#endif

#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <expected>
#include <functional>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#if defined(__linux__)
#include <cerrno>
#include <concepts>
#include <csignal>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "meta_static_function_series.hpp"
#include "type_safe_aligned_iterator.hpp"

// assert 在 NDEBUG 下整条表达式都不求值，所以“恢复协程 / 挂起协程”这类有副作用的
// 动作必须先落进变量再断言，否则 Release 构建下这些 fiber 根本不会被恢复。
// [[maybe_unused]] 压掉 NDEBUG 构建里“变量只被 assert 用”的未用告警。
#define META_EXECUTION_CHECK(expr)             \
  do {                                         \
    [[maybe_unused]] const bool ok_ = (expr);  \
    assert(ok_);                               \
  } while (false)

namespace {

using plain_fiber = meta_execution::fiber<64 * 1024>;
using value_fiber = meta_execution::fiber<64 * 1024, true>;

#if defined(__linux__)
bool faults_in_child(std::invocable auto probe) {
  const pid_t child = ::fork();
  if (child < 0) return false;
  if (child == 0) {
    const rlimit no_core{0, 0};
    if (::setrlimit(RLIMIT_CORE, &no_core) != 0) ::_exit(2);
    probe();
    ::_exit(1);
  }
  int status = 0;
  pid_t waited;
  do {
    waited = ::waitpid(child, &status, 0);
  } while (waited < 0 && errno == EINTR);
  return waited == child && WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV;
}

[[gnu::noinline]] unsigned consume_stack(unsigned depth) {
  volatile unsigned char frame[1024];
  frame[0] = 1;
  asm volatile("" : : "r"(frame) : "memory");
  if (depth == 0) return frame[0];
  return consume_stack(depth - 1) + frame[0];
}

bool check_linux_guarded_arena() {
  constexpr std::size_t stack_bytes = 64 * 1024;
  const auto page = meta_execution::detail::linux_page_size();
  const auto slot_size = [page](std::size_t bytes) {
    return page + ((bytes + page - 1) / page) * page;
  };
  const auto first_slot = slot_size(stack_bytes);
  const auto second_slot = slot_size(stack_bytes + sizeof(void*));
  meta_execution::stack_arena arena{first_slot + second_slot};
  std::uintptr_t first_low = 0;
  {
    plain_fiber first{arena, +[](plain_fiber&) {}};
    value_fiber second{arena, +[](value_fiber& self) { self.yield<int>(42); }};
    first_low = reinterpret_cast<std::uintptr_t>(first.stack_low());
    const auto second_low = reinterpret_cast<std::uintptr_t>(second.stack_low());
    if (first_low % page != 0 || second_low != first_low + first_slot ||
        arena.used() != arena.size() ||
        second.stack_high() - second.stack_low() != stack_bytes + sizeof(void*) ||
        first.resume() || !second.resume() ||
        !second.yielded_value<int>() || *second.yielded_value<int>() != 42 ||
        second.resume())
      return false;
    if (!faults_in_child([second_low] {
          *reinterpret_cast<volatile unsigned char*>(second_low - 1) = 1;
        }))
      return false;
    first.stack_low()[256] = std::byte{42};
  }

  arena.reset();
  if (arena.used() != 0 || !faults_in_child([first_low] {
        *reinterpret_cast<volatile unsigned char*>(first_low) = 1;
      }))
    return false;

  plain_fiber reused{arena, +[](plain_fiber&) { (void)consume_stack(128); }};
  return reinterpret_cast<std::uintptr_t>(reused.stack_low()) == first_low &&
         reused.stack_low()[256] == std::byte{0} &&
         faults_in_child([&reused] { reused.resume(); });
}
#endif

// 示例需要的栈内存很大（主检查用 512 KiB），放在函数栈帧里会触发 MSVC 的 C6262
// （函数栈开销超阈值）。这里统一放堆上：over-aligned 类型走 aligned operator new，
// 保证 64 字节对齐，std::make_unique 负责释放，生命周期随作用域。
template <std::size_t Bytes>
struct aligned_buffer {
  alignas(64) std::array<std::byte, Bytes> bytes{};
};

template <class Fiber>
concept accepts_typed_yield =
    requires(Fiber& self) { self.template yield<int>(42); };

template <class Fiber>
concept accepts_deduced_yield = requires(Fiber& self) { self.yield(42); };

static_assert(!accepts_typed_yield<plain_fiber>);
static_assert(accepts_typed_yield<value_fiber>);
static_assert(!accepts_deduced_yield<value_fiber>);

// ---------------------------------------------------------------- 1) 两块栈
std::byte* g_stack_a = nullptr;
std::byte* g_stack_b = nullptr;
std::byte* g_stack_a_after = nullptr;

void entry_a(plain_fiber& self) {
  using namespace meta_execution;
  g_stack_a = static_cast<std::byte*>(meta_execution::stack_pointer());
  const auto sampled_depth =
      static_cast<std::size_t>(self.stack_high() - g_stack_a);
  const auto depth = current_stack_depth();
  assert(depth.has_value());
  // MSVC 的 /Od 不内联 __forceinline：current_stack_depth() 内部又取一次 rsp，
  // 会比上面那次采样低一个栈帧，drift 就是这段帧差；内联构建（含 Release）下为 0。
  const auto measured_depth = depth.value_or(sampled_depth);
  const auto drift =
      measured_depth > sampled_depth ? measured_depth - sampled_depth
                                     : std::size_t{0};
  const auto headroom =
      static_cast<std::size_t>(g_stack_a - self.stack_low());
#if defined(_WIN64) || META_SMOKE_AAPCS64
  constexpr std::size_t red_zone = 0;  // Win64 没有 red zone；AAPCS64 也没有
#else
  constexpr std::size_t red_zone = 128;
#endif
  const auto available = headroom - sizeof(std::uint64_t) - red_zone;
  // current_stack_depth() / is_at_safe_depth() 每次都自己取 rsp：内联构建（含 Release）
  // 下与上面的采样同一个栈帧，drift == 0，边界可以精确到 1 字节；MSVC /Od 不内联
  // __forceinline，两次采样会差一两个栈帧，只能验证“离边界很远时安全 / 越过边界不安全”。
  assert(drift <= available / 4);
  if (drift == 0) {
    META_EXECUTION_CHECK(is_at_safe_depth(available));
    META_EXECUTION_CHECK(!is_at_safe_depth(available + 1));
  } else {
    META_EXECUTION_CHECK(is_at_safe_depth(available / 2));
    META_EXECUTION_CHECK(!is_at_safe_depth(available + 4096));
  }
  meta_execution::yield();
  g_stack_a_after = static_cast<std::byte*>(meta_execution::stack_pointer());
}

void entry_b(plain_fiber&) {
  g_stack_b = static_cast<std::byte*>(meta_execution::stack_pointer());
  meta_execution::yield();
}

// ------------------------------------------------- 2/3) 嵌套调用 + XMM 存活
int g_depth3_local_before = 0;
int g_depth3_local_after = 0;
double g_simd_before = 0;
double g_simd_after = 0;

void stage3() {
  int local = 7;
#if META_SMOKE_HAS_SSE2
  __m128d keep = _mm_set1_pd(3.5);  // 跨挂起点必须是活的
  g_depth3_local_before = local;
  g_simd_before = _mm_cvtsd_f64(keep);
  meta_execution::yield();          // 在最深的一层挂起
  g_depth3_local_after = local;
  g_simd_after = _mm_cvtsd_f64(keep);
#else
  // AArch64：D8–D15 是 AAPCS64 的非易失浮点寄存器，用普通 double 覆盖同一路径。
  double keep = 3.5;
  g_depth3_local_before = local;
  g_simd_before = keep;
  meta_execution::yield();          // 在最深的一层挂起
  g_depth3_local_after = local;
  g_simd_after = keep;
#endif
}

void stage2([[maybe_unused]] int a) {
  assert(a == 5);
  stage3();
  assert(a == 5);  // stage3 挂起过，stage2 的栈帧完好
}

void stage1(int x) {
  int a = x;
  stage2(a);
  assert(a == 5);
}

void entry_nested(plain_fiber&) { stage1(5); }

// -------------------------------------- 4) static_function_series 跑在协程上
auto make_series() {
  return meta_bind::link_static(
      [](int input) { return input + 1; },
      [](int first, int scale) {
        meta_execution::yield();        // 流水线走到一半挂起
        return first * scale;
      },
      [](int input) { return std::to_string(input); });
}

using series_type = decltype(make_series());

series_type* g_series = nullptr;
int g_series_stage2_done = 0;

void entry_series(plain_fiber&) {
  g_series->execute_feed();
  g_series_stage2_done = 1;
}

// ------------------------------------------------------- 5) 反复往返压力测试
int g_ping = 0;

void entry_ping(plain_fiber&) {
  for (int i = 0; i < 1000; ++i) {
    ++g_ping;
    meta_execution::yield();
  }
}

// --------------------------------- 6) 协程里的异常：在调用者栈上重抛，不穿过裸帧
void entry_throws(plain_fiber&) {
  throw std::runtime_error("fiber boom");
}

// ------------------------- 7) FP 控制状态：MXCSR 控制位 + x87 CW 的协程隔离
// 两套 x86-64 ABI 都规定 MXCSR 控制位与 x87 控制字是 callee-saved（非易失），
// 所以换栈时必须整组换掉，不能让两个协程互相污染取整/精度模式。
// AAPCS64 的对应物是 FPCR：RMode（取整）与 FZ（flush-to-zero）。
#if META_SMOKE_AAPCS64
constexpr std::uint32_t kMxcsrRcMask = 0x00c00000;  // FPCR bits 22:23 = RMode
constexpr std::uint32_t kX87PcMask = 0x01000000;    // FPCR bit 24 = FZ
#else
constexpr std::uint32_t kMxcsrRcMask = 0x6000;  // bits 13:14 = 取整模式
constexpr std::uint16_t kX87PcMask = 0x0300;    // bits 8:9   = 精度控制
#endif

// FP 控制字读写统一走 header 的可移植入口：GNU 构建是内联汇编，MSVC 构建在
// assemble/meta_execution_context_win64.{s,asm} 里实现。
std::uint32_t read_mxcsr() { return meta_execution::detail::read_mxcsr(); }
void write_mxcsr(std::uint32_t value) {
  meta_execution::detail::write_mxcsr(value);
}
#if META_SMOKE_AAPCS64
std::uint32_t read_x87_cw() {
  return meta_execution::detail::read_fpcr() & kX87PcMask;
}
void write_x87_cw(std::uint32_t value) {
  const std::uint32_t fpcr = meta_execution::detail::read_fpcr();
  meta_execution::detail::write_fpcr((fpcr & ~kX87PcMask) | value);
}
#else
std::uint16_t read_x87_cw() { return meta_execution::detail::read_fpucw(); }
void write_x87_cw(std::uint16_t value) {
  meta_execution::detail::write_fpucw(value);
}
#endif

std::uint32_t g_main_mxcsr_rc = 0;
std::uint32_t g_fiber_mxcsr_set = 0;
std::uint32_t g_fiber_mxcsr_rc = 0;
std::uint32_t g_main_x87_pc = 0;
std::uint32_t g_fiber_x87_set = 0;
std::uint32_t g_fiber_x87_pc = 0;

void entry_fp(plain_fiber&) {
  // 改成与创建者不同的一种模式，挂起，让主线程验证自己的状态没被污染。
  std::uint32_t mxcsr = read_mxcsr();
  g_fiber_mxcsr_set =
      (mxcsr & kMxcsrRcMask) == kMxcsrRcMask ? 0x0000 : kMxcsrRcMask;
  write_mxcsr((mxcsr & ~kMxcsrRcMask) | g_fiber_mxcsr_set);

  std::uint32_t cw = read_x87_cw();
  g_fiber_x87_set = (cw & kX87PcMask) == kX87PcMask ? 0 : kX87PcMask;
  write_x87_cw((cw & ~kX87PcMask) | g_fiber_x87_set);

  meta_execution::yield();

  // 恢复后必须看到自己被挂起前的那套模式（而不是主线程的）。
  g_fiber_mxcsr_rc = read_mxcsr() & kMxcsrRcMask;
  g_fiber_x87_pc = read_x87_cw() & kX87PcMask;
}

struct yielded_payload {
  int value;
  bool* destroyed;

  ~yielded_payload() { *destroyed = true; }
};

int g_after_value_yield = 0;
bool g_value_destroyed = false;
void entry_value(value_fiber& self) {
  self.yield<yielded_payload>(yielded_payload{42, &g_value_destroyed});
  g_after_value_yield = 1;
}

void entry_args(plain_fiber& self, [[maybe_unused]] std::vector<int> values,
                [[maybe_unused]] int const* original_data, int& calls) {
  ++calls;
  assert(self.owns(static_cast<std::byte*>(meta_execution::stack_pointer())));
  assert(values.data() == original_data && values.size() == 512);
  self.yield();
  assert(calls == 2 && values.back() == 42);
  ++calls;
}

static_assert(!std::is_constructible_v<
              plain_fiber, meta_execution::stack_arena&, decltype(&entry_args),
              std::vector<int>&, int const*, std::reference_wrapper<int>>);

void check_bound_entries() {
  auto memory = std::make_unique<aligned_buffer<2 * 64 * 1024>>();
  meta_execution::stack_arena arena{memory->bytes.data(), sizeof(*memory)};
  std::vector<int> values(512, 42);
  int const* original_data = values.data();
  int calls = 0;
  plain_fiber worker{arena, entry_args, std::move(values),
                     std::move(original_data), std::ref(calls)};
  assert(calls == 0);
  META_EXECUTION_CHECK(worker.resume());
  assert(calls == 1);
  ++calls;
  META_EXECUTION_CHECK(!worker.resume());
  META_EXECUTION_CHECK(!worker.resume() && calls == 3);

  bool destroyed = false;
  {
    plain_fiber unstarted{
        arena,
        [payload = std::make_unique<yielded_payload>(7, &destroyed)](plain_fiber&) {
          assert(payload->value == 7);
          assert(false);
        }};
    assert(!destroyed);
  }
  assert(destroyed);
}

// ---- 重启：finished 的 fiber 换入口/换实参，复用同一块栈 ----
void check_restart_with() {
  auto memory = std::make_unique<aligned_buffer<8 * 64 * 1024 + 64>>();
  meta_execution::stack_arena arena{memory->bytes.data(), sizeof(*memory)};

  int runs = 0;
  std::string seen;
  plain_fiber worker{arena, [&](plain_fiber&) {
                        ++runs;
                        seen = "first";
                      }};
  std::byte* const low = worker.stack_low();
  std::byte* const high = worker.stack_high();
  const std::size_t after_worker = arena.used();
  META_EXECUTION_CHECK(!worker.resume());
  META_EXECUTION_CHECK(worker.finished() && runs == 1 && seen == "first");

  // 异构入口：Fn / Args 类型与构造时完全不同，仍复用同一块栈，arena 不动
  worker.restart_with(
      [&](plain_fiber&, std::string tag, int value) {
        ++runs;
        seen = std::move(tag) + std::to_string(value);
      },
      std::string{"second"}, 7);
  META_EXECUTION_CHECK(!worker.finished());
  META_EXECUTION_CHECK(worker.stack_low() == low && worker.stack_high() == high);
  META_EXECUTION_CHECK(arena.used() == after_worker);
  META_EXECUTION_CHECK(!worker.resume());
  META_EXECUTION_CHECK(runs == 2 && seen == "second7");

  // 从未启动的 fiber 可以直接换入口（不能算“重启”，但同样允许）
  int unstarted_runs = 0;
  plain_fiber unstarted{arena, [](plain_fiber&) { assert(false); }};
  unstarted.restart_with([&](plain_fiber&) { ++unstarted_runs; });
  META_EXECUTION_CHECK(!unstarted.resume());
  META_EXECUTION_CHECK(unstarted_runs == 1);

  // 异常结束的 fiber：重启清掉旧异常，下一次 resume 不再重抛
  plain_fiber failing{arena, [](plain_fiber&) {
                        throw std::runtime_error("boom");
                      }};
  bool caught = false;
  try {
    failing.resume();
  } catch (std::runtime_error const&) {
    caught = true;
  }
  META_EXECUTION_CHECK(caught && failing.finished());
  int recovered = 0;
  failing.restart_with([&](plain_fiber&) { ++recovered; });
  META_EXECUTION_CHECK(!failing.resume());
  META_EXECUTION_CHECK(recovered == 1);

  // 新入口构造抛异常：旧入口与已完成的帧保持原样（强异常保证）
  struct throwing_entry {
    throwing_entry() = default;
    throwing_entry(throwing_entry const&) { throw std::runtime_error("copy"); }
    void operator()(plain_fiber&) {}
  };
  bool construction_failed = false;
  try {
    failing.restart_with(throwing_entry{});
  } catch (std::runtime_error const&) {
    construction_failed = true;
  }
  META_EXECUTION_CHECK(construction_failed && failing.finished());

  // 值 fiber：重启丢弃上一轮 final yield，新值照常交付
  value_fiber valued{arena, [](value_fiber& self) { self.yield_final<int>(42); }};
  META_EXECUTION_CHECK(valued.resume());
  META_EXECUTION_CHECK(valued.finished() &&
                       valued.yielded_value<int>() != nullptr);
  valued.restart_with([&](value_fiber& self) {
    ++recovered;
    self.yield_final<int>(7);
  });
  META_EXECUTION_CHECK(valued.yielded_value<int>() == nullptr);
  META_EXECUTION_CHECK(valued.resume());
  META_EXECUTION_CHECK(valued.finished());
  META_EXECUTION_CHECK(valued.yielded_value<int>() != nullptr &&
                       *valued.yielded_value<int>() == 7);

  // 挂起中的 fiber 拒绝重启：栈上活局部对象的析构不能跳过
  plain_fiber suspended_worker{arena, [](plain_fiber& self) { self.yield(); }};
  META_EXECUTION_CHECK(suspended_worker.resume());
  bool suspended_rejected = false;
  try {
    suspended_worker.restart_with([](plain_fiber&) {});
  } catch (std::logic_error const&) {
    suspended_rejected = true;
  }
  META_EXECUTION_CHECK(suspended_rejected);
  META_EXECUTION_CHECK(!suspended_worker.resume());  // 原入口仍能跑完

  // 运行中的 fiber 拒绝重启（在自己的入口里调自己）
  bool running_rejected = false;
  plain_fiber running_worker{arena, [&](plain_fiber& self) {
                               try {
                                 self.restart_with([](plain_fiber&) {});
                               } catch (std::logic_error const&) {
                                 running_rejected = true;
                               }
                             }};
  META_EXECUTION_CHECK(!running_worker.resume());
  META_EXECUTION_CHECK(running_rejected);

  // 反复重启 1000 次：栈地址、栈容量与 arena 用量都不变（每轮只换堆上的入口）
  int churn = 0;
  plain_fiber churner{arena, [&](plain_fiber&) { ++churn; }};
  META_EXECUTION_CHECK(!churner.resume());
  const std::size_t churn_baseline = arena.used();
  std::byte* const churn_low = churner.stack_low();
  const std::size_t churn_span =
      static_cast<std::size_t>(churner.stack_high() - churner.stack_low());
  for (int i = 0; i < 1000; ++i) {
    churner.restart_with([&](plain_fiber&) { ++churn; });
    META_EXECUTION_CHECK(!churner.resume());
  }
  META_EXECUTION_CHECK(churn == 1001);
  META_EXECUTION_CHECK(churner.stack_low() == churn_low);
  META_EXECUTION_CHECK(
      static_cast<std::size_t>(churner.stack_high() - churner.stack_low()) ==
      churn_span);
  META_EXECUTION_CHECK(arena.used() == churn_baseline);
}

// ---- 小栈 fiber 里的无异常路径：TSAR 的 expected 入口，不产生 EH 控制流 ----
//
// 16 KiB 的协程栈低于 meta_execution::min_stack_for_exceptions（24 KiB）。
// Win64 上在这种栈里 throw，分发器会死在栈探针里，resumer 根本收不到；所以
// fiber 体内的默认错误通道是 std::expected：range_error 直接返回，不展开。
void check_expected_path_in_fiber() {
  using payload =
      type_safe_aligned::type_safe_aligned_range<0, int, double, char>;
  using small_fiber = meta_execution::fiber<16 * 1024>;

  auto memory = std::make_unique<aligned_buffer<2 * 16 * 1024 + 64>>();
  meta_execution::stack_arena arena{memory->bytes.data(), sizeof(*memory)};

  alignas(type_safe_aligned::max_alignof_v<int, double, char>)
      std::array<std::byte, payload::bytes> storage{};

  bool no_exception_headroom = false;
  bool view_ok = false;
  bool value_ok = false;
  bool error_ok = false;
  bool destroy_ok = false;
  bool escaped = false;
  try {
    small_fiber worker{arena, [&](small_fiber&) noexcept {
      no_exception_headroom =
          meta_execution::current_fiber() != nullptr &&
          !meta_execution::current_fiber()->throw_fits_on_this_stack();

      auto range = payload::try_initialize(
          std::span<std::byte>{storage.data(), storage.size()}, 7, 2.5, 'k');
      view_ok = range.has_value();
      if (!range) return;

      auto value = range->try_at<int>(0);
      value_ok = value.has_value() && **value == 7;

      auto out_of_range = range->try_at<int>(3);
      error_ok = !out_of_range.has_value() &&
                 out_of_range.error() ==
                     type_safe_aligned::range_error::index_exceed;

      auto destroyed = type_safe_aligned::try_destroy_range(*range);
      destroy_ok = destroyed.has_value();
    }};
    META_EXECUTION_CHECK(!worker.resume());
  } catch (...) {
    escaped = true;  // 这条路径不应产生任何异常
  }
  META_EXECUTION_CHECK(!escaped);
  META_EXECUTION_CHECK(no_exception_headroom);
  META_EXECUTION_CHECK(view_ok && value_ok && error_ok && destroy_ok);
}

void check_yield_to() {
  using namespace meta_execution;

  auto memory = std::make_unique<aligned_buffer<2 * 64 * 1024>>();
  stack_arena arena{memory->bytes.data(), memory->bytes.size()};
  int b_step = 0;

  plain_fiber b{arena, [&](plain_fiber& self){
    b_step = 1;
    self.yield();
    b_step = 2;
  }};

  plain_fiber a{arena, [&](plain_fiber& self){
    if (!self.yield_to(b) || b_step != 1 || current_fiber() != &self) {
      throw std::runtime_error("B's yield did not return to A");
    }
    if (self.yield_to(b) || b_step != 2 || current_fiber() != &self) {
      throw std::runtime_error("B's completion did not return to A");
    }
  }};

  if(a.resume() || !a.finished() || !b.finished() || current_fiber() != nullptr) {
    throw std::runtime_error("nested yieid_to did not return to main()");
  }
}
void check_yield_for() {
  using namespace meta_execution;

  auto memory = std::make_unique<aligned_buffer<64 * 1024>>();
  stack_arena arena{memory->bytes.data(), memory->bytes.size()};
  int received = 0;
  std::unique_ptr<int> payload;

  plain_fiber worker{arena, [&](plain_fiber& self) {
    received = self.yield_for<int>();
    payload = self.yield_for<std::unique_ptr<int>>();
  }};

  if (!worker.resume() || received != 0) {
    throw std::runtime_error("fiber did not suspend waiting for int");
  }

  const auto expect_rejected = [&](auto attempt) {
    try {
      attempt();
    } catch (const std::logic_error&) {
      if (!worker.finished() && received == 0) return;
    }
    throw std::runtime_error("invalid resume did not preserve the wait");
  };

  expect_rejected([&] { worker.resume(); });
  expect_rejected([&] { worker.resume_with(42L); });

  if (!worker.resume_with(42) || received != 42 || payload) {
    throw std::runtime_error("int was not delivered before the second wait");
  }
  if (worker.resume_with(std::make_unique<int>(7)) ||
      !worker.finished() || !payload || *payload != 7) {
    throw std::runtime_error("move-only value was not delivered");
  }
}

}  // namespace

int main() {
  using namespace meta_execution;

#if defined(__linux__)
  if (!check_linux_guarded_arena()) {
    std::fputs("Linux guarded arena check failed\n", stderr);
    return 1;
  }
#endif
  std::setvbuf(stdout, nullptr, _IONBF, 0);

  assert(!current_stack_depth());
  assert(!is_at_safe_depth(0));

  auto memory = std::make_unique<aligned_buffer<512 * 1024 + 64>>();
  stack_arena arena{memory->bytes.data(), sizeof(*memory)};

  // ---- 1) 两块协程栈互不重叠，且都在 arena 里
  plain_fiber a{arena, entry_a};
  plain_fiber b{arena, entry_b};
  assert(a.stack_high() - a.stack_low() == 64 * 1024);
  assert(b.stack_high() - b.stack_low() == 64 * 1024);

#if defined(_WIN64)
  using stack_layout = meta_abi::meta_abi_range<64 * 1024, meta_abi::win_x64>;
#elif META_SMOKE_AAPCS64
  using stack_layout = meta_abi::meta_abi_range<64 * 1024, meta_abi::aapcs64>;
#else
  using stack_layout =
      meta_abi::meta_abi_range<64 * 1024, meta_abi::sysv_x64>;
#endif
  stack_layout a_layout{std::span<std::byte>{a.stack_low(), 64 * 1024}};
  auto* launch_slot = a_layout.ret_address();
  void* target = nullptr;
  std::memcpy(&target, launch_slot, sizeof(target));
  assert(target == reinterpret_cast<void*>(&detail::fiber_trampoline));
  auto* entry_sp = a_layout.stack_top();
#if META_SMOKE_AAPCS64
  // link-register ABI：stack_top() 就是固定寄存器帧的低端，入口 SP 16 字节对齐；
  // 恢复 PC 在独立的 PC 槽，LR 槽不是入口的返回位置。
  assert(entry_sp == a_layout.frame());
  assert(reinterpret_cast<std::uintptr_t>(entry_sp) % 16 == 0);
  assert(static_cast<std::size_t>(a.stack_high() - entry_sp) >=
         stack_layout::frame_bytes);
  (void)entry_sp;  // NDEBUG 下断言不求值，避免 -Wunused-but-set-variable
#else
  assert(entry_sp == a_layout.return_address());
  assert(reinterpret_cast<std::uintptr_t>(entry_sp) % 16 == 8);
  assert(static_cast<std::size_t>(a.stack_high() - entry_sp) >=
         sizeof(void*) + stack_layout::shadow_bytes);
  std::memset(entry_sp, 0xA5,
              sizeof(void*) + stack_layout::shadow_bytes);
#endif

  std::printf("arena: %zu bytes\n", arena.size());
  META_EXECUTION_CHECK(a.resume());
  META_EXECUTION_CHECK(b.resume());
  assert(g_stack_a != nullptr && g_stack_b != nullptr);
  assert(a.owns(g_stack_a));
  assert(b.owns(g_stack_b));
  assert(!a.owns(g_stack_b));
  std::printf("fiber a sp=%p  in [%p, %p)\n", static_cast<void*>(g_stack_a),
              static_cast<void*>(a.stack_low()),
              static_cast<void*>(a.stack_high()));
  std::printf("fiber b sp=%p  in [%p, %p)\n", static_cast<void*>(g_stack_b),
              static_cast<void*>(b.stack_low()),
              static_cast<void*>(b.stack_high()));
  std::printf("arena used after two stacks: %zu\n", arena.used());

  // ---- 2/3) 深层嵌套 + 跨挂起点的局部变量与 XMM
  plain_fiber nested{arena, entry_nested};
  META_EXECUTION_CHECK(nested.resume());
  assert(g_depth3_local_before == 7);
  assert(g_simd_before == 3.5);
  assert(g_depth3_local_after == 0);      // 还没恢复
  META_EXECUTION_CHECK(nested.resume() == false);  // 第二次恢复后跑完
  assert(g_depth3_local_after == 7);
  assert(g_simd_after == 3.5);
  std::printf("nested: local %d -> %d, simd %.1f -> %.1f\n",
              g_depth3_local_before, g_depth3_local_after, g_simd_before,
              g_simd_after);

  // 恢复之后 a 的栈指针仍然落在自己那块栈里，而不是跑到 nested 的栈上
  META_EXECUTION_CHECK(a.resume() == false);
  assert(a.owns(g_stack_a_after));
  std::printf("fiber a after resume sp=%p (still in its own stack)\n",
              static_cast<void*>(g_stack_a_after));

  // ---- 4) 编译期流水线跑在协程栈上
  auto series = make_series();
  series.initialize(2, 0, 4, 0);
  g_series = &series;

  plain_fiber worker{arena, entry_series};
  META_EXECUTION_CHECK(worker.resume());  // 停在第 2 段中间
  assert(g_series_stage2_done == 0);      // 还没跑完
  META_EXECUTION_CHECK(worker.resume() == false);  // 继续到结束
  assert(g_series_stage2_done == 1);

  auto [incremented, scaled, text] = series.returns();
  assert(incremented == 3);
  assert(scaled == 12);
  assert(text == "12");
  std::printf("series: %d, %d, \"%s\"\n", incremented, scaled, text.c_str());

  // ---- 5) 1000 次往返：换栈不能有累积漂移
  plain_fiber ping{arena, entry_ping};
  int rounds = 0;
  while (ping.resume()) ++rounds;
  assert(g_ping == 1000);
  assert(rounds == 1000);
  std::printf("ping: %d yields, %d resumes\n", g_ping, rounds);

  // ---- 6) 协程内的异常在 resumer 的栈上重抛
  plain_fiber bad{arena, entry_throws};
  [[maybe_unused]] bool caught = false;
  try {
    bad.resume();
  } catch (std::runtime_error const& error) {
    caught = std::string(error.what()) == "fiber boom";
  }
  assert(caught);
  META_EXECUTION_CHECK(bad.resume() == false);  // 异常只会抛出一次
  std::puts("fiber exception rethrown on the caller stack");

  // ---- 7) MXCSR 控制位 / x87 控制字跨协程隔离
  g_main_mxcsr_rc = read_mxcsr() & kMxcsrRcMask;
  g_main_x87_pc = read_x87_cw() & kX87PcMask;
  plain_fiber fp{arena, entry_fp};
  META_EXECUTION_CHECK(fp.resume());  // 协程改成不同模式后挂起
  assert((read_mxcsr() & kMxcsrRcMask) == g_main_mxcsr_rc);
  assert((read_x87_cw() & kX87PcMask) == g_main_x87_pc);
  META_EXECUTION_CHECK(fp.resume() == false);
  assert(g_fiber_mxcsr_rc == g_fiber_mxcsr_set);
  assert(g_fiber_x87_pc == g_fiber_x87_set);
  std::printf("fp: main rc=%#x pc=%#x | fiber rc=%#x->%#x pc=%#x->%#x\n",
              g_main_mxcsr_rc, g_main_x87_pc, g_fiber_mxcsr_set,
              g_fiber_mxcsr_rc, g_fiber_x87_set, g_fiber_x87_pc);

  value_fiber value_worker{arena, entry_value};
  assert(value_worker.stack_high() - value_worker.stack_low() ==
         64 * 1024 + sizeof(void*));
  META_EXECUTION_CHECK(value_worker.resume());
  auto const* yielded = value_worker.yielded_value<yielded_payload>();
  META_EXECUTION_CHECK(yielded != nullptr && yielded->value == 42);
  assert(!g_value_destroyed);
  META_EXECUTION_CHECK(
      value_worker.owns(reinterpret_cast<std::byte const*>(yielded)));
  assert(g_after_value_yield == 0);
  META_EXECUTION_CHECK(value_worker.resume() == false);
  assert(value_worker.yielded_value<yielded_payload>() == nullptr);
  assert(g_value_destroyed);
  assert(g_after_value_yield == 1);
  std::puts("value yield: address stayed live while suspended");

  {
    alignas(16) std::byte final_stack[128 * 1024];
    meta_execution::stack_arena final_arena{final_stack, sizeof(final_stack)};
    bool local_destroyed = false;
    value_fiber final_worker{final_arena, [&](value_fiber& self) {
      yielded_payload local{0, &local_destroyed};
      self.yield<int>(1);
      return self.yield_final<std::unique_ptr<int>>(std::make_unique<int>(42));
    }};
    META_EXECUTION_CHECK(final_worker.resume() && !final_worker.finished());
    auto const* intermediate = final_worker.yielded_value<int>();
    META_EXECUTION_CHECK(intermediate && *intermediate == 1 && !local_destroyed);
    META_EXECUTION_CHECK(final_worker.resume() && final_worker.finished());
    auto const* final_value = final_worker.yielded_value<std::unique_ptr<int>>();
    META_EXECUTION_CHECK(local_destroyed && final_value && **final_value == 42);
    META_EXECUTION_CHECK(final_worker.yielded_value<int>() == nullptr);
    META_EXECUTION_CHECK(!final_worker.resume());
    META_EXECUTION_CHECK(final_worker.yielded_value<std::unique_ptr<int>>() == nullptr);
  }

  {
    alignas(16) std::byte final_stack[128 * 1024];
    meta_execution::stack_arena final_arena{final_stack, sizeof(final_stack)};
    value_fiber failed_final{final_arena, [](value_fiber& self) {
      struct fail_on_exit {
        ~fail_on_exit() noexcept(false) { throw std::runtime_error("final cleanup failed"); }
      } local;
      return self.yield_final<int>(42);
    }};
    bool cleanup_failed = false;
    try {
      failed_final.resume();
    } catch (std::runtime_error const& error) {
      cleanup_failed = std::strcmp(error.what(), "final cleanup failed") == 0;
    }
    META_EXECUTION_CHECK(cleanup_failed && failed_final.finished());
    META_EXECUTION_CHECK(failed_final.yielded_value<int>() == nullptr && !failed_final.resume());
  }

  std::printf("arena used total: %zu of %zu\n", arena.used(), arena.size());

  check_bound_entries();
  check_restart_with();
  check_expected_path_in_fiber();
  check_yield_to();
  check_yield_for();
  std::puts("execution_context_smoke: ok");
}

#undef META_SMOKE_AAPCS64
#undef META_SMOKE_HAS_SSE2
