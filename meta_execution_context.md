# 运行时执行上下文：用 naked 函数换出真正的函数栈

> 解决的问题：`static_function_series` 已经把参数压在一块对齐缓冲里（“公共参数栈”），
> 但它只是数据布局，函数调用本身仍然是“取参 → 调用 → 存结果”的逐段推进。
> 能不能用 naked 函数换出一块真正的 CPU 栈，在里面直接套娃调用、任意点挂起？
>
> 结论：**行，而且不需要 Boost.Context；但它是平台锁定的原型，不是可移植的库能力。**

## 结论先说

| 方案 | 可行性 | 代价 |
|---|---|---|
| x86-64 SysV：naked trampoline + 手写 `swap_context`，arena 当栈 | 可行 | ABI 锁定；不能跨栈抛异常；调试器/栈回溯看不到协程栈 |
| x86-64 Win64：同上 | 可行，本仓库已跑通 | 必须保存 XMM6..15；SEH 没有 naked 帧的 unwind 信息 |
| AArch64 | 原理相同（x19–x28 / d8–d15 / fp/lr） | 本仓库只提供帧布局，不提供切换实现 |
| 库级可移植 | 不可行 | 等于重写 Boost.Context 的 ABI 与 OS 层 |
| C++20 无栈协程 | 可行但语义不同 | 只能在 `co_await` 点挂起，且默认一帧一次堆分配 |

`naked` 本身不是难点：它只是让你拿到一个没有 prologue/epilogue 的入口，
入口处的寄存器还是调用者传参时的样子。真正要处理的是 **ABI 契约**：
哪些寄存器是非易失的、新栈的初始形态怎么和恢复路径逐字节对上、入口的
`rsp % 16` 对齐、以及异常不能穿过没有 unwind 信息的帧。

## 组成

`meta_execution_context.hpp` 的核心由三部分组成，加上一个入口 trampoline：

1. **`swap_context(from, to)`** —— `naked`，函数体就是一段汇编。
   - Win64：保存 `rbp`/`rbx`/`rsi`/`rdi`/`r12..r15` 和 `xmm6..xmm15`（XMM 在
     Win64 上是非易失的，漏了就是两台协程互相踩浮点寄存器）；
   - SysV：只有 `rbp`/`rbx`/`r12..r15` 六个，没有非易失 XMM。
2. **`stack_arena`** —— Linux 为每块栈创建独立映射，并在低地址端设置保护页；
   其他平台仍从调用方提供的缓冲区按 64 字节对齐分配。栈空间由 arena 统一管理。
3. **`fiber_control` / `fiber<StackBytes, HasYieldValue>`** —— 公共运行时控制与编译期
   配置：一块栈 + 一个保存点。`resume()` 进入/恢复，`yield()` 从任意深度挂起，
   `finished()` 判断是否结束；是否保留值 yield 指针槽由模板参数决定。

新栈的固定帧由 `meta_abi_range` 给出，工作栈在低地址方向增长。汇编直接按固定帧
槽位读写，不再另造 push/pop 布局：

```
Win64（相对于 frame）
+0 resume_pc  +8 exit_pc  +16 shadow[32]  +48 FP[176]  +224 GPR[64]  +288 SP

SysV
+0 resume_pc  +8 exit_pc  +16 FP[16]  +32 GPR[48]  +80 SP
```

初次恢复时，SP 槽指向 `resume_pc`，`ret` 跳入 trampoline 后 RSP 指向 `exit_pc`，
因此 `rsp % 16 == 8`。`exit_pc` 同时提供入口返回地址占位；Win64 的 shadow space
也由布局预留。trampoline 必须不返回。

## ABI 栈区间：`meta_abi_range.hpp`

协程的实际栈区间直接使用 `meta_abi_range<N, Abi>`：`N` 是编译期栈容量，
`Abi` 按当前目标选择 Win64 或 SysV。`fiber<StackBytes>` 以类型参数指定编译期容量；
这样帧槽位、启动返回帧（包括 Win64 shadow space）与 `swap_context` 共享同一份
编译期布局，不需要在运行时重新推算偏移。

```cpp
alignas(64) std::byte storage[64 * 1024];
#if defined(_WIN64)
using stack_layout = meta_abi::meta_abi_range_win_x64<sizeof(storage)>;
#else
using stack_layout = meta_abi::meta_abi_range_sysv_x64<sizeof(storage)>;
#endif
stack_layout range{storage};
range.initial_sp();   // 首次恢复时加载到 rsp 的地址（ret 消耗 resume_pc）
range.ret_address();  // 初始恢复时 `ret` 消耗的 resume_pc 槽
range.sp();           // 换栈时保存 / 恢复的 rsp 槽
range.frame();        // 被调函数入口帧的起点（16 字节对齐）

#if defined(__linux__)
meta_execution::stack_arena arena{sizeof(storage)};
#else
meta_execution::stack_arena arena{storage, sizeof(storage)};
#endif
meta_execution::fiber<64 * 1024> worker{arena, run_pipeline};
```

各平台槽位、被 `static_assert` 钉死的数字与换栈协议见
[布局与切换协议](meta_abi_range.md)；`examples/meta_abi_range_smoke.cpp` 逐项校验
这些偏移，并在 ELF/x86-64 上真的跑一次换栈。

## 绑定入口参数

构造 `fiber` 时可以在入口函数后传入实参。此时只保存 callable 和实参，
不会调用入口。首次 `resume()` 切到 fiber 栈后，入口适配器通过普通 C++ 调用
传入 `self` 和这些实参；后续 `resume()` 从挂起点继续，不再传参。

```cpp
using worker_fiber = meta_execution::fiber<64 * 1024>;
void consume(worker_fiber& self, std::vector<int> values, int& count) {
    count = static_cast<int>(values.size());
    self.yield();
}

std::vector<int> items(512);
int count = 0;
worker_fiber worker{arena, consume, std::move(items), std::ref(count)};
worker.resume();  // count == 512
worker.resume();  // 从 yield 返回，随后结束
```

- 左值实参不会被隐式保存一份：用 `std::move(x)` 转交所有权、用 `std::ref(x)` /
  `std::cref(x)` 显式借用，或显式构造一份副本。拥有的实参在入口调用时作为右值传入。
- 借用的实参以引用传入；要避免复制，入口也应以引用接收它。被借用的对象必须活到
  最后一次使用，包括跨越 `yield()`。按值保存的指针或视图也不拥有指向的数据。
- callable 和实参使用一块独立于 ABI 栈帧的对齐存储，由 fiber 持有并在销毁时释放。
  绑定入口需要一次额外分配；原来的 `void(fiber&)` 函数指针入口不分配参数块。
  销毁尚未启动的 fiber 会析构参数块，但销毁已挂起的 fiber 不会展开协程栈。

## 显式配置的值 yield

默认的 `fiber<StackBytes>` 只支持无值 `yield()`，不会为 yield 值在 arena 中留空间。
需要传值时，显式使用 `fiber<StackBytes, true>`；它会在 `meta_abi_range` 的对齐布局
末尾保留一个指针槽。`StackBytes` 必须是 16 的倍数，因此实际 arena 分配为
`StackBytes + sizeof(void*)`，而固定帧和工作栈仍保持 `StackBytes` 字节布局。这个约束
在编译期检查，不会等到运行时才判断是否有空间。

```cpp
using value_fiber = meta_execution::fiber<64 * 1024, true>;
void run_value(value_fiber& self) {
    self.yield<int>(42);  // 必须显式写 T，参数按值传入
}

value_fiber worker{arena, run_value};
worker.resume();
if (auto const* value = worker.yielded_value<int>()) {
    // value 指向挂起 fiber 栈上的值；在下一次 resume() 前读取。
}
worker.resume();  // 恢复后 yield 参数结束生命周期，槽位被清空
```

`yield<T>(value)` 的 `T` 处于非推导上下文，不能省略；值参数在 fiber 栈上保持存活，
直到 fiber 恢复并从 `yield` 返回。消费者拿到的是只读指针，不应跨下一次
`resume()` 保存或解引用。无值 fiber 无法调用这个重载，值 fiber 仍可调用无值
`yield()`。

## 例外与边界

- **异常不穿过裸帧。** 协程里抛出的异常在 `run()` 里被就地截住，`resume()` 在
  调用者的栈上重抛；否则 unwind 会走进没有 `.pdata` 的 naked 帧，直接 UB。
- **协程栈上的对象析构由 C++ 自己保证**（正常 return / 异常都会被展开到
  `run()` 之前），但**引用协程栈的指针不能逃逸**：`fiber` 一结束，那块栈就
  交给 arena 不再使用。
- **调试与栈回溯看不到跨协程的调用链。** 每个协程是独立栈，`backtrace` 只看
  得到当前这一条。
- **只在 x86-64 上实现。** 汇编换栈路径分为 Win64 和 SysV。

## 浮点控制状态

MXCSR（整个 32 位）和 x87 控制字都在 `meta_abi_range` 的 FP 状态槽中；
Win64 的 XMM6–15 也保存在同一个 FP 槽中。`swap_context` 直接使用 ABI 帧的固定槽位：

- Win64 与 SysV 都把 MXCSR 的控制位（[6:15]）和 x87 控制字当作 callee-saved，
  换栈时必须一起换，否则两块协程会互相踩浮点环境。SysV 的 XMM 全部 caller-saved，
  不用保存。
- 状态位（MXCSR[0:5]）是 caller-saved 的粘滞标志：恢复旧标志不会触发新异常，
  所以直接存整个寄存器，不做位域拆分。
- 新协程在 `prepare_stack` 里用**创建者当前的** MXCSR / x87 CW 播种。用 0 播种是错的：
  MXCSR = 0 会打开所有异常并清掉 DAZ/FTZ，x87 CW = 0 是单精度 + 不屏蔽异常，
  首次恢复就会带着坏状态跑。
- `meta_execution_context.hpp` 的 `static_assert` 将汇编使用的槽位偏移与
  `meta_abi_range` 钉在一起；变更 ABI 帧字段布局时，编译会及早失败。

## stack_arena 与入口槽位

- `fiber<StackBytes>` 要求容量在编译期确定；帧及栈顶由 `meta_abi_range<N, Abi>`
  给出。每块栈至少按 64 字节对齐，低端保留 8 字节标记。
- Linux 使用 `stack_arena{budget_bytes}`。旧的 `stack_arena{buffer, bytes}` 仍可调用，
  但只使用容量参数，不读写传入的缓冲区。`used()` 统计布局字节和 64 字节对齐开销，
  不计入保护页或系统页对齐的额外映射空间。
- 分配不单独回收。Linux 上 `reset()` 和 arena 析构会解除全部映射；其他平台的
  `reset()` 将调用方缓冲区清零并重置游标。调用 `reset()` 前必须销毁使用该 arena
  的 fiber；arena 的寿命也必须超过其 fiber。
- `swap_context` 将 GPR、FP 状态与当前 RSP 直接读写到 `meta_abi_range` 的固定槽位，
  不再使用独立的 push/pop 栈图。新协程的 SP 槽初始化为 `initial_sp()`，第一次恢复时
  `ret` 消耗 `resume_pc` 并进入 trampoline。
- Win64 相对于 `frame()` 的启动布局是
  `[resume_pc][exit_pc][shadow 32][FP 176][GPR 64][SP]`；SysV 是
  `[resume_pc][exit_pc][FP 16][GPR 48][SP]`。trampoline 入口的 RSP 指向 `exit_pc`，
  满足 `rsp % 16 == 8`。
- `frame()+0` 的 `resume_pc` 是第一次 `ret` 的目标；`frame()+8` 的 `exit_pc` 是
  trampoline 的入口返回地址占位。Win64 的 `frame()+16..48` 是 32 字节 shadow
  space，属于 trampoline；SysV 没有 shadow space。

### Linux 栈溢出

每块可写栈的低地址端紧邻一个 `PROT_NONE` 页，页对齐填充位于栈顶一侧，不算在
`stack_low()` 到 `stack_high()` 的容量内。向下增长的栈碰到保护页时，Linux 触发
`SIGSEGV`（默认终止进程），不是可由 `resume()` 捕获的 C++ 异常。本库不安装信号
处理器，也不尝试恢复或展开溢出的 fiber。

用 GCC 16.2 和 `-fstack-clash-protection` 编译可能在 fiber 上运行的代码，
让大的栈帧逐页探测；未经探测的大步长栈调整（包括手写汇编）可能跳过保护页。
`is_at_safe_depth()` 仍可用于调用前的显式余量检查。

## 在协程体内检查栈余量

`meta_execution::current_stack_depth()` 直接采样调用处的 RSP，返回
`std::optional<std::size_t>`。深度按「分配区高地址 − RSP」计算，包含顶部 ABI 帧及
可选的 yield 值槽。没有当前 fiber，或 RSP 不在其栈范围内时，返回 `std::nullopt`。

在进入递归或其他预计需要较大栈空间的路径**之前**，可以显式传入所需的字节预算：

```cpp
if (meta_execution::is_at_safe_depth(required_bytes)) {
    run_on_stack();
} else {
    run_with_heap_workspace();
}
```

`is_at_safe_depth()` 从采样余量中扣除低端标记和 ABI red zone（SysV 为 128 字节，
Win64 为 0）；无法采样时返回 `false`。预算仍须覆盖后续调用的栈帧和调用开销。
这是当前采样点的检查，不会预知下一次调用的实际用量，也不能保护已经执行的函数 prologue。

## 和 `static_function_series` 的关系

不改 `meta_static_function_series.hpp`：把整条流水线放进协程里跑，某个 stage
调用 `yield()` 就地从流水线中间挂起，恢复后从同一个位置继续。段与段之间
就是普通函数调用，参数真在 CPU 栈上：

```cpp
auto series = meta_bind::link_static(
    [](int input) { return input + 1; },
    [](int first, int scale) { meta_execution::yield(); return first * scale; },
    [](int input) { return std::to_string(input); });

series.initialize(2, 0, 4, 0);

// fiber 的入口是普通函数指针（不捕获），流水线对象放文件作用域。
auto* job = &series;
using pipeline_fiber = meta_execution::fiber<64 * 1024>;
void run_pipeline(pipeline_fiber&) { job->execute_feed(); }

#if defined(__linux__)
meta_execution::stack_arena arena{512 * 1024};
#else
meta_execution::stack_arena arena{memory, sizeof(memory)};
#endif
pipeline_fiber worker{arena, run_pipeline};

worker.resume();   // 停在第 2 段中间
worker.resume();   // 跑完
```

## 验证

Linux 使用 GCC 16.2；下面的换栈测试也会验证子进程实际触碰保护页并收到
`SIGSEGV`，以及 `reset()` 解除映射后 arena 可以重用。

```sh
g++ -std=c++23 -Wall -Wextra -Werror -pedantic-errors -fstack-clash-protection -O2 -I. \
    examples/execution_context_smoke.cpp -o output/execution_context_smoke && \
    ./output/execution_context_smoke

g++ -std=c++23 -Wall -Wextra -pedantic-errors -O2 -I. \
    examples/meta_abi_range_smoke.cpp -o output/meta_abi_range_smoke && \
    ./output/meta_abi_range_smoke
```

本机（MinGW g++ 16.2 / clang++ llvm-mingw）实测输出：

```
arena: 524352 bytes
fiber a sp=...8fb50  in [...7fbc0, ...8fbc0)
fiber b sp=...9fb50  in [...8fbc0, ...9fbc0)
nested: local 7 -> 7, simd 3.5 -> 3.5
fiber a after resume sp=...8fb50 (still in its own stack)
series: 3, 12, "12"
ping: 1000 yields, 1000 resumes
fiber exception rethrown on the caller stack
value yield: address stayed live while suspended
arena used total: 524296 of 524352
execution_context_smoke: ok
```

`clang++` 编同一个例子时需要额外加 `-Wno-unused-lambda-capture`：`-Werror` 下
`meta_static_function_series.hpp` 里原有的 `[this]` 捕获会触发该诊断（与本次改动无关，
任何用 `link_static` 的例子在 clang 上都会遇到）。

这四行分别证明：两块协程栈互不重叠且都落在 arena 里；嵌套调用在第三层挂起后
局部变量与 `__m128d` 原样还在；编译期流水线能从中间挂起再续；1000 次往返与
协程内异常的路径都稳定。
