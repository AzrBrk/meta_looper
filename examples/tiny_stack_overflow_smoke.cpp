// 两块很小的协程栈，真的爆栈，看它们被放得多近、保护页在哪一层拦。
//
// 目的：不是"用指针去写对方"，而是让两个协程各自沿栈往下长，长到自己栈底之外。
// stack_arena 先 mmap 一整块内存，allocate 再从里面按游标切栈，并把这一个栈下面
// 的那页变成 PROT_NONE 保护区。栈很小（4 KiB）时，两块栈在同一块映射里紧挨着，
// 中间只夹着后一块的保护区，于是"往下长"这件事就有了唯一一条出路：
// 撞自己的保护区，而不是穿进对方那块。
//
// 每一块都在 fork 出的子进程里真的爆一次，处理器只认一种结果：
//   SIGSEGV + si_code == SEGV_ACCERR，si_addr 落在自己的 [low - page, low)，
//   且绝不落在对方的栈区。任何一条不满足都算保护失效。
#include "meta_execution_context.hpp"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>

#if defined(__linux__)
#include <cerrno>
#include <csignal>
#include <cstring>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

// 栈本身只有 4 KiB，加上它下面那页保护区，每块占 8 KiB。
// 两块从同一个 arena 映射里按顺序切出来，所以在地址上必然相邻。
inline constexpr std::size_t kStackBytes = 4 * 1024;

using tiny_fiber = meta_execution::fiber<kStackBytes>;

#if defined(__linux__)

// ---------------------------------------------------------------- 真的把栈用爆
//
// 每层 512 字节局部数组，递归下去栈指针一路往低走；-O2 下也不能被折叠掉，
// 所以用 noinline + volatile + 空汇编把地址钉住。
[[gnu::noinline]] unsigned consume_stack(unsigned depth) {
  volatile unsigned char frame[512];
  frame[0] = static_cast<unsigned char>(depth);
  asm volatile("" : : "r"(frame) : "memory");
  if (depth == 0) return frame[0];
  return consume_stack(depth - 1) + frame[0];
}

void entry_overflow(tiny_fiber&) {
  // 32 * 512 B = 16 KiB，远超 4 KiB 的栈，必定越过栈底。
  (void)consume_stack(32);
}

// ---------------------------------------------------------------- 信号侧
//
// 处理器只能碰这几个纯量：不分配、不 printf。

std::uintptr_t g_guard_begin = 0;  // 被测协程的保护页 [begin, end)
std::uintptr_t g_guard_end = 0;
std::uintptr_t g_peer_begin = 0;  // 另一块协程栈 [begin, end)
std::uintptr_t g_peer_end = 0;
std::uintptr_t g_peer_guard_begin = 0;
std::uintptr_t g_peer_guard_end = 0;

void on_fault(int, siginfo_t* info, void*) {
  const auto address = reinterpret_cast<std::uintptr_t>(info->si_addr);
  // 踩进对方栈区，或踩到对方的保护页：都不是"被它自己的保护页拦住"。
  if ((address >= g_peer_begin && address < g_peer_end) ||
      (address >= g_peer_guard_begin && address < g_peer_guard_end))
    _exit(4);
  if (info->si_code == SEGV_ACCERR && address >= g_guard_begin &&
      address < g_guard_end)
    _exit(0);
  _exit(1);
}

// 在子进程里真的爆一次，父进程只看退出码：
//   0 = 被自己的保护页拦下（期望）
//   4 = 跑进了对方的栈或保护页（保护失效）
//   1/2 = 崩在别处
//   3 = 根本没崩（保护缺失）
int probe_overflow(tiny_fiber& self, tiny_fiber& peer) {
  const auto page = static_cast<std::uintptr_t>(sysconf(_SC_PAGESIZE));
  const pid_t child = fork();
  assert(child >= 0);
  if (child == 0) {
    const rlimit no_core{0, 0};
    if (setrlimit(RLIMIT_CORE, &no_core) != 0) _exit(2);

    g_guard_begin = reinterpret_cast<std::uintptr_t>(self.stack_low()) - page;
    g_guard_end = reinterpret_cast<std::uintptr_t>(self.stack_low());
    g_peer_begin = reinterpret_cast<std::uintptr_t>(peer.stack_low());
    g_peer_end = reinterpret_cast<std::uintptr_t>(peer.stack_high());
    g_peer_guard_begin =
        reinterpret_cast<std::uintptr_t>(peer.stack_low()) - page;
    g_peer_guard_end = reinterpret_cast<std::uintptr_t>(peer.stack_low());

    // 备用信号栈：栈已经爆了，不能指望原栈还能跑处理器。
    std::byte signal_stack[64 * 1024];
    stack_t alt{};
    alt.ss_sp = signal_stack;
    alt.ss_size = sizeof(signal_stack);
    struct sigaction action {};
    action.sa_sigaction = on_fault;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    if (sigaltstack(&alt, nullptr) != 0 ||
        sigemptyset(&action.sa_mask) != 0 ||
        sigaction(SIGSEGV, &action, nullptr) != 0)
      _exit(2);

    self.resume();  // 期望停在这里，永远不返回
    _exit(3);
  }

  int status = 0;
  pid_t waited;
  do {
    waited = waitpid(child, &status, 0);
  } while (waited == -1 && errno == EINTR);
  assert(waited == child);
  return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

#endif

}  // namespace

int main() {
#if !defined(__linux__)
  std::puts("tiny_stack_overflow_smoke: Linux only");
  return 0;
#else
  using namespace meta_execution;

  std::setvbuf(stdout, nullptr, _IONBF, 0);
  const auto page = static_cast<std::size_t>(sysconf(_SC_PAGESIZE));

  // 两块 4 KiB 的栈，各自独立映射，不共用一块大 buffer。
  stack_arena arena{4 * kStackBytes};
  tiny_fiber a{arena, entry_overflow};
  tiny_fiber b{arena, entry_overflow};

  assert(a.stack_high() - a.stack_low() == kStackBytes);
  assert(b.stack_high() - b.stack_low() == kStackBytes);
  assert(reinterpret_cast<std::uintptr_t>(a.stack_low()) % page == 0);
  assert(reinterpret_cast<std::uintptr_t>(b.stack_low()) % page == 0);

  const auto a_low = reinterpret_cast<std::uintptr_t>(a.stack_low());
  const auto b_low = reinterpret_cast<std::uintptr_t>(b.stack_low());
  std::printf("stack a [%p, %p)\n", static_cast<void*>(a.stack_low()),
              static_cast<void*>(a.stack_high()));
  std::printf("stack b [%p, %p)\n", static_cast<void*>(b.stack_low()),
              static_cast<void*>(b.stack_high()));

  // 两块栈绝不重叠；保护页也绝不与对方栈区重叠 —— 这条无论相邻与否都必须成立。
  const bool disjoint = a.stack_high() <= b.stack_low() ||
                        b.stack_high() <= a.stack_low();
  assert(disjoint);
  const auto gap = a_low > b_low ? a_low - b_low : b_low - a_low;
  std::printf("两栈低端相距 %zu 字节（= %zu 个页）\n",
              static_cast<std::size_t>(gap), static_cast<std::size_t>(gap / page));

  // 两块栈从同一块 arena 映射里顺序切出来，所以后一块的保护页必然紧贴
  // 前一块的栈顶：两块之间没有任何空闲内存。
  const bool back_to_back = (a_low - page == b_low + kStackBytes) ||
                            (b_low - page == a_low + kStackBytes);
  assert(back_to_back);
  std::printf("布局：%s\n",
              "背靠背，后一块的保护页正好夹在两块栈之间");

  // ---- 两个协程各自真的爆栈
  assert(probe_overflow(a, b) == 0);
  std::printf("A 爆栈(4 KiB 栈用掉 16 KiB) -> 撞自己的保护页 [%p, %p)\n",
              reinterpret_cast<void*>(a_low - page),
              reinterpret_cast<void*>(a_low));

  assert(probe_overflow(b, a) == 0);
  std::printf("B 爆栈(4 KiB 栈用掉 16 KiB) -> 撞自己的保护页 [%p, %p)\n",
              reinterpret_cast<void*>(b_low - page),
              reinterpret_cast<void*>(b_low));

  std::puts("tiny_stack_overflow_smoke: ok");
  return 0;
#endif
}
