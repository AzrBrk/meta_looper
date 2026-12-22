# meta_looper 开发约定

## 先建立心智模型：这是编译期抽象机，不是经典 TMP 套路

本库故意不走“把状态塞进模板形参、到处收集类型列表再展开”的经典 TMP 路线。先按下面
这台机器理解问题，再读硬性规则；否则很容易把 receiver 已经给出的信息再造一遍。

- **`L` / `U` flags 是窗口函数可见控制状态的唯一载体。** 轮次、窗口、门位、预算这些会变
  的东西只在 flags 位域里；looper 内部另有第三状态字 `X`（窗口函数不可见，规则 2）。
  模板形参只带类型或一次性的编译期外形。
- **receiver 是带静态类型的游标，窗口函数收得到完整 `Obj`。** 正常走到 W3（`post_rec`）
  时，`Obj` 已经是本轮接收后的 receiver，其 payload 用 `meta_produce_t<Obj>` 取出。
  以 `meta_aligned_iterator` 为例：

  ```cpp
  using cell = meta_produce_t<Obj>;        // seek_to<Start, T, Alignment>
  using field_type = typename cell::type;  // 当前字段 T
  constexpr auto offset = cell::value;     // 对齐后的起始偏移
  constexpr auto next = cell::advance_t::value;  // 下一游标
  ```

  类型、偏移、下一游标都在 receiver 的 payload 里，不需要另外收表或再跑一遍布局；
  `args...` 只负责提供值，不要拿 `pos → args_at<pos>` 反推一个已经携带的类型。
  用 `meta_produce_t` 取 payload，不要手拆 `Obj::type` 再调用（规则 5）。
- **generator / stream 负责推进状态和按协议路由。** 不要假设元对象里有列表，也不要为了
  拿一个最终状态先把中间结果收集成 `exp_list` 再 `back`；只有整包列表本身就是下游
  输入、或收集本来就是某个元对象的职责时才收集（规则 5、8）。
- **元对象种类不等于槽位角色。** `meta_object` 和 `meta_ret_object` 都是元对象；
  后者额外提供 `ret` 产出映射。`meta_object` 可以作为 generator 产出，`meta_ret_object`
  也可以作为 receiver。双槽模型先推进 generator 槽，再通过 `meta_object_invoke`
  将其产物交给 receiver 槽；这是调度顺序，不是对对象种类的限制。调用与产出投影规则
  见 `meta_objects.md` 和 `meta_object_invoke`。
- **`window_memory_state<N>` / `u64 memory[N]` 是数据面存储。** 它只存数据，不存门位或
  控制状态；窗口函数只收到当前选中段的 `Memory`，换段用 `EXT.MEM.SEL`（规则 2）。
  字节里没有运行时类型标签不等于机器没有类型：类型在 receiver 的 payload 和状态的
  类型里，就像编译后的程序不在 RAM 里放类型标签。`Memory` 加带类型的 receiver 游标
  合起来才是当前左值。

把经典 TMP 的直觉换成这里的对应物：

| 经典 TMP 直觉 | 本库里应先想到的 |
| --- | --- |
| 需要信息就再做一轮类型递归，或先收成 `exp_list` 再 `back` | 先读当前 `Obj` 的 payload 和 `L`/`U`；流处理期间当前状态已经在那里 |
| 轮次由类型层展开，所以业务逻辑也写进类型层 | 轮次由类型实例化展开，业务用普通语句写在窗口函数或 `for_each` 回调体里（规则 8） |
| 布局自己算：手写 offset 数组/递归，再按 `pos` 查表 | 用 `meta_aligned_iterator` 等现成 receiver；类型和偏移从 payload 来，不再另造一份 |
| 对齐就是 `max(align, alignof(T))` | 先读定义：`meta_aligned_iterator<A>` 的 `A == 0` 才按 `alignof(T)`，非零 `A` 是固定槽边界（1 = packed），不是下界 |
| 状态用 `size_t`/`bool` 模板形参或 `constexpr struct` 带 | 窗口可见控制状态进 `L`/`U` 位域，内部寄存器状态进 `X`，数据进 memory，类型信息走 receiver/元对象（规则 2） |

### 动手前的硬检查

1. **先读状态，再造类型层。** 写 `if constexpr (W == ...)`、`pos`、`args_at<...>` 或
   用 `exp_list` 之前，先问：`Obj` 的 payload、`L`/`U` 位域、`stream.to_t`/`from_t`
   是不是已经给出了答案？按窗口阶段分支是窗口函数的本职；把已经携带的字段类型/偏移
   再编码成查表或模式匹配则不是。
2. **不要为了拿最终状态绕一圈再 `back`。** 例如 `seek_to` 已经带着 `value` 和
   `advance_t`；最后一次的 `advance_t::value` 就是总大小。为它搭一条
   `meta_pipe → ostream → 收集 → back`，再把同一套布局在真实循环里跑一遍，是重复造轮子。
3. **`memory` 的容量是进入循环前就定下的外形。** `Fn::memory[N]` 的 `N`（1..32）、
   `memory_count` 不能依赖本轮 W3 才知道的结果。需要总大小时，要么用受控的固定容量
   并校验，要么单独做一次纯类型层面的布局推导；不能借此在窗口函数里再跑一遍收集流水线。
4. **验证覆盖边界，而不只是 happy path。** 用户/文档给出的输入就是验收用例：例如布局
   示例里的 `<2, 10, 'k', 20>` 必须编过并跑通，只验证 `<4>` 和 `<8>` 不能宣布通过。
   改 `meta_aligned_iterator` 用法时，至少覆盖 `A == 0`（按各字段 `alignof(T)`）以及
   `A` 小于、等于、大于各字段 `alignof(T)` 的情况，并检查最后一个字段是否跨段；若跨段
   不在支持范围，必须显式报错，不能把 `A` 偷换成 `max(A, alignof(T))`。
5. **判断某能力是否存在，以定义和编译器的真实实例化类型为准。** 例如
   `meta_aligned_iterator` 的产物是不是带类型，去看 `seek_to` 的定义和报错里展开的
   `Obj`，不要凭“底层只是 `u64` 数组”的印象下结论。

## 硬性规则（优先级最高）

1. **禁止 `std::tuple` 及其组件**（`tuple_cat` / `make_tuple` / `std::apply` / 用 tuple 当
   类型列表等）。tuple 本质是值容器，`std::tuple<void>` 在不同编译器上可能直接炸编译；
   新代码、新测试、新示例、新文档代码片段都不要引入。仓库里已有的 benchmark 对照属于
   历史遗留，不得扩散，改到它时优先删除或替换。
   **例外**：为了兼容 `std::get` / tuple-like 语法（结构化绑定、
   `std::tuple_size` / `std::tuple_element` 的适配）可以使用 tuple-like 声明/特化；
   但不得用 tuple 作为存储或类型列表。
   **异构结构的正确做法**：需要异构结构时，用 `type_safe_aligned_range`，或至少用
   `meta_aligned_iterator` / `meta_wire_iterator` 生成的内存布局，替代 `std::tuple` /
   `std::variant`；仅在 benchmark 等必须对比的情形除外（对比代码不得扩散到正式代码）。
2. **修改底层元编程组件前必须先取得明确同意**：`meta_states_looper.hpp`、`meta_pipe`、
   `meta_ios` / `meta_states` / `meta_objects` / `meta_stream` / `meta_utilities` /
   `type_safe_aligned*` 等基础件，先说明原因、影响和替代方案，得到同意后再动。改动优先用
   位运算 / 常量掩码 / `if constexpr`，避免增加模板实例化。

   **状态只准进主 flags，严禁散成一堆模板实参**（`meta_states_looper` / `meta_pipe` 等
   基础组件）。数值 / 布尔**状态**——轮次、剩余预算、当前 phase、计时器计数、方向、
   是否跨 chunk、是否已发射 / 已送达——必须有唯一的家：looper word 的位域
   （`meta_core64::lw`）、user word 的 `USER` 状态块（`uw::with_user` / `user_v`），
   或内部控制字 `X`（见下）；读写走位运算 / 常量掩码。
   - **严禁**出现“主 flags 里只有几位状态，外面却拖着一大堆 `std::size_t` / `bool` /
     `u8` 模板参数”的形态。那是把同一个状态机拆成两套：跨窗口 / 跨 chunk / 跨层的
     传递必然漏同步，类模板名按状态组合膨胀，实例化量随状态位数 2^n 翻倍——正是本条
     要防的编译时间爆炸。
   - 模板参数只允许携带**类型**（Receiver / Generator / Fn / Driver / 类型列表），或
     一次性的编译期外形（`exactly_at<I>` 的阈值、`index_sequence_istream<N>` 的 N、
     `meta_aligned_iterator<Align>` 的对齐值）；**不得**用它保存“跑到第几轮 / 还剩几轮 /
     是否已经 X”这类会变的状态。
   - 正确形态是“编译期参数只做种子，运行期读 flags”：`flags_driver_mso<Budget>` 把
     `Budget` 写进 `remaining` 位（`driver_control::remaining_shift`），之后每轮只看
     `remaining` / `phase` 两个 `u8` 字段；不要写成
     `flags_chunk<Driver, State, RemainingRounds, Emitted, ...>`。
   - 需要判断状态时用 `if constexpr` 读 `State::L` / `State::U` 的 `static constexpr`
     位域值（`lw::pos_v` / `lw::gates_v` / `uw::user_v` …），不要从外面再塞一份。
   - **区分“投影”和“状态”**：`window_exchange<Enter, Negotiate, Window, Seed, ...>`、
     `step::enter2` 这类每轮从 `L` 现算的编译期常量是投影，允许——否则 `if constexpr`
     无从下手。判定标准是**谁是真源**：删掉这个模板实参后能不能只凭 flags 重新算出来？
     能重算的是投影，必须从 flags 算、不得从外面塞；算不出来的才是状态，而状态必须进
     flags（先扩 flags 位域，再动别处）。
   - 引擎内部的编译期**探测**参数（`observes_fn<AcrossChunks>`、`observes_within_fn<N>`
     的 `N`）只是“当场问一个问题”，不是持久状态：可以保留，但不得跨轮往下带，也不得
     每加一个状态就再添一个 `bool` 模板形参。
   - **严禁用 `constexpr` 结构体绕过上面这条。** flags 必须是**单个 `u64` 整型位图**，
     不能是 `constexpr` 结构体（聚合、位域 `struct`、`std::array<u8, N>`、
     `std::pair`、自定义 `struct` 一律不行），也不能以结构体 NTTP 的形式跨层传递。
     理由：结构体只是把同样的“一堆字段”换个包装——模板名照样按字段组合膨胀，
     `if constexpr` 取值仍要逐成员穿透，位运算 / 常量掩码统一读写的好处全部丢掉，
     而且结构体 NTTP 的跨编译器一致性和编译开销都更糟。多字段就是**扩 `u64` 位域**，
     按 `meta_core64::lw` / `uw` 的样式给每段写 `*_shift` / `*_mask` / `*_v` /
     `with_*` 访问器；真的超过 64 位，说明状态设计该分层（拆成 looper word +
     user word + 内部控制字，像现在的 `L` / `U` / `X` 模型），而不是塞进结构体。
     允许的载体只有一个 `u64` 值本身，以及协议里包着这个值的 `flags_operator<u64>` /
     `meta_states_object<u64, Fn>`——它们不是一个字段集合，仍然只有一份位图。
   - **窗口扩展内存是受控的数据面例外**：窗口函数可声明
     `u64 memory[N]`（静态 `constexpr` 或默认可构造成员，N 为 1..32），由
     `meta_states_looper` 读取它作为初值并加载为
     `window_memory_state<N>`（`segment_bank<N>` + 当前选中段号），随 `L` / `U`
     一起跨窗口、跨轮、跨 chunk 传递。它只承载数据，不得存放门位或控制状态；
     控制走 `L` / `U` / 内部 `X`（`X` 不对窗口函数开放）。整张 bank 不进入 `value` 参数：`value` 和
     `memory_value` 只接收当前选中段的 `u64`，换段必须通过 `EXT.MEM.SEL` 指令。
   - **第三个内部控制字 `X`**：除 `L` / `U` 外，looper 状态还携带一个仅供引擎和
     ISA 指令使用的 `u64 X`。它按 `r0..r7`（8 位）或 `R0..R3`（16 位，按 H/L
     字节）寄存器视图使用，当前承载 `LDIW` / `MOVSB` 的指针对、计数和方向，
     剩余寄存器/位留给后续内部控制。`X` 随 `L` / `U` / Memory 一起跨窗口、跨轮、
     跨 chunk，**不进入任何 window Fn 的 `value` 参数，也不允许窗口函数直接
     读写**；窗口函数只能通过指令影响它。窗口内存仍然只承载数据。
3. **禁止 `std::conditional_t` 这类“两个分支都要实例化”的类型选择**：未选中的分支一旦
   本身不合法，编译就会炸。用 `select_if_t`（惰性 thunk）、`if constexpr` 或偏特化。
4. **修改前先读 `meta_states_looper.md` 的使用说明**；发现文档和实际行为不符，先改文档；
   改了行为，同步更新文档，不要留旧说法。
5. **元对象（`meta_objects.hpp`）是模板递归的抽象，不是类型列表。** 开发前先读
   `meta_objects.md`。元对象之间互相调用必须用 `meta_object_invoke`（条件调用用
   `invoke_object_if`），元对象调用非元对象类型用 `meta_invoke`（返回更新后的元对象），状态迁移用 `meta_transfer_object`，只读产出用 `meta_produce_t`；
   **禁止把整个对象拆开**（手取 `::type` / `::ret` / `::flags` / `::function` 再调用，
   或对元对象本身做 `exp_size` / 遍历 / 拼接）。MSO 作观察者收到整个对象，需 flags 时
   显式读 `Object::flags`。
   **禁止为 `meta_pipe` 提出或实现“先收集成列表，再传给下游”的方案**，也不得把它当作
   排查或解决调度问题的绕行办法。只有元对象自身明确负责收集并产出列表时，才可以通过正常
   的元对象协议把该产物传给下游。`meta_pipe` 和 looper 永远不得假设元对象内部持有列表，
   也不得根据列表形状、长度或元素决定如何调度元对象。
   元对象可当元函数用，但必须 `meta_invoke` 整个对象，流也是（如
   `meta_invoke<meta_jostream<listA>, listB>::type`）；**严格禁止**使用
   `xxx_stream_details::xxx_f` 等流底层算法。
   **唯一特例是 looper 本体**（`meta_states_looper.hpp`）：按第 2 条，开发 looper 必须优先用
   位运算 / 常量掩码代替模板特化，否则状态机编译时间爆炸，因此内部可直接读写 MSO 的
   flags；其它代码不得借此拆对象。
6. **这是一个完整的 TMP 框架，禁止当场造轮子。** 类型列表拼接、筛选、删除等算法库里都有，
   请先学习 `meta_looper` / `meta_states_looper` / `meta_pipe` 的正确用法再写。简单算法
   走现成原语：类型选择用 `exp_select` / `exp_select_from` / `exp_list_select`；
   `pop_front` / `pop_back` / `front` / `back` 先用 `to_exp_list_t` 转成 `exp_list` 再用；
   对类型列表应用简单一元元函数，转成 `exp_list` 后用 `exp_list::for_each`。TMP 所需的
   算法都应能用本库写出来；**确实写不出来，请让作者来写**，不要自己另造一套。
7. **凡调用带有 `apply` 的元函数，必须走 `meta_invoke`**，不得直接调用其 `apply`；
   **多重折叠一元元函数必须使用 `meta_fold`**，不要手写嵌套调用或递归折叠。
   `meta_jostream` 的底层实现除外。
8. **`for_each` / `for_each_forward` / `for_each_void` 是运行期逻辑的默认入口：轮次在
   编译期展开，每一轮回调体是普通运行期代码；一个回调就是一个完整的业务单元。**
   lambda 是装逻辑的地方，不是"每轮打一个钩子、真正的事在外面做"。校验、转换、分支、
   写缓冲、错误处理、状态更新，都放在同一个回调里一次做完，不要散到类型层、helper
   或循环外面。
   looper 的一轮就是一层类型（`flags_driver` / `flags_chunk` 的
   `if constexpr` 分支），`observe_` / `consume_` 都是 `static constexpr`，所以轮次在
   编译期确定：跳过的轮次既不实例化回调，也不产生运行期动作。**但轮次在编译期展开，
   不等于逻辑要进类型系统**：
   - 能在某一轮回调里用普通语句完成的事（读写缓冲 / 校验 / 累加 / 调用用户函数 /
     改外部状态），一律写在回调体里；本轮槽位号用 `stream.index()`（consteval），
     本轮类型用 `stream.to_t` / `stream.from_t`。`for_each_forward` 每轮消耗一个实参、
     `for_each` 每轮拿到整包实参、`for_each_void` 要求回调返回 `void`——数据从实参
     进来，不要绕道类型列表。
   - **不要**先用 `for_each` / `collect` 把每轮结果收成 `exp_list`，再在回调之外用
     `[]<class... Ts>(exp_list<Ts...>)`、`std::apply` 或折叠语句一次性展开。只有
     "整包类型列表本身就是下游要的输入"时才收集（见本条第 3 点的 ostream 情形与
     `all_to<receiver>::run<ostream>` 的用法）；否则收集就是绕路。
   - **不要**为了逐槽处理去生成 `std::index_sequence` 再 `(f<I>(), ...)` 折叠，
     下标遍历是 `for_each` 的职责（见下条）。
   - **判据（动手前先问一遍）**：这批数据如果已经是一串运行期实参，回调里能不能用
     普通语句做完？能，就别碰类型层。反过来：删掉类型层的展开、只留回调体后逻辑
     仍然完整，那段展开就是多余的。
     还有一条同样重要：**把光标放进这个 lambda，能不能只读它就讲清这段业务？**
     要跳到另一个 lambda、一个 helper、或循环之后的统一处理才说得清，就是散开了。
   - **它不是运行期循环，也没有运行期开销。** `for_each_void` 内部就是
     `next::for_each_void(...)` 的逐层展开，每一轮一层类型；回调体里的语句才是运行期
     代码。同一任务（32 槽）实测：`run::for_each_void` 与手写 `index_sequence` 展开
     生成的机器码逐字节相同（text 120 B / 20 条指令 / 同样的向量化），编译耗时也相同
     （约 0.65 s）；"先 collect 成列表再展开"同样是 0.65 s。所以**不要**以"编译期展开
     更快"或"运行期循环太慢"为由绕开它——绕开既省不下运行期指令，也省不下编译时间，
     只是把逻辑搬进了类型层。它比替代写法更短、更可读，这才是选它的理由。
   - **慢就改实现，不要绕开接口。** 如果 `for_each` 系列的编译开销真的成了瓶颈，
     按规则 2 提方案去减少实例化（合并步骤、压 u64 状态、去掉多余的探测参数），
     而不是在调用处换成类型列表 + 展开。绕开只是把同一份成本换个地方付，
     还让逻辑失去可读性、让后续维护者看不出原来想干什么。
   - 遍历参数包、`type_safe_aligned_range`、`meta_aligned_iterator` / `meta_wire_iterator`
     造出来的内存布局，以及任何需要编译期下标的容器，用
     `meta_states::run<Condition, Receiver, Generator>::for_each` / `for_each_forward`
     写（配 `meta_istream_list<...>` / `meta_aligned_iterator<...>` /
     `index_sequence_istream<N>`）；本轮段号/槽位号用 `stream.index()` 取，本轮类型用
     `stream.to_t` / `stream.from_t` 取，不要自己再拼一套 `slot<I>`。
   - **严禁私自用 `std::index_sequence` / `std::make_index_sequence` /
     `std::index_sequence_for`（及 `std::integer_sequence`）遍历参数列表、TSAR 布局或
     其它需要编译期下标的容器。** 下标遍历是 `for_each` 已覆盖的职责，把下标钉进类型还会
     让模板名膨胀（类模板名里出现 `index_sequence<0,1,2,...>` 属于违规）。确实需要一份
     “下标类型列表”时用原语生成，例如
     `run<..., meta_jostream<exp_list<>>, index_sequence_istream<N>>::type::to_t`。
   - 回调能看到什么由门位决定：`for_each_forward` 一轮消耗一个实参（是否消耗由该轮的
     `G_CONSUME` 决定，关掉则同一实参传给下一轮），`for_each` 每轮拿完整实参包。需要
     “一次摊开整包”时，让接收器（ostream）把每轮产物收成 `exp_list`，再对那份列表做一次
     variadic 展开（例：`meta_ios::meta_pipe<istream>::all_to<receiver>::run<ostream>`）。
   参考写法：`examples/for_each_idiom_smoke.cpp`（三种入口各一段）、
   `examples/header_scan_business_smoke.cpp`（一个回调里做完校验、端序转换、写缓冲、
   累加与计数，外层不收集也不展开）。

9. **模板参数优先用 concept 约束，不要写裸 `class` / `typename`；元对象协议里的 `Fn`
   必须是 `meta_function_t`；接收元对象的模板参数必须是 `meta_object_t` 或其子集
   concept。** 约束写在声明处（`template <meta_function_t Fn, class...
   Args>`、`template <meta_object_t OBJ>`），让重载与偏特化在约束阶段就把不合法候选排除掉，
   而不是进到类体/函数体再 `static_assert` 炸硬错误，也不要靠注释约定。
   - 元对象（`meta_objects.hpp`）收到的 `Fn` / initializer / 回调一律要求 `meta_function_t`
     （即类类型且提供可绑定的 `template apply`，见 `meta_invoke_protocols.hpp`）；需要初始化
     的还要满足 `object_initializer` / `ret_object_initializer`（`has_initializer` +
     `is_meta_function_v`，后者就是 `meta_function_t` 的变量模板形式），流控制对象另按
     `meta_states_object_t` / `pure_meta_object_t`。元对象自身也满足 `meta_function_t`，
     所以 `Fn` 位直接传整个元对象是允许的（但仍须 `meta_invoke` 整个对象，见规则 5）。
   - **模板参数就是用来接元对象时，必须用 `meta_object_t` 或它的子集 concept 约束**：
     `pure_meta_object_t`（无 flags / ret / timer 的纯对象）、`meta_ret_object_t`（带 `ret`）、
     `meta_timer_object_t`（带 `timer`）、`meta_states_object_t`（带 `flags`，即 MSO）。
     按实际能力选**最窄**的那个：只接受 MSO 就直接写 `meta_states_object_t`，别再写
     `meta_object_t` + 体内判断；只接受纯对象写 `pure_meta_object_t`。这样不合规的对象在
     约束阶段就被排除，而不是进到 `meta_invoke` / `meta_object_invoke` 里变成歧义或硬错误。
     注意 `pure_meta_object_t` 是“排除 flags / ret / timer 之后的补集”，不是“任意元对象”的
     宽松写法；要接受任意元对象时写 `meta_object_t`。偏特化里的对象参数同样适用
     （如 `template <pure_meta_object_t From_T, meta_object_t To_T>`）。
   - **值面（value plane）用 `window_fn_t`，绝不能用 `meta_function_t`**：值面 Fn 是
     `template <u8 Window, u64 L, u64 U, class Obj> static constexpr u64 value`
     （`meta_core64::window_fn_t`，见 `meta_core64.hpp`）。64 位引擎的 `communicate` /
     `stream_cond64` / 各 stream 条件走的是这条协议，**它们不是元对象**：值面条件一律用
     `meta_loop64::window_condition<Seed, Fn>`（满足 `window_condition_t`，只有 `seed` +
     `function`，没有 `apply` / `meta_set`），**禁止**再用 `meta_states_object` 承载值面 Fn。
     MSO 的 `Fn` 已被约束为 `meta_function_t`；值面 Fn 现在连 `meta_states_object<Flags, Fn>`
     都构造不出来（别名替换阶段软失败），所以“半 MSO”不会再出现。`meta_states_looper` /
     `meta_states::run` 只接受 `window_condition_t`，接线用 `meta_ios::stream_states_co` /
     `meta_ios::node_con` 这类现成别名。
   - 窗口函数另有可选的内存协议：`window_memory_fn_t` 为
     `value<u8 Window, u64 L, u64 U, class Obj, u64 Memory>` 的形式，第 5 个参数是当前
     选中段的 `u64`；`window_callable_t` 接受四参或五参任一，`window_fn_t` 仍只表示四参。
     有窗口内存（`window_memory_state<N>`，N>0）时必须用 `window_memory_fn_t`，无内存时
     必须用 `window_fn_t`。EXT.MEM 的写值由 `Fn::memory_value<W,L,U,Obj,Memory>` 提供。
     包装器用 `memory_source` 暴露内层 Fn，以便入口追溯 `Fn::memory`；不支持该协议的
     包装器/管道入口会被状态协议拒绝。
   - 内部第三状态字 `X` 不改变上述窗口函数协议；它不出现在任何 `value` /
     `memory_value` 签名里。双字 `LDIW` 的第二个字通过 ACK bit 15 的内部
     payload 标记向 Fn 请求（`isa::ack_payload`）；只有发出 `LDIW` 的 Fn 需要在
     `value` 里识别该标记并返回第二个字，既有 Fn 不受影响。
   - 以下位置**无法**用 concept 表达，必须在声明处写注释说明，不得当成漏约束：
     `meta_core64::communicate` 的 `Obj` 在本层只透传给 Fn、从不检查（core64 不依赖
     `meta_objects`），真实对象由 `meta_loop64` / `meta_states_looper` 绑定时约束；
     允许 `void` 占位的参数（如 `looper_core/meta_ufco.hpp` 的 `Obj = void`）不约束，
     占位不是元对象；
     `meta_stream` 里 `Con = void` / `Branch = void` 这类由内部 `select_if_t` 兜底的占位参数
     同理。
   - **不符合 `meta_function_t` 的实参一律不允许进入元对象协议**：函数指针、非类类型、带
     重载/有歧义 `apply` 的类型都会让 `meta_object_invoke` / `invoke_object_if` /
     `meta_invoke` / `initialize` 走到错误分支或产生协议歧义。模板模板参数要先包成
     `meta_quote::unary` / `binary` / `bind_binary`（或自写一个带 `apply` 的元函数）再传。
   - 新增 binder / series / looper 回调、`detail` 工具时，同样先加 concept 卡参数，再在体内
     直接使用；能复用 `meta_function_t`、`meta_object_t`、`meta_states_object_t`、
     `pure_meta_object_t`、`meta_ret_object_t`、`meta_timer_object_t`、`flags_operator_type`、
     `no_arguments`、`this_ref` 等现成 concept 就不要自造 `is_xxx_v` + `static_assert` 组合。

10. **`for_each` / `for_each_forward` 的可见性只由门位决定，引擎短路不得改语义。**
    回调是否执行由结束窗口的 `OBS` + `CONT` 决定；`for_each_forward` 是否消耗一个
    实参由负责接收的窗口的 `CONSUME` 决定。`G_FINISH` 截断、`f_delay_gates` 的 `communicate = 0`
    不握手短路、chunk 边界、`G_INITIALIZE` 等引擎行为**只允许省实例化**，不得顺带关掉
    回调或改掉实参消耗；`NOP` 默认全集、`GATES` / `GATES_ARM` / `DELAY_GATES` 的
    rebuild 也只是照抄用户字节，不得私自清掉这三位。
    - `OBS` 取**结束本轮的窗口**（通常是窗口④ `post_rec`）的有效门位，提前截断时取
      截断窗口。`CONSUME` 仍取窗口③（`pre_rec`），没执行到窗口③才取结束窗口。
      不握手的窗口在两种判定里都使用预置指令结算出的有效门位。
    - 允许改变这三位的只有：用户自己的指令字节；用户装的压制计时器
      （`set_suppression_timer<Bit>` 的 `Bit` 正是这三位之一，`apply` 清掉目标位）；
      用户更早窗口清 `CONT` 后被 latch 的 halt（`stop_mask`）。
    - `f_delay_gates` 的 `keep = 1` 字节就是"固化门位"：它覆盖的后续窗口
      （`communicate = 0` 不握手、`communicate = 1` 作为握手种子）连 `OBS` / `CONT` /
      `CONSUME` 都按这个字节算；短路只省握手，不得把这三位复位成默认值。
    - 因为 `for_each` / `for_each_forward` 是桥接**运行期回调**的接口，这三位就是
      "运行回调时的语义"；破坏它会让 FINISH/延迟预置变成"静默丢回调"，用户看不出来。
      改这块前先读 `meta_states_looper.md` §9 / §12，改完跑 `test/finish_fwd_test.cpp`、
      `test/delay_gates_test.cpp`、`test/meta_states_timer_test.cpp`。

## 先找框架原语，再写新代码

这个仓库的底层是一套完整的元编程库。新增 binder / series / 流式组合之前，先确认现有原语
能不能直接表达；能复用就不要在 `detail` 里另造一套类型递归、列表拼接或小 executor。

### 类型列表

- `exp_list<T...>`：列表本体；`exp_list<T...>::to<TL>` 直接转成 `TL<T...>`（例如
  `exp_list<Binders...>::to<function_series>`）。
- `exp_select<I, TL>` / `exp_select_from`、`take`、`exp_size`、`length_*`、`value_is`：
  取元素、截断、长度、判断，不要手写 `select_type` 递归。
- looper 回调的第一个参数是 pack：`pack::to_t` 就是当前轮累积出来的类型列表；需要
  “流结束后得到一个列表类型”时优先用它，而不是自己 fold/concat。

### looper / 流

- `meta_states::run<Condition, Receiver, Generator>::for_each` /
  `for_each_forward`：标准执行入口；回调返回值、`skip_t` / `yield_t` / `stop_t`、
  额外参数都由它处理。**轮次在编译期展开，回调体是运行期代码**（见硬性规则 8）：
  业务逻辑写在回调里，数据走额外实参，段号与槽位号用 `stream.index()` 取；
  不要先把结果收成类型列表再在回调外展开，也不要用 `std::index_sequence` 自己展开下标。
- `meta_ios::stream_states_co<Fn>`：流控制条件；只需要 `Fn` 处理用户门位/自定义条件，
  初始化、结束、计时器不要重写。
- `meta_iostream::meta_jostream<exp_list<>>`：按类型收集并摊平类型列表。
- `meta_iostream::meta_istream<TL>` / `index_sequence_istream<N>` /
  `meta_repeat_istream<T>`：有界/索引/重复 generator。恰好 N 轮用
  `index_sequence_istream<N>`，不要再写“repeat + 位置到 N 关 G_CONTINUE”的条件。
- `meta_pipe` / `aligned_offset_stream` / `seek_to` / `type_safe_aligned_range`：
  对齐布局和偏移表。

### 调用与调度

- `meta_invoke` / `invoke_if`、`meta_objects::flags_operator`、`select_if_t`、
  `always_fn`、`identity_fn` 等已有协议；不要另写一套 invoke/条件选择。
- `function_binder` / `function_series` 只做 binder 语义和连续缓冲管理；类型计算、
  流控制、遍历尽量交给上面的原语。

## 判定“造轮子”的自检

1. 这个类型/函数是否已经在 `meta_utilities.hpp`、`meta_iostream.hpp`、
   `meta_states*.hpp`、`type_safe_aligned*.hpp` 里出现过？
2. 是否只是“遍历类型列表 + 选择/拼接 + 在最后一轮回调”？
   如果是，优先用 `exp_list`、`pack::to_t`、`stream_states_co`、`meta_jostream`。
3. 新增 `detail` 工具时，注释说明为什么现有原语不能表达；不要为了少写一层
   `typename` 就复制一套递归。
4. 我是不是在写 `std::index_sequence` / `std::make_index_sequence` /
   `std::index_sequence_for`？→ 按下标遍历是 `for_each` / `for_each_forward` 的职责
   （规则 8），换成它们，段号/槽位号用 `stream.index()` 取。
5. 我是不是又在给 `flags_chunk` / `step` / 驱动加 `std::size_t` / `bool` 模板形参？
   → 先问“删掉它能不能从 `L` / `U` 重新算出来”：能就是投影，别传；不能就是状态，
   进 flags 位域（规则 2）。
6. 我是不是在给状态起一个 `constexpr` 结构体（或结构体 NTTP）？→ 不行，flags 就是
   `u64`；扩位域 + 写 `*_shift` / `*_v` / `with_*` 访问器（规则 2）。

## 验证

- GCC/Clang：`-std=c++23 -Wall -Wextra -pedantic-errors`。
- 示例：`examples/function_binder_smoke.cpp`、`examples/function_series_smoke.cpp`、
  `examples/window_series_smoke.cpp`、`examples/winapi_ui_smoke.cpp`、
  `examples/meta_abi_range_smoke.cpp`、`examples/abi_switch_smoke.cpp`、`examples/execution_context_smoke.cpp`、
  `examples/type_name_smoke.cpp`、`examples/pipe_smoke.cpp`、
  `examples/fiber_socket_smoke.cpp`（Linux epoll，构建带 `-pthread`，并链接目标对应的
  `assemble/meta_execution_context_*.s`；reactor 头文件为 `fiber_socket.hpp`；其它平台
  编译为提示桩）。
  `examples/abi_switch_smoke.cpp` 只在 Windows x64 上能编，且要一起链接
  `assemble/abi_switch_win64.s`（换栈器）与 `assemble/abi_switch_probe_win64.s`（测试探针）。
  `examples/execution_context_smoke.cpp` 的换栈实现在 `assemble/`：Linux/Android 构建
  要一起编译 `assemble/meta_execution_context_sysv_x64.s`（x86-64）或
  `assemble/meta_execution_context_aapcs64.s`（AArch64）；Win64 用
  `assemble/meta_execution_context_win64.s`（GNU as）或 `.asm`（MASM）。头文件不再
  使用 naked 函数。
  VS 2026 的 cl 14.52 / 14.53 已实测能编本库（`/std:c++latest` + `/utf-8`，Debug 与
  Release 都跑通；clang-cl 需 clang ≥ 22）；若换成旧修订再撞 `C7752` 深实例化，先查
  框架里是否又出现会被提前求值的 `static constexpr` 成员，不要靠加大 `/templateDepth`。
- 性能：`bench/function_binder_bench.cpp`（`-O2 -falign-functions=64
  -falign-loops=32`）；不要用微基准的偶然常数折叠当结论。
