# 运行时执行上下文：手写换栈，切到真正的函数栈

> 解决的问题：`static_function_series` 已经把参数压在一块对齐缓冲里（“公共参数栈”），
> 但它只是数据布局，函数调用本身仍然是“取参 → 调用 → 存结果”的逐段推进。
> 能不能用一段手写汇编换出一块真正的 CPU 栈，在里面直接套娃调用、任意点挂起？
>
> 结论：**行，而且不需要 Boost.Context；但它是平台锁定的原型，不是可移植的库能力。**

## 结论先说

| 方案 | 可行性 | 代价 |
|---|---|---|
| x86-64 SysV：手写 `swap_context` + 普通 C++ trampoline，arena 当栈 | 可行 | ABI 锁定；不能跨栈抛异常；调试器/栈回溯看不到协程栈 |
| x86-64 Win64：同上 | 可行，本仓库已跑通 | 必须保存 XMM6..15；SEH 没有换栈帧的 unwind 信息，协程栈上的 `throw` 依赖 TEB 栈界限同步（见「Win64 的 TEB 栈界限」），且分发器要在这块栈上用掉 8–18 KiB —— 栈小于 24 KiB 时抛异常可能直接崩，见「栈大小与异常」 |
| AArch64 | 可行，本仓库已跑通（GCC/Clang） | 保存 x19–x29 / d8–d15 / FPCR / FPSR；x18 是平台寄存器，不跨协程覆盖；入口 SP 16 字节对齐；切换器在 `assemble/meta_execution_context_aapcs64.s`（GNU as），和 x86-64/Win64 一样链接一个汇编文件 |
| 库级可移植 | 不可行 | 等于重写 Boost.Context 的 ABI 与 OS 层 |
| C++20 无栈协程 | 可行但语义不同 | 只能在 `co_await` 点挂起，且默认一帧一次堆分配 |

`naked` 本身不是难点：它只是让你拿到一个没有 prologue/epilogue 的入口，
入口处的寄存器还是调用者传参时的样子。**但 `__attribute__((naked))` 不可靠**：
GCC 只在部分目标/版本上真正支持它（AArch64 后端会告警并照常生成 prologue），
一旦生成序言，入口就不再是“寄存器原样”的契约。所以本仓库不用 naked 函数：
所有换栈实现都是 `assemble/` 里的手写汇编，由构建按目标链接一份。真正要处理的
是 **ABI 契约**：哪些寄存器是非易失的、新栈的初始形态怎么和恢复路径逐字节对上、
入口的 `rsp % 16` 对齐、以及异常不能穿过没有 unwind 信息的帧。

Win64 的 MSVC x64 既没有内联汇编，也没有可用的 naked 函数（`__declspec(naked)` 只在
x86 上存在），所以 Win64 的换栈入口统一声明为 `extern "C"`、实现放在汇编里：MSVC 用
`assemble/meta_execution_context_win64.asm`（MASM），GCC/Clang/MinGW 用同目录的 `.s`
（GNU as）；两份必须逐条对应，见「MSVC / Visual Studio」一节。VS 2026 Insiders 的 cl 14.52 / 14.53 已实测能编本库并
跑通这个例子（Debug 与 Release 都通过），前提是加 `/utf-8`；较早的修订会在只包本
头文件的最小 TU 上因框架的急切实例化撞上 `C7752` 深实例化，细节见该节。

## 组成

`meta_execution_context.hpp` 的核心由三部分组成，加上一个入口 trampoline：

1. **`swap_context(from, to)`** —— 一段没有 prologue/epilogue 的手写汇编，按目标
   链接一个文件；头文件只声明入口（`meta_execution_context_swap`），不使用 naked：
   - `assemble/meta_execution_context_sysv_x64.s`：Linux/Android x86-64（GNU as，AT&T）
   - `assemble/meta_execution_context_aapcs64.s`：Linux/Android AArch64（GNU as，UAL）
   - `assemble/meta_execution_context_win64.s`（GNU as）/ `.asm`（MASM）：Win64
   各 ABI 的保存/恢复集合：
   - Win64：保存 `rbp`/`rbx`/`rsi`/`rdi`/`r12..r15` 和 `xmm6..xmm15`（XMM 在
     Win64 上是非易失的，漏了就是两台协程互相踩浮点寄存器）；
   - SysV：只有 `rbp`/`rbx`/`r12..r15` 六个，没有非易失 XMM。
   - AArch64（AAPCS64）：保存 `x19..x29`、`d8..d15`、`FPCR`/`FPSR` 和 SP，把调用的
     LR 写进独立的 resume-PC 槽；恢复时用 `br` 跳该槽，初始 trampoline 与普通 resume
     走同一条路径。`x18` 是平台寄存器：槽存在，但既不保存也不恢复。
   - Win64 的汇编文件还提供协作入口：`meta_execution_context_stack_pointer`（采样
     调用点 rsp）和 `meta_execution_context_read/write_mxcsr`、
     `meta_execution_context_read/write_fpucw`（MXCSR / x87 控制字读写）。
     SysV/AArch64 的这几个是头文件里的普通内联汇编函数，与 naked 无关；AArch64 没有
     MXCSR/x87，同一组函数映射到 `FPCR`（取整模式、flush-to-zero）与 `FPSR`，
     帧里的槽位不变。
2. **`stack_arena`** —— 从一整块内存里 bump 出协程栈，不逐栈回收。
   Win64 和 Linux 的自有 arena 在每块栈下方留保护页。
3. **`fiber_control` / `fiber<StackBytes, HasYieldValue>`** —— 公共运行时控制与编译期
   配置：一块栈 + 一个保存点。`resume()` 进入/恢复，`yield()` 从任意深度挂起，
   `finished()` 判断是否结束，`restart_with()` 换入口在同一块栈上重跑；
   是否保留值 yield 指针槽由模板参数决定。

新栈的固定帧由 `meta_abi_range` 给出，工作栈在低地址方向增长。汇编直接按固定帧
槽位读写，不再另造 push/pop 布局：

```
Win64（相对于 frame）
+0 resume_pc  +8 exit_pc  +16 shadow[32]  +48 FP[176]  +224 GPR[64]  +288 SP

SysV
+0 resume_pc  +8 exit_pc  +16 FP[16]  +32 GPR[48]  +80 SP

AArch64（link-register ABI）
+0 GPR[104: x18..x30]  +112 FP[80: d8..d15, FPCR, FPSR]  +192 saved SP  +200 resume PC
```

初次恢复时，SP 槽指向 `resume_pc`，`ret` 跳入 trampoline 后 RSP 指向 `exit_pc`，
因此 `rsp % 16 == 8`。`exit_pc` 同时提供入口返回地址占位；Win64 的 shadow space
也由布局预留。trampoline 必须不返回。

AArch64 没有“ret 消费返回地址”这层栈帧：初始 SP 就是 `frame()`（16 字节对齐），
恢复 PC 来自独立的 PC 槽，切换器用 `br` 跳过去；`x18` 槽只是布局占位。

## ABI 栈区间：`meta_abi_range.hpp`

协程的实际栈区间直接使用 `meta_abi_range<N, Abi>`：`N` 是编译期栈容量，
`Abi` 按当前目标选择 Win64、SysV 或 AArch64（AAPCS64）。`fiber<StackBytes>` 以类型参数指定编译期容量；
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

meta_execution::stack_arena arena{storage, sizeof(storage)};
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

## 重启：`restart_with`

finished（或从未启动）的 fiber 可以换一个入口和实参，在**同一块栈**上重新跑：
`restart_with(fn, args...)` 重建构造时的那一份初始帧，并清掉上一轮留下的状态。
一个固定槽位因此可以一直复用同一个 fiber，而不是每次任务都从 arena 里再切一块栈。

```cpp
using worker_fiber = meta_execution::fiber<64 * 1024>;
worker_fiber worker{arena, [](worker_fiber&) { /* 第一轮 */ }};
worker.resume();                       // 跑完，finished() == true
worker.restart_with([](worker_fiber& self, int value) {
    // 新 callable + 新实参，类型可以与第一轮完全不同
});
worker.resume();                       // 从栈顶重新开始
```

- **允许的时机**：`finished()` 为真，或 fiber 尚未启动。挂起中（`suspended()`）重启会
  跳过栈上活局部对象的析构，运行中、非属主线程调用同理——这三种情况抛
  `std::logic_error`。
- **重建的帧**与构造函数完全一致：固定帧 `memset` 清零、trampoline 返回地址、初始 SP、
  当前线程的 FP 控制字；栈地址、栈容量、arena 用量都不变。
- **丢弃的旧状态**：上一轮的异常（不会在下一次 `resume()` 重抛）、final yield 值、
  未决的 `yield_for` 请求、yield 指针槽。
- **入口存储**：新 callable 与实参放在**堆上**的对齐存储里，fiber 只保留指针和调用点
  实例化出的删除器；旧入口（含其实参）在替换时析构并整块释放。fiber 对象大小不随
  callable/实参类型变化，异构入口也能反复切换。
- **异常安全**：先构造成功新入口，才替换旧入口并重建帧；构造抛异常时 fiber 和它的帧
  保持不变。
- 实参由**重启调用点**提供，入口函数内不能决定下一轮的实参；需要“入口自取参数”的
  形态，用 `std::ref` 绑定一个外部上下文对象。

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

### 最后一次 yield

要交付最后一个值并直接结束入口，用 `return self.yield_final<T>(value);`。
`yield_final` 返回 `void`，只把值移入 fiber 持有的独立存储，不挂起；入口的 `return`
让局部对象正常析构，之后才切回调用者。交付最后一个值时 `resume()` 返回 `true`，
同时 `finished()` 已为 `true`，可以用 `yielded_value<T>()` 读取它。下一次普通
`resume()` 只释放该值并返回 `false`，不再切栈。完成前抛出的异常仍由调用端收到，
不会交付待完成的值。

仅最后一个值需要单独分配，普通 `yield` 和 ABI 帧不变。若 `T` 是指针或视图，
必须保证指向的数据在入口退出后仍存活，不能借用局部对象。

## 例外与边界

- **异常不穿过换栈帧。** 协程里抛出的异常在 `run()` 里被就地截住，`resume()` 在
  调用者的栈上重抛；否则 unwind 会走进没有 `.pdata` / `.eh_frame` 的换栈帧，直接 UB。
  Win64 上这条路径还要求协程栈在系统眼里是“活动栈”，见「Win64 的 TEB 栈界限」。
- **fiber 体内优先无异常接口，`throw` 只作兜底。** 小栈 fiber 里 `throw` 的代价是
  分发器（Win64 实测 8–18 KiB，`min_stack_for_exceptions` = 24 KiB），不是函数帧；
  16–64 KiB 的连接 fiber 没有这个余量。`type_safe_aligned_range` 提供
  `try_view` / `try_initialize` / `try_at` / `try_destroy_range` 的 `std::expected`
  路径（见 README「Fiber 中的无异常接口」），错误用 `range_error` 返回。确实要在
  fiber 内抛时，先问 `throw_fits_on_this_stack()`；小栈上库自己的误用路径已经会退化成
  “记录到 `pending_error_`、由 resumer 重抛”。
- **协程栈上的对象析构由 C++ 自己保证**（正常 return / 异常都会被展开到
  `run()` 之前），但**引用协程栈的指针不能逃逸**：`fiber` 一结束，那块栈就
  交给 arena 不再使用。
- **调试与栈回溯看不到跨协程的调用链。** 每个协程是独立栈，`backtrace` 只看
  得到当前这一条。
- **只在 x86-64 Win64/SysV 与 AArch64 AAPCS64 上实现。** Linux 的 x86-64 用 SysV ABI，
  ARM64 用 AAPCS64；其它目标在编译期 `#error`，不会静默退化。
- **跨线程交接走属主协议。** 见下一节：任一时刻只有一个属主线程能恢复、读取、
  交接或销毁 fiber；交接用 `release()` / `handoff_to()` / `claim()`，fiber 和它依赖的
  arena 必须在整个交接期间保持有效。

## 跨线程交接

`fiber_control` 记录当前**属主线程**（owning thread）。创建它的线程是第一个属主，
之后每次 `resume()` / `resume_with()` 都把属主留在发起调用的线程上。属主是唯一允许
恢复、读 `yielded_value()`、交接和销毁该 fiber 的线程；其它线程碰它会拿到
`std::logic_error`，不会安静地踩状态。

把一个已挂起的 fiber 交给另一个线程：

```cpp
// 线程 A（属主）
if (!worker.resume()) return;        // 跑到某个 yield 并挂起
worker.release();                    // 或者 worker.handoff_to(thread_b_id)

// 把 worker 的指针经你自己的队列 / 互斥量 / 条件变量交给 B

// 线程 B
worker.claim();                      // handoff_to(B) 时不需要这一步
if (worker.resume()) {
    auto const* value = worker.yielded_value<int>();  // 本轮的值，B 是属主
}
worker.handoff_to(thread_a_id);      // 交回 A
```

- `release()` 清空属主，任意线程可 `claim()`；`handoff_to(id)` 直接把属主定为 `id`，
  目标线程不必再 claim。两者都只允许属主在 fiber **没有在跑**时调用；在 fiber 体内
  调用（此时 `running()` 为真）会被拒绝。
- `claim()` 是 `atomic<std::thread::id>` 上的 CAS：两个线程同时抢只有一个成功，
  输的那个抛 `std::logic_error`；对仍然有属主的 fiber claim 也会抛。
- `owner_thread()` / `owned_by_this_thread()` 只读查询属主；`running()` /
  `suspended()` 是属主视角的调度状态（`suspended()` 即“已启动、没在跑、没结束”），
  非属主读到的值没有意义。
- 交接自带 happens-before：`release()` / `handoff_to()` 用 release 语义写属主，
  `claim()` / `resume()` 用 acquire 语义读，所以上一属主写过的东西——yield 槽、
  `yield_for` 的挂起请求、fiber 栈上的对象——对下一属主可见。**其余同步仍由调用方
  负责**：交接指针本身要经你自己的同步传递，且交接前后不得有第三个线程读写该 fiber。
- `yielded_value()` 返回的指针仍只在本轮有效；交接后由新属主负责读取和丢弃，
  旧属主不得再碰。
- 交接不复制栈：`resume()` 在新线程上重新记录调用者栈帧和 TEB 栈界限（见下一节），
  fiber 从同一个挂起点继续；`current_fiber()` 在新线程上就是它。Win64 的 TEB
  `StackBase` / `StackLimit` 与 SysV 的 `.eh_frame` 语义都不受影响。
- fiber 体内的线程局部状态（`thread_local`、`errno`、TLS 槽）跟随**承载它的线程**，
  不随 fiber 迁移；需要时在 fiber 体内重新取。
- `stack_arena` 不是线程安全的：交接期间不得有第二个线程分配 / `reset()` / 销毁它；
  按值保存和借用的实参必须活到交接结束。
- 未启动的 fiber 也能交接：属主在第一次 `resume()` 之前 `release()` /
  `handoff_to()`，由接手线程完成第一次恢复。
- `execution.cpp` 的 `test_fiber_handoff_checks()`（默认运行）覆盖拒绝路径与
  A→B→A 往返、`yield_for()` 请求跨线程交货；`--probe-fiber-migration` 另跑一遍
  A→B→A 并逐轮校验 fiber 栈就是承载线程的 TEB 栈、TEB 界限在返回后已还原。

## Win64 的 TEB 栈界限

Windows x64 的 SEH 不沿 `rbp` 链找帧，而是读 TEB 里的 `StackBase`（`gs:[0x08]`）和
`StackLimit`（`gs:[0x10]`）判断“这个地址是不是活动栈”。协程栈在 arena（堆或静态缓冲）
里时，这两个字段仍指向线程栈，于是协程栈上 `throw` 出来的异常会让 OS 判定
“不是栈地址”而走偏，进程直接 `0xC0000005`——普通函数调用、局部 `std::vector` 不受影响，
只有会抛异常或 `_alloca` 大对象的路径才踩到。

因此 `fiber_control::resume()` / `suspend()` 在换栈前后成对切换这两个字段：

- `resume()`：先记下调用者的 `(base, limit)`，把 TEB 换成协程栈，`swap_context` 回到
  调用者后再换回调用者的；
- `suspend()`：先换回调用者的，进入协程栈后再换成协程栈的；
- MSVC 用 `__readgsqword` / `__writegsqword`（偏移 0x08 / 0x10），GCC/Clang Win64 用
  `%gs:(0x08)` 的内联汇编，SysV 没有 TEB，整套是 no-op（异常靠 `.eh_frame`）。

代价是每次切换多两次 GS 写。效果是「在 fiber 体内 `throw`、由 `try/catch` 接住」在
线程栈之外也能成立（smoke 里“异常在 caller 栈上重抛”的用例就依赖它）。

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
- `prepare_stack` 读创建者的 MXCSR / x87 CW、以及 smoke 测试逐项翻转 FP 模式，都走
  header 里的 `detail::read_mxcsr` / `read_fpucw` / `write_mxcsr` / `write_fpucw`：
  Win64 落到汇编文件里的 `meta_execution_context_*` 入口（MSVC 与 MinGW 同一组符号），
  SysV / AArch64 是 header 里的普通内联汇编函数（不依赖 naked）。

## stack_arena 与入口槽位

- arena 中每块栈按 64 字节对齐 bump 分配，`fiber<StackBytes>` 要求容量在编译期确定；
  帧及栈顶由 `meta_abi_range<N, Abi>` 给出。低端保留 8 字节标记。
- 分配只向前 bump、不逐栈回收。借用缓冲的 `stack_arena{memory, bytes}` 没有保护页；
  `reset()` 会清零缓冲并拨回游标。Win64 和 Linux 的 `stack_arena{bytes}` 预留一整块
  地址空间，在其中为每块栈留一页低地址保护区；`bytes` 和 `used()` 都计入保护页
  和页对齐填充。只有可写的逻辑栈区间传给 `meta_abi_range`，固定帧和 yield 槽不变。
  `reset()` 回收已用区间的物理页并拨回游标，保留虚拟地址以便重用；析构释放整块预留区。
  重置前必须确保没有 fiber 还依赖该 arena。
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

Win64 上，运行编译自 `execution.cpp` 的程序，可用两个独立探针验证保护范围：

- `--probe-cross-fiber-write`：从一个 fiber 写入另一个挂起 fiber 栈上的测试字节；
  后者恢复后应看到变化，进程正常退出。保护页不隔离同一进程内已提交的栈页。
- `--probe-guard-page`：从一个 fiber 写入另一个 fiber 栈底紧邻的未提交页；
  此探针应以访问违例 `0xC0000005` 结束进程，需单独运行。它验证的是触碰保护页会失败，
  不代表可以拦住跳过保护页的写入。

Linux 使用 `mmap` 预留整块 `PROT_NONE` 区域，用 `mprotect` 逐栈开放可写页。
触碰保护页时会收到 `SIGSEGV`；库不捕获信号，也不尝试恢复。用 GCC 16.2 和
`-fstack-clash-protection` 编译运行在 fiber 上的代码，让大的栈帧逐页探测，避免
越过保护页。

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

## 栈大小与异常

Win64 的 SEH 分发器（`KiUserExceptionDispatcher` → `RtlpxVirtualUnwind` →
`ntdll!__chkstk`）**运行在抛异常的协程自己的栈上**，它要把整个分发器压上去。实测门槛随
链接的展开运行时不同：

| 工具链（x86-64 Win64） | 崩 | 起效 |
|---|---|---|
| GCC 16.2 + libstdc++ / libgcc_s（含 -O0 与 -O2） | 4/6/7 KiB | 8 KiB |
| clang 23 + libc++ / libunwind | 8/9/10/12/16/17 KiB | 18 KiB |

`-O0` 与 `-O2` 结论一致。因此：

- `meta_execution::min_stack_for_exceptions` 取两者的安全上界 **24 KiB**。协程栈小于它
  时，**在协程体内 `throw` 无法被任何人捕获**：进程会在 `ntdll!__chkstk` 的栈探针处
  访问违例（`0xC0000005`）退出，resumer 的 `try` 根本收不到。
  把 `try/catch` 挪进协程体内也不管用——代价是"进入分发器"本身，不是找 handler
  （8 KiB 栈上 GCC 实测 `depth-at-throw = 480`，即分发器吃掉约 7.7 KiB；clang 侧同理
  但更大，因为 libunwind 的 SEH handler 自己也要栈）。
- `fiber<StackBytes>::throw_fits_on_this_stack()` 用当前 RSP 判断这次 `throw` 是否
  还能安全展开；`stack_headroom()` 返回同样的余量字节数。计划抛异常（或调用可能抛异常的
  库函数）前先问一句。
- 库自己的错误路径（`yield_for` 不在运行中的协程里、重复 `yield_final`、
  `resume()` 在错误线程上）不再在原地 `throw`：小栈上它把消息记进
  `pending_error_`，把 fiber 标记为结束并切回 resumer，由 resumer 在下一行
  `resume()` 处收到可捕获的 `std::logic_error`。所以小栈 fiber 里的"误用"仍然可诊断，
  只是"用户自己的异常"不行。
- 协程体抛出的异常在大栈上照常经 `run()` 的 catch 存进 `failure_`，`resume()` 返回时
  在 resumer 栈上重新抛出；`finished()` 之后再次 `resume()` 不会重复抛。
- 不要在可能只剩几 KiB 栈的代码路径里 `printf`/日志：`printf` 自己就要约 3.5 KiB。
  实测同一段「4 KiB 协程里 `printf` 一行、之前只用掉约 0.5 KiB」的代码，GCC 16.2 恰好装得下
  （剩 3616 字节），clang 23 在 `ucrtbase` 的 `fprintf` 里 AV；clang 下要 6 KiB 才稳。
  栈耗尽时连"报告错误"都不可靠（4 KiB 栈上 `__mingw_fprintf → fputc → fwrite` 自己就会崩）。

Linux（SysV / DWARF）没有这个"分发器在目标栈上"的约束，异常可以正常展开到 resumer。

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

meta_execution::stack_arena arena{memory, sizeof(memory)};
pipeline_fiber worker{arena, run_pipeline};

worker.resume();   // 停在第 2 段中间
worker.resume();   // 跑完
```

## MSVC / Visual Studio

MSVC x64 不支持内联汇编，`__declspec(naked)` 也只在 x86 上存在，而且 GCC 对
`__attribute__((naked))` 的支持随目标/版本而变，所以 **所有平台的换栈入口都放在
`assemble/` 里**：Win64 的六个底层入口声明成 `extern "C"`，MSVC 链接
`assemble/meta_execution_context_win64.asm`（MASM，ml64 用），GCC/Clang/MinGW 链接
同目录的 `assemble/meta_execution_context_win64.s`（GNU as，与 MASM 版逐条对应）。
不再依赖任何编译器生成 naked 函数。

**MSVC 目标必须加 `/utf-8`**：仓库源码是 UTF-8 中文注释，cl 在没有该选项时按代码页
936 解析无 BOM 文件，会报 C4819，甚至在个别位置把紧跟注释的 `#include` 行吃掉。

VS 2026 Insiders（cl 14.52 / 14.53）已实测能编本库：`/std:c++latest` 下只包含
`meta_execution_context.hpp` 的 TU 能过，Debug 与 Release 都跑出
`execution_context_smoke: ok`。前提是框架里不能有会被 cl 提前求值的静态成员——较早的
修订在 `pipe_chunk` / `pipe_driver_impl` 里用 `static constexpr bool observes = ...`，
cl 会在换栈帧之外把整条 pipe 递归实例化到爆，报
`C7752: 由于模板实例化过多，调用堆栈溢出`；本仓库已改成 `observes_fn()` 惰性写法，
同类改动不要回退。将来若再现该错误，先查是不是某个 `static constexpr` 成员又被提前
求值，而不是去加大 `/templateDepth`。

**clang-cl（MSVC ABI）** 是另一条已实测路径，需要 VS 2026 的 STL（要求 clang ≥ 22，
低于此会直接报 `error STL1000: expected Clang 22 or newer`；VS 里在 Installer 装
“C++ Clang tools for Windows”）。本机用 llvm-mingw 的 clang 23.1.4 +
`--target=x86_64-pc-windows-msvc`，分别链接 ml64 汇编的 `.asm` 与 clang 集成汇编器
汇编的 `.s`，两条都跑出 `execution_context_smoke: ok`。汇编文件按 **Microsoft Macro
Assembler** 项类型交给 ml64，和 C++ 工具集无关。

在 VS 里跑这个例子（默认 MSVC 工具集；clang-cl 同理，见上）：

仓库根目录已经带了可直接打开的 `vs_template_debug/vs_template_debug.sln`：里面有最小
模板复现工程和这个例子的工程，x64 Debug/Release、MASM 项、`/std:c++latest`、`/utf-8`、
包含目录都配好了。想自己从头建也可以按下面几步：

1. 新建 x64 的“空项目”，加入 `examples/execution_context_smoke.cpp`；
2. 加入 `assemble/meta_execution_context_win64.asm`，选中该文件 → 属性 → “项类型”设为
   **Microsoft Macro Assembler**；
3. 项目属性 → 常规 → 平台工具集保持默认（本机是 v145 / cl；也可选 LLVM (clang-cl)）；
4. 项目属性 → C/C++ → 语言 → C++ 语言标准选 **/std:c++latest**（C++23），C/C++ →
   命令行加 `/utf-8`（建议一并加 `/permissive-`）；
5. 项目属性 → C/C++ → 常规 → 附加包含目录加仓库根目录（`meta_execution_context.hpp`
   所在目录）；
6. Ctrl+F5。

在“x64 Native Tools Command Prompt for VS”里（本机 cl 14.53 已实测，Debug `/Od` 与
Release `/O2 /GL /DNDEBUG` 都通过）：

```bat
cl /nologo /std:c++latest /O2 /W4 /EHsc /utf-8 /permissive- /I. ^
   /c /Fo execution_context_smoke.obj examples\execution_context_smoke.cpp
ml64 /nologo /c /Fo execution_context_ctx.obj assemble\meta_execution_context_win64.asm
link /nologo /SUBSYSTEM:CONSOLE /OUT:execution_context_smoke.exe ^
     execution_context_smoke.obj execution_context_ctx.obj
execution_context_smoke.exe
```

Debug 构建（`/Od`）不内联 `__forceinline`，`stack_pointer()` 在不同调用点会取到不同的
rsp，所以例子 `entry_a` 的深度断言按两种口径写：内联构建（含 Release）精确到 1 字节，
未内联时只验证“离边界很远安全 / 越过边界不安全”。另外例子里恢复协程的动作写成
`META_EXECUTION_CHECK(worker.resume())` 而不是 `assert(worker.resume())`——`NDEBUG`
下 `assert` 整条表达式不参与求值，否则 Release 构建里协程根本不会被恢复。

例子把两个 64 KiB / 512 KiB 的 arena 都放在 `std::make_unique` 的堆块上，不占测试函数
的栈帧（旧版直接开在栈上，MSVC 代码分析会报 `C6262`“函数使用堆栈 131988 / 527936 字节”；
现在不会）。`cl /Od`（断言全开）与 `/O2`、`/O2 /GL /DNDEBUG` 都已实测输出同样的
`execution_context_smoke: ok`。

clang-cl 的命令行等价形式（本机已实测）：

```bat
clang --driver-mode=cl --target=x86_64-pc-windows-msvc /nologo /std:c++latest /O2 ^
      /EHsc /utf-8 /I. /c /Fo execution_context_smoke.obj examples\execution_context_smoke.cpp
ml64 /nologo /c /Fo execution_context_ctx.obj assemble\meta_execution_context_win64.asm
clang --driver-mode=cl --target=x86_64-pc-windows-msvc /nologo ^
      /Fe execution_context_smoke.exe execution_context_smoke.obj execution_context_ctx.obj
execution_context_smoke.exe
```

VS 里的 `clang-cl` 就是同一个 cl 驱动，去掉 `--driver-mode=cl --target=...` 即可。
GNU as 版 `.s` 也能被 clang 的集成汇编器按 COFF 汇编（实测同样跑通）：

```bat
clang --target=x86_64-pc-windows-msvc -c assemble\meta_execution_context_win64.s ^
      -o execution_context_ctx.obj
```

两个汇编文件都不写 `.pdata` / `.seh_proc`：换栈之后原帧已经不在当前栈上，给它写
unwind 信息只会描述一个不存在的帧；异常仍然只允许在换栈边界内被
`fiber_control::run()` 就地截住。改汇编或改 `meta_abi_range` 的帧字段时必须两边同步，
头文件的 `static_assert` 会钉住偏移。

LLVM 自带的 `llvm-ml` 不认 `OPTION CASEMAP:NONE`，做语法检查时需要去掉该行；真正的
MSVC 构建用 ml64。

## 验证

GCC/Clang（Linux/Android）构建：链接对应目标的那份 `.s`（x86-64 用
`meta_execution_context_sysv_x64.s`，下面的 AArch64 命令用 `..._aapcs64.s`）：

```sh
g++ -std=c++23 -Wall -Wextra -Werror -pedantic-errors -O2 -I. \
    examples/execution_context_smoke.cpp assemble/meta_execution_context_sysv_x64.s \
    -o output/execution_context_smoke && \
    ./output/execution_context_smoke
```

Win64 的 GNU as 版 `.s` 与 MASM 版 `.asm` 逐条对应，构建方式见下一小节；下面 MSVC
例子里也给出了用 clang 集成汇编器汇编 `.s` 的等价命令。外部汇编已经不是可选路径，
而是所有平台的唯一路径。

MSVC 工具集（cl + ml64；本机已实测，需先 `vcvars64.bat` 进入 VS 环境；clang-cl 的
命令行见「MSVC / Visual Studio」）：

```bat
cl /nologo /std:c++latest /O2 /W4 /EHsc /utf-8 /permissive- /I. ^
   /c /Fo execution_context_smoke.obj examples\execution_context_smoke.cpp
ml64 /nologo /c /Fo execution_context_ctx.obj assemble\meta_execution_context_win64.asm
link /nologo /SUBSYSTEM:CONSOLE /OUT:execution_context_smoke.exe ^
     execution_context_smoke.obj execution_context_ctx.obj
execution_context_smoke.exe
```

AArch64（AAPCS64）用同一组命令编译，把汇编换成
`assemble/meta_execution_context_aapcs64.s`：

```sh
g++-16 -std=c++23 -Wall -Wextra -pedantic-errors -O2 -I. \
    examples/execution_context_smoke.cpp assemble/meta_execution_context_aapcs64.s \
    -o output/execution_context_smoke && \
    ./output/execution_context_smoke
```

本机（Ubuntu 24.04 proot / aarch64 / GCC 16.2.0）实测输出：

```
arena: 524352 bytes
fiber a sp=...  in [...)
fiber b sp=...  in [...)
arena used after two stacks: 131072
nested: local 7 -> 7, simd 3.5 -> 3.5
fiber a after resume sp=... (still in its own stack)
series: 3, 12, "12"
ping: 1000 yields, 1000 resumes
fiber exception rethrown on the caller stack
fp: main rc=0 pc=0 | fiber rc=0xc00000->0xc00000 pc=0x1000000->0x1000000
value yield: address stayed live while suspended
arena used total: 524296 of 524352
execution_context_smoke: ok
```

`examples/tiny_stack_overflow_smoke.cpp` 在同一个 AArch64 环境也实测通过：两块
4 KiB 栈真的各自爆掉，SIGSEGV 的 `si_addr` 落在自己的保护页内，没有穿进相邻栈。

另用一个汇编驱动（`bl` 进入 yield，绕过编译器的寄存器分配）核对过非易失寄存器：
`x19..x28` 与 `d8..d15` 在挂起/恢复后原样回来，主线程在两次 `resume()` 之间把
这两组寄存器写成垃圾值也不会污染协程——只测 C++ 局部变量不可靠，编译器会把它们
溢出到协程栈上。

ABI 帧布局：

```sh
g++ -std=c++23 -Wall -Wextra -pedantic-errors -O2 -I. \
    examples/meta_abi_range_smoke.cpp -o output/meta_abi_range_smoke && \
    ./output/meta_abi_range_smoke
```

Win64 侧的历史实测数据（MinGW g++ 16.2 / clang++ llvm-mingw；当时走的是头文件内联
版本，现在同一份语义由 `assemble/meta_execution_context_win64.s` 提供，构建时一起链接）：

```
arena: 524352 bytes
fiber a sp=...8fb50  in [...7fbc0, ...8fbc0)
fiber b sp=...9fb50  in [...8fbc0, ...9fbc0)
nested: local 7 -> 7, simd 3.5 -> 3.5
fiber a after resume sp=...8fb50 (still in its own stack)
series: 3, 12, "12"
ping: 1000 yields, 1000 resumes
fiber exception rethrown on the caller stack
fp: main rc=0 pc=0x300 | fiber rc=0x6000->0x6000 pc=0x200->0x200
value yield: address stayed live while suspended
arena used total: 524296 of 524352
execution_context_smoke: ok
```

`clang++` 编同一个例子时需要额外加 `-Wno-unused-lambda-capture`：`-Werror` 下
`meta_static_function_series.hpp` 里原有的 `[this]` 捕获会触发该诊断（与本次改动无关，
任何用 `link_static` 的例子在 clang 上都会遇到）。较新的 clang（如 23）还会因为
`meta_core64.hpp` 里既有的按位运算报 `-Wbitwise-instead-of-logical`，一并加
`-Wno-bitwise-instead-of-logical` 即可通过。

上面三条命令各自链接对应目标的 `.s`；本机 aarch64 的实测输出与上表一致，最后一行
同样是 `execution_context_smoke: ok`。MSVC 侧（VS 2026 Insiders 环境）实测
cl 14.53 + ml64（Debug 与 Release 都 ok），以及 clang 23.1.4 +
`--target=x86_64-pc-windows-msvc` 分别链接 ml64 汇编的 `.asm` 和 clang 集成汇编器
汇编的 `.s`；`ml64` 对本仓库 `.asm` 的汇编本身也已实测通过。VS 工程本身也验证过：
MASM 项 + C++ 一起构建，Debug 与 Release 跑出同样的 `execution_context_smoke: ok`。

上面这些行分别证明：两块协程栈互不重叠且都落在 arena 里；嵌套调用在第三层挂起后
局部变量与 `__m128d` 原样还在；编译期流水线能从中间挂起再续；1000 次往返与
协程内异常的路径都稳定。

`execution.cpp` 默认还会跑 `test_fiber_exception_contract()`：64 KiB 协程体抛出的异常
必须在 `resume()` 处被捕获；`min_stack_for_exceptions`（24 KiB）正好是可抛的边界；
4 KiB 协程上的库误用必须以可捕获的 `logic_error` 弹回；`throw_fits_on_this_stack()` 在
4 KiB 上为 `false`、64 KiB 上为 `true`。通过时打印 `fiber exception contract passed`。

它同样要一起链接换栈实现，Win64 上：

```sh
g++ -std=c++23 -O2 -Wall -Wextra -pedantic-errors -I. \
    execution.cpp assemble/meta_execution_context_win64.s -o output/execution && \
    ./output/execution            # 默认跑交接检查 + 异常契约
    ./output/execution --probe-fiber-migration
```
