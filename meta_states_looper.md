# meta_states_looper 教学文档

> 适用文件：`meta_states.hpp` / `meta_states_looper.hpp`
>
> **重要说明：这个库仍在开发中，公开 API 仍可能调整。**
> 建议你关注仓库更新，或直接查看最新的 `meta_states.hpp` 获取当前对外入口。
> 同时，`meta_iostream.hpp` 中也提供了一些常用的元对象流，可与 `meta_states` 配套使用。
> 本文示例使用 C++23；流控制组合入口在 `meta_ios.hpp`。

---

## 1. 这个库是做什么的

`meta_states_looper` 是一个**编译期状态循环器**。

它把一次循环拆成四个窗口（stage / window）：

1. `pre_gen_exec`：在生成器执行前检查状态
2. `post_gen_exec`：生成器执行后检查状态
3. `pre_rec_exec`：接收器执行前检查状态
4. `post_rec_exec`：接收器执行后检查状态

你可以把它理解为：

- `Generator` 负责“产生输入”
- `Receiver` 负责“消费输入并更新状态”
- `Condition / Executor` 负责在四个窗口里发号施令
- `looper` 负责调度、记账、计时器衰减、阶段推进

这套设计的重点是：

- **状态在编译期流动**
- **每一轮循环的行为可由 flags 精确控制**
- **用户只需要写规则，不需要自己写递归调度器**

职责边界必须分清：`meta_objects` 的调用协议不认识流，通用 looper 只按
flags 调度，不根据 payload 猜测类型列表或自动判断流结束。
即使 Generator 是有限流，直通条件也不会让它隐式停止；无界流更需要显式停止规则。
`meta_ios::stream_states_co<Fn>` 才是负责初始化边界与结束检测的流条件组合层。

---

## 2. 对外入口在哪

建议直接使用 `meta_states.hpp`，它是公开 API 门面。

公开层与实现层分工固定：`meta_states.hpp` 只摆"该开放的东西"（别名、控制位、字段布局、
计时器 API、`state_fn` / `make_condition`、`run` / `looper` 与打包视图、skip/yield/stop）
外加两个内置工具（`ret_origin`、`user_fn::set_suppression` 的自动分槽）；阶段推进、
index 记账、计时器递减、压制和"`G_FINISH` 掐掉本轮后续窗口"全部在
`meta_states_looper.hpp` 的实现命名空间里，用户不需要碰。窗口函数只描述本窗口的算法，
两种写法（按窗口号特化，或一个模板加 `apply` 的偏特化）由 C++ 自己的规则检查，
库不额外数"写了几个窗口"。

计时器槽的空闲判定就是 `count == 0`（`bits::tick` 在计数归零时清空整槽），
所以 `timer_value == 0` 真正等于空槽；自动分槽的 `set_suppression` 依赖这一点，
两个槽都在计时时它会 `static_assert`。`Bit` / `Times` 必须是模板参数，
函数参数不是常量表达式，`static_assert` 读不到。

### 主要命名空间

```cpp
namespace meta_states
```

### 常用别名

- `meta_states::u8 / u16 / u64`
- `meta_states::flags_operator`
- `meta_states::meta_empty_o`
- `meta_states::meta_object`
- `meta_states::meta_states_object`

### 主要入口类型

- `meta_states::make_condition<Executor>`
- `meta_states::run<Condition, Receiver, Generator>`
- `meta_states::looper<Condition, Receiver, Generator>`
- `meta_states::looper_t<Condition, Receiver, Generator, Args...>`
- `meta_states::pack_stream<Receiver, Generator, States>`

---

## 3. 最重要的概念：flags

两字模型里没有 128 位载体：looper 控制字与用户字各是一个原生 `u64`。

```
looper word (u64): GATES(8) WINDOW(2) TARGET0(3) TARGET1(3) T0C(8) T1C(8) POS(32)
user word   (u64): MAIL(16) USER(48)
```

`meta_states_object` 的 flags 是单个 `u64`（或 `segment_bank`）。用户状态放在
user word 的 USER 区；`stream_states_co` 在入口一次性算好 8 bit 状态块放在
bits 32..39，用户 Fn 只能打自己的标记（例如 `print` 用 bits 40/41/42）。
类类型 128 位载体及其头文件已从仓库移除。

### 3.1 控制位（looper word 的 GATES 字节，bits 0..7）

这些位是 looper 识别的控制位：

- `G_CONTINUE`：总闸；本轮须在窗口①判定为进入，并且窗口④后的有效判定仍为真，才回调并继续
- `G_NOT_SKIP`：在窗口③采样，决定本轮是否允许回调；不能指望窗口④修改它就改变本轮回调
- `G_CALL_GENERATOR`：生成器要不要推进
- `G_CALL_RECEIVER`：接收器要不要接收生成器输出
- `G_FINISH`：本轮到此为止，并在结转时清掉
- `G_FORWARD`：方向是否保持 `Generator -> Receiver`
- `G_INITIALIZE`：用 initializer 替代本执行点的普通推进或接收，执行后清除
- `G_CONSUME`：`for_each_forward` 本轮是否消耗当前参数，默认开启

其中：

- 回调和最终 `::type` 始终提供 `pack_stream`，不再提供裸产物选择
- `G_FINISH` 是一次性的，结转时会被消费掉
- 计时器只会压制 looper 识别的位（`G_FINISH` 除外），不会破坏用户原始 flags

窗口①的条件本身仍会被调用，即使它随后关闭 `G_CONTINUE`。
关总闸不等同于跳过后续所有条件窗口；要截断本轮窗口链，应使用 `G_FINISH`。

### 3.2 flags 布局

`meta_states.hpp` 已经把布局导出给你：

- `position_shift = 0`：bits 0..15，`u16`，轮尾递增的 position
- `user_shift = 16`：bits 16..23，`u8`，高 4 位阶段镜像，低 4 位含初始化失败诊断及上层协议状态
- `timer0_shift = 24`：bits 24..39，`u16`，计时器槽 0
- `timer1_shift = 40`：bits 40..55，`u16`，计时器槽 1
- `gates_shift = 56`：bits 56..63，`u8`，控制位字节

控制位从 bit 63 到 bit 56 依次为 `G_CONTINUE`、`G_NOT_SKIP`、`G_INITIALIZE`、
`G_CONSUME`、`G_FORWARD`、`G_FINISH`、`G_CALL_RECEIVER`、`G_CALL_GENERATOR`。
四个阶段值为 `0x10 / 0x20 / 0x40 / 0x80`，不是 `0 / 1 / 2 / 3`。
同一轮各执行窗口看到相同 position；正常轮尾或提前 FINISH 时只记账一次。
position 是 `u16` 字段，溢出会在字段内回绕，并非无限精度计数器。

通用 looper 保留 user 低四位中的 `0b0100`（flags 的 bit 18）作为
`meta_states::receiver_init_failed_state`；完整掩码为 `receiver_init_failed_mask`。
bit 19 为 `initialization_pending_state` / `initialization_pending_mask`。
`meta_ios::stream_states_co` 保护低三位，
无 Generator 时还使用 timer0 处理 Receiver 的首轮接收抑制。
低 4 位是可组合的流控制标志，不是互斥枚举：
`generator_delay_state = 0b0001`（flags 的 bit 16）记录生成器推进延迟，
`no_generator_state = 0b0010`（bit 17）表示无生成器，
`receiver_init_failed_state = 0b0100`（bit 18）记录接收器初始化失败。
`initialization_pending_state = 0b1000`（bit 19）表示允许对象等待初始化。
初始种子置 1；实际执行初始化指令时置 1，实际普通接收时清 0，否则保持。
只有该位为 0 且 Receiver 仍未初始化时，窗口④才报告失败；不再传递 Received 模板参数。
该位不受字段保护，用户 Fn 可以显式修改。
检测、设置和清除都只操作对应位，不覆盖其他流标志或高 4 位的阶段镜像。
流控制层只恢复低三位；bit 19 保持用户返回值。

以及对应掩码：

- `position_mask`
- `user_mask`
- `timer0_mask`
- `timer1_mask`
- `gates_mask`

---

## 4. 默认条件种子

`meta_states::condition_seed` 是默认条件初始 flags。

它包含：

- `G_CONTINUE`
- `G_NOT_SKIP`
- `G_CONSUME`
- `G_FORWARD`
- `G_CALL_RECEIVER`
- `G_CALL_GENERATOR`

并且会把阶段镜像写成第一窗口：`pre_gen_exec`。
初始 `initialization_pending_mask` 也置位，自定义种子需遵守同一初始约定。

如果你直接用 `make_condition<Executor>`，默认就从这里开始。

---

## 5. 如何写一个 Executor

Executor 的职责是：

- 在四个窗口里，根据当前 `flags` 和当前对象，返回新的控制 flags

### 5.1 直接提供 apply

当前协议是 `apply<Stage, Flags, Object>`，不是四个具名成员。
`Stage` 是 `std::integral_constant<meta_states::u8, 窗口号>`；
`Flags` 是当前 flags 类型，`Object` 是该窗口观察的对象。
下面是可独立编译的直通执行器示例：

```cpp
#include "meta_states.hpp"

struct passthrough_exec {
    template <class Stage, class Flags, class Object>
    using apply = Flags;
};

using passthrough_condition = meta_states::make_condition<passthrough_exec>;
using passthrough_result = meta_states::state_fn<passthrough_exec>::apply<
    meta_states::flags_operator<meta_states::condition_seed>,
    meta_states::meta_empty_o>;
static_assert(passthrough_result::value == meta_states::condition_seed);

int main() {}
```

### 5.2 按窗口号选择模板

也可以提供 `template <auto Stage> struct Fn`，再用
`meta_objects::states_executor<Fn>` 适配（当前未导出到 `meta_states`）。未定制的窗口可继承
`meta_states::ret_origin<Stage>`，其 `apply<Flags, Object>` 原样返回 flags。
下面是可独立编译的适配示例；第 13 节给出完整的有限流运行示例。

```cpp
#include "meta_states.hpp"

template <auto Stage>
struct window_exec : meta_states::ret_origin<Stage> {};

template <>
struct window_exec<meta_states::pre_rec_exec> {
    template <class Flags, class Object>
    using apply = typename Flags::template opSet<meta_states::G_FINISH>;
};

using executor = meta_objects::states_executor<window_exec>;
using condition = meta_states::make_condition<executor>;
using result = meta_invoke<executor,
    std::integral_constant<meta_states::u8, meta_states::pre_rec_exec>,
    meta_states::flags_operator<meta_states::condition_seed>,
    meta_states::meta_empty_o>;
static_assert(result::template test<meta_states::G_FINISH>);

int main() {}
```

### 5.3 阶段分派怎么发生

`state_fn<Executor>` 调用 `meta_invoke<Executor, std::integral_constant<u8, Stage>, ...>`。
返回结果必须有 `::value`；两字模型下条件 Fn 返回的是 user word（`u64`），
用户状态写进 USER 区，不要把控制字和用户字混在一个返回值里。

---

## 6. 如何创建条件对象

使用 `make_condition`：

```cpp
using cond = meta_states::make_condition<my_exec>;
```

如果你想自定义初始 flags，也可以传第二个模板参数：

```cpp
using cond = meta_states::make_condition<my_exec, some_flags>;
```

第二个参数的类型是 `u64`（或 `segment_bank`）；默认 `condition_seed` 也是 `u64`。
用户状态直接放在 USER 区（例如 `u64{7} << 32`），不要试图把控制字和用户字
拼成一个 128 位值。

---

## 7. Receiver 和 Generator 是什么

### 7.1 Receiver

Receiver 是“状态接收器”。

它接收：

- 当前状态
- 生成器给出的输入（如果 `G_CALL_RECEIVER` 允许）

并返回新的状态对象。

### 7.2 Generator

Generator 是“状态生产器”。

它每轮可以产生：

- 新的输入给 Receiver
- 或者被跳过

如果你不需要 generator，可以直接用默认值：

```cpp
meta_states::meta_empty_o
```

### 7.3 条件观察与普通对象调用不是一回事

`meta_object_invoke<MSO, Object>` 把**整个原始对象**交给条件，包括另一个 MSO，
包括尚未初始化、没有 `::type` 的对象，不会先自动初始化它。
因此条件不能无条件访问 `Object::type`，应先判断
`meta_objects::initialized_meta_object_t<Object>` 或
`meta_objects::uninitialized_meta_object_t<Object>`。
MSO 的定位是观察者；需要被观察 MSO 的状态时显式读取 `Object::flags`。
自定义窗口 control 同样收到完整 condition，而不再直接收到它的 flags。
普通非 MSO 接收器消费 MSO 时仍得到 `::flags`；`meta_produce_t<MSO>` 也保持不变。

普通非 MSO 调用方的对象调用协议仍保留自动初始化：被调用对象若可无参初始化，
先初始化再解包，并向调用方透传附加参数。仅当对象未初始化且不能无参初始化时，
非空附加参数只用于初始化被调用对象，随后将产物交给调用方；没有参数则返回
`meta_object_initialize<Object>`，仍是未初始化元对象，不保存调用方的待调用动作。
Generator 的首次普通调用也可建立初始 payload。这些规则不是“所有观察都自动初始化”。

---

## 8. run / looper / looper_t 的区别

### 8.1 `looper`

```cpp
template <class Condition, class Receiver, class Generator = meta_empty_o>
using looper = ...;
```

这是循环引擎本体。你通常不直接操作它的内部细节。

### 8.2 `run`

```cpp
template <class Condition, class Receiver, class Generator = meta_empty_o,
          class... Args>
using run = ...;
```

这是推荐入口。

你通常会写：

```cpp
meta_states::run<cond, recv, gen>::for_each(...)
```

### 8.3 `looper_t`

```cpp
template <class Condition, class Receiver, class Generator, class... Args>
using looper_t = ...;
```

它会直接给出本次运行结束后的最终类型。

适合做纯类型推导。

---

## 9. 回调接口：for_each 和 for_each_forward

循环本身是元编程，但它也提供“逐步回调”的接口。

### 9.1 `for_each`

```cpp
run<cond, recv, gen>::for_each(f, args...)
```

只在被观察的轮次调用 `f`，不是每个窗口调用一次，也不是每轮必调。
**回调是否执行只由本轮门位字节里的 `OBS` 和 `CONT` 决定**：`OBS` 置位、且本轮的
`CONT` 有效时调用；引擎的其它行为（`G_FINISH` 截断、`f_delay_gates` 的
`communicate = 0` 短路、chunk 边界）都**只允许省实例化**，不得改变这个判定
（AGENTS.md 规则 10）。

"本轮门位字节"的来源：窗口③（`pre_rec`）跑过就用窗口③的门位；被 `G_FINISH` 截断、
或窗口③被一条不握手的 `f_delay_gates` 覆盖时，用**结束本轮的那个窗口**的门位
（`meta_loop64::step` 的 `decide_g`）。所以 `G_FINISH` 只是"提前收尾"，不是
"跳过回调"。

能清掉 `OBS` / `CONT` / `CONSUME` 的只有用户自己的东西：

1. 用户指令里的门位字节（`NOP` 的默认全集、`GATES`、`GATES_ARM`、`DELAY_GATES` 的 rebuild）；
2. 用户装的压制计时器（`set_suppression_timer<Bit>`，`Bit` 正好是这三位之一时）；
3. 用户更早的窗口清掉 `CONT` 之后、被引擎 latch 住的 halt。

引擎默认的 rebuild / 短路一律照抄用户字节，不会"顺手"把这三个门位清掉。

`f` 的第一个参数一般是当前状态类型对象，后面跟着你传入的额外参数。

### 9.2 `for_each_forward`

```cpp
run<cond, recv, gen>::for_each_forward(f, first, rest...)
```

它按轮次消费位置参数：本轮回调使用 `first`，下一轮使用下一个参数。
默认 **跳过回调的轮次也消耗一个参数**，保留 `args_at` 等逐轮定位行为。
**是否消耗一个实参只由本轮门位字节里的 `CONSUME` 决定**（`meta_loop64::step` 的
`consume`），与 `OBS`、`G_FINISH` 截断、`f_delay_gates` 短路无关。
关闭 `G_CONSUME` 时，本轮保留当前参数（即使本轮执行了回调）；下一轮仍收到它。
取样的门位字节和 `OBS` 同源（窗口③跑过用它，否则用结束本轮的窗口），跨 chunk 也遵守
这一规则。
pipe 的回调属于整条管道，参数消费由本轮 `main_out` flags 中的 `G_CONSUME` 控制，
不是由任意节点的同名门决定。
参数耗尽会结束运行期回调展开，但不会替无界的编译期递归建立停止条件。

适合“输入序列逐个推进”的场景。

两个接口都用 `decltype(auto)` 返回最后一个**实际执行的回调**的结果，
此前回调结果被丢弃，因此可以保留最后结果的引用类型。
没有回调，或最后回调返回 `void` 时，整体返回 `void`。
`for_each_forward` 的“最后”还受实参数量限制。

### 9.3 回调参数的惰性变换

四个入口都可以显式传入一个或多个一元模板：

```cpp
template<class Stream>
using round_index = std::integral_constant<std::size_t, Stream{}.index()>;

run<cond, recv, gen>::for_each<round_index>([](auto index) {
    // index 是本轮的 integral_constant，不再是 meta_pack_stream。
});
```

`for_each`、`for_each_forward`、`for_each_void`、`for_each_forward_void` 的
`<P1, P2, ...>` 重载通过 `meta_fold` 从左到右变换整个 `meta_pack_stream`，
将最终类型的默认构造值作为第一个参数直接传给回调，额外实参照旧转发。
变换只用于回调，不修改循环状态或终态 `::type`。门位跳过的轮次、返回 `stop_t` 后的
轮次和 forward 接口因实参耗尽而未到达的轮次均不实例化变换。
两个 `_void` 入口要求回调返回 `void`，不做最后一个回调结果的前瞻。

---

## 10. meta_pack_stream

未指定变换时，回调和循环终态都提供“打包视图”：

```cpp
meta_states::pack_stream<Receiver, Generator, States>
```

它提供：

- `from`：Generator 类型
- `to`：Receiver 类型
- `from_t / to_t`：`get_type<from / to>`；有 `::type` 就取 payload，否则为 `no_exist_type`，不是 ret 投影
- `cache`：`meta_objects::meta_produce_t<Generator>`，按对象协议取生成器产物
- `states`：结转后的 flags 类型（计时器已 tick，`G_FINISH` 已清除）
- `index()`：结转后 position 减 1，通常是本轮编号；受 `u16` position 回绕限制
- `value()`：接收器的 `meta_produce_t<to>` 的值，仅在该产物支持取值时适用
- `left()`：`exp_size<from>`，按 payload 的长度协议计算，不是强行把 payload 当列表
- `object()`：默认构造 `to_t`，不是取出保存的运行期实例，要求该类型可默认构造
- `target_type()`：`typeid(meta_produce_t<to>)` 的 `const std::type_info&`，接口为 `consteval`，不承诺可用于常量求值 RTTI 操作

视图由 Receiver、Generator 和 flags 现算，不持有运行期状态。
它也用于循环终态 `::type`；终态可能包含最后一次未观察的停止检查，
不要把终态视图总当成“最后一次回调参数”。

原 `G_FEED_GEN`（bit 61）和 `G_PACK`（bit 60）已回收，分别用于
`G_INITIALIZE` 和 `G_CONSUME`；旧名称不保留别名。
需要 Receiver 或 Generator 的产物时，从视图中的对象通过 `meta_produce_t` 读取。

### 什么时候用

当你希望回调同时知道：

- 当前接收器是谁
- 当前生成器是谁
- 当前状态 flags 是什么

直接使用默认打包视图即可。

### 初始化／重置指令

在窗口①（`pre_gen`）设置 `G_INITIALIZE`，替代 Generator 的普通推进；在窗口③
（`pre_rec`）设置则替代 Receiver 的普通接收。仍受总闸和窗口截断约束，但不要求
`G_CALL_GENERATOR` 或 `G_CALL_RECEIVER`。Receiver 指令不要求 pipe 的 `HasValue`；
管道中间节点不能通过此指令重置共享上游对象。

`G_INITIALIZE` 就是**强行调用元对象 `function::initialize`**（引擎走
`meta_objects::meta_object_initialize`），不管对象有没有 `type`；初始化函数一定返回
一个元对象：function 没有 initializer 时对象不变，支持无参初始化时立即重建 payload，
需要参数时只返回 deferred 代理、以后由普通调用提供参数。引擎不关心它返回 deferred
还是立即重建，那是元对象自己的事。不会在同一次指令里再接收一个输入。
未实际执行的请求保留。计时器可压制该门；压制期间仍按普通推进／接收门判断。
重置不重启 position、计时器或 pipe 存活位图。

`meta_iostream::meta_ostream<TL>` 现在是带参初始化对象：
首次接收把输入追加到种子 TL，后续接收追加到当前列表。
重置后回到等待首次输入的代理，不是直接产出 TL；需要已初始化空列表时可显式
使用 `meta_ostream<TL>::meta_set<TL>`。
高层 `meta_ios::collect<TL>` 显式绑定 TL，保持空源仍产出初始列表的收集语义。

### print 示例

完整实现见 `examples/print.hpp`，验证见 `examples/print_smoke.cpp`。
`print<"hello #">(os, "world ")` 输出 `hello world `。

写法仍是旧版「逐字符推进 + `ready`/`delivered` 状态机 + 抑制计时器 + reset」，
只是迁到了两字模型：

- Receiver 是 `meta_ostream<>`（带参初始化对象，靠接收累积）；每个 `#` 或末尾
  `'\0'` 是一个片段边界。
- 条件用 `meta_ios::stream_run<condition, Receiver, Generator>` 启动（不是
  `meta_states::run<stream_states_co<...>>`），它在入口一次性把生成器/接收器的
  类型事实（是否未初始化、初始化函数能不能无参、有没有源）压进 8 bit 状态块。
- 用户条件自己再打三个 USER 标记（bits 40/41/42，在 stream 8 bit 块 32..39 之外）：
  `ready`（刚产出边界符）、`delivered`（片段已交付、待重置）、`hold`（本轮生成器
  被压住未推进，区分「刚产出」和「压住后交付」）。
- 交付那一轮用 `GATES_ARM` 同时置 `OBS|CONSUME` 并压制 `REC` 一轮，回调把累积的
  片段 `pop_back`（去掉边界符）再 `push_back<'\0'>` 后按 C 串输出。
- 交付后的下一轮用 `G_INITIALIZE` 重置 receiver 回「等待首次输入」的代理。

`for_each_forward` 每轮消耗一个实参；片段数 = 占位符数 + 1，末尾片段由额外的空
字符串实参承接；占位符与实参数量必须相等。`#` 与 `'\0'` 是切分边界，本身不进任何片段。

---

## 11. 计时器机制

`meta_states` 提供两个计时器槽：

- `timer0`
- `timer1`

它们的目标是：

- 在若干轮内压制某个控制位
- 到期后解除压制；能否恢复为开，取决于请求 flags 中该位是否仍置位

`G_FINISH` 不受计时器压制，始终按请求 flags 生效。仍允许以它为目标装表，
占槽、覆盖及递减规则不变，但不会清除有效 flags 中的 `G_FINISH`；
直接写入计时器字段也不能绕过此规则。

### 11.1 计时器格式（两字模型）

每个槽分两处存：

- **计数** `count`：8 位，在 looper word 的 `T0C`（bits 16–23）/ `T1C`（bits 24–31），`0` 表示空槽，`1..255` 合法。
- **目标位下标** `target`：3 位，在 looper word 的 `TARGET0`（bits 10–12）/ `TARGET1`（bits 13–15），取值 `0..7`（对应 8 个门位）。

`WINDOW` 只用了 0..3，原 8 位字段的空余 6 位让给了两个 target 下标。

`apply` 在装表窗口把 `count` 和 `target` 一起写进槽，**当场**用 `effective` 逻辑清掉目标门（FINISH 永不压制），所以装表那一轮就能压住 `gen`。每轮尾 `tick` 递减一次。

### 11.2 相关 API（两字模型）

- `set_suppression_timer<TargetBit>(word, count)`：返回 `TIMER` 指令；`TargetBit` 是类型（单 bit 位值），内部 `countr_zero` 转下标。若槽满，`apply` 忽略并给 `reason_timer`。
- `effective(looper)`：计算「被计时器压制后的有效 gates」字节（无模板参数，target 从字里读）。
- `timer_count<Slot>(looper)`：读某槽剩余计数。
- `tick_timers(looper)`：两个槽各递减一次（饱和，0 不变）。
- `timer_target<Bit>` / `no_timer_target`：target 类型（供 `set_suppression_timer` 用）。

### 11.3 区别与语义

- `set_suppression_timer`：空槽才装表；槽满则 `apply` 忽略（`reason_timer`）。
- `tick_timers`：两个槽都递减一次；`0` 停住不清。
- `effective`：运行中的槽清掉目标位，空槽不动，FINISH 永不压制。

引擎在 `apply` 内**自动**接压制（装表窗口即生效），不再是「condition 自己调 `effective`」。请求 gates 原样保留，压制只清「有效 gates」里的目标位，计时期间再次置位不能绕过。
每轮尾 tick 一次（`meta_loop64::tick`），包括任意窗口提前结转；不按窗口重复递减。
Count 为 1 且在轮首装表时覆盖当前整轮，到轮尾清槽；中途装表只覆盖装表处到轮尾的判定。

### 11.4 约束

`Target` 必须是 `meta_states` 识别的控制位之一，也必须是单 bit。

也就是：

```cpp
looper_controlled_bit<Target>
```

必须成立。

---

## 12. 为什么有 G_FINISH

`G_FINISH` 的意思不是“循环停止”，而是：

- 本轮到此为止
- 后续窗口不要再执行
- 这轮结转时要消费掉它

它和 `G_CONTINUE` 不是一回事：

- `G_CONTINUE`：是否进入下一轮
- `G_FINISH`：当前轮是否提前收尾

因此你可以让一轮在中途结束，但外层循环还可以继续。

具体截断点是：

- 窗口①置位：不推进 Generator，也不接收，跳过窗口②③④。
- 窗口②置位：Generator 已执行，不接收，跳过窗口③④。
- 窗口③置位：在总闸、接收门等条件满足时，**自己的接收仍执行**，只跳过窗口④。
- 窗口④置位：本来就到轮尾，仍只记账一次。

截断是**实例化层面**的，不只是“结果被忽略”：被跳过的窗口根本不会进入
（`meta_loop64::window_exchange` 走 `Enter == false` 分支），所以它的
`communicate` 不会启动，用户条件也不会为该窗口的对象实例化。这也是为什么
FINISH 重的轮次编译更快。

实际进入的结束窗口负责 position 加 1、tick 和阶段复位；被截断的窗口不再重复结转。
`G_FINISH` 本身不是跳过回调的门：本轮回调仍由 `OBS` + `CONT` 决定、实参消耗仍由
`CONSUME` 决定，门位从**结束本轮的那个窗口**取（`meta_loop64::step::decide_g`）。
换句话说，截断只省实例化，不改变运行期语义；要关回调请自己清 `OBS`/`CONT`
（AGENTS.md 规则 10）。

---

## 12.5 f_delay_gates：把门位脉冲预置到本轮某个窗口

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
A12                    保留，必须 0
```

构造用 `meta_stream64::ops::delay_gates(word, stage, gates, keep, communicate)`，
它返回带着这条指令的 user word（`isa::delay(...)` 只给 16 位 mail）。

### step 里的待用槽

`meta_loop64::step` 每轮维护一个 `u16` 待用指令加一个 `bool`（`delay1/2/3` /
`has_delay1/2/3`），规则只有四条：

| 情形 | 结果 |
|---|---|
| `stage <= 发出窗口` | 当场在发出窗口生效（发出窗口就是它的目标窗口） |
| `stage > 发出窗口` | 发出窗口按默认脉冲结算（等同 `NOP`），指令进待用槽 |
| 待用指令覆盖的窗口 | 该窗口的种子 mail 换成这条指令，门位就是 `gates` 字节 |
| 之后又发一条 | 覆盖待用槽里那条（一轮只保留一条） |

`keep = 0` 时，待用指令在"首次生效的那个窗口"之后立即清掉；`keep = 1` 时一直覆盖到
窗口 3。**指令不跨轮**：`step` 的窗口 0 永远从 `NOP` 起，`state` 里没有这个槽。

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

- `communicate = 1`：先 `apply` 这条指令、再跑握手。条件 Fn 看到的 `L` 里已经是这套
  门位，`ACK` 的 `mirror` 也回显这套门位；返回原字就是"接受"，返回自己的
  `GATES`/`TIMER` 就叠加在上面（用户指令优先）。
- `communicate = 0`：不实例化 `communicate`，直接按这条指令结算。这是这一族的主要
  价值——省掉一次握手，以及该窗口条件 Fn 的实例化。

### 代价与坑

- `communicate = 0` 跳过的不只是用户 Fn，还有**该窗口的流规则**：`stream_cond64` 在
  `post_gen` 判 `eol`、在窗口 3 判停流，被预置关掉就都不会跑。需要这些规则时留
  `communicate = 1`。
- 门位是**完整脉冲**：`FWD` 在轮尾一次性消费、`CONT` 是总闸，不会因为"上一窗口是它们"
  就自动保留。和 `ops::skip()` 必须显式重发 `FWD` 是同一个道理。
- 先前的 halt（窗口 0/1 清了 `CONT`）仍然优先：预置的门位同样要过 `mask1`/`mask2`。
- 条件要发出**一致**的 delay 字：`communicate` 靠"同一条请求重复"（`isa::key_of`）
  收敛，每轮都产生同一条指令就不会多花往返。

### 例子

```cpp
// 下面的 G_* 与 pre_rec_exec 取自 meta_states 命名空间。
// 窗口①决定：这一轮不接收（REC 掉），并且 pre_rec 窗口不要握手。
struct no_receive_this_round {
  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj>
  static constexpr u64 value = W == 0
      ? meta_stream64::ops::delay_gates(
            U, meta_states::pre_rec_exec,
            static_cast<u8>(G_CONTINUE | G_CALL_GENERATOR | G_NOT_SKIP |
                            G_FORWARD | G_CONSUME),
            /*keep=*/false, /*communicate=*/false)
      : U;   // 其它窗口没有新指令（返回原字即收敛）
};
```

这样 `pre_rec` 的 `communicate` 不会实例化，接收器这一轮不执行，`CONSUME` / `OBS`
仍按预置的门位记账。

---

## 13. 可运行的有限流示例

> 本节剩余部分是旧 128 位引擎的描述（该引擎已随两字模型迁移移除）。两字模型下
> `stream_states_co` 的停流规则见下面「两字模型：流停止规则」；其余沿用本节的
> 用户 Fn 协议与示例精神。

### 两字模型：流停止规则

`stream_states_co`（其窗口 Fn 是 `meta_stream64::stream_cond64`）的停流只靠下面三条规则，全部是
**用户条件（condition）该做的**，引擎（`meta_loop64`）不硬编码任何一条。流不一定有
`eol`（`meta_repeat_istream` 等无限流就没有），所以 `eol` 之外不能假设“流总会结束”。

1. **没有生成器，接收器无法无参初始化 → 停机**（窗口② `pre_rec`）。
2. **接收器 `eol` → 停机**（窗口③ `post_rec`，只对无源接收器做；`eol` 判定保留，
   否则无源流没法停）。
3. **接收器执行初始化后仍处于未初始化状态 → 停机**（窗口③ `post_rec`）。这条等价于
   “生成器没初始化成功”：元对象协议规定一个元对象调用一个未初始化的元对象，结果仍是
   一个未初始化的元对象，所以接收器调用生成器后仍未初始化，就意味着生成器自己没初始化
   成功。判定用「生成器未初始化 && 生成器不能无参初始化」+ 本轮确实执行了 `REC`
   （`G_INITIALIZE` 产生的 deferred 是正常重置，不算失败）。

这三条的「是否未初始化 / 能否无参 / 有没有源」是**类型事实**，在入口（
`meta_ios::stream_run<Fn, Receiver, Generator>`）一次性算好，压进 USER 的 8 bit 状态块
（bits 32..39），之后 `stream_states_co` 自己保护、自己读写这块状态：用户 Fn 对这 8 bit
的写入会被覆盖，只能打自己的标记（例如 `print` 用 bits 40/41/42）。这样 `drop_mask`
读 bit 而不是每窗口重算类型 trait；`eol` 仍用 `exp_utilities::eol<meta_produce_t<Obj>>`
逐窗口判定。

### 入口形状：Condition 是 MSO，种子由它自己携带

`meta_states_looper` 的公共入口与两字模型一致，仍然是四个参数、`Condition` 受
`meta_loop64::window_condition_t` 约束：

```cpp
template<meta_loop64::window_condition_t Condition, meta_object_t Receiver,
         meta_object_t Generator = meta_empty_o,
         class DriverPolicy = default_driver_policy<meta_states_looper_budget>>
struct meta_states_looper;
```

**不存在单独的 `u64 seed` 参数**。初始 user word 就是 `Condition::seed`，
用户窗口 Fn 就是 `Condition::function`。`meta_loop64::window_condition<Seed, Fn>` 本身就是
「Fn + 初始 seed」的合体，把这两半拆成两个参数等于把载体拆开。

条件载体**不是元对象**（AGENTS.md 硬性规则 9）：它只有 `seed` 和 `function`，
没有 `apply` / `meta_set`，所以类型面协议不可能把它误当成 MSO。MSO 的 `Fn` 必须满足
`meta_function_t`；值面 Fn（`value` 协议）只能放进 `window_condition`。

| 名称 | 形态 |
|---|---|
| `meta_ios::stream_states_co<Fn, Seed = u64{0}>` | `meta_loop64::window_condition<Seed, stream_cond64<Fn>>` |
| `meta_ios::stream_run<Fn, Rec, Gen>` | 入口算好 `stream_seed_word<Gen, Rec>()`，用带该 seed 的 `stream_states_co` 启动 |
| `meta_ios::node_con<Fn, Advance>` 等 | `meta_loop64::window_condition<u64{0}, node_con_t<Fn, ...>>` |
| `meta_states::exactly_at_co<I, KeepBits, EmitBits>` | `meta_loop64::window_condition<u64{0}, stream_cond64<exactly_at<I, KeepBits, EmitBits>>>`（默认即“只在第 I 轮观察”；`args_at` 传 `finish|cont|consume` / `defaults|finish`，每轮在 pre_gen 收尾） |
| `meta_states::ignore_rounds_co<First, Last, Mask>` | `meta_loop64::window_condition<u64{0}, stream_cond64<ignore_rounds<First, Last, Mask>>>`（闭区间抑制门位） |
| `meta_states::ignore_for_co<I, Count, Mask>` | 同上，区间写成半开 `[I, I + Count)`；`Mask` 默认 `G_CALL_RECEIVER` |

注意 `window_condition` 的种子（`Condition::seed`）始终是 `u64`。`stream_run` 是唯一知道
Generator/Receiver 类型的入口，所以只有它把完整 8 bit 块烘进 seed；`stream_states_co<>`
的默认 seed 为 0，此时 `pre_gen` 仍会按对象类型动态补 `no_generator`。

`meta_ios::stream_states_co<Fn>` 是公开的流条件组合入口。
省略 Fn 即 `stream_states_co<>`，默认用户执行器只做直通，
**基本流控制仍执行**，不是取消结束检测。
每个窗口先执行基本控制，仅当它保留 `G_CONTINUE` 时才调用用户 Fn。
Fn 的协议与第 5 节一致，也可传入 `meta_objects::states_executor<窗口模板>`。
基本流控制的掩码及位运算仅作用于 `.low`（低 64 位），字段恢复也只读改写 `.low`；
`.high` 不参与这些运算，始终保留用户 Fn 返回的高 64 位，未调用 Fn 时保留输入高位。
唯一例外是高 64 位的最高字节（bits 120..127）：它归 `stream_states_co` 所有，
位 0 记录本窗口的对象是 `meta_timer_object`，用户 Fn 对该字节的写入会被恢复掉。

包装器在窗口①识别没有 Generator 的情况；对于首轮已初始化的 Generator，
若 `G_CALL_GENERATOR` 原本打开，则置 `generator_delay_state` 并关闭 `G_CALL_GENERATOR`，
保留初始产物；下一轮窗口①清除该标志并重新打开 `G_CALL_GENERATOR`，不占用或修改计时器。
原本禁止推进的节点不设置延迟标志，也不会因此自动打开推进（尤其是 pipe 中间节点和支链）。
未初始化生成器仍正常调用初始化；数据 MSO 仍直接放行。
这些操作先于用户 Fn；用户 Fn 仍可修改门位，显式计时器仍压制最终有效门位。
窗口②检查生成器产物是否为结束哨兵。
无 Generator 标志与低四位中的其他标志可同时存在，窗口③/④只按该位判断，
不要求整个低四位等于 `no_generator_state`。
无 Generator 时，窗口③处理 Receiver 的初始化能力与首轮接收抑制，
需要输入却不能无参初始化的未初始化 Receiver 会停止，并置 `0b0100`。
底层 `user_flags_control_o` 的共享控制逻辑负责接收后的失败判定：
本轮实际执行过接收、结果却仍是未初始化元对象时，立即关闭 `G_CONTINUE`
并置 `0b0100`，不再调用窗口④的用户条件；该轮不会回调，后续不再传输。
该保护也适用于普通自定义条件，不要求使用 `stream_states_co`。
因门位、计时器或 pipe 上游未发值而未执行接收，不算初始化失败。
即使窗口③的 `G_FINISH` 跳过窗口④，底层仍检查已执行接收的结果，
但不会重复推进 position 或递减计时器。
窗口④仍检查无 Generator 时接收器产物的结束哨兵，正常结束不设置失败位。

即使没有发生任何回调，也可从最终 `meta_pack_stream::states` 读取诊断：
```cpp
using result = meta_states::run<meta_ios::stream_states_co<>,
    meta_iostream::meta_aligned_iterator<>>::type;
static_assert((result::states::get<meta_states::u8, meta_states::user_shift>
               & 0b0100) != 0);
```

实际 `_receive_` 仅在底层窗口路径中传递，不写入用户 flags，
`state_fn` 与用户 Fn 不需要转发执行标记。
融合窗口路径与 `user_flags_control_o` 共用位运算控制函数，不额外实例化 control MSO。

基础 bank 适配未接入当前两字引擎：控制字始终是 `u64`，bank 只作为独立的宽状态载体。
`bank_user_flags_control_o` 与固定双段桥接实验已随 128 位载体一起退役。
`enter_window<Stage, Condition, BankControl>` 支持此路径：调用保留 MSO 观察者协议，
随后显式投影前两段，通过 `meta_transfer_object` 写回旧 Condition。
这只是固定双段互操作，不提供 high 请求位、动态段映射或跨窗口持久 bank 状态。

`examples/bank_communication_smoke.cpp` 验证固定第 1 段的通讯往返，不解析申请字节。
实际 `stream_states_co` 用户条件在 `post_rec_exec` 观察 `meta_aligned_iterator`，
通过 `meta_produce_t<Object>::value` 取得 `std::size_t` 偏移，先检查不超过 255，再转换成
`u8`，将三个偏移写入 high 的三个字节。通过 MSO 调用提交给 banker，再投影并迁移
回条件；banker 的 function 负责写回，bank 本身没有通讯协议。测试同时检查完整
64 位读回、未写字节和其他段保持不变。当前测试每次从条件 high 重建固定桥接状态，
跨轮数据由条件 high 携带，不是额外 segment 的持久内核映射。条件返回原 low，
使真实 looper 只结算一次；测试中的 banker 结算结果不重复写入调度 low。

### TODO: bank 通讯与域映射（2026-11-04）

- [ ] 将 banker 元对象状态真正穿过四个窗口、循环迭代和结束路径，保存完整 bank；
  不再从条件 high 重建 bank；bank 只作为独立宽状态载体。
- [ ] 在 `bank_user_flags_control_o` 的 function 中实现装载、提交与固定额外段映射；
  bank 只保留存储原语，不承担通讯或授权协议。
- [ ] 让真实 `run<stream_states_co<条件>, meta_aligned_iterator<>,
  meta_istream<exp_list<int, double, char>>>` 走该内核，避免由用户条件手动调用
  banker；验证调度 low 只结算一次。
- [ ] 在持久映射基础上验证完整 64 位读写、跨轮保留、切换离开后重新装载旧段；
  检查未映射段、控制 low、提前 FINISH 和结束边界。
- [ ] 后续再定义并解析 high 中的申请 `u8`；当前通讯测试明确不解析。
  申请阶段与完整 64 位数据阶段必须可区分，不能把任意数据误判为申请。
- [ ] 明确授权、控制段保留、段索引越界及失败处理；当前先允许测试条件使用固定域，
  最终权限应由流调度层协调，不下放到 bank 存储层。
- [ ] 测量持久内核和真实映射的编译时间、峰值内存及模板实例化成本，不能用独立
  原生位运算基准替代整个通讯路径的结论。
- [ ] 保留 `std::size_t` 偏移到 `u8` 的范围检查，并覆盖一个 segment 的容量边界。
- [ ] 继续定位无类型列表时的调度实例化成本；只有出现可验证改善，再恢复 deep_smoke。
  空 `type_list` 替换目前没有收益，不作为恢复依据。

bank 只作为独立的宽状态载体；控制结算只对原生 `u64` 更新 position、timer、失败标志和
阶段镜像。`bench/legacy_control_reference.hpp` 已随 128 位载体一起删除。
`examples/test_smoke.cpp` 默认执行 256 轮整数源与 `meta_iterator`，可通过
`BENCH_ROUNDS` 调整规模。`BENCH_KIND=1/2/3` 分别测试 `exp_list` 输出、无成员
`type_list` 输出和 `meta_aligned_iterator`，不使用 `meta_istream`。

本次测量与说明保存在 `bench/results/segment-bank-2026-11-04/`。256 轮、各 3 次的
同版本控制算法对照中，共享内核的中位耗时相对旧控制表达式降低约
GCC 3.1%、Clang 3.5%，峰值内存变化很小；bank 差值更小且不稳定，不能据此宣称
数量级提升。旧参考只冻结控制表达式，仍共用现有计时器原语和外层 looper。
512 轮默认 iterator 的最终峰值约为 GCC 1233 MiB、Clang 689 MiB。
256/512 轮的无成员 `type_list` 均未比 `exp_list` 显示实质收益，因此没有恢复
`deep_smoke`。完整 smoke 的前后批次耗时变化与同版本算法对照分开记录；固定测量顺序
和批次漂移意味着不能将全部变化归因于内核。

以下程序消费 `char, double, int`，但只在第二轮执行一次回调。
编译期与运行期都检查回调次数，回调类型也由 `static_assert` 核实：

```cpp
#include "meta_ios.hpp"
#include <cassert>
#include <type_traits>

struct select_second {
    template <class Window, class Flags, class Object>
    using apply = typename Flags::template select<
        meta_states::user_fn::index_of<Flags>() == 1,
        meta_states::G_NOT_SKIP, 0>;
};

using selected = meta_states::run<
    meta_ios::stream_states_co<select_second>,
    meta_iostream::meta_iterator,
    meta_iostream::meta_istream_list<char, double, int>>;

constexpr bool check_callbacks() {
    unsigned calls = 0;
    auto last = selected::for_each([&]<class Stream>(Stream stream) {
        static_assert(stream.index() == 1);
        static_assert(std::is_same_v<
            meta_objects::meta_produce_t<typename Stream::to>, double>);
        ++calls;
        return stream.index();
    });
    return calls == 1 && last == 1;
}

static_assert(check_callbacks());

int main() {
    assert(check_callbacks());
}
```

`G_NOT_SKIP` 只控制回调，不妨碍其他轮的生成与接收。
如果换成 `meta_index_istream` 或 `meta_repeat_istream` 等无界流，
必须在用户 Fn 中显式关闭 `G_CONTINUE`，包装器不会凭空推断上限。

---

## 14. 进阶：手工拼 flags

如果你已经理解布局，也可以直接操作 `flags_operator`（载体是单个 `u64`）：

```cpp
#include "meta_states.hpp"

using namespace meta_states;

using f0 = flags_operator<u64{0x1234}>;      // one native u64 carrier
using tagged = f0::field_or<u8, 8, 3>;
using cleared = tagged::field_and<u8, 8, 0x0F>;
using f1 = cleared::field_or<u8, 8, 2>;

static_assert(f1::get<u8, 8> == 6);
static_assert(f1::get<u16, 0> == 0x1234);

int main() {}
```

通常阶段由 looper 维护，不需要手工推进。上例仅演示字段写入与清除；
`set<u64, 0, G_FINISH>` 会覆盖整个低 64 位，不是"仅置 FINISH 位"；
要只置位用 `opSet<G_FINISH>`。

常见操作有：

- `set<T, shift, value>`
- `deact<T, shift>`
- `inc<T, shift>`
- `dec<T, shift>`
- `field_or / field_and / field_xor`
- `opSet / opDeact / opToggle`

---

## 15. `meta_iostream.hpp` 中的常用元对象流

如果你在写 `meta_states` 的条件、接收器或生成器，`meta_iostream.hpp` 里有一些常用流可以直接拿来用。

### 15.1 读取流

- `meta_istream<TL, direction = true>`：游标遍历，`payload = is_list<Tys...>`，
  每轮只推进下标 `is_list_iter<I, direction, payload>`，读值才 `element_at`；
  `direction = false` 从尾到头
- `meta_transform_istream<TL, F>`：同一条游标遍历，读取时先对元素做变换 `F`
- `meta_index_istream<start>`：永不结束，持续吐递增下标
- `index_sequence_istream<Len>`：吐 `0..Len-1`，到头结束
- `meta_repeat_istream<T>`：永不结束，重复吐同一个类型

这些名称位于 `meta_iostream` 命名空间。有限性不是 looper 的内置概念：
使用 `meta_ios::stream_states_co<>` 或自定义条件才能在结束处停止。

`end_of_stream<End, EndType>` 由 payload 声明结束状态。
`end_of_ret<RetFn>` 在 payload 满足该协议且 `end == true` 时返回 `end_type`，
否则才调用 RetFn；这让流在结束处返回哨兵，而不是继续做无效的元素投影。
流包装器通过 `exp_utilities::eol<meta_objects::meta_produce_t<Object>>` 检查产物，
因此自定义 `EndType` 也必须满足这个结束判定，不能仅换任意类型便期待自动停止。
`meta_uninitialized` 表示尚无 payload，**不是结束哨兵**。

### 15.2 写入流

- `meta_ostream<TL>`：普通追加型输出流
- `meta_jostream<TL>`：如果输入本身是类型列表，则自动摊平合并
- `meta_rostream<TL>`：前插型输出流，结果顺序会反转
- `meta_filter_ostream<TL, pred>`：满足谓词才写入
- `meta_transform_ostream<TL, F>`：写入前先做变换
- `meta_forward_ostream<TL, F>`：按位置映射输入
- `meta_iterator`：可替换状态的 iterator 风格 ostream
- `meta_transform_iterator<F, init>`：带初始化能力的 iterator 风格对象
- `meta_aligned_iterator<Alignment = 0>`：把类型映射到运行期对齐地址偏移
  （0 = 按每个类型的 `alignof` 自动对齐；给定 2 的幂则所有槽位统一用这个边界，1 即紧凑排列）

### 15.3 这些流和 meta_states 的关系

`series_initialize(series, args...)` 为已知空参数栈提供一次性直接构造路径，
入口检查为空后不逐槽检测 live。它支持原 `link_f` series 和独立共享参数栈
原型 `link_shared`；后者的 binder 只持有 callable，以类型编码参数下标区间，
由 series 统一拥有一块对齐参数缓冲。详见 [共享栈实验](examples/shared_series.md)。

`meta_aligned_iterator` 产生的游标通过 `get(base)`（使用 `std::launder`）
访问已构造对象，保留 base 的 const 属性和目标对齐检查。需要直接访问时，调用者
可用 `address_of(base)` 取得字节地址，再自行 `reinterpret_cast` 为槽位类型指针。
这条显式路径的类型、对齐、生命周期及指针有效性由调用者保证；不能用它规避需要
launder 的对象替换规则，也不能用赋值开始非平凡对象的生命周期。
`launder` 是否影响优化需按具体编译器和调用路径验证，不保证移除它总会更快。

`function_binder::live_arguments()` 在全部参数已构造后返回非拥有的可写 range，
否则抛 `not_fully_bound`。其中类型是实际存储类型（例如 `T&` 参数存为 `T*`），
不是原始形参类型。直接赋值不更新绑定游标或存活位；不得通过视图自行销毁、重建
槽位。视图不得跨越 binder 的 `clear()`、赋值、移动或销毁继续使用。空签名没有
可访问的参数槽，返回 range 中的内部占位槽不是已构造参数。

它们满足普通元对象协议，可作为 `meta_states::run`、`meta_states::looper` 的对象。
但协议兼容不等于自动具备流结束控制；推荐以 `meta_ios::stream_states_co<Fn>` 组合。
payload 可以是计数器等非列表状态；通用层不应假设存在 `front / pop_front`。

如果你的状态逻辑需要：

- 逐个消费类型
- 构造/拼接类型列表
- 过滤、映射、折叠
- 生成有界或无界序列

这些流会非常常用。

---


### 15.4 流的协议形状与实现约定

每个流都只满足元对象协议，所以能和 `meta_states::run` / `looper` 直接配套，也能和自己写的
流互换：

- `istream`：`::type` 是剩余状态，`::ret` 是当前要吐出的值，`apply` 推进一步；
- `ostream`：`::type` 是累积结果，`apply(this_state, from_ins)` 吸一个进来。

几条实现约定：

- `meta_istream`（带初始化器版）构造时不碰用户的类型列表：第一次调用时由 `initialize`
  把用户列表**重新标记**成 payload `is_list<Tys...>`（同一份元素包，不复制、不重拼），
  之后每轮只推进游标 `is_list_iter<I, direction, payload>`，读值时才 `element_at`
  （有 `__type_pack_element` 就是一次包展开，否则回落到 `exp_select_from` 的二分 drop）。
  所以用户列表原样不动，喂 `exp_list`、`std::tuple`、`std::variant` 这类"类型列表形状"都行，
  且初始状态是"未初始化"，由 looper 的无参初始化协议接管。
  这一版取代了旧的 `pop_front` 形态（每轮把尾巴重新拼成一个更短的 `exp_list`）：1024/2048 轮
  下旧形态要多花约 1.35–1.75x 的编译时间、2.3x 的模板实例化内存（见 README 的同名小节）。
- `add_front` 把 T 插到任意"类型列表形状"的前面并保留它原来的模板（不强行变成
  `exp_list`）；每步都前插，所以最终列表是到达顺序的逆序（适合逆序析构）。
- 过滤类 ostream 的两个分支都做成 thunk：谓词为假时 `add_f` 不会被实例化；谓词为真才收下，
  否则这一步列表不动。
- `collect` 在收到的值本身就是类型列表时摊开逐个并入，而不是把列表当成一个元素。
- `index_istream` 永不结束（payload 是单元素 `exp_list`，`exp_size == 1`）；
  `index_sequence_istream` 有界，吐出的位置归一化成 `std::integral_constant`（而不是状态类型
  本身），这样 `is_same<cache, integral_constant<size_t, K>>` 这类精确判定能命中，循环状态
  仍是 `index_counter`；`repeat` 永不结束，每次吐同一个 T。
- payload 自己声明"我结束了"（`end_of_stream` / `end_of_list`），looper 和条件用它判流结束，
  不必去猜 payload 的形状（列表长度、计数器……）。

## 16. 常见坑

### 16.1 不要把用户自定义位写进 gates 字节里

gates 字节是 looper 的控制区。

如果你需要自己的状态，请放在：

- 高 64 位（bits 64..127），例如 `Flags::set<u64, 64, Value>`
- 自己管理的 payload 中
- 仅用通用 looper 时，user 的 bits 16、17 可供上层协议使用；bit 18 是失败诊断，
  bit 19 是用户可写的待初始化标志；流包装器保护 bits 16..18，
  无 Generator 的 Receiver 首轮接收抑制还会使用 timer0

### 16.2 计时器目标只能是单 bit

不要把多个控制位混在一个 timer target 里。

### 16.3 `G_FINISH` 是一次性的

它会在结转时清除，不要拿它当长期状态位。

### 16.4 默认回调收到打包视图

需要裸产物时，从视图中选择对象，再通过 `meta_produce_t` 读取，也可以用 §9.3 的变换重载直接传给回调。

### 16.5 注意版本更新

这个库仍在开发中，`meta_states.hpp` 才是最适合关注的对外入口；如果你依赖较多内部细节，建议定期对照最新头文件。

---

## 17. 速查表

### 入口

- `meta_states::make_condition<Executor>`
- `meta_states::run<Condition, Receiver, Generator>`
- `meta_states::looper_t<Condition, Receiver, Generator, Args...>`
- `meta_states::pack_stream<Receiver, Generator, States>`

### 控制位

- `G_CONTINUE`
- `G_NOT_SKIP`
- `G_CALL_GENERATOR`
- `G_CALL_RECEIVER`
- `G_FINISH`
- `G_FORWARD`
- `G_INITIALIZE`
- `G_CONSUME`

### 阶段

- `pre_gen_exec`
- `post_gen_exec`
- `pre_rec_exec`
- `post_rec_exec`

### 计时器

- `set_suppression_timer`
- `override_suppression_timer`
- `clear_timer`
- `tick_timers`
- `effective`

### 预置门控（f_delay_gates）

- `isa::delay(stage, gates, keep, communicate)`：编码成 16 位 mail
- `ops::delay_gates(word, stage, gates, keep, communicate)`：带这条指令的 user word
- `isa::delay_stage` / `delay_gates` / `delay_keep` / `delay_communicate`：读字段
- `meta_loop64::step::delay1/2/3` + `has_delay1/2/3`：本轮待用槽

### 常用元对象流

- `meta_istream`
- `meta_ristream`
- `meta_transform_istream`
- `meta_ostream`
- `meta_jostream`
- `meta_rostream`
- `meta_filter_ostream`
- `meta_forward_ostream`
- `meta_index_istream`
- `index_sequence_istream`
- `meta_repeat_istream`
- `meta_iterator`
- `meta_transform_iterator`
- `meta_aligned_iterator<>`

---

## 18. meta_pipe（编译期管道）

`meta_ios::meta_pipe` 自己就是 looper：状态是扁平 slot，每轮做一次 fold。
中间段不再是“装着流的 meta object”，每段是一个 `(rec, con)` 节点：

```
meta_pipe_impl<main, recN, conN, ..., rec0, con0, gen>
```

```cpp
#include "meta_ios.hpp"
using namespace meta_iostream;

using offsets = meta_ios::meta_pipe<meta_istream_list<int, double, char>>
                    ::all_to<meta_aligned_iterator<>>
                    ::run<meta_ostream<>>
                    ::type::to_t;
```

- `all_to<Rec>`：追加一段；默认 con 是 `stream_states_co` 的 pipe 版本
  （节点 0 的 `G_CALL_GENERATOR` 开，其余关）。
- `all_to<Rec, con<C>>`：显式指定这段的 con（con 置后）。
- `run<Rec>` / `run<Rec, con<C>, main_con<M>>`：最后一段 + 全局 main；
  `::type` 是 `pipe_view`（`to` / `to_t` / `from` / `from_t` / `reg` / `index()`）。
- `meta_pipe<>`：没有 gen，默认 `meta_empty_o`。

实现上的关键点：

- 每轮的 fold 从 gen 往输出方向走：节点 0 推进 gen，其余节点的输入是上一个
  节点的 `rec'`（它已经是 generator），所以中间节点的 `G_CALL_GENERATOR` 默认关。
- looper 的单步逻辑是 `meta_states_looper_step`（四窗口，不递归）；pipe 保留独立
  的节点单步实现，采用相同窗口语义，并增加 fold / emit / flush 规则。
- 每段节点 word 的 USER 字有 `PIPE_EMIT`（USER bit 46）和 `PIPE_FLUSH`（USER bit 47）：
  filter 用 EMIT 跳过元素；`wait_for_end_con<>` 活着只收不发，死亡那轮按 FLUSH
  冲刷最终累积值。
- pipe 的运行状态只有两个 `u64` 位域字（硬性规则 2）：寄存器 `pipe_control`
  （`PHASE`(0..7) / `REMAINING`(8..15) / `POS`(16..47)）和存活位图（bit k = 节点 k
  存活，bit 0 是输入端）。每轮 `POS + 1`、`REMAINING - 1`；一个 chunk 用满
  `REMAINING` 就把 `PHASE` 置 `more` 交给外层 driver，`main_con` 决定停时置 `done`。
  跨轮的数值 / 布尔状态只在这两个位域里，模板参数只带类型；fold 另传一个 fold word
  （`HAS_VALUE` / `DIED` 两个位），节点下标由 `sizeof...(Rest)` 现算。
- 非输出最末节点死亡 → 本轮传完最终结果后 pipe 停；输出最末节点死亡 → 清位、
  以后不再调用，`main_con` 按位图决定是否继续。filter 不死亡，只 skip。
- 一个 `meta_states_object` 可以放在 gen/rec 位（它的 flags 就是产出）；
  用 MSO 当 rec 位的 `type_mask` 例子见 `type_safe_aligned_iterator.hpp`。

`type_safe_aligned_iterator.hpp` 是管道的实际使用者：对齐偏移用
`meta_pipe<...>::all_to<meta_aligned_iterator<>>::run<meta_ostream<>>` 收集，
总大小用一次 `run` 得到，类型安全位图用 MSO 当 rec 位跑一次流得到。

---

## 19. 分块续跑（chunk driver）

轮次不再是一条递归链跑到底：looper 每段最多 `META_STATES_LOOPER_BUDGET` 轮
（默认 64），pipe 使用独立的自适应预算。到预算就把状态交给 driver 续下一段。

控制面是一个 driver MSO：

```cpp
meta_states_object<driver_seed_flags<Budget>::value, driver_fn<Policy>>
```

driver 的 128 位 flags 是它的寄存器，布局由 `driver_control` 定义：

- 低 64：`pc`(u16) / `remaining`(u8) / `chunk_index`(u16) / `chunk_round`(u8) /
  `timer0`(u8) / `timer1`(u8)
- 高 64：`phase`(u8) + `observes` / `has_more` / `boundary` / `stopped` /
  `paused` / `yielded` / `skip` / `error` 位 + `policy_state`(u16) + `user`(u32)

`driver_fn<Policy>` 有 `round` / `more` / `decide` 三个窗口；默认
`default_driver_policy<Budget>` 实现预算、phase、timer tick 和决定位：

- 每段起始 `remaining = B-1`；`round` 递减，减到 0 的那一轮结束后 phase=more；
- `more` 重置 `remaining`、`chunk_round`，`chunk_index+1`；
- `continue_` 为假时 phase=done；
- timer0/timer1 每轮递减到 0；
- `decide` 把 `skip_t` / `yield_t` / `stop_t` 写进 `skip` / `yielded` /
  `stopped` 位，`stop` 同时 phase=done。

chunk/driver 不再按 `Continue`/`AtBudget` 特化：控制流只读 driver flags 的
`phase`/`remaining`，用 `if constexpr` 选择 run/more/done。段尾的
driver/state/feed/has_more 由 `flags_end` 从 rest 一路传上来：

```cpp
flags_end<Driver, State, Feed, HasMore>
```

所以一段的结果就是 `flags_end` 的字段；`driver::type` 在 `has_more` 时展开
下一段，否则取 `feed`。

回调里可以读本轮开始前的 driver 状态（looper 的打包视图和 pipe 视图都
有 `Stage::driver`）：

```cpp
loop::for_each([](auto stage) {
  using D = typename decltype(stage)::driver;
  constexpr auto remaining =
      D::flags::template get<u8, meta_states_looper_details::driver_control::remaining_shift>;
  constexpr auto phase =
      D::flags::template get<u8, meta_states_looper_details::driver_control::phase_shift>;
});
```

自定义 policy 需提供 `seed_remaining` 和 `round` / `more` / `decide` 窗口（继承 `default_driver_policy<Budget>` 即可）。looper 用 `meta_states::looper_with_policy` /
`meta_states::run_with_policy<Condition, Receiver, Generator, Policy, Args...>`；
pipe 用 `run<Rec, Con, Main, Policy>`，默认 `default_pipe_driver_policy`。

- looper 的状态是 `(Condition, Receiver, Generator)`；
- pipe 的状态是 `(Main, Nodes, Gen)`，外加两个位域字：寄存器
  （`PHASE` / `REMAINING` / `POS`）和节点存活位图；
- 预算就是“每段轮数”：pipe 的 `REMAINING` 从 `pipe_budget` 递减到 0，正好
  `pipe_budget` 轮（`-DMETA_PIPE_BUDGET=...` 覆盖，默认 64，上限 255）。

```text
depth ≈ O(Budget + Rounds / Budget)
```

本轮 flags driver 重构后按用户要求没有跑 2000 轮 deep stress；100 轮 looper/pipe
（跨默认预算边界）已通过。`examples/deep_smoke.cpp` 保留作需要时的 stress 入口。
pipe 的预算用 `META_PIPE_BUDGET` 覆盖（默认 64，受 `REMAINING` 的 u8 宽度限制 ≤ 255）。

两个实现细节：

- `for_each` 的段边界不在 chunk 内调用下一段，而是由 driver 顺序调用；
  这样函数体的实例化链也在段边界处断开，而不是只在类型层断开。
- `observes` / `observes_within_fn` 是惰性 any：当前状态已有回调时不再实例化
  后面的 `Rest::observes`，探测停在第一个回调状态；执行仍走到最后一个回调。
- `for_each_forward` 用“剩余参数数量”参与判断未来是否还有回调
  （`observes_within_fn<N>`），避免把已经执行的回调返回值丢掉；这个判断也跨段。

限制：driver 仍有一层 `Rounds/Budget` 的递归；runtime 的 `for_each` 仍是一轮一层
调用；真正无限长需要 `-ftemplate-depth` 或非标准的状态化元编程。looper 的预算可用
`-DMETA_STATES_LOOPER_BUDGET=...` 覆盖，不影响 pipe。

---

## 20. skip / yield / stop 决定

窗口函数（`stream_states_co` / `node_con` 里的用户 Fn）除了返回 flags，还可以返回
三个标记：

| 标记 | 效果 |
|---|---|
| `skip_t` / `skip()` | 清 `G_CALL_RECEIVER`、`G_NOT_SKIP`（pipe 还清 `PIPE_EMIT`），**保留 `G_CONTINUE`** |
| `yield_t` / `yield()` | 置 `G_CALL_RECEIVER`、`G_NOT_SKIP`（pipe 还置 `PIPE_EMIT`），保留 `G_CONTINUE` |
| `stop_t` / `stop()` | 清 `G_CONTINUE`，结束循环 |

归一化发生在 `stream_fn` 里：以 `controlled_flags` 为底做 `opDeact` / `opSet`，
所以 skip/yield 只是改门位，不会把“结束”和“跳过”混为一谈。TMP 的 `apply` 是类型
别名，写 `using apply = yield_t;`；`skip()` / `yield()` / `stop()` 是 constexpr
函数形式，方便 `decltype(...)`。例子见 `examples/decision_smoke.cpp`。

`for_each` / `for_each_forward` 用 `invoke_result_t` 识别回调返回类型：
`stop_t` 立即停止并返回 `stop_t`，跨 chunk 也不会进入下一段；`skip_t` / `yield_t`
不作为观察值，继续遍历，若是最后一个回调则返回该标记，否则返回后面的观察值。
例子见 `examples/for_each_decision_smoke.cpp`。

---

## 21. 一句话总结

`meta_states_looper` 是一个“由 flags 驱动的编译期四窗口循环器”，你通过 `Executor` 定义每个窗口的规则，通过 `Receiver / Generator` 定义数据流动，通过 `meta_states.hpp` 暴露的 API 完成可组合、可暂停、可计时、可打包的状态循环。

## 22. 内部实现要点（从 `meta_states_looper.hpp` 注释归档）

这些是引擎实现层面的约定，用户通常不用碰，但改引擎时必须遵守。

### 22.1 分块与预算

- `META_STATES_LOOPER_BUDGET`（默认 64）是一段最多跑多少轮。超过就停在"可续跑状态"，
  由外层 driver 开下一段，避免单条递归链把模板实例化深度吃满；可在包含头文件前用
  `-DMETA_STATES_LOOPER_BUDGET=...` 覆盖。
- chunk 的 `Remaining` 从 R 递减到 0（共 R+1 轮），driver 从 `budget-1` 起一段，
  所以满额正好是 `budget` 轮。

### 22.2 门位与相对位

- 8 个门位全在 low 的最高字节，`gates_of` 一次右移整字节取出，之后所有门判断都在
  8 位整数上做（`gate_continue` 等是相对位）。
- `gates_have(gates, set_bits, clear_bits)` 用一次与-比较表达"set 全置位且 clear 全清零"，
  这样 `G_FINISH` 这种负位也能和正向门位放进同一个比较，不必拆成 `a && b && !c`。

### 22.3 计时器

- `suppression(timer)`：空槽（count == 0）给 0，否则给 `1 << target`；`0 - (count != 0)`
  是全 1/全 0 掩码，一条与就完事，不产生分支。
- `tick(timer)`：计数 ≤ 1 时整槽清空。计数 1 减完归 0、槽位必须真正空出来；已经是 0 的
  字段也顺手清，保证 `timer_value == 0` 等于空槽。实现是无条件减一再用掩码决定是否保留，
  `count == 0` 时的借位随后被 `& 0` 抹掉，无分支无副作用。
- 两个 16 位槽在 low 里连续（bit 24..55），`effective_value` / `tick_low` 一次右移取出 32 位，
  高低半各算一次，省掉对原始 low 的第二次移位。
- `arm_timer_value` 只在"允许覆盖"或"槽位空着"时写；写使能是掩码，读-改-写无分支。
- `set_suppression_timer` 不覆盖正在计时的槽；`override_suppression_timer` 强行换表；
  `Count` 必须 ≥ 1（要清槽用 `clear_timer`）。

### 22.4 阶段镜像与结算

- 四个阶段号是同一 nibble 里的 one-hot 位（0x10 / 0x20 / 0x40 / 0x80），推进就是左移；
  0x80 溢出时用 `>>3` 折回 0x10。
- 用户 flags 里的阶段镜像存放在 user 字段高 4 位，值就是窗口常量本身；由
  `user_flags_control` 维护，用户函数不要再自己 push。
- 结算（index +1、计时器递减、阶段复位）放在轮尾：轮首记账会让同一轮四个窗口看到不同的
  `position`，按 position 判断的用户函数会错位；计数放在轮尾则一轮内所有窗口看到稳定的
  计数，`count == 1` 正好表示"从装表压到本轮结束"（一整轮）。任意窗口置了 `G_FINISH`
  时同样立刻记账 + 递减 + 复位，提前结束的那一步也要记进去。
- 除实际接收后的初始化失败会关闭 `G_CONTINUE` 外，`user_flags_control` 不改用户门位；
  压制只影响 looper 的判定（`effective`，见单步的 `*_judge`），用户 flags 原样保留。
  否则只在种子或单步里写一次的 `G_NOT_SKIP` / `G_CONSUME` / `G_FORWARD` 被压过就再也回不来。
- `meta_states_settle` 只负责消费 `G_FINISH` 这个一次性标记，记账已经在一轮开头由 control 完成。

### 22.5 惰性与驱动

- `any_observes` / `any_within` 是惰性判断：`Current` 为真时不再实例化 `Rest::observes`。
  直接写 `Current || Rest::observes` 时编译器为了拿到成员仍然会实例化 `Rest`，即使 `||`
  在常量求值时短路。
- 同理，`meta_loop64::window_exchange<Enter, ...>` 把“这一窗口是否进入”做成模板参数：
  `Enter == false` 时 `communicate` 根本不被指名，被截断的窗口既不跑握手也不调用用户
  条件。窗口②的进入条件是 `!fin0`、窗口③是 `!fin0 && !fin1`、窗口④是
  `!fin0 && !fin1 && !fin2`——只看 FINISH；关总闸（不置 FINISH）仍然照旧走完后续窗口。
- driver 是一个 MSO，128 位 flags 就是它的寄存器（低 64 数据/计数器，高 64 控制/状态），
  布局由 `driver_control` 定义。
- 字节级 SWAR：`zero_byte_flags` 用每个字节的 0x80 位精确表示"该字节为 0"，借位不会串到
  邻居；`dec_pair_if_nonzero` 一次给两个相邻 u8 计数器做饱和减一。相位和标志位用
  `0 - bit` 掩码混合，不做 `*0 / *1` 乘法。
- `meta_states_feed::index()` 返回 `position - 1`：position 只在轮尾递增，而视图是轮尾之后
  建好的，减一正好等于本轮四个窗口里用户函数看到的 position。
