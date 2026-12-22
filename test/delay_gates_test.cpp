#include "meta_stream64.hpp"
#include "meta_loop64.hpp"
#include "meta_iostream.hpp"
#include "meta_stream_algorithms.hpp"

using namespace meta_core64;
using namespace meta_loop64;
using namespace meta_stream64;
using namespace meta_iostream;
using meta_objects::meta_object_t;
using meta_objects::meta_produce_t;

// The staged pulse: default gates without receive, plus a one-shot FWD.
inline constexpr u8 staged = static_cast<u8>(
    gates::cont | gates::gen | gates::obs | gates::fwd | gates::consume);

using gen4 = index_sequence_istream<4>;
using rec4 = meta_ios::transform<identity_fn>;

inline constexpr u64 base_word = lw::make(gates::defaults, 0, 0, 0, 0);

// Emit the delay word. `communicate` converges on it through its "same request"
// rule (key_of repeats), so no extra fixpoint bookkeeping is needed here.
constexpr u64 stage_word(u64 U, u8 stage, u8 g, bool keep,
                         bool communicate) noexcept {
  return ops::delay_gates(U, stage, g, keep, communicate);
}

// Stages one delay in window `From`, accepting every other window's seed.
template <u8 From, u8 Stage, u8 G, bool Keep, bool Com, u8 Skip1, u8 Skip2>
struct stage_at {
  template <u8 W, u64 L, u64 U, class Obj>
  static constexpr u64 value = [] {
    static_assert(W != Skip1 && W != Skip2,
                  "f_delay_gates with communicate = 0 must not instantiate the "
                  "condition for that window");
    return W == From ? stage_word(U, Stage, G, Keep, Com) : U;
  }();
};

// ---- target window only: one shot, no handshake there ----
consteval bool target_window_only() {
  using Fn = stage_at<0, 2, staged, false, false, 2, 0xFF>;
  using S = state<base_word, 0, rec4, gen4, Fn>;
  using st = step<S>;

  // The staging window is left alone: it gets the plain default pulse even
  // though its own request was the delay instruction.
  static_assert(st::g0 == gates::defaults);
  // The target window is seeded by the instruction and never negotiates.
  static_assert(st::g2 == staged);
  static_assert((st::g2 & gates::rec) == 0);
  static_assert(st::consume && st::observed);
  // keep = 0: window 3 is an ordinary window again.
  static_assert(st::g3 == gates::defaults);
  static_assert(st::cont);
  return true;
}
static_assert(target_window_only());

// ---- keep: the staged pulse covers the rest of the round ----
consteval bool keep_rest_of_round() {
  using Fn = stage_at<0, 2, staged, true, false, 2, 3>;
  using S = state<base_word, 0, rec4, gen4, Fn>;
  using st = step<S>;

  static_assert(st::g2 == staged);
  static_assert(st::g3 == (staged & ~gates::fwd)); // keep does not repeat FWD
  static_assert(std::same_as<typename decltype(st::forward_object())::type, rec4>);
  static_assert(st::cont);
  return true;
}
static_assert(keep_rest_of_round());

struct preset_next_round {
  template <u8 W, u64 L, u64 U, meta_object_t Obj>
  static constexpr u64 value = [] {
    static_assert(lw::pos_v(L) != 1, "the preloaded round must not negotiate");
    if constexpr (W == 3 && lw::pos_v(L) == 0)
      return ops::delay_gates(U, 0, gates::defaults, true, false,
                              isa::delay_scope::next_round);
    else
      return U;
  }();
};

using cross_first = step<state<base_word, 0, rec4, gen4, preset_next_round>>;
using cross_middle = step<cross_first::next>;
using cross_resumed = step<cross_middle::next>;
static_assert(cross_first::w3::staged && cross_middle::observed && cross_middle::consume);
static_assert(meta_produce_t<cross_middle::next::rec>::value == 2);
static_assert(cross_resumed::w0::staged && cross_resumed::w3::staged);

struct stage_quiet_receive {
  template <u8 W, u64 L, u64 U, meta_object_t Obj>
  static constexpr u64 value = [] {
    if constexpr (lw::pos_v(L) == 0 && W == 1)
      return ops::delay_gates(U, 2, staged, false, false, isa::delay_scope::next_round);
    else
      return U;
  }();
};

using quiet_first = step<state<base_word, 0, rec4, gen4, stage_quiet_receive>>;
using quiet_next = step<quiet_first::next>;
static_assert(meta_produce_t<quiet_first::next::rec>::value == 1);
static_assert(quiet_next::w1::staged && !quiet_next::w2::staged && quiet_next::w3::staged);
static_assert(std::same_as<quiet_first::next::rec, quiet_next::next::rec>);

// ---- communicate = 1: the delay is applied first, then the handshake ----
struct inspect_and_accept {
  template <u8 W, u64 L, u64 U, class Obj>
  static constexpr u64 value = [] {
    if constexpr (W == 2) {
      static_assert(lw::gates_v(L) == staged,
                    "the delay must be applied before the handshake");
      static_assert(isa::ack_mirror(uw::mail_v(U)) == staged,
                    "the ACK mirrors the staged gates");
    }
    return W == 0 ? stage_word(U, 2, staged, false, true) : U;
  }();
};

consteval bool accept_delay_in_handshake() {
  using S = state<base_word, 0, rec4, gen4, inspect_and_accept>;
  using st = step<S>;
  // Returning the seeded word unchanged keeps the staged gates.
  static_assert(st::g2 == staged);
  static_assert((st::g2 & gates::rec) == 0);
  return true;
}
static_assert(accept_delay_in_handshake());

// ---- communicate = 1: the condition may override the staged gates ----
// A condition sees the accepted request through the ACK mirror, so it can tell
// the staged pulse apart from an ordinary yield.
struct override_at_target {
  template <u8 W, u64 L, u64 U, class Obj>
  static constexpr u64 value = [] {
    const u16 mail = uw::mail_v(U);
    if (W == 0) return stage_word(U, 2, staged, false, true);
    if (W == 2 && isa::is_ack(mail) && isa::ack_mirror(mail) == staged) {
      return ops::gates(U, gates::defaults);   // user instruction wins
    }
    return U;
  }();
};

consteval bool override_in_handshake() {
  using S = state<base_word, 0, rec4, gen4, override_at_target>;
  using st = step<S>;
  static_assert(st::g2 == gates::defaults);
  static_assert((st::g2 & gates::rec) != 0);
  return true;
}
static_assert(override_in_handshake());

struct arm_during_kept_delay {
  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj>
  static constexpr u64 value = [] {
    if constexpr (W == 0) return stage_word(U, 2, staged, true, true);
    if constexpr (W == 2) return ops::timer(U, 2, 3);
    if constexpr (W == 3) {
      static_assert((isa::ack_mirror(uw::mail_v(U)) & gates::fwd) == 0);
      return ops::gates(U, gates::defaults);
    }
    return U;
  }();
};

using kept_timer = step<state<base_word, 0, rec4, gen4, arm_during_kept_delay>>;
static_assert(kept_timer::g2 == (staged & ~gates::obs));
static_assert(!kept_timer::observed && kept_timer::consume && kept_timer::cont);
static_assert((kept_timer::g3 & gates::rec) != 0,
              "keep + communicate must still negotiate in later windows");

struct stage_during_active_delay {
  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj>
  static constexpr u64 value = [] {
    if constexpr (W == 0) return stage_word(U, 2, staged, false, true);
    if constexpr (W == 2) return stage_word(U, 3, gates::cont, false, false);
    if constexpr (W == 3) static_assert(W != 3, "the new delay must skip post_rec");
    return U;
  }();
};

using restaged = step<state<base_word, 0, rec4, gen4, stage_during_active_delay>>;
static_assert(restaged::g2 == staged && restaged::g3 == gates::cont);
static_assert(!restaged::observed && restaged::consume,
              "post_rec owns OBS, while pre_rec still owns CONSUME");

// ---- a stage that already passed applies where it is staged, once ----
consteval bool past_stage_is_immediate() {
  using Fn = stage_at<1, 0, staged, false, true, 0xFF, 0xFF>;
  using S = state<base_word, 0, rec4, gen4, Fn>;
  using st = step<S>;

  static_assert(st::g0 == gates::defaults);   // window 0 untouched
  static_assert(st::g1 == staged);            // applied at the staging window
  static_assert(st::g2 == gates::defaults);   // keep = 0: not carried
  return true;
}
static_assert(past_stage_is_immediate());

// ---- a later delay replaces the pending one ----
struct replace_pending {
  template <u8 W, u64 L, u64 U, class Obj>
  static constexpr u64 value = [] {
    if (W == 0) return stage_word(U, 2, staged, false, true);
    if (W == 1) return stage_word(U, 3, gates::obs | gates::cont, false, true);
    return U;
  }();
};

consteval bool later_stage_wins() {
  using S = state<base_word, 0, rec4, gen4, replace_pending>;
  using st = step<S>;
  // The window-0 request was superseded before it could fire.
  static_assert(st::g2 == gates::defaults);
  static_assert(st::g3 == (gates::obs | gates::cont));
  return true;
}
static_assert(later_stage_wins());

// ---- a delay never crosses the round boundary ----
struct stage_first_round_only {
  template <u8 W, u64 L, u64 U, class Obj>
  static constexpr u64 value = [] {
    if (W != 0 || lw::pos_v(L) != 0) return U;
    return stage_word(U, 3, staged, true, false);
  }();
};

consteval bool round_local() {
  using S = state<base_word, 0, rec4, gen4, stage_first_round_only>;
  using st = step<S>;
  static_assert(st::g3 == staged);            // first coverage is window 3
  using st2 = step<typename st::next>;
  static_assert(st2::g0 == gates::defaults);  // round 2 starts clean
  static_assert(st2::g3 == gates::defaults);  // and nothing stays staged
  return true;
}
static_assert(round_local());

// A one-shot pre_rec pulse does not decide OBS for a later post_rec.
inline constexpr u8 staged_quiet =
    static_cast<u8>(staged & ~gates::obs);

consteval bool ending_window_decides_observation() {
  using Fn = stage_at<0, 2, staged_quiet, false, false, 2, 0xFF>;
  using S = state<base_word, 0, rec4, gen4, Fn>;
  using st = step<S>;

  static_assert(st::g2 == staged_quiet);
  static_assert(st::observed);    // post_rec uses default gates
  static_assert(st::consume);
  static_assert(st::cont);
  return true;
}
static_assert(ending_window_decides_observation());

// ---- keep = 1 + communicate = 0: the frozen byte owns the round ----
// keep 让这条字节成为本轮剩余窗口的"固化门位"，短路的只是握手，不是语义：
// OBS / CONT / CONSUME 三个语义位照样由它决定（AGENTS.md 规则 10）。
consteval bool kept_byte_owns_consume() {
  constexpr u8 no_consume = static_cast<u8>(staged & ~(gates::consume | gates::fwd));
  using Fn = stage_at<0, 2, no_consume, true, false, 2, 3>;
  using S = state<base_word, 0, rec4, gen4, Fn>;
  using st = step<S>;

  static_assert(st::g2 == no_consume && st::g3 == no_consume);
  static_assert(st::observed);    // OBS 仍在
  static_assert(!st::consume);    // 固化门位没开 CONSUME → 本轮不取实参
  static_assert(st::cont);
  return true;
}
static_assert(kept_byte_owns_consume());

consteval bool kept_byte_owns_cont() {
  constexpr u8 stop_now = gates::obs;   // 固化门位自己清了 CONT
  using Fn = stage_at<0, 2, stop_now, true, false, 2, 3>;
  using S = state<base_word, 0, rec4, gen4, Fn>;
  using st = step<S>;

  static_assert(st::g2 == stop_now);
  static_assert(!st::cont);        // 固化门位的 CONT 决定循环
  static_assert(!st::observed);    // CONT 没了 → 不回调
  return true;
}
static_assert(kept_byte_owns_cont());

// ---- repeated rounds: the pending slot is round-local under `run` ----
consteval bool repeated_rounds() {
  using Fn = stage_at<0, 2, staged, false, false, 2, 0xFF>;
  using S = state<base_word, 0, rec4, gen4, Fn>;
  using R = run<S, 3>;

  static_assert(R::calls == 3);                 // observed once per round
  static_assert(lw::pos_v(R::state::L) == 3);
  static_assert(R::rounds_left == 0);           // the budget, not CONT, stopped it
  static_assert((lw::gates_v(R::state::L) & gates::cont) != 0);
  // The last round ended in an ordinary window 3: nothing stayed staged.
  static_assert(lw::gates_v(R::state::L) == gates::defaults);
  return true;
}
static_assert(repeated_rounds());

int main() { return 0; }
