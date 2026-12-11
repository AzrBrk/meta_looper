#pragma once

// ============================================================================
// meta_stream_control: the public stream-control condition.
//
// In the two-word model the stream rules live in meta_stream64::stream_cond64
// (see meta_stream64.hpp): it wraps a user Fn and fires the end-of-stream /
// first-round generator delay / exhausted timer / receiver init-failure rules
// per window. The old 128-bit MSO spelling `stream_states_co<Fn>` is re-pointed at
// it, so the public name survives while the condition is now a plain Fn:
//
//   template <u8 Window, u64 L, u64 U, class Obj>
//   static constexpr u64 value;   // returns a user word (an instruction)
//
// The old reserved byte (bits 120..127 of the 128-bit carrier) is gone: a timer is
// detected per window from the object's own type (meta_timer_object_t), not
// through a marker written in window 1 and read in window 3.
// ============================================================================

#include "meta_states.hpp"

namespace meta_ios {
// stream_states_co<Fn> is the value-plane condition carrier: a seed user word
// plus the plain window Fn (the stream rules live in
// meta_stream64::stream_cond64). It is NOT a meta object, so the type-plane
// protocol can never mistake it for one (AGENTS.md rule 9). With no explicit
// seed the 8-bit state block starts at zero and pre_gen latches no_generator;
// an entry that knows the generator/receiver types (stream_run below) bakes the
// whole block into the seed instead.
template <meta_core64::window_fn_t Fn = meta_stream64::unchanged,
          meta_core64::u64 Seed = meta_core64::u64{0}>
using stream_states_co =
    meta_loop64::window_condition<Seed, meta_stream64::stream_cond64<Fn>>;

namespace stream_run_detail {

template <meta_objects::meta_object_t Receiver, class Params>
struct entry {
 private:
  using tail = typename Params::back;
  static constexpr bool has_condition = meta_loop64::window_condition_t<tail>;

  template <meta_objects::meta_object_t Generator, class... Args>
  static auto bind(exp_utilities::exp_list<Generator, Args...>) {
    if constexpr (has_condition) {
      return std::type_identity<meta_states::run<tail, Receiver, Generator, Args...>>{};
    } else {
      using condition = stream_states_co<meta_stream64::unchanged,
          meta_stream64::details::stream_seed_word<Generator, Receiver>()>;
      return std::type_identity<meta_states::run<condition, Receiver, Generator, Args...>>{};
    }
  }

  template <class... Args>
  static auto bind(exp_utilities::exp_list<Args...>) {
    return bind(exp_utilities::exp_list<meta_objects::meta_empty_o, Args...>{});
  }

  static auto select() {
    if constexpr (has_condition) {
      return bind(typename Params::pop_back{});
    } else {
      return bind(Params{});
    }
  }

 public:
  using type = typename decltype(select())::type;
};

}  // namespace stream_run_detail

// stream_run<Receiver, [Generator], Args..., [Condition]>
template <meta_objects::meta_object_t Receiver, class... Params>
using stream_run = typename stream_run_detail::entry<
    Receiver, exp_utilities::exp_list<Params...>>::type;
}  // namespace meta_ios
