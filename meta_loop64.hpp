#pragma once

// ============================================================================
// meta_loop64: one round of the new model, plus a bounded driver for tests.
//
// A round uses W0-W3 with a generator or W2-W3 alone without one.
// A window that is entered calls `communicate` (which
// returns the user's final request word). EXT can request further instructions
// in that window. The gates decide whether the generator advances / the
// receiver runs; the post_rec gates decide whether the loop continues.
//
// f_delay_gates stages a gate pulse for a window of the same round: the target
// window (and, with `keep`, the rest of the round) seeds from that instruction
// instead of NOP, and `communicate = 0` turns the handshake off for it - the
// condition Fn is then never instantiated for that window.
//
// G_FINISH truncates the window chain: once a window sets it, the remaining
// windows are not entered at all, so their `communicate` (and therefore the
// condition Fn instantiated for their object) never happens. The round tail
// already selects the finishing window's gates, so nothing is lost.
//
// Truncation is instantiation saving only: `observed` / `consume` are read from
// the round's own gate byte (pre_rec when it ran, otherwise the window that
// ended the round), so FINISH and the non-communicating f_delay_gates windows
// never change what a for_each / for_each_forward callback is asked to do
// (AGENTS.md rule 10).
//
// Layering: this is the LOOP layer. It knows words, gates, and the meta-object
// protocol - it does NOT know about streams. The condition is whatever Fn the
// state carries (a plain Fn, or a stream wrapper such as meta_stream64's
// stream_cond64); the loop never names stream_cond64.
// ============================================================================

#include "meta_core64.hpp"
#include "meta_objects.hpp"

namespace meta_loop64 {

using meta_core64::u8;
using meta_core64::u16;
using meta_core64::u64;
using meta_core64::window_fn_t;
namespace lw = meta_core64::lw;
namespace gates = meta_core64::gates;
namespace isa = meta_core64::isa;
namespace uw = meta_core64::uw;

template <u64 Lv, u64 Uv, meta_objects::meta_object_t Rec,
          meta_objects::meta_object_t Gen, window_fn_t Fn>
struct state {
  static constexpr u64 L = Lv;
  static constexpr u64 U = Uv;
  using rec = Rec;
  using gen = Gen;
  using source = Gen;
  using fn  = Fn;
};

template <u64 Lv, u64 Uv, meta_objects::meta_object_t Rec, window_fn_t Fn>
struct single_state {
  static constexpr u64 L = Lv;
  static constexpr u64 U = Uv;
  using rec = Rec;
  using source = Rec;
  using fn = Fn;
};

// Bind the slot layout only at entry or on POP_GEN. Subsequent single steps
// never carry a generator, even across a chunk boundary.
template <u64 L, u64 U, meta_objects::meta_object_t Rec, window_fn_t Fn>
consteval auto single_entry() {
  constexpr u64 base = lw::with_flag(L, lw::pop_gen, false);
  if constexpr (requires { Fn::template single_looper<base, Rec>; })
    return single_state<Fn::template single_looper<base, Rec>, U, Rec, Fn>{};
  else
    return single_state<base, U, Rec, Fn>{};
}

template <u64 L, u64 U, meta_objects::meta_object_t Rec,
          meta_objects::meta_object_t Gen, window_fn_t Fn>
using entry_state = decltype([] {
  if constexpr (meta_objects::meta_empty_object_t<Gen>)
    return single_entry<L, U, Rec, Fn>();
  else
    return state<L, U, Rec, Gen, Fn>{};
}());

// Value-plane condition carrier: a seed user word plus a window Fn. It is
// deliberately NOT a meta object (no `apply` / `meta_set`), so the type-plane
// protocol can never mistake it for one; see AGENTS.md rule 9.
template <u64 Seed, window_fn_t Fn>
struct window_condition {
  static constexpr u64 seed = Seed;
  using function = Fn;
};

template <class T>
concept window_condition_t =
    requires {
      T::seed;
      typename T::function;
    } && window_fn_t<typename T::function>;

// Lazy "advance only when asked", so a false gate never instantiates the
// not-taken branch. G_INITIALIZE (the init gate) takes precedence over the
// ordinary advance/receive gates: it re-initializes the object instead of
// advancing or receiving (design: meta_states_looper.md "初始化／重置指令").
template <bool Init, bool Advance, meta_objects::meta_object_t Gen>
struct gen_action { using type = Gen; };
template <bool Advance, meta_objects::meta_object_t Gen>
struct gen_action<true, Advance, Gen> {
  using type = meta_objects::meta_object_initialize<Gen>;
};
template <meta_objects::meta_object_t Gen>
struct gen_action<false, true, Gen> { using type = meta_invoke<Gen>; };

template <bool Init, bool Receive, meta_objects::meta_object_t Rec,
          meta_objects::meta_object_t Gen>
struct rec_action { using type = Rec; };
template <bool Receive, meta_objects::meta_object_t Rec,
          meta_objects::meta_object_t Gen>
struct rec_action<true, Receive, Rec, Gen> {
  using type = meta_objects::meta_object_initialize<Rec>;
};
template <meta_objects::meta_object_t Rec, meta_objects::meta_object_t Gen>
struct rec_action<false, true, Rec, Gen> {
  using type = meta_objects::meta_object_invoke<Rec, Gen>;
};

// Saturating decrement: subtract 1 only when non-zero (mask-blended).
constexpr u8 tick8(u8 c) noexcept {
  return static_cast<u8>(c - static_cast<u8>(c != 0));
}
constexpr u64 tick(u64 flags) noexcept {
  return lw::with_t0(lw::with_t1(flags, tick8(lw::t1_v(flags))),
                     tick8(lw::t0_v(flags)));
}

// Apply the user's final request word to the looper word (one u64 in/out).
constexpr u64 settle(u64 looper, u64 user_word) noexcept {
  return meta_core64::apply(looper, uw::mail_v(user_word));
}

// ===== f_delay_gates: a gate pulse staged for a window =====
inline constexpr u16 mail_nop = isa::encode(isa::f_nop, 0);

// A request to stage a future pulse leaves the current window's seed in force.
constexpr u16 settled_mail(u16 mail, u8 window, u16 seed = mail_nop) noexcept {
  const bool future = isa::is_delay(mail) &&
                      (isa::delay_next_round(mail) || isa::delay_stage(mail) > window);
  return meta_core64::select16(future, seed, mail);
}

// The pending delay covers `window` once its stage window is reached (a stage
// that already passed applies at the window that stages it).
constexpr bool delay_fires(u16 mail, bool has_delay, u8 window) noexcept {
  return has_delay && (isa::delay_stage(mail) <= window);
}
// It stays pending while still waiting for its stage window, or when `keep`
// makes it the policy for the rest of the round.
constexpr bool delay_survives(u16 mail, bool has_delay, u8 window) noexcept {
  return has_delay &&
         ((isa::delay_stage(mail) > window) || isa::delay_keep(mail));
}
// `communicate = 0` turns the handshake off for the windows the delay covers.
constexpr bool delay_negotiates(u16 mail, bool has_delay, u8 window) noexcept {
  return !delay_fires(mail, has_delay, window) || isa::delay_communicate(mail);
}
constexpr u16 delay_seed(u16 mail, bool has_delay, u8 window) noexcept {
  return meta_core64::select16(delay_fires(mail, has_delay, window), mail,
                               mail_nop);
}

// Pending delay after `window`: a freshly staged instruction replaces the
// pending one, and either way it only survives when it still has windows left
// to cover - waiting for a future stage window, or `keep` extending it to the
// rest of the round. A stage that already passed therefore applies at the
// staging window and is not carried on.
constexpr u16 next_delay_mail(u16 staged_mail, bool staged,
                              u16 pending, u8 window) noexcept {
  const u16 mail = meta_core64::select16(staged, staged_mail, pending);
  // keep still applies the other gates, but FWD pulses only on first coverage.
  constexpr u16 fwd_mask =
      isa::encode(isa::f_nop, u16{gates::fwd} << isa::dg_gates_shift);
  return static_cast<u16>(mail & ~meta_core64::select16(
      delay_fires(mail, isa::is_delay(mail), window), fwd_mask, u16{0}));
}
constexpr bool next_delay_has(u16 mail, bool staged, bool has_pending,
                              u8 window) noexcept {
  return (staged || has_pending) && delay_survives(mail, true, window);
}

template <class S>
inline constexpr u64 round_entry_word = [] {
  using fn = typename S::fn;
  if constexpr (!requires { typename S::gen; } &&
                requires { fn::template round_entry<S::L, S::U, typename S::rec>; })
    return fn::template round_entry<S::L, S::U, typename S::rec>;
  else if constexpr (requires {
                  fn::template round_entry<S::L, S::U, typename S::rec,
                                           typename S::gen>;
                })
    return fn::template round_entry<S::L, S::U, typename S::rec, typename S::gen>;
  else
    return S::U;
}();

template <class S>
inline constexpr u64 round_entry_looper = [] {
  using fn = typename S::fn;
  if constexpr (!requires { typename S::gen; } &&
                requires { fn::template round_entry_looper<S::L, S::U, typename S::rec>; })
    return fn::template round_entry_looper<S::L, S::U, typename S::rec>;
  else if constexpr (requires {
                  fn::template round_entry_looper<S::L, S::U, typename S::rec,
                                                  typename S::gen>;
                })
    return fn::template round_entry_looper<S::L, S::U, typename S::rec,
                                           typename S::gen>;
  else
    return S::L;
}();

template <class S>
inline constexpr u16 round_delay = [] {
  constexpr u16 mail = uw::mail_v(round_entry_word<S>);
  if constexpr (isa::delay_next_round(mail)) {
    static_assert(isa::valid(mail), "meta_loop64: invalid round-entry delay");
    return isa::delay_local(mail);
  } else {
    return mail_nop;
  }
}();

constexpr u64 stage_next_round(u64 word, u64 request, bool negotiated) noexcept {
  const u16 mail = uw::mail_v(request);
  return uw::with_mail(word, meta_core64::select16(
      negotiated && isa::delay_next_round(mail), mail, uw::mail_v(word)));
}

constexpr bool staged_local_delay(u64 request, bool negotiated) noexcept {
  const u16 mail = uw::mail_v(request);
  return negotiated && isa::is_delay(mail) && !isa::delay_next_round(mail);
}

constexpr u64 begin_window(u64 looper, u8 window) noexcept {
  return lw::with_window(looper & ~(u64{gates::fwd} << lw::gates_shift), window);
}

constexpr u64 finish_round(u64 looper, u8 final_g) noexcept {
  const u16 pos = lw::pos_v(looper);
  const bool terminal = pos == lw::pos_max;
  const u8 base_g = terminal ? u8{0} : final_g;
  const auto settled_gates = static_cast<u8>(base_g & ~(gates::finish | gates::fwd));
  const u64 settled = lw::with_window(lw::with_gates(looper, settled_gates), 0);
  const u16 next_pos = terminal ? pos : static_cast<u16>(pos + 1);
  return lw::with_pos(tick(settled & ~lw::type_mask), next_pos);
}

// Only EXT instantiates this path. The register is a type, not a value or a
// sentinel: void is a valid operand. All control bits live in L.
template <u64 L, u64 U, class T>
struct ext_result {
  static constexpr u64 control = L & ~(lw::ext_mask | lw::fuel_mask);
  static constexpr u64 request = U;
  using type = T;
};

template <u64 L, u64 U, meta_objects::meta_object_t Obj, window_fn_t Fn, class T>
consteval auto execute_ext() {
  constexpr u16 mail = uw::mail_v(U);
  constexpr u8 op = isa::opcode(mail);
  constexpr u8 window = lw::window_v(L);
  static_assert(isa::valid(mail), "invalid EXT instruction");
  using reg = typename decltype([] {
    if constexpr (op == isa::x_uplcmpt)
      return std::type_identity<typename Fn::template operand<window, L, U, Obj>>{};
    else if constexpr (op == isa::x_clrcmpt)
      return std::type_identity<void>{};
    else
      return std::type_identity<T>{};
  }())::type;
  constexpr u64 updated = [] {
    if constexpr (op == isa::x_pop_gen) {
      return lw::set_flag(L, lw::pop_gen);
    } else if constexpr (op == isa::x_cmpt) {
      static_assert(lw::t_ready_v(L), "CMPT requires UPLCMPT in this step");
      using rhs = typename Fn::template operand<window, L, U, Obj>;
      return (L & ~lw::t_eq_mask) | lw::t_valid_mask |
             (meta_core64::mask64(std::is_same_v<T, rhs>) & lw::t_eq_mask);
    } else if constexpr (op == isa::x_uplcmpt) {
      return (L & ~lw::type_mask) | lw::t_ready_mask;
    } else {
      return L & ~lw::type_mask;
    }
  }();
  if constexpr (!isa::more(mail) || lw::fuel_v(L) == 0) {
    static_assert(!isa::more(mail), "EXT MORE exhausted window fuel");
    return ext_result<updated, U, reg>{};
  } else {
    constexpr u64 next = lw::with_fuel(updated, lw::fuel_v(L) - 1);
    constexpr u64 ack = uw::with_mail(U, isa::ack(
        0, isa::reason_ok, lw::t0_v(next) != 0, lw::t1_v(next) != 0));
    constexpr u64 reply = Fn::template value<window, next, ack, Obj>;
    constexpr u16 last = uw::mail_v(reply);
    if constexpr (isa::is_ext(last)) {
      return execute_ext<next, reply, Obj, Fn, reg>();
    } else {
      static_assert(isa::valid(last), "invalid instruction after EXT");
      if constexpr (isa::is_ack(last))
        return ext_result<next, uw::with_mail(reply, mail), reg>{};
      else
        return ext_result<next, reply, reg>{};
    }
  }
}

// A condition may constrain effective gates without replacing the request.
template <window_fn_t Fn, meta_objects::meta_object_t Obj, u16 Seed, u64 L, u64 U>
consteval u64 constrain_gates(u64 applied) {
  constexpr u8 window = lw::window_v(L);
  if constexpr (requires { Fn::template post_drop_gates<window, Seed, L, U, Obj>; }) {
    constexpr u8 drop = Fn::template post_drop_gates<window, Seed, L, U, Obj>;
    return lw::with_gates(applied, static_cast<u8>(lw::gates_v(applied) & ~drop));
  } else {
    return applied;
  }
}

// One window of the round.
//   Enter     : false when an earlier window finished the round; a truncated
//               window runs neither the handshake nor `apply`, and its object
//               is never instantiated (meta_states_looper.md §12).
//   Negotiate : false when a pending f_delay_gates instruction covers this
//               window and asks for no handshake - `communicate` is then not
//               instantiated for this window's object at all.
//   Seed      : the mail the window starts from (NOP, or the staged delay).
// `request` is the raw word the handshake produced (so the step can tell a
// freshly staged delay); `word` is the settled one the next window inherits.
template <bool Enter, bool Negotiate, u8 Window, u16 Seed, u64 Looper,
          u64 PrevRequest, meta_objects::meta_object_t Obj, window_fn_t Fn,
          class T = void>
struct window_exchange {
  using reg = T;
  static constexpr u64 request = PrevRequest;
  static constexpr u64 word    = PrevRequest;
  static constexpr u64 looper  = Looper;
  static constexpr bool staged = false;
};

template <u8 Window, u16 Seed, u64 Looper, u64 PrevRequest,
          meta_objects::meta_object_t Obj, window_fn_t Fn, class T>
struct window_exchange<true, true, Window, Seed, Looper, PrevRequest, Obj, Fn, T> {
  using reg = T;
  static constexpr u64 seed_word = uw::with_mail(PrevRequest, Seed);
  static constexpr u64 request =
      meta_core64::communicate<Looper, seed_word, Obj, Fn>();
  static constexpr u16 settled = settled_mail(uw::mail_v(request), Window, Seed);
  static constexpr u64 word    = uw::with_mail(request, settled);
  static constexpr u64 applied = [] {
    // A negotiated request composes with the delay's gate pulse, not with the
    // gates inherited from the previous window. An accepted seed is applied once.
    constexpr u64 base = isa::is_delay(Seed) && Seed != settled
                             ? settle(Looper, Seed)
                             : Looper;
    return settle(base, settled);
  }();
  static constexpr u64 looper = constrain_gates<Fn, Obj, Seed, Looper, word>(applied);
  static constexpr bool staged = true;
};

template <u8 Window, u16 Seed, u64 Looper, u64 PrevRequest,
          meta_objects::meta_object_t Obj, window_fn_t Fn, class T>
  requires (isa::is_ext(uw::mail_v(meta_core64::communicate<
      Looper, uw::with_mail(PrevRequest, Seed), Obj, Fn>())))
struct window_exchange<true, true, Window, Seed, Looper, PrevRequest, Obj, Fn, T> {
  static constexpr u64 initial = meta_core64::communicate<
      Looper, uw::with_mail(PrevRequest, Seed), Obj, Fn>();
  static constexpr u64 start = settle(Looper, Seed) | lw::ext_mask | lw::fuel_mask;
  using execution = decltype(execute_ext<start, initial, Obj, Fn, T>());
  using reg = typename execution::type;
  static constexpr u64 request = execution::request;
  static constexpr u16 settled = settled_mail(uw::mail_v(request), Window, Seed);
  static constexpr u64 word = uw::with_mail(request, settled);
  static constexpr u64 applied = isa::is_ext(settled) || settled == Seed
      ? execution::control : settle(execution::control, settled);
  static constexpr u64 looper = constrain_gates<Fn, Obj, Seed, Looper, word>(applied);
  static constexpr bool staged = true;
};

template <u8 Window, u16 Seed, u64 Looper, u64 PrevRequest,
          meta_objects::meta_object_t Obj, window_fn_t Fn, class T>
struct window_exchange<true, false, Window, Seed, Looper, PrevRequest, Obj, Fn, T> {
  using reg = T;
  static constexpr u64 request = uw::with_mail(PrevRequest, Seed);
  static constexpr u64 word    = request;
  static constexpr u64 looper  = settle(Looper, settled_mail(Seed, Window));
  static constexpr bool staged = false;
};

template <class S>
struct step {
  using Fn = typename S::fn;
  using cond = Fn;   // the condition is whatever the state carries

  // Each window starts a fresh mail slot: the condition re-issues its policy
  // every window instead of inheriting the previous window's ACK. A window that
  // a pending f_delay_gates instruction covers seeds with that instruction
  // instead of NOP. The pending slot is one u16 + one bool per round.

  // A carried delay becomes round-local at entry and can also seed window 0.
  static constexpr bool position_halt = lw::pos_v(S::L) == lw::pos_max;
  static constexpr u64 Lentry = round_entry_looper<S>;
  static constexpr u16 delay0 = round_delay<S>;
  static constexpr bool has_delay0 = isa::is_delay(delay0);
  static constexpr u16 seed0 = delay_seed(delay0, has_delay0, 0);
  static constexpr u64 L0 = begin_window(Lentry, 0);
  static constexpr u64 U0 = uw::with_mail(round_entry_word<S>, seed0);
  using w0 = window_exchange<!position_halt,
                             delay_negotiates(delay0, has_delay0, 0),
                             0, seed0, L0, U0, typename S::gen, cond>;
  static constexpr u64 R0 = w0::word;
  static constexpr u64 L0a = w0::looper;
  static constexpr u8 g0 = lw::gates_v(L0a);

  // Pending delay entering the next window: a freshly staged instruction
  // replaces the pending one; otherwise it survives only while it still waits
  // for its stage window, or when `keep` extends it to the rest of the round.
  static constexpr bool staged0 = staged_local_delay(w0::request, w0::staged);
  static constexpr u16 delay1 = next_delay_mail(uw::mail_v(w0::request), staged0,
                                                delay0, 0);
  static constexpr bool has_delay1 =
      next_delay_has(delay1, staged0, has_delay0, 0);

  // G_CONTINUE is the master gate; G_FINISH ends the round at the window that
  // sets it (later windows are never entered, the bit is consumed at the round
  // tail). A finishing pre_gen window also suppresses its own advance.
  // A 16-bit POS at its max is a terminal sentinel: the round halts before any
  // window is entered, unconditionally.
  static constexpr bool entered = !position_halt && (g0 & gates::cont) != 0;
  static constexpr bool fin0 = position_halt || (g0 & gates::finish) != 0;
  static constexpr bool enter1 = entered && !fin0;
  using gen1 = typename gen_action<(g0 & gates::init) != 0 && !fin0,
                                   (g0 & gates::gen) != 0 && !fin0,
                                   typename S::gen>::type;

  // window 1: post_gen sees the advanced generator; skipped when window 0
  // finished the round. A pending delay may also suppress its handshake.
  static constexpr u16 seed1 = delay_seed(delay1, has_delay1, 1);
  static constexpr u64 L1 = begin_window(L0a, 1);
  static constexpr u64 U1 = uw::with_mail(R0, seed1);
  using w1 = window_exchange<!fin0, delay_negotiates(delay1, has_delay1, 1), 1,
                             seed1, L1, U1, gen1, cond, typename w0::reg>;
  static constexpr u64 R1 = w1::word;
  static constexpr u64 L1a = w1::looper;
  static constexpr u8 g1_raw = lw::gates_v(L1a);
  static constexpr bool fin1 = enter1 && (g1_raw & gates::finish) != 0;
  static constexpr bool enter2 = enter1 && !fin1;
  // A halt (window 0/1 dropped CONT) is latched: later windows must not re-open
  // it, so their stop bits are cleared.
  static constexpr bool halt1 = !enter1 || (g1_raw & gates::cont) == 0;
  static constexpr u8 mask1 =
      static_cast<u8>(~meta_core64::select8(halt1, gates::stop_mask, u8{0}));
  static constexpr u8 g1 = static_cast<u8>(g1_raw & mask1);

  static constexpr bool staged1 = staged_local_delay(w1::request, w1::staged);
  static constexpr u16 delay2 =
      next_delay_mail(uw::mail_v(w1::request), staged1, delay1, 1);
  static constexpr bool has_delay2 =
      next_delay_has(delay2, staged1, has_delay1, 1);

  // window 2: pre_rec sees the receiver, and its gates decide the receive;
  // skipped when window 0 or 1 finished the round.
  static constexpr u16 seed2 = delay_seed(delay2, has_delay2, 2);
  static constexpr u64 L2 = begin_window(L1a, 2);
  static constexpr u64 U2 = uw::with_mail(R1, seed2);
  using w2 = window_exchange<!fin0 && !fin1,
                             delay_negotiates(delay2, has_delay2, 2), 2,
                             seed2, L2, U2, typename S::rec, cond, typename w1::reg>;
  static constexpr u64 R2 = w2::word;
  static constexpr u64 L2a =
      lw::with_gates(w2::looper,
                     static_cast<u8>(lw::gates_v(w2::looper) & mask1));
  static constexpr u8 g2 = lw::gates_v(L2a);
  // G_INITIALIZE takes precedence over receive; a finish in an earlier window
  // suppresses the receive entirely.
  using rec1 = typename rec_action<enter2 && (g2 & gates::init) != 0,
                                   enter2 && (g2 & gates::rec) != 0,
                                   typename S::rec, gen1>::type;
  static constexpr bool fin2 = enter2 && (g2 & gates::finish) != 0;
  static constexpr bool enter3 = enter2 && !fin2;

  static constexpr bool staged2 = staged_local_delay(w2::request, w2::staged);
  static constexpr u16 delay3 =
      next_delay_mail(uw::mail_v(w2::request), staged2, delay2, 2);
  static constexpr bool has_delay3 =
      next_delay_has(delay3, staged2, has_delay2, 2);

  // window 3: post_rec sees the updated receiver; its gates decide the loop.
  // Skipped when an earlier window finished the round.
  static constexpr u16 seed3 = delay_seed(delay3, has_delay3, 3);
  static constexpr u64 L3 = begin_window(L2a, 3);
  static constexpr u64 U3 = uw::with_mail(R2, seed3);
  using w3 = window_exchange<!fin0 && !fin1 && !fin2,
                             delay_negotiates(delay3, has_delay3, 3), 3,
                             seed3, L3, U3, rec1, cond, typename w2::reg>;
  static constexpr u64 R3 = w3::word;
  static constexpr u64 L3a = w3::looper;
  static constexpr bool halt2 = !enter3 || (g2 & gates::cont) == 0;
  static constexpr u8 mask2 =
      static_cast<u8>(~meta_core64::select8(halt2, gates::stop_mask, u8{0}));
  static constexpr u8 g3 =
      static_cast<u8>(lw::gates_v(L3a) & mask1 & mask2);

  // The window that finished the round supplies the final gates.
  static constexpr u8 final_g =
      meta_core64::select8(position_halt, u8{0},
      meta_core64::select8(fin0, g0,
      meta_core64::select8(fin1, g1,
      meta_core64::select8(fin2 || !enter3, g2, g3))));

  static constexpr bool cont = entered && (final_g & gates::cont) != 0;
  // The ending window decides observation, including when FINISH cuts the
  // round short or the window settles preloaded gates without a handshake.
  static constexpr bool obs = (final_g & gates::obs) != 0;
  static constexpr bool observed = obs && cont;
  static constexpr bool consume = ((enter2 ? g2 : final_g) & gates::consume) != 0;

  static consteval auto forward_object() {
    if constexpr (position_halt)
      return std::type_identity<void>{};
    else if constexpr (enter3 && (g3 & gates::fwd) != 0)
      return std::type_identity<rec1>{};
    else if constexpr (enter2 && (g2 & gates::fwd) != 0)
      return std::type_identity<typename S::rec>{};
    else if constexpr (enter1 && (g1 & gates::fwd) != 0)
      return std::type_identity<gen1>{};
    else if constexpr ((g0 & gates::fwd) != 0)
      return std::type_identity<typename S::gen>{};
    else
      return std::type_identity<void>{};
  }

  // Accounting happens once per round, from the window that actually ended it.
  static constexpr u64 settled_base =
      enter3 ? L3a : (enter2 ? L2a : (enter1 ? L1a : L0a));
  static constexpr u64 L4 = finish_round(settled_base, final_g);
  static constexpr u64 U4 = [] {
    if constexpr (cont) {
      u64 word = stage_next_round(R3, w0::request, w0::staged);
      word = stage_next_round(word, w1::request, w1::staged);
      word = stage_next_round(word, w2::request, w2::staged);
      return stage_next_round(word, w3::request, w3::staged);
    } else {
      return R3;
    }
  }();

  using next = decltype([] {
    if constexpr (lw::flag_v(L4, lw::pop_gen))
      return single_entry<L4, U4, rec1, Fn>();
    else
      return state<L4, U4, rec1, gen1, Fn>{};
  }());
  static constexpr bool forward_direction =
      lw::flag_v(next::L, lw::forward_direction);
};

template <u64 L, u64 U, meta_objects::meta_object_t Rec, window_fn_t Fn>
struct step<single_state<L, U, Rec, Fn>> {
  using S = single_state<L, U, Rec, Fn>;
  static constexpr bool enter2 = lw::pos_v(L) != lw::pos_max;
  static constexpr u16 delay2 = round_delay<S>;
  static constexpr bool has_delay2 = isa::is_delay(delay2);
  static constexpr u16 seed2 = delay_seed(delay2, has_delay2, 2);
  static constexpr u64 L2 = begin_window(round_entry_looper<S>, 2);
  using w2 = window_exchange<enter2, delay_negotiates(delay2, has_delay2, 2),
                             2, seed2, L2, round_entry_word<S>, Rec, Fn>;
  static constexpr u64 L2a = w2::looper;
  static constexpr u8 g2 = enter2 ? lw::gates_v(L2a) : u8{0};
  using rec1 = typename gen_action<(g2 & gates::init) != 0,
                                   (g2 & gates::rec) != 0, Rec>::type;

  static constexpr bool enter3 = enter2 && (g2 & gates::finish) == 0;
  static constexpr bool staged2 = staged_local_delay(w2::request, w2::staged);
  static constexpr u16 delay3 =
      next_delay_mail(uw::mail_v(w2::request), staged2, delay2, 2);
  static constexpr bool has_delay3 = next_delay_has(delay3, staged2, has_delay2, 2);
  static constexpr u16 seed3 = delay_seed(delay3, has_delay3, 3);
  static constexpr u64 L3 = begin_window(L2a, 3);
  using w3 = window_exchange<enter3, delay_negotiates(delay3, has_delay3, 3),
                             3, seed3, L3, w2::word, rec1, Fn, typename w2::reg>;
  static constexpr u64 R3 = w3::word;
  static constexpr bool halt2 = !enter3 || (g2 & gates::cont) == 0;
  static constexpr u8 final_g = enter3
      ? static_cast<u8>(lw::gates_v(w3::looper) &
                        ~meta_core64::select8(halt2, gates::stop_mask, 0))
      : g2;
  static constexpr bool cont = (final_g & gates::cont) != 0;
  static constexpr bool obs = (final_g & gates::obs) != 0;
  static constexpr bool observed = obs && cont;
  static constexpr bool consume = (g2 & gates::consume) != 0;

  static consteval auto forward_object() {
    if constexpr (enter3 && (final_g & gates::fwd) != 0)
      return std::type_identity<rec1>{};
    else if constexpr ((g2 & gates::fwd) != 0)
      return std::type_identity<Rec>{};
    else
      return std::type_identity<void>{};
  }

  static constexpr u64 L4 = lw::with_flag(
      finish_round(enter3 ? w3::looper : L2a, final_g), lw::pop_gen, false);
  static constexpr u64 U4 = cont ? stage_next_round(
      stage_next_round(R3, w2::request, w2::staged), w3::request, w3::staged) : R3;
  using next = single_state<L4, U4, rec1, Fn>;
  static constexpr bool forward_direction = lw::flag_v(L4, lw::forward_direction);
};

template <u64 L, u64 U, meta_objects::meta_object_t Rec, window_fn_t Fn>
struct step<state<L, U, Rec, meta_objects::meta_empty_o, Fn>>
    : step<decltype(single_entry<L, U, Rec, Fn>())> {};

// With identical default gates and no timers, the four settlements reduce to
// one advance, one receive, and the same round tail.
template <class S>
  requires (requires { typename S::gen; } &&
            !meta_objects::meta_empty_object_t<typename S::gen> &&
            round_delay<S> == isa::delay(0, gates::defaults, true, false) &&
            lw::t0_v(S::L) == 0 && lw::t1_v(S::L) == 0 &&
            lw::pos_v(S::L) != lw::pos_max)
struct step<S> {
  struct preset_window {
    static constexpr bool staged = false;
  };
  using w0 = preset_window;
  using w1 = preset_window;
  using w2 = preset_window;
  using w3 = preset_window;
  static constexpr u64 R3 = uw::with_mail(round_entry_word<S>, round_delay<S>);
  static constexpr u8 final_g = gates::defaults;
  static constexpr bool halt2 = false;
  static constexpr bool cont = (final_g & gates::cont) != 0;
  static constexpr bool obs = (final_g & gates::obs) != 0;
  static constexpr bool observed = obs && cont;
  static constexpr bool consume = (final_g & gates::consume) != 0;

  static consteval auto forward_object() { return std::type_identity<void>{}; }

  using gen1 = typename gen_action<false, true, typename S::gen>::type;
  using rec1 = typename rec_action<false, true, typename S::rec, gen1>::type;
  using next = state<finish_round(round_entry_looper<S>, final_g), R3, rec1,
                     gen1, typename S::fn>;
  static constexpr bool forward_direction =
      lw::flag_v(next::L, lw::forward_direction);
};

// Bounded driver: stop when the loop ends or the round budget is spent.
template <class S, std::size_t Rounds, int Calls, bool Cont>
struct run_impl;

template <class S, std::size_t Rounds, int Calls>
struct run_impl<S, Rounds, Calls, false> {
  using state = S;
  static constexpr int calls_total = Calls;
  static constexpr std::size_t rounds_left = Rounds;
};

// Budget exhausted: stop even though the loop wanted to continue.
template <class S, int Calls>
struct run_impl<S, 0, Calls, true> {
  using state = S;
  static constexpr int calls_total = Calls;
  static constexpr std::size_t rounds_left = 0;
};

template <class S, std::size_t Rounds, int Calls>
struct run_impl<S, Rounds, Calls, true> {
  using st = step<S>;
  static constexpr int here = Calls + static_cast<int>(st::observed);
  using tail = run_impl<typename st::next, Rounds - 1, here, st::cont>;
  using state = typename tail::state;
  static constexpr int calls_total = tail::calls_total;
  static constexpr std::size_t rounds_left = tail::rounds_left;
};

template <class S, std::size_t Rounds>
struct run {
  using st = step<S>;
  using impl = run_impl<typename st::next, Rounds - 1,
                        static_cast<int>(st::observed), st::cont>;
  using state = typename impl::state;
  static constexpr int calls = impl::calls_total;
  static constexpr std::size_t rounds_left = impl::rounds_left;
};

}  // namespace meta_loop64
