# 09 UFCO 与 32 位指令

> **状态：沙盒（暂停）**。这套设计（32 位指令 + UFCO + 程序式窗口）已整体移到
> `looper_core/`（`meta_isa32.hpp` / `meta_ufco.hpp` / `meta_looper_step.hpp` /
> `meta_stream_ufco.hpp` 与对应测试），**根目录不参与构建**。原因：UFCO 那条路
> 的类型实例化明显多于 16 位 MAIL，方案还没定稿，先回到 16 位把主路径跑顺。
> 本文件保留为设计记录；重新启动时按它 + `04_isa.md` 的位图继续。
> 下文的路径写法（`meta_isa32` 等）现在都要加上 `looper_core/` 前缀。

## 目的

把 looper 的状态从 condition 里收回到 looper 自己持有的 MSO（`user_flags_control_o`，下称 UFCO），
并把手写的 16 位 MAIL 指令集升级为 32 位、可表达多动作的指令集，从而：

- 消掉「looper word + user word」双字；
- condition 与 looper 状态解绑（condition 只负责窗口策略）；
- 一条指令能表达多个动作（例如同窗口装两个计时器），不再靠握手多次发送。

## 角色划分

| 角色 | 身份 | 职责 |
|---|---|---|
| `UFCO` | looper 持有的 MSO | `flags` = looper 的 64 位状态；`function::apply` 解码指令、推进状态 |
| `Condition` | `stream_states_co` 角色，独立 thread 的 MSO | 只看 USER word，产出本窗口指令（含自己的 32 位标志） |
| `meta_states_looper_step<UFCO, Condition, Receiver, Generator>` | 四窗口编排 | 不持有状态，只调两者并执行动作 |

### condition 的 apply 只看 USER word

condition 的 `function::apply` **不接收 looper word**（L）。它的入参只有：

```cpp
// Condition::function::apply
template <class U, meta_isa32::u8 Window, class Obj>
struct apply { static constexpr u64 value = /* 新的 U */; };
//   U      = [指令 32][用户标志 32]
//   Window = 本窗口号（由 looper 提供，不是从 L 里读）
//   Obj    = 本窗口对象（generator / receiver / timer）
```

- L（POS / STAGE / TIMER / GATES）完全在 UFCO 的 `flags` 里，condition 碰不到；
- condition 需要运行时信息时，发 `QUERY` 指令，从回执里读；
- UFCO 的 `function::apply<L, U, Receiver>` 读 U 的指令槽并推进 L，返回新 L。
  回执不进 L，而由 looper 用 `L'` + query bitmap 算出后写回 U 的指令槽。

## UFCO 的 64 位状态布局（恢复旧布局）

| bits | 字段 | 宽 | 说明 |
|---|---|---|---|
| 0..15 | `POS` | 16 | 轮次，字段内回绕 |
| 16..19 | `STATE` | 4 | `delay` / `no_gen` / `init_failed` / `pending`（旧 4 个流状态位） |
| 20..23 | `STAGE` | 4 | 窗口镜像，one-hot（`0x1/0x2/0x4/0x8`） |
| 24..39 | `TIMER0` | 16 | `[12:0]` count，`[15:13]` target |
| 40..55 | `TIMER1` | 16 | 同上 |
| 56..63 | `GATES` | 8 | 本窗口动作（正向门位） |

「高八位」= `GATES`，looper 从这里读动作。

### GATES 字节（bits 56..63，恢复原始位序）

| 字节位 | 字位 | 名称 | 含义 |
|---|---|---|---|
| 0 | 56 | `GEN` | `G_CALL_GENERATOR` 推进 generator |
| 1 | 57 | `REC` | `G_CALL_RECEIVER` 接收器执行 |
| 2 | 58 | `FINISH` | `G_FINISH` 本轮到此为止 |
| 3 | 59 | `FWD` | `G_FORWARD` 方向 Gen→Rec |
| 4 | 60 | `CONSUME` | `G_CONSUME` 消费实参 |
| 5 | 61 | `INIT` | `G_INITIALIZE` 用初始化替代推进/接收 |
| 6 | 62 | `OBS` | `G_NOT_SKIP` 本轮可观察 |
| 7 | 63 | `CONT` | `G_CONTINUE` 总闸 |

默认全集 = `CONT|OBS|GEN|REC|FWD|CONSUME` = `0xDB`；停机掩码 = `CONT|REC|GEN` = `0x83`。
`REC`/`GEN` 置位时必须有 `CONT`。

### `G_FINISH` 与 `G_FORWARD` 是一次性控制位

- `G_FINISH`：哪个窗口置位就在哪结束本轮；后续窗口的动作被截断（`pre_gen` 置位还压掉
  自己的推进）；由结束窗口记账一次（POS+1、tick、stage 复位）；轮尾清位。
- `G_FORWARD`：在 `pre_rec`（窗口 2）读；清零且本轮继续时，下一轮 `REC -> GEN` 互换角色
  （`next.rec = 本轮 gen`、`next.gen = 本轮 rec`）；**同样在轮尾清位**，下一轮由条件重新
  发放。`skip` 不清方向位（方向与跳过正交）。
- 停机（`CONT` 清零）会锁存：后续窗口的 `CONT|REC|GEN` 被掩掉，不会被重新打开。

### 与旧实现的逐位对比（丢了什么、拿回什么）

| 控制位 | 旧 (main) | 两字模型 | 本方案 |
|---|---|---|---|
| `POS` | 16 | 32 | 16（恢复） |
| stage 镜像 | 4 one-hot | 2 window | 4 one-hot（恢复） |
| `generator_delay` | 1 | 无（改用 `pos==0` 算） | 1（恢复） |
| `no_generator` | 1 | USER bit45（搬走） | 1（回到 looper） |
| `receiver_init_failed` | 1 | 无 | 1（恢复） |
| `initialization_pending` | 1 | 无 | 1（恢复） |
| `TIMER0` count | 16 | 8 | 13（target 占 3） |
| `TIMER1` count | 16 | 8 | 13（target 占 3） |
| timer target | 类型（0 位） | 3+3 | 3+3 |
| `GATES` | 8 | 8 | 8 |

净结论：两字模型丢了 `delay / no_gen / init_failed / pending` 4 个状态位、stage 编码 2 位、
两个计时器各 8 位；本方案全部拿回。唯一必然折中是**计时器计数 16→13**：
target 从编译期类型变成运行时值后必须占 3 位；要满 16 位计数就得把 target 退回类型层面，
与「一条指令装两个计时器」冲突。

## 32 位指令字

用户字 `U`（u64）= `[指令 32][用户标志 32]`。低 32 位完全归 condition，looper 不碰。

指令布局：`[31:28] FAMILY(4)`，`[27:0] PAYLOAD`（按族解释）。解码是 `consteval`，
用普通 `if`/`switch`，不产生按指令数量的模板实例化。

| FAMILY | 名称 | PAYLOAD 布局 | 约束 |
|---|---|---|---|
| 0 | `NOP` | 全 0 | 门位取默认全集 |
| 1 | `GATES` | `[7:0]` gates | `REC/GEN` 需 `CONT` |
| 2 | `ARM` | `[8]` slot，`[11:9]` target，`[16:12]` count5 | 0 < count ≤ 31 |
| 3 | `ARM2` | `[10:8]` t0 target，`[15:11]` t0 count，`[18:16]` t1 target，`[23:19]` t1 count | 两个 count 都 ≥ 1 |
| 4 | `GATES_ARM` | `[7:0]` gates，`[8]` slot，`[11:9]` target，`[16:12]` count | gates 一致 + count ≥ 1 |
| 5 | `GATES_ARM2` | `[7:0]` gates，`[10:8]` t0t，`[15:11]` t0c，`[18:16]` t1t，`[23:19]` t1c | gates 一致 + 两个 count ≥ 1 |
| 6 | `QUERY` | `[7:0]` bitmap | bitmap ≠ 0 |
| 7 | `ACK` | `[7:0]` mirror，`[10:8]` reason，`[11]` t0 run，`[12]` t1 run | 仅 looper 写 |
| 8 | `QACK` | 按 `QUERY` 位图紧凑打包的状态字段 | 仅 looper 写；与 `ACK` 区分 |
| 9..15 | `EXT` | 未注册 | 使用即 `static_assert` |

### USER word 的位分配

`U` 的低 32 位是 condition 自己的状态，其中流层（`meta_stream_ufco`）自持 **bits 0..7**：

| bit | 名称 | 含义 |
|---|---|---|
| 0 | `no_gen` | 生成器是 `meta_empty_o`（pre_gen 置位） |
| 1 | `gen_uninit` | 生成器是未初始化元对象（入口类型事实） |
| 2 | `rec_uninit` | 接收器是未初始化元对象 |
| 3 | `gen_no_arg` | 生成器不能无参初始化 |
| 4 | `rec_no_arg` | 接收器不能无参初始化 |
| 5 | `started` | 已过首轮（首轮延迟用） |
| 6 | `rec_latched` | pre_rec 本轮真的接收了（post_rec 规则用） |
| 7 | `dropped` | 首轮 delay 已锁存（窗口内握手幂等） |

bits 8..31 留给用户 Fn 自己的标记；流层每窗口重写 bits 0..7，用户写不进去。

### `call` 式隐式微操作

- **装表即三件事**：`ARM`/`ARM2`/`GATES_ARM*` 里 count ≥ 1 的槽，UFCO 隐式
  「写 count/target 进槽 + 当场清目标门 + 后续每轮 tick」。用户只写计数。
- **`G_INITIALIZE` 与 `G_CALL_*` 同现 = 隐式选择分支**：用初始化替代推进/接收。
- **清 `G_CONTINUE` = 隐式收尾**：本窗口后续动作不再执行。

### `QUERY` 的 bitmap 与回执打包

bitmap：`bit0 POS`、`bit1 GATES`、`bit2 TIMER0`、`bit3 TIMER1`、`bit4 STAGE`。
回执写回 `U` 的指令槽，家族为 `ACK`，payload 按 bitmap 顺序紧凑打包：

```
bit0 给了 → POS    (16)
bit1 给了 → GATES  (8)
bit2 给了 → TIMER0 (16，整槽 = count13 + target3)
bit3 给了 → TIMER1 (16)
bit4 给了 → STAGE  (8)
```

`reply_for` 只是顺序移位拼接，**不校验总宽**；`PAYLOAD` 只有 28 位，超出部分会被截掉，
所以组合要自己保证放得下（单个 `POS + TIMER0` 就已经 32 位，实际只用单字段查询）。
位图与打包顺序的图见 `04_isa.md`。

## 窗口协议：program + 两相查询（没有重试预算）

旧模型的往返是为了「从 U 重建 L」。L 现在由 UFCO 独占，收敛没有意义，所以没有
`Fuel`、没有「条件重复自己」的判据。一个窗口就是：

```
A = Fn(flags & 0xFFFFFFFF, Window, Obj)     // 一次调用，没有相位
for_each instr in A::program:
    QUERY   → user = QACK(按该指令 payload bitmap 打包状态)   // load，程序继续
    其他     → state = UFCO(state, instr)
cond = Cond::meta_set<A::value 或 QUERY 载入的 user>
```

- 查询**不是请求**，是 `load`：`QUERY` 把回执写进条件自己的用户字，程序继续往下执行；
  不重新调用条件，没有 phase、没有重试预算，`query_p` / `gates_p` 这种拆分也就不存在了。
- 需要「按读到的值决定后续指令」时，用条件自己的位做判断（如轮次计数），或者让
  load 的结果在**下一个窗口**被条件读到——这正是用户字跨窗口持久的意义。
- `program` 是 `exp_list<instr<u32>...>`：`exec_program` 用编译期 fold 顺序执行，
  **长度就是程序长度**，一个窗口可以多条指令。
- `A::value` 是该窗口条件自己的 32 位状态；指令走 `program`，不写进 flags。

## step 的四窗口流程

```
template <class UFCO, class Condition, class Receiver, class Generator>
struct meta_states_looper_step;

每窗口（Window 是 looper 自己知道的窗口号）:
  1. A = Fn(cond_flags & 0xFFFFFFFF, Window, Obj)   // 只看用户位
     若 A::query：QACK 回执后再调一次（最多一次）
  2. state = exec_program(state, A::program)         // 编译期 fold，长度=程序长度
  3. cond  = Cond::meta_set<A::value>                // 只提交用户位
  4. gates = state >> 56                             // UFCO 高八位 = 本窗口动作
  5. 执行: GEN/INIT → 推进/初始化 generator
           REC/INIT → 接收/初始化 receiver
           OBS      → 本轮可观察
           CONSUME  → 消费实参
           CONT 清  → 停机
```

## 影响与迁移

- `meta_states_looper.hpp` 的 step 重写为 `<UFCO, Condition, Receiver, Generator>`；
- `meta_core64` 的 16 位 MAIL 路径退役；
- `meta_stream64` 的 condition 改写为 32 位指令输出（`stream_states_co` 保持 MSO 身份）；
- pipe / print / test 逐步迁移。

## 替代方案

1. 定长 bundle（无 FAMILY）：解码最简单，但字段组合死板，用户否掉了。
2. 保持 16 位 + 更多 opcode：装不下「门 + 两个计时器」，不可行。
