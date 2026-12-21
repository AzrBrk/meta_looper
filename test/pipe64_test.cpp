#include "meta_stream.hpp"
#include "meta_stream_algorithms.hpp"

#include <bit>
#include <cstdio>
#include <type_traits>

// Minimal end-to-end for the re-done pipe (meta_stream.hpp, 6.1):
// builder, node step, fold, liveness bitmap, emit/flush semantics.

using namespace meta_ios;
using namespace meta_iostream;
using namespace meta_objects;

using ic0 = std::integral_constant<std::size_t, 0>;
using ic1 = std::integral_constant<std::size_t, 1>;
using ic2 = std::integral_constant<std::size_t, 2>;
using idx3 = index_sequence_istream<3>;
using expect = exp_utilities::exp_list<ic0, ic1, ic2>;

// --- 1) one node: source -> ostream, collect the 3 indices -------------------
using pipe3 = meta_pipe<idx3>::all_to<meta_ostream<>>::run<void>;
static_assert(std::is_same_v<pipe3::type::to_t, expect>,
              "pipe3 should collect 0,1,2");

// --- 2) two nodes: iterator then rolling ostream (reversed) -------------------
using chain = meta_pipe<idx3>::all_to<meta_ios::transform<identity_fn>>::all_to<meta_rostream<>>::run<void>;
using chain_expect = exp_utilities::exp_list<ic2, ic1, ic0>;
static_assert(std::is_same_v<chain::type::to_t, chain_expect>,
              "chained pipe should collect reversed types");

// --- 3) wait_for_end: accumulate everything, flush once on death --------------
using acc = meta_pipe<idx3>::all_to<meta_ostream<>, con<wait_for_end_advance_con<>>>::run<void>;
static_assert(std::is_same_v<acc::type::to_t, expect>,
              "wait_for_end should flush the whole list");

// --- 4) value plane: for_each returns the last observed value ----------------
constexpr int last_idx = pipe3::for_each([](auto s) {
  return static_cast<int>(decltype(s)::index_v);
});
static_assert(last_idx == 2, "last observed index should be 2");

// --- 5) run<Rec> builds a single node; run<Rec> after all_to appends ----------
using run1 = meta_pipe<idx3>::run<meta_ostream<>>;
static_assert(std::is_same_v<run1::type::to_t, expect>, "run<Rec> single node");
using run2 = meta_pipe<idx3>::all_to<meta_ios::transform<identity_fn>>::run<meta_ostream<>>;
static_assert(std::is_same_v<run2::type::to_t, expect>, "all_to + run appends node");

// --- 6) three nodes: iterator -> iterator -> ostream, death propagates --------
using three = meta_pipe<idx3>::all_to<meta_ios::transform<identity_fn>>::all_to<meta_ios::transform<identity_fn>>
                  ::run<meta_ostream<>>;
static_assert(std::is_same_v<three::type::to_t, expect>,
              "three-node chain should collect 0,1,2");

// --- 7) stop_t ends the walk early and is returned ---------------------------
using stop_ret = decltype(pipe3::for_each([](auto s) -> decltype(auto) {
  if constexpr (decltype(s)::index_v == 1) return meta_ios::stop();
  else return static_cast<int>(decltype(s)::index_v);
}));
static_assert(std::is_same_v<stop_ret, meta_core64::control::stop_t>,
              "stop_t should be returned verbatim");

// --- 8) a node that clears EMIT swallows its produce; downstream stays empty --
struct swallow_fn {
  template <meta_core64::u8 Window, meta_core64::u64 L, meta_core64::u64 U, class Obj>
  static constexpr meta_core64::u64 value = [] {
    meta_core64::u64 w = meta_stream64::ops::yield(U);
    return meta_core64::uw::with_user(
        w, meta_core64::uw::user_v(w) & ~meta_stream_details::pipe_emit_bit);
  }();
};
using swallow_pipe = meta_pipe<idx3>::all_to<meta_ios::transform<identity_fn>, con<node_con<swallow_fn, true>>>
                         ::all_to<meta_ostream<>::meta_set<exp_utilities::exp_list<>>>::run<void>;
static_assert(std::is_same_v<swallow_pipe::type::to_t, exp_utilities::exp_list<>>,
              "swallowed values must not reach downstream");

// --- 9) pipe register layout: the run state is a u64 bit field word ----------
namespace pc = meta_stream_details::pipe_control;
static_assert(pc::phase_v(pc::make(pc::phase_run, 64, 7)) == pc::phase_run);
static_assert(pc::remaining_v(pc::make(pc::phase_run, 64, 7)) == 64);
static_assert(pc::pos_v(pc::make(pc::phase_run, 64, 7)) == 7);
// One round: POS + 1, REMAINING - 1 (saturating), PHASE kept.
static_assert(pc::pos_v(pc::tick(pc::make(pc::phase_run, 2, 5))) == 6);
static_assert(pc::remaining_v(pc::tick(pc::make(pc::phase_run, 2, 5))) == 1);
static_assert(pc::remaining_v(pc::tick(pc::make(pc::phase_run, 0, 5))) == 0);
static_assert(pc::phase_v(pc::tick(pc::make(pc::phase_run, 2, 5))) == pc::phase_run);
// A spent chunk is refilled on entry; a state inside a chunk is left alone.
static_assert(pc::refill(pc::make(pc::phase_more, 0, 9)) ==
              pc::make(pc::phase_run, static_cast<meta_core64::u8>(
                                           meta_stream_details::pipe_budget), 9));
static_assert(pc::refill(pc::make(pc::phase_run, 3, 9)) ==
              pc::make(pc::phase_run, 3, 9));
static_assert(pc::done(pc::done_value(pc::make(pc::phase_run, 0, 1))));
// The round index the view reports is the register's POS field: three values
// plus the round that ends the stream.
static_assert(pipe3::type::index_v == 4, "final view index = rounds run");

namespace c64 = meta_core64;
struct detach_source {
  template <c64::u8 W, c64::u64 L, c64::u64 U, meta_object_t Obj>
  static constexpr c64::u64 value = [] {
    if constexpr (c64::lw::pos_v(L) != 0)
      static_assert(W >= 2, "fold must not reconnect a popped generator");
    if constexpr (W == 1) return meta_stream64::ops::pop_gen(U);
    else return meta_stream64::ops::yield(U);
  }();
};
using detached = meta_pipe<idx3>::all_to<meta_istream_list<int, char>,
    node_con<detach_source, true>>::all_to<meta_ostream<>>::run<void>;
static_assert(std::same_as<detached::type::to_t, exp_utilities::exp_list<int, char>>);

struct compare_source {
  template <c64::u8 W, c64::u64, c64::u64, meta_object_t Obj>
  using operand = typename decltype([] {
    if constexpr (W == 1) return std::type_identity<meta_produce_t<Obj>>{};
    else return std::type_identity<ic0>{};
  }())::type;

  template <c64::u8 W, c64::u64 L, c64::u64 U, meta_object_t Obj>
  static constexpr c64::u64 value = [] {
    using namespace meta_stream64;
    if constexpr (W == 1) return ops::uplcmpt(U);
    else if constexpr (W == 2 && !c64::lw::ext_v(L)) return ops::cmpt_more(U);
    else if constexpr (W == 2) return ops::with_rec(U, c64::lw::t_eq_v(L));
    else return ops::yield(U);
  }();
};
using compared_pipe = meta_pipe<idx3>::all_to<meta_ostream<>, node_con<compare_source, true>>
    ::run<void>;
static_assert(std::is_same_v<compared_pipe::type::to_t, exp_utilities::exp_list<ic0>>);

constexpr c64::u64 allocated_pipe_bit = meta_stream64::balloc<bool>(
    c64::u64{0xffff'ffff} << 16, meta_stream64::bit_scope::pipe);
struct pipe_allocated_state {
  template <c64::u8 W, c64::u64 L, c64::u64 U, meta_object_t Obj>
  static constexpr c64::u64 value = meta_stream64::ops::yield(U | allocated_pipe_bit);
};
using allocated_source_node = meta_stream_details::pipe_node_step<
    node_con<pipe_allocated_state, true>, c64::lw::make(0, 0, 0, 0, 0),
    meta_stream_details::node_seed_U(false), meta_ios::transform<identity_fn>, idx3, pc::fold_seed>;
static_assert((allocated_source_node::out_U & allocated_pipe_bit) != 0);
static_assert(allocated_source_node::emitted);
static_assert((c64::uw::user_v(allocated_source_node::out_U) &
               meta_stream_details::pipe_emit_bit) != 0);

using default_source_node = meta_stream_details::pipe_node_step<
    node_con<meta_stream64::unchanged, true>,
    c64::lw::make(0, 0, 0, 0, 1), 0, meta_ios::transform<identity_fn>, idx3, pc::fold_seed>;
static_assert(!default_source_node::st::w1::staged);
static_assert(default_source_node::st::w2::staged &&
              default_source_node::st::w3::staged);
namespace ops = meta_stream64::ops;

struct forward_the_flush {
  template <c64::u8 W, c64::u64 L, c64::u64 U, meta_object_t Obj>
  static constexpr c64::u64 value = [] {
    constexpr auto pos = c64::lw::pos_v(L);
    if constexpr (W == 3)
      static_assert(pos != 3, "the flush round must not negotiate post_rec");
    if constexpr (W == 1 && pos == 3)
      return ops::delay_gates(U, 3, c64::gates::defaults, false, false);
    if constexpr (W == 0 && pos == 4)
      return ops::stop(U);
    return ops::yield(U);
  }();
};

using forwarded_flush = meta_pipe<idx3>
    ::all_to<meta_ios::transform<identity_fn>, wait_for_end_advance_con<>>
    ::all_to<meta_ios::transform<identity_fn>, node_con<forward_the_flush>>
    ::run<meta_ios::transform<identity_fn>>;
static_assert(std::is_same_v<forwarded_flush::type::to_t, ic2>);
static_assert(forwarded_flush::type::index_v == 5);

struct swallow_first {
  template <c64::u8 W, c64::u64 L, c64::u64 U, meta_object_t Obj>
  static constexpr c64::u64 value = [] {
    constexpr auto user = c64::uw::user_v(U);
    if constexpr (c64::lw::pos_v(L) == 0)
      return c64::uw::with_user(ops::yield(U), user & ~meta_ios::pipe_emit_bit);
    return c64::uw::with_user(ops::yield(U), user | meta_ios::pipe_emit_bit);
  }();
};

template <bool WithGates>
struct arm_on_idle {
  template <c64::u8 W, c64::u64 L, c64::u64 U, meta_object_t Obj>
  static constexpr c64::u64 value = [] {
    if constexpr (W == 2 && c64::lw::pos_v(L) == 0) {
      constexpr auto obs_target = std::countr_zero(c64::gates::obs);
      if constexpr (WithGates)
        return ops::gates_arm(U, c64::gates::defaults, 2, obs_target);
      else
        return ops::timer(U, 2, obs_target);
    }
    return ops::yield(U);
  }();
};

template <bool WithGates>
using timed_pipe = meta_pipe<idx3>
    ::all_to<meta_ios::transform<identity_fn>, node_con<swallow_first, true>>
    ::template run<meta_ios::transform<identity_fn>, node_con<arm_on_idle<WithGates>>>;

template <class Pipe>
consteval unsigned observed_rounds() {
  unsigned mask = 0;
  Pipe::for_each([&](auto s) { mask |= 1u << s.index(); });
  return mask;
}

static_assert(observed_rounds<timed_pipe<false>>() == (1u << 2));
static_assert(observed_rounds<timed_pipe<true>>() == (1u << 2));

struct stop_on_flush {
  template <c64::u8 W, c64::u64 L, c64::u64 U, meta_object_t Obj>
  static constexpr c64::u64 value =
      W == 3 && pipe_upstream_died(U) ? ops::stop(U) : ops::yield(U);
};

using flush_source = meta_pipe<idx3>::all_to<meta_ios::transform<identity_fn>, wait_for_end_advance_con<>>;
using observed_flush = flush_source::run<meta_ios::transform<identity_fn>>;
using stopped_flush = flush_source::run<meta_ios::transform<identity_fn>, node_con<stop_on_flush>>;
static_assert(observed_rounds<observed_flush>() == (1u << 3));
static_assert(observed_rounds<stopped_flush>() == 0);
static_assert(std::is_same_v<stopped_flush::type::to_t, ic2>);

struct count_from_flush {
  template <class Input> requires (!no_arguments<Input>)
  using initialize = Input;

  template <class Count, class Input>
  using apply = std::integral_constant<std::size_t, Count::value + 1>;
};

struct drain_after_flush {
  template <c64::u8 W, c64::u64 L, c64::u64 U, meta_object_t Obj>
  static constexpr c64::u64 value = [] {
    if constexpr (W == 3) {
      return ops::with_obs(ops::yield(U),
                           pipe_upstream_died(U) && initialized_meta_object_t<Obj>);
    } else if constexpr (W == 2 && pipe_upstream_died(U) &&
                         initialized_meta_object_t<Obj>) {
      if constexpr (meta_produce_t<Obj>::value == 3)
        return ops::stop(U);
      else
        return ops::gates(U, c64::gates::defaults);
    } else {
      return ops::yield(U);
    }
  }();
};

using drained_flush = flush_source::run<meta_object<count_from_flush>,
                                        node_con<drain_after_flush, false, false>>;
static_assert(observed_rounds<drained_flush>() == ((1u << 3) | (1u << 4)));
static_assert(drained_flush::type::to_t::value == 3);

struct tick_on_receive {
  template <class Count, class...>
  using apply = std::integral_constant<std::size_t, Count::value + 1>;
};

template <c64::u8 Family, c64::u8 DelayStage = 2>
struct request_idle_receive {
  template <c64::u8 W, c64::u64 L, c64::u64 U, meta_object_t Obj>
  static constexpr c64::u64 value = [] {
    constexpr auto defaults = c64::gates::defaults;
    constexpr auto obs_target = std::countr_zero(c64::gates::obs);
    if constexpr (c64::lw::pos_v(L) == 0) {
      if constexpr (Family == c64::isa::f_timer && W == 1)
        return ops::delay_gates(U, 2, defaults, false, true);
      if constexpr (W == 2) {
        if constexpr (Family == c64::isa::f_gates)
          return ops::gates(U, defaults);
        if constexpr (Family == c64::isa::f_gates_arm)
          return ops::gates_arm(U, defaults, 1, obs_target);
        if constexpr (Family == c64::isa::f_delay_gates)
          return ops::delay_gates(U, DelayStage, defaults, false, false);
        if constexpr (Family == c64::isa::f_timer)
          return ops::timer(U, 1, obs_target);
      }
    }
    return ops::yield(U);
  }();
};

template <c64::u8 Family, c64::u8 DelayStage = 2>
using idle_builder = meta_pipe<idx3>
    ::all_to<meta_ios::transform<identity_fn>, node_con<swallow_first, true>>
    ::template all_to<meta_object<ic0, tick_on_receive>,
                      node_con<request_idle_receive<Family, DelayStage>>>;

template <c64::u8 Family, c64::u8 DelayStage = 2>
using idle_pipe = typename idle_builder<Family, DelayStage>::template run<meta_ios::transform<identity_fn>>;

template <c64::u8 Family, c64::u8 DelayStage = 2>
using idle_observer = typename idle_builder<Family, DelayStage>::template run<>;

static_assert(idle_pipe<c64::isa::f_nop>::type::to_t::value == 2);
static_assert(idle_pipe<c64::isa::f_gates>::type::to_t::value == 3);
static_assert(idle_pipe<c64::isa::f_gates_arm>::type::to_t::value == 3);
static_assert(idle_pipe<c64::isa::f_delay_gates>::type::to_t::value == 3);
static_assert(idle_pipe<c64::isa::f_delay_gates, 3>::type::to_t::value == 2);
static_assert(idle_pipe<c64::isa::f_timer>::type::to_t::value == 3);
static_assert(observed_rounds<idle_observer<c64::isa::f_nop>>() ==
              ((1u << 1) | (1u << 2)));
static_assert(observed_rounds<idle_observer<c64::isa::f_delay_gates>>() ==
              ((1u << 1) | (1u << 2)));
static_assert(observed_rounds<idle_observer<c64::isa::f_delay_gates, 3>>() ==
              ((1u << 0) | (1u << 1) | (1u << 2)));
static_assert(observed_rounds<idle_pipe<c64::isa::f_gates>>() ==
              ((1u << 1) | (1u << 2)), "an idle receive must not emit");

int main() {
  int calls = 0;
  pipe3::for_each([&](auto) { ++calls; });
  int stop_calls = 0;
  pipe3::for_each([&](auto s) {
    if constexpr (decltype(s)::index_v == 1) return meta_ios::stop();
    else { ++stop_calls; return; }
  });
  const bool ok = calls == 3 && stop_calls == 1;
  std::printf("pipe64_test: %s (calls=%d stop_calls=%d)\n",
              ok ? "PASS" : "FAIL", calls, stop_calls);
  return ok ? 0 : 1;
}
