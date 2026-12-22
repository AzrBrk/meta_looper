# meta_states_looper 教学文档

本文面向 C++23，公开入口在 `meta_states.hpp`；需要流条件或管道时包含 `meta_ios.hpp`。

## 1. 这个库是做什么的

`meta_states_looper` 用模板实例化展开循环。双槽执行四个窗口，单槽只执行③④，编号不变：

| 窗口 | 公开常量 | 观察对象 |
|---|---|---|
| ① | `pre_gen_exec`（0） | 推进前的生成器 |
| ② | `post_gen_exec`（1） | 推进后的生成器 |
| ③ | `pre_rec_exec`（2） | 接收前的接收器 |
| ④ | `post_rec_exec`（3） | 接收后的接收器 |

生成器提供输入，接收器更新状态，条件向每个窗口发指令。引擎调度对象，但不理解
`end_of_list`；对有限流使用 `meta_ios::stream_states_co<>` 或自行实现停止条件。

## 2. 对外入口在哪

`meta_states.hpp` 在 `meta_states` 中公开门位、窗口号、计时器工具、`states_executor`、
`ret_origin`、`make_condition`、`run`、`looper` 和 `pack_stream`。
`meta_ios.hpp` 再聚合元对象流、流控制、管道和组合算法。

## 3. 最重要的概念：flags

窗口函数可见的控制状态是两份独立的原生 `u64`（`L` / `U`），不拼成一个 128 位数，
也不经过 MSO 的 flags。looper 内部另有一个第三字 `X`，不进入窗口函数参数；
它用于引擎/ISA 内部控制，见 §5.4。

| 字 | 字段（从低到高） |
|---|---|
| looper word `L` | `GATES` 0..7、`WINDOW` 8..9、`TARGET0` 10..12、`TARGET1` 13..15、`T0C` 16..23、`T1C` 24..31、`POS` 32..47、`FLAGS` 48..55、`T_READY / T_VALID / T_EQ` 56..58、`EXT` 59、`FUEL` 60..63 |
| user word `U` | `MAIL` 0..15、`USER` 16..63 |
| internal word `X` | `r0..r7`（8 位，LSB→MSB）；可组合为 `R0..R3`（16 位 H/L）。`MOVSB` 使用 `r0=src`、`r1=dst`、`r2=count[7:0]`、`r3` 的 bit0=方向、bit1=count[8]，其余位和 `r4..r7` 留给后续控制 |

窗口函数还可以声明一份可选的扩展内存（`Fn::memory`）：它是一组 `u64` 段（1..32 段），由
`meta_states_looper` 随 `L` / `U` 一起维护，不占 `L` / `U` 的位。窗口函数每次只看到
当前选中段的 `u64`，换段要用 `EXT.MEM.SEL` 指令（见 §5.2）。

`X` 随 `L` / `U` / 窗口内存一起跨窗口、跨轮、跨 chunk、`POP_GEN` 与单槽切换传递，
窗口函数既收不到也读不到它；窗口函数只能通过 `LDIW` / `MOVSB` 指令间接影响它。

`FLAGS` 的 8 位布局（`stream_cond64` 的位连续贴低端，剩余位连续）：

| `FLAGS` 位 | 含义 |
|---|---|
| 0 | `no_generator`（无生成器） |
| 1 / 2 | 入口生成器 / 接收器未初始化 |
| 3 / 4 | 入口生成器 / 接收器有 initializer 但不能无参初始化 |
| 5 | `round_plan`（整轮计划启用） |
| 6 | `forward_direction`（置位型，`G_FORWARD` 产物前插） |
| 7 | `pop_gen`（本轮结束后移除生成器，切换时清零） |

### 3.1 控制位

| bit | `meta_states` 常量 | 作用 |
|---|---|---|
| 0 | `G_CONTINUE` | 允许本轮进入或继续；较早窗口的停止不能被后续窗口撤销 |
| 1 | `G_CALL_RECEIVER` | 在窗口③之后接收 |
| 2 | `G_CALL_GENERATOR` | 在窗口①之后推进 |
| 3 | `G_NOT_SKIP` | `OBS`，允许观察回调 |
| 4 | `G_FINISH` | 截断本轮后续窗口，不等于停止循环 |
| 5 | `G_FORWARD` | 提交本窗口观察对象的产物，供 `for_each` / `for_each_void` 累积；方向由 `FLAGS.forward_direction` 决定；不交换对象 |
| 6 | `G_INITIALIZE` | 在执行点用初始化替代推进或接收 |
| 7 | `G_CONSUME` | `for_each_forward` 本轮是否消耗当前参数 |

### 3.2 读写字段

`meta_core64::lw` 提供 `pos_v`、`window_v`、`gates_v`、`target0_v` 等字段读取。
引擎维护 `L`；条件通过返回指令而非写回 `L` 来请求改门或装表。
用 `meta_core64::uw::user_v(U)` 读取右对齐的 48 位用户区，
`uw::with_user(U, bits)` 替换用户区并保留 `MAIL`。
同一轮各窗口的 `POS` 一致；轮尾只递增一次，窗口复位为 0。`POS` 是 16 位：
`0xFFFF` 是终止哨兵，到达后无条件停机、不再递增或回绕，最后可观察索引为 `0xFFFE`。
`FLAGS` 由 looper 维护，条件通过 `round_entry_looper` 钩子或 `GATES` 指令更新；
`forward_direction` 只能由 `f_gates` 的 A8 置位，清除需要新的 looper 种子。

## 4. 默认条件种子

引擎从 `POS = 0`、窗口 0、双空计时器和 `meta_core64::gates::defaults` 开始。
默认门位为 `CONT | REC | GEN | OBS | CONSUME`，没有 `FWD`、`FINISH` 或 `INIT`。
条件的 `Seed` 初始化 `U`；流条件还可通过 `seed_looper_flags<Rec, Gen>()` 把入口类型事实
写入 `L.FLAGS`。正常窗口的 `MAIL` 从 `NOP` 开始，除非本轮有预置门位。
默认流条件的 `USER` 种子为 `u64{0}`。

## 5. 如何写一个 Executor

值面窗口函数不是带 `apply` 的元函数。它读取 `Window`、`L`、`U` 和完整元对象 `Obj`，
返回新的 `U`。`ops::yield(U)` 发出 `NOP`，请求默认门位并保留 `USER`。

```cpp
#include "meta_states.hpp"

struct passthrough {
  template <meta_states::u8 Window, meta_states::u64 L, meta_states::u64 U,
            meta_objects::meta_object_t Obj>
  static constexpr meta_states::u64 value = meta_stream64::ops::yield(U);
};

using condition = meta_loop64::window_condition<meta_states::u64{0}, passthrough>;
```

也可按窗口号特化：`states_executor<Exec>` 将 `value<Window, L, U, Obj>` 分派给
`Exec<Window>::value<L, U, Obj>`；未定制的窗口可继承 `ret_origin<Window>`。

```cpp
#include "meta_ios.hpp"

using namespace meta_states;

template <u8 Window>
struct exec : ret_origin<Window> {};

template <>
struct exec<post_rec_exec> {
  template <u64 L, u64 U, meta_objects::meta_object_t Obj>
  static constexpr u64 value = meta_stream64::ops::with_obs(
      meta_stream64::ops::yield(U), meta_core64::lw::pos_v(L) == 1);
};

using condition = meta_ios::stream_states_co<make_condition<states_executor<exec>>>;
```

`make_condition<Executor>` 仍是值面 Fn，不是可以直接传给 `run` 的载体。
普通握手期间同一窗口可能调用 Fn 多次：它以 `ACK` 交付 `U` 和当前投影的 `L`；
返回收到的原字表示接受，重复同一请求也会收敛。状态更新宜写成幂等操作。
无效指令或超出握手预算仍未收敛会在编译时报错。

### 5.1 EXT：轮内类型比较与显式续谈

`MAIL` 的 FAMILY 6 是 `EXT`：低 3 位为族，位 3..7 是 opcode，位 8..14 是 7 位操作数
（opcode 0..3 必须为零；opcode 20 使用低 5 位作段号，高 2 位必须为零），位 15 是
`MORE`。opcode 4/5/6 分别是 `LDIW`、`MOVSB`、`MOVSB.BATCH`（见 §5.4）。
FAMILY 7 是 `EXT.MEM` 的修改指令（编码与用法见 §5.2）。
`meta_stream64::ops` 的以下构造器都保留 `USER`：

| opcode | 调用 | 效果 |
|---|---|---|
| 0 | `uplcmpt(U)` | 用当前 `operand` 覆盖类型寄存器，置 `T_READY`，清除旧比较结果 |
| 1 | `cmpt(U)` | 用 `std::is_same_v` 精确比较寄存器与当前 `operand`，置 `T_VALID` 并更新 `T_EQ`，不消耗类型 |
| 2 | `clrcmpt(U)` | 清空寄存器和三个类型标志，不读取 `operand` |
| 3 | `pop_gen(U)` | 请求轮尾移除生成器，不读取 `operand`，不改变本轮比较结果 |
| 4 | `ldiw_prefix(U, imm, more)` | 双字 `LDIW` 的第一字；后续按 payload 请求协议返回 `ldiw_payload(U, reg, imm)` |
| 5 | `movsb(U, more)` | 按 `X` 的当前指针复制一个字节并更新指针/计数 |
| 6 | `movsb_batch(U, more)` | 按 `X` 的当前指针批量复制剩余字节 |
| 20 | `mem_sel(U, seg, more)` | 切换 `value` 可见的当前段；不修改内存，见 §5.2 |

上传和比较时才实例化 `Fn::operand<W,L,U,Obj>`。这里 `L` 是执行本指令前的窗口状态
（已应用种子并进入 EXT），`U` 是带这条指令的请求字，不是交给 `value` 的 ACK。
用 `states_executor<Exec>` 时对应 `Exec<W>::operand<L,U,Obj>`。`void` 也是合法类型；
未上传就比较会编译报错。以下示例在 W1 上传生成器产物，W2 只接收 `int`：

```cpp
#include "meta_stream64.hpp"
using namespace meta_core64;
using namespace meta_stream64;

struct receive_int {
  template <u8 W, u64, u64, meta_objects::meta_object_t Obj>
  using operand = decltype([] {
    if constexpr (W == 1) return std::type_identity<meta_objects::meta_produce_t<Obj>>{};
    else return std::type_identity<int>{};
  }())::type;

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj>
  static constexpr u64 value = [] {
    if constexpr (W == 1) return ops::uplcmpt(U);
    else if constexpr (W == 2 && !lw::ext_v(L)) return ops::cmpt_more(U);
    else if constexpr (W == 2) return ops::with_rec(U, lw::t_eq_v(L));
    else return ops::yield(U);
  }();
};
```

默认执行后**立即结束本窗口通讯**，不再生成 ACK。第二参数传 `true` 才继续；
`cmpt_more(U)` 即 `cmpt(U, true)`。每次 `MORE` 消耗一次窗口预算（初值 15），
用更新后的 `L` 和 ACK 再调用一次 `value`，重复指令也照常执行。此时 `lw::ext_v(L)`
为真，`lw::fuel_v(L)` 是剩余次数；耗尽后再要求续谈会编译报错。返回 ACK 表示接受，
返回普通指令则结算该指令并结束，不再进入普通握手。普通路径的 Fuel 和收敛规则不变。

`MORE` 不控制窗口或轮次的推进。EXT 本身不重建门位，流规则仍可压制门位。
`EXT / FUEL` 在窗口结束时清除；类型寄存器及 `lw::t_ready_v`、`lw::t_valid_v`、
`lw::t_eq_v` 可供本轮后续窗口读取，轮尾清除。跳过握手的窗口不会读取类型操作数。

### 5.2 窗口扩展内存与 EXT.MEM

窗口函数可以声明一份可选的 `u64` 段内存：

```cpp
struct count_rounds {
  u64 memory[1] = {0};  // 也可以写成 static constexpr

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 value = [] {
    if constexpr (W == 3)
      return meta_stream64::ops::mem_set(
          U, 0, 0, meta_core64::isa::mem_width::bits64);
    else
      return meta_stream64::ops::yield(U);
  }();

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 memory_value = Memory + 1;
};
```

`Fn::memory` 可以是静态 `constexpr u64` 数组，也可以是默认可构造窗口函数里的非静态
`u64` 数组成员；段数 1..32。`meta_states_looper` 入口（以及 `run` / `looper`）直接读取
这个数组的元素作为初始内存，不会从零另建一份初值，初始选中段固定为 0。如果窗口函数由
`stream_states_co<Fn>` / `stream_cond64<Fn>` 包装，包装器通过 `memory_source`
把内层 Fn 交给入口追溯内存。`make_condition`、`states_executor` 和 `meta_pipe`
节点条件不支持内存转发；带内存声明的条件在这些入口会被状态协议拒绝。

`value` 和 `memory_value` 的第 5 个参数都是**当前选中段**的 `u64`，不是整张数组，
也不是段号；Fn 若要记录当前段，需自己跟踪发过的 `SEL`。段号只保存在引擎状态里，
`state::memory_segment` 和 `pack_stream::memory_segment` 可读。

EXT.MEM 的修改指令使用 FAMILY 7，`MAIL` 布局如下：

| 位 | 字段 |
|---|---|
| 0..2 | FAMILY = 7 |
| 3..4 | 操作：SET / OR / AND / XOR |
| 5..6 | 位宽码 0..3 → 8/16/32/64 位 |
| 7..11 | 段号 0..31（5 位） |
| 12..14 | 段内字节偏移 0..7 |
| 15 | `MORE` |

`MEM.SEL` 是 FAMILY 6 的 opcode 20：7 位操作数的低 5 位是段号，高 2 位必须为 0，
`MORE` 仍是位 15；它没有段内偏移字段。`isa::valid` 拒绝字段越界组合。合法修改要求
`offset*8 + width <= 64`：
8 位宽可用 offset 0..7（整段 8 个字节位置都能用），16 位宽 0..6，32 位宽 0..4，
64 位宽只能 0。这样段内不会只剩最低几位可用。

构造器是 `ops::mem_set/or/and/xor(word, segment, offset, width, more)`；`offset` 是
字节号，`width` 是 `meta_core64::isa::mem_width`（`bits8` / `bits16` / `bits32` /
`bits64`），`segment` 是 0..31 的 `u8`。`ops::mem_sel(word, segment, more)` 切换选中段。

修改类指令用 `Fn::memory_value<W,L,U,Obj,Memory>` 取得原始 `u64` 操作数，引擎先按
width 取低位，再左移 `offset*8`：

- `SET`：目标字段替换成操作数；
- `OR` / `AND` / `XOR`：目标字段与操作数按位运算；
- 目标字段之外的位保持不变；width=64 时是整段。

`memory_value` 的 `L` 是执行本指令前的窗口状态，`U` 是带该请求字的 EXT 指令；
它只看到当前选中段的 `u64`，**看不到非选中目标段的旧字段值**。需要读改写字段时先发
`MEM.SEL` 选中目标段。修改类指令不改变选中段；只有 `MEM.SEL` 改变选中段，且不读取
`memory_value`。

`MEM.SEL` 和修改类指令都检查段号小于声明的段数、字段不越过 64 位边界，越界是编译期
错误。没有声明内存却执行 EXT.MEM、或修改类指令缺少 `memory_value`、或内存型 Fn 只
提供四参 `value`，也都会在编译期报错。EXT.MEM 保留类型寄存器及 `T_READY/T_VALID/T_EQ`，
不重建门位；
带 `MORE` 时可以连续执行，后续 `value` / `memory_value` 会看到更新后的选中段/段值，
FUEL 规则与普通 EXT 相同。

内存和选中段随状态跨窗口、跨轮、跨 chunk 传递；`G_INITIALIZE`、`POP_GEN` 不重置它们。
`run::type`、`pack_stream` 和 `state` 公开 `memory`（`window_memory_state<N>`，
含 `.bank.segments[i]` 与 `.selected`）、`memory_size`、`memory_segment`、
`memory_value`（当前选中段值）；声明了内存时还直接公开 `memory_bank`（完整的
`segment_bank<N>`，可读 `.segments[i]`），未声明内存时不提供该成员。未声明内存时
`memory_size == 0`，旧四参窗口函数完全按原路径运行。整张 bank 只存在于 loop state，
不会传进 `value` 或通讯。
窗口结构体里的数组只提供初值，不会被回写；循环中更新后的当前内存要从上述 state /
视图读取（编译期引擎需要保存当前值的快照）。

### 5.3 stream_states_co 的窗口内 U 位分配

`stream_states_co` 的窗口函数可以用窗口内存保存一份 U 的占位 bitmap，在 `value` 内
申请 USER 位，不再手写 `occupied_mask`。约定 bitmap 放在窗口内存的一段（默认第 0 段，
初始选中段就是 0）：bit=1 表示该 U 位已分配，完整 U 字位号与 `U` 相同；段内预置的
bitmap 会直接生效。

在窗口函数里：

```cpp
// value<W, L, U, Obj, Memory>
constexpr u64 mask = meta_stream64::window_balloc<u8>(Memory);
// mask 是完整 U 字位号；若要操作 USER 相对位号，右移 uw::user_shift
constexpr u64 user_mask = mask >> meta_core64::uw::user_shift;

// 用 mask 读写 U 的 USER 位后，返回提交指令
return meta_stream64::window_balloc_commit(
    meta_stream64::ops::user(U, new_user));

// memory_value 钩子返回同一个掩码
template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
static constexpr u64 memory_value = meta_stream64::window_balloc<u8>(Memory);
```

`window_balloc<T, Scope>(Memory)` 把 `Memory` 中置位的位点当作已占用，返回一段连续空
字段的完整 U 掩码；MAIL、流保留区的 16 位按 `balloc` 规则自动排除，pipe 范围
还会排除 pipe 状态位。它不直接改内存。`window_balloc_commit<Segment = 0>(word, more)`
生成一条对 bitmap 段做 `MEM.OR`（整段 64 位、offset 0）的指令；窗口函数必须返回这条
指令，并由 `memory_value` 返回同一掩码，引擎执行时才会把占位写回 bitmap。两次
`window_balloc` 都读同一个指令执行前的 `Memory`，因此掩码一致。

默认使用第 0 段；`window_balloc` 读取当前选中段，所以调用时当前段必须就是该 bitmap 段
（初始为 0，换过段要先切回）。其他段可继续放数据；若 bitmap 放在别的段，把该段号传给
`window_balloc_commit<Segment>` 并确保已选中它。一次 `value` 内申请多段时，后续调用
传入 `Memory | 已有 mask`，`memory_value` 返回所有新掩码的并集；后续窗口/轮次通过
更新后的 `Memory` 看到新 bitmap，因此每次不带保护地调用都会申请新位。

这只是 stream 层 helper，looper 不参与分配逻辑；旧的编译期
`meta_stream64::balloc<T>(occupied_mask, scope)` 仍可用于固定字段布局。`meta_ios`
也导出了这两个名字。

### 5.4 内部控制字 X 与 LDIW / MOVSB

`X` 是 looper 内部的第三状态字，不进入 `value<W,L,U,Obj,Memory>`，也不存门位或
窗口内存数据。它按 8 个 8 位寄存器 `r0..r7` 使用，并可组成 4 个 16 位寄存器：

```text
R0 = { H:r1, L:r0 }   R1 = { H:r3, L:r2 }
R2 = { H:r5, L:r4 }   R3 = { H:r7, L:r6 }
```

当前 `MOVSB` 固定使用：

```text
r0 = 当前源字节地址 (8 位)
r1 = 当前目标字节地址 (8 位)
r2 = 剩余计数低 8 位
r3.bit0 = 方向（0 前向递增/加，1 反向递减/减）
r3.bit1 = 计数第 9 位
r3 其余位和 r4..r7 留给后续内部控制
```

计数是 9 位。Fn 用两条 `LDIW` 初始化 `R0`（src/dst）和 `R1`（count/flags），
再用 `MOVSB` 或 `MOVSB.BATCH` 执行。`r0`/`r1` 是“当前字节”的地址：前向复制由 Fn
装入起点，反向复制由 Fn 装入终点；引擎只按方向递增或递减，不自动计算终点。
计数 `256` 表示为 `r2 = 0`、`r3.bit1 = 1`；`count` 必须不超过实际窗口内存容量
（`Fn::memory` 段数 × 8，最多 256 字节）。

`LDIW` 是双字指令：

```text
第一字: 0..2 FAMILY=6 | 3..7 opcode=4 | 8..14 imm[6:0] | 15 MORE
第二字: 0..8 imm[15:7] | 9..10 目标寄存器 R0..R3 | 11..15 必须为 0
```

第二字不是普通 MAIL 指令，而是一个 payload。引擎看到第一字后会自动向 Fn 请求第二字：
它构造一条 **ACK bit15=1** 的 payload 请求；Fn 用
`meta_core64::isa::ack_payload(meta_core64::uw::mail_v(U))` 识别，并在该次 `value`
中返回 `meta_stream64::ops::ldiw_payload(U, reg, imm)`。`stream_cond64` 等流包装器
会直接转发这个 payload，不按普通指令施加流规则。第一字的
`MORE=1` 时，装载 `X` 后继续正常 EXT 链，Fn 会以普通 ACK 再收到一次调用并可以返回
`MOVSB`/`MOVSB.BATCH` 等下一指令；`MORE=0` 时装载完成即结束本窗口。payload 字中的
`U.USER` 保留为后续指令/窗口的 user 状态。`LDIW` 不要求窗口内存；`MOVSB*` 要求。

```cpp
// Fn 中的典型顺序（这里只表示要发出的指令）：
// 1) ldiw_prefix(U, (dst << 8) | src, true)  -> payload 请求时返回 ldiw_payload(...)
// 2) ldiw_prefix(U, (flags << 8) | count_low, true)
// 3) movsb(U) 或 movsb_batch(U)
```

`MOVSB` 复制一个字节并要求计数非零；复制后 `r0/r1` 按方向 ±1（模 256）、`count--`。
`MOVSB.BATCH` 在 `count==0` 时为 no-op；否则校验整段源/目标范围后按方向复制全部字节，
并把 `count` 清零、`r0/r1` 按方向移动 `count`。前向要求
`addr + count <= capacity`，反向要求 `addr + 1 >= count`；地址或计数越界、无窗口内存、
`MOVSB` 计数为零都会在编译期报错。两条 `MOVSB` 都保持类型寄存器、`T_*` 标志、门位和
当前选中段不变；空 `X` 初始为 0，`X` 随状态跨窗口/轮/chunk 保存。

这是 looper 内部寄存器，不是窗口函数参数；窗口函数不能读取 `X`，已有四参/五参 Fn
协议不变。`R2`/`R3` 和 `r3` 高位留给后续控制结构。当前支持路径为
`meta_loop64` / `meta_states_looper` / `stream_run` / `meta_looper64`；
`meta_pipe` 的每节点状态尚未带独立 `X`，不要在 pipe 节点里依赖这些指令。
`MOVSB` 只做窗口内存到窗口内存的字节复制，不负责把参数或外部对象写进内存。

## 6. 如何创建条件对象

- `meta_loop64::window_condition<Seed, Fn>`：独立条件，只携带 `seed` 和 `function`；
  窗口函数若有 `memory`，`meta_states_looper` 从 `function`（经 `memory_source`）加载，
  条件载体本身不另存一份。
- `meta_ios::stream_states_co<Fn, Seed>`：为窗口函数加上流规则。两个参数均可省略。
- `meta_ios::stream_run<Receiver, [Generator], Args..., [Condition]>`：直接返回可用
  `::type` 和 `::for_each` 的执行类型。先从末尾取出满足 `window_condition_t` 的条件，
  再把剩余参数中的首个位置识别为可选生成器（仅当该位置是元对象），其他参数作为 `Args...`。
  无生成器可写 `stream_run<Receiver, Args..., Condition>`；如果首个 `Args` 本身是元对象，
  则显式写 `meta_empty_o` 消歧。省略条件时自动生成默认流条件及种子（见 §13）；
  显式条件（如 `stream_states_co<Fn, Seed>`）及其种子原样使用。

## 7. Receiver 和 Generator 是什么

两者满足元对象协议。双槽中生成器推进用 `meta_invoke`，
接收用 `meta_object_invoke`。普通接收器按协议取得输入产物，MSO 接收器观察完整对象。
值面条件本身总是观察传入的完整对象；它可能还未初始化，不应无条件读取 `Obj::type`。
只读产出使用 `meta_objects::meta_produce_t<Obj>`，调用协议见 [元对象说明](meta_objects.md)。

### 7.1 单槽入口与 `POP_GEN`

省略生成器或显式传入 `meta_empty_o` 时，`run`、`looper` 和 `stream_run` 从第一轮就用
`single_state<L, U, Rec, Fn>`。没有 `gen` 成员，也不实例化 W0/W1。W2 的 `REC` 触发
`meta_invoke<Rec>`，不再传入空对象的产物；`INIT` 仍优先。W3 观察更新后的同一对象。
自定义条件若原来只在 W0/W1 停机，必须同时支持 W2/W3。单槽的可选 `round_entry` 和
`round_entry_looper` 钩子接收 `<L, U, Rec>`，不再传入第四个类型。

双槽任一握手窗口可以返回 `meta_stream64::ops::pop_gen(U)`。本轮仍按原来的双槽规则执行，
包括尚未完成的推进、接收和转发。轮尾只保留更新后的 Receiver，下一轮起复用同一个单槽
执行路径，跨 chunk 不会恢复生成器。单槽再次弹出无操作。若要在同一窗口继续发指令，
用 `pop_gen(U, true)`。清 `GEN` 只抑制一次推进，不会移除槽位。

切换时 `stream_cond64` 按当前 Receiver 刷新入口标志并置 `no_generator`，W3 负责判断
产物是否结束。轮号、用户区和计时器照常结算。下一轮预置若目标为 W0/W1，按已到达
目标的规则在首个实际窗口 W2 生效。管道节点弹出后不再绑定上游对象，但节点存活和
发射仍由管道调度器决定，弹出不等于删除节点。

## 8. run / looper 的区别

- `run<Condition, Receiver, Generator, Args...>` 是通常的执行入口。用 `::type` 取得终态，
  或调用 `::for_each` 等回调入口。`Generator` 默认为 `meta_empty_o`。
- `looper<Condition, Receiver, Generator>` 是可交给 `meta_invoke` 的元函数；
  `meta_invoke<looper<Condition, Receiver, Generator>, Args...>` 与上面的 `run` 对应。

`type_safe_aligned_range` 的 `Range::generator` 可放进任一对象槽。省略生成器参数时，
`stream_run<Range::generator>` 自行推进接收器，`stream.object()` 可直接用作当前叶槽游标。
只遍历顶层槽时用 `Range::slot_generator`。见 [TSAR 对齐遍历](README.md#在-looper-中直接遍历对齐槽)。

## 9. 回调接口：for_each 和 for_each_forward

`for_each(f, args...)` 把 `pack_stream` 和**整包**额外实参传给每次实际回调。
`for_each_forward(f, first, rest...)` 把视图和**当前一个**实参传给本轮。
循环在编译期展开；被跳过的轮次不实例化回调，也不执行运行期动作。

- `OBS` 和 `CONT` 取结束本轮的窗口门位；通常是窗口④（`post_rec`），因此可以根据
  接收后的对象决定是否回调。`G_FINISH` 提前结束时用截断窗口的门位。
- `CONSUME` 仍取窗口③（`pre_rec`）；未执行到窗口③时才用结束窗口。它独立于回调：
  打开时即使该轮不回调也消耗实参；关闭时下一轮继续使用同一实参。
  不握手的窗口仍使用预置指令结算出的有效门位，跨 chunk 不会额外改变这些位。
  实参耗尽会截断转发回调，不是无限生成器的终止条件。
- `G_FORWARD` 不改变回调是否执行。每轮最多提交一个产物，取最后一个有效门位含 `FWD` 的窗口
  对象 `Obj`（见 §1）；握手中先开后清不算，未执行的窗口不参与。门位不延续，提交的产物
  类型在这次遍历中持续累积，包括未触发回调的轮次和跨 chunk 的情况。
- `FLAGS.forward_direction` 从本轮有效 `L` 读取：为 0 时 `for_each` / `for_each_void`
  把产物追加到产物序列末尾；为 1 时前插到产物序列开头。调用者显式实参仍在最前。
- `for_each` / `for_each_void` 的每次实际回调在原有实参之后传入截至本轮的所有
  `meta_produce_t<Obj>{}`（顺序按上面的方向累积）。第一次提交前不追加；每次回调重新构造
  这些实参，不保留运行期实例。每次独立遍历从空开始。`for_each_forward` /
  `for_each_forward_void` 和 pipe 回调不追加这些参数。

两种入口均用 `decltype(auto)` 返回最后一次实际回调的结果；没有回调时返回 `void`。
`for_each_void` / `for_each_forward_void` 要求回调返回 `void`，无需为定位最后一个回调而前瞻。
四种入口都可用 `for_each<P1, P2, ...>` 等重载，通过 `meta_fold` 从左到右变换视图类型，
再把变换结果默认构造后交给回调；不会修改 `::type`，跳过的回调也不实例化变换。
pipe 的观察和参数消费另见 §18。

## 10. pack_stream

`pack_stream<Receiver, Generator, States>` 用于普通 looper 的回调与终态：

| 成员 | 含义 |
|---|---|
| `to` / `from` | 接收器 / 生成器对象类型 |
| `to_t` / `from_t` | `get_type` 投影的 payload，不一定等于元对象产物 |
| `cache` / `to_cache` | `meta_produce_t<from>` / `meta_produce_t<to>` |
| `states::L` / `states::U` | 轮尾两字状态，计时器已递减 |
| `memory` / `memory_size` | 轮尾内存载体 / 段数（无内存为 0） |
| `memory_bank` | 完整 `segment_bank<N>`（声明了内存时可用，`.segments[i]`） |
| `memory_segment` / `memory_value` | 当前选中段号 / 选中段的 `u64` |
| `index()` | 轮尾 `POS - 1`；通常是刚结算的轮号 |
| `value()` / `target_type()` | 接收器产物的值（若适用）/ `typeid` |
| `left()` / `object()` | `exp_size<from>` / 默认构造一个 `to_cache` |

视图使用轮尾状态。单槽（包括刚执行完 `POP_GEN` 的轮尾）的 `from` 与 `to` 都指向
更新后的 Receiver。终态可能包括最后一次未观察的停止检查；它不一定是最后一次回调看到的视图。

### 初始化／重置指令

在窗口①置 `G_INITIALIZE` 会用 `meta_object_initialize` 代替推进；
在窗口③置位则代替接收。无需同时打开普通执行门，仍受本轮进入和截断条件约束。
没有 initializer 时对象保持不变；不能无参初始化时可以返回等待实参的代理。
这不会重置位置或压制计时器，也不会在同一执行点再接收一次。

`meta_ostream<TL>` 首次接收才在种子 `TL` 后追加值；重置后回到等待首次输入。
要让空输入也返回初始列表，可使用 `meta_ios::collect<TL>`。
实现参考见 [print.hpp](examples/print.hpp)：使用 `stream_run`，在用户区 bits 40..42
记录分段状态，交付时通过 `GATES_ARM` 抑制接收，之后重置接收器；只有交付轮才消耗实参。

## 11. 计时器机制

压制计时器与 `meta_timer_object` 不同：前者控制门位，后者是带步数的元对象。
两个压制槽各有一个 `u8` 计数和一个 3 位目标索引，**两者都在 `L` 中**。
计数为零即空槽；轮尾饱和递减，目标索引不清零，但在空槽时不生效。

- `set_suppression_timer<Bit>(U, count)` 生成 `TIMER`，`Bit` 是单个门位掩码，
  有效计数为 1..255。指令自动选第一个空槽，都满时不给新请求装表。
- `meta_stream64::ops::gates_arm(U, gates, count, target)` 同时重建门位并装表，
  计数为 1..3，`target` 是位索引 0..7，不是掩码。
- `timer_count<0/1>(L)` 读计数，`tick_timers(L)` 返回递减后的字，
  `effective(L)` 返回按活跃计时器压制后的门位字节。

压制在本窗口立即生效；到期后不再清目标位，后续门位由相应指令决定。
`G_FINISH` 不受压制。指令、双槽和观察语义见 [meta_states_timer_test.cpp](test/meta_states_timer_test.cpp)。

## 12. 为什么有 G_FINISH

`G_FINISH` 截断后续窗口的握手，而不是直接结束整个循环。窗口①置位也会阻止本轮
推进或初始化生成器；窗口②置位会跳过接收；窗口③置位仍可接收，但跳过窗口④。
回调和参数消费仍按 §9，截断窗口也可以置 `FWD`。轮尾依旧记账一次并清掉一次性门位。
如果只清 `CONT`，引擎会锁存停止决定，但不等于立即截断后续条件握手。

## 12.5 f_delay_gates：把门位脉冲预置到指定窗口

一条 `GATES` 只能决定**发出它的那个窗口**。想把决定留给本轮后面的窗口（例如在
`pre_gen` 判定"这一轮不接收"，让 `pre_rec` 照此执行），可以在 `pre_rec` 再判一次
（代价是那一窗口再实例化一次条件），也可以用 `f_delay_gates` 把门位**预置**下去：
被预置的窗口可以**完全不跑握手**，于是那个窗口的条件 Fn 根本不会被实例化。

### 编码

`family = 5`（`meta_core64::isa::f_delay_gates`），ARG 13 位：

```
A0..A1  stage_window   目标窗口 0..3
A2..A9  gates          8 位门位掩码（与 GATES 同一套，REC/GEN 需 CONT）
A10     keep           1 = 覆盖到本轮结束；0 = 只覆盖首次生效的那个窗口
A11     communicate    1 = 该窗口照常握手；0 = 该窗口不握手
A12    next_round     0 = 本轮；1 = 下一轮
```

构造用 `meta_stream64::ops::delay_gates(word, stage, gates, keep, communicate, scope)`，
它返回带着这条指令的 user word（`isa::delay(...)` 只给 16 位 mail）。
`scope` 默认是 `isa::delay_scope::this_round`；传 `isa::delay_scope::next_round` 显式跨轮。

### step 里的待用槽

本轮预置指令在窗口之间传递，规则如下：

| 情形 | 结果 |
|---|---|
| `stage <= 发出窗口` | 当场在发出窗口生效（发出窗口就是它的目标窗口） |
| `stage > 发出窗口` | 发出窗口保留本窗口的种子脉冲（没有预置则是 `NOP`），新指令进待用槽 |
| 待用指令覆盖的窗口 | 该窗口的种子 mail 换成这条指令，门位就是 `gates` 字节 |
| 之后又发一条 | 覆盖待用槽里那条（一轮只保留一条） |

`keep = 0` 时，待用指令在"首次生效的那个窗口"之后立即清掉；`keep = 1` 时一直覆盖到
窗口 3，但 `FWD` 只在首次生效的窗口应用；之后保留的预置门位不再包含 `FWD`。
这个待用槽不跨轮。

跨轮指令不改变发出窗口的门位，也不覆盖本轮的待用槽。若本轮继续，最后一条接受的
跨轮指令经 `U.MAIL` 带到下一轮，届时按本轮指令解释；不自动续到第三轮。
它可以从 W0 开始，`keep=1, communicate=0` 可跳过下一轮的全部握手。
条件也可通过 `round_entry<L, U, Rec, Gen>` 在轮入口返回更新后的 user word；
其中跨轮预置供即将开始的这一轮使用。执行器不判断如何选择快路径。

### keep = 1：固化门位（含三个语义位）

`keep = 1` 的那条字节就是**本轮剩余窗口的固化门位**，不是只冻结 `REC/GEN` 之类的执行位：

- `OBS` / `CONT` / `CONSUME` 三个**语义位**同样由它决定——回调是否调用（`OBS`+`CONT`）、
  循环是否继续（`CONT`）、`for_each_forward` 是否取一个实参（`CONSUME`），
  与被覆盖的窗口握不握手无关；
- `communicate = 0` 短路掉的只是握手（省实例化），**不会**把这三位复位成"默认开"或
  "默认关"；`communicate = 1` 时它是握手种子，只有用户返回自己的门位字节才会覆盖它；
- 想关掉这三位，就在固化字节里关（这是"用户手动关闭"）；引擎不会替你关。

`keep = 1` + `communicate = 0` 的典型用法就是"这一轮剩下的窗口按我说的走，别再问了"：
连 `OBS`/`CONSUME` 也按这条字节走，`for_each` / `for_each_forward` 的语义因此可预测。

### communicate 位的两种用法

- `communicate = 1`：每个被覆盖的窗口先应用预置门位，再握手。条件 Fn 从 `L` 和
  `ACK` 看到预置请求；最终接受的指令叠加在这套门位上。例如 `TIMER` 装表并压制目标位，
  其余预置门位保留；`GATES` 按自身语义重建门位。若改为预置一个未来窗口，本窗口仍按
  当前种子结算。
- `communicate = 0`：从生效窗口起不实例化握手，直接按预置门位结算。`keep = 1` 时
  该轮所有后续窗口也不握手。

### 代价与坑

- `communicate = 0` 跳过的不只是用户 Fn，还有**该窗口的流规则**：`stream_cond64` 在
  `post_gen` 判 `eol`、在窗口 3 判停流，被预置关掉就都不会跑。需要这些规则时留
  `communicate = 1`。
- `FWD` 是一次性脉冲。若要在后续窗口选取新的产物，必须在该窗口重新置位。
- 先前的 halt（窗口 0/1 清了 `CONT`）仍然优先：预置的门位同样要过 `mask1`/`mask2`。
- 条件要发出**一致**的 delay 字：`communicate` 靠"同一条请求重复"（`isa::key_of`）
  收敛，每轮都产生同一条指令就不会多花往返。

### 例子

```cpp
#include "meta_states.hpp"

using namespace meta_states;
// 窗口①决定：这一轮不接收（REC 掉），并且 pre_rec 窗口不要握手。
struct no_receive_this_round {
  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj>
  static constexpr u64 value = W == 0
      ? meta_stream64::ops::delay_gates(
            U, meta_states::pre_rec_exec,
            static_cast<u8>(G_CONTINUE | G_CALL_GENERATOR | G_NOT_SKIP |
                            G_CONSUME),
            /*keep=*/false, /*communicate=*/false)
      : U;   // 其它窗口没有新指令（返回原字即收敛）
};
```

这样 `pre_rec` 的 `communicate` 不会实例化，接收器这一轮不执行，`CONSUME` / `OBS`
仍按预置的门位记账。

### 内建有限流的默认快速路径

独立的 `stream_states_co<>` 可在首轮根据内建有限生成器和普通接收器确定终止位置。
首轮和 EOL 轮照常握手；安全区间内，条件在轮入口预置默认门位，跳过 W0–W3，
但仍逐轮推进、接收、观察和消费实参。带自定义 Fn、有活跃计时器、不能证明轮数、
或列表中含显式 `end_of_list` 时，不走整轮快路径。

未启用整轮计划时，原有 W1 快路径仍适用：默认推进条件在 `pre_gen` 证明下一产物
不是 EOL 后，只跳过 `post_gen`。pipe 继续使用这条路径，接收器计时器、空轮和上游
停止规则不变。不根据任意元对象的 `length` 推断 EOL。

## 13. 可运行的有限流示例

```cpp
#include "meta_ios.hpp"

int main() {
  using source = meta_iostream::index_sequence_istream<3>;
  using loop = meta_states::run<meta_ios::stream_states_co<>,
                                meta_ios::collect<>, source>;
  static_assert(exp_utilities::exp_size<loop::type::to_t> == 3);

  unsigned calls = 0;
  loop::for_each([&](auto stream) {
    static_assert(stream.index() < 3);
    ++calls;
  });
  return calls == 3 ? 0 : 1;
}
```

### 流停止规则

`stream_states_co` 在握手窗口先检查流的终止条件；若已终止，则不实例化该窗口的
用户 Fn，保留当前有效门位中的其他位并关闭流的停止位。正常窗口仍先调用用户 Fn，
再施加非终止流规则。普通已初始化生成器在 `POS == 0` 保留初始产物；
窗口②用 `eol<meta_produce_t<Obj>>` 检查产物。
无源时不推进生成器，窗口④也检查接收器产物是否到达 `eol`；无参初始化不可用而在
窗口③停机时，窗口④同样不会将未初始化的接收器交给用户 Fn。
双槽中实际执行接收但生成器初始化失败时，窗口④同样停机且不调用用户 Fn；
若接收门位关闭或初始化门位优先，则不把它当作接收失败。
生成器或接收器是 `meta_timer_object` 时分别在各自的 **pre** 窗口通过 `::timer::value`
检查耗尽（包括 `meta_break_signal`），而不是再推进已经耗尽的对象。
需要自行观察或处理终止对象时，使用自行管理生命周期的窗口条件。

流包装器的 6 个状态位位于 `L.FLAGS` 低 6 位。`USER` 相对 bits 0..15（完整
`U` 的 bits 16..31）是流保留区。整轮计划用它保存结束 `POS`；不能无参初始化的
未初始化生成器不会启用整轮计划，此时窗口③用 `USER` 位 15 记录接收决定，
位 14 标识发往未来窗口的预置，避免重试时把未来门位当作当前门位。窗口④从
`U` 读取，不从新窗口的 ACK 反推上一窗口门位。非计划双槽还可用位 13 标识接收器
计时器耗尽，避免预置绕过窗口③的检查。只有通过 `balloc` 或 `window_balloc`
分配的位才保证不被流条件改写。为窗口条件分配自己的字段时，可用
`meta_stream64::balloc<T>(occupied_bits_mask, scope)`：

```cpp
#include "meta_stream64.hpp"
#include <bit>

using namespace meta_stream64;
constexpr u64 count_mask = balloc<u8>(0, bit_scope::pipe);
constexpr u64 ready_mask = balloc<bool>(count_mask, bit_scope::pipe);
constexpr auto count_shift = std::countr_zero(count_mask);
```

掩码及 `count_shift` 都使用**完整 U 字**的位号。`balloc` 在编译期从低位开始寻找一段连续
空位，宽度为无符号整数 `T` 的值位数（`bool` 为 1 位），返回字段掩码。每次分配应把之前的
所有字段掩码 OR 后传为 `occupied_bits_mask`。MAIL 和 stream 保留的 `round_plan` 16 位自动排除；
默认 `bit_scope::stream` 可使用 pipe 专用位，`bit_scope::pipe` 则额外排除 pipe 的
upstream-death、emit 和 flush 位。没有足够连续空位或 scope 无效时编译报错。
窗口函数内的动态 U 位申请（无需手写 occupied_mask）见 §5.3 的 `window_balloc` /
`window_balloc_commit`，占位 bitmap 存放在窗口内存。

流状态位（无源、未初始化、无参初始化失败、整轮计划）现由 `stream_cond64` 的
`seed_looper_flags` 与 `round_entry_looper` 钩子写入/更新 `L.FLAGS`；`stream_run` 和
`run<stream_states_co<>, ...>` 使用同一套入口种子。预填事实参与初始化检查：例如无源
且未初始化的接收器不能无参初始化时在窗口③停止。
非终止规则触发时可改写普通 `MAIL` 为 `GATES`。
`stream_states_co` 对会跳过必要流检查的 `DELAY_GATES` 编译报错，例如跳过
接收失败标记或其检查、跳过不能证明非 EOL 的产出检查。可改用 `communicate=1`
或在目标窗口直接发指令。此限制不改变通用 looper 的指令语义。
正常窗口的 `EXT` 请求不被改写，窗口结算后再压制相应门位。pipe 节点使用独立的
原始请求和门位压制路径；不握手窗口仍按 §12 的预置语义执行。

## 14. 进阶：手工拼 flags

`flags_operator` 是 MSO 等类型面组件的字段工具，不是窗口条件的返回类型。
想保存自己的窗口标记，直接用 `meta_core64::uw` 操作 `U` 的 `USER` 字段。
`forward_direction` 由 `f_gates` 的 A8 置位（置位型，A8=0 保持原值），
`meta_stream64::ops::set_forward_direction(word)` 可生成对应指令。
多段类型面状态用 `segment_bank`，详见 [MSO 的双载体](meta_objects.md#21-mso-的双载体)。

## 15. `meta_iostream.hpp` 中的常用元对象流

### 15.1 读取流

- `meta_istream<TL, direction = true>` / `meta_istream_list<Ts...>`：按下标遍历类型列表，
  `direction = false` 从尾到头；无参初始化把列表转换为游标，之后推进只更新游标。
- `meta_transform_istream<TL, F>`：遍历时对产物应用一元元函数。
- `index_sequence_istream<N>`：产出 `0..N-1` 的 `std::integral_constant`；
  `meta_index_istream<Start>` 和 `meta_repeat_istream<T>` 则无界。

`end_of_stream` / `end_of_ret` 允许对象把结束状态投影成哨兵；
`meta_uninitialized` 表示尚未初始化，不是结束哨兵。
当前提交在 GCC 13 上的 [istream64_test.cpp](test/istream64_test.cpp) 未通过类型列表产出断言；
入门示例使用 `index_sequence_istream`。

### 15.2 写入流

`meta_ostream<TL>` 追加；`meta_jostream<TL>` 追加且摊平列表输入；`meta_rostream<TL>`
前插。另有 `meta_filter_ostream`、`meta_transform_ostream`、`meta_forward_ostream`，
`meta_ios::collect<TL>` 按输入逐个追加，不摊平；需要透传接收器时可用
`meta_ios::transform<identity_fn>`。
对齐地址和线格式可分别用 `meta_aligned_iterator<Alignment>` 和 `meta_wire_iterator`。

### 15.3 流的协议形状与实现约定

流遵循普通元对象协议。输入流的 `::type` 保存状态，`meta_produce_t` 读取当前产物；
输出流的 payload 保存累积结果。流本身不负责驱动，也不要求自定义 payload 是类型列表。

## 16. 常见坑

- 不要把窗口函数装进 `meta_states_object`；它没有类型面 `apply`。
- 不要把自定义状态写进 `L` 的门位字节或 `FLAGS`，也不要覆盖流和管道在 `USER`
  （低位 `round_plan` 16 位、pipe 高位）中的保留位。
- `G_FINISH` 不等于 `stop`，返回的载体也不等于回调视图。
- 区分 `to_t`（payload）和 `meta_produce_t<to>`（按协议投影的产物）。
- 窗口内存的 `value` / `memory_value` 只拿当前选中段的 `u64`，不要传整张数组；换段只用
  `EXT.MEM.SEL`，读改写其他段前先发 `SEL`。修改指令的 `offset` 是段内字节号，必须满足
  `offset*8 + width <= 64`（8 位宽可用满 8 个字节位置）。只有 `meta_states_looper` 入口加载内存，
  `make_condition`、`states_executor` 和 pipe 节点条件不支持内存转发。

## 17. 常用工具

| 入口 | 用途 |
|---|---|
| `exactly_at_co<I>` | 仅观察轮 `I`，在下一轮请求停止 |
| `ignore_rounds_co<First, Last, Mask>` | 在闭区间清指定门位；默认清接收门 |
| `ignore_for_co<I, Count, Mask>` | 同上，以起点和轮数表示 |
| `args_at<I>(args...)` | 用节省握手的 FINISH 路径选第 `I` 个实参，保留值类别 |
| `ops::gates` / `ops::set_gates` | 生成或调整完整门位请求 |
| `ops::delay_gates` | 为本轮后续窗口预置门位（§12.5） |
| `ops::mem_*` / `ops::mem_sel` | 修改/选择窗口扩展内存（§5.2） |
| `ops::ldiw_prefix` / `ops::ldiw_payload` | 双字立即数装载内部 X 寄存器（§5.4） |
| `ops::movsb` / `ops::movsb_batch` | 按 X 在窗口内存间复制字节（§5.4） |
| `window_balloc` / `window_balloc_commit` | 用窗口内存 bitmap 在 `value` 内申请 U 位（§5.3） |

## 18. meta_pipe（编译期管道）

```cpp
#include "meta_ios.hpp"

using pipeline = meta_ios::meta_pipe<meta_iostream::index_sequence_istream<3>>
    ::all_to<meta_ios::transform<identity_fn>>
    ::run<meta_ios::collect<>>;
static_assert(exp_utilities::exp_size<pipeline::type::to_t> == 3);
```

pipe 对节点做 fold，每个节点用 `meta_loop64::step` 跑自己的两个控制字。
`node_con<Fn, Advance, StopOnUpstreamEnd>` 包装值面窗口函数，首节点的显式条件需要 `Advance = true`
才推进源。`HAS_VALUE` / `DIED` 是独立的上下游信号：上游没发射则下游默认禁止接收
和观察。条件通过 `meta_ios::pipe_upstream_died(U)` 读取 `DIED`（`USER` 相对 bit 45，
每轮由管道投影，只读）。默认条件在 `post_rec` 响应该位并停止节点，让该轮仍可接收冲刷值；
设 `StopOnUpstreamEnd = false` 则由 `Fn` 决定何时停机。
上游没发射时，当前窗口生效的 `GATES` / `GATES_ARM` / `DELAY_GATES` 若明确设置 `REC`，
仍按 `meta_object_invoke` 用上游对象调用接收器；调用不代表上游交付了新值，也不会因此发射。
结束窗口显式设置的 `OBS` 同样保留；末节点可观察本地推进，即使没有新的上游发射。
需要等首个输入才初始化的接收器，应在初始化前保留默认 `REC`，而不是显式打开它。
若回调只接受已初始化的 `to`，在 `post_rec` 检查接收后的对象并设置 `OBS`，
以免漏掉首次初始化成功的那一轮。
这些门控在握手、指令结算之后作用于当前窗口的有效门位，不改写指令或延迟槽。
`DELAY_GATES` 若指定目标窗口不握手，该窗口直接按预置门位执行，不运行这些门控；
保留 `CONT` 不会让中间节点在没有新输入时自行推进。
节点的 `USER` 相对 bits 46/47 是 `EMIT` / `FLUSH`。
`for_each` 观察主线末节点：默认的上游结束策略不会掩盖冲刷轮的观察，但若用户 Fn
或流规则本身清掉了 `CONT`，即使同轮收到了冲刷值也不回调。
`for_each_forward` 按管道轮次推进实参，不读取节点的
`G_CONSUME`。`main_con<M>` 的 `M::cont<Bitmap, Out>` 只决定全局续跑。
`fork`、组合适配器与 `pipe_view` 见 [README 的 Pipe 章节](README.md#pipemeta_pipe)。

## 19. 分块续跑（chunk driver）

`META_STATES_LOOPER_BUDGET` 默认为 64，范围 1..256。driver 是独立于窗口条件的 MSO，
其默认 flags 为单个 `u64`：bits 0..7 是 `remaining`（种子为 `Budget - 1`），
bits 8..15 是 `phase`（`run` / `more` / `done`）。续跑保留接收器、生成器、`L` / `U`、
内部 `X` 与窗口内存，补足预算后开启下一段。边界不改变回调或实参消费语义。
底层自定义 driver policy 通过 `round`、`more`、`decide` 处理这三个阶段，不属于 `run`
的公开参数。

pipe 有独立的 `META_PIPE_BUDGET`（默认 64，范围 1..255）、调度寄存器与存活位图。

## 20. skip / yield / stop 决定

窗口函数必须返回 `u64`，可以用 `meta_stream64::ops::skip(U)`（清当前窗口的 `REC` / `OBS`，
保留推进和消费门位；要跳过接收与回调，分别在 `pre_rec` 和结束窗口清相应的位）、
`ops::yield(U)`（默认门位）或 `ops::stop(U)`（清 `CONT`、`REC`、`GEN`）构造指令。
普通 looper 的回调返回 `meta_states::stop_t`（如返回 `meta_states::stop()`）会结束本次回调展开并返回该结果；
`skip_t` 和 `yield_t` 不会改写窗口门位。pipe 回调使用 `meta_ios` 中对应的标签。
回调返回决定不会修改独立计算的 `::type`。

## 21. 一句话总结

元对象负责产出与接收，窗口函数返回指令，looper 按两个控制字调度并在编译期展开回调。

## 22. 内部实现要点

`meta_core64.hpp` 负责位域、指令与握手，`meta_loop64.hpp` 实现双槽和单槽单步，
`meta_states_looper.hpp` 在单步之上处理分块与回调，`meta_stream64.hpp` 提供流规则。
`meta_stream.hpp` 复用单步，但独立调度节点、上下游发射及存活位图。
窗口内存由 `meta_loop64::window_memory_state<N>` 随 `L` / `U` 传递，`meta_states_looper`
入口负责从 `Fn::memory` 加载初值；`value` / `memory_value` 只接收选中段 `u64`，
结果视图通过 `memory_bank` 暴露完整内存。
类型面元对象与这些值面条件保持分离。
