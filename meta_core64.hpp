#pragma once

// ============================================================================
// meta_core64: the 64-bit control plane, single-register edition.
//
// Two words, no class-type 128-bit value, no composite values:
//   looper word : GATES(8) WINDOW(2) TARGET0(3) TARGET1(3) T0C(8) T1C(8)
//                 POS(16) FLAGS(8) TYPE(3) EXT(1) FUEL(4)
//   user word   : MAIL(16) USER(48)
//
// Hard rule (deliberate, readability is the casualty): every value that crosses
// a function boundary is one scalar (u64/u32/u16/u8/bool). No struct, no pair,
// no tuple, and no "family + arg" parameter pairs - the instruction travels as
// one u16 MAIL and is unpacked with shifts.
//
// decode() returns ONE packed u64 instead of a struct:
//   bits 0..7   gates
//   bits 8..15  count     (f_delay_gates: keep|communicate|next_round)
//   bits 16..23 target    (f_delay_gates: stage window)
//   bits 24..31 family
//   bit  32     rebuild
//   bit  33     arm
//   bit  34     forward_direction (f_gates A8, set-only)
//   bits 40..47 reason
// Accessors are shifts/masks on that word.
// ============================================================================

#include <cstddef>
#include <cstdint>

namespace meta_core64 {

using u8  = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

// ===== mask helpers =====
constexpr u8  mask8(bool on) noexcept  { return static_cast<u8>(0 - u8{on}); }
constexpr u16 mask16(bool on) noexcept { return static_cast<u16>(0 - u16{on}); }
constexpr u64 mask64(bool on) noexcept { return 0 - u64{on}; }

constexpr u8 select8(bool c, u8 a, u8 b) noexcept {
  const u8 m = mask8(c);
  return static_cast<u8>((a & m) | (b & static_cast<u8>(~m)));
}
constexpr u16 select16(bool c, u16 a, u16 b) noexcept {
  const u16 m = mask16(c);
  return static_cast<u16>((a & m) | (b & static_cast<u16>(~m)));
}
constexpr u64 select64(bool c, u64 a, u64 b) noexcept {
  const u64 m = mask64(c);
  return (a & m) | (b & ~m);
}

// ===== looper word =====
namespace lw {
inline constexpr std::size_t gates_shift  = 0;
inline constexpr std::size_t window_shift = 8;
inline constexpr std::size_t target0_shift = 10;
inline constexpr std::size_t target1_shift = 13;
inline constexpr std::size_t t0_shift     = 16;
inline constexpr std::size_t t1_shift     = 24;
inline constexpr std::size_t pos_shift    = 32;
inline constexpr std::size_t flags_shift  = 48;

inline constexpr u64 gates_mask   = u64{0xFF} << gates_shift;
inline constexpr u64 window_mask  = u64{0b11} << window_shift;   // 2 bits (0..3)
inline constexpr u64 target0_mask = u64{0b111} << target0_shift; // 3 bits
inline constexpr u64 target1_mask = u64{0b111} << target1_shift; // 3 bits
inline constexpr u64 t0_mask      = u64{0xFF} << t0_shift;
inline constexpr u64 t1_mask      = u64{0xFF} << t1_shift;
inline constexpr u64 pos_mask     = u64{0xFFFF} << pos_shift;
inline constexpr u64 flags_mask   = u64{0xFF} << flags_shift;
inline constexpr u64 t_ready_mask = u64{1} << 56;
inline constexpr u64 t_valid_mask = u64{1} << 57;
inline constexpr u64 t_eq_mask    = u64{1} << 58;
inline constexpr u64 type_mask    = t_ready_mask | t_valid_mask | t_eq_mask;
inline constexpr u64 ext_mask     = u64{1} << 59;
inline constexpr std::size_t fuel_shift = 60;
inline constexpr u64 fuel_mask = u64{15} << fuel_shift;

constexpr bool t_ready_v(u64 w) noexcept { return (w & t_ready_mask) != 0; }
constexpr bool t_valid_v(u64 w) noexcept { return (w & t_valid_mask) != 0; }
constexpr bool t_eq_v(u64 w) noexcept { return (w & t_eq_mask) != 0; }
constexpr bool ext_v(u64 w) noexcept { return (w & ext_mask) != 0; }
constexpr u8 fuel_v(u64 w) noexcept { return static_cast<u8>(w >> fuel_shift); }
constexpr u64 with_fuel(u64 w, u8 fuel) noexcept {
  return (w & ~fuel_mask) | (u64{fuel} << fuel_shift);
}

// Flags byte (bits 48..55). Stream-owned bits stay at the low edge so the
// remaining bits form one contiguous field.
inline constexpr u16 pos_max          = 0xFFFF;
inline constexpr u8  forward_direction = u8{1} << 6;
inline constexpr u8  forward_direction_bit = forward_direction;
inline constexpr u8  pop_gen = u8{1} << 7;

constexpr u64 make(u8 gates_v, u8 window_v, u8 t0_v, u8 t1_v, u16 pos_v) noexcept {
  return (u64{gates_v} << gates_shift) | (u64{window_v} << window_shift) |
         (u64{t0_v} << t0_shift) | (u64{t1_v} << t1_shift) |
         (u64{pos_v} << pos_shift);
}
constexpr u8  gates_v(u64 w)  noexcept { return static_cast<u8>(w & gates_mask); }
constexpr u8  window_v(u64 w) noexcept { return static_cast<u8>((w >> window_shift) & 0b11); }
constexpr u8  target0_v(u64 w) noexcept { return static_cast<u8>((w >> target0_shift) & 0b111); }
constexpr u8  target1_v(u64 w) noexcept { return static_cast<u8>((w >> target1_shift) & 0b111); }
constexpr u8  t0_v(u64 w)     noexcept { return static_cast<u8>((w >> t0_shift) & 0xFF); }
constexpr u8  t1_v(u64 w)     noexcept { return static_cast<u8>((w >> t1_shift) & 0xFF); }
constexpr u16 pos_v(u64 w)    noexcept { return static_cast<u16>((w >> pos_shift) & 0xFFFF); }
constexpr u8  flags_v(u64 w)  noexcept { return static_cast<u8>((w >> flags_shift) & 0xFF); }

constexpr u64 with_gates(u64 w, u8 g) noexcept {
  return (w & ~gates_mask) | (u64{g} << gates_shift);
}
constexpr u64 with_window(u64 w, u8 win) noexcept {
  return (w & ~window_mask) | (u64{win} << window_shift);
}
constexpr u64 with_target0(u64 w, u8 t) noexcept {
  return (w & ~target0_mask) | (u64{t} << target0_shift);
}
constexpr u64 with_target1(u64 w, u8 t) noexcept {
  return (w & ~target1_mask) | (u64{t} << target1_shift);
}
constexpr u64 with_pos(u64 w, u16 p) noexcept {
  return (w & ~pos_mask) | ((u64{p} & 0xFFFF) << pos_shift);
}
constexpr u64 with_flags(u64 w, u8 f) noexcept {
  return (w & ~flags_mask) | (u64{f} << flags_shift);
}
constexpr u64 with_flag(u64 w, u8 bit, bool on) noexcept {
  const u64 m = 0 - u64{on};
  const u64 b = (u64{bit} << flags_shift) & flags_mask;
  return (w & ~b) | (b & m);
}
constexpr u64 set_flag(u64 w, u8 bit) noexcept {
  return w | ((u64{bit} << flags_shift) & flags_mask);
}
constexpr bool flag_v(u64 w, u8 bit) noexcept {
  return (flags_v(w) & bit) != 0;
}
constexpr u64 with_t0(u64 w, u8 c) noexcept {
  return (w & ~t0_mask) | (u64{c} << t0_shift);
}
constexpr u64 with_t1(u64 w, u8 c) noexcept {
  return (w & ~t1_mask) | (u64{c} << t1_shift);
}

// Only GATES may change; WINDOW / timers / POS come back from the looper's own
// snapshot, so a stray write cannot accumulate.
constexpr u64 restore_owned(u64 before, u64 after) noexcept {
  return (after & gates_mask) | (before & ~gates_mask);
}
}  // namespace lw

// ===== gates (positive polarity; OBS replaces the old G_NOT_SKIP) =====
namespace gates {
inline constexpr u8 cont    = u8{1} << 0;
inline constexpr u8 rec     = u8{1} << 1;
inline constexpr u8 gen     = u8{1} << 2;
inline constexpr u8 obs     = u8{1} << 3;
inline constexpr u8 finish  = u8{1} << 4;
inline constexpr u8 fwd     = u8{1} << 5;
inline constexpr u8 init    = u8{1} << 6;
inline constexpr u8 consume = u8{1} << 7;

inline constexpr u8 defaults = cont | rec | gen | obs | consume;
inline constexpr u8 mask_all = 0xFF;
inline constexpr u8 stop_mask = cont | rec | gen;

constexpr bool consistent(u8 g) noexcept {
  return ((g & (rec | gen)) == 0) | ((g & cont) != 0);
}
constexpr u8 reason_for(u8 g) noexcept {
  const bool needs_cont = (g & (rec | gen)) != 0;
  const bool has_cont = (g & cont) != 0;
  const u8 culprit = select8((g & rec) != 0, 1, 2);   // reason_rec / reason_gen
  return select8(needs_cont, select8(has_cont, 0, culprit), 0);
}
}  // namespace gates

// ===== value-plane decisions a callback may return =====
// skip / yield only say "keep going"; stop says "end the walk here". Whether a
// round is observed at all is decided by the gates (OBS), not by these tags.
namespace control {
struct skip_t {};
struct yield_t {};
struct stop_t {};
constexpr skip_t  skip()  noexcept { return {}; }
constexpr yield_t yield() noexcept { return {}; }
constexpr stop_t  stop()  noexcept { return {}; }
}  // namespace control

// ===== user word =====
namespace uw {
inline constexpr std::size_t mail_shift = 0;
inline constexpr std::size_t user_shift = 16;
inline constexpr u64 mail_mask = u64{0xFFFF};
inline constexpr u64 user_mask = ~mail_mask;
inline constexpr u64 user_bits = 0xFFFF'FFFF'FFFF;   // 48 bits

constexpr u64 make(u16 mail_v, u64 user48) noexcept {
  return (u64{mail_v} << mail_shift) | ((user48 & user_bits) << user_shift);
}
constexpr u16 mail_v(u64 w) noexcept { return static_cast<u16>(w & mail_mask); }
constexpr u64 user_v(u64 w) noexcept { return (w >> user_shift) & user_bits; }
constexpr u64 with_mail(u64 w, u16 m) noexcept {
  return (w & ~mail_mask) | (u64{m} << mail_shift);
}
constexpr u64 with_user(u64 w, u64 u) noexcept {
  return (w & mail_mask) | ((u & user_bits) << user_shift);
}
}  // namespace uw

// ===== internal register word X =====
// X is not part of the window Fn protocol. It is carried by the looper beside
// L/U and memory; the current MOVSB/LDIW instructions manipulate it. It is
// exposed here as eight 8-bit registers or four 16-bit H/L pairs:
//   r0..r7 = X[0..7] bytes, R0={H:r1,L:r0}, ..., R3={H:r7,L:r6}
namespace xw {
inline constexpr unsigned byte_count = 8;
inline constexpr unsigned word_count = 4;
inline constexpr u64 byte_mask = 0xFF;

// MOVSB's fixed byte-register roles.
inline constexpr unsigned src_byte = 0;
inline constexpr unsigned dst_byte = 1;
inline constexpr unsigned count_byte = 2;
inline constexpr unsigned flags_byte = 3;
inline constexpr u8 direction_bit = u8{1} << 0;
inline constexpr u8 count_high_bit = u8{1} << 1;

constexpr u8 byte_v(u64 x, unsigned index) noexcept {
  return static_cast<u8>((x >> (index * 8)) & byte_mask);
}
constexpr u64 with_byte(u64 x, unsigned index, u8 value) noexcept {
  const u64 mask = byte_mask << (index * 8);
  return (x & ~mask) | (u64{value} << (index * 8));
}
constexpr u16 word_v(u64 x, unsigned index) noexcept {
  return static_cast<u16>((x >> (index * 16)) & 0xFFFF);
}
constexpr u64 with_word(u64 x, unsigned index, u16 value) noexcept {
  const u64 mask = u64{0xFFFF} << (index * 16);
  return (x & ~mask) | (u64{value} << (index * 16));
}
constexpr bool movsb_direction(u64 x) noexcept {
  return (byte_v(x, flags_byte) & direction_bit) != 0;
}
constexpr unsigned movsb_count(u64 x) noexcept {
  return unsigned{byte_v(x, count_byte)} |
         (unsigned{(byte_v(x, flags_byte) & count_high_bit) != 0} << 8);
}
constexpr u64 with_movsb_count(u64 x, unsigned count) noexcept {
  const u8 old_flags = byte_v(x, flags_byte);
  const u8 flags = static_cast<u8>((old_flags & ~count_high_bit) |
                                   ((count >> 8) != 0 ? count_high_bit : 0));
  const u64 with_count = with_byte(x, count_byte, static_cast<u8>(count));
  return with_byte(with_count, flags_byte, flags);
}
}  // namespace xw

// ===== ISA: everything takes the one u16 MAIL =====
namespace isa {
inline constexpr u8 f_nop       = 0;
inline constexpr u8 f_gates     = 1;
inline constexpr u8 f_timer     = 2;
inline constexpr u8 f_gates_arm = 3;
inline constexpr u8 f_ack       = 4;
inline constexpr u8 f_delay_gates = 5;
inline constexpr u8 f_ext_first = 6;
inline constexpr u8 f_ext = f_ext_first;
inline constexpr u8 f_ext_mem = 7;
inline constexpr u8 x_uplcmpt = 0;
inline constexpr u8 x_cmpt = 1;
inline constexpr u8 x_clrcmpt = 2;
inline constexpr u8 x_pop_gen = 3;
inline constexpr u8 x_ldiw = 4;
inline constexpr u8 x_movsb = 5;
inline constexpr u8 x_movsb_batch = 6;
inline constexpr u8 x_mem_sel = 20;  // FAMILY 6 opcode used by MEM.SEL

// EXT.MEM (FAMILY 7):
//   bits 3..4   operation (SET/OR/AND/XOR)
//   bits 5..6   width code (0..3 -> 8/16/32/64 bits)
//   bits 7..11  segment (0..31)
//   bits 12..14 byte offset within the segment (0..7)
//   bit 15      MORE
// MEM.SEL stays in FAMILY 6 (opcode 20) with a 5-bit segment operand.
inline constexpr u8 mem_op_set = 0;
inline constexpr u8 mem_op_or = 1;
inline constexpr u8 mem_op_and = 2;
inline constexpr u8 mem_op_xor = 3;
inline constexpr std::size_t mem_op_shift = 3;
inline constexpr std::size_t mem_width_shift = 5;
inline constexpr std::size_t mem_segment_shift = 7;
inline constexpr std::size_t mem_offset_shift = 12;

enum class mem_width : u8 { bits8 = 0, bits16 = 1, bits32 = 2, bits64 = 3 };

inline constexpr u8 reason_ok    = 0;
inline constexpr u8 reason_rec   = 1;
inline constexpr u8 reason_gen   = 2;
inline constexpr u8 reason_timer = 3;

inline constexpr std::size_t d_gates_shift   = 0;
inline constexpr std::size_t d_count_shift   = 8;
inline constexpr std::size_t d_target_shift  = 16;
inline constexpr std::size_t d_family_shift  = 24;
inline constexpr std::size_t d_rebuild_shift = 32;
inline constexpr std::size_t d_arm_shift     = 33;
inline constexpr std::size_t d_direction_shift = 34;
inline constexpr std::size_t d_reason_shift  = 40;

// f_gates ARG: A0..A7 gates, A8 = set forward_direction (set-only), A9..A12 = 0.
inline constexpr std::size_t g_args_shift = 8;
inline constexpr std::size_t g_direction_shift = 8;

constexpr u16 encode(u8 family, u16 arg) noexcept {
  return static_cast<u16>((u16{family} & 0x7) | (u16{arg} << 3));
}
constexpr u8  family_of(u16 m) noexcept { return static_cast<u8>(m & 0x7); }
constexpr u16 arg_of(u16 m) noexcept { return static_cast<u16>(m >> 3); }

constexpr bool is_nop(u16 m)   noexcept { return family_of(m) == f_nop; }
constexpr bool is_gates(u16 m) noexcept { return family_of(m) == f_gates; }
constexpr bool is_timer(u16 m) noexcept { return family_of(m) == f_timer; }
constexpr bool is_ga(u16 m)    noexcept { return family_of(m) == f_gates_arm; }
constexpr bool is_ack(u16 m)   noexcept { return family_of(m) == f_ack; }
constexpr bool is_delay(u16 m) noexcept { return family_of(m) == f_delay_gates; }

// EXT (FAMILY 6): opcode(5), operand(7), MORE(1). EXT.MEM is FAMILY 7.
constexpr bool is_ext_type(u16 m) noexcept { return family_of(m) == f_ext; }
constexpr bool is_ext_mem(u16 m) noexcept { return family_of(m) == f_ext_mem; }
constexpr bool is_ext(u16 m) noexcept {
  return is_ext_type(m) || is_ext_mem(m);
}
constexpr u8 opcode(u16 m) noexcept { return static_cast<u8>(arg_of(m) & 31); }
constexpr bool more(u16 m) noexcept { return is_ext(m) && (m & 0x8000) != 0; }
constexpr u16 ext(u8 op, bool next = false) noexcept {
  return encode(f_ext, static_cast<u16>(op | (u16{next} << 12)));
}

constexpr u8 mem_op(u16 m) noexcept {
  return static_cast<u8>((m >> mem_op_shift) & 0x3);
}
constexpr u8 mem_width_code(u16 m) noexcept {
  return static_cast<u8>((m >> mem_width_shift) & 0x3);
}
constexpr bool is_mem_sel(u16 m) noexcept {
  return is_ext_type(m) && opcode(m) == x_mem_sel;
}
constexpr bool is_ldiw(u16 m) noexcept {
  return is_ext_type(m) && opcode(m) == x_ldiw;
}
constexpr bool is_movsb(u16 m) noexcept {
  return is_ext_type(m) &&
         (opcode(m) == x_movsb || opcode(m) == x_movsb_batch);
}
// LDIW is a two-word instruction: the prefix carries imm[6:0] in its operand;
// the following payload word is data (not a MAIL instruction).
constexpr u8 ldiw_imm_low(u16 m) noexcept {
  return static_cast<u8>((m >> 8) & 0x7F);
}
constexpr u16 ldiw_payload_imm_high(u16 payload) noexcept {
  return static_cast<u16>(payload & 0x1FF);
}
constexpr u8 ldiw_payload_reg(u16 payload) noexcept {
  return static_cast<u8>((payload >> 9) & 0x3);
}
constexpr bool ldiw_payload_valid(u16 payload) noexcept {
  return (payload & 0xF800) == 0;
}
constexpr u8 mem_segment(u16 m) noexcept {
  return is_mem_sel(m)
      ? static_cast<u8>((m >> 8) & 0x1F)
      : static_cast<u8>((m >> mem_segment_shift) & 0x1F);
}
constexpr u8 mem_offset(u16 m) noexcept {
  return static_cast<u8>((m >> mem_offset_shift) & 0x7);
}
constexpr u8 mem_width_bits(u8 code) noexcept {
  return static_cast<u8>(8u << (code & 0x3));
}
constexpr u64 mem_mask(u8 width_code) noexcept {
  return ~u64{0} >> (64 - mem_width_bits(width_code));
}
constexpr bool mem_field_valid(u8 width_code, u8 offset) noexcept {
  return static_cast<unsigned>(offset) * 8u + mem_width_bits(width_code) <= 64u;
}
constexpr bool is_mem(u16 m) noexcept { return is_ext_mem(m); }
// op_index: 0 SET, 1 OR, 2 AND, 3 XOR; width_code 0..3 -> 8/16/32/64 bits;
// offset is a byte offset 0..7 inside the target section.
constexpr u16 mem_ext(u8 op_index, u8 width_code, u8 segment, u8 offset,
                      bool next = false) noexcept {
  return encode(f_ext_mem, static_cast<u16>(
      static_cast<u16>(op_index & 0x3) |
      static_cast<u16>(static_cast<u16>(width_code & 0x3) << 2) |
      static_cast<u16>(static_cast<u16>(segment & 0x1F) << 4) |
      static_cast<u16>(static_cast<u16>(offset & 0x7) << 9) |
      static_cast<u16>(u16{next} << 12)));
}
constexpr u16 mem_sel_ext(u8 segment, bool next = false) noexcept {
  return encode(f_ext, static_cast<u16>(
      u16{x_mem_sel} |
      static_cast<u16>(static_cast<u16>(segment & 0x1F) << 5) |
      static_cast<u16>(u16{next} << 12)));
}

constexpr u16 gates_mail(u8 g, bool set_direction = false) noexcept {
  return encode(f_gates, static_cast<u16>(u16{g} |
                (u16{set_direction} << g_direction_shift)));
}
constexpr bool gates_sets_direction(u16 m) noexcept {
  return is_gates(m) && (((arg_of(m) >> g_args_shift) & 1) != 0);
}

// f_delay_gates: stage a gate pulse for the current or next round.
//   ARG = stage(2) gates(8) keep(1) communicate(1) next_round(1)
// `stage` is the target window (0..3). `keep` extends the pulse to the rest of
// the round; `communicate` says whether that window still runs the handshake.
// The instruction is decoded structurally (rebuild with the staged gates), so
// `apply` needs no extra branch; the loop layer decides WHEN to apply it.
inline constexpr std::size_t dg_stage_shift = 0;
inline constexpr std::size_t dg_gates_shift = 2;
inline constexpr std::size_t dg_keep_shift  = 10;
inline constexpr std::size_t dg_com_shift   = 11;
inline constexpr std::size_t dg_round_shift = 12;

enum class delay_scope : u8 { this_round, next_round };

constexpr u16 delay(u8 stage, u8 gate_byte, bool keep, bool communicate,
                    delay_scope scope = delay_scope::this_round) noexcept {
  return encode(f_delay_gates,
                static_cast<u16>((u16{stage} & 0x3) |
                                 (u16{gate_byte} << dg_gates_shift) |
                                 (u16{keep} << dg_keep_shift) |
                                 (u16{communicate} << dg_com_shift) |
                                 (u16{scope == delay_scope::next_round} << dg_round_shift)));
}
constexpr u8 delay_stage(u16 m) noexcept {
  return static_cast<u8>((arg_of(m) >> dg_stage_shift) & 0x3);
}
constexpr u8 delay_gates(u16 m) noexcept {
  return static_cast<u8>((arg_of(m) >> dg_gates_shift) & 0xFF);
}
constexpr bool delay_keep(u16 m) noexcept {
  return ((arg_of(m) >> dg_keep_shift) & 1) != 0;
}
constexpr bool delay_communicate(u16 m) noexcept {
  return ((arg_of(m) >> dg_com_shift) & 1) != 0;
}
constexpr bool delay_next_round(u16 m) noexcept {
  return is_delay(m) && ((arg_of(m) >> dg_round_shift) & 1) != 0;
}
constexpr u16 delay_local(u16 m) noexcept {
  return static_cast<u16>(m & ~(u16{1} << (3 + dg_round_shift)));
}

// Pure boolean arithmetic over the whole mail word.
constexpr bool valid(u16 mail) noexcept {
  const u8 family = family_of(mail);
  const u16 arg = arg_of(mail);
  const u8 g     = static_cast<u8>(arg & 0xFF);
  const u8 cnt8  = static_cast<u8>(arg & 0xFF);
  const u8 cnt2  = static_cast<u8>((arg >> 11) & 0x3);
  const bool gates_hi_zero = (arg >> (g_args_shift + 1)) == 0;
  if (is_ext(mail)) {
    if (is_ext_mem(mail)) {
      return mem_field_valid(mem_width_code(mail), mem_offset(mail));
    }
    if (opcode(mail) == x_ldiw) return true;
    if (opcode(mail) == x_movsb || opcode(mail) == x_movsb_batch)
      return (mail & 0x7F00) == 0;
    if (opcode(mail) == x_mem_sel) return (mail & 0x6000) == 0;
    return opcode(mail) <= x_pop_gen && (mail & 0x7F00) == 0;
  }
  const bool known = family <= f_delay_gates;

  return ((!is_nop(mail)) | (arg == 0)) &
         ((!is_gates(mail)) | (gates_hi_zero & gates::consistent(g))) &
         ((!is_timer(mail)) | (cnt8 >= 1)) &
         ((!is_ga(mail)) | ((cnt2 >= 1) & gates::consistent(g))) &
         ((!is_delay(mail)) | gates::consistent(delay_gates(mail))) &
         known;
}

// One u64, bit-hacked: no struct, no per-instruction type.
// For f_delay_gates the packed word is structural: `count` carries keep(1)|
// communicate(1)|next_round(1) and `target` the stage window, so delays that differ
// in those flags get different request identities. `apply` never reads either
// (arm is 0); a next-round delay rebuilds only after it is localized.
constexpr u64 decode(u16 mail) noexcept {
  const u8 family = family_of(mail);
  const u16 arg   = arg_of(mail);
  const u8 g      = static_cast<u8>(arg & 0xFF);
  const u8 dl_g   = delay_gates(mail);
  const u8 dl_flags = static_cast<u8>((arg >> dg_keep_shift) & 0x7);

  const u8 out_gates = select8(is_nop(mail), gates::defaults,
                               select8(is_delay(mail), dl_g,
                                       select8(is_gates(mail) | is_ga(mail), g,
                                               u8{0})));
  const u8 out_count = select8(is_timer(mail), static_cast<u8>(arg & 0xFF),
                               select8(is_delay(mail), dl_flags,
                                       static_cast<u8>((arg >> 11) & 0x3)));
  const u8 out_target = select8(is_delay(mail), delay_stage(mail),
                                select8(is_timer(mail) | is_ga(mail),
                                        static_cast<u8>((arg >> 8) & 0x7),
                                        u8{0}));
  const u8 out_reason = gates::reason_for(out_gates);
  const u64 out_rebuild =
      static_cast<u64>(is_nop(mail) | is_gates(mail) | is_ga(mail) |
                       (is_delay(mail) & !delay_next_round(mail)));
  const u64 out_arm = static_cast<u64>(is_timer(mail) | is_ga(mail));
  const u64 out_dir = static_cast<u64>(gates_sets_direction(mail));

  return u64{out_gates} | (u64{out_count} << d_count_shift) |
         (u64{out_target} << d_target_shift) |
         (u64{family} << d_family_shift) |
         (out_rebuild << d_rebuild_shift) | (out_arm << d_arm_shift) |
         (out_dir << d_direction_shift) |
         (u64{out_reason} << d_reason_shift);
}

constexpr u8   d_gates_v(u64 d)  noexcept { return static_cast<u8>(d >> d_gates_shift); }
constexpr u8   d_count_v(u64 d)  noexcept { return static_cast<u8>(d >> d_count_shift); }
constexpr u8   d_target_v(u64 d) noexcept { return static_cast<u8>(d >> d_target_shift); }
constexpr u8   d_family_v(u64 d) noexcept { return static_cast<u8>(d >> d_family_shift); }
constexpr bool d_rebuild_v(u64 d) noexcept { return ((d >> d_rebuild_shift) & 1) != 0; }
constexpr bool d_arm_v(u64 d) noexcept { return ((d >> d_arm_shift) & 1) != 0; }
constexpr bool d_forward_direction_v(u64 d) noexcept {
  return ((d >> d_direction_shift) & 1) != 0;
}
constexpr u8   d_reason_v(u64 d) noexcept { return static_cast<u8>(d >> d_reason_shift); }

// ACK layout: FAMILY=f_ack, then ARG carries mirror(8) reason(2) t0(1) t1(1).
// bit 15 is reserved for an internal payload request (LDIW's second word).
inline constexpr u16 ack_payload_bit = u16{1} << 15;
constexpr u16 ack(u8 mirror, u8 reason, bool t0_active, bool t1_active,
                  bool payload = false) noexcept {
  const u32 t0 = (0u - u32{t0_active}) & (1u << 13);
  const u32 t1 = (0u - u32{t1_active}) & (1u << 14);
  return static_cast<u16>(u32{f_ack} | (u32{mirror} << 3) |
                          (u32{reason} << 11) | t0 | t1 |
                          (payload ? u32{ack_payload_bit} : u32{0}));
}
constexpr u8 ack_mirror(u16 m) noexcept { return static_cast<u8>((m >> 3) & 0xFF); }
constexpr u8 ack_reason(u16 m) noexcept { return static_cast<u8>((m >> 11) & 0x3); }
constexpr bool ack_t0_active(u16 m) noexcept { return ((m >> 13) & 1) != 0; }
constexpr bool ack_t1_active(u16 m) noexcept { return ((m >> 14) & 1) != 0; }
constexpr bool ack_payload(u16 m) noexcept {
  return is_ack(m) && (m & ack_payload_bit) != 0;
}

// Request identity: same key means the same request.
constexpr u32 key_of(u16 mail) noexcept {
  if (is_ext(mail)) return (u32{family_of(mail)} << 24) | mail;
  const u64 d = decode(mail);
  const u8 target_code = static_cast<u8>(
      d_target_v(d) | (static_cast<u8>(d_forward_direction_v(d)) << 7));
  return (u32{d_family_v(d)} << 24) | (u32{d_gates_v(d)} << 16) |
         (u32{target_code} << 8) | u32{d_count_v(d)};
}
}  // namespace isa

// ===== applying one instruction: one u64 in, one u64 out =====
constexpr u64 apply(u64 looper, u16 mail) noexcept {
  const u64 d = isa::decode(mail);
  const u64 rebuild = mask64(isa::d_rebuild_v(d));

  u64 out = (looper & ~(lw::gates_mask & rebuild)) |
            ((u64{isa::d_gates_v(d)} << lw::gates_shift) & (lw::gates_mask & rebuild));

  const bool arm   = isa::d_arm_v(d);
  const u8 count   = isa::d_count_v(d);
  const u8 target  = isa::d_target_v(d);   // bit index (0..7)
  const bool free0 = lw::t0_v(out) == 0;
  const bool free1 = lw::t1_v(out) == 0;
  const bool arm0  = arm & free0;
  const bool arm1  = arm & !free0 & free1;
  const u64 w0 = mask64(arm0);
  const u64 w1 = mask64(arm1);
  out = (out & ~(lw::t0_mask & w0)) |
        ((u64{count} << lw::t0_shift) & (lw::t0_mask & w0));
  out = (out & ~(lw::t1_mask & w1)) |
        ((u64{count} << lw::t1_shift) & (lw::t1_mask & w1));
  out = (out & ~(lw::target0_mask & w0)) |
        ((u64{target} << lw::target0_shift) & (lw::target0_mask & w0));
  out = (out & ~(lw::target1_mask & w1)) |
        ((u64{target} << lw::target1_shift) & (lw::target1_mask & w1));

  // Immediate suppression: a running slot clears its target gate THIS window, so
  // arming in pre_gen already suppresses the generator gate before it advances.
  const u8 g = lw::gates_v(out);
  const u8 drop0 = static_cast<u8>(select8(
      lw::t0_v(out) != 0,
      static_cast<u8>((u8{1} << lw::target0_v(out)) & ~gates::finish), u8{0}));
  const u8 drop1 = static_cast<u8>(select8(
      lw::t1_v(out) != 0,
      static_cast<u8>((u8{1} << lw::target1_v(out)) & ~gates::finish), u8{0}));
  out = lw::with_gates(out, static_cast<u8>(g & ~drop0 & ~drop1));
  // forward_direction is set-only: A8=1 sets it, A8=0 leaves it untouched.
  out |= mask64(isa::d_forward_direction_v(d)) &
         (u64{lw::forward_direction} << lw::flags_shift);
  return out;
}

// Reason this instruction would be ignored (timer slots full / gates invalid).
constexpr u8 reason_of(u64 looper, u16 mail) noexcept {
  const u64 d = isa::decode(mail);
  const bool full = (lw::t0_v(looper) != 0) & (lw::t1_v(looper) != 0);
  return select8(isa::d_arm_v(d) & full, isa::reason_timer, isa::d_reason_v(d));
}

// ===== value-plane protocol: window Fn =====
// The second callback protocol of this library. A window Fn is NOT a meta
// function (it has no `apply`), so it is checked by its own concept instead of
// `meta_function_t`; see AGENTS.md rule 9.
//
//   template <u8 Window, u64 L, u64 U, class Obj>
//   static constexpr u64 value;
//
// Obj stays unconstrained here on purpose: this layer only forwards it to the
// Fn, it never inspects it. The loop layer (meta_loop64) binds real meta
// objects and constrains them there.
namespace details {
// Structural stand-in used only to instantiate a Fn's signature check. It
// models the shape every window Fn must accept: a meta object with a payload.
struct window_probe_payload {};
struct window_probe_function {
  template <class...>
  using apply = window_probe_payload;
};
struct window_probe_object {
  template <class...>
  using meta_set = window_probe_object;
  template <class...>
  using apply = window_probe_object;
  using function = window_probe_function;
  using type = window_probe_payload;
};
}  // namespace details

template <class Fn>
concept window_fn_t = requires {
  Fn::template value<u8{0}, u64{0}, u64{0}, details::window_probe_object>;
};

// Optional memory-aware protocol: value receives the currently selected
// section's u64 as its fifth template argument. The bank itself never crosses
// this boundary; switching sections is an EXT.MEM.SEL instruction.
template <class Fn>
concept window_memory_fn_t = requires {
  Fn::template value<u8{0}, u64{0}, u64{0}, details::window_probe_object,
                     u64{0}>;
};

template <class Fn>
concept window_callable_t = window_fn_t<Fn> || window_memory_fn_t<Fn>;

// Write value hook used by EXT.MEM.SET / OR / AND / XOR. It sees the same
// selected-section u64 that `value` saw, not the target section.
template <class Fn, u64 Memory>
concept window_memory_value_fn_t = requires {
  Fn::template memory_value<u8{0}, u64{0}, u64{0},
                            details::window_probe_object, Memory>;
};

// Call a window Fn. HasMemory=false instantiates only the four-argument form;
// HasMemory=true prefers the five-argument form and falls back to four so a
// memory-less inner Fn can still be composed under a memory-aware wrapper.
template <class Fn, bool HasMemory, u64 Memory>
struct window_value_call {
  template <u8 Window, u64 L, u64 U, class Obj>
  static constexpr u64 value = [] {
    if constexpr (HasMemory) {
      if constexpr (requires {
                      Fn::template value<Window, L, U, Obj, Memory>;
                    }) {
        return Fn::template value<Window, L, U, Obj, Memory>;
      } else {
        return Fn::template value<Window, L, U, Obj>;
      }
    } else {
      return Fn::template value<Window, L, U, Obj>;
    }
  }();
};

// Four-argument view of the call for core64::communicate, whose protocol has
// no memory parameter.
template <class Fn, bool HasMemory, u64 Memory>
struct window_value_adapter {
  template <u8 Window, u64 L, u64 U, class Obj>
  static constexpr u64 value =
      window_value_call<Fn, HasMemory, Memory>::template value<Window, L, U, Obj>;
};

// ===== communicate: bounded handshake, one u64 out =====
// UFun holds the user's reaction:
//   template<u8 Window, u64 LooperWord, u64 Uword, class Obj>
//   static constexpr u64 value;
// It sees the ACK inside Uword during the exchange. The function returns the
// user's final request word; the caller applies it once with `apply`.
template <u64 L, u64 U, class Obj, window_fn_t UFun, std::size_t Fuel = 2,
          u32 PrevKey = 0xFFFF'FFFF>
consteval u64 communicate() {
  constexpr u16 mail = uw::mail_v(U);
  if constexpr (isa::is_ext(mail)) {
    // The loop owns the type register. Never negotiate an EXT a second time.
    static_assert(isa::valid(mail), "communicate: invalid EXT instruction");
    return U;
  } else if constexpr (isa::is_ack(mail)) {
    return U;
  } else {
    static_assert(isa::valid(mail),
                  "meta_core64::communicate: invalid instruction");
    constexpr u32 key = isa::key_of(mail);

    if constexpr (key == PrevKey) {
      // Same request as the previous exchange: the ACK stays inside, the caller
      // gets the request it already sent.
      return U;
    } else if constexpr (Fuel == 0) {
      static_assert(isa::is_ack(mail),
                    "communicate: the user kept sending instructions; "
                    "convergence needs a larger Fuel");
      return U;
    } else {
      // No apply here: the caller applies the final request exactly once. The
      // ACK only needs numbers that can be computed from L and the mail word.
      constexpr u64 L1 = apply(L, mail);
      constexpr u64 d = isa::decode(mail);
      constexpr u8 mirror = select8(isa::d_rebuild_v(d), isa::d_gates_v(d), u8{0});
      constexpr u16 reply = isa::ack(mirror, reason_of(L, mail),
                                     lw::t0_v(L1) != 0, lw::t1_v(L1) != 0);
      constexpr u64 U1 = uw::with_mail(U, reply);
      constexpr u64 U2 = UFun::template value<
          static_cast<u8>(lw::window_v(L1)), L1, U1, Obj>;
      if constexpr (U2 == U1) {
        return U;   // the request that produced this ACK
      } else {
        return communicate<L1, U2, Obj, UFun, Fuel - 1, key>();
      }
    }
  }
}

}  // namespace meta_core64
