#pragma once

// ============================================================================
// meta_stream64: the stream rules on top of meta_core64, plus the convenience
// constructors a user Fn uses to build its instruction word.
//
// A user Fn returns the user word itself (choice A):
//   template <u8 Window, u64 L, u64 U, class Obj> static constexpr u64 value;
// It may return any instruction; the stream wrapper only overrides it when a
// stream rule fires (end of stream, first-round generator delay, exhausted
// timer, receiver initialization failure).
//
// AGENTS.md 2/3 again: the wrapper never uses `?:` or if/else to pick a value.
// Each window yields one drop mask; the gates are blended with & and ~, and the
// final word is chosen with select64.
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

namespace ops {

// Build a GATES instruction, keeping the 48 user bits.
constexpr u64 gates(u64 word, u8 g) noexcept {
  return meta_core64::uw::with_mail(
      word, meta_core64::isa::encode(meta_core64::isa::f_gates, g));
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

// stream_states_co's own 8-bit state block (USER bits 32..39). It is computed
// once at the entry (see stream_seed below), then stream_cond64 owns it: the
// wrapper re-writes it every window, so a user Fn cannot touch it (self-owned),
// and the drop mask reads it (self-read). Bits 45..47 belong to the pipe;
// bits 40..44 stay free for the user Fn's own marks.
//
//   bit 32  no_generator   generator is meta_empty_o (set in pre_gen, kept live)
//   bit 33  gen_uninit     generator is an uninitialized meta object
//   bit 34  rec_uninit     receiver is an uninitialized meta object
//   bit 35  gen_no_arg     generator's initialize cannot run with no args
//   bit 36  rec_no_arg     receiver's initialize cannot run with no args
//   bit 37         full-round plan active; bits 0..31 then hold its end POS
//   bits 38..39    reserved
inline constexpr std::size_t stream_state_shift = 32;
inline constexpr meta_core64::u64 stream_state_mask = meta_core64::u64{0xFF}
                                                      << stream_state_shift;
inline constexpr meta_core64::u64 no_generator_bit = meta_core64::u64{1} << 32;
inline constexpr meta_core64::u64 gen_uninit_bit   = meta_core64::u64{1} << 33;
inline constexpr meta_core64::u64 rec_uninit_bit   = meta_core64::u64{1} << 34;
inline constexpr meta_core64::u64 gen_no_arg_bit   = meta_core64::u64{1} << 35;
inline constexpr meta_core64::u64 rec_no_arg_bit   = meta_core64::u64{1} << 36;
inline constexpr meta_core64::u64 round_plan_bit   = meta_core64::u64{1} << 37;
inline constexpr meta_core64::u64 round_plan_mask  = 0xFFFF'FFFF;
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
template <meta_object_t Gen, meta_object_t Rec>
constexpr meta_core64::u64 stream_seed() {
  constexpr bool gen_has_init = has_initializer<typename Gen::function>;
  constexpr bool gen_can_noarg =
      meta_objects::initialize_details::no_arguments_initializable<
          typename Gen::function>;
  constexpr bool rec_has_init = has_initializer<typename Rec::function>;
  constexpr bool rec_can_noarg =
      meta_objects::initialize_details::no_arguments_initializable<
          typename Rec::function>;
  constexpr bool gen_no_arg = gen_has_init && !gen_can_noarg;
  constexpr bool rec_no_arg = rec_has_init && !rec_can_noarg;
  return select64(meta_empty_object_t<Gen>, no_generator_bit, u64{0}) |
         select64(uninitialized_meta_object_t<Gen>, gen_uninit_bit, u64{0}) |
         select64(uninitialized_meta_object_t<Rec>, rec_uninit_bit, u64{0}) |
         select64(gen_no_arg, gen_no_arg_bit, u64{0}) |
         select64(rec_no_arg, rec_no_arg_bit, u64{0});
}

// The full initial user word: a NOP mail plus the 8-bit state block computed
// once at the entry (stream_seed). The looper threads this USER field through
// every window, and stream_cond64 re-owns the block each window.
template <class Gen, class Rec>
constexpr meta_core64::u64 stream_seed_word() {
  return meta_core64::uw::make(
      meta_core64::isa::encode(meta_core64::isa::f_nop, 0),
      stream_seed<Gen, Rec>());
}

constexpr u8 drop(u8 g, u8 bits) noexcept { return static_cast<u8>(g & ~bits); }

// Per-window drop mask. The `if constexpr` chain dispatches on the object's
// *type* (that cannot be a mask), but every branch only returns a mask; the
// blending happens at the call site. L is the looper word (window 0 reads POS,
// window 3 reads window 2's latched gates byte); U is the user word (the 8-bit
// stream state block lives in its USER field).
template <u8 Window, meta_object_t Obj>
constexpr u8 drop_mask(meta_core64::u64 L, meta_core64::u64 U) noexcept {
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
      const meta_core64::u64 st = meta_core64::uw::user_v(U);
      const bool no_gen = (st & no_generator_bit) != 0;
      const bool rec_uninit = (st & rec_uninit_bit) != 0;
      const bool rec_no_arg = (st & rec_no_arg_bit) != 0;
      return select8(no_gen && rec_uninit && rec_no_arg, stop_mask, u8{0});
    }
  } else {
    // Window 3 (post_rec).
    const meta_core64::u64 st = meta_core64::uw::user_v(U);
    // Window 2's latched gates byte (this round's pre_rec decision).
    const u8 g2 = meta_core64::lw::gates_v(L);
    const bool no_gen = (st & no_generator_bit) != 0;
    const bool was_receive =
        (g2 & meta_core64::gates::rec) != 0 &&
        (g2 & meta_core64::gates::init) == 0;
    const bool gen_failed =
        (st & gen_uninit_bit) != 0 && (st & gen_no_arg_bit) != 0;
    bool stop = false;
    // Rule 2 (eol kept): no generator + receiver eol → stop.
    if constexpr (!meta_empty_object_t<Obj>) {
      stop = stop || (no_gen && exp_utilities::eol<meta_produce_t<Obj>>);
    }
    // Rule 3 (bits): a receive left the receiver uninitialized — the generator
    // itself never initialized (a meta object invoking an uninitialized one
    // stays uninitialized). G_INITIALIZE's deferred receiver is a normal
    // re-initialize, not this failure, so it is gated on `was_receive`.
    stop = stop || (was_receive && gen_failed);
    return select8(stop, stop_mask, u8{0});
  }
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
                   (details::stream_state_mask << meta_core64::uw::user_shift);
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

// stream_cond64<Fn>: the stream wrapper, usable as a user Fn in `communicate`.
template <window_fn_t Fn = unchanged, bool Advance = true>
struct stream_cond64 {
  template <u64 L, u64 U, meta_objects::meta_object_t Rec, meta_objects::meta_object_t Gen>
    requires (Advance && std::same_as<Fn, unchanged>)
  static constexpr u64 round_entry = [] {
    using namespace meta_core64;
    constexpr u64 flags = uw::user_v(U);
    constexpr auto pos = lw::pos_v(L);
    constexpr bool no_timers = lw::t0_v(L) == 0 && lw::t1_v(L) == 0;
    if constexpr (pos == 0) {
      if constexpr (no_timers && details::steady_receiver<Rec> &&
                    isa::is_nop(uw::mail_v(U)) &&
                    (flags & (details::round_plan_mask | details::no_generator_bit |
                              details::gen_no_arg_bit)) == 0) {
        constexpr auto end = meta_iostream::finite_istream_detail::planned_rounds<Gen>;
        if constexpr (end > 1 && end <= details::round_plan_mask)
          return ops::user(U, flags | details::round_plan_bit | end);
      }
      return ops::user(U, flags & ~details::round_plan_bit);
    } else if constexpr ((flags & details::round_plan_bit) != 0) {
      if constexpr (no_timers && pos < (flags & details::round_plan_mask)) {
        return ops::delay_gates(U, 0, gates::defaults, true, false,
                                isa::delay_scope::next_round);
      } else {
        return ops::user(U, flags & ~(details::round_plan_mask | details::round_plan_bit));
      }
    }
    return U;
  }();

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
    u64 word = Fn::template value<Window, L, U, Obj>;
    // Self-owned 8-bit state block: the user Fn cannot write it. We re-read the
    // block from U (the entry seed carried it in; the wrapper is the only writer
    // afterwards), so a user Fn's marks in bits 32..39 are discarded.
    const u64 owned = uw::user_v(U) & details::stream_state_mask;
    word = uw::with_user(word,
                         (uw::user_v(word) & ~details::stream_state_mask) |
                             owned);
    // pre_gen: latch "no generator" into the owned block (a pipe node's upstream
    // produce is dynamic, so this one fact is still set per-round).
    if constexpr (Window == 0) {
      if constexpr (meta_objects::meta_empty_object_t<Obj>) {
        word = uw::with_user(word,
                             uw::user_v(word) | details::no_generator_bit);
      }
    }
    return word;
  }();

  template <u8 Window, u64 L, u64 U, meta_objects::meta_object_t Obj>
  static constexpr u64 value = [] {
    constexpr u64 word = request<Window, L, U, Obj>;
    const u8 base = ops::gates_of(word);
    const u8 m = details::drop_mask<Window, Obj>(L, word);
    const u8 g = static_cast<u8>(base & ~m);
    // No rule fired: keep the user's instruction verbatim so TIMER /
    // GATES_ARM survive. A fired rule rewrites it into GATES.
    return select64(m == 0, word, details::override_gates(word, g));
  }();
};

// Observe exactly one round (POS == I) and end the walk at the next one. Every
// window re-issues a whole GATES instruction, so no window depends on what the
// previous one left behind:
//   - POS == I              -> emit_bits (the observed round)
//   - POS == I + 1, window 0 -> stop (OBS only: no CONT/REC/GEN), end the walk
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
  static constexpr u16 gates_instruct =
      meta_core64::isa::encode(meta_core64::isa::f_gates, 0);
  static constexpr u16 keep_gates_instruct =
      static_cast<u16>((u16{keep_bits} << 3) | gates_instruct);
  static constexpr u16 emit_gates_instruct =
      static_cast<u16>((u16{emit_bits} << 3) | gates_instruct);
  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj>
  static constexpr u64 value = [] {
    const u64 w = U & ~meta_core64::uw::mail_mask;  // keep USER, rebuild MAIL
    constexpr meta_core64::u32 pos = meta_core64::lw::pos_v(L);
    if constexpr (pos == I) {
      return w | emit_gates_instruct;
    } else if constexpr (pos == I + 1 && W == 0) {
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
    const meta_core64::u32 pos = meta_core64::lw::pos_v(L);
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
