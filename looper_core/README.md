# looper_core 沙盒

只放 looper 核心：ISA、UFCO、hub/step、stream 条件。`pipe` / `type_safe_aligned_iterator`
等框架组件在核心定型前不进来，避免互相干扰。

## 已定的架构（本轮讨论结论）

1. **布局归使用者**：`meta_states_object` 不规定 flags 布局，只提供「一个 u64 值 + apply」。
   u64 只是载体（或 `segment_bank`），不允许因为布局不同冒出结构体类型。
2. **统一寄存器约定**：每个 MSO 把自己的 u64 划成 4 个 16 位寄存器 `r0..r3`。
   UFCO 的布局：`r0` = `GATES(8) + CTRL(8)`，`r1` = `POS`，`r2` = `TIMER0`，`r3` = `TIMER1`。
3. **端口与总线**：`P0 = UFCO`、`P1 = condition`、`P2 = sub-cond`；
   `hub_co` 是总控，按程序顺序在端口之间搬数据。`window` 标号仍由 UFCO 推给 condition
   （机制通道，不占端口）。
4. **指令集**：固定 32 位。按「碰不碰 MSO」分类：
   - C 类（计算/存储）：`mov/add/cmp/gates/arm...`，只动寄存器；
   - P 类（端口）：`adv/init/recv...`，带端口号，只这些碰两个 MSO；
   - X 类（控制）：`in/out`、`finish`、`stop`、`obs`。
   汇编形态：`in query_pos, %r0`、`cmp $n, %r0`、`out %r0, gates`。
5. **汇编/链接**：`encode`（单条 → u32）、`compile`（若干 u32 → `segment_bank` 指令镜像）、
   `word_at`（从镜像取第 I 条）。镜像里一个 u64 段放两条 32 位指令。
6. **执行**：`exec_bank` 对镜像做编译期展开解码；`segment_count` 携带长度，
   不需要 `Fuel`、没有相位、没有重试。
7. **QUERY 是 load**：把回执写进寄存器，程序继续；不是「请求 + 重新调用条件」。
8. **收尾后再适配**：`pipe`、`type_safe_aligned_iterator` 等按新端口模型迁移。

## 当前状态

- **根目录的 32 位那套已经整体搬进来了**（决定：UFCO 路线的类型实例化偏多，设计
  还没定稿，先让根目录只保留 16 位 MAIL 跑主路径）：
  - 从根目录移入：`meta_isa32.hpp` / `meta_ufco.hpp` / `meta_looper_step.hpp` /
    `meta_stream_ufco.hpp`，以及它们的测试（isa32 / ufco_core / ufco_step / ufco_query /
    ufco_program / stream_ufco / pause_receiver_demo）。
  - 移入时把根目录较新的**概念约束**（`meta_object_t` / `meta_states_object_t` /
    `meta_function_t`）补进了副本；`meta_looper_step` 仍用本沙盒的 `loop_actions`
    与本地 `sel8`，不反向依赖根目录的 `meta_loop64` / `meta_core64`。
- 沙盒其余件：`meta_objects` / `meta_invoke_protocols` / `meta_utilities` /
  `meta_segment_bank` / `meta_iostream` 的副本 + `loop_actions`（从旧 `meta_loop64` 抽出的
  对象动作原语，避免拉进 16 位旧 ISA）。
- 11 个测试在 `looper_core/` 下用 `-I.` 全绿（isa32 / isa32_v2 / ufco_core / ufco_step /
  ufco_query / ufco_program / stream_ufco / pause_receiver_demo / hub_cmd / hub_round /
  looper_hub）。
- 位布局记录在 `design/04_isa.md` 第一节，设计理由在 `design/09_ufco_isa.md`。

## TODO

1. [x] 建沙盒、复制依赖、修 include、测试跑通
2. [x] `meta_isa32` v2：4×u16 布局 + 32 位编码（family/dst/src/port/imm）
3. [x] `encode` / `compile` / `word_at`：指令 → `segment_bank` 镜像
4. [x] `hub_decode`：编译期展开解码（先 C 类）
5. [ ] `hub_co`（下一步）：P0/P1/P2、`in/out/mov/cmp/%cc`
6. [ ] 端口指令 `adv/init/recv` 提升；`step` 门位后处理缩减
7. [ ] `stream_cond` 占 P1.r0、用户 cond 用 r1..r3；demo 迁移
8. [ ] 旧路径（`meta_core64`/`meta_loop64`/`meta_stream64`）保留或删除的决策
9. [ ] **实例化预算**：量出 32 位/UFCO 路径每轮的类型实例化，和 16 位对比，
   把差距压到可接受再谈回到主路径
