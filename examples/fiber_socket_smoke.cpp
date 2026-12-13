// epoll 单线程 reactor + 换栈 fiber 的回环 TCP echo。
//
// 服务器（本文件内，独立线程）：
//   * 一个线程、一个 epoll；accept 和每条连接各跑一个 fiber（fiber<32 KiB>）；
//   * 每连接 fiber 用“阻塞式”语句写 recv/send：EAGAIN 时注册 EPOLLONESHOT 后 yield，
//     reactor 在 fd 就绪时 resume 它，醒来重试 syscall；
//   * 连接槽位是固定数组 + LIFO 空闲索引栈；连接结束后 fiber 用 restart_with 复用，
//     arena 不随连接数增长（design/10 §1/§3）；
//   * fiber 体内不抛异常：错误全部走返回值；
//   * wire ↔ native 编解码用 meta_pipe::fork：wire 游标只做字节拷贝、aligned 游标只写
//     对齐布局，不产生未对齐 typed 访问，也不依赖目标是否允许未对齐访问。
//
// 协议与 examples/wire_socket_smoke.cpp 相同：32 字节 packed / 大端
//   magic u32 / version u8 / kind u8 / flags u16 / device u32 /
//   timestamp u64 / value double / length u32
// 服务器把 value + 1 后整帧回传，客户端逐字节核对。
//
// 构建（Linux；本机 aarch64 / GCC 16.2 已验证）：
//   g++ -std=c++23 -O2 -I. -pthread examples/fiber_socket_smoke.cpp \
//       assemble/meta_execution_context_aapcs64.s -o fiber_socket_smoke   # aarch64
//   (x86-64 用 assemble/meta_execution_context_sysv_x64.s)
//   ./fiber_socket_smoke
//
// 这个文件只用 Linux（epoll）；其它平台编译成一句提示并返回 0。

#include <cstdio>

#if defined(__linux__)

#include "meta_execution_context.hpp"
#include "meta_ios.hpp"
#include "type_safe_aligned_iterator.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include <arpa/inet.h>
#include <dirent.h>
#include <netinet/in.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace fiber_socket {

// ---------------------------------------------------------------- 32B 大端帧
using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

using fields = meta_iostream::meta_istream_list<u32, u8, u8, u16, u32, u64,
                                                double, u32>;
// wire 是 packed 的 32 字节；但这里不把 packed 偏移当 native 类型访问：
// 编解码走 meta_pipe::fork —— 一条 source 流，主线用 wire 游标按字节读/写
// （bit_cast + byteswap，不形成未对齐 typed 访问），支线用 aligned 游标读写原生
// 布局（alignas 缓冲，天然对齐）。两条线共享同一个 index 帧，产物是
// pipe_fork<main_t, branch_t>，回调里 s.main() / s.branch() 各取一边。
inline constexpr std::size_t wire_frame_bytes = 32;
inline constexpr std::size_t native_frame_bytes =
    type_safe_aligned::field_size<0, u32, u8, u8, u16, u32, u64, double, u32>();
inline constexpr std::size_t native_frame_align =
    type_safe_aligned::max_alignof_v<u32, u8, u8, u16, u32, u64, double, u32>;

// 同一个 Ty... 下：packed 布局 32 字节（wire），alignof 布局 40 字节（原生）。
static_assert(type_safe_aligned::field_size<1, u32, u8, u8, u16, u32, u64,
                                            double, u32>() == wire_frame_bytes);
static_assert(native_frame_bytes == 40 && native_frame_align == 8);

using wire_storage = std::array<std::byte, wire_frame_bytes>;
using frame_storage = std::array<std::byte, native_frame_bytes>;
using frame_view = type_safe_aligned::type_safe_aligned_range<
    0, u32, u8, u8, u16, u32, u64, double, u32>;

// decode：主线 wire（按字节读）→ 支线 aligned（写入原生布局）。
using decode_pipe = meta_ios::meta_pipe<fields>
                        ::all_to<meta_iostream::meta_wire_iterator<>>
                        ::fork<meta_iostream::meta_aligned_iterator<>>
                        ::run<>;
// encode：主线 aligned（读原生布局）→ 支线 wire（写字节）。
using encode_pipe = meta_ios::meta_pipe<fields>
                        ::all_to<meta_iostream::meta_aligned_iterator<>>
                        ::fork<meta_iostream::meta_wire_iterator<>>
                        ::run<>;

inline constexpr std::size_t magic_slot = 0;
inline constexpr std::size_t version_slot = 1;
inline constexpr std::size_t value_slot = 6;

inline constexpr u32 kMagic = 0xCAFE'BABEu;

// wire → 对齐的原生帧；两边各走各的游标，全程没有未对齐 typed 访问。
void decode_frame(frame_view native, std::byte const* wire) noexcept {
  decode_pipe::for_each([&]<class Stream>(Stream s) {
    s.branch().emplace(native.data(), s.main().read(wire));
  });
}

// 对齐的原生帧 → wire 字节。
void encode_frame(std::byte* wire, frame_view native) noexcept {
  encode_pipe::for_each([&]<class Stream>(Stream s) {
    s.branch().write(wire, s.main().get(native.data()));
  });
}

wire_storage make_frame(double value) {
  alignas(native_frame_align) frame_storage native{};
  frame_view view{native.data()};
  type_safe_aligned::initialize(
      view, kMagic, u8{1}, u8{2}, u16{0}, u32{0x0000'0123u},
      u64{0x0000'0001'7090'0000ull}, value, u32{0});
  wire_storage wire{};
  encode_frame(wire.data(), view);
  return wire;
}

// ---------------------------------------------------------------- 常量与类型
inline constexpr std::size_t kMaxConnections = 8;
inline constexpr std::size_t kConnStackBytes = 32 * 1024;
// 每块栈下面还有一页保护页：9 块 × (32 KiB + 4 KiB) ≈ 324 KiB。
inline constexpr std::size_t kArenaBytes = 512 * 1024;
inline constexpr std::size_t kPendingCapacity = 16;
inline constexpr std::size_t kTimerCapacity = 512;
inline constexpr std::uint32_t kIdleTimeoutMs = 400;  // 等一帧的超时

using fiber_type = meta_execution::fiber<kConnStackBytes>;

enum class conn_state : std::uint8_t { free, waiting, finished };

struct conn_slot {
  int fd = -1;
  conn_state state = conn_state::free;
  std::optional<fiber_type> fiber;  // fiber 不可移动：原地 emplace / restart_with
  std::uint32_t generation = 0;     // 槽位每次复用自增
  bool epoll_added = false;
  std::uint64_t deadline_ms = 0;
  std::uint32_t wait_id = 0;        // 每次等待自增，用来丢弃过期的定时器
  bool timed_out = false;
  std::size_t read_have = 0;
  wire_storage read_buf{};                        // 收到的 wire 字节（32 B）
  alignas(native_frame_align) frame_storage native{};  // 解码后的原生帧（40 B，对齐）
};

struct timer_entry {
  std::uint64_t deadline = 0;
  std::uint16_t slot = 0;
  std::uint32_t generation = 0;
  std::uint32_t wait_id = 0;
};

// 小顶堆：deadline 早的在前。
struct timer_later_first {
  bool operator()(timer_entry const& a, timer_entry const& b) const noexcept {
    return a.deadline > b.deadline;
  }
};

std::uint64_t now_ms() noexcept {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

void sleep_ms(int ms) {
  std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

// ---------------------------------------------------------------- reactor
class reactor {
 public:
  explicit reactor(std::uint16_t port) : arena_(kArenaBytes) {
    ep_ = ::epoll_create1(EPOLL_CLOEXEC);
    if (ep_ < 0) throw std::runtime_error("epoll_create1");

    listen_fd_ =
        ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (listen_fd_ < 0) throw std::runtime_error("socket");

    const int one = 1;
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0)
      throw std::runtime_error("bind");
    if (::listen(listen_fd_, SOMAXCONN) != 0) throw std::runtime_error("listen");

    socklen_t length = sizeof(addr);
    if (::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&addr), &length) ==
        0) {
      port_ = ntohs(addr.sin_port);
    }

    // 空闲索引栈：先弹出 0，再 1……（LIFO 只是为了让槽位先用小的）
    for (std::size_t i = 0; i < kMaxConnections; ++i) {
      free_slots_[i] = static_cast<std::uint16_t>(kMaxConnections - 1 - i);
    }
  }

  ~reactor() {
    for (auto& c : slots_) {
      if (c.fd >= 0) {
        ::epoll_ctl(ep_, EPOLL_CTL_DEL, c.fd, nullptr);
        ::close(c.fd);
        c.fd = -1;
      }
    }
    if (listen_fd_ >= 0) ::close(listen_fd_);
    if (ep_ >= 0) ::close(ep_);
  }

  reactor(reactor const&) = delete;
  reactor& operator=(reactor const&) = delete;

  void run() {
    accept_fiber_.emplace(arena_, [this](fiber_type& self) { accept_entry(self); });
    resume_accept(true);  // 启动 acceptor：accept → EAGAIN → arm listen → yield

    std::array<epoll_event, 16> events{};
    while (!stop_.load(std::memory_order_relaxed)) {
      const int n = ::epoll_wait(ep_, events.data(),
                                 static_cast<int>(events.size()),
                                 epoll_timeout_ms());
      if (n < 0) {
        if (errno == EINTR) continue;
        break;
      }
      for (int i = 0; i < n; ++i) wake(events[i].data.u64);
      expire_timers();
      drain_pending();
    }

    // 收尾：关闭所有连接。挂起中的 fiber 对象留到析构（不再 resume）。
    for (auto& c : slots_) {
      if (c.fd >= 0) {
        ::epoll_ctl(ep_, EPOLL_CTL_DEL, c.fd, nullptr);
        ::close(c.fd);
        c.fd = -1;
        c.state = conn_state::free;
      }
    }
  }

  void stop() noexcept { stop_.store(true, std::memory_order_relaxed); }
  std::uint16_t port() const noexcept { return port_; }
  std::size_t arena_used() const noexcept {
    return arena_used_.load(std::memory_order_relaxed);
  }
  std::uint64_t spawned() const noexcept {
    return spawned_.load(std::memory_order_relaxed);
  }
  std::uint64_t timer_dropped() const noexcept {
    return timer_dropped_.load(std::memory_order_relaxed);
  }
  // 只能在 run() 返回之后读：槽位表由 reactor 线程独占。
  bool all_slots_free() const noexcept {
    return free_count_ == kMaxConnections;
  }

 private:
  static constexpr std::uint64_t kListenTag = ~std::uint64_t{0};

  std::uint64_t tag_of(std::uint32_t index) const noexcept {
    return (static_cast<std::uint64_t>(slots_[index].generation) << 32) | index;
  }
  std::uint32_t index_of(conn_slot const& c) const noexcept {
    return static_cast<std::uint32_t>(&c - slots_.data());
  }

  // fd 就绪通知：EPOLLONESHOT 保证一次事件只 resume 一次。
  void arm(conn_slot& c, std::uint32_t events) {
    epoll_event ev{};
    ev.events = events | EPOLLONESHOT;
    ev.data.u64 = tag_of(index_of(c));
    if (::epoll_ctl(ep_, c.epoll_added ? EPOLL_CTL_MOD : EPOLL_CTL_ADD, c.fd,
                    &ev) != 0) {
      return;
    }
    c.epoll_added = true;
  }

  void arm_listen() {
    epoll_event ev{};
    ev.events = EPOLLIN | EPOLLONESHOT;
    ev.data.u64 = kListenTag;
    ::epoll_ctl(ep_, listen_added_ ? EPOLL_CTL_MOD : EPOLL_CTL_ADD, listen_fd_,
                &ev);
    listen_added_ = true;
  }

  // fiber 侧：等 fd 就绪或超时；醒来后一律重试 syscall，不看“事件类型”。
  bool wait_for(conn_slot& c, fiber_type& self, std::uint32_t events,
                std::uint32_t timeout_ms) {
    arm(c, events);
    const std::uint32_t index = index_of(c);
    c.timed_out = false;
    c.wait_id = ++next_wait_id_;
    c.deadline_ms = now_ms() + timeout_ms;
    timer_push(timer_entry{c.deadline_ms, static_cast<std::uint16_t>(index),
                           c.generation, c.wait_id});
    self.yield();
    c.deadline_ms = 0;
    const bool expired = c.timed_out;
    c.timed_out = false;
    return !expired;
  }

  // reactor 侧：唯一的 resume 调用点，fiber 是否结束就在这里判定。
  void wake(std::uint64_t tag) {
    if (tag == kListenTag) {
      resume_accept(true);
      return;
    }
    const std::uint32_t index = static_cast<std::uint32_t>(tag & 0xffff'ffffu);
    if (index >= kMaxConnections) return;
    conn_slot& c = slots_[index];
    if (c.state != conn_state::waiting || !c.fiber) return;
    if (c.generation != static_cast<std::uint32_t>(tag >> 32)) return;
    try {
      const bool suspended = c.fiber->resume();
      if (!suspended || c.fiber->finished()) retire(index);
    } catch (...) {
      // 库保证：resume() 重抛时 fiber 一定已经 finished。
      retire(index);
    }
  }

  void retire(std::uint32_t index) {
    conn_slot& c = slots_[index];
    if (c.fd >= 0) {
      ::epoll_ctl(ep_, EPOLL_CTL_DEL, c.fd, nullptr);
      ::close(c.fd);
      c.fd = -1;
    }
    c.state = conn_state::free;
    c.epoll_added = false;
    c.deadline_ms = 0;
    c.wait_id = 0;
    c.timed_out = false;
    c.read_have = 0;
    ++c.generation;  // 作废同一轮 epoll_wait 里可能还排着的旧事件
    free_slots_[free_count_++] = static_cast<std::uint16_t>(index);
    pool_full_ = false;
    resume_accept(true);  // 槽位空出来，继续 accept
  }

  // 在 reactor 上下文里分配槽位并启动连接 fiber（不在 fiber 里做，避免分配抛异常）。
  void spawn(int fd) {
    if (free_count_ == 0) {
      ::close(fd);
      return;
    }
    const std::uint32_t index = free_slots_[--free_count_];
    conn_slot& c = slots_[index];
    c.fd = fd;
    c.state = conn_state::waiting;
    c.deadline_ms = 0;
    c.wait_id = 0;
    c.timed_out = false;
    c.read_have = 0;
    ++c.generation;

    if (!c.fiber) {
      c.fiber.emplace(arena_, [this, index](fiber_type& self) {
        serve_connection(self, slots_[index]);
      });
    } else {
      // 复用：同一块栈重新跑新入口，fiber 对象与 arena 都不换。
      c.fiber->restart_with([this, index](fiber_type& self) {
        serve_connection(self, slots_[index]);
      });
    }
    arena_used_.store(arena_.used(), std::memory_order_relaxed);
    spawned_.fetch_add(1, std::memory_order_relaxed);
    wake(tag_of(index));  // 立刻启动入口：第一次 recv 可能直接成功
  }

  void drain_pending() {
    bool spawned = false;
    while (pending_count_ > 0 && free_count_ > 0 && !stop_.load()) {
      const int fd = pending_pop();
      try {
        spawn(fd);
      } catch (...) {
        ::close(fd);
      }
      spawned = true;
    }
    if (pending_count_ > 0 && free_count_ == 0) {
      // 槽位耗尽：关掉排队的连接并暂停 accept，等 retire 放槽位。
      while (pending_count_ > 0) ::close(pending_pop());
      pool_full_ = true;
    }
    if (spawned || !pool_full_) resume_accept(false);
  }

  void resume_accept(bool force) {
    if (!accept_fiber_ || accept_fiber_->finished()) return;
    if (!force && !accept_blocked_) return;
    accept_blocked_ = false;
    try {
      accept_fiber_->resume();
    } catch (...) {
      // acceptor 内不应抛；兜底让 accept 停掉。
    }
  }

  // acceptor fiber：只做 accept4，把 fd 塞进待处理环；不在这里构造 fiber。
  void accept_entry(fiber_type& self) {
    for (;;) {
      if (stop_.load(std::memory_order_relaxed)) return;
      if (pool_full_) {
        accept_blocked_ = true;
        self.yield();
        continue;
      }
      const int fd = ::accept4(listen_fd_, nullptr, nullptr,
                               SOCK_NONBLOCK | SOCK_CLOEXEC);
      if (fd >= 0) {
        if (!pending_push(fd)) {  // 待处理环满
          ::close(fd);
          accept_blocked_ = true;
          self.yield();
        }
        continue;
      }
      if (errno == EINTR) continue;
      if (errno == EAGAIN || errno == EWOULDBLOCK) {
        arm_listen();
        self.yield();
        continue;
      }
      return;  // 监听 fd 出错
    }
  }

  // 连接 fiber：用阻塞式写法完成“收满一帧 → 解码 → value+1 → 写回”。
  void serve_connection(fiber_type& self, conn_slot& c) {
    for (;;) {
      // 1) 收满一帧（允许分片）
      while (c.read_have < wire_frame_bytes) {
        const auto got = ::recv(c.fd, c.read_buf.data() + c.read_have,
                                wire_frame_bytes - c.read_have, 0);
        if (got > 0) {
          c.read_have += static_cast<std::size_t>(got);
          continue;
        }
        if (got == 0) return;  // 对端关闭
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
          if (!wait_for(c, self, EPOLLIN, kIdleTimeoutMs)) return;  // 超时
          continue;
        }
        return;  // 其它错误
      }
      c.read_have = 0;

      // 2) 解码到对齐的原生帧 → 校验 → value + 1 → 编码回 wire
      //    （全程不抛异常，也没有未对齐 typed 访问）
      frame_view view{c.native.data()};
      decode_frame(view, c.read_buf.data());
      const u32 magic =
          type_safe_aligned::slot_at<magic_slot>(view).get(c.native.data());
      const u8 version =
          type_safe_aligned::slot_at<version_slot>(view).get(c.native.data());
      if (magic != kMagic || version != 1u) return;  // 非法帧：关连接
      type_safe_aligned::slot_at<value_slot>(view).get(c.native.data()) += 1.0;
      wire_storage reply{};
      encode_frame(reply.data(), view);

      // 3) 写回整帧（部分写时等 EPOLLOUT）
      std::size_t sent_total = 0;
      while (sent_total < reply.size()) {
        const auto sent = ::send(c.fd, reply.data() + sent_total,
                                 reply.size() - sent_total, MSG_NOSIGNAL);
        if (sent > 0) {
          sent_total += static_cast<std::size_t>(sent);
          continue;
        }
        if (sent < 0 && errno == EINTR) continue;
        if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
          if (!wait_for(c, self, EPOLLOUT, kIdleTimeoutMs)) return;
          continue;
        }
        return;
      }
    }
  }

  // ---------------------------------------------------------------- 定时器
  //
  // 惰性取消：等待结束时不动堆，靠 (generation, wait_id) 在出堆时判定是否过期。
  // 代价是堆里会积压“已失效但未到期”的条目；一旦堆满，**先压紧再插**：每个槽位
  // 同时最多一个有效等待，所以压紧后堆不会超过 kMaxConnections，正常不会丢超时。
  void timer_compact() {
    std::size_t keep = 0;
    for (std::size_t i = 0; i < timer_count_; ++i) {
      const timer_entry& entry = timers_[i];
      const conn_slot& c = slots_[entry.slot];
      if (c.state == conn_state::waiting &&
          c.generation == entry.generation && c.wait_id == entry.wait_id) {
        timers_[keep++] = entry;
      }
    }
    timer_count_ = keep;
    std::make_heap(timers_.begin(), timers_.begin() + timer_count_,
                   timer_later_first{});
  }

  void timer_push(timer_entry entry) {
    if (timer_count_ == timers_.size()) {
      timer_compact();
      if (timer_count_ == timers_.size()) {  // 压紧后仍满：记账后丢弃
        timer_dropped_.fetch_add(1, std::memory_order_relaxed);
        return;
      }
    }
    timers_[timer_count_++] = entry;
    std::push_heap(timers_.begin(), timers_.begin() + timer_count_,
                   timer_later_first{});
  }

  timer_entry timer_pop() {
    std::pop_heap(timers_.begin(), timers_.begin() + timer_count_,
                  timer_later_first{});
    return timers_[--timer_count_];
  }

  void expire_timers() {
    const auto now = now_ms();
    while (timer_count_ > 0 && timers_.front().deadline <= now) {
      const timer_entry entry = timer_pop();
      conn_slot& c = slots_[entry.slot];
      if (c.state != conn_state::waiting) continue;
      if (c.generation != entry.generation) continue;
      if (c.wait_id != entry.wait_id) continue;  // 已被别的等待取代
      c.timed_out = true;
      wake((static_cast<std::uint64_t>(c.generation) << 32) | entry.slot);
    }
  }

  int epoll_timeout_ms() const {
    int timeout = 20;  // 上限：让 stop() 能及时生效
    if (timer_count_ > 0) {
      const auto now = now_ms();
      const auto remaining = timers_.front().deadline > now
                                 ? timers_.front().deadline - now
                                 : 0;
      timeout = static_cast<int>(std::min<std::uint64_t>(remaining, 20));
    }
    return timeout;
  }

  // ---------------------------------------------------------------- 待处理环
  bool pending_push(int fd) {
    if (pending_count_ == pending_.size()) return false;
    pending_[(pending_head_ + pending_count_) % pending_.size()] = fd;
    ++pending_count_;
    return true;
  }

  int pending_pop() {
    const int fd = pending_[pending_head_];
    pending_head_ = (pending_head_ + 1) % pending_.size();
    --pending_count_;
    return fd;
  }

  meta_execution::stack_arena arena_;
  std::atomic<std::size_t> arena_used_{0};
  std::atomic<std::uint64_t> spawned_{0};
  std::atomic<std::uint64_t> timer_dropped_{0};
  std::atomic<bool> stop_{false};
  int ep_ = -1;
  int listen_fd_ = -1;
  std::uint16_t port_ = 0;
  std::optional<fiber_type> accept_fiber_;
  bool accept_blocked_ = false;
  bool listen_added_ = false;
  bool pool_full_ = false;

  std::array<conn_slot, kMaxConnections> slots_{};
  std::array<std::uint16_t, kMaxConnections> free_slots_{};
  std::size_t free_count_ = kMaxConnections;

  std::array<int, kPendingCapacity> pending_{};
  std::size_t pending_head_ = 0;
  std::size_t pending_count_ = 0;

  std::array<timer_entry, kTimerCapacity> timers_{};
  std::size_t timer_count_ = 0;
  std::uint32_t next_wait_id_ = 0;
};

// ---------------------------------------------------------------- 客户端
int dial(std::uint16_t port) {
  const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) return -1;
  timeval timeout{};
  timeout.tv_sec = 2;
  ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    ::close(fd);
    return -1;
  }
  return fd;
}

bool write_all(int fd, std::byte const* data, std::size_t size) {
  std::size_t sent = 0;
  while (sent < size) {
    const auto n = ::send(fd, data + sent, size - sent, MSG_NOSIGNAL);
    if (n > 0) {
      sent += static_cast<std::size_t>(n);
      continue;
    }
    if (n < 0 && errno == EINTR) continue;
    return false;
  }
  return true;
}

bool read_all(int fd, std::byte* data, std::size_t size) {
  std::size_t got = 0;
  while (got < size) {
    const auto n = ::recv(fd, data + got, size - got, 0);
    if (n > 0) {
      got += static_cast<std::size_t>(n);
      continue;
    }
    if (n < 0 && errno == EINTR) continue;
    return false;
  }
  return true;
}

// 一次完整往返：发 value，收 value + 1，逐字节核对整帧。
bool roundtrip_value(std::uint16_t port, double value) {
  const int fd = dial(port);
  if (fd < 0) {
    std::puts("client: connect failed");
    return false;
  }
  const wire_storage request = make_frame(value);
  const wire_storage expected = make_frame(value + 1.0);
  wire_storage reply{};
  const bool ok = write_all(fd, request.data(), request.size()) &&
                  read_all(fd, reply.data(), reply.size());
  ::close(fd);
  return ok && reply == expected;
}

bool single_roundtrip(std::uint16_t port) {
  return roundtrip_value(port, 23.5);
}

bool concurrent_roundtrip(std::uint16_t port) {
  bool first = false;
  bool second = false;
  std::jthread a{[&] { first = roundtrip_value(port, 1.5); }};
  std::jthread b{[&] { second = roundtrip_value(port, 2.5); }};
  a.join();
  b.join();
  return first && second;
}

bool fragmented_frame(std::uint16_t port) {
  const int fd = dial(port);
  if (fd < 0) return false;
  const wire_storage request = make_frame(7.25);
  const wire_storage expected = make_frame(8.25);
  wire_storage reply{};
  const bool ok = write_all(fd, request.data(), 9) &&
                  (sleep_ms(30), true) &&
                  write_all(fd, request.data() + 9, request.size() - 9) &&
                  read_all(fd, reply.data(), reply.size());
  ::close(fd);
  return ok && reply == expected;
}

// 连上不说话：服务端应在 kIdleTimeoutMs 后关闭连接（客户端 recv 返回 0）。
bool idle_timeout(std::uint16_t port) {
  const int fd = dial(port);
  if (fd < 0) return false;
  const auto start = std::chrono::steady_clock::now();
  std::array<std::byte, 1> byte{};
  const auto n = ::recv(fd, byte.data(), byte.size(), 0);
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - start)
                           .count();
  ::close(fd);
  std::printf("timeout: 服务端关闭空闲连接用时 %lld ms（n=%zd）\n",
              static_cast<long long>(elapsed), n);
  return n == 0 && elapsed >= 200 && elapsed <= 2000;
}

// 当前进程打开的 fd 数（/proc/self/fd）：监听、epoll、连接、客户端都算在内，
// 前后用同一口径比较即可。
std::size_t count_open_fds() {
  DIR* dir = ::opendir("/proc/self/fd");
  if (dir == nullptr) return 0;
  std::size_t count = 0;
  while (const dirent* entry = ::readdir(dir)) {
    if (std::strcmp(entry->d_name, ".") == 0 ||
        std::strcmp(entry->d_name, "..") == 0) {
      continue;
    }
    ++count;
  }
  ::closedir(dir);
  return count;
}

// 连续 stable_ms 毫秒都满足 predicate 才算“落定”（避免恰好撞上瞬时状态）。
template <class Predicate>
bool wait_settled(Predicate predicate, int timeout_ms, int stable_ms = 100) {
  int stable = 0;
  for (int elapsed = 0; elapsed <= timeout_ms; elapsed += 10) {
    stable = predicate() ? stable + 10 : 0;
    if (stable >= stable_ms) return true;
    sleep_ms(10);
  }
  return false;
}

// 阶段 2：反复建销，验证 fiber 栈复用后 arena 不随连接数增长、fd 回到基线、
// 每条连接都真的被 accept 且完成一次往返。
bool stress_churn(reactor& server, std::uint16_t port, int connections) {
  // 预热：让槽位/栈进入稳态（前面的并发用例可能已经创建过几个 fiber）。
  for (int i = 0; i < 32; ++i) {
    if (!roundtrip_value(port, 500.0 + i)) return false;
  }
  sleep_ms(100);

  const std::size_t fds_baseline = count_open_fds();
  const std::size_t arena_baseline = server.arena_used();
  const std::uint64_t accepted_baseline = server.spawned();
  const std::uint64_t dropped_baseline = server.timer_dropped();

  const auto start = std::chrono::steady_clock::now();
  int failures = 0;
  for (int i = 0; i < connections; ++i) {
    if (!roundtrip_value(port, static_cast<double>(i))) ++failures;
  }
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - start)
                           .count();

  // 等 server 把所有连接 retire：fd、arena、accepted 三者都回到稳态。
  const bool settled = wait_settled(
      [&] {
        return count_open_fds() == fds_baseline &&
               server.arena_used() == arena_baseline &&
               server.spawned() - accepted_baseline ==
                   static_cast<std::uint64_t>(connections);
      },
      5000);

  const std::uint64_t accepted = server.spawned() - accepted_baseline;
  const std::size_t fds_after = count_open_fds();
  const std::size_t arena_after = server.arena_used();
  std::printf(
      "churn: %d 次建销耗时 %lld ms；accepted=%llu，fd %zu -> %zu，"
      "arena %zu -> %zu，timer_dropped=%llu（settled=%d）\n",
      connections, static_cast<long long>(elapsed),
      static_cast<unsigned long long>(accepted), fds_baseline, fds_after,
      arena_baseline, arena_after,
      static_cast<unsigned long long>(server.timer_dropped() - dropped_baseline),
      settled ? 1 : 0);

  return failures == 0 &&
         accepted == static_cast<std::uint64_t>(connections) && settled &&
         server.timer_dropped() == dropped_baseline;
}

}  // namespace fiber_socket

int main() {
  using namespace fiber_socket;
  std::setvbuf(stdout, nullptr, _IONBF, 0);

  const std::size_t fds_before_server = count_open_fds();
  bool ok = true;
  std::uint64_t accepted_total = 0;
  std::uint64_t timer_dropped = 0;
  try {
    {
      reactor server{0};  // port 0 → 内核分配
      const std::uint16_t port = server.port();
      std::printf("server: 127.0.0.1:%u（epoll + fiber，单线程）\n",
                  static_cast<unsigned>(port));

      std::jthread server_thread{[&server] { server.run(); }};

      ok = single_roundtrip(port) && ok;
      std::puts("single: value 23.5 -> 24.5 ok");
      ok = concurrent_roundtrip(port) && ok;
      std::puts("concurrent: 2 条连接交错 ok");
      ok = fragmented_frame(port) && ok;
      std::puts("fragmented: 分两段发送的帧被拼回 ok");
      ok = idle_timeout(port) && ok;

      // ---- 阶段 2：1000 次建销 + 资源稳态 ----
      ok = stress_churn(server, port, 1000) && ok;

      accepted_total = server.spawned();
      timer_dropped = server.timer_dropped();
      server.stop();
      server_thread.join();
      ok = server.all_slots_free() && ok;
    }
  } catch (std::exception const& error) {
    std::printf("fiber_socket_smoke: error: %s\n", error.what());
    return 1;
  }

  const std::size_t fds_after_server = count_open_fds();
  std::printf("server 析构后进程 fd: %zu -> %zu；累计 accepted=%llu，"
              "timer_dropped=%llu\n",
              fds_before_server, fds_after_server,
              static_cast<unsigned long long>(accepted_total),
              static_cast<unsigned long long>(timer_dropped));
  ok = (fds_after_server == fds_before_server) && ok;
  ok = (timer_dropped == 0) && ok;  // 超时条目不允许被静默丢弃
  std::puts(ok ? "fiber_socket_smoke: ok" : "fiber_socket_smoke: FAILED");
  return ok ? 0 : 1;
}

#else  // !__linux__

int main() {
  std::puts("fiber_socket_smoke: Linux only (epoll)");
  return 0;
}

#endif
