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

// The initial entry: `run<stream_states_co<Fn>, Receiver, Generator>` but the
// 8-bit stream state block is computed ONCE here, from the generator/receiver
// types, and carried in the MSO `flags` (seed). stream_states_co re-owns that
// block every window (the user Fn cannot write it) and reads it in its drop mask.
template <meta_core64::window_fn_t Fn, meta_objects::meta_object_t Receiver,
          meta_objects::meta_object_t Generator, class... Args>
using stream_run = typename meta_states_looper_details::meta_states_looper<
    stream_states_co<Fn,
                     meta_stream64::details::stream_seed_word<Generator,
                                                              Receiver>()>,
    Receiver, Generator>::template apply<Args...>;
}  // namespace meta_ios
