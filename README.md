# meta_looper

C++23 纯头文件的**编译期循环 / 状态机**框架：一轮循环由"元生成 + 元接收"驱动，用四个监控窗口
（`pre_gen_exec` / `post_gen_exec` / `pre_rec_exec` / `post_rec_exec`）把用户的条件函数嵌进去，
阶段推进、index 记账、计时器递减与压制全部由 looper 自己的 flags 完成。

## 文件

| 文件 | 作用 |
|---|---|
| `meta_states_looper.hpp` | 引擎：门位（gates）、计时器、四个监控窗口、阶段推进与轮尾记账 |
| `meta_states.hpp` | 公开层：控制位 / 窗口号 / 字段布局 / 计时器 API、`state_fn`、`make_condition`、`run` |
| `meta_ios.hpp` | 最终 API 门面：单向聚合状态、组件、流控制、管道和组合算法 |
| `meta_stream_control.hpp` | 独立流控制层：初始化/结束检测及 `stream_states_co<Fn>`，不依赖管道 |
| `meta_stream.hpp` | 管道：`meta_pipe` / `all_to` / `run`（实现；由 `meta_ios.hpp` 统一公开） |
| `meta_stream_algorithms.hpp` | 管道组合：`transform` / `filter` / `take` / `fold` / `collect` |
| `meta_iostream.hpp` | 基于元对象协议的输入流、输出流及对齐迭代器 |
| `type_safe_aligned_iterator.hpp` | 类型安全的对齐字节缓冲迭代器（`meta_pipe` 的实际使用者） |
| `meta_abi_range.hpp` | 非拥有 ABI 协程栈布局：固定 16 字节对齐、寄存器槽、启动返回帧及 Windows shadow space；支持 x86/x64、AAPCS、RISC-V，参见 [布局与切换协议](meta_abi_range.md) |
| `meta_function_binder.hpp` | `function_binder`：参数栈 = `type_safe_aligned_range`，无堆分配；`bind` / `bind_as` / 成员函数绑定 |
| `meta_shared_series.hpp` | 独立共享参数栈原型：`link_shared`、按编译期区间取参的 binder；新旧 series 均可用 `series_initialize` 直接初始化空槽位。参见 [实验与测量](examples/shared_series.md) |
| `meta_function_series.hpp` | `function_series`：多段 binder（连续 aligned_range 缓冲 + `meta_pipe` 偏移表）+ 返回值 aligned_range 缓冲；`link_f` / `series_bind` / `series_cat` / `_continue` / `drive` / `for_each` / `for_each_forward` / `run_loop`；`series[I]` 运行期子链视图 |
| `winapi_series.hpp` | 可组合 WinAPI series：module / register / create / show / message loop，`window_series` / `window_loop_series` |
| `winapi_ui.hpp` | 组件化 UI：默认绑定组件、标准控件、`place` / `with_child` / `run`；参见 [组件用法](winapi_ui.md) |
| `meta_objects.hpp` | 元对象协议：`meta_object` / `meta_states_object` / `meta_ret_object` / `meta_empty_o` / `flags_operator`（u64 或 `segment_bank` 载体） |
| `meta_invoke_protocols.hpp` | `meta_invoke` / `invoke_if` 等调用协议 |
| `meta_utilities.hpp` | `exp_list`、`exp_select` / `exp_select_from`、`take`、`exp_size`、`length_*`、`value_is` 等基础件 |
| `meta_debug_type_name.hpp` | 调试用可读类型名：`type_name<T>()`（constexpr）、`META_TYPE_NAME` / `META_SHOW_TYPE` 宏、`demangle`（还原 `typeid().name()`） |
| `meta_execution_context.hpp` | naked 换栈的运行时上下文：`swap_context` / `stack_arena` / `fiber`，在真正的 CPU 栈上任意点挂起；参见 [运行时执行上下文](meta_execution_context.md) |

`meta_stream` 的部分在本仓库里只保留管道（`meta_stream.hpp`）：它不再把
`(To, From)` 塞进一个 meta object。管道在扁平的节点槽和模板参数之间传递状态，
每轮对节点做一次 fold，不经过 MTO/MSO 的 payload。

层间依赖保持单向：元对象/调用协议 → 执行引擎 → `meta_states` →
流控制 → 管道 → 组合算法 → `meta_ios` 门面。`meta_iostream` 是旁路组件层，
只依赖元对象协议，可独立用于 looper 或 pipe。实现头文件不反向包含
`meta_ios.hpp`；原先直接包含 `meta_stream.hpp` 的入口仍可用。
looper 与 pipe 共享窗口、计时器、字段恢复等值级机制，不合并为万能调度器；
pipe 独有的空转、上游死亡及 emit/flush 保留在管道层。
`meta_function_binder.hpp` / `meta_function_series.hpp` 是建在 `type_safe_aligned_range`
之上的上层组件：只依赖对齐布局、`meta_utilities` 的签名推导，以及 `drive()` 用到的
`meta_states`；不反向依赖 `meta_ios` 门面。

## 用法

```cpp
#include "meta_states.hpp"

using namespace meta_states;
using namespace meta_objects;

// 窗口函数：按窗口号特化，没写的窗口继承 ret_origin 直通
template <u8 stage>
struct my_exec : ret_origin<stage> {};

template <>                      // 只写窗口①
struct my_exec<pre_gen_exec> {
  template <this_ref flags, class gen>
  struct apply { static constexpr auto value = flags::value; };
};

using cond = make_condition<states_executor<my_exec>>;
// run<cond, Receiver[, Generator]>::for_each([](auto stream){ ... });
```

- 门位：`G_CONTINUE`（总闸）、`G_NOT_SKIP`（回调）、`G_CALL_GENERATOR`、`G_CALL_RECEIVER`、`G_FINISH`（本轮到此为止）、
  `G_FORWARD`、`G_INITIALIZE`（执行后消费）、`G_CONSUME`（默认开启，控制逐轮实参消费）
- 计时器：`set_suppression_timer` / `user_fn::set_suppression`（自动选槽）/ `tick_timers` / `effective`
  —— 压制只影响 looper 的**判定**，不改用户的 flags，计时归零后自动恢复；`G_FINISH` 始终不受压制
- 字段布局：`position`(u16, 轮尾 +1) / `user`(u8) / `timer0`(u16) / `timer1`(u16) / `gates`(u8)

### 调度器字段保护

用户条件函数的结果不会直接覆盖调度器字段。引擎在调用前提供当前窗口号，
调用后通过掩码合并：`(用户结果 & ~保护掩码) | (调度器快照 & 保护掩码)`；
随后才由引擎推进窗口、记账及递减计时器。关闭的窗口仍然完全惰性，不调用用户函数。

| 调度层 | 保护的段 |
|---|---|
| looper / pipe 节点的条件 flags | bits 0..15 的 `position`；bits 20..23 的 `stage_index` |
| `stream_states_co` / `node_con` / `wait_for_end_con` 的用户 Fn | 上述字段，以及 bits 16..18 的基础流状态（生成器延迟、无生成器、接收初始化失败） |
| pipe 的 `main_con` | bits 0..15 的 `position`；bits 64..127 的节点存活位图 |

初始化时的 position 保留，但每个实际执行的窗口会在调用前校正 stage 镜像，
不再允许用种子或用户返回值跳转窗口。用户结果对保护段的写入被忽略，不产生编译错误。
普通 looper 的 bits 16、17 及高 64 位可供用户使用，bit 18 保留为接收器初始化失败诊断；
bit 19 为可由用户 Fn 修改的 `initialization_pending_mask`，初始开启，重置时开启，
实际普通接收时关闭。该位关闭且接收器仍未初始化时，底层关闭 `G_CONTINUE` 并写入失败位，
不调用窗口④的用户条件，用户不能通过该回调重新打开流。
使用 `stream_states_co` 时高 64 位的最高字节（bits 120..127）归流控制所有，
见 "Stream Conditions" 的计时器小节。
门位（含 `G_FINISH`）、两槽计时器、skip/yield/stop 和 pipe 的 emit/flush 仍是公开控制，
不被回滚。尤其计时器仍可由用户装表、覆盖或清除。

driver 使用独立的 MSO flags，普通条件函数不能写入它。显式传入的自定义
`DriverPolicy` 是受信任的调度扩展，仍可按原协议修改 driver 的 phase、预算、计数器、
计时器和状态位；本机制不回滚 policy 的合法调度结果，也不限制作为数据的 MSO receiver。

### 执行契约

- 通用 looper 不认识流结束；`stream_states_co` / 节点流条件负责初始化和
  `end_of_list` 检测。已有产物的源首轮保留当前值；未初始化源通过调用初始化。
  无源场景由流控制分别处理有无初始化能力的 receiver。
- 一轮顺序：`pre_gen` →（推进）→ `post_gen` → `pre_rec` →（接收）→ `post_rec`。
  `G_CONTINUE` 关闭不等于跳过其余条件窗口；`G_FINISH` 才截短窗口链（被截断的窗口
  连 `communicate` 都不进，条件也就不会为它实例化）。
  在 `pre_gen` / `post_gen` 设置 FINISH 会阻止本轮接收；在 `pre_rec` 设置
  FINISH 不撤销接收，但跳过 `post_rec`。FINISH 在轮尾消费。
- looper 回调要求窗口①允许进入、窗口③采样的有效 `G_CONTINUE | G_NOT_SKIP`
  和窗口④后的有效 `G_CONTINUE`。不额外检查 FINISH；`post_rec` 关闭总闸
  可以保留已经接收的结果而不回调。pipe 回调不同：只观察最终节点实际发射，
  因此节点死亡当轮仍能发射最后一个接收值或 flush 结果。
- 窗口正常共用同一 position；轮尾只加一次并在 u16 内回绕。
  计时器只压制有效判断、不永久清门位；结算时 tick 一次，计数归零清整槽。
  字段内算术不能进位到邻段；关闭窗口/调用不能实例化无效用户元函数。
- MSO 是观察者：通过 `meta_object_invoke` 始终收到完整被观察对象，包括 MSO，
  不自动初始化或解包；读取对方状态须显式使用 `Object::flags`。
  普通非 MSO 接收器仍依协议投影 payload/ret/flags，`meta_produce_t<MSO>`
  仍返回 flags。pipe main 使用 `meta_invoke` 接收完整输出对象，与观察者语义一致。
  自定义窗口 control 的第二参数也改为完整 condition 载体，应读取 `Condition::seed`。
- 自定义 control / DriverPolicy 是显式扩展边界；保留其调用协议，不把数据 MSO
  的布局误当成条件或 driver 布局。字段保护范围见上表。

上述语义以 `execution_contract_smoke` 的顺序参考模型、
`driver_flags_smoke` 的算术/所有权对照及既有空源、flush、调用协议测试约束。

### 值级控制快路径

内部控制优先在两个原生 u64 字上计算（looper word 与 user word）：
计时器压制和递减、position 回绕、窗口推进、driver 预算与计数器更新、
stream 决定归一化、pipe main 记账均不再通过连续的 `flags_operator` 类型变换。
窗口把用户调用后的核心字段恢复和轮尾结算合并计算，最后才经
`meta_set<flags_operator<value>>` 写回 MSO，避免中间控制 MSO 和 flags 类型实例化。

默认 `user_flags_control` 直接走值函数；显式传入自定义 control 时仍走
`meta_object_invoke`，自定义 `DriverPolicy` 的接口不变。
公开的 flags 别名、元对象系统和实际承载数据的类型保持不变。
类型只有在用户元函数参数、数据产物和 MSO 协议边界才必须物化；
`invoke_if` / 关闭窗口仍保持惰性，不能用 `std::conditional_t` 提前实例化未选分支。
`G_FINISH` 仍不被保护或新增为回调抑制条件；计数器的进位不会泄漏到相邻字段。

本次对照使用优化前 `b16e3cd` 的相同测试源，仅替换头文件，Clang 18，
`-std=c++23 -O0 -fsyntax-only`；前后交替各测三次，取中位数（沙箱实测，不保证其它环境）：

| smoke | 编译时间：优化前 → 后 | 峰值 RSS：优化前 → 后 |
|---|---|---|
| `driver_flags_smoke` | 11.97s → 6.94s | 615MiB → 421MiB |
| `chunk_review_smoke` | 5.28s → 4.23s | 337MiB → 294MiB |
| `args_at_smoke` | 9.20s → 6.31s | 518MiB → 401MiB |

同一 `driver_flags_smoke` 源以 `-c -ftime-trace -ftime-trace-granularity=0`
统计：类模板实例化事件从 41041 降为 30703，其中 `flags_operator` 从 19998 降为 14648。
新增的值级等价性测试不计入上表，完整回归另行运行；未运行 2000 轮 deep stress。

## Stream Conditions

```cpp
#include "meta_ios.hpp"

struct select_second {
  template<class Window, class Flags, class Object>
  using apply = typename Flags::template select<
      meta_states::user_fn::index_of<Flags>() == 1,
      meta_states::G_NOT_SKIP, 0>;
};

using condition = meta_ios::stream_states_co<select_second>;
using loop = meta_states::run<condition, meta_iostream::meta_iterator,
                             meta_iostream::meta_istream_list<char, double, int>>;
```

`Fn::apply<Window, Flags, Object>` 只描述用户算法，结果提供完整 flags 的 `::value`。
每个窗口先运行基础流控制，再调用 `Fn`；基础控制已经判定终止时不调用 `Fn`。
初始化、首轮保留现有产出和流结束判断不需要写入用户算法。
`meta_ios::stream_states_co<>` 使用默认直通算法。

实现位于 `meta_stream_control.hpp` 的内部命名空间 `meta_ios_details`，
接收后的初始化失败保护则由底层 `user_flags_control_o` 的共享控制逻辑负责。
当前基础控制占用 `user` 字段低 4 位：`0b0001` 为生成器推进延迟，`0b0010`
为无生成器标志，`0b0100` 为底层保留的接收器初始化失败诊断，
`0b1000` 为用户可写的待初始化标志，不受流字段保护。
首轮已有产物且允许推进时，在 `pre_gen_exec` 置延迟位并关闭
`G_CALL_GENERATOR`，下一轮同窗口清位并重新打开；不会占用计时器，也不把原本禁止推进的
pipe 中间节点或支链变成可推进节点。无生成器时 Receiver 的首轮接收抑制仍使用
计时器槽 0。用户 Fn 在基础控制之后运行，仍可修改门位；高 64 位除最高字节外仍是用户状态
（最高字节见下一节的保留区）。

`stream_states_co` 在 `pre_rec_exec` 发现无生成器且未初始化接收器无法无参初始化时，
会提前关闭 `G_CONTINUE` 并置 `0b0100`；底层发现实际接收后仍未初始化时执行同样保护，
对普通自定义条件也生效。不再向用户 flags 注入临时执行标记。
门位关闭、计时器抑制或上游未发值导致未执行接收，不算失败。
即使流没有回调，也可通过最终结果 `::type::states` 的 user 低四位读取失败标志；
正常流结束不会设置它。

当 Generator 或 Receiver 本身就是 `meta_states_object` 时，元对象调用协议交给
条件的是完整 MSO，基础流控制会直接放行（把 MSO 当作 gen/rec 位使用，
例如 `type_mask`）；此时是否停止由用户的 `Fn` 自己决定。

### 计时器对象作为生成器 / 接收器

`meta_timer_object` 的 `::timer` 直接参与流结束判定。生成器和接收器中**最多一个**
可以是 `meta_timer_object`；两个同时是会在 `pre_rec_exec` 直接 `static_assert`
（`::timer` 只能替一侧判死）。

判定点在 `pre_gen_exec` / `pre_rec_exec`，也就是推进 / 接收之前：

- `::timer` 是 `std::integral_constant<bool, times > 0>`，计数归零后变成 `false_type`；
- `break_f` 命中时 `::timer` 是 `meta_break_signal`（继承 `std::false_type`）；
- 两者 `::value` 都是 `false`，所以 `!timer::value` 一次覆盖"倒计时用完"和"被 break 住"。

判死放在 pre 窗口而不是像 `eol` 那样放在 post 窗口，有两个原因：计时器最后一次 `apply`
的产物仍是有效数据，post 窗口清 `G_CONTINUE` 会把它连同该轮回调一起掐掉；而已经耗尽的
`meta_timer_object<0, ...>` 再 `apply` 会算 `times - 1`，在 `size_t` 上下溢成 `SIZE_MAX`，
倒计时会直接复活。

高 64 位的最高字节（bit 120..127）是 `stream_states_co` 的保留区，不对用户 Fn 开放：
位 0 记录"本窗口的生成器 / 接收器是 `meta_timer_object`"（窗口①写、窗口③读，用于上面的
互斥检查），其余 7 位留作扩展。用户 Fn 往这一字节写的值会在窗口输出时被恢复掉；
高 64 位的其余 56 位仍可自由使用。

```cpp
using counted_source = meta_objects::to_timer<counter_object, 3>;  // 生成器计时器
using loop = meta_states::run<meta_ios::stream_states_co<>,
                             meta_iostream::meta_ostream<>, counted_source>;
// 恰好 3 轮回调：最后一次 apply 的产物不丢，第 4 轮窗口①按 ::timer 结束
```

生成器 / 接收器两边的完整用例（含 `break_f` 命中、无限源被接收器计时器掐断）见
`examples/stream_timer_smoke.cpp`。

## 上层组合

包含 `meta_ios.hpp`；全部适配器位于 `meta_ios`，不要求用户拼保留位：

| 适配器 | 契约 |
|---|---|
| `transform<Fn>` | 每次接收输出 `meta_invoke<Fn, Input>`，Fn 是一元元函数 |
| `filter<Pred, Receiver=meta_iterator>` + `filter_con<Advance=false>` | 只对实际收到的输入调用一元 Pred；不通过时不更新内部 Receiver，也不发射，源仍推进 |
| `take<N, Receiver=meta_iterator>` + `take_con<Advance=false>` | 最多实际接收 N 次；计数属于 receiver 的独立 u64，不使用轮数或调度器 position |
| `fold<Initial, Fn>` | 以 `meta_invoke<Fn, State, Input>` 累积；每次接收仍输出当前累计结果 |
| `collect<List=exp_list<>>` | 保留到达顺序及 List 模板，将每个产物作为一个元素收集（不自动展开列表） |

显式条件放在源的第一个节点时须设 `Advance=true`，中间节点保持默认 false。
filter / take 的 Receiver 须为已初始化、按 payload 接收的非 MSO 元对象；
MSO 的“接收完整对象”协议不能由这些 payload 包装器模拟，约束会拒绝它，
此类需求应直接使用原生 MSO 节点/自定义条件。产物按 Receiver 协议投影给下游，
内部 `::type` 保存包装状态。filter 在接收边界惰性调用 Pred，通过才更新 Receiver，
并在 post_rec 按接收结果决定 emit；上游空转时不调用 Pred，也不消耗下游限额。
take 的内部 `::type` 保留限额和 Receiver 状态。take 到达限额在 post_rec 死亡，
同轮最后值仍会发出，无须再推进源；N=0 在首次 pre_rec 拒收，但此前的
上游推进/变换仍可能发生。过滤空转不消耗 take 限额；源先结束则保留已经接收的部分。
这些是 pipe 适配器，尤其 take 的最后值回调不要套用 looper 的总闸观察规则。

```cpp
struct pointer {
  template<class T> using apply = T*;
};
using result = meta_ios::meta_pipe<meta_iostream::meta_istream_list<int, char, double>>
    ::all_to<meta_ios::transform<pointer>>
    ::all_to<meta_ios::take<2>, meta_ios::con<meta_ios::take_con<>>>
    ::run<meta_ios::collect<>>
    ::type::to_t;  // exp_list<int*, char*>
```

只需要最终累积值时，将 fold 配合 `wait_for_end_con`（源节点使用
`wait_for_end_advance_con`）延迟到死亡时 flush。自定义 `node_con`、
元对象 receiver 和 DriverPolicy 仍是底层 escape hatch。

### 语义与编译成本双基线

`examples/composition_smoke.cpp` 用独立 constexpr 顺序模型验证过滤、变换、
限额、收集及每次回调；覆盖 0/1/7/65 个输入、不同过滤密度、已初始化与延迟
初始化源、异类型、无限源截断、fold 和最终 flush。既有 `args_at`、
`chunk_review`、`type_safe_aligned` smoke 继续覆盖转发/分块/真实布局负载。

`examples/compile_matrix.cpp` 是仅用既有 API 的可配置编译负载，适合相同源对照：

```sh
/usr/bin/time -f '%e seconds; %M KiB RSS' clang++ -std=c++23 -O0 -fsyntax-only \
  -I/path/to/header-snapshot -DMETA_BENCH_ROUNDS=65 -DMETA_BENCH_NODES=4 \
  -DMETA_BENCH_STRIDE=2 -DMETA_BENCH_INITIALIZED=1 examples/compile_matrix.cpp
```

建议矩阵 `(rounds,nodes,stride,initialized)`：
`(7,1,1,1)`、`(65,4,2,1)`、`(65,8,3,0)`、`(65,4,100,0)`；
节点数含最终节点，范围 1..64。initialized=0 使用异类型 integral_constant
列表的延迟初始化源，1 使用已有产物的索引源。负载同时实例化最终结果与回调链，
静态断言回调数；不把更改测试内容后的耗时当成优化收益。

分别使用 Clang/GCC 的相同编译选项、模板深度限制，顺序交替测两个头文件快照
各三次，取中位数，测量期间不并行跑其它编译；记录版本、峰值 RSS 和失败诊断。
Clang 可另用 `-c -ftime-trace -ftime-trace-granularity=0` 观察实例化事件；
GCC 可使用 `-ftime-report`。压力测试 `deep_smoke` 单独运行，不能将超深度
或内存失败混入普通 smoke。不新增依赖或测试框架。

本次分层对照以 `ccba889` 为旧头文件快照，使用完全相同的 compile_matrix 源，
Clang 18.1.3、默认模板深度、上述 syntax-only 选项，每项交替三次取中位数：

| rounds / nodes / stride / initialized | 时间：旧 → 新（秒） | 峰值 RSS：旧 → 新（KiB） |
|---|---|---|
| 7 / 1 / 1 / 1 | 0.77 → 0.75 | 162308 → 162364 |
| 65 / 4 / 2 / 1 | 2.11 → 2.04 | 292340 → 292612 |
| 65 / 8 / 3 / 0 | 2.14 → 2.17 | 315068 → 315348 |
| 65 / 4 / 100 / 0 | 2.04 → 2.02 | 299088 → 299128 |

这些小幅波动不证明性能优化收益；本次重点是可组合性、语义基线与依赖方向，
没有据此改写核心调度器。新增组合算法的成本需另用 composition_smoke 与真实
上层负载持续观察，不与旧 API 的此表混算。

回归验证：Clang 18 的 21 项非压力 smoke、GCC 14 的 20 项均通过；
两种编译器均通过独立头文件/包含顺序检查，以及上述四组、空源
`(0,1,1,0)` 和 64 节点 `(1,64,1,1)` 共六组参数矩阵。
本次未运行 `deep_smoke`。

## Pipe（meta_pipe）

`meta_pipe` 自己就是 looper：状态是一组扁平 slot，每轮做一次 fold；中间段不再
塞进 MTO/MSO，每段是一个 `(rec, con)` 节点，`con` 只控制自己这段的流程。

```cpp
#include "meta_ios.hpp"

using offsets = meta_ios::meta_pipe<meta_iostream::meta_istream_list<int, double, char>>
                    ::all_to<meta_iostream::meta_aligned_iterator<>>
                    ::run<meta_iostream::meta_ostream<>>
                    ::type::to_t;   // exp_list of aligned seek_to objects
```

`meta_aligned_iterator` 描述的是**内存布局**（每格按 alignof 对齐，`get/emplace`
返回引用、要求缓冲区里已经有一个本机表示的 T）。读"已知的网络数据布局"用
`meta_wire_iterator`：布局默认 packed，端序是**协议**参数，机器端序只影响读写时
要不要 `byteswap`，不影响任何偏移。

```cpp
using wire    = meta_iostream::meta_wire_iterator<>;                     // packed + 大端
using wire_le = meta_iostream::meta_wire_iterator<1, std::endian::little>;

meta_states::run<meta_ios::stream_states_co<>, wire,
                 meta_iostream::meta_istream_list<std::uint16_t, std::uint32_t>>
    ::for_each([&]<class Stream>(Stream s) {
        using field = typename Stream::to_t::type;   // 当前字段类型
        auto v = s.object().read(buf);               // 按协议端序解码，按值返回
    });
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

真实链路上的验证见 `examples/wire_socket_smoke.cpp`：Boost.Asio 回环 TCP，服务器发
一帧 32 字节的 packed/大端协议帧（`magic u32 / version u8 / kind u8 / flags u16 /
device u32 / timestamp u64 / value double / length u32`），客户端用
`meta_wire_iterator` 在 looper 语境里解码、改一个字段再编码回传，服务器再解一遍核对。
同一个 `Ty...` 下 `field_size<1, ...>()` 是 32（packed），`field_size<0, ...>()` 是 40
（alignof 布局），测试里两个都有断言。

### Benchmark

`bench/wire_decode_bench.cpp`（无第三方依赖，`chrono` + `DoNotOptimize`）：32 字节帧 ×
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

内部形态（输出 → 输入，build 时按 gen → 输出写、内部反过来 prepend）：

```
meta_pipe_impl<main, recN, conN, ..., rec0, con0, gen>
```

- `all_to<Rec>`：追加一段，默认 con = `stream_states_co` 的 pipe 版本（节点 0
  的 `G_CALL_GENERATOR` 开，其余关）。
- `all_to<Rec, con<C>>`：显式指定这段的 con（con 永远放在 rec 后面）。
- `run<Rec>` / `run<Rec, con<C>, main_con<M>>`：最后一段 + 全局 main；
  `::type` 是 `pipe_view`，有 `to` / `to_t` / `from` / `from_t` / `index()`
  （`index()` 读的是 pipe 寄存器里的 `POS`，见下）。
- `for_each` / `for_each_forward`：只在本轮最终节点真的发值的时候回调；
  也支持 `for_each<protocols::stream_to_t>(f)` 先投影成 `to_t`。
- `meta_pipe<>`：没有上游（gen = `meta_empty_o`）。

pipe 的运行状态只有两个 `u64` 位域字（硬性规则 2：状态不进模板参数）：

| 字 | 位域 |
|---|---|
| pipe 寄存器（`pipe_control`） | `PHASE`(0..7) / `REMAINING`(8..15) / `POS`(16..47) |
| 存活位图 | bit k = 节点 k 存活，bit 0 是输入端 |

每轮 `POS + 1`、`REMAINING - 1`；一个 chunk 用满 `REMAINING`（`META_PIPE_BUDGET`，
默认 64）就把 `PHASE` 置 `more` 交给外层 driver 续下一段，`main_con` 决定停时置
`done`。fold 内部同样只传一个 fold word（`HAS_VALUE` / `DIED` 两个位），节点下标由
`sizeof...(Rest)` 现算，所以从状态到 fold 没有裸 `bool` / `size_t` 模板参数。

每段节点 word 的 USER 字有两个 pipe 保留位：

- `PIPE_EMIT`（USER bit 46）：本轮收到值后是否往下游发；filter 把它清掉。
- `PIPE_FLUSH`（USER bit 47）：节点死掉的那一轮是否把当前 `rec` 冲刷给下游；
  `wait_for_end_con<>` 就是"活着只收不发、死时发最终累积值"。

结束规则：非输出最末节点死亡 → 本轮照常把最终结果传下去，本轮结束后 pipe 停；
输出最末节点死亡 → 清存活位、以后不再调用它，`main_con` 按存活位图
决定是否继续，全死即停。上游还活着但还没产生任何值时（例如 filter 跳过了前几个
元素），下游这一段只空转、不提前死亡，等上游真正产生值再接收。
这里的空转仅针对上游 receiver 尚未初始化：不调用节点的用户 Fn，只递增
position 并 tick 计时器。上游 receiver 已初始化后，即使本轮没有发值，仍运行
四窗口，但不接收旧值。

未初始化的 receiver 不会 flush；已初始化的 receiver 即使从未接收过值，
结束时仍会 flush 当前累积值，包括空累积值。这不要求 payload 是类型列表。

### 节点内部：fold、事件位与结算

- **形态**：pipe 的状态是一组扁平 slot（`recN, conN, ..., rec0, con0`，输出端在前，`build`
  时反过来 prepend）；每轮从 gen 往输出方向做一次 fold，`node0` 的输入是 gen（默认 con
  开 `G_CALL_GENERATOR`），其余节点的输入是上一节点的 `rec'`（默认 con 关
  `G_CALL_GENERATOR`，中间只有 receiver）。每个节点的 `rec'` 就是下一段的 generator。
- **两个 pipe 保留位**（节点 user word 的 USER bit 46 / 47）：`PIPE_EMIT`（本轮收到的值要不要
  往下游发，filter 清它）与 `PIPE_FLUSH`（节点死的那一轮要不要把当前 rec 冲刷给下游，
  `wait_for_end` 用）。USER bit 48..55 是 `stream_cond64` 自有的状态块，其余位留给 con。
- **事件位**：pipe 里 `G_FINISH` 只是一个事件位——引擎把"上游结束"翻译成 seed 给 con 看，
  死不死只由 con 清不清 `G_CONTINUE` 决定；因此 pipe 不能复用 looper 的
  `user_flags_control` settle（那会提前触发轮次记账和阶段回滚）。`settle_low` 与 looper 的
  差别只有三点：`G_FINISH` 不参与 finished 判定（下一轮由 seed 重写）、position +1 与计时器
  递减只在 post_rec、阶段无条件推进（`next_stage` 自带 0x80 → 0x10 回绕）。
- **接收判定**：只看 con 的门（`G_CONTINUE` / `G_CALL_RECEIVER`）；"上游本轮没发值"是物理
  事实，由 `HasValue` 叠加进 `_receive_`，不写进 con 的 flags——con 对 `G_CALL_RECEIVER` 的
  表态（何时开、何时关）跨轮保持，引擎每轮只重写 `G_FINISH`。
- **死亡与冲刷**：非输出最末节点死 → 本轮照常把最终结果传下去、本轮结束停 pipe；输出最末
  节点死 → 清存活位、以后不再调用；只有带 FLUSH 的节点死时才把产物交给下游（之后下游按自己
  节奏 drain，`has_value` 持续为真）。未初始化的 receiver 没有合法产物，不能发射。
- **位图**：main 的高 64 位是存活位图，分两段——主线 bit 0..M-1、支链 bit M..M+B-1（编译期
  偏移，总数 ≤ 64）；main 不是节点 con，两者各用各的 flags 不会撞。位图清位由上游节点自己的
  `just_died` 完成（`just_died` 是 0/1，左移 Index 后与-非一次归约）。
- **停机**：位图全 0 = 没有活节点，继续跑只是空转（pipe 的物理下限，不是替节点判死）；之上
  只看 main 的 `G_CONTINUE`（默认 main 在 `mask == 0` 时清它，自定义 main 可以更早停）。
- **回调门控**：只受输出节点 con 的 `G_CONTINUE` / `G_NOT_SKIP` 影响，与 looper 的 observe
  一致，不依赖本轮有没有 emit；死节点必清 `G_CONTINUE`，所以自动不再回调。
- **默认节点 con 的隐式行为**：看到 `G_FINISH` 就收工——`pre_rec_exec` 清
  `G_CALL_RECEIVER`、`post_rec_exec` 清 `G_CONTINUE`；用户 Fn 先跑、再响应 `G_FINISH`。
  显式自定义 Fn 的 `node_con` 不挂这一层，看不看 `G_FINISH`、停不停都由它决定（drain 就靠
  "不理会 `G_FINISH`"，上游死后继续按 `G_CALL_RECEIVER` 收冲刷产物）。
- **支链**：与主线吃同一个源元素帧（同一个 index）；支链不参与 continue 判定，主线活着就继续；
  `SourceDied` = 主线源节点（位图 bit0）已死，即支链的"上游结束"。
- **分块**：每轮 fold 深度约为节点数，预算按节点数自适应，让"段内轮数 × 每轮深度 + 段数"
  留在模板深度限制之下。

### fork：一条源、两条支链

```cpp
using p = meta_pipe<source>::all_to<meta_wire_iterator<>>   // 主线：wire 读
                    ::fork<meta_aligned_iterator<>>          // 支链：aligned 写
                    ::run<>;
```

- 两条线吃**同一个源元素**（同一个 index 帧）。主线节点推进 gen，`folded::gen_out`
  原样交给支链，支链自己的 `G_CALL_GENERATOR` 关，所以不会消费第二次；
- **`fork` 之后写的 `all_to` 全部接在支链上**（主线到此结束），所以支链可以是一整条链；
- 两条线的末端接收器保存在 `pipe_fork<主线接收器, 支链接收器>` 中，`for_each` 回调里用
  `s.main()` / `s.branch()` 取各自的 `meta_objects::meta_produce_t<receiver>`；
  `::main_t` / `::branch_t` 也是对应产出类型：普通和 timer 对象取 `::type`，
  ret 对象取 `::ret`，MSO 取 `::flags`，未初始化对象取 `meta_uninitialized`。
  未 fork 时 `main()` 仍按协议取主线产出，`branch_t` 为 `void` 且不可调用 `branch()`；
  `::forked` / `::branch_nodes` 可做编译期判断。`to` / `to_t` 等原有载荷接口不变；
- 存活位图整字 64 位按编译期偏移切两段：主线 `bit 0..M-1`，支链 `bit M..M+B-1`，
  所以 **主线 + 支链总节点数 ≤ 64**；`main` 只看主线位图，支链死活不影响 `G_CONTINUE`
  （主线活着就继续），只体现在位图和产物里；
- 典型用途：同一份线上字节，一条线按 packed + 大端解码，另一条直接写原生对齐布局
  （`examples/pipe_fork_smoke.cpp`）。
`main_con` 的存活位图和 position 由引擎维护，用户 Fn 返回后恢复这两段，其余低位保留。
初始 main 关闭 `G_CONTINUE` 时不执行任何轮次。

looper 的单步由 `meta_states_looper_step` 提供；pipe 保留独立的节点单步实现，
采用相同的四窗口语义，并增加 emit / flush 规则。中间节点
默认 `G_CALL_GENERATOR` 关，因为链上只有 receiver，没有独立的 generator。回调里用
`.index()` 取轮次；`.left()` 是 payload 长度，对 pipe 节点没有意义。

旧写法 `all_to<os, protocols::wait_for_end_to_t>` 现在写成
`all_to<os, con<wait_for_end_con<>>>`：一样是“活着只收不发、结束时只发最终值”。
如果这段就是节点 0（要推进源），用 `con<wait_for_end_advance_con<>>`。

`type_safe_aligned_iterator` 的 type_mask 现在用满 `meta_states_object` 的 128 位
flags：每步 `flags = (flags << 1) | 命中位`，走完 N 个类型后按 N 位反转一次，
不再需要单独的计数字段，类型上限从 64 提到 128（`aligned_iterator_storage` 里有
`static_assert`；超过时直接拒绝，不会给出错误的 `safe()`）。槽代理的 copy assignment 已删除：`*it1 = *it2` 会编译失败，要写值请用
`*it = value`。这也使正向与反向迭代器的隐式 copy assignment 被删除；
它们仍支持 copy construction。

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

#### 运行期 `r[i]` / `at<T>(i)` 与编译期 `get<I>`

`type_safe_aligned_range` 同时是 range 和 tuple-like，三个入口分工明确：

```cpp
type_safe_aligned_range<1, u32, u8, u8, u16, u32, u64, double, u32> r{buf};

// 运行期下标：均匀的受检代理（按值返回，两个机器字），越界抛 index_exceed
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

槽代理现在也支持运行时数值运算，右操作数必须恰好为 `std::uint64_t`：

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
`get<I>` 与 native struct 同速（0.98×），`r[k]` 是 1.28×（越界检查 + 从静态
偏移表取偏移），`begin()` 后走 k 步 `++` 是 1.37×。位置在编译期已知时用
`get<I>`；位置在运行期时 `r[k]` 与"迭代器带下标构造"编译出完全相同的代码。
`slot_at<I>(r)` 仍然保留：需要**游标**本身（`address_of` / 在未构造的槽位上
`emplace` / `destroy`）时用它，`get<I>` 只给引用。

### 分块续跑（突破模板深度）

`meta_states_looper` 和 `meta_pipe` 的轮次现在按 chunk 跑。looper 每段最多
`META_STATES_LOOPER_BUDGET` 轮（默认 64），pipe 每段最多 `META_PIPE_BUDGET` 轮
（默认 64，受寄存器 `REMAINING` 的 u8 宽度限制 ≤ 255）。到预算就把
`(Condition, Receiver, Generator)` / `(Main, Nodes, Gen, 寄存器, 存活位图)` 交给下一段
driver。预算就是“每段轮数”：pipe 的 `REMAINING` 从 B 递减到 0 的那一轮结束后
`PHASE = more`，下一段 `refill` 并继续，正好每段 B 轮。`for_each` 的段边界也
不在 chunk 里调用下一段，而是由 driver 顺序调用，这样函数体实例化链也被打断。

- 深度从 `O(轮数)` 降到 `O(预算 + 轮数/预算)`。本轮 flags driver 重构后按
  用户要求没有跑 2000 轮 deep stress；100 轮 looper/pipe（跨默认预算边界）已通过。
  `examples/deep_smoke.cpp` 保留作需要时的 stress 入口。
- pipe 的预算用 `-DMETA_PIPE_BUDGET=...` 覆盖，和 looper 的预算互不影响；编译器自身的深度上限无法
  在语言内查询，所以这是固定预算，不是“到上限自动切”。
- driver 本身仍是 `轮数/预算` 层递归，runtime 的 `for_each` 也仍是一轮一层；
  真正无限长还需要 `-ftemplate-depth` 或非标准的状态化元编程。
- `observes` / `observes_within_fn` 的“未来有没有回调”是惰性的：当前状态已有回调时
  不再实例化后面的 `Rest::observes`，探测停在第一个回调状态。`for_each` 的执行和
  “最后一个回调”的返回值不变——停的是探测，不是执行。
- `exp_list::pop_back` 改成复用 `take`，不再依赖 `std::tuple`：支持该内建的
  GCC/Clang（`__has_builtin(__type_pack_element)`）走一次展开（O(1)/元素），
  其他编译器（例如 GCC 13）回退到纯类型列表二分（深度 O(log N)）。
  GCC 16 上 2000 项约 4.5s；没有内建时 2000 项约 75s，100 项以内仍是瞬时的。
  `void` / 函数 / 引用元素也安全；可用
  `-DMETA_UTILITIES_HAS_TYPE_PACK_ELEMENT=0` 强制走回退实现。
  `take<N, TL>` 也作为 `exp_utilities` 的公开工具。
- `exp_select_from<From, Index, TL>` 先 drop 前 `From` 个元素，再在剩余部分选
  `Index`；固定 `From` 时前缀 drop 可复用。越界、下标过大、非 type list 都返回
  `no_exist_type`，不产生硬编译错误。

### flags 驱动的 driver（driver MSO）

控制面不再靠 `chunk_tail<Continue, AtBudget, ...>` 一组偏特化，而是一个 driver MSO：

```cpp
meta_states_object<driver_seed_flags<Budget>::value, driver_fn<Policy>>
```

driver 的 128 位就是它的寄存器。低 64 位是数据/计数器，高 64 位是控制/状态：

| bits | 字段 | 宽度 |
|---|---|---|
| 0..15 | `pc` | u16 |
| 16..23 | `remaining` | u8 |
| 24..39 | `chunk_index` | u16 |
| 40..47 | `chunk_round` | u8 |
| 48..55 | `timer0` | u8 |
| 56..63 | `timer1` | u8 |
| 64..71 | `phase`（run/more/done） | u8 |
| 72 | `observes` | bit |
| 73 | `has_more` | bit |
| 74 | `boundary` | bit |
| 75 | `stopped` | bit |
| 76 | `paused` | bit |
| 77 | `yielded` | bit |
| 78 | `skip` | bit |
| 79 | `error` | bit |
| 80..95 | `policy_state` | u16 |
| 96..127 | `user` | u32 |

- `driver_fn<Policy>` 有 `round` / `more` / `decide` 三个窗口；默认
  `default_driver_policy<Budget>` 实现预算、phase 和 timer tick。
- `chunk` / `driver` 各只有一个类：读 `phase`/`remaining`，用 `if constexpr`
  走 run/more/done；段尾的 driver/state/feed/has_more 由 `flags_end` 一路传上来。
- 回调里读 driver flags（looper 的打包视图和 pipe 视图都暴露
  `Stage::driver`，表示本轮开始前的 driver 状态）：

```cpp
loop::for_each([](auto stage) {
  using D = typename decltype(stage)::driver;
  constexpr auto remaining =
      D::flags::template get<u8, meta_states_looper_details::driver_control::remaining_shift>;
  constexpr auto phase =
      D::flags::template get<u8, meta_states_looper_details::driver_control::phase_shift>;
});
```

- timer0/timer1 每轮递减到 0；`driver_decide` 把 `skip_t` / `yield_t` /
  `stop_t` 写进 `skip` / `yielded` / `stopped` 位，loop 的 `stop` 还会把
  phase 置为 done。
- 自定义 policy 需提供 `seed_remaining` 和 `round` / `more` / `decide` 窗口（继承 `default_driver_policy<Budget>` 即可）。looper 用 `meta_states::looper_with_policy` /
  `meta_states::run_with_policy<..., Policy>`；pipe 的 `run<Rec, Con, Main, Policy>`
  也接受 policy（默认 `default_pipe_driver_policy`）。


`stream_states_co` / `node_con` 的用户 Fn 除了返回 flags，还可以返回三种决定：

- `skip_t`（或 `skip()`）：本轮不收/不发，**循环继续**（不碰 `G_CONTINUE`）；
- `yield_t`（或 `yield()`）：本轮收/发，循环继续；
- `stop_t`（或 `stop()`）：结束循环。

TMP 里 `apply` 是类型别名，所以写 `using apply = yield_t;` / `skip_t` / `stop_t`；
`skip()` / `yield()` / `stop()` 是同一组标记的 constexpr 函数形式，方便在
`decltype(...)` 或 constexpr 辅助代码里用。pipe 的 skip/yield 会同时处理
`PIPE_EMIT`，不会误伤 `G_CONTINUE`。完整例子见
`examples/decision_smoke.cpp`（pipe filter、pipe stop、looper skip/yield）。

`for_each` / `for_each_forward` 也会用 `invoke_result_t` 识别回调返回类型：

- `stop_t`：立即停止，不再调用后续回调（跨 chunk 也不会进入下一段），返回 `stop_t`；
- `skip_t` / `yield_t`：不作为观察值，继续遍历；如果它是最后一个回调，返回该标记，
  否则返回后面观察到的值。

完整例子见 `examples/for_each_decision_smoke.cpp`（含跨 chunk 的 stop）。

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

`r[k]` 与"迭代器带下标构造"是同一份代码（125 条指令逐条相同），1.25× 的代价来自
越界检查 + 从静态偏移表取偏移再相加；走 k 步 `++` 只多 ~6%。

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
`r.at<T>(k)`，并保留 variant 的受检读取作为参考。索引来自运行期数组，数据在计时前
生成；每轮通过编译器屏障防止重复扫描被外提，交替测量并报告中位数和校验结果。
同时测量唯一匹配的 u64 和在三个槽位间变化的 u32，后者用于监测回退路径退化。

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
   tag，`r[k]` 代理要比 tag 更强的三件事（区间、非空、类型位图），所以 G2 里
   1.25× 对 1.13×；但把类型放回编译期（`switch (k) → get<I>`）就是 0.98×，
   反超 `variant` 和 native。**能静态知道的就别交给类型擦除**。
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

- **偏移表**：`meta_pipe` 把类型流依次灌进 `meta_aligned_iterator<>`，正向用 `meta_ostream<>`
  收成"绝对偏移表"，反向用 `meta_rostream<>` 收成"逆序的绝对坐标表"（偏移仍相对缓冲区
  起点，只是顺序反了）。两个迭代器各用自己的表，槽位号就是表的下标，不做跨表换算；
  `offsets[i]` 是绝对偏移而不是相邻差值，`++` 只查表重新定位。
- **`type_mask`**：放一个 MSO 在 rec 位上跑一次类型流，flags 就是位图——每步
  `flags = (flags << 1) | 命中位`，走完 N 步后把低 N 位按位反转一次（SWAR），得到
  `bit i = 第 i 个类型命中`。不需要计数字段；位图用满 128 位，所以类型上限 128
  （`aligned_iterator_storage` 里 `static_assert`，超限直接拒绝而不是给出错误的 `safe()`）。
- **匹配方向**：只放行"加 const"——`U == T` 可以，`U 加 const == T` 可以（`&` → `const&`
  的限定转换），`U 去 const == T` 拒绝。引用本身没有 cv，const 加在所指类型上，所以统一
  `remove_reference` 之后判。
- **受检代理**：`range[i]` 按值返回代理（两个机器字：`ptr` + 槽位号）。不能返回 `Ty_i&`——
  这一格是异构的，range 元素没有统一类型；返回引用就得在 range 里存可变代理成员
  （const 对象里的可变状态、两个迭代器共享、并发互踩）。代理的拷贝赋值被删除：
  `*it1 = *it2` 会静默重绑迭代器而不是写值，要写值就 `*it = value`。
- **运行期数值操作数**：代理是异构的，操作数走一条统一通道（`std::uint64_t` 精确整数 /
  `double` 浮点增量）。给每个运算符再加一族浮点重载会让重载集翻倍；操作数做成小类型则
  运算符保持"一运算符一模板"、操作表只有一种签名。算术用 `double`（与既有结果一致），
  比较用 `long double`（能精确表示 `uint64` 与 `double`）；浮点操作数必须是整数值，
  非整数增量直接拒绝而不静默截断。
- **反向迭代器**：直接吃 `meta_rostream` 的逆序绝对坐标表——状态是反向序号
  （`rend == sizeof...(Ty)`，与 `std::reverse_iterator` 同语义），地址取同一张表的
  `offsets[j]`，代理按逆序类型列表实例化（位号就是 `j`），`destroy` 让该槽位的 `seek_to`
  干活。
- **视图语义**：`range` 与 `tuple-like` 并存（和 `std::array` 同形状）——运行期 `r[i]` 给
  均匀的受检代理，编译期 `get<I>(r)` 给精确类型引用（`base + 常量偏移 + launder`，
  零检查、不查表）；const 不向元素传播，const range 上 `get<I>()` 仍是 `T&`。
- **异常优先级**：越界 → 空指针 → 类型不匹配；`get<I>(r)` 与代理一致。
- **安全访问**：`Alignment` 必须保证每一格对上 `alignof(T)`，或目标允许未对齐访问
  （判据 `alignof(T) | Alignment`，与 `meta_iostream::layout_is_aligned` 一致）；线上数据
  用 `meta_wire_iterator`（按值 + 字节拷贝，不解引用）。
- **构造/析构**：`initialize` 构造全部元素，异常时按逆序清理已经构造的前缀；析构同理。
  引用槽位归一化成 `std::reference_wrapper`，所以必须传 `std::ref` / `std::cref`。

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

未对齐访问：弱对齐 CPU（老 ARM、MIPS、SPARC、默认 `-mstrict-align` 的 RISC-V…）上
`alignment < alignof(T)`（典型 packed = 1）是 UB，严重时直接 fault。编译期判一次：
`alignment == 0`（默认）按类型自己的 `alignof`，否则必须是 2 的幂并作为统一边界；
只有每一格都对齐、或目标明确允许未对齐访问时才真正解引用。确知目标支持时定义
`META_IOSTREAM_ALLOW_UNALIGNED=1`。

偏移递推用 `start + ((-start) & (align - 1))` 向上取整：与
`(start + align - 1) & ~(align - 1)` 等价，但只有取负 + 与 + 加，`start` 接近 `SIZE_MAX`
时不会溢出，编译期求值同样没有除法/取模。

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
`run<stream_states_co<>, meta_iterator, ...>` 负载的实测（GCC 16.2，`-std=c++23
-fsyntax-only`，取 2-3 次最好值）：

| 列表长度 | 旧 `pop_front` | 新游标（`exp_select_from`） | 新游标（`__type_pack_element`） |
|---|---|---|---|
| 256  | 2.95s | 2.99s | 2.74s |
| 1024 | 12.6s，模板实例化 2430M | 10.8s | **9.3s，1053M** |
| 2048 | 32.1s | 23.1s | **18.2s** |

差距随列表长度放大；短列表（个位数元素，如 `pipe_smoke` / `composition_smoke` 里的用例）
基本持平（±5% 以内，落在噪声范围）。

## 函数绑定与函数链：`function_binder` / `function_series`

对标 select_type 的 `exp_function_binder` / `exp_function_series`，但存储形态完全不同：

| | select_type 旧写法 | 本仓库 |
|---|---|---|
| 参数栈 | `std::tuple` + `exp_node` 链表，每槽一个 `shared_ptr` 节点 | 一块内联 `std::byte` 缓冲 + `type_safe_aligned_range` 布局 |
| 堆分配 | 构造时 N 次 `make_shared` | 0 |
| 运行期下标 | 沿链表递归 + `typeid` 检查 | 槽位号分派 + 编译期偏移表 |
| 返回值 | `std::tuple` | 同样按 `aligned_range` 布局的对齐缓冲 |
| 组合 | `exp_shared_node` 串 EFB | binder 也排在 aligned_range 缓冲里（`meta_pipe` 生成偏移表） |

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
`meta_pipe` 的 `aligned_offset_stream` 生成，构造 / 寻址 / 销毁全走 `seek_to` 的编译期偏移。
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

`drive()` / `for_each()` 走的是标准 looper 管线，没有自造 receiver/条件：

```cpp
using loop = meta_states::run<
    meta_ios::stream_states_co<>,
    meta_iostream::meta_jostream<exp_list<>>,
    meta_iostream::index_sequence_istream<stage_count>>;
loop::for_each(...);   // drive() / for_each() 共用同一个 series_loop
```

`meta_jostream<>` 在这个仓库里要写成 `meta_jostream<exp_list<>>`（它需要一个收集列表的
初始类型）。`index_sequence_istream<stage_count>` 产生恰好 N 轮，`stream_states_co<>`
自己处理流结束，不需要自定义 stop 条件，也不需要 repeat + 手工关 `G_CONTINUE`。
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

- `u64`: one native word; every bit operation is a native integer op. The looper and
  every stream carry **two explicit u64 words** (looper word + user word) instead of a
  single 128-bit value.
- `segment_bank<N>`: N independent u64 segments for wide state; there is deliberately
  no implicit conversion between the bank and the u64 carrier.

The former class-type 128-bit carrier has been removed from the
repository together with its header. Code that used to spell a two-word
literal now passes the two u64 words separately (or uses a `segment_bank` when the
state really needs more than 64 bits).

```cpp
using seeded = flags_operator<condition_seed>::set<u64, 8, 42>;
using next = seeded::inc<u64, 8>;
static_assert(next::get<u64, 8> == 43);
static_assert(next::get<u64, 0> == condition_seed);
```

`inc` / `dec` truncate inside the field; `add_at` / `sub_at` let carries and borrows
leak into adjacent fields. Shifts past 64 are rejected at the field definition.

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
类型列表摊成参数。所有上层组件（元对象、流、looper 条件）都经由这一层，所以新增
对象种类时只改协议实现，调用方不需要跟着改。

惰性二选一是同一层里最容易写错的地方：

- `select_if_t<con, ThenFn, ElseFn, Args...>`：两个分支都以元函数（thunk）传入，
  只有被选中的那个会被 `meta_invoke`；未选中的分支完全不参与实例化，因此允许它本身
  ill-formed。不要用 `std::conditional_t` 代替——`conditional_t` 会两个分支都实例化。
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

```sh
g++ -std=c++23 -O0 -I. -o smoke examples/condition_smoke.cpp && ./smoke
g++ -std=c++23 -O0 -I. -o pipe examples/pipe_smoke.cpp && ./pipe
g++ -std=c++23 -O0 -I. -o aligned examples/type_safe_aligned_smoke.cpp && ./aligned
g++ -std=c++23 -O0 -I. -o binder examples/function_binder_smoke.cpp && ./binder
g++ -std=c++23 -O0 -I. -o series examples/function_series_smoke.cpp && ./series
g++ -std=c++23 -O0 -I. -o series_winapi examples/function_series_winapi.cpp && ./series_winapi
g++ -std=c++23 -O0 -I. -o window_series examples/window_series_smoke.cpp && ./window_series
g++ -std=c++23 -O0 -I. -o winapi_ui examples/winapi_ui_smoke.cpp && ./winapi_ui
g++ -std=c++23 -O2 -I. -o abi_range examples/meta_abi_range_smoke.cpp && ./abi_range
g++ -std=c++23 -O2 -I. -o abi_switch examples/abi_switch_smoke.cpp \
    assemble/abi_switch_win64.s assemble/abi_switch_probe_win64.s && ./abi_switch
g++ -std=c++23 -O2 -I. -o execution_context examples/execution_context_smoke.cpp && ./execution_context
g++ -std=c++23 -O2 -I. -o type_name examples/type_name_smoke.cpp && ./type_name

# 尺寸 / 吞吐对照
g++ -std=c++23 -O2 -falign-functions=64 -falign-loops=32 -I. \
    -o bench_binder bench/function_binder_bench.cpp && ./bench_binder
```

## 文档

- [meta_states_looper.md](meta_states_looper.md) —— 引擎设计说明与用法
- [meta_execution_context.md](meta_execution_context.md) —— naked 换栈、ABI 栈区间、协程里的 `static_function_series`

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
| `meta_execution_context.hpp` | [meta_execution_context.md](meta_execution_context.md)「浮点控制状态」「stack_arena 与入口槽位」 |
| `meta_states.hpp` | [meta_states_looper.md](meta_states_looper.md)「2. 对外入口在哪」「3. flags」「11. 计时器机制」 |
| `meta_states_looper.hpp` | [meta_states_looper.md](meta_states_looper.md)「22. 内部实现要点」+ 全书 |
| `meta_iostream.hpp` | 本文「字节布局迭代器」、[meta_states_looper.md](meta_states_looper.md)「15.4 流的协议形状与实现约定」 |
| `meta_function_binder.hpp` | 本文「binder 的参数栈与槽位映射」 |
| `meta_function_series.hpp` | 本文「函数链」 |
| `meta_stream.hpp` | 本文「Pipe（meta_pipe）」各节、「节点内部：fold、事件位与结算」 |
| `type_safe_aligned_iterator.hpp` | 本文「对齐布局实现」 |
