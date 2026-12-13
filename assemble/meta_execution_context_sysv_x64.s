# assemble/meta_execution_context_sysv_x64.s -- SysV x86-64 context switch (GNU as, AT&T)
#
# Why a file instead of a naked function in the header: GCC honours
# __attribute__((naked)) on some targets/versions and silently ignores it on
# others (its AArch64 backend ignores it, and older x86 revisions warn and
# still emit a prologue). A compiler-generated prologue/epilogue would corrupt
# the switch, so the implementation lives in assembly where the compiler
# cannot touch it.
#
# void meta_execution_context_swap(std::byte* from_frame,
#                                  std::byte* to_frame);
#   Argument registers (SysV): rdi = from, rsi = to.
#   Volatile    : rax rcx rdx rsi rdi r8 r9 r10 r11, xmm0..xmm15
#   Nonvolatile : rbx rbp r12 r13 r14 r15, rsp, MXCSR control bits, x87 CW
#
# Frame offsets relative to frame() are pinned by the static_asserts in
# meta_execution_context.hpp / meta_abi_range.hpp (meta_abi::sysv_x64):
#
#   +16  mxcsr           +20  x87 control word
#   +32  rbx  +40 rbp  +48 r12  +56 r13  +64 r14  +72 r15
#   +80  saved rsp       (points at the return address the resumed context rets to)
#
# There is deliberately no unwind information: after the stack pointer is
# swapped, this frame is no longer on the current stack, so describing it would
# describe a frame that does not exist. The contract is the same as
# meta_abi_range.md: exceptions never cross swap_context (fiber_control::run
# catches on the fiber stack and rethrows at the resumer).

	.text
	.p2align	4
	.globl	meta_execution_context_swap
	.type	meta_execution_context_swap, @function
meta_execution_context_swap:
	movq	%rbx, 32(%rdi)
	movq	%rbp, 40(%rdi)
	movq	%r12, 48(%rdi)
	movq	%r13, 56(%rdi)
	movq	%r14, 64(%rdi)
	movq	%r15, 72(%rdi)
	stmxcsr	16(%rdi)
	fnstcw	20(%rdi)
	movq	%rsp, 80(%rdi)
	movq	80(%rsi), %rax
	ldmxcsr	16(%rsi)
	fldcw	20(%rsi)
	movq	32(%rsi), %rbx
	movq	40(%rsi), %rbp
	movq	48(%rsi), %r12
	movq	56(%rsi), %r13
	movq	64(%rsi), %r14
	movq	72(%rsi), %r15
	movq	%rax, %rsp
	ret
	.size	meta_execution_context_swap, .-meta_execution_context_swap
	.section .note.GNU-stack,"",@progbits
