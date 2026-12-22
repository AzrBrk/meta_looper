# meta_objects 使用说明

`meta_objects.hpp` 是 `meta_states_looper` 的最底层。**先读本文再动手**；直接把元对象里的
`::apply` / `::type` / `::function` 拆出来拼装，是最常见的误用，会绕开协议、破坏未初始化
处理，并让 MSO 的语义失效。

## 1. 元对象是什么（以及不是什么）

元对象是**模板递归的抽象**：一个对象 = 载荷（`::type`）+ 更新函数（`::function`），
每次调用 `apply<Args...>` 产出**一个新的元对象**（载荷已被更新），这就是 looper 一轮一轮递归
推进的基础。

- **不是类型列表。** 载荷可以*恰好*是列表，但元对象本身不是容器，不要对它做
  `exp_size` / 遍历 / 拼接 / 取元素；要列表就操作载荷（`pack::to_t`、`exp_list`）。
  （`exp_size<MO>` 只是为已初始化对象穿透到载荷的便利特化。）
- **不是函数的包装壳。** 不要为了“调一下 F”去取 `MO::function` 再自己 `meta_invoke`；
  这样得到的是裸载荷，丢掉了对象协议。
- **不是值。** 它们没有运行期状态；全部语义发生在类型层。

## 2. 对象家族

| 类型 | 载荷/产出 | 说明 |
|---|---|---|
| `meta_object<F>` | 未初始化 | `F` 须满足 `object_initializer`，首次调用用 `F::initialize` 建立载荷 |
| `meta_object<OBJ, F>` | `::type` | `apply<A...>` → `meta_object<meta_invoke<F, OBJ, A...>, F>` |
| `meta_ret_object<OBJ, F, Ret>` | `::type` + `::ret` | 更新状态用 `F`，对外产出 `::ret = Ret<OBJ>`（状态与结果分离） |
| `meta_timer_object<N, ...>` | `::type` + `::timer` | 带计数/中断判定的对象；`::timer` 为 false（计数归零 / `break_f` 命中）后不能再 `apply`，`stream_states_co` 用它判流结束 |
| `meta_states_object<Flags, Fn>`（MSO） | `::flags` | 以 `u64` 或 `segment_bank<N>` 为状态；`Fn::apply<flags, objects...>::value` 给出新 flags。**观察者**。`Fn` 必须满足 `meta_function_t`；值面（`value` 协议）条件不要用 MSO，用 `meta_loop64::window_condition` |
| `meta_empty_o` 等 | — | 占位对象 |

统一接口（`meta_object_t` 概念）：`meta_set<T>`（换载荷）、`apply<...>`、`function`。
初始化状态用 `initialized_meta_object_t` / `uninitialized_meta_object_t` 判断，
不要自己写 `requires { typename T::type; }`。

对象种类不规定槽位角色：`meta_object` 也能作为 generator 产出，`meta_ret_object`
也能作为 receiver；后者只是额外提供 `ret` 映射。双槽执行先推进 generator 槽，
再通过 `meta_object_invoke` 将其产物交给 receiver 槽，具体投影遵循下面的调用协议。

### 2.1 MSO 的双载体

`meta_states_object` 入口接受 `auto Flags`。整数种子统一规范化为单个 `u64`，
因此 `meta_states_object<7, Fn>` 与 `meta_states_object<u64{7}, Fn>` 是同一类型。
`flags_operator<u64>` 的位运算全部是原生整数操作。

类类型 128 位载体及其头文件已从仓库移除；
需要宽状态时使用 `segment_bank`，或由调用方显式携带两个 `u64` 字。

新载体为 `meta_objects::segment_bank<N, std::uint64_t>`，`N > 0`；只存独立的
64 位段，不提供全宽整数运算或隐式跨载体转换。bank MSO 使用
`bank_flags_operator<State>`，其 `value` 是完整 bank，并符合 `flags_operator_type`。
bank 的 `apply` 和 `meta_set` 只接受同载体、同容量结果；u64 MSO 不隐式切换成 bank。
当前 looper 的条件、driver 和控制布局都落在两个显式 `u64` 字上，不使用 bank。

bank 值接口：`read(index)`、`write(index, value)`、`update(index, mask, bits)` 为
`constexpr`；越界在运行期抛 `std::out_of_range`，编译期求值时被拒绝。
`with_segment<Index>(value)` 为 `consteval`，返回更新副本且约束 `Index < N`。
flags 类型接口：`segment<Index>`、`set_segment<Index, Value>`、
`update_segment<Index, Mask, Bits>`、`reset`；所有段操作只对指定 `u64` 求值。

```cpp
#include "meta_objects.hpp"

struct update_register {
   template<class Flags, class...>
   struct apply {
      static constexpr auto value = [] {
         auto bank = Flags::value;
         bank.update(3, 0xFF, 0x42);
         return bank;
      }();
   };
};

using registers = meta_objects::meta_states_object<
   meta_objects::segment_bank<16>{}, update_register>;
using next = meta_invoke<registers>;
static_assert(meta_objects::meta_produce_t<next>::value.read(3) == 0x42);
```

元对象状态依旧通过模板递归积累。`constexpr`/`consteval` 只负责一次更新内部的值计算，
不会取代元对象调用协议；`consteval` 强制编译期求值，不保证比 `constexpr` 更快。

## 3. 对象之间怎么调用（核心规则）

> **元对象调用元对象，必须走 `meta_object_invoke<OBJ1, OBJ2, Args...>`
> （条件调用用 `meta_invoke<invoke_object_if<cond>, OBJ1, OBJ2>`）。
> 不要把 OBJ2 拆开（`OBJ2::type` / `::ret` / `::flags`）再喂给 OBJ1。**

`meta_object_invoke` 替你完成了这些事：

1. **按对象种类取正确产出**：pure/timer → `::type`，ret → `::ret`，MSO → `::flags`。
   自己拆很容易取错（例如把 ret 对象的 `::type` 当成它的结果）。
2. **未初始化处理**：OBJ2 可无参初始化则优先无参初始化，再将产物和 `Args...` 交给 OBJ1。
   仅当 OBJ2 未初始化且不能无参初始化时：非空 `Args...` 用于初始化 OBJ2，
   随后只将产物交给 OBJ1，不重复传递初始化参数；空参数则返回
   `meta_object_initialize<OBJ2>`，不调用或保存 OBJ1。该延迟初始化对象符合
   `uninitialized_meta_object_t`，产物为 `meta_uninitialized`；
   后续 `meta_invoke<结果, InitArgs...>` 只初始化 OBJ2。
3. **MSO 观察者语义**：OBJ1 是 MSO 时，收到的是 OBJ2 **整个对象**（包括另一个 MSO，
   不自动初始化、不投影）；需要 flags 就显式读 `Object::flags`。手拆会丢掉这一层。
4. **一个入口，新增对象种类时只改协议**，调用方不必改。

```cpp
// 正确
using r  = meta_objects::meta_object_invoke<Receiver, Source, Extra...>;
using r2 = meta_invoke<meta_objects::invoke_object_if<cond>, Receiver, Source>;

// 错误：拆出载荷，绕开协议
using bad  = meta_invoke<Receiver::function, typename Source::type>;
using bad2 = meta_invoke<Receiver, typename Source::ret>;   // 种类变了就错
```

### 元对象调用非元对象

被调用方**不是元对象**（普通类型、类型列表、值类型等）时，直接 `meta_invoke<MO, Args...>`：
返回值是**更新后的元对象**（`meta_invoke` 内部调用 `MO::apply<Args...>`，载荷已更新），
不是载荷本身。
`meta_object_invoke` 只用于“元对象调元对象”，因为只有那时才需要按对象种类投影产出。

```cpp
using next = meta_invoke<meta_object<int, F>, double>;  // 仍是元对象
using v    = typename next::type;                       // 需要载荷时再读
```

### 元对象当元函数用（含 meta_iostream 的流）

元对象本身就是元函数：**`meta_invoke` 整个元对象**，不要取出它的 `::function`。
`meta_iostream` 里的流也一样，它们只是元对象别名：

```cpp
using r = meta_invoke<meta_jostream<listA>, listB>::type;  // listA 与 listB 摊平合并
```

**严格禁止**直接使用 `xxx_stream_details::xxx_f`（如 `join_ostream_detail::auto_join`、
`basic_ostream_detail::add_f`）等流的底层算法：`detail` 命名空间不是公开接口，
绕过元对象就绕过了初始化、产出投影等协议，实现一改就坏。要这种行为就 `meta_invoke`
对应的流对象。

### 状态迁移与产出

- `meta_transfer_object<From, To>`：把 From 的产出写进 To 的载荷（`To::meta_set`），
  looper 用它把当前状态适配给条件对象。不要手写 `To::meta_set<From::type>`。
- `meta_produce_t<MO>`：只读取产出，**不调用**；未初始化为 `meta_uninitialized`。
  这是 cache / 流结束检查（`eol<meta_produce_t<...>>`）的来源。
- `meta_object_initialize<OBJ>`：只在 function 没有 initializer 时原样返回对象；
  否则无视对象是否已初始化，重新执行 initializer，或返回延迟初始化元对象。
  initializer 的结果通过原对象的 `meta_set` 写回，保留 ret 投影、timer 当前计数及 MSO 载体；
  这不是恢复整个对象的原始配置，也不会执行普通 `apply` 或递减 timer。
  延迟结果提供 `apply`、`meta_set` 和 `function`，但没有 `::type`，因此协议仍将其
  识别为未初始化对象；`meta_invoke<结果, InitArgs...>` 直接执行原 function 的
  `initialize` 并重建 OBJ，不会更新旧 payload。

## 3.5 什么时候可以读载荷（对照 looper / iostream / main.cpp）

对照现有代码，合法的“拆”只有两类：

1. **回调里的最终读取**：looper 回调拿到的 `stage_t` 就是当前载荷，用户读
   `stage_t::type`、`states.object()`、`typename decltype(states)::to_t::type`
   （见 `main.cpp`）是消费结果，不是元对象之间的调用。
2. **looper 实现内部（特例，勿效仿）**：`meta_states_looper.hpp` 为了编译时间必须做极端的
   位运算优化，否则整个状态机的编译时间会爆炸，所以允许在内部直接读写 MSO 的 flags。
   这个特例只属于 looper 本体；其它代码（binder / series / 示例 / 新组件）不得借此拆对象。
   具体表现：`meta_states_looper.hpp` 里对**自己持有的** MSO 条件对象读
   `Cond_o::flags` / `meta_set<flags_operator<...>>` 来暂存、恢复 flags，但**调用**仍走
   `meta_object_invoke<staged, Obj>`；Receiver 与 generator 之间用
   `invoke_object_if<_receive_>`；读生成器产物用 `meta_produce_t<Generator>`。
   `meta_iostream.hpp` 的 istream/ostream 都是 `meta_object` / `meta_ret_object` 的
   **别名**（`meta_jostream<TL> = meta_object<TL, auto_join>`），载荷是
   `exp_list`，但对外仍以对象身份交给 looper，调用者不碰 `::type`。

判定：对象 A 去调用对象 B 时，只要你手里在写 `B::type` / `B::ret` / `B::flags`，
就该换成协议。

## 4. 与 looper 的关系

`meta_looper<Condition, State, Generator>` 每轮做三件事，全部是对象协议：

1. `meta_transfer_object<State, Condition>` 求条件；
2. `invoke_if<cont>` 推进 Generator；
3. `meta_invoke<invoke_object_if<cont>, State, generatorStage>` 把生成结果应用到 State。

结束后 `::type` 是最终状态，回调里拿到的 `stage_t` 是每轮载荷。
**不要在 looper 之外重造这套递归**（手写 fold / 小 executor）；需要自定义条件用
`make_looper_condition`，需要执行入口用 `meta_states::run<...>`。

## 5. 常见误用清单

| 误用 | 后果 | 改法 |
|---|---|---|
| 把元对象当 `exp_list` 使用 | 语义错位，长度/遍历无意义 | 操作载荷，或用 `pack::to_t` |
| `OBJ2::type` / `::ret` / `::flags` 手拆后调用 OBJ1 | 种类/未初始化/MSO 语义丢失 | `meta_object_invoke` |
| 手写 `cond ? invoke : keep` | 两分支实例化，ill-formed 分支炸编译 | `invoke_object_if<cond>` |
| 用 `std::conditional_t` 选对象 | 同上 | `invoke_object_if` / `select_if_t` |
| 使用 `xxx_stream_details::xxx_f` 等流底层算法 | 绕过对象协议，依赖非公开实现 | `meta_invoke<某流, ...>` |
| 直接取 `MO::function` 另起 executor | 绕过协议 | 保持在对象内，用 `meta_object_invoke` |
| 假设 MSO 收到 flags | MSO 收到整个对象 | 显式读 `Object::flags` |
| 修改 `meta_objects.hpp` 的协议 | 影响全栈 | 先取得明确同意（见 `AGENTS.md`） |

## 6. 自检

1. 我是不是在 `typename X::type` / `::ret` / `::flags` / `::function` 上操作另一个元对象？
   → 换成 `meta_object_invoke` / `meta_transfer_object` / `meta_produce_t`。
2. 我是不是在把元对象当列表遍历？→ 取载荷，用 `exp_list`。
3. 条件分支会不会实例化不合法分支？→ `invoke_object_if` / `if constexpr`。

参考示例：`examples/object_invoke_smoke.cpp`。

## 7. 实现备注

这些是原先写在 `meta_objects.hpp` 注释里的实现约束，统一记在这里。

- **模板模板参数必须写变参形式。** `meta_timer_object` 声明为
  `template <std::size_t, class...>`，在偏特化里做模板模板参数推断时，如果把它绑成
  定长 4 参数（`template <std::size_t, class, class, class>`），Clang 会拒绝这种绑定
  （P0522 场景）：特化静默不匹配，退回主模板 `type = MTO`，于是 timer 从第二轮起原样
  返回，倒计时和 payload 都不再推进。GCC 两种写法都接受，所以这个 bug 只在 Clang 上
  表现为"类型不随轮次变化"。
- **`meta_empty_o` 只是一个普通元对象**，没有特殊调用规则；`meta_empty_object_t` 是留给
  上层判断"空槽 / 没接东西"的标签。
- **`flags_operator` 的两类加减。** `inc` / `dec` 走 `set<...>`，结果被截断在字段掩码内，
  溢出只在字段里打转；`add_at` / `sub_at` 不做任何掩码，进位/借位会直接漏到相邻字段，
  适合把 flags 当普通整数累加。`diff` 是"A 去掉 B"（`A & ~B`）。
- **`update<T, shift, F>`** 接受一个 constexpr 一元函数 `F`（如
  `[](u8 v){ return v + 1; }`），等价于把 `get<T, shift>` 的结果喂给 `F` 再 `set` 回去。
- **`exp_size<meta_object_t>` 穿透到 payload（`::type`）**：对着元对象本身体量长度没有
  意义，所以特化写在这一层，`exp_utilities` 不预知 `meta_object_t`；未初始化对象没有
  `::type` 可穿透，仍走 `exp_utilities` 原本的路径。
- **`meta_object_invoke` 的未初始化分支顺序**：OBJ2 未初始化但可无参初始化 → 先无参
  初始化再调用；只有不可无参初始化时才用非空 `Args` 初始化 OBJ2（初始化后只把产物交给
  OBJ1，不重复传参）；没有参数则返回 `meta_object_initialize<OBJ2>`，不保存 OBJ1 的
  待调用动作。
- **`make_looper_condition` 对已经是 condition 的入参原样返回**（`identity_fn`），
  同一次特化不会额外实例化任何东西。
