#pragma once

// ============================================================================
// meta_looper_step: four windows driven by UFCO, with a condition that only
// ever sees the USER word.
//
//   state<UFCO, Cond, Rec, Gen>
//   step<S>::next   -> state with the advanced UFCO / condition / objects
//
// The looper word lives inside UFCO's flags. The condition is called as
//   meta_invoke<Cond, window_tag<W>, Obj>
// and its Fn sees (UFlags, window_tag, Obj) - never the looper word. It can ask
// for state with a QUERY instruction; the reply is written back into U's
// instruction slot before the loop moves on.
// ============================================================================

#include "meta_ufco.hpp"
#include "meta_loop64.hpp"  // reuse gen_action / rec_action (object protocol)

namespace meta_looper {

using meta_isa32::u8;
using meta_isa32::u32;
using meta_isa32::u64;
namespace g = meta_isa32::gates;
namespace lw = meta_isa32::word;
using exp_utilities::exp_list;

template <u8 W>
struct window_tag {
  static constexpr u8 value = W;
};

// One instruction bound to the window's object. V-class instructions go to
// UFCO; QUERY is handled by exec_program as a load.
template <u32 I, meta_objects::meta_object_t Obj>
struct apply_instr {
  template <class F>
  using apply =
      meta_invoke<F, meta_objects::flags_operator<(u64{I} << 32)>, Obj>;
};

// Execute a program against (UFCO, user), in order.
//
//   QUERY is a LOAD, not a request: it writes the packed reply into the
//   condition's user word and the program keeps going. Every other instruction
//   is applied to UFCO. There is no phase, no re-invocation, and the program's
//   length is the number of instructions.
template <meta_objects::meta_states_object_t UFCO, u64 User, meta_objects::meta_object_t Obj, class P>
struct exec_program;

template <meta_objects::meta_states_object_t UFCO, u64 User, meta_objects::meta_object_t Obj>
struct exec_program<UFCO, User, Obj, exp_list<>> {
  using ufco = UFCO;
  static constexpr u64 user = User;
};

template <meta_objects::meta_states_object_t UFCO, u64 User, meta_objects::meta_object_t Obj,
          class First, class... Rest>
struct exec_program<UFCO, User, Obj, exp_list<First, Rest...>> {
  static constexpr u32 iv = First::value;
  static constexpr bool is_query =
      (meta_isa32::family_of(iv) == meta_isa32::f_query);
  // QUERY overwrites the condition's user word with the reply.
  static constexpr u64 user1 =
      is_query ? (u64{meta_ufco::reply_for(iv, UFCO::flags::value)} & 0xFFFF'FFFFull)
               : User;
  using ufco1 =
      select_if_t<is_query, always_fn<UFCO>, apply_instr<iv, Obj>, UFCO>;
  using tail = exec_program<ufco1, user1, Obj, exp_list<Rest...>>;
  using ufco = typename tail::ufco;
  static constexpr u64 user = tail::user;
};

// One window: the condition runs once and emits a program; the program is
// folded in order. No phase and no retry.
template <meta_objects::meta_states_object_t UFCO, meta_objects::meta_states_object_t Cond,
          meta_objects::meta_object_t Obj, u8 W>
struct window {
  using Fn = typename Cond::function;
  using Fresh = meta_objects::flags_operator<
      (Cond::flags::value & 0xFFFF'FFFFull)>;
  using A = meta_invoke<Fn, Fresh, window_tag<W>, Obj>;
  using exec = exec_program<UFCO, (A::value & 0xFFFF'FFFFull), Obj,
                            typename A::program>;
  using ufco = typename exec::ufco;
  static constexpr u64 state = ufco::flags::value;
  using cond = typename Cond::template meta_set<
      meta_objects::flags_operator<exec::user>>;
};

template <meta_objects::meta_states_object_t UFCO,
          meta_objects::meta_states_object_t Cond,
          meta_objects::meta_object_t Rec, meta_objects::meta_object_t Gen>
struct state {
  using ufco = UFCO;
  using cond = Cond;
  using rec = Rec;
  using gen = Gen;
};

template <class S>
struct step {
  using UFCO = typename S::ufco;
  using Cond = typename S::cond;
  using Rec = typename S::rec;
  using Gen = typename S::gen;

  // window 0: pre_gen
  using e0 = window<UFCO, Cond, Gen, 0>;
  static constexpr u8 g0 = lw::gates_v(e0::state);
  static constexpr bool entered = (g0 & g::cont) != 0;
  static constexpr bool fin0 = (g0 & g::finish) != 0;
  static constexpr bool enter1 = entered && !fin0;
  using gen1 = typename meta_loop64::gen_action<(g0 & g::init) != 0 && !fin0,
                                                (g0 & g::gen) != 0 && !fin0,
                                                Gen>::type;

  // window 1: post_gen
  using e1 = window<typename e0::ufco, typename e0::cond, gen1, 1>;
  static constexpr u8 g1 = lw::gates_v(e1::state);
  static constexpr bool fin1 = enter1 && (g1 & g::finish) != 0;
  static constexpr bool enter2 = enter1 && !fin1;
  static constexpr bool halt1 = !enter2 || (g1 & g::cont) == 0;
  static constexpr u8 mask1 =
      static_cast<u8>(~meta_core64::select8(halt1, g::stop_mask, u8{0}));

  // window 2: pre_rec
  using e2 = window<typename e1::ufco, typename e1::cond, Rec, 2>;
  static constexpr u8 g2 = static_cast<u8>(lw::gates_v(e2::state) & mask1);
  using rec1 = typename meta_loop64::rec_action<enter2 && (g2 & g::init) != 0,
                                                enter2 && (g2 & g::rec) != 0,
                                                Rec, gen1>::type;
  static constexpr bool fin2 = enter2 && (g2 & g::finish) != 0;
  static constexpr bool enter3 = enter2 && !fin2;
  static constexpr bool halt2 = !enter3 || (g2 & g::cont) == 0;
  static constexpr u8 mask2 =
      static_cast<u8>(~meta_core64::select8(halt2, g::stop_mask, u8{0}));

  // window 3: post_rec
  using e3 = window<typename e2::ufco, typename e2::cond, rec1, 3>;
  static constexpr u8 g3 =
      static_cast<u8>(lw::gates_v(e3::state) & mask1 & mask2);

  static constexpr u8 final_g =
      meta_core64::select8(fin0, g0,
      meta_core64::select8(fin1, g1,
      meta_core64::select8(fin2 || !enter3, g2, g3)));

  static constexpr bool cont = entered && (final_g & g::cont) != 0;
  static constexpr bool fwd_ = !enter2 || (g2 & g::fwd) != 0;
  static constexpr bool swap_ = !fwd_ && cont;
  static constexpr bool obs = enter2 && (g2 & g::obs) != 0;
  static constexpr bool observed = obs && cont;
  static constexpr bool consume = enter2 && (g2 & g::consume) != 0;

  // One-shot control bits; accounting once per round.
  static constexpr u8 settled_gates =
      static_cast<u8>(final_g & ~(g::finish | g::fwd));
  static constexpr u64 L = lw::with_pos(
      lw::with_stage_nibble(
          lw::with_gates(lw::tick(e3::state), settled_gates),
          lw::stage_pre_gen),
      lw::pos_v(e3::state) + 1);

  using next_rec = select_if_t<swap_, always_fn<gen1>, always_fn<rec1>>;
  using next_gen = select_if_t<swap_, always_fn<rec1>, always_fn<gen1>>;
  // The round's settlement (POS, tick, stage, one-shot control bits) is written
  // back into the UFCO carrier; the condition keeps only its USER word.
  using next_ufco =
      typename e3::ufco::template meta_set<meta_objects::flags_operator<L>>;
  using next = state<next_ufco, typename e3::cond, next_rec, next_gen>;
};

}  // namespace meta_looper

