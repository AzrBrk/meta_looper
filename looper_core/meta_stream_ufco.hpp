#pragma once

// ============================================================================
// meta_stream_ufco: the stream rules for the UFCO looper.
//
// The condition never sees the looper word. Its whole world is its own 32-bit
// state (the USER flags of U) and the object of the window. It emits a
// *program* (exp_list of meta_isa32::instr<...>): one window may execute any
// number of instructions, and the looper folds over them in compile time.
// There is no retry budget: a window is "one condition call, an optional single
// QUERY round, then the program".
//
// The stream owns bits 0..7 of the user flags; the user Fn owns bits 8..31.
// Design: design/09_ufco_isa.md, meta_states_looper.md §13.
// ============================================================================

#include "meta_looper_step.hpp"
#include "meta_utilities.hpp"

namespace meta_stream_ufco {

using meta_isa32::u8;
using meta_isa32::u32;
using meta_isa32::u64;
namespace g = meta_isa32::gates;
using exp_utilities::exp_list;

inline constexpr u32 no_gen_bit      = u32{1} << 0;
inline constexpr u32 gen_uninit_bit  = u32{1} << 1;
inline constexpr u32 rec_uninit_bit  = u32{1} << 2;
inline constexpr u32 gen_no_arg_bit  = u32{1} << 3;
inline constexpr u32 rec_no_arg_bit  = u32{1} << 4;
inline constexpr u32 started_bit     = u32{1} << 5;
inline constexpr u32 rec_latched_bit = u32{1} << 6;
inline constexpr u32 dropped_bit     = u32{1} << 7;  // window-0 delay already latched
inline constexpr u32 owned_mask      = 0xFFu;

inline constexpr u8 stop_mask =
    static_cast<u8>(g::cont | g::rec | g::gen);

// Per-window drop mask. Only type facts and the owned bits are read.
template <u8 W, meta_objects::meta_object_t Obj>
constexpr u8 drop_mask(u32 own) noexcept {
  if constexpr (W == 0) {
    if constexpr (meta_objects::meta_timer_object_t<Obj>) {
      return (!Obj::timer::value) ? stop_mask : u8{0};
    } else if constexpr (meta_objects::meta_empty_object_t<Obj>) {
      return g::gen;
    } else if constexpr (meta_objects::initialized_meta_object_t<Obj>) {
      return ((own & started_bit) != 0 && (own & dropped_bit) == 0) ? u8{0}
                                                                   : g::gen;
    } else {
      return u8{0};
    }
  } else if constexpr (W == 1) {
    if constexpr (!meta_objects::meta_empty_object_t<Obj>) {
      return exp_utilities::eol<meta_objects::meta_produce_t<Obj>> ? stop_mask
                                                                   : u8{0};
    } else {
      return u8{0};
    }
  } else if constexpr (W == 2) {
    if constexpr (meta_objects::meta_timer_object_t<Obj>) {
      return (!Obj::timer::value) ? stop_mask : u8{0};
    } else {
      const bool no_gen = (own & no_gen_bit) != 0;
      const bool rec_uninit = (own & rec_uninit_bit) != 0;
      const bool rec_no_arg = (own & rec_no_arg_bit) != 0;
      return (no_gen && rec_uninit && rec_no_arg) ? stop_mask : u8{0};
    }
  } else {
    const bool no_gen = (own & no_gen_bit) != 0;
    const bool latched = (own & rec_latched_bit) != 0;
    const bool gen_failed =
        (own & gen_uninit_bit) != 0 && (own & gen_no_arg_bit) != 0;
    bool stop = false;
    if constexpr (!meta_objects::meta_empty_object_t<Obj>) {
      stop = stop || (no_gen && exp_utilities::eol<meta_objects::meta_produce_t<Obj>>);
    }
    stop = stop || (latched && gen_failed);
    return stop ? stop_mask : u8{0};
  }
}

// The entry seed: type facts, computed once from Generator / Receiver.
template <class Gen, class Rec>
constexpr u32 seed_bits() {
  constexpr bool gen_has_init =
      meta_objects::has_initializer<typename Gen::function>;
  constexpr bool gen_can_noarg =
      meta_objects::initialize_details::no_arguments_initializable<
          typename Gen::function>;
  constexpr bool rec_has_init =
      meta_objects::has_initializer<typename Rec::function>;
  constexpr bool rec_can_noarg =
      meta_objects::initialize_details::no_arguments_initializable<
          typename Rec::function>;
  u32 bits = 0;
  if constexpr (meta_objects::meta_empty_object_t<Gen>) bits |= no_gen_bit;
  if constexpr (meta_objects::uninitialized_meta_object_t<Gen>)
    bits |= gen_uninit_bit;
  if constexpr (meta_objects::uninitialized_meta_object_t<Rec>)
    bits |= rec_uninit_bit;
  if constexpr (gen_has_init && !gen_can_noarg) bits |= gen_no_arg_bit;
  if constexpr (rec_has_init && !rec_can_noarg) bits |= rec_no_arg_bit;
  return bits;
}

// The initial conditional state (user flags only; instructions live in the
// program the condition emits, not in the flags).
template <class Gen, class Rec>
constexpr u64 seed_word() {
  return u64{seed_bits<Gen, Rec>()};
}

// Rewrite a program's GATES instructions with the drop mask. Other instruction
// families (ARM / ARM2 / QUERY ...) are passed through untouched.
template <class I, u8 M>
struct rewrite_instr {
  static constexpr u32 v = I::value;
  static constexpr u32 out =
      (meta_isa32::family_of(v) == meta_isa32::f_gates)
          ? meta_isa32::make_gates(static_cast<u8>(meta_isa32::gates_of(v) & ~M))
          : v;
  using type = meta_isa32::instr<out>;
};

template <class P, u8 M>
struct rewrite_program;

template <u8 M>
struct rewrite_program<exp_list<>, M> {
  using type = exp_list<>;
};

template <class F, class... R, u8 M>
struct rewrite_program<exp_list<F, R...>, M> {
  using type = exp_list<typename rewrite_instr<F, M>::type,
                        typename rewrite_instr<R, M>::type...>;
};

// Gates byte of the first GATES instruction in a program (0 if none).
template <class P>
struct first_gates_of {
  static constexpr u8 value = 0;
};
template <class F, class... R>
struct first_gates_of<exp_list<F, R...>> {
  static constexpr u8 value =
      (meta_isa32::family_of(F::value) == meta_isa32::f_gates)
          ? meta_isa32::gates_of(F::value)
          : first_gates_of<exp_list<R...>>::value;
};

// The default user Fn: default gates, user bits untouched, no query.
struct unchanged {
  template <class Flags, class W, meta_objects::meta_object_t Obj>
  struct apply {
    static constexpr u64 value = Flags::value & 0xFFFF'FFFFull;
    using program = exp_list<meta_isa32::instr<meta_isa32::make_gates(g::defaults)>>;

  };
};

// The stream wrapper. `value` is the new user state; `program` is the window's
// instruction list after the stream rules are applied. User bits 0..7 can never
// be written by the inner Fn.
template <meta_function_t Fn = unchanged>
struct stream_cond {
  template <class Flags, class W, meta_objects::meta_object_t Obj>
  struct apply {
    using inner = meta_invoke<Fn, Flags, W, Obj>;
    static constexpr u8 Wv = W::value;
    static constexpr u64 u = inner::value;
    static constexpr u32 own_in = static_cast<u32>(u) & owned_mask;
    static constexpr u8 m = drop_mask<Wv, Obj>(own_in);

    using inner_program = std::remove_cvref_t<typename inner::program>;
    using program = typename rewrite_program<inner_program, m>::type;
    static constexpr u8 requested_gates = first_gates_of<inner_program>::value;

    static constexpr u32 user = [] {
      u32 own = own_in;
      if constexpr (Wv == 0) {
        own |= started_bit;
        if constexpr (meta_objects::meta_empty_object_t<Obj>)
          own |= no_gen_bit;
      } else if constexpr (Wv == 1) {
        own &= ~dropped_bit;
      } else if constexpr (Wv == 2) {
        if ((requested_gates & g::rec) != 0 && (requested_gates & g::init) == 0)
          own |= rec_latched_bit;
      } else {
        own &= ~rec_latched_bit;
      }
      return static_cast<u32>((static_cast<u32>(u) & ~owned_mask) | own);
    }();

    static constexpr bool query = inner::query;
    static constexpr u8 query_bitmap = inner::query_bitmap;
    static constexpr u64 value = user;
  };
};

}  // namespace meta_stream_ufco
