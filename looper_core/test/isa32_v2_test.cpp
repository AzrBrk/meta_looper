#include "meta_isa32_v2.hpp"

using namespace meta_isa32;

// ---- encoding round-trip ----
constexpr u32 m = mov_imm(reg::r1, 42);
static_assert(family_of(m) == fam_mov);
static_assert(dst_of(m) == reg::r1);
static_assert(!mode_of(m));
static_assert(imm_of(m) == 42);

constexpr u32 a = arm(reg::r2, 300, 5);
static_assert(family_of(a) == fam_arm);
static_assert(dst_of(a) == reg::r2);
static_assert((imm_of(a) & 0x1FFFu) == 300);
static_assert(((imm_of(a) >> 13) & 7u) == 5);

constexpr u32 cr = cmp_reg(reg::r1, reg::r3);
static_assert(family_of(cr) == fam_cmp);
static_assert(mode_of(cr));
static_assert(dst_of(cr) == reg::r1);
static_assert(src_of(cr) == reg::r3);

constexpr u32 q = query(reg::r0, 0x01);
static_assert(family_of(q) == fam_query);
static_assert(dst_of(q) == reg::r0);
static_assert(imm_of(q) == 0x01);

// ---- register file ----
constexpr u64 f0 = 0;
constexpr u64 f1 = write_reg(f0, reg::r1, 1234);
static_assert(read_reg(f1, reg::r1) == 1234);
static_assert(read_reg(f1, reg::r2) == 0);
constexpr u64 f2 = with_r0(f1, 0x01, 0x80);
static_assert(gates_of(f2) == 0x01);
static_assert(ctrl_of(f2) == 0x80);
static_assert(read_reg(f2, reg::r1) == 1234);  // untouched

// ---- compile / word_at ----
constexpr auto p = compile<mov_imm(reg::r1, 7), add_imm(reg::r1, 3),
                           cmp_imm(reg::r1, 10)>();
static_assert(decltype(p)::segment_count == 2);
static_assert(word_at<0>(p) == mov_imm(reg::r1, 7));
static_assert(word_at<1>(p) == add_imm(reg::r1, 3));
static_assert(word_at<2>(p) == cmp_imm(reg::r1, 10));

// One u64 segment holds two words: low half = word 0, high half = word 1.
static_assert((p.read(0) & 0xFFFF'FFFFull) == u64{mov_imm(reg::r1, 7)});
static_assert((p.read(0) >> 32) == u64{add_imm(reg::r1, 3)});

int main() { return 0; }
