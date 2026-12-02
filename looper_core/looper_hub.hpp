#pragma once

// ============================================================================
// looper_step / hub -- hub_co is a meta_states_object whose FLAGS are a
// segment_bank: that bank is the instruction image itself.
//
//   hub_co = meta_states_object<Bank, hub_fn>
//     bank segment 0 : the hub layout
//     bank segment 1.. : instruction words (cond's first, then sub's)
//
//   layout (segment 0):
//     h0: dst[2:0] | src[5:3] | op[7:6] | status[11:8] | from_imm[12]
//     h1: from_reg[1:0] | dest_reg[3:2]
//     h2: pc
//     h3: end (image length)
//
// One `meta_invoke<hub_co, instr<W>>` decodes the word into segment 0 and bumps
// pc: the bank (the image) is the hub's state, nothing is hidden in the fn.
//
// Cond's answer is ONE u64: bit63 has | bit62 end | bits61..30 instruction |
// bits29..0 own state. The looper calls cond with (sub, obj); instructions are
// read only from cond.
// ============================================================================

#include "meta_isa32_v2.hpp"
#include "hub_co.hpp"
#include "loop_actions.hpp"
#include "meta_utilities.hpp"

namespace looper_step_impl {

using namespace meta_isa32;
using exp_utilities::exp_list;

template <u16 V>
struct val {
  static constexpr u16 value = V;
};

// ===== the condition's answer: one u64 =====
constexpr u64 emit_make(bool has, bool end, u32 instr, u32 state) noexcept {
  return (u64{has} << 63) | (u64{end} << 62) |
         ((u64{instr} & 0xFFFF'FFFFull) << 30) |
         (u64{state} & 0x3FFF'FFFFull);
}
constexpr bool emit_has(u64 e) noexcept { return ((e >> 63) & 1u) != 0u; }
constexpr bool emit_end(u64 e) noexcept { return ((e >> 62) & 1u) != 0u; }
constexpr u32 emit_instr(u64 e) noexcept {
  return static_cast<u32>((e >> 30) & 0xFFFF'FFFFull);
}
constexpr u32 emit_state(u64 e) noexcept {
  return static_cast<u32>(e & 0x3FFF'FFFFu);
}

// ===== hub layout (segment 0) =====
constexpr u64 h_make(u8 dst, u8 src, u8 op_code, u16 status, bool from_imm,
                     u8 from, u8 dest, u16 pc, u16 end) noexcept {
  return (u64{dst} & 7u) | ((u64{src} & 7u) << 3) | ((u64{op_code} & 3u) << 6) |
         ((u64{status} & 0xFu) << 8) | ((u64{from_imm} & 1u) << 12) |
         ((u64{from} & 3u) << 16) | ((u64{dest} & 3u) << 18) |
         (u64{pc} << 32) | (u64{end} << 48);
}
constexpr u8 h_dst(u64 f) noexcept { return static_cast<u8>(f & 7u); }
constexpr u8 h_src(u64 f) noexcept { return static_cast<u8>((f >> 3) & 7u); }
constexpr u8 h_op(u64 f) noexcept { return static_cast<u8>((f >> 6) & 3u); }
constexpr u16 h_status(u64 f) noexcept { return static_cast<u16>((f >> 8) & 0xFu); }
constexpr bool h_from_imm(u64 f) noexcept { return ((f >> 12) & 1u) != 0u; }
constexpr u8 h_from(u64 f) noexcept { return static_cast<u8>((f >> 16) & 3u); }
constexpr u8 h_dest(u64 f) noexcept { return static_cast<u8>((f >> 18) & 3u); }
constexpr u16 h_pc(u64 f) noexcept { return static_cast<u16>(f >> 32); }
constexpr u16 h_end(u64 f) noexcept { return static_cast<u16>(f >> 48); }

namespace hop {
inline constexpr u8 undefined = 0;
inline constexpr u8 copy      = 1;
}  // namespace hop
namespace hst {
inline constexpr u16 done     = u16{1} << 0;
inline constexpr u16 err_port = u16{1} << 1;
inline constexpr u16 err_reg  = u16{1} << 2;
}  // namespace hst

// ===== image: segment 0 = layout, then the words =====
template <u64 Layout, class List>
struct make_image;
template <u64 Layout, class... I>
struct make_image<Layout, exp_list<I...>> {
  static constexpr std::size_t count = sizeof...(I);
  static constexpr std::size_t segs = 1 + (count + 1) / 2;
  static constexpr auto value = [] {
    meta_objects::meta_op_bits::segment_bank<segs, u64> bank{};
    bank.write(0, Layout);
    constexpr u32 ws[count == 0 ? 1 : count] = {I::value...};
    for (std::size_t i = 0; i < count; ++i)
      bank.write(1 + i / 2, bank.read(1 + i / 2) | (u64{ws[i]} << (32u * (i % 2))));
    return bank;
  }();
};

template <u16 Pc, auto Bank>
constexpr u32 instr_at() noexcept {
  return static_cast<u32>(Bank.read(1 + Pc / 2) >> (32u * (Pc % 2)));
}

// ===== hub fn: decodes a word into segment 0 (the bank IS the state) =====
struct hub_fn {
  template <class Flags, class Instr>
  struct apply {
    static constexpr auto value = [] {
      auto bank = Flags::value;                 // segment_bank
      const u64 layout = bank.read(0);
      const u32 w = Instr::value;
      bank.write(0, h_make(dst_of(w), src_of(w), hop::copy,
                           h_status(layout), !mode_of(w), src_of(w),
                           dst_of(w), static_cast<u16>(h_pc(layout) + 1),
                           h_end(layout)));
      return bank;
    }();
  };
};

// ===== collect: call cond (with sub and obj) until end =====
template <class L>
struct collected {
  using list = L;
};

template <class Cond, class Sub, class Obj, class... Instrs>
struct collect;

template <class Cond, class Sub, class Obj, class L>
struct collect_next;
template <class Cond, class Sub, class Obj, class... X>
struct collect_next<Cond, Sub, Obj, exp_list<X...>> {
  using type = collect<Cond, Sub, Obj, X...>;
};

template <class Cond, class Sub, class Obj, class... Instrs>
struct collect {
  using C1 = meta_invoke<Cond, Sub, Obj>;
  static constexpr u64 e = C1::flags::value;
  using here = select_if_t<
      emit_has(e), always_fn<exp_list<Instrs..., instr<emit_instr(e)>>>,
      always_fn<exp_list<Instrs...>>>;
  using next = typename collect_next<
      typename C1::template meta_set<meta_objects::flags_operator<
          (u64{emit_state(e)})>>,
      Sub, Obj, here>::type;
  using list = typename select_if_t<emit_end(e),
      always_fn<collected<here>>, always_fn<next>>::list;
  using type = list;
};

// ===== deliver =====
template <u8 P, u32 W, class Payload, class U, class C, class S>
struct deliver;

template <u32 W, class Payload, class U, class C, class S>
struct deliver<0, W, Payload, U, C, S> {
  using u = meta_invoke<U, instr<W>, Payload>;
  using c = C;
  using s = S;
};
template <u32 W, class Payload, class U, class C, class S>
struct deliver<1, W, Payload, U, C, S> {
  using u = U;
  using c = meta_invoke<C, instr<W>, Payload>;
  using s = S;
};
template <u32 W, class Payload, class U, class C, class S>
struct deliver<2, W, Payload, U, C, S> {
  using u = U;
  using c = C;
  using s = meta_invoke<S, instr<W>, Payload>;
};

// ===== execute: pc/end are read from segment 0 of the bank =====
template <class Ch, class U, class C, class S, class Obj,
          bool Done = (h_pc(Ch::flags::value.read(0)) >=
                       h_end(Ch::flags::value.read(0)))>
struct run_impl;

template <class Ch, class U, class C, class S, class Obj>
struct run_impl<Ch, U, C, S, Obj, true> {
  using hub = Ch;
  using ufco = U;
  using cond = C;
  using sub = S;
};

template <class Ch, class U, class C, class S, class Obj>
struct run_impl<Ch, U, C, S, Obj, false> {
  static constexpr u64 layout = Ch::flags::value.read(0);
  static constexpr u32 w = instr_at<h_pc(layout), Ch::flags::value>();
  using hub1 = meta_invoke<Ch, instr<w>>;
  static constexpr u64 hf = hub1::flags::value.read(0);
  static constexpr u16 payload_v = [] {
    if constexpr (h_from_imm(hf)) return static_cast<u16>(imm_of(w));
    else {
      constexpr u8 src = h_src(hf);
      constexpr u8 r = h_from(hf);
      if constexpr (src == 0) return read_reg(U::flags::value, r);
      else if constexpr (src == 1) return read_reg(C::flags::value, r);
      else return read_reg(S::flags::value, r);
    }
  }();
  using payload = val<payload_v>;
  using d = deliver<h_dst(hf), w, payload, U, C, S>;
  using tail = run_impl<hub1, typename d::u, typename d::c, typename d::s, Obj>;
  using hub = typename tail::hub;
  using ufco = typename tail::ufco;
  using cond = typename tail::cond;
  using sub = typename tail::sub;
};

}  // namespace looper_step_impl

namespace looper {

template <meta_objects::meta_states_object_t Ufco,
          meta_objects::meta_states_object_t Cond,
          meta_objects::meta_states_object_t Sub,
          meta_objects::meta_object_t Rec, meta_objects::meta_object_t Gen>
struct looper_step {
  template <class HubCo, class U, class C, class S, class Obj>
  struct hub : looper_step_impl::run_impl<HubCo, U, C, S, Obj> {
    using hub_co_t = typename looper_step_impl::run_impl<HubCo, U, C, S, Obj>::hub;
    using ufco = typename looper_step_impl::run_impl<HubCo, U, C, S, Obj>::ufco;
    using cond = typename looper_step_impl::run_impl<HubCo, U, C, S, Obj>::cond;
    using sub = typename looper_step_impl::run_impl<HubCo, U, C, S, Obj>::sub;
  };
};

}  // namespace looper
