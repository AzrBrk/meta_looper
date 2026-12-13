# assemble/meta_execution_context_win64.s —— meta_execution_context 的 Win64 换栈/采样（GNU as，AT&T）
#
# 为什么有这个文件：meta_execution_context.hpp 原来用内联汇编实现换栈。MSVC x64
# 没有内联汇编、也没有可用的 naked 函数（__declspec(naked) 只在 x86 上支持），
# 所以头文件在“外部汇编”模式下把这些入口声明成 extern "C"，实现放在这里：
#
#   * meta_execution_context_swap           换栈（保存/恢复非易失状态 + rsp）
#   * meta_execution_context_stack_pointer  读“调用点处”的 rsp（栈余量检查用）
#   * meta_execution_context_read_mxcsr     stmxcsr
#   * meta_execution_context_write_mxcsr    ldmxcsr
#   * meta_execution_context_read_fpucw     fnstcw
#   * meta_execution_context_write_fpucw    fldcw
#
# 语义与 SysV/AArch64 的 .s 文件逐条对应；Win64 的 GCC/Clang/MinGW 与 MSVC 都走
# 外部汇编（MinGW 用本文件，MSVC 用同目录的 .asm），两边必须保持同步。
#
# 汇编器：GNU as（MinGW-W64 / clang 的 integrated assembler，COFF 目标）。
# 符号属性用 COFF 的 .def <name>; .scl 2; .type 32; .endef（同 abi_switch_win64.s）。
# 纯 MSVC 工具集（cl.exe + ml64）编不了 .s，见同目录的 .asm（MASM 镜像）。
#
# 帧偏移相对 frame()，与 meta_execution_context.hpp 里 Win64 的 static_assert 钉死的
# 数字一致（meta_abi_range 的 win_x64 固定布局）：
#
#   +0   resume_pc      首次切入时 ret 吃掉的字（入口地址）
#   +8   exit_pc        入口函数正常返回时落到的假返回地址
#   +16  shadow[32]     Win64 home area
#   +48  xmm6..xmm15    10×16；+208 mxcsr，+212 x87 CW
#   +224 rbx rbp rdi rsi r12 r13 r14 r15（各 8 字节）
#   +288 sp             保存的 rsp，指向“恢复后要 ret 的那个返回地址”
#
# 为什么没有 .seh_proc / .pdata：swap 把 rsp 换成另一条栈后 ret 进另一个上下文，
# 换出之后它的帧已经不在当前栈上；给它写 unwind 信息只会描述一个不存在的帧。
# 契约与 meta_abi_range.md 一致：异常不穿过换栈边界（fiber_control::run 就地截住）。

	.text

# void meta_execution_context_swap(void* from_frame, void* to_frame);
#   rcx = from, rdx = to
#   volatile    : rax rcx rdx r8 r9 r10 r11, xmm0..xmm5
#   nonvolatile : rbx rbp rdi rsi rsp r12..r15, xmm6..xmm15
#   MXCSR 控制位与 x87 control word 也按非易失处理（两套 ABI 都这样规定）
	.globl	meta_execution_context_swap
	.def	meta_execution_context_swap;	.scl	2;	.type	32;	.endef
	.p2align 4
meta_execution_context_swap:
	# ---- 保存当前上下文到 from（rcx）----
	movq	%rbx, 224(%rcx)
	movq	%rbp, 232(%rcx)
	movq	%rdi, 240(%rcx)
	movq	%rsi, 248(%rcx)
	movq	%r12, 256(%rcx)
	movq	%r13, 264(%rcx)
	movq	%r14, 272(%rcx)
	movq	%r15, 280(%rcx)
	movups	%xmm6, 48(%rcx)
	movups	%xmm7, 64(%rcx)
	movups	%xmm8, 80(%rcx)
	movups	%xmm9, 96(%rcx)
	movups	%xmm10, 112(%rcx)
	movups	%xmm11, 128(%rcx)
	movups	%xmm12, 144(%rcx)
	movups	%xmm13, 160(%rcx)
	movups	%xmm14, 176(%rcx)
	movups	%xmm15, 192(%rcx)
	stmxcsr	208(%rcx)
	fnstcw	212(%rcx)
	# 不 push：此刻 [rsp] 就是本函数被 call 时压的返回地址，恢复后直接 ret 回原位。
	movq	%rsp, 288(%rcx)

	# ---- 从 to（rdx）恢复，最后换栈 + ret ----
	movq	288(%rdx), %rax
	ldmxcsr	208(%rdx)
	fldcw	212(%rdx)
	movups	48(%rdx), %xmm6
	movups	64(%rdx), %xmm7
	movups	80(%rdx), %xmm8
	movups	96(%rdx), %xmm9
	movups	112(%rdx), %xmm10
	movups	128(%rdx), %xmm11
	movups	144(%rdx), %xmm12
	movups	160(%rdx), %xmm13
	movups	176(%rdx), %xmm14
	movups	192(%rdx), %xmm15
	movq	224(%rdx), %rbx
	movq	232(%rdx), %rbp
	movq	240(%rdx), %rdi
	movq	248(%rdx), %rsi
	movq	256(%rdx), %r12
	movq	264(%rdx), %r13
	movq	272(%rdx), %r14
	movq	280(%rdx), %r15
	movq	%rax, %rsp
	ret

# void* meta_execution_context_stack_pointer(void);
#
# 返回“调用点处”的 rsp：函数入口的 rsp 是调用点 rsp 减 8（call 压了返回地址），
# 加 8 就还原成头文件内联版本 __asm__("movq %%rsp, %0") 采到的那个值。
# 头文件那边是 always_inline 包装，所以采样点仍是调用者函数体里的位置。
	.globl	meta_execution_context_stack_pointer
	.def	meta_execution_context_stack_pointer;	.scl	2;	.type	32;	.endef
	.p2align 4
meta_execution_context_stack_pointer:
	leaq	8(%rsp), %rax
	ret

# ---------------------------------------------------------------------------
# FP 控制状态读写：只碰 mxcsr / x87 CW，不换栈。
# 叶子函数，只用 8 字节临时栈槽；入口 rsp % 16 == 8，sub 8 后保持 16 对齐。
# ---------------------------------------------------------------------------

# uint32_t meta_execution_context_read_mxcsr(void);
	.globl	meta_execution_context_read_mxcsr
	.def	meta_execution_context_read_mxcsr;	.scl	2;	.type	32;	.endef
	.p2align 4
meta_execution_context_read_mxcsr:
	subq	$8, %rsp
	stmxcsr	(%rsp)
	movl	(%rsp), %eax
	addq	$8, %rsp
	ret

# void meta_execution_context_write_mxcsr(uint32_t);
	.globl	meta_execution_context_write_mxcsr
	.def	meta_execution_context_write_mxcsr;	.scl	2;	.type	32;	.endef
	.p2align 4
meta_execution_context_write_mxcsr:
	subq	$8, %rsp
	movl	%ecx, (%rsp)
	ldmxcsr	(%rsp)
	addq	$8, %rsp
	ret

# uint16_t meta_execution_context_read_fpucw(void);
	.globl	meta_execution_context_read_fpucw
	.def	meta_execution_context_read_fpucw;	.scl	2;	.type	32;	.endef
	.p2align 4
meta_execution_context_read_fpucw:
	subq	$8, %rsp
	fnstcw	(%rsp)
	movzwl	(%rsp), %eax
	addq	$8, %rsp
	ret

# void meta_execution_context_write_fpucw(uint16_t);
	.globl	meta_execution_context_write_fpucw
	.def	meta_execution_context_write_fpucw;	.scl	2;	.type	32;	.endef
	.p2align 4
meta_execution_context_write_fpucw:
	subq	$8, %rsp
	movw	%cx, (%rsp)
	fldcw	(%rsp)
	addq	$8, %rsp
	ret
