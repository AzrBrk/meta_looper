#pragma once

// ============================================================================
// meta_stream64: the stream rules on top of meta_core64, plus the convenience
// constructors a user Fn uses to build its instruction word.
//
// A user Fn returns the user word itself (choice A):
//   template <u8 Window, u64 L, u64 U, class Obj> static constexpr u64 value;
// It may return any instruction. The stream wrapper checks lifecycle stops
// before invoking it, then applies nonterminal stream rules to its request.
//
// Stream rules produce drop masks; gate updates use bit operations. The
// terminal branch must be lazy so the child is not instantiated on end-of-stream.
// ============================================================================

#include "meta_core64.hpp"
#include "meta_iostream.hpp"

#include <concepts>
#include <cstddef>
#include <limits>

namespace meta_stream64 {

using meta_core64::u8;
using meta_core64::u16;
using meta_core64::u64;
using meta_core64::mask8;
using meta_core64::mask64;
using meta_core64::select8;
using meta_core64::select64;
using meta_core64::window_fn_t;
using meta_core64::window_callable_t;

namespace ops {

constexpr u64 pop_gen(u64 word, bool more = false) noexcept {
  using namespace meta_core64;
  return uw::with_mail(word, isa::ext(isa::x_pop_gen, more));
}

constexpr u64 uplcmpt(u64 word, bool more = false) noexcept {
  using namespace meta_core64;
  return uw::with_mail(word, isa::ext(isa::x_uplcmpt, more));
}
constexpr u64 cmpt(u64 word, bool more = false) noexcept {
  using namespace meta_core64;
  return uw::with_mail(word, isa::ext(isa::x_cmpt, more));
}
constexpr u64 cmpt_more(u64 word) noexcept { return cmpt(word, true); }
constexpr u64 clrcmpt(u64 word, bool more = false) noexcept {
  using namespace meta_core64;
  return uw::with_mail(word, isa::ext(isa::x_clrcmpt, more));
}

// EXT.MEM: modify a field inside a window-memory section, or switch the
// section visible to `value`. `offset` is a byte offset 0..7. All preserve the
// USER bits.
constexpr u64 mem_set(u64 word, u8 segment, u8 offset,
                      meta_core64::isa::mem_width width,
                      bool more = false) noexcept {
  using namespace meta_core64;
  return uw::with_mail(
      word, isa::mem_ext(isa::mem_op_set, static_cast<u8>(width), segment,
                         offset, more));
}
constexpr u64 mem_or(u64 word, u8 segment, u8 offset,
                     meta_core64::isa::mem_width width,
                     bool more = false) noexcept {
  using namespace meta_core64;
  return uw::with_mail(
      word, isa::mem_ext(isa::mem_op_or, static_cast<u8>(width), segment,
                         offset, more));
}
constexpr u64 mem_and(u64 word, u8 segment, u8 offset,
                      meta_core64::isa::mem_width width,
                      bool more = false) noexcept {
  using namespace meta_core64;
  return uw::with_mail(
      word, isa::mem_ext(isa::mem_op_and, static_cast<u8>(width), segment,
                         offset, more));
}
constexpr u64 mem_xor(u64 word, u8 segment, u8 offset,
                      meta_core64::isa::mem_width width,
                      bool more = false) noexcept {
  using namespace meta_core64;
  return uw::with_mail(
      word, isa::mem_ext(isa::mem_op_xor, static_cast<u8>(width), segment,
                         offset, more));
}
constexpr u64 mem_sel(u64 word, u8 segment, bool more = false) noexcept {
  using namespace meta_core64;
  return uw::with_mail(word, isa::mem_sel_ext(segment, more));
}

// LDIW is a two-word instruction. The Fn returns ldiw_prefix first; on the
// following payload-request call (ACK payload marker) it returns ldiw_payload.
constexpr u64 ldiw_prefix(u64 word, u16 imm, bool more = false) noexcept {
  using namespace meta_core64;
  const u16 mail = static_cast<u16>(
      isa::ext(isa::x_ldiw, more) |
      static_cast<u16>(static_cast<u16>(imm & 0x7F) << 8));
  return uw::with_mail(word, mail);
}
constexpr u64 ldiw_payload(u64 word, u8 reg, u16 imm) noexcept {
  using namespace meta_core64;
  const u16 payload = static_cast<u16>(
      isa::ldiw_payload_imm_high(static_cast<u16>(imm >> 7)) |
      static_cast<u16>(static_cast<u16>(reg & 0x3) << 9));
  return uw::with_mail(word, payload);
}
constexpr u64 movsb(u64 word, bool more = false) noexcept {
  using namespace meta_core64;
  return uw::with_mail(word, isa::ext(isa::x_movsb, more));
}
constexpr u64 movsb_batch(u64 word, bool more = false) noexcept {
  using namespace meta_core64;
  return uw::with_mail(word, isa::ext(isa::x_movsb_batch, more));
}

// Build a GATES instruction, keeping the 48 user bits. A direction bit already
// present on the word is carried along (it is set-only in the ISA).
constexpr u64 gates(u64 word, u8 g) noexcept {
  const bool dir = meta_core64::isa::gates_sets_direction(
      meta_core64::uw::mail_v(word));
  return meta_core64::uw::with_mail(
      word, meta_core64::isa::gates_mail(g, dir));
}
constexpr u64 nop(u64 word) noexcept {
  return meta_core64::uw::with_mail(
      word, meta_core64::isa::encode(meta_core64::isa::f_nop, 0));
}
constexpr u64 timer(u64 word, u8 count, u8 target) noexcept {
  return meta_core64::uw::with_mail(
      word, meta_core64::isa::encode(
                meta_core64::isa::f_timer,
                static_cast<u16>(u16{count} | (u16{target} << 8))));
}
constexpr u64 gates_arm(u64 word, u8 g, u8 count, u8 target) noexcept {
  return meta_core64::uw::with_mail(
      word, meta_core64::isa::encode(
                meta_core64::isa::f_gates_arm,
                static_cast<u16>(u16{g} | (u16{target} << 8) |
                                 (u16{count} << 11))));
}
constexpr u64 user(u64 word, u64 bits) noexcept {
  return meta_core64::uw::with_user(word, bits);
}

// Stage a gate pulse for a window of the current or next round (f_delay_gates).
// `stage` is the target window 0..3, `keep` extends it to the rest of the
// round, `communicate` says whether that window still runs the handshake.
constexpr u64 delay_gates(u64 word, u8 stage, u8 g, bool keep,
                          bool communicate,
                          meta_core64::isa::delay_scope scope =
                              meta_core64::isa::delay_scope::this_round) noexcept {
  return meta_core64::uw::with_mail(
      word, meta_core64::isa::delay(stage, g, keep, communicate, scope));
}

// Gates a word is asking for, whatever instruction it carries.
constexpr u8 gates_of(u64 word) noexcept {
  const u16 mail = meta_core64::uw::mail_v(word);
  const u16 arg = static_cast<u16>((mail >> 3) & 0x1FFF);
  const u8 family = static_cast<u8>(mail & 0x7);
  const bool explicit_gates = (family == meta_core64::isa::f_gates) |
                              (family == meta_core64::isa::f_gates_arm);
  return select8(family == meta_core64::isa::f_delay_gates,
                 static_cast<u8>((arg >> 2) & 0xFF),
                 select8(explicit_gates, static_cast<u8>(arg),
                         meta_core64::gates::defaults));
}

// Request a GATES instruction that sets forward_direction (set-only) while
// keeping the gates byte the word is already asking for.
constexpr u64 set_forward_direction(u64 word) noexcept {
  return meta_core64::uw::with_mail(
      word, meta_core64::isa::gates_mail(gates_of(word), true));
}

// Adjust the requested gates: `add` is OR-ed in, `drop` is cleared.
constexpr u64 set_gates(u64 word, u8 add, u8 drop) noexcept {
  return gates(word, static_cast<u8>((gates_of(word) | add) & ~drop));
}

// Named single-bit helpers, mask-blended (no `?:`).
constexpr u64 bit_on_off(u64 word, u8 bit, bool on) noexcept {
  const u8 m = mask8(on);
  return set_gates(word, static_cast<u8>(bit & m),
                   static_cast<u8>(bit & static_cast<u8>(~m)));
}
constexpr u64 with_obs(u64 word, bool on) noexcept {
  return bit_on_off(word, meta_core64::gates::obs, on);
}
constexpr u64 with_cont(u64 word, bool on) noexcept {
  return bit_on_off(word, meta_core64::gates::cont, on);
}
constexpr u64 with_rec(u64 word, bool on) noexcept {
  return bit_on_off(word, meta_core64::gates::rec, on);
}
constexpr u64 with_gen(u64 word, bool on) noexcept {
  return bit_on_off(word, meta_core64::gates::gen, on);
}

// The three usual decisions, expressed as gates.
constexpr u64 stop(u64 word) noexcept {
  return gates(word, meta_core64::gates::obs);
}
constexpr u64 skip(u64 word) noexcept {
  // Skip receive and observation, but still advance and consume.
  return gates(word, meta_core64::gates::cont | meta_core64::gates::gen |
                         meta_core64::gates::consume);
}
constexpr u64 yield(u64 word) noexcept {
  return nop(word);
}
}  // namespace ops

// The default user Fn: it wants the default gates and leaves USER alone.
struct unchanged {
  template <u8 Window, u64 L, u64 U, meta_objects::meta_object_t Obj>
  static constexpr u64 value = ops::yield(U);
};

namespace details {

using namespace meta_objects;

inline constexpr u8 stop_mask =
    static_cast<u8>(meta_core64::gates::cont | meta_core64::gates::rec |
                    meta_core64::gates::gen);

// stream_cond64's own bits live at the low edge of lw::FLAGS (L bits 48..53).
// They are seeded once at entry from the generator/receiver types, then updated
// on the looper word through the round-entry hook; drop_mask reads them from L.
//   flag bit 0  no_generator   receiver advances without a generator
//   flag bit 1  gen_uninit     generator is an uninitialized meta object
//   flag bit 2  rec_uninit     receiver is an uninitialized meta object
//   flag bit 3  gen_no_arg     generator's initialize cannot run with no args
//   flag bit 4  rec_no_arg     receiver's initialize cannot run with no args
//   flag bit 5  round_plan     full-round plan active
// Bits 6 and 7 are core-owned (forward_direction and pop_gen).
inline constexpr u8 no_generator_flag = u8{1} << 0;
inline constexpr u8 gen_uninit_flag   = u8{1} << 1;
inline constexpr u8 rec_uninit_flag   = u8{1} << 2;
inline constexpr u8 gen_no_arg_flag   = u8{1} << 3;
inline constexpr u8 rec_no_arg_flag   = u8{1} << 4;
inline constexpr u8 round_plan_flag   = u8{1} << 5;
inline constexpr u8 stream_flags_mask =
    static_cast<u8>(no_generator_flag | gen_uninit_flag | rec_uninit_flag |
                    gen_no_arg_flag | rec_no_arg_flag | round_plan_flag);
// The round plan's 16-bit end POS lives at the low edge of USER (USER bits
// 0..15, full-U bits 16..31); balloc reserves it so user fields stay contiguous.
inline constexpr u64 plan_user_mask = 0xFFFF;
// A generator needing arguments cannot participate in a finite round plan.
inline constexpr u64 received_bit = u64{1} << (meta_core64::uw::user_shift + 15);
inline constexpr u64 delay_seed_bit = received_bit >> 1;
inline constexpr u64 receive_mask = received_bit | delay_seed_bit;
inline constexpr u64 receiver_expired_bit = delay_seed_bit >> 1;

constexpr bool needs_receive_check(u64 L) noexcept {
  constexpr u8 flags = gen_uninit_flag | gen_no_arg_flag;
  return (meta_core64::lw::flags_v(L) & (flags | no_generator_flag)) == flags;
}
inline constexpr u64 pipe_upstream_died_bit = u64{1} << 45;
inline constexpr u64 pipe_emit_bit = u64{1} << 46;
inline constexpr u64 pipe_flush_bit = u64{1} << 47;
inline constexpr u64 pipe_state_mask =
    pipe_upstream_died_bit | pipe_emit_bit | pipe_flush_bit;

template <meta_object_t Rec>
inline constexpr bool steady_receiver = false;

template <class Payload, meta_function_t Fn>
inline constexpr bool steady_receiver<meta_object<Payload, Fn>> = true;

// The entry seed: one-shot, from the generator/receiver *types*. It turns the
// type traits the drop mask used to re-evaluate per window into plain bits:
// "uninitialized" and "cannot no-arg initialize" are type facts, so they are
// computed here, once, and never again inside the wrapper.
template <meta_object_t Rec>
constexpr u8 receiver_seed() {
  constexpr bool rec_has_init = has_initializer<typename Rec::function>;
  constexpr bool rec_can_noarg =
      meta_objects::initialize_details::no_arguments_initializable<
          typename Rec::function>;
  constexpr bool rec_no_arg = rec_has_init && !rec_can_noarg;
  return static_cast<u8>(
      select64(uninitialized_meta_object_t<Rec>, rec_uninit_flag, u64{0}) |
      select64(rec_no_arg, rec_no_arg_flag, u64{0}));
}

template <meta_object_t Gen, meta_object_t Rec>
constexpr u8 stream_seed() {
  if constexpr (meta_empty_object_t<Gen>) {
    return receiver_seed<Rec>() | no_generator_flag;
  } else {
    constexpr bool gen_no_arg = has_initializer<typename Gen::function> &&
        !meta_objects::initialize_details::no_arguments_initializable<typename Gen::function>;
    return static_cast<u8>(receiver_seed<Rec>() |
        select8(uninitialized_meta_object_t<Gen>, gen_uninit_flag, u8{0}) |
        select8(gen_no_arg, gen_no_arg_flag, u8{0}));
  }
}

constexpr u8 drop(u8 g, u8 bits) noexcept { return static_cast<u8>(g & ~bits); }

// Per-window drop mask. The `if constexpr` chain dispatches on the object's
// *type* (that cannot be a mask), but every branch only returns a mask; the
// blending happens at the call site. Only post-settlement callers (pipe)
// have the original W2 gates in L at W3.
template <u8 Window, meta_object_t Obj, bool CheckReceive = true>
constexpr u8 drop_mask(meta_core64::u64 L, meta_core64::u64) noexcept {
  if constexpr (Window == 0) {
    if constexpr (meta_timer_object_t<Obj>) {
      return select8(!Obj::timer::value, stop_mask, u8{0});
    } else if constexpr (meta_empty_object_t<Obj>) {
      return meta_core64::gates::gen;
    } else if constexpr (initialized_meta_object_t<Obj>) {
      // First round: hold the generator once, as the old delay state did.
      return select8(meta_core64::lw::pos_v(L) == 0, meta_core64::gates::gen,
                     u8{0});
    } else {
      return u8{0};
    }
  } else if constexpr (Window == 1) {
    if constexpr (!meta_empty_object_t<Obj>) {
      return select8(exp_utilities::eol<meta_produce_t<Obj>>, stop_mask, u8{0});
    } else {
      return u8{0};
    }
  } else if constexpr (Window == 2) {
    if constexpr (meta_timer_object_t<Obj>) {
      return select8(!Obj::timer::value, stop_mask, u8{0});
    } else {
      // Rule 1 (bits): no generator + receiver cannot no-arg initialize → stop.
      // The receiver's uninitialized / no-arg facts were computed once at the
      // entry into the stream state block, not re-derived from the type here.
      const u8 st = meta_core64::lw::flags_v(L);
      const bool no_gen = (st & no_generator_flag) != 0;
      const bool rec_uninit = (st & rec_uninit_flag) != 0;
      const bool rec_no_arg = (st & rec_no_arg_flag) != 0;
      return select8(no_gen && rec_uninit && rec_no_arg, stop_mask, u8{0});
    }
  } else {
    // Window 3 (post_rec).
    const u8 st = meta_core64::lw::flags_v(L);
    // Window 2's latched gates byte (this round's pre_rec decision).
    const u8 g2 = meta_core64::lw::gates_v(L);
    const bool no_gen = (st & no_generator_flag) != 0;
    const bool was_receive =
        (g2 & meta_core64::gates::rec) != 0 &&
        (g2 & meta_core64::gates::init) == 0;
    const bool gen_failed =
        (st & gen_uninit_flag) != 0 && (st & gen_no_arg_flag) != 0;
    bool stop = false;
    // Rule 2 (eol kept): no generator + receiver eol → stop.
    if constexpr (!meta_empty_object_t<Obj>) {
      stop = stop || (no_gen && exp_utilities::eol<meta_produce_t<Obj>>);
    }
    // Rule 3 (bits): a receive left the receiver uninitialized — the generator
    // itself never initialized (a meta object invoking an uninitialized one
    // stays uninitialized). G_INITIALIZE's deferred receiver is a normal
    // re-initialize, not this failure, so it is gated on `was_receive`.
    stop = stop || (CheckReceive && was_receive && gen_failed);
    return select8(stop, stop_mask, u8{0});
  }
}

template <u8 Window, meta_object_t Obj>
constexpr u8 lifecycle_stop_mask(u64 L, u64 U) noexcept {
  u8 current = drop_mask<Window, Obj, false>(L, U);
  if constexpr (Window == 3 && uninitialized_meta_object_t<Obj>) {
    current |= drop_mask<2, Obj>(L, U);
    if (needs_receive_check(L) && (U & received_bit) != 0)
      current |= stop_mask;
  }
  return current;
}

constexpr u64 stop_word(u64 L, u64 U, u8 mask) noexcept {
  const u8 base = select8(
      meta_core64::isa::is_ack(meta_core64::uw::mail_v(U)),
      meta_core64::lw::gates_v(L), ops::gates_of(U));
  return ops::gates(U, static_cast<u8>(base & ~mask));
}

// Rewrite the user's word into a GATES instruction with the given gates.
constexpr u64 override_gates(u64 word, u8 g) noexcept {
  return ops::gates(word, g);
}

}  // namespace details

enum class bit_scope : u8 { stream, pipe };

// Allocate a contiguous field in the full U word, returning its bit mask.
template <std::unsigned_integral T>
consteval u64 balloc(u64 occupied_bits_mask, bit_scope scope = bit_scope::stream) {
  constexpr std::size_t width = std::numeric_limits<T>::digits;
  constexpr std::size_t word_width = std::numeric_limits<u64>::digits;
  if constexpr (width > word_width) {
    throw "balloc: field is wider than the user word";
  } else {
    u64 occupied = occupied_bits_mask | meta_core64::uw::mail_mask |
                   (details::plan_user_mask << meta_core64::uw::user_shift);
    if (scope == bit_scope::pipe) {
      occupied |= details::pipe_state_mask << meta_core64::uw::user_shift;
    } else if (scope != bit_scope::stream) {
      throw "balloc: invalid bit scope";
    }

    constexpr u64 field = [] {
      if constexpr (width == word_width) return ~u64{0};
      else return (u64{1} << width) - 1;
    }();
    for (std::size_t shift = meta_core64::uw::user_shift;
         shift <= word_width - width; ++shift) {
      const u64 mask = field << shift;
      if ((mask & occupied) == 0) return mask;
    }
    throw "balloc: insufficient contiguous user bits";
  }
}

// Window-local U allocation for stream_states_co conditions. The occupancy
// bitmap lives in window memory (the current selected segment, conventionally
// segment 0); a set bit means that U bit position is already allocated. Unlike
// balloc, the caller passes the current bitmap word instead of manually
// accumulating an occupied mask.
template <std::unsigned_integral T, bit_scope Scope = bit_scope::stream>
consteval u64 window_balloc(u64 bitmap) {
  return balloc<T>(bitmap, Scope);
}

// Return a user word carrying the EXT.MEM.OR instruction that writes the
// freshly allocated mask back into the selected bitmap segment. The window Fn
// must return this word and return the same mask from its memory_value hook
// (window_balloc<T>(Memory) gives the same value for the same pre-instruction
// Memory). Segment defaults to 0 and must be the segment selected when
// window_balloc was called.
template <u8 Segment = 0>
constexpr u64 window_balloc_commit(u64 word, bool more = false) noexcept {
  return ops::mem_or(word, Segment, 0,
                     meta_core64::isa::mem_width::bits64, more);
}

// Keep the optional type outlet lazy even when Fn has no operand alias.
template <window_callable_t Fn>
struct forward_operand {
  using memory_source = Fn;

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj,
            window_callable_t Source = Fn>
  using operand = typename Source::template operand<W, L, U, Obj>;

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
    requires requires {
      Fn::template memory_value<W, L, U, Obj, Memory>;
    }
  static constexpr u64 memory_value =
      Fn::template memory_value<W, L, U, Obj, Memory>;
};

namespace details {
constexpr bool skips_window(u16 mail, u8 target) noexcept {
  using namespace meta_core64;
  return isa::is_delay(mail) && !isa::delay_communicate(mail) &&
         (isa::delay_stage(mail) == target ||
          (isa::delay_keep(mail) && isa::delay_stage(mail) < target));
}

constexpr bool skips_receive(u16 mail) noexcept {
  return skips_window(mail, 2) &&
         (meta_core64::isa::delay_gates(mail) & meta_core64::gates::rec) == 0;
}

template <u64 L, u64 U, meta_object_t Rec, meta_object_t Gen>
consteval u64 stream_entry() {
  using namespace meta_core64;
  constexpr u16 mail = uw::mail_v(U);
  if constexpr (isa::delay_next_round(mail) && !isa::delay_communicate(mail)) {
    if constexpr (!meta_empty_object_t<Gen>) {
      if constexpr (skips_window(mail, 0))
        static_assert(drop_mask<0, Gen>(L, U) == 0,
                      "stream_states_co: DELAY_GATES bypasses generator start check");
      if constexpr (skips_window(mail, 1))
        static_assert(meta_iostream::finite_istream_detail::next_is_non_eol<Gen>,
                      "stream_states_co: DELAY_GATES bypasses generator EOL check");
    }
    if constexpr (skips_window(mail, 2))
      static_assert((!needs_receive_check(L) || skips_receive(mail)) &&
                    drop_mask<2, Rec>(L, U) == 0,
                    "stream_states_co: DELAY_GATES bypasses W2 receive check");
    if constexpr (skips_window(mail, 3))
      static_assert((!needs_receive_check(L) || skips_receive(mail)) &&
                    (!meta_empty_object_t<Gen> ||
                    meta_iostream::finite_istream_detail::next_is_non_eol<Rec>),
                    "stream_states_co: DELAY_GATES bypasses W3 receive check");
  }
  if constexpr (meta_empty_object_t<Gen>) return U;
  // W0/W1 see the generator, not the timer that W2 would check.
  constexpr u64 word = needs_receive_check(L) ? U & ~receive_mask : U;
  return (word & ~receiver_expired_bit) |
         (mask64(drop_mask<2, Rec>(L, U) != 0) & receiver_expired_bit);
}

// A future delay leaves the current seed in force. Its second ACK can
// already mirror the future gates, so retain the first decision across it.
constexpr u64 mark_receive(u64 L, u64 U, u64 word) noexcept {
  using namespace meta_core64;
  const u16 mail = uw::mail_v(word);
  const bool future = isa::delay_next_round(mail) ||
                      (isa::is_delay(mail) && isa::delay_stage(mail) > 2);
  const bool pending = (U & delay_seed_bit) != 0;
  const u8 g = lw::gates_v(future ? L : meta_core64::apply(L, mail));
  const bool receive = pending && (future || isa::is_ack(mail))
      ? (U & received_bit) != 0
      : (g & (gates::rec | gates::init)) == gates::rec;
  const u64 marked = (word & ~receive_mask) | (mask64(receive) & received_bit) |
                     (mask64(future || (pending && isa::is_ack(mail))) & delay_seed_bit);
  // Changing USER on an ACK would return ACK as MAIL
  // instead of accepting the seed. Reissue its effective gates in that case.
  if (isa::is_ack(mail) && marked != U && !lw::ext_v(L))
    return ops::gates(marked, g);
  return marked;
}

// Shared by the four- and five-argument stream value providers below. The
// EXT bypass and the drop-mask blending are independent of window memory.
template <u8 Window, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Word>
constexpr u64 stream_value_word() noexcept {
  using namespace meta_core64;
  constexpr u16 mail = uw::mail_v(Word);
  constexpr u8 m = drop_mask<Window, Obj, false>(L, Word);
  constexpr u64 request = [] {
    if constexpr (Window < 2 && !lw::flag_v(L, round_plan_flag)) {
      constexpr u64 reserved = receiver_expired_bit |
          (needs_receive_check(L) ? receive_mask : u64{0});
      return (Word & ~reserved) | (U & reserved);
    } else {
      return Word;
    }
  }();
  if constexpr (m != 0 && !isa::is_ext(mail))
    return override_gates(request, drop(ops::gates_of(request), m));
  if constexpr (isa::is_delay(mail) && !isa::delay_next_round(mail) &&
                !isa::delay_communicate(mail) && m == 0) {
    if constexpr (Window == 0 && skips_window(mail, 1))
      static_assert(meta_iostream::finite_istream_detail::next_is_non_eol<Obj>,
                    "stream_states_co: DELAY_GATES bypasses generator EOL check");
    if constexpr (Window < 2 && skips_window(mail, 2)) {
      static_assert((U & receiver_expired_bit) == 0,
                    "stream_states_co: DELAY_GATES bypasses receiver timer check");
      static_assert(!needs_receive_check(L) || skips_receive(mail),
                    "stream_states_co: DELAY_GATES bypasses W2 receive marking");
    }
    if constexpr (Window < 3 && skips_window(mail, 3)) {
      static_assert(!needs_receive_check(L) || (Window < 2 && skips_receive(mail)),
                    "stream_states_co: DELAY_GATES bypasses W3 receive check");
      if constexpr (Window == 2 && lw::flag_v(L, no_generator_flag) &&
                    (lw::gates_v(L) & (gates::rec | gates::init)) == gates::rec)
        static_assert(!exp_utilities::eol<meta_produce_t<meta_invoke<Obj>>>,
                      "stream_states_co: DELAY_GATES bypasses receiver EOL check");
    }
  }
  if constexpr (needs_receive_check(L)) {
    if constexpr (Window == 2) return mark_receive(L, U, Word);
    if constexpr (Window == 3) return (Word & ~receive_mask) | (U & receive_mask);
  }
  return request;
}
}  // namespace details

// Choose the value/request signature from the inner Fn's protocol. A memory
// Fn exposes only the five-argument form; a plain Fn keeps the four-argument
// one. They cannot both be named `value` (variable templates cannot overload on
// their template parameter lists), hence the two base specializations.
template <window_callable_t Fn, bool Advance, bool HasMemory>
struct stream_cond_value_base;

template <window_callable_t Fn, bool Advance>
struct stream_cond_value_base<Fn, Advance, false> {
  template <u8 Window, u64 L, u64 U, meta_objects::meta_object_t Obj>
  static constexpr u64 request = [] {
    using namespace meta_core64;
    if constexpr (Advance && Window == 0 && std::same_as<Fn, unchanged>) {
      if constexpr (lw::pos_v(L) != 0 && lw::t0_v(L) == 0 &&
                    lw::t1_v(L) == 0 &&
                    meta_iostream::finite_istream_detail::next_is_non_eol<Obj>) {
        return ops::delay_gates(U, 1, gates::defaults, false, false);
      }
    }
    return meta_core64::window_value_call<Fn, false, 0>
        ::template value<Window, L, U, Obj>;
  }();

  template <u8 Window, u64 L, u64 U, meta_objects::meta_object_t Obj>
  static constexpr u64 value = [] {
    if constexpr (meta_core64::isa::ack_payload(meta_core64::uw::mail_v(U))) {
      return meta_core64::window_value_call<Fn, false, 0>
          ::template value<Window, L, U, Obj>;
    } else {
    constexpr u8 mask = details::lifecycle_stop_mask<Window, Obj>(L, U);
    if constexpr ((mask & meta_core64::gates::cont) != 0)
      return details::stop_word(L, U, mask);
    else
      return details::stream_value_word<Window, L, U, Obj,
                                        request<Window, L, U, Obj>>();
    }
  }();
};

template <window_callable_t Fn, bool Advance>
struct stream_cond_value_base<Fn, Advance, true> {
  template <u8 Window, u64 L, u64 U, meta_objects::meta_object_t Obj,
            u64 Memory>
  static constexpr u64 request =
      meta_core64::window_value_call<Fn, true, Memory>
          ::template value<Window, L, U, Obj>;

  template <u8 Window, u64 L, u64 U, meta_objects::meta_object_t Obj,
            u64 Memory>
  static constexpr u64 value = [] {
    if constexpr (meta_core64::isa::ack_payload(meta_core64::uw::mail_v(U))) {
      return meta_core64::window_value_call<Fn, true, Memory>
          ::template value<Window, L, U, Obj>;
    } else {
    constexpr u8 mask = details::lifecycle_stop_mask<Window, Obj>(L, U);
    if constexpr ((mask & meta_core64::gates::cont) != 0)
      return details::stop_word(L, U, mask);
    else
      return details::stream_value_word<
          Window, L, U, Obj, request<Window, L, U, Obj, Memory>>();
    }
  }();
};

// stream_cond64<Fn>: the stream wrapper, usable as a user Fn in `communicate`.
template <window_callable_t Fn = unchanged, bool Advance = true>
struct stream_cond64
    : forward_operand<Fn>,
      stream_cond_value_base<Fn, Advance,
                             meta_core64::window_memory_fn_t<Fn>> {
  template <u64 L, meta_objects::meta_object_t Rec>
  static constexpr u64 single_looper = meta_core64::lw::with_flags(
      L, static_cast<u8>((meta_core64::lw::flags_v(L) & ~details::stream_flags_mask) |
                         details::no_generator_flag | details::receiver_seed<Rec>()));

  template <meta_objects::meta_object_t Rec, meta_objects::meta_object_t Gen>
  static constexpr u8 seed_looper_flags() {
    return details::stream_seed<Gen, Rec>();
  }

  // Keep the looper-resident stream flags live on L at each round entry.
  template <u64 L, u64 U, meta_objects::meta_object_t Rec,
            meta_objects::meta_object_t Gen>
  static constexpr u64 round_entry_looper = [] {
    using namespace meta_core64;
    constexpr u8 cur = lw::flags_v(L);
    constexpr auto pos = lw::pos_v(L);
    constexpr bool no_timers = lw::t0_v(L) == 0 && lw::t1_v(L) == 0;
    constexpr u8 base = static_cast<u8>(
        (cur & static_cast<u8>(~details::no_generator_flag)) |
        select8(meta_objects::meta_empty_object_t<Gen>,
                details::no_generator_flag, u8{0}));
    if constexpr (Advance && std::same_as<Fn, unchanged>) {
      constexpr u8 no_plan = static_cast<u8>(base & ~details::round_plan_flag);
      if constexpr (pos == 0) {
        constexpr auto end =
            meta_iostream::finite_istream_detail::planned_rounds<Gen>;
        constexpr bool can_plan =
            no_timers && details::steady_receiver<Rec> &&
            isa::is_nop(uw::mail_v(U)) &&
            (base & (details::no_generator_flag | details::gen_no_arg_flag)) == 0 &&
            (base & details::round_plan_flag) == 0 &&
            (uw::user_v(U) & details::plan_user_mask) == 0 &&
            end > 1 && end <= lw::pos_max;
        if constexpr (can_plan)
          return lw::with_flags(L, static_cast<u8>(no_plan |
                                                   details::round_plan_flag));
        else
          return lw::with_flags(L, no_plan);
      } else if constexpr ((base & details::round_plan_flag) != 0) {
        constexpr u16 end =
            static_cast<u16>(uw::user_v(U) & details::plan_user_mask);
        constexpr bool cont = no_timers && pos < end;
        if constexpr (cont)
          return lw::with_flags(L, static_cast<u8>(no_plan |
                                                   details::round_plan_flag));
        else
          return lw::with_flags(L, no_plan);
      } else {
        return lw::with_flags(L, no_plan);
      }
    } else {
      return lw::with_flags(L, static_cast<u8>(base & ~details::round_plan_flag));
    }
  }();

  template <u64 L, u64 U, meta_objects::meta_object_t Rec,
            meta_objects::meta_object_t Gen = meta_objects::meta_empty_o>
  static constexpr u64 round_entry = [] {
    using namespace meta_core64;
    constexpr u8 cur = lw::flags_v(L);
    constexpr auto pos = lw::pos_v(L);
    constexpr bool no_timers = lw::t0_v(L) == 0 && lw::t1_v(L) == 0;
    constexpr u8 base = static_cast<u8>(
        (cur & static_cast<u8>(~details::no_generator_flag)) |
        select8(meta_objects::meta_empty_object_t<Gen>,
                details::no_generator_flag, u8{0}));
    constexpr u64 user = uw::user_v(U);
    if constexpr (!Advance || !std::same_as<Fn, unchanged> ||
                  meta_objects::meta_empty_object_t<Gen> ||
                  details::needs_receive_check(L) || isa::delay_next_round(uw::mail_v(U))) {
      return details::stream_entry<L, U, Rec, Gen>();
    } else if constexpr (pos == 0) {
      constexpr auto end =
          meta_iostream::finite_istream_detail::planned_rounds<Gen>;
      constexpr bool can_plan =
          no_timers && details::steady_receiver<Rec> &&
          isa::is_nop(uw::mail_v(U)) &&
          (base & (details::no_generator_flag | details::gen_no_arg_flag)) == 0 &&
          (base & details::round_plan_flag) == 0 &&
          (user & details::plan_user_mask) == 0 &&
          end > 1 && end <= lw::pos_max;
      if constexpr (can_plan)
        return ops::user(U, (user & ~details::plan_user_mask) |
                                u64{static_cast<u16>(end)});
      else
        return U;
    } else if constexpr ((base & details::round_plan_flag) != 0) {
      constexpr u16 end =
          static_cast<u16>(user & details::plan_user_mask);
      if constexpr (no_timers && pos < end)
        return ops::delay_gates(U, 0, gates::defaults, true, false,
                                isa::delay_scope::next_round);
      else
        return ops::user(U, user & ~details::plan_user_mask);
    } else {
      return U;
    }
  }();

  // Rewriting EXT to GATES would discard the operation before it executes.
  template <u8 Window, u16, u64 L, u64 U, meta_objects::meta_object_t Obj>
    requires (meta_core64::isa::is_ext(meta_core64::uw::mail_v(U)))
  static constexpr u8 post_drop_gates = details::drop_mask<Window, Obj>(L, U);
};

// Observe exactly one round (POS == I) and end the walk at the next one. Every
// window re-issues a whole GATES instruction, so no window depends on what the
// previous one left behind:
//   - POS == I              -> emit_bits (the observed round)
//   - POS == I + 1, pre_gen or pre_rec -> stop, including receiver-only walks
//   - otherwise             -> keep_bits
// The defaults reproduce the plain "observe round I only" walk. A FINISH-heavy
// pair (keep = finish|cont|consume, emit = defaults|finish) makes every round
// end at pre_gen, so the generator and receiver never run: only the callback's
// argument matters. That shape optimizes args_at.
template <u64 I,
          u8 keep_bits = static_cast<u8>(meta_core64::gates::defaults &
                                         ~meta_core64::gates::obs),
          u8 emit_bits = meta_core64::gates::defaults>
struct exactly_at {
  static_assert(I < meta_core64::lw::pos_max,
                "exactly_at: round index must be below the 16-bit POS limit");
  static constexpr u16 gates_instruct =
      meta_core64::isa::encode(meta_core64::isa::f_gates, 0);
  static constexpr u16 keep_gates_instruct =
      static_cast<u16>((u16{keep_bits} << 3) | gates_instruct);
  static constexpr u16 emit_gates_instruct =
      static_cast<u16>((u16{emit_bits} << 3) | gates_instruct);
  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj>
  static constexpr u64 value = [] {
    const u64 w = U & ~meta_core64::uw::mail_mask;  // keep USER, rebuild MAIL
    constexpr meta_core64::u16 pos = meta_core64::lw::pos_v(L);
    if constexpr (pos == I) {
      return w | emit_gates_instruct;
    } else if constexpr (pos == I + 1 && (W == 0 || W == 2)) {
      return ops::stop(w);
    } else {
      return w | keep_gates_instruct;
    }
  }();
};

// Ignore gates over a range of rounds: in every round of the CLOSED range
// [First, Last] the gates selected by Mask are dropped from the requested
// word; outside the range the request passes through unchanged (the default
// gates). The `.co` carriers built on it live in meta_states.hpp.
//
//   - only a POS comparison, mask8 and and/or: no `?:`, no `if constexpr`;
//   - Mask is a compile-time constant, so nothing new gets instantiated;
//   - Mask may be any gate combination (gen / rec / obs / init / consume / fwd
//     ...), not just one or two bits.
//
// Where the gates are read:
//   gen / init / cont           -> pre_gen (window 0)
//   rec / init / consume        -> pre_rec (window 2)
//   obs                         -> ending window (normally post_rec)
//   obs only gates the callback; window 2's rec still stores the value;
//   clearing cont ends the round on the spot and halts the loop.
template <meta_core64::u32 First, meta_core64::u32 Last,
          u8 Mask = meta_core64::gates::rec>
struct ignore_rounds {
  static_assert(First <= Last, "ignore_rounds: First must not exceed Last");
  static_assert(Mask != 0, "ignore_rounds: Mask must select at least one gate");

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj>
  static constexpr u64 value = [] {
    const meta_core64::u16 pos = meta_core64::lw::pos_v(L);
    // Closed-range test -> 0xFF / 0x00, and-ed with Mask: this round's drop.
    const bool inside = (pos >= First) & (pos <= Last);
    const u8 drop = static_cast<u8>(Mask & meta_core64::mask8(inside));
    return ops::set_gates(ops::yield(U), u8{0}, drop);
  }();
};

// Legacy half-open spelling: [I, I + Count), Count must be >= 1.
template <std::size_t I, u8 Count, u8 Mask = meta_core64::gates::rec>
using ignore_for = ignore_rounds<static_cast<meta_core64::u32>(I),
                                 static_cast<meta_core64::u32>(I) + Count - 1,
                                 Mask>;

}  // namespace meta_stream64
