# meta_looper

C++23 纯头文件的**编译期循环 / 状态机**框架：一轮循环由"元生成 + 元接收"驱动，用四个监控窗口
（`pre_gen_exec` / `post_gen_exec` / `pre_rec_exec` / `post_rec_exec`）把用户的条件函数嵌进去，
阶段推进、index 记账、计时器递减与压制全部由 looper 自己的 flags 完成。

## 文件

| 文件 | 作用 |
|---|---|
| `meta_states_looper.hpp` | 引擎：门位（gates）、计时器、四个监控窗口、阶段推进与轮尾记账 |
| `meta_states.hpp` | 公开层：门位、窗口号、计时器、`states_executor` / `make_condition`、`run` / `looper` |
| `meta_core64.hpp` / `meta_loop64.hpp` | 两个控制字的位域、指令与握手，以及四窗口单步 |
| `meta_ios.hpp` | 最终 API 门面：单向聚合状态、组件、流控制、管道和组合算法 |
| `meta_stream64.hpp` / `meta_stream_control.hpp` | 指令构造、流停止规则及 `stream_states_co` / `stream_run`，不依赖管道 |
| `meta_stream.hpp` | 管道：`meta_pipe` / `all_to` / `run`（实现；由 `meta_ios.hpp` 统一公开） |
| `meta_stream_algorithms.hpp` | 管道组合：`transform` / `filter` / `take` / `fold` / `collect` |
| `meta_iostream.hpp` | 基于元对象协议的输入流、输出流及对齐迭代器 |
| `type_safe_aligned_iterator.hpp` | 类型安全的对齐字节缓冲迭代器与逐槽布局生成器 |
| `meta_abi_range.hpp` | 非拥有 ABI 协程栈布局：固定 16 字节对齐、寄存器槽、启动返回帧及 Windows shadow space；支持 x86/x64、AAPCS、RISC-V，参见 [布局与切换协议](meta_abi_range.md) |
| `meta_function_binder.hpp` | `function_binder`：参数栈 = `type_safe_aligned_range`，无堆分配；`bind` / `bind_as` / 成员函数绑定 |
| `meta_shared_series.hpp` | 独立共享参数栈原型：`link_shared`、按编译期区间取参的 binder；新旧 series 均可用 `series_initialize` 直接初始化空槽位。参见 [实验与测量](examples/shared_series.md) |
| `meta_function_series.hpp` | `function_series`：多段 binder（连续 aligned_range 缓冲与偏移表）+ 返回值 aligned_range 缓冲；`link_f` / `series_bind` / `series_cat` / `_continue` / `drive` / `for_each` / `for_each_forward` / `run_loop`；`series[I]` 运行期子链视图 |
| `winapi_series.hpp` | 可组合 WinAPI series：module / register / create / show / message loop，`window_series` / `window_loop_series` |
| `winapi_ui.hpp` | 组件化 UI：默认绑定组件、标准控件、`place` / `with_child` / `run`；参见 [组件用法](winapi_ui.md) |
| `meta_objects.hpp` | 元对象协议：`meta_object` / `meta_states_object` / `meta_ret_object` / `meta_empty_o` / `flags_operator`（u64 或 `segment_bank` 载体） |
| `meta_invoke_protocols.hpp` | `meta_invoke` / `invoke_if` 等调用协议 |
| `meta_utilities.hpp` | `exp_list`、`exp_select` / `exp_select_from`、`take`、`exp_size`、`length_*`、`value_is` 等基础件 |
| `meta_debug_type_name.hpp` | 调试用可读类型名：`type_name<T>()`（constexpr）、`META_TYPE_NAME` / `META_SHOW_TYPE` 宏、`demangle`（还原 `typeid().name()`） |
| `meta_execution_context.hpp` | 手写换栈的运行时上下文：换栈实现在 `assemble/`（SysV x64 / AAPCS64 / Win64 GNU as / Win64 MASM 各一份，头文件不依赖 naked 函数）；`swap_context` / `stack_arena` / `fiber`，在真正的 CPU 栈上任意点挂起，`restart_with` 换入口复用同一块栈；参见 [运行时执行上下文](meta_execution_context.md) |
| `fiber_socket.hpp` | Linux epoll 单线程 reactor：固定连接槽、`EPOLLONESHOT` 等待、超时堆与 connection fiber 复用（`restart_with`）；参见 [fiber socket 设计](design/10_fiber_socket.md) |

`meta_stream` 的部分在本仓库里只保留管道（`meta_stream.hpp`）：它不再把
`(To, From)` 塞进一个 meta object。管道在扁平的节点槽和模板参数之间传递状态，
每轮对节点做一次 fold，不经过 MTO/MSO 的 payload。

`meta_ios.hpp` 聚合执行入口、元对象流、流控制、管道和组合算法。
`meta_iostream.hpp` 可单独包含；`meta_stream.hpp` 可直接使用，不依赖 `meta_ios.hpp`。
looper 与 pipe 共用四窗口单步、值面指令和计时器，但各自独立调度。
管道传递上游死亡事件并处理 emit/flush，节点条件决定何时停机。TSAR 使用自己的布局生成器
产出偏移；binder / series 在对齐布局之上实现参数和返回值缓冲。

## 用法

```cpp
#include "meta_ios.hpp"

struct select_second {
  template <meta_states::u8 Window, meta_states::u64 L, meta_states::u64 U,
            meta_objects::meta_object_t Obj>
  static constexpr meta_states::u64 value = [] {
    using namespace meta_stream64::ops;
    if constexpr (Window == meta_states::post_rec_exec)
      return with_obs(yield(U), meta_core64::lw::pos_v(L) == 1);
    return yield(U);
  }();
};

constexpr unsigned observed() {
  using loop = meta_states::run<meta_ios::stream_states_co<select_second>,
                                meta_ios::transform<identity_fn>,
                                meta_iostream::index_sequence_istream<3>>;
  unsigned calls = 0;
  loop::for_each([&](auto stream) {
    static_assert(stream.index() == 1);
    ++calls;
  });
  return calls;
}

static_assert(observed() == 1);
```

条件是值面函数 `value<Window, L, U, Obj>`，返回新的 **user word**。窗口号是 0..3，
`L` 是引擎维护的 looper word（门位、窗口、计时器目标和计数、16 位位置），
`U` 是用户字（低 16 位 `MAIL` 指令、高 48 位 `USER`）。条件不返回 `L`，也不是
`meta_states_object`；独立条件用 `meta_loop64::window_condition<Seed, Fn>` 装载。
窗口函数还可声明 `u64 memory[N]`（静态 `constexpr` 或默认可构造成员数组），改用五参
`value<..., u64 Memory>` 与 `memory_value` 钩子；入口读取该数组作为初始内存，
`value` 只看到当前选中段，
换段用 `EXT.MEM.SEL`；修改指令用段号、段内字节偏移和位宽寻址。结果视图
（`run::type` / `for_each` 的 `stream`）用 `memory_bank.segments[i]` 暴露完整内存，
`memory_value` 是当前选中段值，详见
[looper 使用手册 §5.2](meta_states_looper.md)。
looper 内部另有第三状态字 `X`（8 个 8 位寄存器，或 4 个 16 位 H/L 寄存器），窗口函数
不能读取它；`LDIW` 双字立即数装载和 `MOVSB` / `MOVSB.BATCH` 可按 `X` 中的指针在
窗口内存间复制字节，详见手册 §5.4。
若按窗口号写特化，使用 `meta_states::states_executor`，未定制的窗口可继承 `ret_origin<Window>`。

### 执行契约

- 一轮按 `pre_gen` →（推进）→ `post_gen` → `pre_rec` →（接收）→ `post_rec` 执行。
  `G_FINISH` 截断本轮后续窗口：在 `pre_gen` 截断也不推进，在 `pre_rec` 截断仍可接收。
  停止由 `G_CONTINUE` 控制；清总闸和截断握手是两回事。
- 普通 looper 从结束窗口的有效门位采样 `OBS` 和 `CONT`；通常是 `post_rec`，提前截断
  则取截断窗口。在 `post_rec` 清掉其中任一位可保留接收结果而不触发回调。
  `for_each_forward` 仍按 `pre_rec` 的 `G_CONSUME` 消耗实参，即使该轮不回调；
  未执行到 `pre_rec` 时才用结束窗口的 `G_CONSUME`。
- `G_FORWARD` 默认关闭，不交换生成器与接收器。每轮最后一个最终置位的窗口提交一个产物；
  `for_each` / `for_each_void` 把本次遍历已提交的所有产物放在实参之后传入，每次以
  `meta_produce_t<Obj>{}` 构造。方向由 `FLAGS.forward_direction` 控制：0 追加到产物序列
  末尾，1 前插到开头（`GATES` 指令 A8 置位型设置）。两个 `for_each_forward*` 入口不受影响。
- 轮尾递增 16 位位置一次（到 `0xFFFF` 后无条件停机、不回绕）、递减两个 `u8` 压制计时器，
  并清除 `G_FINISH` 和 `G_FORWARD`。
  `set_suppression_timer<Bit>(U, count)` 生成指令，自动使用第一个空槽；
  压制立即作用于门位，`G_FINISH` 不受压制。
- 值面条件观察整个 `Obj`。类型面调用另走 `meta_object_invoke`：MSO 接收器观察完整对象，
  普通接收器按对象协议接收产物。详见 [元对象协议](meta_objects.md)。

## Stream Conditions

通用 looper 不自动判断流结束。`meta_ios::stream_states_co<Fn, Seed>` 将用户窗口函数
与流规则组合，默认 `Fn` 请求默认门位，默认 `Seed` 为零。包装器先检查流终止条件，
未终止时才调用 `Fn` 并应用其余流规则：
普通已初始化生成器的首轮保留现值，空源不推进，`post_gen` 检查生成器产物的 `eol`；
无生成器时还在 `post_rec` 检查接收器产物的 `eol`。规则触发时可把用户指令改写成 `GATES`。
`meta_timer_object` 则通过 `::timer::value` 在各自的 **pre** 窗口判断耗尽，避免再次推进已耗尽对象。

流包装器的状态位位于 looper word 的 `FLAGS` 低 6 位（L bits 48..53）；`USER` 相对
bits 0..15（整个 `U` 的 bits 16..31）保留给整轮计划或接收标记。
只有通过 `balloc` / `window_balloc` 分配的位才保证不被流条件改写。
`meta_stream64::balloc<T>(occupied_mask)` 可在完整 `U` 字中分配避开保留位的连续字段；
传 `bit_scope::pipe` 还会避开 pipe 位，详见 [流状态说明](meta_states_looper.md#13-可运行的有限流示例)。
窗口函数内要动态申请 U 位时，可把窗口内存的一段用作占位 bitmap，调用
`window_balloc<T>(Memory)` 并用 `window_balloc_commit` + `memory_value` 回写，
无需手写 occupied_mask（手册 §5.3）。
`meta_ios::stream_run<Receiver, [Generator], Args..., [Condition]>` 将满足 `window_condition_t`
的末尾参数当作显式条件，原样使用其种子。流状态由 `stream_cond64` 的
`seed_looper_flags` / `round_entry_looper` 钩子写入 `L.FLAGS`；例如可写
`stream_run<Receiver, stream_states_co<Fn>>`，不必写 `meta_empty_o` 占位。
不存在独立的 128 位载体或高字计时器保留区。
详细布局、计时器和预置门位见 [looper 使用手册](meta_states_looper.md)。

## 上层组合

包含 `meta_ios.hpp`；全部适配器位于 `meta_ios`，不要求用户拼保留位：

| 适配器 | 契约 |
|---|---|
| `transform<Fn>` | 每次接收输出 `meta_invoke<Fn, Input>`，Fn 是一元元函数 |
| `filter<Pred, Receiver>` + `filter_con<Advance=false>` | 只对实际收到的输入调用一元 Pred；不通过时不更新内部 Receiver，也不发射，源仍推进 |
| `take<N, Receiver>` + `take_con<Advance=false>` | 最多实际接收 N 次；计数属于 receiver 的独立 u64，不使用轮数或调度器 position |
| `fold<Initial, Fn>` | 以 `meta_invoke<Fn, State, Input>` 累积；每次接收仍输出当前累计结果 |
| `collect<List=exp_list<>>` | 保留到达顺序及 List 模板，将每个产物作为一个元素收集（不自动展开列表） |

显式条件放在源的第一个节点时须设 `Advance=true`，中间节点保持默认 false。
filter / take 必须显式指定 Receiver；只需逐项透传时可用 `transform<identity_fn>`。
Receiver 须为已初始化、按 payload 接收的非 MSO 元对象；
MSO 的“接收完整对象”协议不能由这些 payload 包装器模拟，约束会拒绝它，
此类需求应直接使用原生 MSO 节点/自定义条件。产物按 Receiver 协议投影给下游，
内部 `::type` 保存包装状态。filter 在接收边界惰性调用 Pred，通过才更新 Receiver，
并在 post_rec 按接收结果决定 emit；上游空转时不调用 Pred，也不消耗下游限额。
take 的内部 `::type` 保留限额和 Receiver 状态。第 N 次接收后仍可发出最后一个值；
后续窗口 `pre_rec` 发现限额为零才停止该节点，不保证立即停止整个管道或阻止上游继续推进。
`N=0` 在首次 `pre_rec` 就拒收。过滤空转不消耗限额；源先结束则保留已经接收的部分。

```cpp
#include "meta_ios.hpp"

struct doubled {
  template<class T>
  using apply = std::integral_constant<std::size_t, T::value * 2>;
};
using result = meta_ios::meta_pipe<meta_iostream::index_sequence_istream<3>>
    ::all_to<meta_ios::transform<doubled>>
    ::all_to<meta_ios::take<2, meta_ios::transform<identity_fn>>,
             meta_ios::con<meta_ios::take_con<>>>
    ::run<meta_ios::collect<>>
    ::type::to_t;
static_assert(std::is_same_v<result, exp_utilities::exp_list<
    std::integral_constant<std::size_t, 0>, std::integral_constant<std::size_t, 2>>>);
```

只需要向下游发一次最终累积值时，将 fold 配合 `wait_for_end_con`（源节点使用
`wait_for_end_advance_con`）延迟到死亡时 flush。

组合行为见 [stream_algorithms64_test.cpp](test/stream_algorithms64_test.cpp)：
覆盖过滤后的回调次数、变换、限额、收集、折叠与稀疏输入。

## Pipe（meta_pipe）

`meta_pipe` 自己就是 looper：状态是一组扁平 slot，每轮做一次 fold；中间段不再
塞进 MTO/MSO，每段是一个 `(rec, con)` 节点，`con` 只控制自己这段的流程。

```cpp
#include "meta_ios.hpp"

using pipeline = meta_ios::meta_pipe<meta_iostream::index_sequence_istream<3>>
    ::all_to<meta_ios::transform<identity_fn>>
    ::run<meta_ios::collect<>>;
static_assert(exp_utilities::exp_size<pipeline::type::to_t> == 3);
```

`meta_aligned_iterator` 描述的是**内存布局**（每格按 alignof 对齐，`get/emplace`
返回引用、要求缓冲区里已经有一个本机表示的 T）。读"已知的网络数据布局"用
`meta_wire_iterator`：布局默认 packed，端序是**协议**参数，机器端序只影响读写时
要不要 `byteswap`，不影响任何偏移。

```cpp
#include "meta_iostream.hpp"

using wire = meta_iostream::meta_wire_iterator<>;  // packed + 大端
using field = meta_invoke<wire, std::uint16_t>::type;
constexpr std::byte bytes[] = {std::byte{0x12}, std::byte{0x34}};
static_assert(field{}.read(bytes) == 0x1234);
```

- 偏移递推与 `meta_aligned_iterator` 完全相同（`advance_t` 只是加法）：端序不改变布局。
- `read` / `write` 按值 + `std::bit_cast` 字节拷贝，不构造对象、不要求缓冲区对齐。
- 端序与 `std::endian::native` 不同时编译期 `std::byteswap`；`float/double` 先
  `bit_cast` 到同宽整型再翻，枚举按底层类型翻，字节串/数组不翻。
- wire 布局没有尾部 padding，`field_size` 那套对齐收尾只适用于内存布局。
- **弱对齐 CPU**：`meta_wire_iterator` 的 `read`/`write` 只做字节拷贝（`std::bit_cast`），
  从不构成未对齐引用，所以在 strict-align 机器上也安全。而 `meta_aligned_iterator` /
  `type_safe_aligned_range` 在 `Alignment < alignof(T)`（典型是 packed=1）时会产生未对齐
  访问；库用 `META_IOSTREAM_ALLOW_UNALIGNED` 判断目标是否允许（x86/x86-64/arm64/
  ARMv7+UNALIGNED/ppc/s390 默认允许），不允许时直接 `static_assert` 报错，而不是运行时
  fault。确知目标能撑就 `-DMETA_IOSTREAM_ALLOW_UNALIGNED=1`。

`examples/wire_socket_smoke.cpp` 演示 Boost.Asio 回环 TCP：服务器发
一帧 32 字节的 packed/大端协议帧（`magic u32 / version u8 / kind u8 / flags u16 /
device u32 / timestamp u64 / value double / length u32`），客户端用
`meta_wire_iterator` 在 looper 语境里解码、改一个字段再编码回传，服务器再解一遍核对。
同一个 `Ty...` 下 `field_size<1, ...>()` 是 32（packed），`field_size<0, ...>()` 是 40
（alignof 布局），测试里两个都有断言。

`examples/fiber_socket_smoke.cpp` 是同一协议的**零依赖 epoll + fiber** 版本：单线程
reactor 在 `fiber_socket.hpp` 里，accept 和每条连接各跑一个换栈 fiber，固定槽位数组 +
`restart_with` 复用栈；示例只保留协议编解码和连接业务。设计与边界见
[design/10_fiber_socket.md](design/10_fiber_socket.md)。

### Benchmark

以下是此前在 `bench/wire_decode_bench.cpp` 记录的基线，不代表当前提交复测结果。
基准无第三方依赖（`chrono` + `DoNotOptimize`）：32 字节帧 ×
65536，7 种路线各跑 25 次取最小值。`g++ -std=c++23 -O2 -I. -o bench_wire
bench/wire_decode_bench.cpp`。

| 方案 | ns/帧 | vs 手写 | .text |
|---|---|---|---|
| D 手写单程（memcpy+bswap → native struct） | 3.606 | 1.00× | 128 B |
| A `meta_wire_iterator` 只解码 | 3.610 | 1.00× | 192 B |
| B 单循环两游标（wire + `slot_at<>`） | 3.606 | 1.00× | 128 B |
| C **fork**（wire 主线 + aligned 支线） | 3.606 | 1.00× | 128 B |
| E 两趟（先 packed struct 再转 native） | 5.864 | 1.63× | 160 B |
| F `#pragma pack(1)` 原地读（未对齐/UB） | 3.606 | 1.00× | 128 B |
| G 只求和（地板） | 0.444 | 0.12× | — |

（小端主机、协议大端；协议本身小端时同理，E 仍然 1.69×。）

结论：`fork` 与手写单程**完全同速同体积**，抽象零成本；两趟方案才是真代价；
`packed` 原地读并没有比安全版更快（所以没必要冒 UB 的险）。注意这是热缓存、
32 B/帧的访存受限场景，G 与 A/C 的 8 倍差距就是解码本身的开销。

### 节点内部：fold、事件位与结算

- `all_to<Rec[, Con]>` 追加一段；`run<Rec[, Con[, Main]]>` 可追加最后一段，
  已经建完链则用 `run<>`。`con<C>` 和 `main_con<M>` 是可选包装，也可直接传相应类型。
  默认只有主线第一个节点推进源；自定义 `node_con<Fn, Advance, StopOnUpstreamEnd>`
  的 `Advance` 默认是 `false`，`StopOnUpstreamEnd` 默认是 `true`。
- 节点各持有自己的 `L`、`U` 和接收器。每轮从源向输出 fold，`HAS_VALUE` / `DIED`
  传递发射与死亡事件。上游本轮没发值时，下游仍执行窗口，默认不接收、不观察。
  `pre_rec` 显式设置 `REC` 仍调用接收器，但不会因该次调用而发射；
  结束窗口显式设置 `OBS` 也不会因缺少新输入而被清掉。
  条件可通过 `meta_ios::pipe_upstream_died(U)` 读取只读的 `DIED`（`USER` 相对 bit 45）。
  默认条件在 `post_rec` 响应该位并停机，因而同轮冲刷出的值仍有机会在 `pre_rec` 接收。
  设 `StopOnUpstreamEnd = false` 后，由 `Fn` 自己决定是否继续。
  `G_FINISH` 仍是节点四窗口单步的截断位，不是上游死亡通知。
- `PIPE_EMIT`（`USER` 相对 bit 46）允许有产物的存活节点正常发射，`filter` 可关闭它。
  `PIPE_FLUSH`（相对 bit 47）允许节点死亡当轮发射已有产物；
  `wait_for_end_con<>` 用它延迟到结束，若该节点还要推进源则用 `wait_for_end_advance_con<>`。
  发射控制下游的输入，与回调不是同一判定。
- `for_each` / `for_each_forward` 观察主线末节点：无输入时通常不观察，但收到上游的
  flush 时可在上游死亡当轮回调，除非用户 Fn 或流规则本身已经清掉 `CONT`。
  `::type` 和回调均提供 `pipe_view`，包括
  `to` / `to_t` / `from` / `from_t` / `index()`。
- main 实现 `template <u64 Bitmap, class Out> static constexpr bool cont`。
  启动前 `Out` 为 `void`，每轮后传入当前输出对象；默认主线节点位图为零时停机。
  main 不返回 flags；轮次和存活位图由引擎负责。寄存器保存 `PHASE`（0..7）、
  `REMAINING`（8..15）、`POS`（16..47），节点存活位图另用一个 `u64`。

### fork：一条源、主线与支链

```cpp
#include "meta_ios.hpp"

using p = meta_ios::meta_pipe<meta_iostream::index_sequence_istream<3>>
    ::all_to<meta_ios::transform<identity_fn>>
    ::fork<meta_ios::collect<>>
    ::run<>;
static_assert(p::type::forked);
static_assert(p::type::main_t::value == 2);
static_assert(exp_utilities::exp_size<p::type::branch_t> == 3);
```

主线推进一次源，支链共享这一轮的源帧；`fork` 之后写的 `all_to` 接在支链上。
回调可用 `s.main()` / `s.branch()` 构造两端的产物视图，类型分别为 `main_t` /
`branch_t`（由 `meta_produce_t` 得到）。未 fork 时 `branch_t` 为 `void`。
主线和支链合计最多 64 个节点；逐轮续跑由主线的存活位与 main 决定，
支链不会单独使管道继续。

### 对齐范围接口

以下说明的是布局 API。GCC 13/14 上 `meta_istream` 的产出不符合预期；
依赖该流生成布局的示例可能在 `field_size` 或 `aligned_offset_stream` 处编译失败。
版本说明见[编译示例](#编译示例)。

布局的对齐边界是第一个模板参数（与 `meta_aligned_iterator<Alignment>` 一致）：
`0`（默认）每格按 `alignof(Ty)` 对齐、末尾按最大类型对齐收尾；给 2 的幂则所有
槽位统一用这个边界，`1` 就是 packed（线上/文件格式，没有 padding）。

```cpp
static_assert(field_size<0, char, int, double>() == 16);  // 内存布局
static_assert(field_size<1, char, int, double>() == 13);  // packed
type_safe_aligned_range<1, char, int, double> packed{buf};  // 直接写 array::data()
```

`initialize(range, ...)` / `begin` / `end` / `rbegin` / `rend` 都跟着 range 的
Alignment 走，不需要另外传参。

槽位类型可以写引用：`type_safe_aligned_range<0, int&, double const&>` 会被
`stored_type_t` 归一化成 `std::reference_wrapper<int>` /
`std::reference_wrapper<double const>`，布局、偏移表、掩码、流一律按 wrapper 计算。
这只是一层**类型**归一化，值层面不做隐式包装：`initialize(range, ...)` 里仍然要
写 `std::ref(x)` / `std::cref(x)`，读的时候用
`static_cast<std::reference_wrapper<T>&>(*it).get()`，或者直接
`os << *it`（wrapper 会隐式转回 `T&`）。反向不支持：`const&` 槽位不能用 `>>`
写回，含 const 引用的列表整体 `>>` 也会编译失败。

（`initialize` 要和 `meta_objects::initialize` 消歧，调用时请写
`type_safe_aligned::initialize(...)`。）

槽位也可以是另一个 TSAR。子 range 的数据内联在父缓冲区中，不存储视图指针；
子槽起点同时满足父布局和子布局的边界，子槽内部保持自己的对齐规则。嵌套布局的
`Range::alignment` 是缓冲区起点及末尾填充使用的边界，`Range::bytes` 包含这些填充。
初始化按从左到右、深度优先的叶槽顺序传参，析构（含构造失败回滚）按反序。

```cpp
using child = type_safe_aligned_range<8, int, double>;
using parent = type_safe_aligned_range<4, child, int>;
alignas(parent::alignment) std::byte buffer[parent::bytes];
parent r{buffer};
type_safe_aligned::initialize(r, 10, 2.33, 2);
auto sub = r.get<0>();                 // 按值返回共享缓冲区的 child 视图
auto it = r.begin();
(*it).as<child>().get<0>() = 11;       // 与 sub 指向同一子槽
type_safe_aligned::destroy_range(r);
```

`at<child>(i)` 和 `try_at<child>(i)` 同样按值返回子视图（后者用 `std::expected` 包装）。
不能把子视图本身作为一个槽值赋给代理，子槽也不作为一个值参与 `<<` / `>>`；
应通过子视图访问叶槽。

槽位也可以是 C 数组类型 `T[N]`（多维数组递归支持）：布局按 `sizeof(T[N])` /
`alignof(T[N])` 推进；`get<I>()` / `at<Arr>(i)` 返回整个数组引用 `T (&)[N]`，
`try_at<Arr>(i)` 返回指向数组的 `T (*)[N]`；`initialize` / `try_initialize` 每个数组槽
仍只占一个参数（传该数组），`emplace` 与代理赋值逐元素拷贝，`destroy` 逐元素析构；
`operator<<` / `operator>>` 逐元素读写数组槽（空白分隔）。数组槽可以通过
`meta_aligned_iterator` 同一套 `seek_to` 实现编译期展开的常量偏移构造/析构。

#### 在 looper 中直接遍历对齐槽

`Range::generator` 是一个 `meta_ret_object`，按从左到右、深度优先的顺序逐次产出叶槽的
`seek_to` 游标，无需先生成偏移表。游标的 `value` 是相对外层缓冲区起点的字节偏移，
`align` 是叶槽在自身布局中的有效对齐，`get(data)` 接收外层缓冲区指针。
若需要逐个访问顶层槽（子 TSAR 作为一个槽，`get(data)` 返回子视图），改用
`Range::slot_generator`。两者不改变实际存储布局。

```cpp
using child = type_safe_aligned::type_safe_aligned_range<8, int, double>;
using range = type_safe_aligned::type_safe_aligned_range<0, char, child, int>;
using walk = meta_ios::stream_run<range::generator>;

void visit(range const& r) {
  walk::for_each_void([data = r.data()](auto stream) {
    auto cursor = stream.object();
    [[maybe_unused]] auto&& slot = cursor.get(data);
  });
}
```

上例是无独立生成器的单对象模式；需要独立接收器时也可以把游标放在 generator 槽，
并通过元对象调用协议将产物送给接收器。布局随对象推进，不占用条件的 `USER` 位域。

#### Fiber 中的无异常接口

以下入口均为 `[[nodiscard]] noexcept`，用 `std::expected` 返回错误，不用异常展开：

| 入口 | 成功结果与检查 |
| --- | --- |
| `Range::try_view(buffer)` | 返回不拥有缓冲区的 `Range` 视图；检查 `std::span<std::byte>` 的指针、容量（至少 `Range::bytes`）和对齐，不构造对象。 |
| `Range::try_initialize(buffer, args...)` | 做同样的检查，通过后才原地直接构造每个叶槽；每个叶槽一个参数，可能抛异常的构造在编译期拒绝。 |
| `range.try_at<T>(i)` | 返回指向活对象的 `T*`（若 `T` 写成引用则去掉引用），或按值返回子 range 视图；检查下标、类型和实际地址对齐，不拷贝槽值。 |
| `type_safe_aligned::try_destroy_range(range)` | 返回 `std::expected<void, range_error>`，检查指针和对齐后逆序析构；可能抛异常的析构在编译期拒绝。 |

所有错误的类型都是 `type_safe_aligned::range_error`。检查结果后用 `*result` /
`result->`，不要在 fiber 中用失败时会抛异常的 `.value()`。即使旧接口允许 packed
访问，无异常路径仍要求每个槽位实际地址满足其自然对齐；未对齐的 wire 数据应走
`meta_wire_iterator`。视图不拥有缓冲区，也不记录对象是否存活：从原始指针构造视图时，
容量仍由调用方保证；访问或析构前必须已完成构造。旧接口及其异常行为不变。
`execution.cpp` 演示如何在收到 `insufficient_storage` 后将更大的 span 交给 fiber 重试。

**为什么 fiber 里默认走这条路。** 异常在协程里是兜底，不是控制流：Win64 的 SEH
分发器运行在**抛出者自己的协程栈**上，实测要吃掉 8–18 KiB，`min_stack_for_exceptions`
取 24 KiB 作安全上界（见 [运行时执行上下文](meta_execution_context.md) 的「栈大小与异常」），
16–64 KiB 的连接 fiber 基本没有这个余量；Clang 与 GCC 的差别主要在**抛出时刻**的分发器
开销，函数帧本身差异不大（本机 clang 20.1.2 / GCC 16.2.0、aarch64、`-O2 -fstack-usage`：
含 `try/catch` 的访问函数 16 B / 32 B，`expected` 版本 0 B）。所以 fiber 体内的错误通道用
`std::expected`，`throw` 只留给最外层兜底；要确认当前 fiber 还有没有异常余量，用
`fiber_control::throw_fits_on_this_stack()`。

#### 运行期 `r[i]` / `at<T>(i)` 与编译期 `get<I>`

`type_safe_aligned_range` 同时是 range 和 tuple-like，三个入口分工明确：

```cpp
type_safe_aligned_range<1, u32, u8, u8, u16, u32, u64, double, u32> r{buf};

// 运行期下标：均匀的受检代理（按值返回，base/槽位号/偏移表），越界抛 index_exceed
auto p = r[k];                        // aligned_iterator_storage<Ty...>
double v = static_cast<double const&>(p);   // 槽位类型不符（或为空）时抛
r[7] = u32{99};                       // 代理也能直接写
size_t n = r.size();                  // 槽位数（编译期常量）

// 类型已知、下标仍在运行期：受检的精确类型引用
u64& timestamp = r.at<u64>(k);        // k 必须为 5，否则抛异常
r.at<u32>(7) = 99;                   // u32 有多个槽位，保留偏移查表

// 编译期下标：该槽位的精确类型引用，零检查（base + 常量偏移 + launder）
get<3>(r) = u16{0x1234};              // 就是 u16&
double d = r.get<6>();                // 成员形式

// 结构化绑定（tuple-like 协议：tuple_size / tuple_element）
auto& [magic, version, kind, flags, device, ts, value, length] = r;
```

`r[i]` 没有指定目标类型，不能随运行期下标改变静态返回类型，所以返回独立代理。
`at<T>(i)` 则由调用方指定 T，返回 `T&`：按现有类型位图匹配（允许加 const，不允许
去 const；引用槽位按 `std::reference_wrapper` 存储）。唯一匹配时先验证
`i == 静态槽位号`，再用常量绝对偏移访问，不加载运行期偏移表；多个匹配时沿用
`static_cast<T&>(r[i])` 的受检查表路径。T 在布局中完全不匹配时编译期拒绝。
异常类型与代理相同，优先级固定为 `index_exceed`、`null_pointer`、`type_not_safe`。
所有引用访问都要求相应对象已经构造，`at<T>` 不负责开始对象生命周期。

槽代理也支持运行时数值运算，右操作数必须恰好为 `std::uint64_t` 或 `double`：

```cpp
std::uint64_t increment = 2;
double sum = r[k] + increment;       // 内建数值槽位；结果统一为 double
r[k] += increment;                 // 原地写回，越界抛异常且不修改原值
bool greater = r[k] > increment;    // 比较保留整数精度和 NaN 语义
auto& exact = r[k].as<double>();    // 受检精确引用，类型不符抛异常
```

还支持 `- * /`、`-=`, `== != < <= > >=`，原有 `= value` 仍严格匹配槽位类型。
非算术槽位的数值操作、const 数值槽位的复合赋值会抛 `unsupported_operation`；
引用槽位不会自动解开 `reference_wrapper`。数值派发用静态操作表，不改变原地存储、
偏移表或 `get<I>()` 的零检查路径。精度、写回边界和首版范围见
[运行时类型系统](RUNTIME_TYPES.md)；基准入口为 `bench_hetero --runtime-only`。

`const` 是视图语义：`data() const` 本来就返回可写指针（与 `std::span` 一致），
所以 const range 上 `at<T>()` / `get<I>()` / 结构化绑定拿到的仍然可以是可写引用，
`tuple_element_t<I, const range>` 也仍是 `T`（不带 const）。

开销（见[异构内存 benchmark](#异构内存访问stdany--stdvariant--type_safe_aligned_range)）：
`get<I>` 与 native struct 同速（0.98–1.03×）；代理把槽位地址推迟到访问点再由
`base + offset_table[slot]` 解析，`switch` / 常量调用方会把偏移折成立即数，
`r[k]` 约 1.06× native（低于 `std::variant` 的 1.09×），`begin()` 后走 k 步 `++`
约 1.07–1.12×。位置在编译期已知时仍优先用 `get<I>`。
`slot_at<I>(r)` 仍然保留：需要**游标**本身（`address_of` / 在未构造的槽位上
`emplace` / `destroy`）时用它，`get<I>` 只给引用。

### 分块续跑（突破模板深度）

looper 和 pipe 分开执行分块续跑。looper 的 `META_STATES_LOOPER_BUDGET` 默认为 64，
可设为 1..256；driver 用单个 `u64` 的 `remaining`（bits 0..7）和 `phase`
（bits 8..15）控制分块，余量种子为 `Budget - 1`。续跑保留两字状态及当前接收器和生成器。
pipe 的 `META_PIPE_BUDGET` 也默认 64，可设为 1..255，每段续跑保留节点、源、寄存器与存活位图。
分块不改变回调次序或 `for_each_forward` 的消费规则。详见
[分块续跑与回调决定](meta_states_looper.md#19-分块续跑chunk-driver)。

## 异构内存访问：`std::any` / `std::variant` / `type_safe_aligned_range`

`bench/hetero_access_bench.cpp`。同一条记录（8 个异构字段
`u32,u8,u8,u16,u32,u64,double,u32`）用五种存法：

| 存法 | 形态 | B/记录 |
|---|---|---|
| native | `std::vector<native_rec>`（自然对齐） | 40 |
| any | `std::vector<std::array<std::any,8>>` | 128 |
| variant | `std::vector<std::array<std::variant<u8,u16,u32,u64,double>,8>>` | 128 |
| `range<1>` | 一块 `std::byte` + `type_safe_aligned_range<1, ...>`（packed） | 32 |
| `range<0>` | 同上但 `Alignment = 0`（自然对齐，与 `native_rec` 同布局） | 40 |

```sh
g++ -std=c++23 -O2 -falign-functions=64 -falign-loops=32 -I. \
    -o bench_hetero bench/hetero_access_bench.cpp
./bench_hetero --typed-only  # 只运行 G7
```

（65536 记录 / 25 次取最小，单位 ns/记录。）

**测量前提**：对齐开关不是可选的。同一份机器码换个地址会落在不同的 cache line /
BTB 槽上，实测能差 22%（不带对齐开关时，两个编译结果逐条相同的函数分别测出
1.59 / 1.29 ns）。加 `-falign-functions=64` 后同码不同址的差异降到 3% 以内，
所以下面只相信 >5% 的差值。

**G1 字段位置是编译期常量**（正常解码循环的形状）：

| 方案 | ns/rec | vs 地板 | ns/op |
|---|---|---|---|
| native struct | 2.878 | 1.00× | 0.360 |
| `std::any` + `any_cast<T>` | 3.209 | 1.12× | 0.401 |
| `std::variant` + `std::get<T>` | 3.090 | 1.07× | 0.386 |
| `range<1>` + `slot_at<I>` | 2.846 | 0.99× | 0.356 |
| `range<0>` + `slot_at<I>` | 2.823 | 0.98× | 0.353 |
| `range<1>` + `get<I>(r)` | 2.844 | 0.99× | 0.356 |
| `range<0>` + `get<I>(r)` | 2.823 | 0.98× | 0.353 |

**G2 位置是运行期值**（每记录读 1 个字段，k = i & 7）——这就是"运行时迭代器"：

| 方案 | ns/rec | vs 地板 |
|---|---|---|
| native `switch` | 1.332 | 1.00× |
| `range<1>` / `range<0>` `switch (k) → get<I>` | 1.302 | **0.98×** |
| `std::variant` + `std::get` | 1.501 | 1.13× |
| `std::any` + `any_cast` | 2.005 | 1.51× |
| `range<1>` `r[k]`（受检代理） | 1.669 | 1.25× |
| `range<0>` `r[k]`（受检代理） | 1.672 | 1.26× |
| `range<1>` 迭代器带下标构造 | 1.709 | 1.28× |
| `range<0>` 迭代器带下标构造 | 1.672 | 1.26× |
| `range<1>` `begin()` 后走 k 步 `++` | 1.784 | 1.34× |
| `range<0>` `begin()` 后走 k 步 `++` | 1.788 | 1.34× |

上表是旧代理实现（急切查偏移表）的历史数据。当前代理把槽位地址延迟到访问点解析，
`switch (k)` 分支里的偏移与类型位图可被编译器折成立即数：
Windows / GCC 16.2、`-O2 -falign-functions=64 -falign-loops=32` 复测（4096 记录）：

| 方案 | ns/rec | vs floor |
|---|---:|---:|
| native switch | 1.318 | 1.00× |
| `std::variant` switch | 1.440 | 1.09× |
| `range` `r[k]` / 迭代器带下标构造 | 1.392 | 1.06× |
| `range` `begin()` 后走 k 步 `++` | 1.416 | 1.07× |
| `range` `switch (k) → get<I>` | 1.294 | 0.98× |

同一复测中 G3 从 8.1 ns 降到 5.6–7.2 ns（`variant visit` 9.45 ns），G7 代理访问
从 0.79 ns 降到 0.54 ns（`variant get` 0.90 ns）：`aligned_iterator_storage` 现在保存
缓冲区基址 + 槽位号 + 偏移表，偏移只在访问点解析，`++` 只推进槽位号。

**源码检查不等于机器码成本**：下面列出接口承担的检查，编译器可能合并或消除它们。

| | 检查了什么 | 代价 |
|---|---|---|
| `std::get<T>(v)` | 存下来的 tag == `index_of<T>`（一次 cmp 立即数）；值在 variant 里的位移是常量 | 1 次比较 |
| `r[k]` 代理 | 索引范围、空指针、类型位图；定位时查询静态偏移表 | 优化后不一定全部保留 |
| `r.at<T>(k)` | 同样的受检语义；T 唯一匹配时比较静态槽位号，再取常量偏移 | 唯一匹配不查偏移表；多匹配沿用代理路径 |
| `get<I>(r)` | 什么都不查（`base + 常量偏移`） | 0 |

GCC 14.2 的 G2 反汇编中，range 的类型位图检查已经消失，留下的关键路径是
`index -> offsets[index] -> 对象地址 -> 对象加载`；variant 的 switch 分支则直接用
常量字段地址。不能把差值直接归因于三次检查，更不能仅由时间反推出分支预测命中率。
已定位代理不再查偏移表；在双方指向同一批对象的对照中，它可以达到 variant 的读取水平。

**G7 类型已知、下标在运行期的受检访问**：对照 `static_cast<T&>(r[k])` 和
`r.at<T>(k)`，并对比 `r.try_at<T>(k)` 与每记录 8 个 `std::variant` 槽位的
`std::get<T>`、`std::get_if<T>`。`get_if` 路径显式检查下标，和 `try_at` 一样检查
结果后才解引用。索引来自运行期数组，数据在计时前生成，因此不含构造时间；
每轮通过编译器屏障防止重复扫描被外提，交替测量并报告中位数和校验结果。
同时测量唯一匹配的 u64 和在三个槽位间变化的 u32，后者用于监测回退路径退化。

Clang 20.1.2 / libstdc++、AMD EPYC 9V74 上固定 CPU 0，使用上述优化和对齐选项
运行 `--typed-only` 的一次结果（ns/访问，越小越好）：

| 记录数 | 类型 | `try_at` | variant `get` | variant `get_if` + 下标检查 |
| ---: | --- | ---: | ---: | ---: |
| 4,096 | 唯一 u64 | 0.572 | 0.817 | 0.969 |
| 4,096 | 重复 u32 | 0.792 | 0.940 | 1.104 |
| 65,536 | 唯一 u64 | 0.609 | 1.402 | 1.722 |
| 65,536 | 重复 u32 | 0.808 | 1.188 | 1.341 |

唯一匹配优化针对的实际调用链也包括 `function_binder::at<T>(index)`：
原来先通过 `operator[]` 加载偏移，再转换并检查 T；现在由 range 融合检查与定位。
运行期下标、空指针和类型检查仍然保留，不是用不受检的 `get<I>` 替换运行期接口。
收益取决于编译器、内联情况和工作集，不能保证所有布局都提升 30%。

AMD EPYC 9V74、固定 CPU 0 的一次 G7 实测如下（ns/访问，15 次中位数，每次扫描
32 遍；GCC 14.2 使用上述开关，Clang 19.1 使用 `-O2 -falign-functions=64`）：

| 编译器 | 记录数 | 唯一 u64：代理 | 唯一 u64：`at<T>` | 耗时降低 |
|---|---:|---:|---:|---:|
| GCC 14.2 | 4096 | 0.818 | 0.544 | 33.6% |
| GCC 14.2 | 65536 | 0.843 | 0.576 | 31.6% |
| Clang 19.1 | 4096 | 1.531 | 0.565 | 63.1% |
| Clang 19.1 | 65536 | 1.595 | 0.626 | 60.8% |

多匹配 u32 的两条路径基本持平。两种编译器的唯一匹配热路径都只剩槽位相等判断、
空指针检查和常量偏移加载；越界判断移入失败路径，异常优先级不变。
失败时统一构造一次异常，避免多个 throw 站点阻碍内联；Clang 的原代理转换未内联，
新入口已内联，因此它的收益还包含消除逐次函数调用。GCC 的基线和新入口均已内联。

**G3 完全没有位置信息**（逐槽位动态判定类型，通用 visitor 形状）：

| 方案 | ns/rec | vs 地板 |
|---|---|---|
| native struct | 2.879 | 1.00× |
| `range<1>` / `range<0>` `type_mask_series` 位图 + 运行时迭代器 | 8.130 | 2.82× |
| `std::variant` + `std::visit` | 9.482 | 3.29× |
| `std::any` + `typeid` 链 | 57.710 | **20.0×** |

**G4 24 字节 blob**（超过 `std::any` 的 SBO）：

| 方案 | build | read |
|---|---|---|
| `range<1>`（`initialize`/`get<I>`） | 0.603 | 0.975 |
| `range<0>`（同上，40 B/记录） | 0.700 | 0.996 |
| `std::variant`（`emplace` / `get`） | 1.224 | 1.083 |
| `std::any`（`emplace` / `any_cast`） | 30.9 | 1.292 |
| `std::any`（临时对象 + 赋值） | 34.3 | — |

**G5 未对齐到底值多少钱**（同一个 u64，只把地址平移，步长 64 B 使每格独占一行）：

| 地址 | ns/load | vs 对齐 |
|---|---|---|
| `offset 0`（自然对齐） | 0.557 | 1.00× |
| `offset 4`（跨 8 字节边界，仍在同一行内） | 0.546 | 0.98× |
| `offset 60`（每次访问都跨 cache line） | 0.584 | 1.05× |

**G6 空间密度**（1M 条记录，packed 32 MiB vs variant 128 MiB，工作集远超 L3）。
GB/s 用"每记录字节数 / 每记录纳秒数"算，它表示"这个布局实际要从内存搬多少字节"：

全记录扫描（每记录 8 次访问，计算量大）：

| 方案 | ns/rec | vs 地板 | B/记录 | GB/s |
|---|---|---|---|---|
| `range<1>` packed | 3.080 | 1.00× | 32 | 10.4 |
| native struct | 3.171 | 1.03× | 40 | 12.6 |
| `range<0>` aligned | 3.181 | 1.03× | 40 | 12.6 |
| `std::variant` | 5.589 | **1.81×** | 128 | 22.9 |
| `std::any` | 5.602 | **1.82×** | 128 | 22.9 |

薄扫描（每记录只读 1 个 `u32`，循环变成纯搬运；这里给的是 5 次运行的区间，
因为 packed 的 32 MiB 有一部分能进 L3，会时而命中时而落内存）：

| 方案 | ns/rec | vs 地板 | B/记录 | GB/s |
|---|---|---|---|---|
| `range<1>` packed | 0.95–1.17 | 1.00× | 32 | 27–34 |
| native struct | 1.11–1.25 | 1.0–1.3× | 40 | 32–36 |
| `range<0>` aligned | 1.38–1.51 | 1.2–1.6× | 40 | 27–29 |
| `std::any` | 3.01–3.15 | **2.6–3.3×** | 128 | 41–43 |
| `std::variant` | 3.34–3.46 | **2.9–3.6×** | 128 | 37–38 |

**空间账**：`std::variant` 的每槽大小 = `sizeof(最大备选)` 再补到 `alignof` 上，
而且**还要额外存一个 tag**——而 range 里"位置就是类型"，tag 完全不必要，每格只按
自己的 `sizeof` 排。这条记录 8 个字段共 32 B、最大备选 8 B → variant 每槽 16 B
（8 payload + 1 tag + 7 padding）× 8 = 128 B，正好 **4×**。

字段越碎、最大类型越大，差距越大：`u8` 放进 `variant<u8,u64>` 就是 1 B → 16 B；
20 个小整数字段 + 1 个 `u64` 的协议，variant 要 21 × 16 = 336 B，packed range 约 26 B
（**约 13×**）。

**密度什么时候变成时间**：全记录扫描里 packed 还没摸到带宽（3.08 ns 是算力地板，
它的 32 B 只要 1.4 ns 的带宽），所以只赢 1.8×；薄扫描里两边都贴着流式带宽（GB/s
一列全在 27~43，说明 ns 几乎正比于字节数），于是拿到 **2.6~3.6×**，方向就是理论上
的 4×（差的那一点是因为每个布局各自停在不同的有效带宽上，packed 还会部分命中 L3）。
也就是说：**派发受限时密度看不出来，搬运受限时它直接变成吐吞**。
`native struct` 与 `range<0>` 两行同样是 40 B 却差 20% 上下——它们的循环指令完全
相同（只差 `add $0x28` 还是 `add $0x20`），这是落址噪声，所以那两行读作"1.0~1.6×"。

结论：

1. **`Alignment = 0` 和 `Alignment = 1` 在这台 x86 上没有任何可测差别**——G1~G4
   里两列的每一行都在噪声内（≤2%），而 `Alignment = 0` 还要多花 25% 内存
   （40 B vs 32 B/记录）。所以"未对齐存储会拖慢 CPU"这条直觉在这里不成立。
2. G5 解释了原因：**行内未对齐在 x86 上完全免费**（0.439 vs 0.439，第二轮甚至连
   0.98× 都测出来），**真正有代价的是跨 cache line**，而且只有 5%~6%（顺序访问时
   预取器已经把下一行拉过来了）。而 32 字节记录里的 `u64@12` / `double@20`
   根本不会跨 64 字节行。
3. 那 `Alignment = 0` 还有什么用？**可移植性**，不是速度：弱对齐目标（ARMv7、
   老 MIPS）上 `layout_access_ok<1, ...>` 直接编译期拒绝 packed 布局，
   而 `Alignment = 0` 到处都能编译。所以选法是语义驱动而不是性能驱动：
   **线上/文件格式用 1（布局就是协议布局，反正后面还要逐字段 byteswap），
   内存布局用 0（每格对上 alignof，任何目标都能跑）**。
4. **定点访问时 `get<I>` 连 1% 都不用付**——`base + 常量偏移`，比 native struct
   还略快。`any`/`variant` 的 7~12% 就是每字段一次比较 + 一条不会走到的抛异常分支。
5. **"类型安全检查"本身不是慢的原因，回答的问题多才是**：`std::get<T>` 只比一次
   tag，`r[k]` 代理要比 tag 更强的三件事（区间、非空、类型位图）；把偏移解析推迟到
   访问点后，`switch (k)` 分支里的类型位图与偏移都被编译器折成立即数，G2 的
   `r[k]` / 迭代器构造 / `++` 行已快于 `std::variant`（约 1.06–1.12× native 对
   1.09–1.10×），`switch (k) → get<I>` 仍是 0.98×。**能静态知道的就别交给类型擦除**。
6. **没有位置信息时差距才拉开**：`any` 20×，`range` 位图链 2.82×，
   `variant` 跳表 3.29×。位图链比 `visit` 跳表还快，因为 8 个槽位的类型分布
   静态已知，分支预测器全记得住。这也是代理唯一无法被 `get<I>` 替代的场景。
7. **空间上 range 是压倒性的**：32 B vs 128 B = 4×（G6）。`variant` 每槽的大小由
   最大备选决定，而 range 每格只按自己的 `sizeof` 排；`variant` 还得额外存一个
   tag，而 range 里“位置就是类型”，tag 完全不必要。薄扫描（搬运受限）里这个 4×
   直接变成 **2.6~3.6× 的吐吞差**；全记录扫描（算力受限）里只体现为 1.8×。
   字段越碎、最大类型越大，差距越大。
8. **`std::any` 的真正问题在构造而不是读取**：24 字节载荷要堆分配，
   build 慢 50×，read 只慢 1.1~1.3×。它也是 128 B/记录（SBO 存不下就再加一次堆分配）。
9. 编译成本：这个 TU（32 个变体）`-O2` 编译约 4.3 s、`.o` 约 95 KB——模板的开销在
   编译期，不在运行期。

三个写基准的坑（都在这里踩过）：

- 累加器必须**按字段位置拆开**（`acc[k]`）。单链 `s += ...` 时 8 次串行 FP 加法
  （每次 4 周期延迟）就是瓶颈，四种方案全被压成 5.4 ns/记录——测到的是加法延迟。
- 微基准必须对齐函数；否则同一个实现换个地址差 22%，会得出"这个版本快 20%"
  的错误结论。看到"快 10~20%"时先 diff 两边的反汇编。
- 结论要在多次运行间复现。`range<1>` 与 `range<0>` 的 `++` 那一行第一次差 11%，
  第二次完全一致——那是实例化落址的运气，不是对齐的功劳。同一次加行之后
  `native switch` 还出现过 1.84 的离群值，下一版就回到 1.33。


### 对齐布局实现（`type_safe_aligned_iterator.hpp`）

- **偏移表**：布局生成器按槽产出 `seek_to`；自定义偏移提取条件在 `post_gen` 置
  `G_FORWARD`，只让最后一轮 `OBS`，由 `for_each` 在最后一轮回调直接返回
  `std::array<std::size_t, N>` 偏移表。反向提取通过 `f_gates` 的 A8 置
  `FLAGS.forward_direction=1`，利用反向 `G_FORWARD` 前插得到逆序表（不依赖
  `meta_pipe` / `meta_ostream` / `meta_rostream`）。两个迭代器各用自己的表，槽位号就是
  表的下标，不做跨表换算；`offsets[i]` 是绝对偏移而不是相邻差值，代理只在访问点按
  `base + offsets[slot]` 解析地址，`++` 只推进槽位号（越界访问仍由代理下标检查捕获）。
- **`type_mask`**：`type_mask_series` 直接折叠类型包，低、高两个 `u64` 分别记录
  0..63 和 64..127 号槽位的匹配结果，不经过 MSO 或位反转。布局最多支持 128 个槽位，
  超限在编译期拒绝。
- **匹配方向**：只放行"加 const"——`U == T` 可以，`U 加 const == T` 可以（`&` → `const&`
  的限定转换），`U 去 const == T` 拒绝。引用本身没有 cv，const 加在所指类型上，所以统一
  `remove_reference` 之后判。
- **受检代理**：`range[i]` 按值返回代理（缓冲区基址 + 槽位号 + 偏移表）。不能返回 `Ty_i&`——
  这一格是异构的，range 元素没有统一类型；返回引用就得在 range 里存可变代理成员
  （const 对象里的可变状态、两个迭代器共享、并发互踩）。代理的拷贝赋值被删除：
  `*it1 = *it2` 会静默重绑迭代器而不是写值，要写值就 `*it = value`。
- **运行期数值操作数**：代理是异构的，操作数走一条统一通道（`std::uint64_t` 精确整数 /
  `double` 浮点增量）。给每个运算符再加一族浮点重载会让重载集翻倍；操作数做成小类型则
  运算符保持"一运算符一模板"、操作表只有一种签名。算术用 `double`（与既有结果一致），
  比较用 `long double`（能精确表示 `uint64` 与 `double`）；浮点操作数必须是整数值，
  非整数增量直接拒绝而不静默截断。
- **反向迭代器**：直接吃反向 `G_FORWARD` 提取的逆序绝对坐标表——状态是反向序号
  （`rend == sizeof...(Ty)`，与 `std::reverse_iterator` 同语义），地址取同一张表的
  `offsets[j]`，代理按逆序类型列表实例化（位号就是 `j`），`destroy` 让该槽位的 `seek_to`
  干活。
- **视图语义**：`range` 与 `tuple-like` 并存（和 `std::array` 同形状）——运行期 `r[i]` 给
  均匀的受检代理，编译期 `get<I>(r)` 给精确类型引用（`base + 常量偏移 + launder`，
  零检查、不查表）；const 不向元素传播，const range 上 `get<I>()` 仍是 `T&`。
- **异常优先级**：运行期受检代理先检查越界，再检查空指针和类型；`get<I>(r)` 在编译期
  检查下标，不做运行期检查。
- **安全访问**：`Alignment` 必须保证每一格对上 `alignof(T)`，或目标允许未对齐访问
  （判据 `alignof(T) | Alignment`，与 `meta_iostream::layout_is_aligned` 一致）；线上数据
  用 `meta_wire_iterator`（按值 + 字节拷贝，不解引用）。
- **构造/析构**：`initialize` 构造全部元素，异常时按逆序清理已经构造的前缀；析构同理。
  引用槽位归一化成 `std::reference_wrapper`，所以必须传 `std::ref` / `std::cref`。
  数组槽位复用 `meta_aligned_iterator` 的编译期展开逐元素构造/析构，代理的赋值与
  `emplace` 同样处理数组，`try_at` 对数组槽返回指向数组的指针类型。

### 字节布局迭代器：`meta_aligned_iterator` / `meta_wire_iterator`

两种迭代器共用同一套偏移递推：偏移只取决于协议（对齐策略 / packed），与机器端序无关
（大端小端只决定多字节字段内部各字节的顺序，不改变字段占用哪几个字节）。区别只在
"值怎么进出"：

- `meta_aligned_iterator` 把缓冲区当成"已经躺着一个本机表示的 T"：`emplace` / `get`
  返回引用，对象必须真的构造在那一格上。
- `meta_wire_iterator` 把缓冲区当成纯字节：`read` / `write` 按值 + `memcpy`，不构造对象，
  按协议端序解码/编码，要不要翻转由 `std::endian::native` 在编译期决定。所有访问都走
  `memcpy`——packed 偏移不保证 `alignof(T)`，`reinterpret_cast<T*>` 是 UB；常量求值走
  `std::bit_cast` + 字节循环（`std::memcpy` 不是 `constexpr`），定长循环照旧被折成一次访存。
- **数组字段**：布局照常按 `sizeof(T[N])` / `alignof(T[N])` 推进。
  `meta_aligned_iterator` 的 `get` 返回整个数组的引用（`T (&)[N]`，const base 为
  `const T (&)[N]`），`emplace` / `destroy` 按数组长度在编译期展开、逐元素原地构造/析构
  （支持多维数组）。`meta_wire_iterator` 的 `read` 返回值形式
  `wire_value_t<type>`——C 数组映射为 `std::array`（多维递归嵌套）；`write` 同时接受该
  `std::array` 和原 C 数组引用。数组按原始字节整体拷贝，不按元素翻转端序（沿用"字节串/数组不翻"）。

未对齐访问：弱对齐 CPU（老 ARM、MIPS、SPARC、默认 `-mstrict-align` 的 RISC-V…）上
`alignment < alignof(T)`（典型 packed = 1）是 UB，严重时直接 fault。编译期判一次：
`alignment == 0`（默认）按类型自己的 `alignof`，否则必须是 2 的幂并作为统一边界；
只有每一格都对齐、或目标明确允许未对齐访问时才真正解引用。确知目标支持时定义
`META_IOSTREAM_ALLOW_UNALIGNED=1`。

偏移递推用 `start + ((-start) & (align - 1))` 向上取整：与
`(start + align - 1) & ~(align - 1)` 等价，但只有取负 + 与 + 加，`start` 接近 `SIZE_MAX`
时同样不能表示超出 `size_t` 的结果。编译期求值不需要除法/取模。

`seek_to` / `wire_seek_to` 的 `get` 指针 const 性跟着传进来的 base 走
（`const std::byte*` → `const T*`），用 `if constexpr` 而不是 `std::conditional_t`：
只有被选中的分支实例化，所有访问只在这一处算偏移；`advance_t` 仍然只是纯加法。

列表迭代器（`is_list_iter`）就是 `meta_istream` 的本体：payload 是用户列表的重新标记
（`is_list<Tys...>`，初始化时不复制、不重拼），每轮只推进游标。它的"结束"是独立状态
`is_list_end`：没有下标、没有越界选择、再推一步还是自己。旧实现让反向 `next` 从 0 减到
`size_t(-1)` 再用回绕值判结束，`is_list_iter<-1>` 里还留着 `exp_select<-1, TL>` 这种非法下标。
`length` 走 `exp_size` 协议（有 `::length` 就直接用），报的是"含当前元素还剩几个"，
所以 `states.left()` 正反两个方向都随推进递减。取元素走 `element_at`：有
`__type_pack_element`（GCC/Clang）时是一次包展开，否则回落到 `exp_select_from` 的二分 drop。
`meta_aligned_iterator` 的 `initialize` 必须用 `!no_arguments` 挡掉无参哨兵，否则
`initialize` 会被判成"可无参初始化"，把哨兵当成第一个元素类型。

这一形态取代了旧的 `meta_istream`（每轮 `pop_front`，把尾巴重拼成一个更短的 `exp_list`），
也顺带吃掉了原来那个未被使用的 `meta_bistream`（它的游标思路就是新实现）。同一条
`run<stream_states_co<>, meta_iterator, ...>` 负载的历史实测（GCC 16.2，`-std=c++23
-fsyntax-only`，取 2-3 次最好值）：

| 列表长度 | 旧 `pop_front` | 新游标（`exp_select_from`） | 新游标（`__type_pack_element`） |
|---|---|---|---|
| 256  | 2.95s | 2.99s | 2.74s |
| 1024 | 12.6s，模板实例化 2430M | 10.8s | **9.3s，1053M** |
| 2048 | 32.1s | 23.1s | **18.2s** |

差距随列表长度放大；短列表（个位数元素，如 `pipe_smoke` / `composition_smoke` 里的用例）
基本持平（±5% 以内，落在噪声范围）。

#### W1 快路径的历史基准与 `f_delay_gates`

2026-12-09 在 Linux x86-64（AMD EPYC 9V74、GCC 16.2.0）重测
[`bench/istream_compile_bench.cpp`](bench/istream_compile_bench.cpp)：当时向已移除的
`meta_iterator` 送入预先生成的 N 个不同类型；当前基准改用 `transform<identity_fn>`，
以下为旧实现数据，不代表迁移后的重测结果。保留默认 chunk 长度 64，不生成目标代码。每种配置串行
交错跑三次，表中为墙钟时间 / GNU `time` 峰值 RSS（各取中位数），不是上表的模板实例化内存。

| 列表长度 | 全握手（显式空 Fn） | 默认条件（自动跳过 `post_gen`） | 手动跳过 `post_gen` 至 `post_rec` |
|---:|---:|---:|---:|
| 256 | 2.11 s / 370.7 MiB | 2.01 s / 355.8 MiB | 1.29 s / 289.6 MiB |
| 1024 | 7.67 s / 1219.4 MiB | 7.18 s / 1159.6 MiB | 4.82 s / 882.7 MiB |
| 2048 | 16.21 s / 2622.7 MiB | 15.36 s / 2498.7 MiB | 10.58 s / 1947.9 MiB |

旧的 W1 自动路径节省 **4.7–6.4% 时间、4.0–4.9% RSS**；手动用 `keep=1` 跳过本轮剩余握手，
节省 **34.7–38.9% 时间、21.9–27.6% RSS**。现在独立的默认流条件可在首轮为可证明安全的
内建有限流制定整轮计划，跳过中间轮的 W0–W3。首轮和 EOL 轮仍握手；pipe 默认条件
只使用旧的 W1 路径，接收窗口的空轮、计时器和上游停止规则不变。
计时不含回调展开；另用 `N=70` 和 `-DBENCH_VERIFY` 验证了跨 chunk 的 `for_each` 回调顺序。
详见 [looper 说明 §12.5](meta_states_looper.md#125-f_delay_gates把门位脉冲预置到指定窗口)。

在 Windows x64、GCC 16.2 上用相同基准的 1024 元素配置比较 `a7b2051` 与整轮计划，
串行交错三次，编译墙钟时间中位数从 11.15 s 降到 3.95 s（约 65%）；本次未测 RSS。

在仓库根目录复测（`CXX` 指向 GCC 16.2，修改 `n` 切换长度；
`BENCH_DELAY=0/1/2` 分别启用全握手、当前默认条件、手动跳握手）：

```sh
tmp=$(mktemp -d)
n=1024
awk -v n="$n" 'BEGIN {
  for (i=0; i<n; ++i) printf "%selement<%d>", i ? ",\n" : "", i
  print ""
}' > "$tmp/istream_compile_input.inc"
for rep in 0 1 2; do
  for offset in 0 1 2; do
    mode=$(( (rep + offset) % 3 ))
    /usr/bin/time -f "mode=$mode %e s %M KiB" "${CXX:-g++}" \
      -std=c++23 -Wall -Wextra -pedantic-errors -fsyntax-only -I. -I"$tmp" \
      -DBENCH_DELAY="$mode" bench/istream_compile_bench.cpp
  done
done
rm -f "$tmp/istream_compile_input.inc"
rmdir "$tmp"
```

## 函数绑定与函数链：`function_binder` / `function_series`

对标 select_type 的 `exp_function_binder` / `exp_function_series`，但存储形态完全不同：

| | select_type 旧写法 | 本仓库 |
|---|---|---|
| 参数栈 | `std::tuple` + `exp_node` 链表，每槽一个 `shared_ptr` 节点 | 一块内联 `std::byte` 缓冲 + `type_safe_aligned_range` 布局 |
| 堆分配 | 构造时 N 次 `make_shared` | 0 |
| 运行期下标 | 沿链表递归 + `typeid` 检查 | 槽位号分派 + 编译期偏移表 |
| 返回值 | `std::tuple` | 同样按 `aligned_range` 布局的对齐缓冲 |
| 组合 | `exp_shared_node` 串 EFB | binder 也排在 aligned_range 缓冲里（共享 TSAR 布局） |

### 绑定

```cpp
int add(int, int);
auto b = meta_bind::bind(add);
b.bind(2);
b.bind(3);
b();                    // 5

b(10, 20);              // operator()(args...) 重写前两个槽位再调用
b[0] = 7;               // 运行期下标：受检代理
b.at<int>(1) += 1;      // 精确类型引用
b.bind_at<0>(40);       // 编译期槽位号，跳过运行期分派
```

签名推导不出来（泛型 lambda / 重载 `operator()`）时写 `bind_as<R(L...)>(f)`；
成员函数写 `bind(obj, &T::fn)`（binder 里只存对象地址和成员指针，obj 必须活得比 binder 长）。
参数槽映射：`int`→按值；`int&`→存指针，调用时解引用（绑定左值或 `std::ref`）；
`int const&`→保存一份值；`int&&`→保存值、调用时 move。
只能移动的类型（`unique_ptr` 等）也可以作为参数/返回值：调用时按右值传、跨段喂参数时
move，代价是原槽位变成 moved-from（要再次调用就重新 bind）。每个 binder 最多 64 个参数
（存活位图是 64 位）。

参数在第一次 `bind` 时才 placement-new，所以不要求默认可构造；`bind` 越界、类型不符、
调用时没绑满都抛 `meta_bind::exception`。`Alignment` 模板参数与 range 一致：
`bind<1>(f)` 用 packed 参数栈，没有 padding。

### binder 的参数栈与槽位映射（`meta_function_binder.hpp`）

`meta_bind::function_binder` 对标 select_type 的 `exp_function_binder`，但参数栈不再是
`exp_node` 链表。旧的实现给每个参数 `make_shared` 一个节点
（`shared_ptr<ref_wrapper<T>>` + `shared_ptr<next>`），绑定和取值都靠运行期沿链表递归，
一个 `exp_function_binder<int, double, std::string>` 要几百字节、构造时还要 N 次堆分配。
现在参数直接排在一块内联 `std::byte` 缓冲里，偏移由本仓库的 `type_safe_aligned_range`
算（`field_size` / `aligned_offset_stream` 就是那张偏移表）：绑定用一个运行期槽位号做
placement new / 赋值，调用时用编译期 `get<I>` 展开。

于是：

- 没有任何堆分配，也没有指针 chase；
- binder 的大小 = 参数栈字节数 + 存活位图 + 游标 + 可调用对象；
- 参数在第一次 bind 时才构造（不要求默认可构造），调用后游标归零，改参数用
  `operator[]` / `at<T>`，重复调用不会重新构造。

参数槽映射（只影响栈里"存什么"，调用时按原签名还原）：

| 形参 | 栈里存的类型 | 调用时 |
|---|---|---|
| `int` | `int` | 按值 |
| `int&` | `int*` | 解引用，写操作回到调用者 |
| `int const&` | `int` | 一份拷贝，传 `const&`（不要求调用者活过 binder） |
| `std::string&&` | `std::string` | move 出去（一次性） |

第一个模板参数是 `Alignment`，与 `type_safe_aligned_range` 一致：`0`（默认）按每格
`alignof` 对齐；`1` 是 packed（栈没有 padding，弱对齐目标会在编译期拒绝）。

主要 API：

```cpp
meta_bind::bind(f)                 // 从自由函数 / lambda / 函数对象推导签名
meta_bind::bind_as<R(L...)>(f)     // 推导不出来时（泛型 lambda）显式给
meta_bind::bind(obj, &T::member)   // 绑定成员函数（obj 必须活过 binder）
binder.bind(arg) / bind_a_lot(...) // 依次写入下一个槽位
binder() / binder.apply_func()     // 调用；游标归零
binder[i] / binder.at<T>(i)        // 读/写已绑定的参数
binder >> / istream >> binder      // 从流读入下一个槽位
```

调用实参的还原规则：值 / `const&` 传左值引用（函数按签名自己 copy），右值引用 move，
引用参数解引用；只能移动的值参数（`unique_ptr` 等）按右值传，这会把栈里的值 move 走，
后续调用看到 moved-from 状态，由调用方决定要不要重新 bind。绑定右值到非 const 引用
会被约束拒绝（会立刻悬垂）。可调用对象的赋值在 lambda 的 `operator=` 为 deleted 时走
"构造临时对象 → 销毁旧对象 → move 进来"，临时对象构造失败时 `*this` 还没被改动；
只能赋值不能构造的槽位（如 `std::string` 从很多类型可赋值）在槽位未构造时按类型不匹配处理。
所有失败抛 `meta_bind::exception`（带 `error` code：`argument_overflow` / `index_exceed` /
`type_mismatch` / `not_fully_bound` / `argument_not_live`），不会静默写错槽位。

### 函数链

```cpp
auto s = meta_bind::link_f(
    [](int a, double b) { return b - a; },
    [](double c) { return std::to_string(c); },
    []() { return 123; });

meta_bind::series_bind(s, 1, 1.33, 0.33);   // 按段顺序灌参数
s._continue();                              // 依次执行
s[1]._continue();                           // 运行期子链视图：从第 1 段跑到结尾
s.select(1)._continue();                    // 旧式游标：只设 series_index_ 再 continue
s.template at<1>()._continue();             // 编译期起点，展开成直接调用

auto [first, second, third] = s._return();  // 返回值都在 range 里
s._return().get<1>();                       // 编译期下标，精确类型
s._return()[2];                             // 运行期下标，受检代理
s.final_return();                           // 最后一段返回值
```

`series[I]` 返回的是**运行期子链视图**（不是 `*this`，也不是取第 I 个 binder）：
视图持有起始段号，`_continue()` / `_bind_continue()` 用 `stage_offsets` +
static constexpr thunk 表从 I 走到结尾，不需要为前 I 段生成运行期守卫；
`series[I].bind(...)` / `execute()` 操作视图当前段。`series[size()]` 是 end 视图（no-op）。
要旧库那种“只设游标”的入口用 `select(I)`；要编译期展开的起点用 `at<I>()`。
取某个 binder 本身用 `stage<I>()`（连续缓冲版另有 `stage_address(i)`）。

上一段返回值自动喂下一段：`s.bind(...); s._bind_continue();`。
`series_cat(a, b, ...)` 按顺序拼接多条 series：参数栈和返回值缓冲一起延长，跨边界的返回值
由 `_bind_continue` / `drive` 自动喂给下一条的第一段。拼接本身走标准 looper 管线：

```cpp
using generator = meta_iostream::meta_istream<
    exp_list<First::binders_list, Second::binders_list, ...>>;
// meta_jostream 把每个 exp_list<Binders...> 摊平；
// 最后一轮 pack::to_t 就是 exp_list<AllBinders...>；
using combined = typename decltype(stage)::to_t::template to<function_series>;
```

`stream_states_co<last_round_condition<N>>` 只让最后一轮回调，N 条 series 都作为
`for_each` 额外参数；回调里 `combined::from_series` 把每个 stage 各 move 一次进合并缓冲。
**不经过 `std::tuple`、`std::apply`，也不手写 concat_lists**（6 段链实测 `sizeof` 184 B）。
返回值缓冲在 series 构造时按默认值构造，执行时写回；`void` 段占位 `nullptr`。
返回值用 `field_size` / `aligned_offset_stream` 排版，不再走 `std::tuple` 的布局，
所以 `_return()` 本身就是一个 `type_safe_aligned_range` 视图。

`function_series` 的存储就是两段 `std::byte[field_size<...>]`（每段 binder 自身、每段
返回值）加两个 16 位游标（`series_index` / `argc_index`）；binder 与返回值的偏移表都由
`aligned_offset_stream` 生成，构造 / 寻址 / 销毁全走 `seek_to` 的编译期偏移。
取段对象默认按编译期偏移直接 `reinterpret_cast`（placement new 已经构造好、类型编译期
已知）；想严格按 P0137 的对象模型走 `std::launder`，定义 `META_BIND_STRICT_LAUNDER=1`，
代价是 GCC 16 上 3 段链慢约 3 倍（`seek_to::get` 里的 `std::launder` 被当成优化屏障）。

执行有两条路：`_continue()` / `_bind_continue()` 是编译期展开的逐段直接调用（快）；
`drive()` 用底层 looper 状态机，每段一轮、由 driver 分块推进，每轮回调把该段返回值写进
对齐缓冲，再长的链也不会加深模板递归；`run_loop(n, fn)` 重复跑 n 次 `reset + drive`，
每次把本次的返回 range 交给 `fn`（它指向 series 的返回缓冲，下一轮会被覆盖）。
`reset()` 只把游标归零、保留已绑参数，所以"同一组参数再跑一遍"只需
`reset() + _continue()`。越界下标、类型不匹配、参数未绑满一律抛 `meta_bind::exception`
（`index_exceed` / `type_mismatch` / `not_fully_bound` 等），不会静默写错槽位。

### `for_each` / `for_each_forward`：回调、返回值和决定

`for_each` 直接复用 looper 的 `for_each` 语义：每段执行完回调一次，额外参数原样转发，
回调返回值按 looper 的规则处理（`stop_t` 停止后续段、`skip_t` / `yield_t` 只影响观察，
否则返回最后一个观察值）：

```cpp
int calls = 0;
auto last = s.for_each([](auto stage, int* count) {
  constexpr std::size_t index = stage.index();   // consteval
  ++*count;
  return static_cast<int>(index) + 100;          // 最后返回 102
}, &calls);

auto stopped = s.for_each([](auto stage) {
  if constexpr (stage.index() == 1) return meta_states::stop_t{};
  else return 0;
});  // 段 2 不执行，返回 stop_t
```

`for_each_forward(f, first, rest...)` 每个 stage 拿一个额外实参（和 looper 的
`for_each_forward` 一致）；`for_each` 只执行各段，不自动把上一段返回值喂给下一段
（要链式喂值用 `_bind_continue` / `drive`）。`stage.index()` 是 consteval，所以可以在
回调里直接 `self.template _return<stage.index()>()`（把 series 作为额外参数传进去）。

### 用 looper 状态机跑链

```cpp
s.reset();
s.bind(nullptr);
s.drive();        // 每段一轮，driver 推进/分块
s.run_loop(5, [&](auto results) { ... });   // 重复 5 次，回调拿本次返回 range
```

`drive()` / `for_each()` 走的是标准 looper，用透传接收器保留当前产物：

```cpp
using loop = meta_states::run<
    meta_ios::stream_states_co<>,
    meta_ios::transform<identity_fn>,
    meta_iostream::index_sequence_istream<stage_count>>;
loop::for_each(...);   // drive() / for_each() 共用同一个 series_loop
```

`index_sequence_istream<stage_count>` 产生 N 个值，`stream_states_co<>` 处理随后的
结束检查，不需要自定义 stop 条件。
每轮回调里的段编号是 `consteval`，所以段执行仍是编译期下标，没有运行期 switch。
`_continue()` 仍是最快的展开路径；对 3 段平凡函数，两者在这个基准里相同（见下表）。

返回值 range 是视图：`run_loop` 回调里拿到的 `results` 指向 series 的缓冲，
下一次迭代会覆盖，需要保留就拷出来。

### WinAPI 实测（`examples/function_series_winapi.cpp`）

Windows 上直接绑定 `GetModuleHandleA` / `GetCurrentProcessId` / `CreateWindowExA`（12 个参数）
/ `DestroyWindow`，再把 `GetModuleHandleA -> 适配 lambda -> DestroyWindow` 串成链：

```cpp
auto s = meta_bind::link_f(
    GetModuleHandleA,
    [](HMODULE m) { return CreateWindowExA(..., (HINSTANCE)m, nullptr); },
    DestroyWindow);
s.bind(nullptr);
s._bind_continue();
auto [module, window, destroyed] = s._return();
```

`drive()` 和 `run_loop(5, ...)` 各再跑一遍：5 次创建/销毁全部成功。STATIC 是系统预注册类，
不需要消息循环，也不弹窗。非 Windows 构建下该例子直接输出 skipped 并 PASS。

### WinAPI 窗口流程：可组合 series（`winapi_series.hpp`）

零散的 WinAPI 调用被拆成可以命名的段，再用 `series_cat` 拼成一条 series：

```cpp
auto create = winapi_series::window_series(config);   // module -> register
                                                       // -> create -> show
create.bind(nullptr);          // GetModuleHandleA 的参数
create._bind_continue();
HWND hwnd = create.final_return();

auto loop = winapi_series::window_loop_series(config); // + message loop
loop.bind(nullptr);
loop._bind_continue();
int exit_code = loop.final_return();
```

也可以按需组合，和 `window_loop_series` 完全等价：

```cpp
auto s = meta_bind::series_cat(
    winapi_series::module_handle_series(),     // LPCSTR -> HMODULE
    winapi_series::register_class_series(cfg), // HMODULE -> HMODULE
    winapi_series::create_window_series(cfg),  // HMODULE -> HWND
    winapi_series::show_window_series(cfg),    // HWND -> HWND
    winapi_series::message_loop_series(cfg));  // HWND -> int
```

- 4 段 `window_series` 的 `sizeof` 是 **416 B**，5 段 `window_loop_series` 是 **536 B**
  （GCC 16/Clang 23 实测；config 按值捕获，字符串用字面量）；没有堆分配、`std::function`、
  链表或每槽 `shared_ptr`。
- 每段仍是普通 binder：`series[I]` 运行期视图、`at<I>()` 编译期起点、`series_bind`、
  `_return()` 全部适用。
- `default_window_proc` 在 `WM_TIMER` / `WM_DESTROY` 时投递 `WM_QUIT`；示例用
  `SW_HIDE` + 20 ms timer，所以 smoke 不会卡在消息循环里。
- `window_config` 里的字符串必须是活到 series 之后的字面量/静态串；`window_series`
  不会复制字符串内容，只保存指针。

### 组件化 UI：带默认值的 binder（`winapi_ui.hpp`）

每个 UI 组件都是普通 `function_binder`，构造时把全部参数绑成默认值；用户只改自己关心的
槽位，然后 `link`：

```cpp
auto create = winapi_ui::create_window();          // 全部参数已有默认值
create.set(winapi_ui::create_arg::title, "My Window");
create[winapi_ui::create_arg::width] = 320;        // 精确类型的槽位

auto s = winapi_ui::link(
    winapi_ui::register_class(),                   // HMODULE()
    create,                                        // HMODULE -> HWND
    winapi_ui::show_window(),                      // HWND -> HWND
    winapi_ui::message_loop());                    // HWND -> int

s._bind_continue();                                // 组件链：上一段返回值喂下一段
int exit_code = s.final_return();

auto w = winapi_ui::window();                      // 默认四段组合
w.stage<1>().set(winapi_ui::create_arg::title, "window()");
w._bind_continue();
```

- `set(enum, value)` 走 binder 的 `bind_slot` 构造/赋值路径，所以 `std::string` 槽可以
  直接吃字符串字面量；`binder[enum] = value` 要求槽位类型精确匹配。
- 组件用 `front_feed` 标记“上一段返回值覆盖 slot 0”：`register -> create` 是 `HMODULE`，
  `create -> show -> message_loop` 是 `HWND`；其余参数默认值保留。
- 槽位 enum：`register_arg` / `create_arg` / `show_arg` / `loop_arg` / `destroy_arg`；
  选项 enum：`window_style` / `window_style_ex` / `class_style` / `show_command`。
- `message_loop` 默认 `timer_ms = 0`（不装 timer，正常窗口靠关闭消息退出）；
  smoke 里 `set(loop_arg::timer_ms, 20)` 让默认窗口过程自动 `PostQuitMessage`。
- 4 段组件 series `sizeof` 约 296 B（GCC）/ 272 B（Clang），3 段约 256 / 232 B；
  字符串由组件的 `std::string` 槽拥有，binder 本身没有链表/每槽堆分配。
- 组件链用 `_bind_continue()`（或 `drive()`）而不是 `_continue()`：前者会把上一段
  返回值喂给下一段，后者只按已绑参数执行。

### 尺寸与开销

`bench/function_binder_bench.cpp`，GCC 16.2 / Windows x64 / `-O2 -falign-functions=64
-falign-loops=32`，交错测量 25 组 × 1,048,576 次取最小值；重复运行间的波动约 3~5%。
被绑定函数是 `double mix(int,double,int)`。

sizeof（字节）：

| 对象 | 字节 |
|---|---|
| `binder<int>` | 24 |
| `binder<int,double,int>` | 48 |
| `binder<int,double,int>`，packed 参数栈 | 40 |
| `binder<int,double,string>` | 64 |
| `binder<>` | 24 |
| `series<3 stages>`（连续缓冲） | 112 |
| `series<3 stages>`（tuple 段对象，参考） | 104 |
| `window_series`（4 段 WinAPI） | 416 |
| `window_loop_series`（5 段 WinAPI） | 536 |
| `std::function + std::tuple` 基线 | 64 |
| 旧库存储形状（`std::function` + tuple + 每槽一个 `shared_ptr` 节点） | 112 |

（后两个基线用 libstdc++ 的 32 B `std::function`；MSVC 上 `std::function` 是 64 B，
旧库的 typed node 每槽还要 32 B，实际比 112 更大，这里已经是对旧写法有利的下界。）

复用 binder 时 `bind(3 个参数) + 调用`：

| 方案 | ns/次 | vs 手写 |
|---|---|---|
| 手写直调 | 0.676 | 1.00× |
| `binder`（`bind`） | 1.127 | 1.67× |
| `binder`（`bind_at<I>`） | 1.081 | 1.60× |
| `std::function + tuple` | 2.257 | 3.34× |
| 旧库指针节点形状 | 4.204 | 6.22× |

每次重建 binder 再 bind+call：`binder` 1.243 ns（1.84×），`std::function+tuple` 6.996 ns
（10.4×），旧库形状 90.5 ns（134×，构造时每槽一次 `make_shared`）。
`binder` 多出来的 ~0.45 ns 是 3 次运行期槽位分派 + 存活位检查 + 槽位读写；
`bind_at<I>` 把分派也去掉后只省 ~0.05 ns（分派链很小且全预测中）。

3 段 series（`int -> double -> double`）：

| 方案 | tuple 段对象（参考） | 连续缓冲（默认直接取址） | 连续缓冲 + `META_BIND_STRICT_LAUNDER=1` |
|---|---|---|---|
| 手写链 | 0.676 | 0.676 | 0.676 |
| `_continue()` | 0.676 | 0.676 | 1.830 |
| `_bind_continue()` | 1.547 | 1.562 | 5.194 |
| `execute()`（thunk 表） | 0.676* | 4.6–5.4 | 5.4–5.5 |
| `drive()`（looper） | 1.567 | 1.554 | 5.167 |

从下标 1 起跑剩下 2 段（不是完整 3 段链，只比较“起点视图”）：

| 方案 | ns/次 |
|---|---|
| `series[1]._continue()`（运行期视图，thunk 表） | 3.39 |
| `series.at<1>()._continue()`（编译期视图，直接展开） | 0.676 |

运行期视图 vs `std::any` 的公平对照（同样 2 段、从 1 开始）：

| 方案 | ns/次 | 说明 |
|---|---|---|
| `series[1]._continue()`（参数已在栈里） | 3.57 | binder 自己管 arg/result |
| `std::any`：callable + arg + result 都存 any | 11.32 | 每次 any_cast callable 和 arg，再 any 存/取 result |
| `series[1]._bind_continue()`（返回自动喂下一段） | 3.83 | 含 binder 的类型检查/绑定 |
| `std::any`：callable + result 都存 any | 11.06 | 链式喂返回值 |
| `std::function` 链（只存 callable，不存 arg/result） | 3.39 | 仅作参考，不是等价工作量 |

也就是说：**运行期视图 + thunk 表仍比等价工作量的 `std::any` 路径快约 3×**；
`std::any` 每段要做 2 次 `any_cast`，还要把 arg/result 装箱，这正是偏移表 + thunk
想省掉的东西。`std::function` 那一行没有参数栈和返回值存储，只用来定位调用本身的下限。

\* tuple 版的 `execute()` 走的是 compare 链，固定参数下被常量折叠，这个数字不能当成
“compare 链比 thunk 表快”的证据；它只说明编译期可见的阶段选择可以被完全优化掉。
`execute()` 的 ~4.6–5.4 ns 是运行期下标必须付出的一次间接调用（thunk），只适合运行期游标；
`drive()` 的 `states.index()` 是 consteval，不走表。

连续缓冲的 binder 访问默认直接按 `stage_offsets[I]` 做 `reinterpret_cast`：对象是
placement new 构造的、类型在编译期已知，强转本身不是类型双关；需要严格走 P0137 的
`std::launder` 对象模型路径时定义 `META_BIND_STRICT_LAUNDER=1`。GCC 16 会把
`std::launder` 当成优化屏障（binder 状态无法再标量替换），strict 模式下 3 段链慢约 3×；
clang 23 两种模式都是 0.676 ns。`-fno-strict-aliasing`、把 `Binder*` 存进 pointer table
都不能恢复 GCC 的 strict 性能，这是 launder 的处理问题，不是偏移表本身的开销。

series 的额外开销主要是每段的存活位检查、返回值写入缓冲和段游标；函数体越重，这部分越摊薄
（WinAPI 例子里 `CreateWindowExA` 的真实开销远大于它）。
吞吐对比只用于同机同编译选项的相对判断，不外推到别的机器。

## Flags Carriers

`flags_operator<Value>` and `meta_states_object<Value, Fn>` accept two carriers:

- `u64`: one native word; every bit operation is a native integer op. Window functions
  see **two explicit u64 words** (looper word + user word) for control; the looper also
  carries an internal third register word `X` for `LDIW`/`MOVSB`, not exposed to the
  window Fn. Pipe nodes still use two explicit words per node.
- The looper's internal `X` register word is part of the state but never part of the
  window function signature or the flags of any meta object carried as data.
- `segment_bank<N>`: N independent u64 segments for wide state; there is deliberately
  no implicit conversion between the bank and the u64 carrier.

The former class-type 128-bit carrier has been removed from the
repository together with its header. Code that used to spell a two-word
literal now passes the two u64 words separately (or uses a `segment_bank` when the
state really needs more than 64 bits).

```cpp
#include "meta_objects.hpp"

using namespace meta_objects;
using std::uint8_t;

using seeded = flags_operator<u64{0x5A}>::set<uint8_t, 8, 42>;
using next = seeded::inc<uint8_t, 8>;
static_assert(next::get<uint8_t, 8> == 43);
static_assert(next::get<uint8_t, 0> == 0x5A);
```

`inc` / `dec` truncate inside the field; `add_at` / `sub_at` let carries and borrows
leak into adjacent fields. Field operations require the entire field to fit inside the word.

## 类型列表原语（`meta_utilities.hpp`）

`exp_list` 及其上的选择 / 截断 / 查找是所有上层组件的底座，几条实现约定：

- **取元素**：`exp_select` 走二分（每级丢掉 2 的幂个元素），越界一律得到
  `no_exist_type`，不产生硬错误。`exp_select_from<From, Index, TL>` 等价于
  `exp_select<From + Index, TL>`，但前缀 drop 对同一个 `From` 只做一次、所有 `Index`
  共享，批量遍历同一段后缀时比每次从头 drop 更省实例化。
- **截断**：`take<N, TL>` 在 GCC/Clang 上走 `__type_pack_element`（每个元素 O(1)），
  其他编译器回退到二分式类型列表
  `take(N) = take(N/2) ++ take(N - N/2, drop(N/2))`。两条路径都接受 `void`、函数、
  引用这类不能存储的类型，并且都不经过 `std::tuple`。要强制回退实现时定义
  `META_UTILITIES_HAS_TYPE_PACK_ELEMENT=0`。
- **`pop_back` / `pop_last`**：复用 `take` 取前 N-1 个，不再逐个搬移；空列表走
  `if constexpr` 的单分支，避免展开"取前 N-1 个"这种非法别名。
- **`find`**：命中即停，递归分支只在尚未命中时实例化。
- 非 type list 的输入一律返回 `no_exist_type`，不硬错，上层可以据此走别的分支。

## 元函数协议（`meta_invoke_protocols.hpp`）

`meta_invoke<F, Args...>` 是库里唯一的"调用元函数"入口：它要求 `F` 提供 `apply`
（`meta_function_t`），并直接返回 `F::apply<Args...>`。`meta_list_invoke` 只是把
类型列表摊成参数。元对象和类型面流使用这一层；looper 的值面条件则通过
`value<Window, L, U, Obj>` 参与握手，不走 `meta_invoke`。

惰性二选一是同一层里最容易写错的地方：

- `select_if_t<con, ThenFn, ElseFn, Args...>`：两个分支都以元函数（thunk）传入，
  只有被选中的那个会被 `meta_invoke`；未选中的分支完全不参与实例化，因此允许它本身
  ill-formed。不要把两个调用结果都作为 `std::conditional_t` 的模板实参，
  那样在选择前就必须形成两个结果类型。
- `invoke_if<con>::apply<F, Args...>`：`con` 为真才调用，否则原样返回 `F` 本身。
- 常用 thunk：`identity_fn`（原样返回参数）、`always_fn<R>`（忽略参数返回 `R`）。

`meta_quote` 把类模板包装成元函数（`unary` / `binary` / `bind_binary`），
`meta_fold<T, Fs...>` 把一串一元模板从左到右折叠到 `T` 上。

## 调试类型名（`meta_debug_type_name.hpp`）

`typeid(T).name()` 给的是 mangled 名字，模板报错里也是一屏修饰名。
`meta_debug_type_name.hpp` 不碰类型系统，只借编译器自己写进函数签名的明文：
`__PRETTY_FUNCTION__`（GCC / Clang）或 `__FUNCSIG__`（MSVC）里必然带 `T = <名字>`，
把这一段切出来就是可读名。整条路径都是 `constexpr`，所以名字能直接用在
`static_assert` 里，运行期零分配、零 `typeid`。

| 入口 | 结果 |
|---|---|
| `meta_debug::type_name<T>()` | `std::string_view`，指向编译器生成的静态字符串 |
| `META_TYPE_NAME(T)` | 同上，单参数宏形式 |
| `META_TYPE_NAME_OF(value)` | 对表达式类型去 `cvref` 后的名字 |
| `META_TYPE_NAME_TEXT(T)` | 以 `\0` 结尾的 `const char[]`，供 `printf("%s")` |
| `META_SHOW_TYPE(T)` | 故意实例化未定义模板，让错误信息带上可读类型名 |

拼接规则是编译器的实现细节，不是标准规定的拼写：GCC 写
`std::__cxx11::basic_string<char>`，Clang(libc++) 写 `std::string`，
MSVC 写 `class std::basic_string<...>`。**跨编译器比对字符串的地方不要用它**。
`demangle()` 只在 GCC / Clang 下走 `abi::__cxa_demangle`；MSVC 没有对应实现，
原样返回（真要去修饰请自己调用 `UnDecorateSymbolName`）。

## 编译示例

**GCC 请使用 16.2**（下方 `g++` 需指向该版本）。同一份
[`meta_istream` 回归用例](test/istream64_test.cpp)在 GCC 13.3、14.2 上出现产出类型断言失败，
在 GCC 16.2.0 和 Clang 18.1.3 上通过。这只验证了该用例，不代表 Clang 的最低支持版本。

```sh
g++ -std=c++23 -O0 -I. -o smoke test/looper64_test.cpp && ./smoke
g++ -std=c++23 -O0 -I. -o pipe test/pipe64_test.cpp && ./pipe
g++ -std=c++23 -O0 -I. -o stream_algorithms test/stream_algorithms64_test.cpp && ./stream_algorithms
g++ -std=c++23 -O2 -I. -o type_name examples/type_name_smoke.cpp && ./type_name
```

`examples/` 中还有对齐范围、binder / series、WinAPI 和执行上下文用例。
在受上述问题影响的 GCC 版本上，`type_safe_aligned_smoke`、`function_binder_smoke`、
`function_series_smoke`、`meta_abi_range_smoke` 和 `execution_context_smoke`
目前受上述对齐布局实例化失败影响。
`abi_switch_smoke` 仅用于 Windows x64，需和 `assemble/abi_switch_win64.s`、
`assemble/abi_switch_probe_win64.s` 一起链接。
`execution_context_smoke` 的换栈实现在 `assemble/`：Linux/Android 构建要把
`assemble/meta_execution_context_sysv_x64.s`（x86-64）或
`assemble/meta_execution_context_aapcs64.s`（AArch64）一起编译；Win64 用
`assemble/meta_execution_context_win64.s`（GNU as）或 `.asm`（MASM，**cl 与 clang-cl
都可用**，cl 要加 `/utf-8`）。头文件不再依赖 `__attribute__((naked))`，步骤见
[运行时执行上下文](meta_execution_context.md#msvc--visual-studio)。

## 文档

- [meta_states_looper.md](meta_states_looper.md) —— 引擎设计说明与用法
- [meta_execution_context.md](meta_execution_context.md) —— 手写换栈（汇编在 `assemble/`，按 ABI 分文件）、ABI 栈区间、协程里的 `static_function_series`

### 头文件设计说明索引

根目录 `*.hpp` 的注释统一为英文正式注释；原先写在代码里的中文设计说明按主题
归并到下列位置（代码注释只保留不变式、位布局和 ABI 约束）。

| 头文件 | 设计说明位置 |
|---|---|
| `meta_utilities.hpp` | 本文「类型列表原语」 |
| `meta_invoke_protocols.hpp` | 本文「元函数协议」 |
| `meta_debug_type_name.hpp` | 本文「调试类型名」 |
| `meta_stream_control.hpp` | 本文「Stream Conditions」 |
| `meta_static_function_series.hpp` | [examples/static_series.md](examples/static_series.md)「Stage Loop and Call Walk」 |
| `winapi_series.hpp` | [winapi_ui.md](winapi_ui.md)「Header Design Notes」、本文「WinAPI 窗口流程」 |
| `winapi_ui.hpp` | [winapi_ui.md](winapi_ui.md)「Header Design Notes」、本文「组件化 UI」 |
| `meta_objects.hpp` | [meta_objects.md](meta_objects.md)「7. 实现备注」、§2–§3 |
| `meta_execution_context.hpp` | [meta_execution_context.md](meta_execution_context.md)「Win64 的 TEB 栈界限」「浮点控制状态」「stack_arena 与入口槽位」 |
| `meta_states.hpp` | [meta_states_looper.md](meta_states_looper.md)「2. 对外入口在哪」「3. flags」「11. 计时器机制」 |
| `meta_states_looper.hpp` | [meta_states_looper.md](meta_states_looper.md)「22. 内部实现要点」+ 全书 |
| `meta_iostream.hpp` | 本文「字节布局迭代器」、[meta_states_looper.md](meta_states_looper.md)「15. 常用元对象流」 |
| `meta_function_binder.hpp` | 本文「binder 的参数栈与槽位映射」 |
| `meta_function_series.hpp` | 本文「函数链」 |
| `meta_stream.hpp` | 本文「Pipe（meta_pipe）」各节、「节点内部：fold、事件位与结算」 |
| `type_safe_aligned_iterator.hpp` | 本文「对齐布局实现」 |
