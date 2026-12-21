#include "meta_stream64.hpp"
#include "meta_loop64.hpp"
#include "meta_iostream.hpp"
#include "meta_stream_algorithms.hpp"

using namespace meta_core64;
using namespace meta_loop64;
using namespace meta_iostream;
using namespace meta_stream64;

// 默认"想做什么"：正常 yield，不动 USER
struct keep_going {
  template <u8 W, u64 L, u64 U, class Obj>
  static constexpr u64 value = ops::yield(U);
};

// 第 1 轮之后停止
struct stop_after_one {
  template <u8 W, u64 L, u64 U, class Obj>
  static constexpr u64 value =
      (lw::pos_v(L) >= 1) ? ops::stop(U) : ops::yield(U);
};

using gen3 = index_sequence_istream<3>;
using S0 = state<lw::make(gates::defaults, 0, 0, 0, 0), 0, meta_ios::transform<identity_fn>, gen3,
                  stream_cond64<keep_going>>;

// ---- 第 0 轮：generator delay（GEN 掉），第 1 轮恢复 ----
consteval bool delay_round() {
  using st0 = step<S0>;
  static_assert((st0::g0 & gates::gen) == 0);           // 首轮不推进
  static_assert((st0::g0 & gates::cont) != 0);
  using st1 = step<typename st0::next>;
  static_assert((st1::g0 & gates::gen) != 0);           // 第二轮恢复
  return true;
}
static_assert(delay_round());

// ---- 真正跑循环：3 轮流结束 ----
consteval bool runs_three_rounds() {
  using R = run<S0, 10>;
  static_assert(R::calls == 3);                         // 3 次回调
  // 4 轮执行：第 0 轮延迟不推进，第 1/2 轮产出 0/1，第 3 轮推进后 eol 结束
  static_assert(lw::pos_v(R::state::L) == 4);
  static_assert((lw::gates_v(R::state::L) & gates::cont) == 0);  // 流已结束
  return true;
}
static_assert(runs_three_rounds());

// ---- 用户 stop：只观察到 1 轮 ----
consteval bool user_stop() {
  using S = state<lw::make(gates::defaults, 0, 0, 0, 0), 0, meta_ios::transform<identity_fn>, gen3,
                  stream_cond64<stop_after_one>>;
  using R = run<S, 10>;
  static_assert(R::calls == 1);
  static_assert(lw::pos_v(R::state::L) == 2);           // 第 2 轮执行后停止
  return true;
}
static_assert(user_stop());

// ---- 预算耗尽：不会越过 Rounds ----
consteval bool budget_stops() {
  using R = run<S0, 2>;
  static_assert(R::calls == 2);
  static_assert(R::rounds_left == 0);
  return true;
}
static_assert(budget_stops());

// ---- 16-bit POS 到顶：无条件停机，不回绕 ----
struct must_not_run {
  template <u8 W, u64, u64 U, class Obj>
  static constexpr u64 value = [] {
    static_assert(W > 3, "terminal POS must not enter any window");
    return U;
  }();
};

consteval bool pos_overflow_halts() {
  using S_term = state<lw::make(gates::defaults, 0, 0, 0, lw::pos_max), 0,
                       meta_ios::transform<identity_fn>, gen3, stream_cond64<must_not_run>>;
  using st = step<S_term>;
  static_assert(!st::cont && !st::observed && !st::consume);
  static_assert(lw::pos_v(st::next::L) == lw::pos_max);
  static_assert(lw::gates_v(st::next::L) == 0);

  using S_last = state<lw::make(gates::defaults, 0, 0, 0,
                                static_cast<u16>(lw::pos_max - 1)),
                       0, meta_ios::transform<identity_fn>, gen3, stream_cond64<keep_going>>;
  using st_last = step<S_last>;
  static_assert(lw::pos_v(st_last::next::L) == lw::pos_max);
  using st_next = step<typename st_last::next>;
  static_assert(!st_next::cont && !st_next::observed);
  static_assert(lw::pos_v(st_next::next::L) == lw::pos_max);
  return true;
}
static_assert(pos_overflow_halts());

struct compare_windows {
  template <u8 W, u64, u64, meta_objects::meta_object_t Obj>
    requires (W == 1 || W == 2)
  using operand = void;

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj>
  static constexpr u64 value = [] {
    if constexpr (W == 1) {
      static_assert(!lw::ext_v(L) && !lw::t_ready_v(L));
      return ops::uplcmpt(ops::user(U, 42));
    } else if constexpr (W == 2) {
      static_assert(lw::t_ready_v(L) && uw::user_v(U) == 42);
      if constexpr (!lw::ext_v(L))
        return ops::cmpt_more(U);
      else {
        static_assert(lw::fuel_v(L) == 14 && isa::is_ack(uw::mail_v(U)));
        static_assert(lw::t_valid_v(L) && lw::t_eq_v(L));
        return ops::with_rec(U, false);
      }
    } else if constexpr (W == 3) {
      static_assert(!lw::ext_v(L) && lw::fuel_v(L) == 0 && lw::t_eq_v(L));
      return ops::clrcmpt(U);
    } else {
      return U;
    }
  }();
};

using comparison = step<state<S0::L, 0, meta_ios::transform<identity_fn>, gen3, stream_cond64<compare_windows>>>;
static_assert((comparison::g2 & gates::rec) == 0);
static_assert((comparison::L3a & lw::type_mask) == 0);

struct chained_compare {
  template <u8, u64, u64 U, meta_objects::meta_object_t Obj>
  using operand = std::integral_constant<u64, uw::user_v(U)>;

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj>
  static constexpr u64 value = [] {
    if constexpr (W == 0)
      return ops::uplcmpt(U);
    else if constexpr (W == 1)
      return ops::delay_gates(U, 2, gates::defaults & ~gates::rec, false, false);
    else if constexpr (W == 3) {
      if constexpr (!lw::ext_v(L))
        return ops::cmpt_more(U);
      else if constexpr (lw::fuel_v(L) == 14) {
        static_assert(lw::t_eq_v(L));
        return ops::cmpt_more(ops::user(U, 1));
      } else {
        static_assert(lw::fuel_v(L) == 13 && lw::t_valid_v(L) && !lw::t_eq_v(L));
        return ops::cmpt(U);
      }
    } else {
      static_assert(W != 2, "non-negotiating window must preserve the register");
      return U;
    }
  }();
};
using chained = step<state<S0::L, 0, meta_ios::transform<identity_fn>, gen3, chained_compare>>;
static_assert(lw::t_valid_v(chained::L3a) && !lw::t_eq_v(chained::L3a));
static_assert((chained::next::L & lw::type_mask) == 0);
static_assert(uw::user_v(chained::next::U) == 1);
static_assert(!isa::valid(isa::ext(4)) && !isa::valid(isa::ext(0) | 0x100));

struct full_budget {
  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj>
  static constexpr u64 value = [] {
    if constexpr (W != 0) return U;
    else if constexpr (!lw::ext_v(L) || lw::fuel_v(L) != 0)
      return ops::clrcmpt(ops::user(U, uw::user_v(U) + 1), true);
    else
      return ops::user(U, uw::user_v(U) + 1);
  }();
};
using budget = step<state<S0::L, 0, meta_ios::transform<identity_fn>, gen3, stream_cond64<full_budget>>>;
static_assert(uw::user_v(budget::R0) == 16);
static_assert((budget::g0 & gates::gen) == 0);
static_assert(!lw::ext_v(budget::L0a) && lw::fuel_v(budget::L0a) == 0);

struct pop_before_receive {
  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj>
  static constexpr u64 value = [] {
    if constexpr (lw::pos_v(L) == 0 && W == 0)
      return ops::pop_gen(U);
    else if constexpr (lw::pos_v(L) == 0 && W == 3)
      return ops::delay_gates(U, 2, gates::cont | gates::obs | gates::finish |
          gates::fwd, false, false, isa::delay_scope::next_round);
    else {
      static_assert(lw::pos_v(L) == 0, "preset W2 finishes without a handshake");
      return U;
    }
  }();
};
using popped = step<state<S0::L, 0, meta_ios::transform<identity_fn>, gen3, pop_before_receive>>;
using received = meta_objects::meta_object_invoke<meta_ios::transform<identity_fn>, meta_invoke<gen3>>;
static_assert(std::same_as<popped::next, single_state<popped::next::L,
    popped::next::U, received, pop_before_receive>>);
using after_pop = step<popped::next>;
static_assert(after_pop::observed && !after_pop::consume && !after_pop::enter3);
static_assert(std::same_as<typename decltype(after_pop::forward_object())::type, received>);

int main() { return 0; }
