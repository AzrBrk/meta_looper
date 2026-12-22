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
using meta_core64::window_memory_fn_t;
using meta_core64::window_callable_t;
namespace lw = meta_core64::lw;
namespace gates = meta_core64::gates;
namespace isa = meta_core64::isa;
namespace uw = meta_core64::uw;
namespace xw = meta_core64::xw;

// ===== window extended memory =====
// A bank of u64 segments plus the currently selected segment. A window Fn's
// value only receives bank.segments[selected]; switching segments is the
// EXT.MEM.SEL instruction. N == 0 is the "no memory declared" carrier, so the
// state type can keep a single trailing Memory parameter.
template <std::size_t N>
struct window_memory_state {
  static_assert(N >= 1 && N <= 32,
                "window memory supports 1..32 sections");
  meta_objects::segment_bank<N> bank{};
  u8 selected = 0;

  constexpr bool operator==(const window_memory_state&) const noexcept = default;
  static constexpr std::size_t segment_count = N;
  constexpr u64 selected_value() const noexcept {
    return bank.segments[selected];
  }
  template <std::size_t I>
  consteval window_memory_state with_segment(u64 value) const {
    auto result = *this;
    result.bank = bank.template with_segment<I>(value);
    return result;
  }
  consteval window_memory_state with_selected(u8 index) const {
    auto result = *this;
    result.selected = index;
    return result;
  }
};

template <>
struct window_memory_state<0> {
  u8 selected = 0;
  constexpr bool operator==(const window_memory_state&) const noexcept = default;
  static constexpr std::size_t segment_count = 0;
  constexpr u64 selected_value() const noexcept { return 0; }
};

// Expose the complete bank on state / result views with declared memory.
template <auto Memory, class = void>
struct window_memory_bank_holder {};

template <auto Memory>
struct window_memory_bank_holder<Memory, std::void_t<decltype(Memory.bank)>> {
  using memory_bank_type = std::remove_cvref_t<decltype(Memory.bank)>;
  static constexpr auto memory_bank = Memory.bank;
};

template <class Memory>
struct window_memory_size : std::integral_constant<std::size_t, 0> {};
template <std::size_t N>
struct window_memory_size<window_memory_state<N>>
    : std::integral_constant<std::size_t, N> {};
template <class Memory>
inline constexpr std::size_t window_memory_size_v =
    window_memory_size<std::remove_cvref_t<Memory>>::value;

template <class Fn, auto Memory>
concept window_fn_for_memory_t =
    (window_memory_size_v<decltype(Memory)> == 0 && window_fn_t<Fn>) ||
    (window_memory_size_v<decltype(Memory)> > 0 && window_memory_fn_t<Fn>);

template <class Fn>
consteval bool window_memory_declared() {
  if constexpr (requires { Fn::memory; }) {
    return true;
  } else if constexpr (requires { typename Fn::memory_source; }) {
    return window_memory_declared<typename Fn::memory_source>();
  } else {
    return false;
  }
}

template <class Fn>
inline constexpr bool window_memory_declared_v = window_memory_declared<Fn>();

template <std::size_t N>
consteval window_memory_state<N> window_memory_from_array(
    const u64 (&values)[N]) {
  static_assert(N >= 1 && N <= 32,
                "window memory must have 1..32 segments");
  window_memory_state<N> result{};
  for (std::size_t i = 0; i < N; ++i) result.bank.segments[i] = values[i];
  return result;
}

// Load the initial bank from Fn::memory (following memory_source through
// wrappers). The array may be a static constexpr member or a member of a
// default-constructible Fn; it supplies the initial contents. The initial
// selection is always segment 0.
template <class Fn>
consteval auto initial_window_memory() {
  if constexpr (requires { Fn::memory; }) {
    constexpr bool member_array =
        std::is_member_object_pointer_v<decltype(&Fn::memory)>;
    if constexpr (member_array) {
      if constexpr (requires { Fn{}; }) {
        constexpr Fn instance{};
        using array_type = decltype(instance.memory);
        if constexpr (std::is_array_v<array_type>) {
          using element_type =
              std::remove_cv_t<std::remove_extent_t<array_type>>;
          static_assert(std::is_same_v<element_type, u64>,
                        "window memory elements must be u64");
          return window_memory_from_array(instance.memory);
        } else {
          static_assert(std::is_array_v<array_type>,
                        "window memory must be a u64 array");
          return window_memory_state<0>{};
        }
      } else {
        static_assert(std::is_default_constructible_v<Fn>,
                      "non-static window memory requires a default-constructible Fn");
        return window_memory_state<0>{};
      }
    } else {
      using array_type = decltype(Fn::memory);
      if constexpr (std::is_array_v<array_type>) {
        using element_type =
            std::remove_cv_t<std::remove_extent_t<array_type>>;
        static_assert(std::is_same_v<element_type, u64>,
                      "window memory elements must be u64");
        return window_memory_from_array(Fn::memory);
      } else {
        static_assert(std::is_array_v<array_type>,
                      "window memory must be a u64 array");
        return window_memory_state<0>{};
      }
    }
  } else if constexpr (requires { typename Fn::memory_source; }) {
    return initial_window_memory<typename Fn::memory_source>();
  } else {
    return window_memory_state<0>{};
  }
}

template <class Fn, auto Memory>
struct window_binding {
  using memory_type = std::remove_cvref_t<decltype(Memory)>;
  static constexpr bool has_memory = window_memory_size_v<memory_type> > 0;
  static constexpr u64 memory_value = Memory.selected_value();
  using adapter = meta_core64::window_value_adapter<Fn, has_memory, memory_value>;
};

template <u64 Lv, u64 Uv, meta_objects::meta_object_t Rec,
          meta_objects::meta_object_t Gen, class Fn,
          auto Memory = window_memory_state<0>{}, u64 Xv = 0>
  requires window_fn_for_memory_t<Fn, Memory>
struct state : window_memory_bank_holder<Memory> {
  static constexpr u64 L = Lv;
  static constexpr u64 U = Uv;
  static constexpr u64 X = Xv;
  using rec = Rec;
  using gen = Gen;
  using source = Gen;
  using fn  = Fn;
  using memory_type = std::remove_cvref_t<decltype(Memory)>;
  static constexpr auto memory = Memory;
  static constexpr std::size_t memory_size = window_memory_size_v<memory_type>;
  static constexpr u8 memory_segment = Memory.selected;
  static constexpr u64 memory_value = Memory.selected_value();
  static_assert(!window_memory_declared_v<Fn> || memory_size > 0,
                "window memory must be loaded by meta_states_looper");
};

template <u64 Lv, u64 Uv, meta_objects::meta_object_t Rec, class Fn,
          auto Memory = window_memory_state<0>{}, u64 Xv = 0>
  requires window_fn_for_memory_t<Fn, Memory>
struct single_state : window_memory_bank_holder<Memory> {
  static constexpr u64 L = Lv;
  static constexpr u64 U = Uv;
  static constexpr u64 X = Xv;
  using rec = Rec;
  using source = Rec;
  using fn = Fn;
  using memory_type = std::remove_cvref_t<decltype(Memory)>;
  static constexpr auto memory = Memory;
  static constexpr std::size_t memory_size = window_memory_size_v<memory_type>;
  static constexpr u8 memory_segment = Memory.selected;
  static constexpr u64 memory_value = Memory.selected_value();
  static_assert(!window_memory_declared_v<Fn> || memory_size > 0,
                "window memory must be loaded by meta_states_looper");
};

// Bind the slot layout only at entry or on POP_GEN. Subsequent single steps
// never carry a generator, even across a chunk boundary.
template <u64 L, u64 U, meta_objects::meta_object_t Rec, class Fn,
          auto Memory = window_memory_state<0>{}, u64 X = 0>
  requires window_fn_for_memory_t<Fn, Memory>
consteval auto single_entry() {
  constexpr u64 base = lw::with_flag(L, lw::pop_gen, false);
  if constexpr (requires { Fn::template single_looper<base, Rec>; })
    return single_state<Fn::template single_looper<base, Rec>, U, Rec, Fn,
                        Memory, X>{};
  else
    return single_state<base, U, Rec, Fn, Memory, X>{};
}

template <u64 L, u64 U, meta_objects::meta_object_t Rec,
          meta_objects::meta_object_t Gen, class Fn,
          auto Memory = window_memory_state<0>{}, u64 X = 0>
  requires window_fn_for_memory_t<Fn, Memory>
using entry_state = decltype([] {
  if constexpr (meta_objects::meta_empty_object_t<Gen>)
    return single_entry<L, U, Rec, Fn, Memory, X>();
  else
    return state<L, U, Rec, Gen, Fn, Memory, X>{};
}());

// Value-plane condition carrier: a seed user word plus a window Fn. It is
// deliberately NOT a meta object (no `apply` / `meta_set`), so the type-plane
// protocol can never mistake it for one; see AGENTS.md rule 9.
template <u64 Seed, window_callable_t Fn>
struct window_condition {
  static constexpr u64 seed = Seed;
  using function = Fn;
};

template <class T>
concept window_condition_t =
    requires {
      T::seed;
      typename T::function;
    } && window_callable_t<typename T::function>;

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
// sentinel: void is a valid operand. All control bits live in L. Window memory
// travels beside the request/register; it is data state, not a control bit.
template <u64 L, u64 U, class T, auto Memory, u64 X = 0>
struct ext_result {
  static constexpr u64 control = L & ~(lw::ext_mask | lw::fuel_mask);
  static constexpr u64 request = U;
  using type = T;
  static constexpr auto memory = Memory;
  static constexpr u64 x = X;
};

template <class Memory>
consteval Memory movsb_copy_bytes(Memory memory, unsigned src, unsigned dst,
                                  unsigned count, bool backward) {
  for (unsigned i = 0; i < count; ++i) {
    const unsigned si = backward ? src - i : src + i;
    const unsigned di = backward ? dst - i : dst + i;
    const unsigned ss = si / 8;
    const unsigned so = (si % 8) * 8;
    const unsigned ds = di / 8;
    const unsigned doff = (di % 8) * 8;
    const u64 byte = (memory.bank.segments[ss] >> so) & 0xFF;
    memory.bank.segments[ds] =
        (memory.bank.segments[ds] & ~(u64{0xFF} << doff)) | (byte << doff);
  }
  return memory;
}

template <u64 L, u64 U, meta_objects::meta_object_t Obj, class Fn, class T,
          auto Memory, u64 X = 0>
  requires window_fn_for_memory_t<Fn, Memory>
consteval auto execute_ext() {
  constexpr u16 mail = uw::mail_v(U);
  constexpr u8 op = isa::opcode(mail);
  constexpr u8 window = lw::window_v(L);
  using memory_type = std::remove_cvref_t<decltype(Memory)>;
  constexpr bool has_memory = window_memory_size_v<memory_type> > 0;
  constexpr bool mem_inst = isa::is_ext_mem(mail);
  constexpr bool sel_inst = isa::is_mem_sel(mail);
  constexpr bool mb_inst = isa::is_movsb(mail);
  constexpr bool mb_step = op == isa::x_movsb;
  constexpr unsigned mb_count = xw::movsb_count(X);
  constexpr bool mb_backward = xw::movsb_direction(X);
  constexpr u8 mb_src = xw::byte_v(X, xw::src_byte);
  constexpr u8 mb_dst = xw::byte_v(X, xw::dst_byte);
  constexpr unsigned mb_capacity =
      static_cast<unsigned>(memory_type::segment_count) * 8u;
  static_assert(isa::valid(mail), "invalid EXT instruction");
  if constexpr (isa::is_ldiw(mail)) {
    static_assert(lw::fuel_v(L) > 0, "LDIW payload exhausted window fuel");
    if constexpr (lw::fuel_v(L) > 0) {
      constexpr u64 next_l = lw::with_fuel(L, lw::fuel_v(L) - 1);
      using binding = window_binding<Fn, Memory>;
      constexpr u16 payload_ack_mail = isa::ack(
          0, isa::reason_ok, lw::t0_v(next_l) != 0,
          lw::t1_v(next_l) != 0, true);
      constexpr u64 payload_ack = uw::with_mail(U, payload_ack_mail);
      constexpr u64 reply = meta_core64::window_value_call<
          Fn, binding::has_memory, binding::memory_value>
          ::template value<window, next_l, payload_ack, Obj>;
      constexpr u16 payload = uw::mail_v(reply);
      static_assert(isa::ldiw_payload_valid(payload),
                    "LDIW payload reserved bits must be zero");
      constexpr u8 reg_index = isa::ldiw_payload_reg(payload);
      constexpr u16 imm = static_cast<u16>(
          (isa::ldiw_payload_imm_high(payload) << 7) |
          isa::ldiw_imm_low(mail));
      constexpr u64 next_x = xw::with_word(X, reg_index, imm);
      if constexpr (!isa::more(mail)) {
        return ext_result<L, uw::with_mail(reply, mail), T, Memory,
                          next_x>{};
      } else {
        static_assert(lw::fuel_v(L) > 1, "LDIW MORE exhausted window fuel");
        if constexpr (lw::fuel_v(L) > 1) {
          constexpr u64 after = lw::with_fuel(L, lw::fuel_v(L) - 2);
          constexpr u64 ack = uw::with_mail(reply, isa::ack(
              0, isa::reason_ok, lw::t0_v(after) != 0,
              lw::t1_v(after) != 0));
          constexpr u64 next_reply = meta_core64::window_value_call<
              Fn, binding::has_memory, binding::memory_value>
              ::template value<window, after, ack, Obj>;
          constexpr u16 last = uw::mail_v(next_reply);
          if constexpr (isa::is_ext(last)) {
            return execute_ext<after, next_reply, Obj, Fn, T, Memory,
                               next_x>();
          } else {
            static_assert(isa::valid(last), "invalid instruction after LDIW");
            if constexpr (isa::is_ack(last))
              return ext_result<after, uw::with_mail(next_reply, mail), T,
                                Memory, next_x>{};
            else
              return ext_result<after, next_reply, T, Memory, next_x>{};
          }
        }
      }
    }
  } else {
  using reg = typename decltype([] {
    if constexpr (mem_inst || sel_inst || mb_inst)
      return std::type_identity<T>{};
    else if constexpr (op == isa::x_uplcmpt)
      return std::type_identity<typename Fn::template operand<window, L, U, Obj>>{};
    else if constexpr (op == isa::x_clrcmpt)
      return std::type_identity<void>{};
    else
      return std::type_identity<T>{};
  }())::type;
  constexpr auto next_memory = [] {
    if constexpr (mb_inst) {
      static_assert(has_memory, "MOVSB requires window memory");
      if constexpr (has_memory) {
        static_assert(mb_count <= mb_capacity,
                      "MOVSB count exceeds window memory capacity");
        static_assert(mb_src < mb_capacity && mb_dst < mb_capacity,
                      "MOVSB address out of range");
        if constexpr (mb_step) {
          static_assert(mb_count > 0, "MOVSB requires non-zero count");
          return movsb_copy_bytes(Memory, mb_src, mb_dst, 1, mb_backward);
        } else if constexpr (mb_count == 0) {
          return Memory;
        } else if constexpr (mb_backward) {
          static_assert(mb_src + 1 >= mb_count && mb_dst + 1 >= mb_count,
                        "MOVSB backward range out of range");
          return movsb_copy_bytes(Memory, mb_src, mb_dst, mb_count,
                                  mb_backward);
        } else {
          static_assert(mb_src + mb_count <= mb_capacity &&
                            mb_dst + mb_count <= mb_capacity,
                        "MOVSB forward range out of range");
          return movsb_copy_bytes(Memory, mb_src, mb_dst, mb_count,
                                  mb_backward);
        }
      } else {
        return Memory;
      }
    } else if constexpr (mem_inst || sel_inst) {
      static_assert(has_memory, "EXT.MEM requires window memory");
      if constexpr (has_memory) {
        constexpr u8 segment = isa::mem_segment(mail);
        static_assert(segment < memory_type::segment_count,
                      "EXT.MEM segment out of range");
        if constexpr (sel_inst) {
          return Memory.with_selected(segment);
        } else {
          constexpr u8 width_code = isa::mem_width_code(mail);
          constexpr u8 offset = isa::mem_offset(mail);
          static_assert(isa::mem_field_valid(width_code, offset),
                        "EXT.MEM field out of range");
          if constexpr (requires {
              Fn::template memory_value<window, L, U, Obj,
                                        Memory.selected_value()>;
            }) {
            constexpr u64 width_mask = isa::mem_mask(width_code);
            constexpr std::size_t shift = static_cast<std::size_t>(offset) * 8;
            constexpr u64 field_mask = width_mask << shift;
            constexpr u64 raw = Fn::template memory_value<
                window, L, U, Obj, Memory.selected_value()>;
            constexpr u64 field_bits = (raw & width_mask) << shift;
            constexpr u64 old = Memory.bank.segments[segment];
            constexpr u8 memop = isa::mem_op(mail);
            constexpr u64 updated_segment = [] {
              if constexpr (memop == isa::mem_op_set)
                return (old & ~field_mask) | field_bits;
              else if constexpr (memop == isa::mem_op_or)
                return old | field_bits;
              else if constexpr (memop == isa::mem_op_and)
                return (old & ~field_mask) | (old & field_bits);
              else
                return old ^ field_bits;
            }();
            return Memory.template with_segment<segment>(updated_segment);
          } else {
            static_assert(requires {
              Fn::template memory_value<window, L, U, Obj,
                                        Memory.selected_value()>;
            }, "EXT.MEM requires Fn::memory_value");
            return Memory;
          }
        }
      } else {
        return Memory;
      }
    } else {
      return Memory;
    }
  }();
  constexpr u64 updated = [] {
    if constexpr (mem_inst || sel_inst || mb_inst) {
      // EXT.MEM preserves the type register and its flags.
      return L;
    } else if constexpr (op == isa::x_pop_gen) {
      return lw::set_flag(L, lw::pop_gen);
    } else if constexpr (op == isa::x_cmpt) {
      static_assert(lw::t_ready_v(L), "CMPT requires UPLCMPT in this step");
      using rhs = typename Fn::template operand<window, L, U, Obj>;
      return (L & ~lw::t_eq_mask) | lw::t_valid_mask |
             (meta_core64::mask64(std::is_same_v<T, rhs>) & lw::t_eq_mask);
    } else if constexpr (op == isa::x_uplcmpt) {
      return (L & ~lw::type_mask) | lw::t_ready_mask;
    } else if constexpr (op == isa::x_clrcmpt) {
      return L & ~lw::type_mask;
    } else {
      return L;
    }
  }();
  constexpr u64 next_x = [] {
    if constexpr (mb_inst) {
      if constexpr (mb_step) {
        const u8 new_src = static_cast<u8>(
            mb_src + (mb_backward ? u8{255} : u8{1}));
        const u8 new_dst = static_cast<u8>(
            mb_dst + (mb_backward ? u8{255} : u8{1}));
        const u64 with_src = xw::with_byte(X, xw::src_byte, new_src);
        const u64 with_dst = xw::with_byte(with_src, xw::dst_byte, new_dst);
        return xw::with_movsb_count(with_dst, mb_count - 1);
      } else if constexpr (mb_count == 0) {
        return X;
      } else {
        const unsigned delta = mb_backward ? 256u - mb_count : mb_count;
        const u8 new_src = static_cast<u8>(
            (static_cast<unsigned>(mb_src) + delta) & 0xFFu);
        const u8 new_dst = static_cast<u8>(
            (static_cast<unsigned>(mb_dst) + delta) & 0xFFu);
        const u64 with_src = xw::with_byte(X, xw::src_byte, new_src);
        const u64 with_dst = xw::with_byte(with_src, xw::dst_byte, new_dst);
        return xw::with_movsb_count(with_dst, 0);
      }
    } else {
      return X;
    }
  }();
  if constexpr (!isa::more(mail) || lw::fuel_v(L) == 0) {
    static_assert(!isa::more(mail), "EXT MORE exhausted window fuel");
    return ext_result<updated, U, reg, next_memory, next_x>{};
  } else {
    constexpr u64 next = lw::with_fuel(updated, lw::fuel_v(L) - 1);
    constexpr u64 ack = uw::with_mail(U, isa::ack(
        0, isa::reason_ok, lw::t0_v(next) != 0, lw::t1_v(next) != 0));
    using next_binding = window_binding<Fn, next_memory>;
    constexpr u64 reply = meta_core64::window_value_call<
        Fn, next_binding::has_memory, next_binding::memory_value>
        ::template value<window, next, ack, Obj>;
    constexpr u16 last = uw::mail_v(reply);
    if constexpr (isa::is_ext(last)) {
      return execute_ext<next, reply, Obj, Fn, reg, next_memory, next_x>();
    } else {
      static_assert(isa::valid(last), "invalid instruction after EXT");
      if constexpr (isa::is_ack(last))
        return ext_result<next, uw::with_mail(reply, mail), reg,
                          next_memory, next_x>{};
      else
        return ext_result<next, reply, reg, next_memory, next_x>{};
    }
  }
  }
}

// A condition may constrain effective gates without replacing the request.
template <window_callable_t Fn, meta_objects::meta_object_t Obj, u16 Seed,
          u64 L, u64 U>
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
          u64 PrevRequest, meta_objects::meta_object_t Obj, class Fn,
          class T = void, auto Memory = window_memory_state<0>{},
          u64 X = 0>
  requires window_fn_for_memory_t<Fn, Memory>
struct window_exchange {
  using reg = T;
  static constexpr u64 request = PrevRequest;
  static constexpr u64 word    = PrevRequest;
  static constexpr u64 looper  = Looper;
  static constexpr bool staged = false;
  static constexpr auto memory = Memory;
  static constexpr u64 x = X;
};

template <u8 Window, u16 Seed, u64 Looper, u64 PrevRequest,
          meta_objects::meta_object_t Obj, class Fn, class T, auto Memory,
          u64 X>
  requires window_fn_for_memory_t<Fn, Memory>
struct window_exchange<true, true, Window, Seed, Looper, PrevRequest, Obj, Fn,
                       T, Memory, X> {
  using reg = T;
  using binding = window_binding<Fn, Memory>;
  static constexpr u64 seed_word = uw::with_mail(PrevRequest, Seed);
  static constexpr u64 request = meta_core64::communicate<
      Looper, seed_word, Obj, typename binding::adapter>();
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
  static constexpr auto memory = Memory;
  static constexpr u64 x = X;
};

template <u8 Window, u16 Seed, u64 Looper, u64 PrevRequest,
          meta_objects::meta_object_t Obj, class Fn, class T, auto Memory,
          u64 X>
  requires window_fn_for_memory_t<Fn, Memory> &&
      (isa::is_ext(uw::mail_v(meta_core64::communicate<
          Looper, uw::with_mail(PrevRequest, Seed), Obj,
          typename window_binding<Fn, Memory>::adapter>())))
struct window_exchange<true, true, Window, Seed, Looper, PrevRequest, Obj, Fn,
                       T, Memory, X> {
  using binding = window_binding<Fn, Memory>;
  static constexpr u64 initial = meta_core64::communicate<
      Looper, uw::with_mail(PrevRequest, Seed), Obj, typename binding::adapter>();
  static constexpr u64 start = settle(Looper, Seed) | lw::ext_mask | lw::fuel_mask;
  using execution = decltype(execute_ext<start, initial, Obj, Fn, T, Memory, X>());
  using reg = typename execution::type;
  static constexpr u64 request = execution::request;
  static constexpr u16 settled = settled_mail(uw::mail_v(request), Window, Seed);
  static constexpr u64 word = uw::with_mail(request, settled);
  static constexpr u64 applied = isa::is_ext(settled) || settled == Seed
      ? execution::control : settle(execution::control, settled);
  static constexpr u64 looper = constrain_gates<Fn, Obj, Seed, Looper, word>(applied);
  static constexpr bool staged = true;
  static constexpr auto memory = execution::memory;
  static constexpr u64 x = execution::x;
};

template <u8 Window, u16 Seed, u64 Looper, u64 PrevRequest,
          meta_objects::meta_object_t Obj, class Fn, class T, auto Memory,
          u64 X>
  requires window_fn_for_memory_t<Fn, Memory>
struct window_exchange<true, false, Window, Seed, Looper, PrevRequest, Obj, Fn,
                       T, Memory, X> {
  using reg = T;
  static constexpr u64 request = uw::with_mail(PrevRequest, Seed);
  static constexpr u64 word    = request;
  static constexpr u64 looper  = settle(Looper, settled_mail(Seed, Window));
  static constexpr bool staged = false;
  static constexpr auto memory = Memory;
  static constexpr u64 x = X;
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
                             0, seed0, L0, U0, typename S::gen, cond, void,
                             S::memory, S::X>;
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
                             seed1, L1, U1, gen1, cond, typename w0::reg,
                             w0::memory, w0::x>;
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
                             seed2, L2, U2, typename S::rec, cond,
                             typename w1::reg, w1::memory, w1::x>;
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
                             seed3, L3, U3, rec1, cond, typename w2::reg,
                             w2::memory, w2::x>;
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
      return single_entry<L4, U4, rec1, Fn, w3::memory, w3::x>();
    else
      return state<L4, U4, rec1, gen1, Fn, w3::memory, w3::x>{};
  }());
  static constexpr bool forward_direction =
      lw::flag_v(next::L, lw::forward_direction);
};

template <u64 L, u64 U, meta_objects::meta_object_t Rec, class Fn,
          auto Memory, u64 X>
  requires window_fn_for_memory_t<Fn, Memory>
struct step<single_state<L, U, Rec, Fn, Memory, X>> {
  using S = single_state<L, U, Rec, Fn, Memory, X>;
  static constexpr bool enter2 = lw::pos_v(L) != lw::pos_max;
  static constexpr u16 delay2 = round_delay<S>;
  static constexpr bool has_delay2 = isa::is_delay(delay2);
  static constexpr u16 seed2 = delay_seed(delay2, has_delay2, 2);
  static constexpr u64 L2 = begin_window(round_entry_looper<S>, 2);
  using w2 = window_exchange<enter2, delay_negotiates(delay2, has_delay2, 2),
                             2, seed2, L2, round_entry_word<S>, Rec, Fn, void,
                             Memory, X>;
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
                             3, seed3, L3, w2::word, rec1, Fn, typename w2::reg,
                             w2::memory, w2::x>;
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
  using next = single_state<L4, U4, rec1, Fn, w3::memory, w3::x>;
  static constexpr bool forward_direction = lw::flag_v(L4, lw::forward_direction);
};

template <u64 L, u64 U, meta_objects::meta_object_t Rec, class Fn,
          auto Memory, u64 X>
  requires window_fn_for_memory_t<Fn, Memory>
struct step<state<L, U, Rec, meta_objects::meta_empty_o, Fn, Memory, X>>
    : step<decltype(single_entry<L, U, Rec, Fn, Memory, X>())> {};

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
                     gen1, typename S::fn, S::memory>;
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
