# assemble/meta_execution_context_aapcs64.s -- AArch64 AAPCS64 context switch (GNU as, UAL)
#
# Why a file instead of a header block/naked function: GCC's AArch64 backend
# ignores __attribute__((naked)) (it warns and still emits a prologue), and a
# compiler-generated prologue would corrupt the switch. Assembly in its own
# file is independent of the compiler's naked support and is auditable.
#
# void meta_execution_context_swap(std::byte* from_frame,
#                                  std::byte* to_frame);
#   Argument registers (AAPCS64): x0 = from, x1 = to.
#   Nonvolatile: x19..x29, x30 (LR), d8..d15, FPCR, FPSR, SP.
#   x18 is the platform register: its frame slot exists (aapcs64_gpr_state
#   starts at x18) but it is neither saved nor restored.
#
# Frame offsets follow meta_abi::aapcs64, pinned by the static_asserts in
# meta_execution_context.hpp / meta_abi_range.hpp:
#
#   +0    GPR block x18..x30   (x19 is at +8, x30/LR slot at +96)
#   +112  FP block d8..d15 (112..175), FPCR @176, FPSR @180
#   +192  saved SP
#   +200  resume PC (the call's LR is stored in this independent slot and every
#         restore jumps through it with `br`, so the initial entry trampoline
#         and every later resume take the same path)
#
# No unwind information on purpose: the frame stops being on the current stack
# once SP is swapped. Contract: exceptions never cross swap_context.

	.text
	.p2align	2
	.globl	meta_execution_context_swap
	.type	meta_execution_context_swap, %function
meta_execution_context_swap:
	stp	x19, x20, [x0, #8]
	stp	x21, x22, [x0, #24]
	stp	x23, x24, [x0, #40]
	stp	x25, x26, [x0, #56]
	stp	x27, x28, [x0, #72]
	str	x29, [x0, #88]
	str	x30, [x0, #200]
	stp	d8, d9, [x0, #112]
	stp	d10, d11, [x0, #128]
	stp	d12, d13, [x0, #144]
	stp	d14, d15, [x0, #160]
	mrs	x2, fpcr
	str	w2, [x0, #176]
	mrs	x3, fpsr
	str	w3, [x0, #180]
	mov	x2, sp
	str	x2, [x0, #192]
	ldr	x16, [x1, #200]
	ldp	d8, d9, [x1, #112]
	ldp	d10, d11, [x1, #128]
	ldp	d12, d13, [x1, #144]
	ldp	d14, d15, [x1, #160]
	ldr	w2, [x1, #176]
	msr	fpcr, x2
	ldr	w2, [x1, #180]
	msr	fpsr, x2
	ldp	x19, x20, [x1, #8]
	ldp	x21, x22, [x1, #24]
	ldp	x23, x24, [x1, #40]
	ldp	x25, x26, [x1, #56]
	ldp	x27, x28, [x1, #72]
	ldr	x29, [x1, #88]
	ldr	x30, [x1, #96]
	ldr	x2, [x1, #192]
	mov	sp, x2
	br	x16
	.size	meta_execution_context_swap, .-meta_execution_context_swap
	.section .note.GNU-stack,"",%progbits
