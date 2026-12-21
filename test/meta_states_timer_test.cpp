// §6.3 — the redesigned timer/tool helpers in meta_states.hpp (two-word model).
// D7: the timer *count* lives in the looper word's T0C/T1C; the *target* is a
// type, so the word stays a plain u64.
#include "meta_ios.hpp"
#include "meta_states.hpp"

#include <string>
#include <type_traits>
#include <utility>

using namespace meta_states;
using namespace meta_core64;
using exp_utilities::exp_size;

// ---- timer_target / no_timer_target: target carried as a type ----
static_assert(timer_target<gates::rec>::bit == gates::rec);
static_assert(timer_target<gates::obs>::bit == gates::obs);
static_assert(no_timer_target::bit == 0);

// ---- timer_count: read a slot's count from the looper word ----
constexpr u64 L0 = lw::make(gates::defaults, 0, 9, 4, 0);
static_assert(timer_count<0>(L0) == 9);
static_assert(timer_count<1>(L0) == 4);

// ---- tick_timers: saturating decrement on both slots ----
static_assert(timer_count<0>(tick_timers(L0)) == 8);
static_assert(timer_count<1>(tick_timers(L0)) == 3);
static_assert(timer_count<0>(tick_timers(lw::make(0, 0, 0, 0, 0))) == 0);  // 0 stays 0
static_assert(timer_count<1>(tick_timers(lw::make(0, 0, 0, 0, 0))) == 0);

// ---- effective: running slot clears its target bit (target in the word) ----
// slot 0 running (count 3) with target rec -> REC cleared
constexpr u64 L1 = lw::with_target0(
    lw::make(gates::defaults, 0, 3, 0, 0),
    static_cast<u8>(std::countr_zero(gates::rec)));
static_assert(effective(L1) == (gates::defaults & ~gates::rec));
// both slots empty -> gates unchanged
constexpr u64 L2 = lw::make(gates::defaults, 0, 0, 0, 0);
static_assert(effective(L2) == gates::defaults);
// both slots running -> both targets cleared
constexpr u64 L2b = lw::with_target1(
    lw::with_target0(lw::make(gates::defaults, 0, 1, 2, 0),
                     static_cast<u8>(std::countr_zero(gates::rec))),
    static_cast<u8>(std::countr_zero(gates::obs)));
static_assert(effective(L2b) == (gates::defaults & ~gates::rec & ~gates::obs));
// FINISH is never suppressed (meta_states_looper.md §11)
constexpr u64 L3 = lw::with_target0(
    lw::make(gates::defaults, 0, 5, 0, 0),
    static_cast<u8>(std::countr_zero(gates::finish)));
static_assert(effective(L3) == gates::defaults);

// ---- set_suppression_timer: build a valid TIMER instruction ----
constexpr u64 W0 = uw::make(isa::encode(isa::f_gates, gates::defaults), 0);
constexpr u64 armed = set_suppression_timer<gates::rec>(W0, 7);
static_assert(isa::valid(uw::mail_v(armed)));
static_assert(isa::d_count_v(isa::decode(uw::mail_v(armed))) == 7);
static_assert(isa::d_target_v(isa::decode(uw::mail_v(armed))) ==
              static_cast<u8>(std::countr_zero(gates::rec)));

// round-trip: arm -> apply stores count + target and suppresses IMMEDIATELY
constexpr u64 L_arm = apply(lw::make(gates::defaults, 0, 0, 0, 0),
                            uw::mail_v(armed));
static_assert(lw::t0_v(L_arm) == 7);
static_assert(lw::target0_v(L_arm) == static_cast<u8>(std::countr_zero(gates::rec)));
static_assert(lw::gates_v(L_arm) == (gates::defaults & ~gates::rec));  // same-window suppression
static_assert(effective(L_arm) == (gates::defaults & ~gates::rec));

// ---- suppression timers may clear OBS / CONT / CONSUME (user-controlled) ----
// A timer is the user's own way to drop a gate: `apply` clears the target bit
// from the rebuilt gates byte, and the callback decision follows that byte
// (AGENTS.md rule 10). Arm a 1-round timer on OBS before round 0: round 0 is not
// observed, and OBS is back once the slot ticks to zero.
constexpr u64 L_obs_suppressed =
    apply(lw::make(gates::defaults, 0, 0, 0, 0),
          uw::mail_v(set_suppression_timer<gates::obs>(uw::make(0, 0), 1)));

using timer_gen = meta_iostream::index_sequence_istream<2>;
using S_obs_timer = meta_loop64::state<L_obs_suppressed, 0,
                                       meta_ios::transform<identity_fn>, timer_gen,
                                       meta_stream64::unchanged>;
using st_timer = meta_loop64::step<S_obs_timer>;
static_assert(!st_timer::observed);   // OBS 被计时器吃掉
static_assert(st_timer::cont);        // 其它门位不受影响
using st_timer2 = meta_loop64::step<typename st_timer::next>;
static_assert(st_timer2::observed);   // 到期后恢复

// ---- exactly_at_co / args_at: the I-th argument, value category intact ----
static_assert(std::is_same_v<decltype(args_at<1>(1, 2.5, 'k')), double&&>);
static_assert(std::is_same_v<decltype(args_at<2>(1, 2.5, 'k')), char&&>);

// The VALUE is right too, not just the type (the whole walk is constexpr).
consteval bool args_at_values() {
  static_assert(args_at<0>(10, 20, 30) == 10);
  static_assert(args_at<1>(10, 20, 30) == 20);
  static_assert(args_at<2>(10, 20, 30) == 30);
  return true;
}
static_assert(args_at_values());

// ---- ignore_rounds / ignore_for: gates dropped over a range of rounds ----
// [1, 2] ignores the REC gate; outside the range the default gates pass through.
constexpr u64 L_pos1 = lw::make(gates::defaults, 0, 0, 0, 1);
constexpr u64 L_pos3 = lw::make(gates::defaults, 0, 0, 0, 3);
static_assert(
    meta_stream64::ops::gates_of(
        ignore_for<1, 2>::value<u8{2}, L_pos1, u64{0}, meta_empty_o>) ==
    static_cast<u8>(gates::defaults & ~gates::rec));
static_assert(
    meta_stream64::ops::gates_of(
        ignore_for<1, 2>::value<u8{2}, L_pos3, u64{0}, meta_empty_o>) ==
    gates::defaults);
// The legacy half-open spelling is the closed range [I, I + Count - 1].
static_assert(std::is_same_v<ignore_for<2, 3>, ignore_rounds<2, 4>>);
static_assert(std::is_same_v<ignore_for<2, 1, gates::obs>,
                             ignore_rounds<2, 2, gates::obs>>);

// ---- ignore_for_co / ignore_rounds_co: the carrier entries ----
static_assert(meta_loop64::window_condition_t<ignore_for_co<0, 2>>);
static_assert(meta_loop64::window_condition_t<ignore_rounds_co<0, 2>>);

using jostream_co = meta_iostream::meta_jostream<exp_utilities::exp_list<>>;
using gen3 = meta_iostream::index_sequence_istream<3>;
using plain_co = meta_loop64::window_condition<u64{0},
                                               meta_stream64::stream_cond64<>>;
// Without a condition the three-element source is received three times.
static_assert(exp_size<typename run<plain_co, jostream_co, gen3>::type::to_t> ==
              3);
// Ignoring rounds 0..1 leaves only round 2, ignoring round 1 leaves 0 and 2.
static_assert(
    exp_size<typename run<ignore_for_co<0, 2>, jostream_co, gen3>::type::to_t> ==
    1);
static_assert(exp_size<typename run<ignore_rounds_co<1, 1>, jostream_co,
                                    gen3>::type::to_t> == 2);

int main() { return 0; }
