#pragma once

// ============================================================================
// meta_isa32 v2 -- a register/port machine.
//
// Every MSO owns a 64-bit register file, addressed as four 16-bit registers:
//   r0 = GATES[7:0] + CTRL[15:8]
//   r1 = POS
//   r2 = TIMER0 (count 13 | target 3)
//   r3 = TIMER1
//
// Ports are address-mapped endpoints on the hub wire:
//   p0 = UFCO, p1 = condition, p2 = sub-condition
// The condition code register %cc is set by CMP and read by conditional ops.
//
// Instruction word (32 bits):
//   [31:28] FAMILY  [27:25] DST  [24:22] SRC  [21] MODE  [20:0] IMM
//   MODE = 0: IMM is the operand; MODE = 1: SRC is the operand register.
//
// Execution is class-split: only port instructions (IN/OUT/ADV/INIT/RECV)
// touch the two MSOs; the rest are pure register/looper-word operations.
//
// The instruction image is a segment_bank: one u64 segment holds two words, so
// the program's *type* carries only the segment count.
// ============================================================================

#include <cstddef>
#include <cstdint>

#include "meta_segment_bank.hpp"

namespace meta_isa32 {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

// ===== register addresses (3 bits) =====
namespace reg {
inline constexpr u8 r0 = 0;
inline constexpr u8 r1 = 1;
inline constexpr u8 r2 = 2;
inline constexpr u8 r3 = 3;
inline constexpr u8 p0 = 4;  // UFCO
inline constexpr u8 p1 = 5;  // condition
inline constexpr u8 p2 = 6;  // sub-condition
inline constexpr u8 cc = 7;  // condition code
}  // namespace reg

constexpr bool is_port(u8 r) noexcept { return r >= reg::p0 && r <= reg::p2; }

// All-ones when b, zero otherwise (no ternary).
constexpr u64 bmask(bool b) noexcept { return u64{0} - u64{b}; }

// A program element: an encoded 32-bit word carrying its own value.
template <u32 Encoded>
struct instr {
  static constexpr u32 value = Encoded;
};

// ===== r0: GATES low byte, CTRL high byte =====
namespace g {
inline constexpr u8 gen     = u8{1} << 0;
inline constexpr u8 rec     = u8{1} << 1;
inline constexpr u8 finish  = u8{1} << 2;
inline constexpr u8 fwd     = u8{1} << 3;
inline constexpr u8 consume = u8{1} << 4;
inline constexpr u8 init    = u8{1} << 5;
inline constexpr u8 obs     = u8{1} << 6;
inline constexpr u8 cont    = u8{1} << 7;
inline constexpr u8 defaults = cont | obs | gen | rec | fwd | consume;
inline constexpr u8 stop_mask = cont | rec | gen;
}  // namespace g

namespace ctrl {
inline constexpr u8 cont       = u8{1} << 0;
inline constexpr u8 finish     = u8{1} << 1;
inline constexpr u8 fwd        = u8{1} << 2;
inline constexpr u8 obs        = u8{1} << 3;
inline constexpr u8 consume    = u8{1} << 4;
inline constexpr u8 window_sh  = 5;
inline constexpr u8 window_mask = u8{3} << window_sh;
}  // namespace ctrl

// ===== register-file access =====
constexpr u16 read_reg(u64 file, u8 r) noexcept {
  return static_cast<u16>((file >> (16u * r)) & 0xFFFFu);
}
constexpr u64 write_reg(u64 file, u8 r, u16 v) noexcept {
  const u64 mask = u64{0xFFFF} << (16u * r);
  return (file & ~mask) | (u64{v} << (16u * r));
}
constexpr u8 gates_of(u64 file) noexcept {
  return static_cast<u8>(read_reg(file, reg::r0) & 0xFFu);
}
constexpr u8 ctrl_of(u64 file) noexcept {
  return static_cast<u8>(read_reg(file, reg::r0) >> 8);
}
constexpr u64 with_r0(u64 file, u8 gates, u8 c) noexcept {
  return write_reg(file, reg::r0,
                   static_cast<u16>(u16{gates} | (u16{c} << 8)));
}

// ===== families =====
inline constexpr u8 fam_nop        = 0;
inline constexpr u8 fam_mov        = 1;
inline constexpr u8 fam_add        = 2;
inline constexpr u8 fam_sub        = 3;
inline constexpr u8 fam_cmp        = 4;
inline constexpr u8 fam_set_gates  = 5;
inline constexpr u8 fam_arm        = 6;
inline constexpr u8 fam_in         = 7;   // dst <- port(src).field(imm)
inline constexpr u8 fam_out        = 8;   // port(dst).field(imm) <- src
inline constexpr u8 fam_adv        = 9;   // port(dst)
inline constexpr u8 fam_init       = 10;  // port(dst)
inline constexpr u8 fam_recv       = 11;  // port(dst)
inline constexpr u8 fam_query      = 12;  // dst <- reply(bitmap=imm)
inline constexpr u8 fam_finish     = 13;
inline constexpr u8 fam_stop       = 14;
inline constexpr u8 fam_ext        = 15;

// ===== encode / decode =====
constexpr u32 encode(u8 family, u8 dst, u8 src, bool mode, u32 imm) noexcept {
  return (u32{family} << 28) | (u32{dst & 7u} << 25) |
         (u32{src & 7u} << 22) | (u32{mode} << 21) | (imm & 0x1F'FFFFu);
}
constexpr u8 family_of(u32 i) noexcept { return static_cast<u8>((i >> 28) & 0xFu); }
constexpr u8 dst_of(u32 i) noexcept { return static_cast<u8>((i >> 25) & 7u); }
constexpr u8 src_of(u32 i) noexcept { return static_cast<u8>((i >> 22) & 7u); }
constexpr bool mode_of(u32 i) noexcept { return ((i >> 21) & 1u) != 0; }
constexpr u32 imm_of(u32 i) noexcept { return i & 0x1F'FFFFu; }

// ===== constructors =====
constexpr u32 nop() noexcept { return encode(fam_nop, 0, 0, false, 0); }
constexpr u32 mov_imm(u8 dst, u32 imm) noexcept { return encode(fam_mov, dst, 0, false, imm); }
constexpr u32 mov_reg(u8 dst, u8 src) noexcept { return encode(fam_mov, dst, src, true, 0); }
constexpr u32 add_imm(u8 dst, u32 imm) noexcept { return encode(fam_add, dst, 0, false, imm); }
constexpr u32 add_reg(u8 dst, u8 src) noexcept { return encode(fam_add, dst, src, true, 0); }
constexpr u32 sub_imm(u8 dst, u32 imm) noexcept { return encode(fam_sub, dst, 0, false, imm); }
constexpr u32 cmp_imm(u8 dst, u32 imm) noexcept { return encode(fam_cmp, dst, 0, false, imm); }
constexpr u32 cmp_reg(u8 dst, u8 src) noexcept { return encode(fam_cmp, dst, src, true, 0); }
constexpr u32 set_gates(u8 g) noexcept { return encode(fam_set_gates, reg::r0, 0, false, g); }
constexpr u32 arm(u8 timer, u16 count, u8 target) noexcept {
  return encode(fam_arm, timer, 0, false,
                (u32{count} & 0x1FFFu) | (u32{target & 7u} << 13));
}
constexpr u32 in(u8 dst, u8 port, u32 field = 0) noexcept {
  return encode(fam_in, dst, port, false, field);
}
constexpr u32 out(u8 port, u8 src, u32 field = 0) noexcept {
  return encode(fam_out, port, src, false, field);
}
constexpr u32 adv(u8 port) noexcept { return encode(fam_adv, port, 0, false, 0); }
constexpr u32 init(u8 port) noexcept { return encode(fam_init, port, 0, false, 0); }
constexpr u32 recv(u8 port) noexcept { return encode(fam_recv, port, 0, false, 0); }
constexpr u32 query(u8 dst, u8 bitmap) noexcept {
  return encode(fam_query, dst, 0, false, bitmap);
}
constexpr u32 finish() noexcept { return encode(fam_finish, 0, 0, false, 0); }
constexpr u32 stop() noexcept { return encode(fam_stop, 0, 0, false, 0); }

// ===== compile: words -> instruction image =====
template <u32... Words>
consteval auto compile() {
  constexpr std::size_t count = sizeof...(Words);
  constexpr std::size_t segs = count == 0 ? 1 : (count + 1) / 2;
  meta_objects::meta_op_bits::segment_bank<segs, u64> bank{};
  constexpr u32 words[count == 0 ? 1 : count] = {Words...};
  for (std::size_t i = 0; i < count; ++i) {
    bank.write(i / 2, bank.read(i / 2) | (u64{words[i]} << (32u * (i % 2))));
  }
  return bank;
}

template <std::size_t I, class Bank>
constexpr u32 word_at(Bank bank) noexcept {
  return static_cast<u32>(bank.read(I / 2) >> (32u * (I % 2)));
}

}  // namespace meta_isa32
