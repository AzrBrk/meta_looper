#define META_STATES_LOOPER_BUDGET 2
#include "meta_stream64.hpp"
#include "meta_loop64.hpp"
#include "meta_iostream.hpp"
#include "meta_ios.hpp"

#include <bit>
#include <type_traits>

using namespace meta_core64;
using namespace meta_loop64;
using namespace meta_iostream;
using namespace meta_stream64;

// ---- ISA encoding / validity -------------------------------------------------

static_assert(isa::valid(isa::mem_ext(isa::mem_op_set, 0, 0, 0)));
static_assert(isa::valid(isa::mem_ext(isa::mem_op_xor, 3, 31, 0)));
static_assert(isa::valid(isa::mem_sel_ext(31)));
static_assert(!isa::valid(isa::mem_sel_ext(0) | 0x2000));
static_assert(!isa::valid(isa::ext(4)));  // FAMILY 6 keeps only 0..3
static_assert(!isa::valid(isa::ext(3) | (u16{1} << 8)));  // POP_GEN needs operand 0
static_assert(!isa::valid(isa::mem_ext(isa::mem_op_set, 1, 0, 7)));
static_assert(!isa::valid(isa::mem_ext(isa::mem_op_set, 2, 0, 5)));
static_assert(!isa::valid(isa::mem_ext(isa::mem_op_set, 3, 0, 1)));
static_assert(!isa::valid(isa::mem_ext(isa::mem_op_or, 3, 0, 7)));
static_assert(!isa::valid(isa::mem_ext(isa::mem_op_set, 3, 0, 7)));
static_assert(isa::is_ext(isa::mem_sel_ext(0)));
static_assert(isa::is_mem(isa::mem_ext(isa::mem_op_and, 1, 5, 2)));
static_assert(!isa::is_mem_sel(isa::mem_ext(isa::mem_op_and, 1, 5, 2)));
static_assert(isa::is_mem_sel(isa::mem_sel_ext(5)));
static_assert(!isa::is_mem(isa::mem_sel_ext(5)));
static_assert(isa::mem_segment(isa::mem_sel_ext(5)) == 5);

constexpr u16 and16_seg7_off2 = isa::mem_ext(isa::mem_op_and, 1, 7, 2);
static_assert(isa::mem_op(and16_seg7_off2) == isa::mem_op_and);
static_assert(isa::mem_width_code(and16_seg7_off2) == 1);
static_assert(isa::mem_width_bits(isa::mem_width_code(and16_seg7_off2)) == 16);
static_assert(isa::mem_segment(and16_seg7_off2) == 7);
static_assert(isa::mem_offset(and16_seg7_off2) == 2);
static_assert(isa::mem_mask(0) == 0xFF);
static_assert(isa::mem_mask(1) == 0xFFFF);
static_assert(isa::mem_mask(2) == 0xFFFF'FFFF);
static_assert(isa::mem_mask(3) == ~u64{0});
static_assert(isa::mem_field_valid(0, 7));
static_assert(!isa::mem_field_valid(1, 7));
static_assert(isa::mem_field_valid(1, 6));
static_assert(!isa::mem_field_valid(2, 5));
static_assert(isa::mem_field_valid(2, 4));
static_assert(!isa::mem_field_valid(3, 1));
static_assert(isa::mem_field_valid(3, 0));

constexpr u64 user_word = uw::make(0, 0x1234'5678'9ABC);
static_assert(uw::mail_v(ops::mem_xor(user_word, 3, 2,
                                      isa::mem_width::bits32)) ==
              isa::mem_ext(isa::mem_op_xor, 2, 3, 2));
static_assert(uw::user_v(ops::mem_xor(user_word, 3, 2,
                                      isa::mem_width::bits32)) ==
              uw::user_v(user_word));
static_assert(uw::mail_v(ops::mem_sel(user_word, 5)) == isa::mem_sel_ext(5));
static_assert(uw::mail_v(ops::mem_set(user_word, 1, 2,
                                      isa::mem_width::bits8, true)) ==
              isa::mem_ext(isa::mem_op_set, 0, 1, 2, true));

// ---- direct step: SEL updates the section visible to later windows ----------

struct select_second {
  static constexpr u64 memory[2] = {0x1111'2222'3333'4444ULL,
                                    0x5555'6666'7777'8888ULL};

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 value = [] {
    if constexpr (W == 0) {
      return ops::mem_sel(U, 1);
    } else if constexpr (W == 1) {
      static_assert(Memory == 0x5555'6666'7777'8888ULL,
                    "window 1 must see the selected second section");
      return ops::yield(U);
    } else {
      return ops::yield(U);
    }
  }();

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 memory_value = 0;
};

using gen3 = index_sequence_istream<3>;
inline constexpr auto select_memory = initial_window_memory<select_second>();
static_assert(select_memory.segment_count == 2);
static_assert(select_memory.selected == 0);
static_assert(select_memory.selected_value() == 0x1111'2222'3333'4444ULL);

using select_state = state<lw::make(gates::defaults, 0, 0, 0, 0), 0,
                           meta_ios::transform<identity_fn>, gen3, select_second, select_memory>;
using select_step = step<select_state>;
static_assert(select_step::next::memory_segment == 1);
static_assert(select_step::next::memory.bank.segments[0] ==
              0x1111'2222'3333'4444ULL);
static_assert(select_step::next::memory.bank.segments[1] ==
              0x5555'6666'7777'8888ULL);
static_assert(select_step::next::memory_bank.segments[1] ==
              0x5555'6666'7777'8888ULL);


// ---- MORE chain: SEL then modify; later value calls see the new section/value -

struct chain_sel_modify {
  static constexpr u64 memory[2] = {0xAAAAULL, 0x1122'3344'5566'7788ULL};

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 value = [] {
    if constexpr (W == 0) {
      if constexpr (!lw::ext_v(L)) {
        return ops::mem_sel(U, 1, true);
      } else if constexpr (lw::fuel_v(L) == 14) {
        static_assert(Memory == 0x1122'3344'5566'7788ULL);
        return ops::mem_set(U, 1, 1, isa::mem_width::bits8, true);
      } else if constexpr (lw::fuel_v(L) == 13) {
        static_assert(Memory == 0x1122'3344'5566'8888ULL);
        return ops::yield(U);
      } else {
        static_assert(lw::fuel_v(L) == 13, "unexpected EXT chain depth");
        return ops::yield(U);
      }
    } else {
      return ops::yield(U);
    }
  }();

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 memory_value = ((Memory >> 8) & 0xFF) ^ 0xFF;
};

inline constexpr auto chain_memory = initial_window_memory<chain_sel_modify>();
using chain_state = state<lw::make(gates::defaults, 0, 0, 0, 0), 0,
                          meta_ios::transform<identity_fn>, gen3, chain_sel_modify, chain_memory>;
using chain_step = step<chain_state>;
static_assert(chain_step::next::memory_segment == 1);
static_assert(chain_step::next::memory.bank.segments[0] == 0xAAAAULL);
static_assert(chain_step::next::memory.bank.segments[1] ==
              0x1122'3344'5566'8888ULL);

// ---- direct step: memory_value + width-masked modification ------------------

template <u8 OpIndex, isa::mem_width Width, u8 Offset, u64 Initial, u64 Operand>
struct modify_section {
  static constexpr u64 memory[1] = {Initial};

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 value = [] {
    if constexpr (W == 0) {
      if constexpr (OpIndex == 0)
        return ops::mem_set(U, 0, Offset, Width);
      else if constexpr (OpIndex == 1)
        return ops::mem_or(U, 0, Offset, Width);
      else if constexpr (OpIndex == 2)
        return ops::mem_and(U, 0, Offset, Width);
      else
        return ops::mem_xor(U, 0, Offset, Width);
    } else {
      return ops::yield(U);
    }
  }();

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 memory_value = Operand;
};

template <u8 OpIndex, isa::mem_width Width, u8 Offset, u64 Initial, u64 Operand>
constexpr bool check_modify() {
  using Fn = modify_section<OpIndex, Width, Offset, Initial, Operand>;
  constexpr auto Mem = initial_window_memory<Fn>();
  using S = state<lw::make(gates::defaults, 0, 0, 0, 0), 0, meta_ios::transform<identity_fn>,
                  gen3, Fn, Mem>;
  using st = step<S>;
  constexpr u8 code = static_cast<u8>(Width);
  static_assert(isa::mem_field_valid(code, Offset));
  constexpr u64 mask = isa::mem_mask(code);
  constexpr std::size_t shift = static_cast<std::size_t>(Offset) * 8;
  constexpr u64 field_mask = mask << shift;
  constexpr u64 value = (Operand & mask) << shift;
  constexpr auto expected = [&] {
    if constexpr (OpIndex == 0) return (Initial & ~field_mask) | value;
    else if constexpr (OpIndex == 1) return Initial | value;
    else if constexpr (OpIndex == 2)
      return (Initial & ~field_mask) | (Initial & value);
    else return Initial ^ value;
  }();
  static_assert(st::next::memory.bank.segments[0] == expected);
  static_assert(st::next::memory_segment == 0);
  return true;
}

static_assert(check_modify<0, isa::mem_width::bits8, 3,
                           0x0123'4567'89AB'CDEFULL, 0xFEDC'BA98'7654'3210ULL>());
static_assert(check_modify<0, isa::mem_width::bits16, 2,
                           0x0123'4567'89AB'CDEFULL, 0xFEDC'BA98'7654'3210ULL>());
static_assert(check_modify<0, isa::mem_width::bits32, 1,
                           0x0123'4567'89AB'CDEFULL, 0xFEDC'BA98'7654'3210ULL>());
static_assert(check_modify<0, isa::mem_width::bits64, 0,
                           0x0123'4567'89AB'CDEFULL, 0xFEDC'BA98'7654'3210ULL>());
static_assert(check_modify<1, isa::mem_width::bits8, 3,
                           0x0123'4567'89AB'CDEFULL, 0xFEDC'BA98'7654'3210ULL>());
static_assert(check_modify<1, isa::mem_width::bits16, 2,
                           0x0123'4567'89AB'CDEFULL, 0xFEDC'BA98'7654'3210ULL>());
static_assert(check_modify<1, isa::mem_width::bits32, 1,
                           0x0123'4567'89AB'CDEFULL, 0xFEDC'BA98'7654'3210ULL>());
static_assert(check_modify<1, isa::mem_width::bits64, 0,
                           0x0123'4567'89AB'CDEFULL, 0xFEDC'BA98'7654'3210ULL>());
static_assert(check_modify<2, isa::mem_width::bits8, 3,
                           0x0123'4567'89AB'CDEFULL, 0xFEDC'BA98'7654'3210ULL>());
static_assert(check_modify<2, isa::mem_width::bits16, 2,
                           0x0123'4567'89AB'CDEFULL, 0xFEDC'BA98'7654'3210ULL>());
static_assert(check_modify<2, isa::mem_width::bits32, 1,
                           0x0123'4567'89AB'CDEFULL, 0xFEDC'BA98'7654'3210ULL>());
static_assert(check_modify<2, isa::mem_width::bits64, 0,
                           0x0123'4567'89AB'CDEFULL, 0xFEDC'BA98'7654'3210ULL>());
static_assert(check_modify<3, isa::mem_width::bits8, 3,
                           0x0123'4567'89AB'CDEFULL, 0xFEDC'BA98'7654'3210ULL>());
static_assert(check_modify<3, isa::mem_width::bits16, 2,
                           0x0123'4567'89AB'CDEFULL, 0xFEDC'BA98'7654'3210ULL>());
static_assert(check_modify<3, isa::mem_width::bits32, 1,
                           0x0123'4567'89AB'CDEFULL, 0xFEDC'BA98'7654'3210ULL>());
static_assert(check_modify<3, isa::mem_width::bits64, 0,
                           0x0123'4567'89AB'CDEFULL, 0xFEDC'BA98'7654'3210ULL>());

// The last legal byte position for each width.
static_assert(check_modify<0, isa::mem_width::bits8, 7,
                           0x0123'4567'89AB'CDEFULL, 0xFEDC'BA98'7654'3210ULL>());
static_assert(check_modify<1, isa::mem_width::bits16, 6,
                           0x0123'4567'89AB'CDEFULL, 0xFEDC'BA98'7654'3210ULL>());
static_assert(check_modify<2, isa::mem_width::bits32, 4,
                           0x0123'4567'89AB'CDEFULL, 0xFEDC'BA98'7654'3210ULL>());
static_assert(check_modify<3, isa::mem_width::bits64, 0,
                           0x0123'4567'89AB'CDEFULL, 0xFEDC'BA98'7654'3210ULL>());

// ---- POP_GEN keeps the memory on the switch to single-slot ------------------

struct mem_pop_gen {
  static constexpr u64 memory[1] = {0};

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 value = [] {
    if constexpr (W == 0) {
      if constexpr (!lw::ext_v(L)) {
        return ops::mem_set(U, 0, 0, isa::mem_width::bits8, true);
      } else {
        static_assert(lw::fuel_v(L) == 14);
        return ops::pop_gen(U);
      }
    } else {
      return ops::yield(U);
    }
  }();

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 memory_value = 0xAB;
};

inline constexpr auto pop_memory = initial_window_memory<mem_pop_gen>();
using pop_state = state<lw::make(gates::defaults, 0, 0, 0, 0), 0,
                        meta_ios::transform<identity_fn>, gen3, mem_pop_gen, pop_memory>;
using pop_step = step<pop_state>;
static_assert(pop_step::next::memory_size == 1);
static_assert(pop_step::next::memory.bank.segments[0] == 0xABULL);

// ---- EXT.MEM preserves the type register and its flags -----------------------

struct type_then_mem {
  static constexpr u64 memory[1] = {0};

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj>
  using operand = std::integral_constant<u64, uw::user_v(U)>;

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 value = [] {
    if constexpr (W == 0) {
      if constexpr (!lw::ext_v(L)) {
        return ops::uplcmpt(U, true);
      } else if constexpr (lw::fuel_v(L) == 14) {
        static_assert(lw::t_ready_v(L));
        return ops::mem_xor(U, 0, 1, isa::mem_width::bits8, true);
      } else {
        static_assert(lw::fuel_v(L) == 13);
        static_assert(lw::t_ready_v(L),
                      "EXT.MEM must preserve the type register flags");
        return ops::cmpt(U);
      }
    } else {
      return ops::yield(U);
    }
  }();

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 memory_value = 0xFF;
};

inline constexpr auto type_memory = initial_window_memory<type_then_mem>();
using type_state = state<lw::make(gates::defaults, 0, 0, 0, 0), 0,
                         meta_ios::transform<identity_fn>, gen3, type_then_mem, type_memory>;
using type_step = step<type_state>;
static_assert(type_step::next::memory.bank.segments[0] == 0xFF00ULL);

// ---- cross-round selection and visibility -----------------------------------

struct cross_round_sel {
  static constexpr u64 memory[2] = {0x10ULL, 0x20ULL};

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 value = [] {
    constexpr auto pos = lw::pos_v(L);
    if constexpr (W == 0 && pos == 0) {
      return ops::mem_sel(U, 1);
    } else if constexpr (W == 0 && pos == 1) {
      static_assert(Memory == 0x20ULL, "later round must keep the selection");
      return ops::yield(U);
    } else if constexpr (W == 1 && pos == 0) {
      static_assert(Memory == 0x20ULL, "later window must see the new section");
      return ops::yield(U);
    } else {
      return ops::yield(U);
    }
  }();

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 memory_value = 0;
};

inline constexpr auto cross_memory = initial_window_memory<cross_round_sel>();
using cross_state = state<lw::make(gates::defaults, 0, 0, 0, 0), 0,
                          meta_ios::transform<identity_fn>, gen3, cross_round_sel, cross_memory>;
using cross_run = meta_loop64::run<cross_state, 2>;
static_assert(cross_run::state::memory_segment == 1);
static_assert(cross_run::state::memory_value == 0x20ULL);

// ---- meta_states_looper load, stream wrapper, chunks, and view exposure ------

struct round_counter {
  static constexpr u64 memory[1] = {0};

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 value = [] {
    if constexpr (W == 3)
      return ops::mem_set(U, 0, 0, isa::mem_width::bits64);
    else
      return ops::yield(U);
  }();

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 memory_value = Memory + 1;
};

using counter_condition = meta_ios::stream_states_co<round_counter>;
using counter_loop = meta_states::run<counter_condition, meta_ios::transform<identity_fn>, gen3>;
static_assert(counter_loop::type::memory_size == 1);
static_assert(counter_loop::type::memory_value == 4);
static_assert(counter_loop::type::memory_segment == 0);


// ---- direct window_condition entry (no stream wrapper) -----------------------

struct direct_mem {
  static constexpr u64 memory[1] = {5};

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 value = [] {
    if constexpr (W == 0 && lw::pos_v(L) == 0) {
      static_assert(Memory == 5);
      return ops::yield(U);
    } else if constexpr (W == 3 && lw::pos_v(L) == 0) {
      return ops::mem_or(U, 0, 0, isa::mem_width::bits8);
    } else if constexpr (W == 3 && lw::pos_v(L) == 1) {
      return ops::stop(U);
    } else {
      return ops::yield(U);
    }
  }();

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 memory_value = 0x0A;
};

using direct_condition = window_condition<u64{0}, direct_mem>;
using direct_loop = meta_states::run<direct_condition, meta_ios::transform<identity_fn>, gen3>;
static_assert(direct_loop::type::memory_value == 0x0FULL);

// ---- non-static member array is read as the initial bank --------------------

struct member_memory_fn {
  u64 memory[2] = {0x1122'3344'5566'7788ULL, 0x99AA'BBCC'DDEE'FF00ULL};

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 value = [] {
    if constexpr (W == 0) {
      static_assert(Memory == 0x1122'3344'5566'7788ULL,
                    "the Fn must see the member array's initial content");
      return ops::mem_set(U, 0, 2, isa::mem_width::bits16);
    } else {
      return ops::yield(U);
    }
  }();

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 memory_value = 0xABCD;
};

inline constexpr auto member_memory = initial_window_memory<member_memory_fn>();
static_assert(member_memory.segment_count == 2);
static_assert(member_memory.selected_value() == 0x1122'3344'5566'7788ULL);
static_assert(initial_window_memory<meta_stream64::stream_cond64<member_memory_fn>>()
                  .bank.segments[1] == 0x99AA'BBCC'DDEE'FF00ULL);
using member_state = state<lw::make(gates::defaults, 0, 0, 0, 0), 0,
                           meta_ios::transform<identity_fn>, gen3, member_memory_fn, member_memory>;
using member_step = step<member_state>;
static_assert(member_step::next::memory.bank.segments[0] ==
              0x1122'3344'ABCD'7788ULL);
static_assert(member_step::next::memory.bank.segments[1] ==
              0x99AA'BBCC'DDEE'FF00ULL);

// ---- stream-layer window_balloc: allocate U bits from a memory bitmap --------

static_assert(window_balloc<u8>(0) == (u64{0xFF} << 32));
static_assert(meta_ios::window_balloc<u8>(0) == (u64{0xFF} << 32));
static_assert(window_balloc<u8>(u64{0xFF} << 32) == (u64{0xFF} << 40));
static_assert(window_balloc<bool>(u64{0xFF} << 32) == (u64{1} << 40));

struct allocate_u_byte {
  static constexpr u64 memory[1] = {u64{0xFF} << 32};  // pre-occupied bit 32..39

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 value = [] {
    if constexpr (W == 0) {
      constexpr u64 mask = window_balloc<u8>(Memory);
      constexpr u64 user_mask = mask >> uw::user_shift;
      constexpr std::size_t shift =
          static_cast<std::size_t>(std::countr_zero(mask)) - uw::user_shift;
      constexpr u64 data =
          (uw::user_v(U) & ~user_mask) | (u64{0x5A} << shift);
      return window_balloc_commit(ops::user(U, data));
    } else {
      return ops::yield(U);
    }
  }();

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 memory_value = window_balloc<u8>(Memory);
};

inline constexpr auto alloc_memory = initial_window_memory<allocate_u_byte>();
using alloc_state = state<lw::make(gates::defaults, 0, 0, 0, 0), 0,
                          meta_ios::transform<identity_fn>, gen3, allocate_u_byte, alloc_memory>;
using alloc_step1 = step<alloc_state>;
static_assert(alloc_step1::next::memory_segment == 0);
static_assert(alloc_step1::next::memory.bank.segments[0] ==
              ((u64{0xFF} << 32) | (u64{0xFF} << 40)));
static_assert((uw::user_v(alloc_step1::next::U) & (u64{0xFF} << 16)) == 0);
static_assert((uw::user_v(alloc_step1::next::U) & (u64{0xFF} << 24)) ==
              (u64{0x5A} << 24));

using alloc_step2 = step<typename alloc_step1::next>;
static_assert(alloc_step2::next::memory.bank.segments[0] ==
              ((u64{0xFF} << 32) | (u64{0xFF} << 40) | (u64{0xFF} << 48)));
static_assert((uw::user_v(alloc_step2::next::U) & (u64{0xFF} << 24)) ==
              (u64{0x5A} << 24));
static_assert((uw::user_v(alloc_step2::next::U) & (u64{0xFF} << 32)) ==
              (u64{0x5A} << 32));

struct stream_alloc_once {
  static constexpr u64 memory[1] = {0};

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 value = [] {
    if constexpr (W == 0 && lw::pos_v(L) == 0) {
      constexpr u64 mask = window_balloc<u8>(Memory);
      constexpr u64 user_mask = mask >> uw::user_shift;
      constexpr std::size_t shift =
          static_cast<std::size_t>(std::countr_zero(mask)) - uw::user_shift;
      return window_balloc_commit(
          ops::user(U, (uw::user_v(U) & ~user_mask) | (u64{0x5A} << shift)));
    } else {
      return ops::yield(U);
    }
  }();

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 memory_value = window_balloc<u8>(Memory);
};

using stream_alloc_condition = meta_ios::stream_states_co<stream_alloc_once>;
using stream_alloc_loop =
    meta_states::run<stream_alloc_condition, meta_ios::transform<identity_fn>,
                     index_sequence_istream<1>>;
static_assert(stream_alloc_loop::type::memory.bank.segments[0] ==
              (u64{0xFF} << 32));
static_assert(stream_alloc_loop::type::memory_bank.segments[0] ==
              (u64{0xFF} << 32));

int main() {
  int calls = 0;
  bool ordered = true;
  counter_loop::for_each([&](auto stream) {
    ++calls;
    ordered = ordered && (decltype(stream)::memory_value ==
                          static_cast<u64>(calls));
  });
  if (!ordered || calls != 3) return 1;
  return 0;
}
