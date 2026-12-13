; assemble/meta_execution_context_win64.asm —— meta_execution_context 的 Win64 汇编（MASM / ml64）
;
; 为什么需要这个文件：MSVC x64 没有内联汇编，也没有可用的 naked 函数（__declspec(naked)
; 只在 x86 上支持），而且 GCC 对 __attribute__((naked)) 的支持随目标/版本而变。所以
; Win64 的换栈/采样入口都声明成 extern "C"、实现放在汇编里：MSVC 用本文件（MASM），
; MinGW/Clang 用同目录的 .s（GNU as）。两份逐条对应，语义必须完全一致：
;
;   * meta_execution_context_swap           —— 换栈（保存/恢复非易失状态 + rsp）
;   * meta_execution_context_stack_pointer  —— 读“调用点处”的 rsp（栈余量检查用）
;   * meta_execution_context_read_mxcsr     —— stmxcsr
;   * meta_execution_context_write_mxcsr    —— ldmxcsr
;   * meta_execution_context_read_fpucw     —— fnstcw
;   * meta_execution_context_write_fpucw    —— fldcw
;
; 帧偏移相对 frame()，与 meta_execution_context.hpp 里 Win64 的 static_assert 钉死的
; 数字一致（meta_abi_range 的 win_x64 固定布局）：
;
;   +0   resume_pc      首次切入时 ret 吃掉的字（入口地址）
;   +8   exit_pc        入口函数正常返回时落到的假返回地址
;   +16  shadow[32]     Win64 home area
;   +48  xmm6..xmm15    10×16；+208 mxcsr，+212 x87 CW
;   +224 rbx rbp rdi rsi r12 r13 r14 r15（各 8 字节）
;   +288 sp             保存的 rsp，指向“恢复后要 ret 的那个返回地址”
;
; 为什么没有 .pdata / 展开信息：swap 把 rsp 换成另一条栈后 ret 进另一个上下文，
; 换出之后它的帧已经不在当前栈上；给它写 unwind 信息只会描述一个不存在的帧。
; 契约与 meta_abi_range.md 一致：异常不穿过换栈边界（fiber_control::run 就地截住）。
;
; 汇编方法（VS 里把本文件 Item Type 设为 Microsoft Macro Assembler，或用 ML64.exe）：
;   ml64 /c /Fo meta_execution_context_win64.obj meta_execution_context_win64.asm
;
; 注意：本文件用 ml64（MASM）验证；LLVM 自带的 llvm-ml 不认 OPTION CASEMAP，会
; 报错/崩溃，只能用去掉该行（并保留 .code）的副本来做语法检查。

OPTION CASEMAP:NONE
; ml64 要求先给出节指令，否则 PROC 会报 "expected section directive"。
.code

; ---------------------------------------------------------------------------
; void meta_execution_context_swap(void* from_frame, void* to_frame)
;   rcx = from, rdx = to
;   volatile    : rax rcx rdx r8 r9 r10 r11, xmm0..xmm5
;   nonvolatile : rbx rbp rdi rsi rsp r12..r15, xmm6..xmm15
;   MXCSR 控制位与 x87 control word 也按非易失处理（两套 ABI 都这样规定）
; ---------------------------------------------------------------------------
PUBLIC meta_execution_context_swap
meta_execution_context_swap PROC
    ; ---- 保存当前上下文到 from（rcx）----
    mov     qword ptr [rcx+224], rbx
    mov     qword ptr [rcx+232], rbp
    mov     qword ptr [rcx+240], rdi
    mov     qword ptr [rcx+248], rsi
    mov     qword ptr [rcx+256], r12
    mov     qword ptr [rcx+264], r13
    mov     qword ptr [rcx+272], r14
    mov     qword ptr [rcx+280], r15
    movups  xmmword ptr [rcx+48], xmm6
    movups  xmmword ptr [rcx+64], xmm7
    movups  xmmword ptr [rcx+80], xmm8
    movups  xmmword ptr [rcx+96], xmm9
    movups  xmmword ptr [rcx+112], xmm10
    movups  xmmword ptr [rcx+128], xmm11
    movups  xmmword ptr [rcx+144], xmm12
    movups  xmmword ptr [rcx+160], xmm13
    movups  xmmword ptr [rcx+176], xmm14
    movups  xmmword ptr [rcx+192], xmm15
    stmxcsr dword ptr [rcx+208]
    fnstcw  word ptr [rcx+212]
    ; 不 push：此刻 [rsp] 就是本函数被 call 时压的返回地址，恢复后直接 ret 回原位。
    mov     qword ptr [rcx+288], rsp

    ; ---- 从 to（rdx）恢复，最后换栈 + ret ----
    mov     rax, qword ptr [rdx+288]
    ldmxcsr dword ptr [rdx+208]
    fldcw   word ptr [rdx+212]
    movups  xmm6,  xmmword ptr [rdx+48]
    movups  xmm7,  xmmword ptr [rdx+64]
    movups  xmm8,  xmmword ptr [rdx+80]
    movups  xmm9,  xmmword ptr [rdx+96]
    movups  xmm10, xmmword ptr [rdx+112]
    movups  xmm11, xmmword ptr [rdx+128]
    movups  xmm12, xmmword ptr [rdx+144]
    movups  xmm13, xmmword ptr [rdx+160]
    movups  xmm14, xmmword ptr [rdx+176]
    movups  xmm15, xmmword ptr [rdx+192]
    mov     rbx, qword ptr [rdx+224]
    mov     rbp, qword ptr [rdx+232]
    mov     rdi, qword ptr [rdx+240]
    mov     rsi, qword ptr [rdx+248]
    mov     r12, qword ptr [rdx+256]
    mov     r13, qword ptr [rdx+264]
    mov     r14, qword ptr [rdx+272]
    mov     r15, qword ptr [rdx+280]
    mov     rsp, rax
    ret
meta_execution_context_swap ENDP

; ---------------------------------------------------------------------------
; void* meta_execution_context_stack_pointer(void)
;
; 返回“调用点处”的 rsp：函数入口的 rsp 是调用点 rsp 减 8（call 压了返回地址），
; 加 8 就还原成头文件内联版本 __asm__("movq %%rsp, %0") 采到的那个值。
; 头文件那边是 always_inline 包装，所以采样点仍是调用者函数体里的位置。
; ---------------------------------------------------------------------------
PUBLIC meta_execution_context_stack_pointer
meta_execution_context_stack_pointer PROC
    lea     rax, [rsp+8]
    ret
meta_execution_context_stack_pointer ENDP

; ---------------------------------------------------------------------------
; FP 控制状态读写：只碰 mxcsr / x87 CW，不换栈。
; 叶子函数，只用 8 字节临时栈槽；入口 rsp % 16 == 8，sub 8 后保持 16 对齐。
; ---------------------------------------------------------------------------
PUBLIC meta_execution_context_read_mxcsr
meta_execution_context_read_mxcsr PROC
    sub     rsp, 8
    stmxcsr dword ptr [rsp]
    mov     eax, dword ptr [rsp]
    add     rsp, 8
    ret
meta_execution_context_read_mxcsr ENDP

PUBLIC meta_execution_context_write_mxcsr
meta_execution_context_write_mxcsr PROC
    sub     rsp, 8
    mov     dword ptr [rsp], ecx
    ldmxcsr dword ptr [rsp]
    add     rsp, 8
    ret
meta_execution_context_write_mxcsr ENDP

PUBLIC meta_execution_context_read_fpucw
meta_execution_context_read_fpucw PROC
    sub     rsp, 8
    fnstcw  word ptr [rsp]
    movzx   eax, word ptr [rsp]
    add     rsp, 8
    ret
meta_execution_context_read_fpucw ENDP

PUBLIC meta_execution_context_write_fpucw
meta_execution_context_write_fpucw PROC
    sub     rsp, 8
    mov     word ptr [rsp], cx
    fldcw   word ptr [rsp]
    add     rsp, 8
    ret
meta_execution_context_write_fpucw ENDP

END
