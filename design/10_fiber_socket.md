# 10 fiber 接 socket：单线程 reactor 设计

## 目的

把 `meta_execution_context.hpp` 的换栈 fiber 接到真实 socket I/O 上：在 fiber 体内
用普通阻塞式语句写 `recv` / `send` 业务，实际由单线程 epoll reactor 在 fd 就绪时
`resume()` 它。

约束：

- **零第三方依赖**：不引入 Boost.Asio，不新增编译单元；
- **不改 fiber 既有语义**：`resume()` / `yield()` / `finished()`、异常重抛、跨线程
  交接全部保持原样，阶段 1 只新增一个示例；
- **先在 Linux/aarch64 跑通**：本仓库当前验证环境是 Ubuntu 24.04 proot / aarch64 /
  GCC 16.2.0，`epoll_create1` 已在本机实测可用；Windows 后端另行设计。

非目标：多 reactor / 负载均衡 / work-stealing（阶段 3）；TLS、DNS、HTTP 解析；
可移植 IO 抽象层；把 `examples/wire_socket_smoke.cpp` 的 Asio 版本改写成 fiber。

## 结论

1. **可行，且不需要改 fiber API。** `resume()` / `yield()` / `finished()` 足以表达
   “等待 fd 就绪”：fiber 一次 `yield()` 就是一次让出，reactor 一次 `resume()` 就是一次
   唤醒；属主始终是同一线程，不需要 `release()` / `handoff_to()` / `claim()`。
2. **真正的缺口是栈内存，不是调度。** `stack_arena` 只 bump、不逐栈回收，`reset()`
   会把整个 arena 一起退掉；连接反复建销会很快耗尽。阶段 1 用固定并发连接验证，
   阶段 2 给 arena 加 LIFO 栈复用（见 §6，约 30 行，不动 fiber 语义）。
3. **模型：一个 fd 一个 fiber。** listen fd 一个 acceptor fiber，每条连接一个
   connection fiber；reactor 只做 `epoll_wait()` → `resume()`，**不向 fiber 传“为什么醒”**。
4. **超时** 用 `epoll_wait()` 的 timeout + 固定容量 deadline 堆；取消用 generation
   惰性失效，不在堆内删除。
5. **异常不穿换栈帧**：fiber 体内 `throw` 被 `run()` 截住，`resume()` 在 reactor 栈上
   重抛；reactor 捕获后只关这一条连接，其它连接继续。
6. `examples/wire_socket_smoke.cpp` 是 **Boost.Asio** 回环、和 fiber 无关，本机没有
   Boost 也编不了；新示例零依赖，并复用它的 32 字节大端帧与 `meta_wire_iterator`。

## 方案

### 1. 总体结构

```text
一个线程
 ├── epoll fd
 ├── timer heap            (deadline, slot, generation) 的固定数组小顶堆
 ├── stack_arena           owned arena，固定容量，只 bump
 └── fiber
      ├── acceptor fiber ──accept4──> spawn 连接槽位
      └── conn fiber ×N  ──recv / send──> EAGAIN 时 wait(fd, EPOLLIN|EPOLLOUT) → yield

reactor 主循环
  while (live != 0) {
      timeout = 最早 deadline 距现在（无定时器则 -1）
      n = epoll_wait(ep, events, kMaxEvents, timeout)
      for (i < n)          wake(events[i].data.u32)     // 只 resume，不传原因
      expire_timers()                                    // 过期项也 resume
  }
```

| 组件 | 职责 | 现有原语 |
|---|---|---|
| reactor | epoll 等待 + slot 索引分派 + 定时器 | 新写（示例内） |
| acceptor fiber | `accept4` 循环，槽满时暂停 | `fiber` + `yield()` |
| conn fiber | 连接生命周期、收发、协议解码 | `fiber` + `yield()` |
| 栈 | 每 fiber 一块 | `stack_arena` |
| 定时器 | deadline 堆 + generation 取消 | `std::push_heap` / `std::pop_heap`（固定数组） |

连接槽位是**固定数组 + LIFO 空闲索引栈**，启动后不再做运行期分配：

```cpp
enum class conn_state : std::uint8_t { free, waiting, finished };

struct alignas(64) conn_slot {
  int fd = -1;
  std::optional<fiber_type> fiber;   // 每槽常驻一个 fiber：首次 emplace，之后 restart_with
  conn_state state = conn_state::free;
  std::uint32_t generation = 0;      // 槽位每次复用自增；epoll data 与定时器都带它
  std::uint64_t deadline_ms = 0;     // 0 = 不限时
  std::size_t read_have = 0;         // 当前帧已收到字节数
  std::size_t write_left = 0;        // 部分写剩余
  std::byte write_buf[kWriteBuf];
};

// 槽位表 + 空闲索引栈：启动后零分配，分配/回收 O(1)
std::array<conn_slot, kMaxConnections> slots_{};
std::array<std::uint16_t, kMaxConnections> free_slots_{};
std::size_t free_count_ = kMaxConnections;   // 初始化成 N-1..0

// epoll 事件只带 (generation, index)，不带裸指针：同一轮 epoll_wait 里旧 fd 的事件
// 可能在槽位复用之后才被处理，靠 generation 丢弃。
std::uint64_t epoll_tag(std::uint32_t index) {
  return (static_cast<std::uint64_t>(slots_[index].generation) << 32) | index;
}
```

- 槽位状态机：`free → waiting（accept 后立刻 start）→ finished（resume 返回 false/异常）
  → free`。`waiting` 期间 fiber 挂起等 fd；`finished` 是"栈上还有 fiber、任务已结束"的
  中间态，下一次 `spawn()` 直接 `restart_with` 复用，**不销毁重建，arena 不增长**。
- 槽位里放 `std::optional<fiber_type>` 而不是 `fiber_type`：fiber 没有默认构造、也不可
  移动；首次连接 `emplace(...)`，之后 `restart_with(...)`。
- 规模：`fiber<32 KiB>` 对象约 400 B（栈在 arena 里，不在对象里），64 槽位约 25 KiB
  加写缓冲。选数组而不是 map/链表：零分配、索引直接进 epoll data、遍历缓存友好。

### 2. 等待原语：无值 yield + EPOLLONESHOT

```cpp
// fiber 侧：等 fd 就绪或超时；醒来后一律重试 syscall，不看“事件类型”。
enum class wait_status { ready, timeout, dead };

wait_status wait(reactor& r, conn_slot& c, fiber_type& self, std::uint32_t events) {
  epoll_arm(r.ep, c, events | EPOLLONESHOT);   // 首次 ADD，之后 MOD
  if (c.deadline_ms != 0) r.timer_add(c.deadline_ms, slot_of(c), c.generation);
  self.yield();                                // 无值 yield
  if (c.deadline_ms != 0 && r.now_ms() >= c.deadline_ms) return wait_status::timeout;
  return wait_status::ready;                   // 可读/可写/关闭，醒来重试即知
}
```

规则：

- **每轮等待都 `EPOLLONESHOT`**：一次事件只 `resume()` 一次，fiber 下次进入时重新
  arm；不会出现“fiber 正在跑、旧的就绪事件又把它 resume 一遍”。
- **水平触发即可**：fiber 一次只处理一帧/一块，不要求 drain 到 `EAGAIN`；ONESHOT
  已经把重复触发的坑堵住。
- **不传 wake reason**：reactor 只 `resume()`，fiber 醒来重试 `recv`/`send`，超时由
  fiber 自己按 `steady_clock` 判定（理由与被否方案见 `08_decisions.md` D20）。
- 同一连接同一时刻只有一个等待（fiber 顺序执行），单事件位足够；监听 fd 与连接 fd
  用同一个机制，只是 events 不同。

### 3. reactor 主循环与 fiber 结束判定

**判定原则：谁 resume，谁判定。** reactor 是唯一的 `resume()` 调用方，所以"fiber 结束"
只可能在这个调用点被观察到，不需要轮询槽位数组。

```cpp
void reactor::wake(std::uint64_t tag) {
  const auto index = static_cast<std::uint32_t>(tag & 0xffff'ffffu);
  conn_slot& c = slots_[index];
  if (c.state != conn_state::waiting) return;                          // 已回收
  if (c.generation != static_cast<std::uint32_t>(tag >> 32)) return;   // 槽位已复用
  try {
    if (!c.fiber->resume()) {            // false：无值 fiber 已结束
      retire(index);
      return;
    }
    if (c.fiber->finished()) {           // 值 fiber 的 final 语义兜底
      retire(index);
    }
  } catch (...) {                        // run() 已把 fiber 标成 finished 后才重抛
    if (!c.fiber->finished()) std::abort();   // 不变式：抛出的 fiber 必然已结束
    retire(index);
  }
}

void reactor::retire(std::uint32_t index) {
  conn_slot& c = slots_[index];
  if (c.fd >= 0) {
    epoll_ctl(ep_, EPOLL_CTL_DEL, c.fd, nullptr);
    ::close(c.fd);
    c.fd = -1;
  }
  ++c.generation;                        // 作废同一轮里的旧事件与堆里旧定时器
  c.deadline_ms = 0;
  c.state = conn_state::free;
  free_slots_[free_count_++] = static_cast<std::uint16_t>(index);
  try_start_accepts();                   // 槽位释放后恢复 accept
}

void reactor::spawn(int fd) {
  if (free_count_ == 0) { ::close(fd); return; }   // 槽位耗尽：拒绝，随后暂停 accept
  const auto index = free_slots_[--free_count_];
  conn_slot& c = slots_[index];
  c.fd = fd;
  c.read_have = 0;
  c.write_left = 0;
  ++c.generation;
  c.state = conn_state::waiting;
  if (!c.fiber) {
    c.fiber.emplace(arena_, &serve_connection, std::ref(c));  // 首次：直接构造
  } else {
    c.fiber->restart_with(&serve_connection, std::ref(c));    // 复用：重装初始帧
  }
  wake(epoll_tag(index));            // 立刻启动：第一次 recv 可能直接成功
}
```

- `resume()` 返回 `false` 对**无值 fiber** 就等价于 `finished()`；值 fiber 带 final yield
  时可能返回 `true` 而 `finished()` 已为真，所以再用 `finished()` 兜底。`suspended()`
  才是"还活着但挂起"，三者不要混用。
- 异常路径的 `finished()` 是库保证的：`run()` 先置 `finished_` 再 `suspend()`，`resume()`
  随后在 reactor 栈上重抛；catch 里只做连接收尾，然后照常 `retire`（槽位可复用）。
- acceptor fiber 也走同一循环；`try_start_accepts()` 只是 re-arm 监听 fd 并 `resume()`
  acceptor fiber。
- 所有 slot 操作都在 reactor 线程内完成，不需要原子操作。

### 4. socket 语义适配

- 所有 fd 非阻塞：`SOCK_NONBLOCK`、`SOCK_CLOEXEC`；`accept4(..., SOCK_NONBLOCK | SOCK_CLOEXEC)`。
- `recv`：`>0` 进缓冲；`0` = 对端关闭；`EAGAIN` → wait `EPOLLIN`；`EINTR` 立刻重试。
- `send`：**部分写留在 `write_buf` + 等 `EPOLLOUT`**，不要整块重发；下一次先发剩余。
- 帧不完整时继续等 `EPOLLIN`，不把半帧交给解码器；帧长上限固定，读缓冲固定。
- 关闭顺序固定：`EPOLL_CTL_DEL` → `close` →（阶段 2）还栈 → 放回槽位。
- `errno` / `thread_local` 跟随承载线程，单线程模型下不存在串台问题。

### 5. 超时

- 每个等待带可选 deadline；堆元素 `(deadline_ms, slot, generation, wait_id)`，固定数组 +
  `std::push_heap` / `std::pop_heap`，不动态分配。
- 取消不删堆，只让 `(generation, wait_id)` 失配：连接每次 re-arm 时 `wait_id` 自增，
  出堆时比对，不匹配直接丢。
- **堆满时先压紧再插**：惰性取消会积压“已失效但未到期”的条目；压紧只保留
  `waiting && generation 匹配 && wait_id 匹配` 的条目（每槽最多一条），压紧后必不满。
  这条是 1000 次建销压测暴露出来的：首版实现在高 churn 下静默丢弃了 658 条超时，
  压紧后 `timer_dropped = 0`（见「实施记录」）。
- `epoll_wait()` 的 timeout 取最早 deadline，毫秒精度足够；没有定时器时传 `-1`
  （示例里上限 20 ms，让 `stop()` 及时生效）。
- 事件优先：可读事件先到就先 resume，下一轮循环再判定时器。

### 6. 栈内存：现状与复用方案

现状（以代码为准，`meta_execution_context.hpp`）：

- `fiber<StackBytes>` 构造时 `arena.allocate(StackBytes + 值 yield 槽)`（值 yield 才有
  额外 8 字节；连接 fiber 用无值 fiber，不加）。
- Linux 的 owned arena 每块栈下留一页保护页，栈块页对齐，commit/decommit 走
  `mprotect` / `madvise`；栈低端写 8 字节 marker。
- **只 bump、不逐栈回收**；`reset()` 退掉整个 arena。连接反复建销时 arena 会满
  （`allocate` 直接 `abort`）。

阶段 2 方案（不改 fiber 语义）：

- 给 `stack_arena` 增加 `release(bounds)` + 按尺寸类分的 LIFO 空闲链；`allocate(bytes)`
  先弹匹配尺寸的空闲块，没有再 bump。
- 释放时机：fiber `finished()` 之后、销毁 fiber 对象之前。fiber 不可重启
  （entry 只在第一次 `resume()` 前绑定），所以复用粒度是**栈块**，不是 fiber 对象：
  “销毁 fiber + 还栈”，下次新建 fiber 复用同一块。
- 复用时 `allocate` 已有的 marker 清零逻辑照旧执行；值 yield 槽仍在 `bounds` 内。
- 被否：`reset()` 周期重建（打断所有活连接）；每连接独立 `mmap`（管理成本、碎片、
  与现有保护页布局重复）——见 `08_decisions.md` D22。
- **`fiber::restart_with` 落地后，这条路可以降级为可选**：reactor 槽位构造一次 fiber，
  每条连接用 `restart_with` 换入口（D23），栈地址和 arena 用量都不变，不需要动
  `stack_arena`。只有“动态并发数超过固定槽位数、需要真正归还栈”的场景才值得做栈池。
- ⚠️ **动手前需要明确同意**：`stack_arena` 在 `meta_execution_context.hpp` 里，属于
  运行时基础件。按 `AGENTS.md` 规则 2 的要求（说明原因、影响和替代方案，得到同意后
  再动），阶段 2 开始前单独过一遍这个改动，不在阶段 1 顺手改。
- 规格估算（非测量值）：MaxConnections = 64、连接栈 32 KiB、保护页 4 KiB，
  约 2.3 MiB 栈 + acceptor 栈，arena 取 4 MiB 起步；实测后再调。

### 7. 异常与关闭

- **fiber 体内不抛异常，错误走 `std::expected`。** wire 解码、写回和 TSAR 访问一律用
  `try_view` / `try_initialize` / `try_at` / `try_destroy_range`，`range_error` 直接
  映射成连接层记账与关连接。原因：Win64 的 SEH 分发器在**抛出者自己的协程栈**上要吃掉
  8–18 KiB，`min_stack_for_exceptions` = 24 KiB，32 KiB 的连接栈没有这个余量；
  Clang/GCC 的函数帧差异很小，大头在抛出时刻（数据见 README「Fiber 中的无异常接口」）。
- 如果 fiber 体内确实抛了：`fiber_control::run()` 截住存 `failure_`，`resume()` 在
  reactor 栈上重抛，reactor 捕获后只关该连接、计数，其它连接不受影响——这是兜底，
  不是控制流；调用前用 `throw_fits_on_this_stack()` 判断余量。
- **不要用值 yield 做 reactor 协议**：`resume_with<T>` 必须与 `yield_for<T>` 的 `T`
  精确匹配，否则抛 `logic_error`；reactor 只持有 `fiber_control&`，静态上不知道 `T`。
  统一用无值 `yield()`。
- fiber 体内**禁止**：阻塞 syscall、同步等待、跨 `yield()` 持有可能被其它 fiber 争用的锁。
- 销毁 fiber 前必须 `finished()` 为真；未完成就销毁等于漏栈（阶段 2 还会漏池块）。
- 小栈：低于 `min_stack_for_exceptions` 的栈上抛异常会“记录后终止”，业务异常不可依赖；
  连接栈 32 KiB 起步，aarch64 比 Win64 宽裕，但仍不用 4 KiB 做业务栈。

### 8. 多线程边界

- 单线程：属主不变，`fiber_control` 的属主检查会拒绝跨线程 `resume()`（`logic_error`），
  这是安全网，不是可用路径。
- 阶段 3：每线程一个 reactor + 独立 owned arena；连接迁移用
  `release()` / `handoff_to()` / `claim()`；arena 不是线程安全的，交接期间只能有目标
  线程操作它（`meta_execution_context.md` 已写）。不要共享 slot 数组。

### 9. 与现有示例的关系

| 现有代码 | 处理 |
|---|---|
| `examples/wire_socket_smoke.cpp`（Boost.Asio 回环） | 保留不动；新示例复用其 32 字节大端帧定义与 `meta_wire_iterator` 用法 |
| `execution.cpp`（Windows 线程型 fiber 集成演示） | 不动 |
| `examples/fiber_socket_smoke.cpp` | **已实现**（Linux/epoll；Windows 编译为提示桩），见「实施记录」 |
| `AGENTS.md` 验证清单 | 已加入该示例（Linux，`-pthread`） |

与 AGENTS.md 规则 8 一致：fiber 体内就是普通运行期业务代码（校验、解码、写回、
计数在一个函数里闭环），reactor 层不做类型魔法。

### 10. 阶段划分

| 阶段 | 内容 | 验收 |
|---|---|---|
| 1 | ✅ 示例：accept + 回环 echo + `meta_wire_iterator` 解 32B 帧 + 超时；固定并发上限；连接结束后 `restart_with` 复用槽位 | 本机 aarch64 实测通过（single/concurrent/fragmented/timeout/churn），见「实施记录」 |
| 2 | ✅ 槽位复用 `restart_with` + 1000 次建销压测；修掉 timer 堆满静默丢超时的缺陷（见 §5） | 1000 次后 `arena.used()` / fd / accepted 全部稳态，`timer_dropped = 0` |
| 3 | 多 reactor / 线程、Windows 后端（WSAPoll/IOCP）、socket 选项（NODELAY/keepalive） | 另行设计 |

## 验证计划

条件：Ubuntu 24.04 proot / aarch64 / GCC 16.2.0；编译选项
`-std=c++23 -Wall -Wextra -pedantic-errors`。除特别说明外，验收只看行为正确性；
运行期吞吐只记录、不设门槛（`08_decisions.md` D19 的度量口径不适用于运行期示例）。

1. **回环 echo**：客户端发 32B 帧，服务端 fiber 解帧 → 改 `value` → 编码回传，客户端逐字节核对。
2. **并发交错**：两条连接同时发帧，验证 fiber 切回正确、无串话。
3. **分片**：客户端按 1 字节/次发送，服务端必须跨多次 `recv` 拼完整帧。
4. **部分写**：服务端写缓冲压小（如 8B），验证 `EPOLLOUT` 等待与剩余字节续写。
5. **超时**：连上不发数据，服务端在 deadline 后关连接。
6. **异常隔离**：某连接 fiber 内 `throw`，reactor 捕获并关闭它，另一连接继续正常收帧。
7. **无异常路径**：16 KiB 小栈 fiber 里只用 expected 入口（`try_initialize` / `try_at` /
   `try_destroy_range`），`throw_fits_on_this_stack()` 为 false 也照常工作、不产生异常；
   `execution_context_smoke` 的 `check_expected_path_in_fiber()` 是基线。
8. **建销与资源（阶段 2）✅**：32 次预热 + 1000 次建销；`arena.used()` 保持有界
   （实测 110 592 → 110 592 字节），`/proc/self/fd` 回到基线（6 → 6），
   `accepted` 增量 = 1000，server 析构后进程 fd 4 → 4，槽位全部归还，
   `timer_dropped = 0`。
9. **静态检查**：`tools/check_rules.sh` 对新增行无硬违规；`epoll_create1` 可用性已在本机
   实测（返回合法 fd）。

## 实施记录（2026-12-13）

### 阶段 1：示例、编解码与平台隔离

- **代码**：`examples/fiber_socket_smoke.cpp`（855 行，零第三方依赖）。
- **构建/运行**：
  ```sh
  g++ -std=c++23 -O2 -I. -pthread examples/fiber_socket_smoke.cpp -o fiber_socket_smoke
  ./fiber_socket_smoke
  ```
- **环境**：Ubuntu 24.04 proot / aarch64 / GCC 16.2.0（conda-forge）、clang 20.1.2、
  Linux 6.6。除 `-O2` 外还跑了 `-O0`、clang 构建与 UBSAN（`-fsanitize=undefined`）。
- **实测**（同一台机器，连续 5 次无抖动）：
  - single：23.5 → 24.5，整帧逐字节相等；
  - concurrent：2 条连接交错，各自正确；
  - fragmented：帧拆成 9 + 23 字节两次发送，服务端拼回；
  - timeout：空闲连接在 400 ms 被服务端关闭（测得 400/401 ms）；
  - churn：20 条顺序连接，arena 用量不变（GCC 16.2 `-O2`：110 592 → 110 592 字节；
    UBSAN `-O1`：73 728 → 73 728 字节。两者数值不同是因为慢构建下并发连接落槽位的
    时序不同，判据是"前后不变"）；
  - UBSAN（**alignment 检查全开**）：0 个 runtime error——wire/aligned 两条线都不产生
    未对齐 typed 访问；
  - 严格对齐目标模拟：`-DMETA_IOSTREAM_ALLOW_UNALIGNED=0` 编译**并运行**通过，
    说明编解码不再依赖目标支持未对齐访问（不再需要 packed 视图那条目标相关逃逸）。
- **与设计的两处实施偏差**：
  1. acceptor 是独立 fiber，但只做 `accept4` 并把 fd 放进待处理环；**槽位分配和第一次
     `resume()` 在 reactor 上下文做**——`restart_with`/`emplace` 会分配，放进 fiber 体内
     就违反「fiber 体内不抛异常」；顺带避免了从 acceptor fiber 里嵌套 resume 连接 fiber。
  2. wire ↔ native 的编解码用 **`meta_pipe::fork`**：一条 source 流，decode 主线
     `meta_wire_iterator` 按字节读（`bit_cast` + `byteswap`），支线
     `meta_aligned_iterator` 把值写进 `alignas(8)` 的 40 B 原生帧；encode 反过来
     （主线 aligned 读、支线 wire 写）。两条线共享同一个 index 帧。
     这样 **wire 侧从不形成未对齐 typed 引用，native 侧只做对齐访问**：没有 UB，
     也不依赖目标是否允许未对齐访问。代价是每个槽位多一块 40 B 原生帧（对齐基址由
     `alignas(native_frame_align)` 保证），而不是拿 32 B wire 缓冲直接当视图。
- **平台隔离**：整个文件在 `#if defined(__linux__)` 内；Windows 用
  clang 20 `--target=x86_64-w64-windows-gnu` 交叉编译只编出提示桩（rc=0）。
  x86-64 Linux 的**运行**未在本机验证（设备只有 aarch64），只验证了编译路径。
- **未覆盖**：阶段 2 的 1000 次建销与 fd 计数检查、阶段 3 的多 reactor / Windows 后端。


### 阶段 2：1000 次建销 + 资源稳态

- 示例新增 `stress_churn`：32 次预热 → 记录 fd / arena / accepted 基线 → 1000 次
  “连接 → 一帧往返 → 关闭” → 轮询到三者连续 100 ms 回到基线（5 s 超时）。
- 实测（Ubuntu 24.04 proot / aarch64；除注明外 GCC 16.2.0 `-O2`）：
  - 1000 次建销 **152 ms**（UBSAN `-O1` 144 ms、clang 20 `-O2` 151 ms、GCC `-O0` 160 ms）；
  - `accepted` 增量 = 1000；`fd` 6 → 6；`arena` 110 592 → 110 592 字节
    （= acceptor + 2 个槽位的栈，churn 期间不再增长）；settled = 1；
  - server 析构后进程 fd 4 → 4（监听 / epoll / 连接 fd 全部归还）；槽位全部回到空闲栈；
  - 连续 5 次运行无抖动。
- **压测暴露并修复的缺陷**：首版 timer 堆（容量 512、惰性取消）在快速 churn 下被
  “已失效但未到期”的条目塞满，1000 次里静默丢弃 658 条超时。修复：堆满时先压紧
  （只保留当前有效等待，每槽 ≤ 1 条）再插入；修复后 `timer_dropped = 0`，并把它作为
  断言加入 smoke。这是压测发现的真问题，不是可选项。
- 仍未覆盖：阶段 3 的多 reactor / Windows 后端；x86-64 的**运行**验证（本机只有 aarch64）。


## 待定

- 栈池实现形态：侵入式空闲链（块内写 next，需在布局里预留）vs 固定容量数组位图；
  空闲页是否 `madvise(MADV_DONTNEED)` 还给内核。
- acceptor 是否保留为独立 fiber（本文倾向保留，模型统一）。
- 是否把 reactor 抽成 `fiber_socket.hpp`：阶段 1 只放示例，至少两个示例复用后再抽。
- Windows 后端选型（WSAPoll 语义接近但无 level-triggered 概念；IOCP 与 fiber 的接法不同）。
- 背压与写缓冲上限策略；慢客户端是否直接断开。
- 定时器精度与真机功耗（proot 不敏感，Android 真机上 `epoll_wait` 长超时的影响待测）。

## 关联

- [meta_execution_context.md](../meta_execution_context.md)：fiber 语义、异常、跨线程交接、栈区间
- [examples/execution_context_smoke.cpp](../examples/execution_context_smoke.cpp)：fiber 用法与 AArch64 实测
- [examples/wire_socket_smoke.cpp](../examples/wire_socket_smoke.cpp)：32 字节大端帧与 Asio 回环
- [design/08_decisions.md](08_decisions.md)：D20–D23 对应本设计的取舍与复用方案
- [design/07_plan.md](07_plan.md)：施工顺序与验收清单的既有口径
