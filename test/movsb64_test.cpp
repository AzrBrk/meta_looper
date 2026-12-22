#define META_STATES_LOOPER_BUDGET 2
#include "meta_stream64.hpp"
#include "meta_loop64.hpp"
#include "meta_iostream.hpp"
#include "meta_ios.hpp"

#include <type_traits>

using namespace meta_core64;
using namespace meta_loop64;
using namespace meta_iostream;
using namespace meta_stream64;

// ---- ISA encoding -----------------------------------------------------------

static_assert(isa::valid(ops::ldiw_prefix(0, 0x1234, true)));
static_assert(isa::valid(ops::ldiw_prefix(0, 0x1234, false)));
static_assert(isa::is_ldiw(ops::ldiw_prefix(0, 0, false)));
static_assert(!isa::is_movsb(ops::ldiw_prefix(0, 0, false)));
static_assert(isa::ldiw_imm_low(ops::ldiw_prefix(0, 0x1234, false)) == 0x34);
static_assert(isa::is_movsb(ops::movsb(0, false)));
static_assert(isa::is_movsb(ops::movsb_batch(0, true)));
static_assert(isa::valid(ops::movsb(0, false)));
static_assert(isa::valid(ops::movsb_batch(0, true)));
static_assert(!isa::valid(isa::ext(isa::x_movsb) | (u16{1} << 8)));
static_assert(!isa::valid(isa::ext(isa::x_movsb_batch) | (u16{1} << 8)));
static_assert(isa::is_ack(isa::ack(0, isa::reason_ok, false, false, true)));
static_assert(isa::ack_payload(isa::ack(0, isa::reason_ok, false, false, true)));
static_assert(!isa::ack_payload(isa::ack(0, isa::reason_ok, false, false)));

static_assert(isa::ldiw_payload_valid(0));
static_assert(isa::ldiw_payload_valid(0x01FF));
static_assert(isa::ldiw_payload_valid(0x0400));
static_assert(!isa::ldiw_payload_valid(0x0800));
static_assert(isa::ldiw_payload_reg(0x0600) == 3);
static_assert(isa::ldiw_payload_imm_high(0x01FF) == 0x01FF);

// MOVSB register roles: r0=src, r1=dst, r2=count low, r3 bit0=direction,
// r3 bit1=count high.
static_assert(xw::movsb_count(0x0002'0A02) == 2);
static_assert(xw::movsb_direction(0x0100'00FF));
static_assert(xw::with_movsb_count(0x0004'0000, 256) == 0x0200'0000);
static_assert(xw::word_v(0xCAFE'BEEF'0000'0000ULL, 3) == 0xCAFE);

// ---- LDIW helpers + MOVSB.BATCH across a segment boundary -------------------

struct copy_load_batch {
  static constexpr u64 memory[2] = {0x1122'3344'5566'7788ULL, 0};

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 value = [] {
    if constexpr (W == 0) {
      if constexpr (!lw::ext_v(L)) {
        return ops::ldiw_prefix(U, 0x0800, true);  // R0: src=0, dst=8
      } else if constexpr (isa::ack_payload(uw::mail_v(U))) {
        if constexpr (lw::fuel_v(L) == 14)
          return ops::ldiw_payload(U, 0, 0x0800);
        else if constexpr (lw::fuel_v(L) == 12)
          return ops::ldiw_payload(U, 1, 0x0004);  // count=4, dir=0
        else
          return ops::yield(U);
      } else if constexpr (lw::fuel_v(L) == 13) {
        return ops::ldiw_prefix(U, 0x0004, true);
      } else if constexpr (lw::fuel_v(L) == 11) {
        return ops::movsb_batch(U, false);
      } else {
        return ops::yield(U);
      }
    } else {
      return ops::yield(U);
    }
  }();
};

using gen3 = index_sequence_istream<3>;
inline constexpr auto copy_memory = initial_window_memory<copy_load_batch>();
static_assert(copy_memory.segment_count == 2);
static_assert(copy_memory.selected == 0);
using copy_state = state<lw::make(gates::defaults, 0, 0, 0, 0), 0,
                         meta_ios::transform<identity_fn>, gen3,
                         copy_load_batch, copy_memory>;
using copy_step = step<copy_state>;
static_assert(copy_step::next::memory.bank.segments[0] ==
              0x1122'3344'5566'7788ULL);
static_assert(copy_step::next::memory.bank.segments[1] ==
              0x0000'0000'5566'7788ULL);
static_assert(copy_step::next::memory.selected == 0);
static_assert(copy_step::next::X == 0x0000'0C04ULL);

// ---- payload marker must pass through stream_cond64 unchanged ---------------

using wrapped_condition = stream_cond64<copy_load_batch>;
inline constexpr auto wrapped_memory =
    initial_window_memory<wrapped_condition>();
using wrapped_state = state<lw::make(gates::defaults, 0, 0, 0, 0), 0,
                            meta_ios::transform<identity_fn>, gen3,
                            wrapped_condition, wrapped_memory>;
using wrapped_step = step<wrapped_state>;
static_assert(wrapped_step::next::memory.bank.segments[1] ==
              0x0000'0000'5566'7788ULL);
static_assert(wrapped_step::next::X == 0x0000'0C04ULL);

using stream_loop = meta_ios::stream_run<
    meta_ios::transform<identity_fn>, index_sequence_istream<1>,
    meta_ios::stream_states_co<copy_load_batch>>;
static_assert(stream_loop::type::memory.bank.segments[1] ==
              0x0000'0000'5566'7788ULL);

// ---- backward overlapping copy (direction bit + pointer ends) ---------------

struct copy_backward {
  static constexpr u64 memory[1] = {0x8877'6655'4433'2211ULL};

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 value = [] {
    if constexpr (W == 0) {
      if constexpr (!lw::ext_v(L)) {
        return ops::ldiw_prefix(U, 0x0403, true);  // R0: src=3, dst=4
      } else if constexpr (isa::ack_payload(uw::mail_v(U))) {
        if constexpr (lw::fuel_v(L) == 14)
          return ops::ldiw_payload(U, 0, 0x0403);
        else if constexpr (lw::fuel_v(L) == 12)
          return ops::ldiw_payload(U, 1, 0x0104);  // count=4, dir=1
        else
          return ops::yield(U);
      } else if constexpr (lw::fuel_v(L) == 13) {
        return ops::ldiw_prefix(U, 0x0104, true);
      } else if constexpr (lw::fuel_v(L) == 11) {
        return ops::movsb_batch(U, false);
      } else {
        return ops::yield(U);
      }
    } else {
      return ops::yield(U);
    }
  }();
};

inline constexpr auto backward_memory =
    initial_window_memory<copy_backward>();
using backward_state = state<lw::make(gates::defaults, 0, 0, 0, 0), 0,
                             meta_ios::transform<identity_fn>, gen3,
                             copy_backward, backward_memory>;
using backward_step = step<backward_state>;
// bytes[0..4] become 0x11,0x11,0x22,0x33,0x44; the rest is not overwritten.
static_assert(backward_step::next::memory.bank.segments[0] ==
              0x8877'6644'3322'1111ULL);
static_assert(backward_step::next::X == 0x0100'00FFULL);

// ---- count high bit: 256-byte self copy -------------------------------------

struct copy_full {
  static constexpr u64 memory[32] = {0xFEDC'BA98'7654'3210ULL};

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 value = [] {
    if constexpr (W == 0) {
      if constexpr (!lw::ext_v(L)) {
        return ops::ldiw_prefix(U, 0x0000, true);  // R0: src=0, dst=0
      } else if constexpr (isa::ack_payload(uw::mail_v(U))) {
        if constexpr (lw::fuel_v(L) == 14)
          return ops::ldiw_payload(U, 0, 0x0000);
        else if constexpr (lw::fuel_v(L) == 12)
          return ops::ldiw_payload(U, 1, 0x0200);  // count=256 (high bit)
        else
          return ops::yield(U);
      } else if constexpr (lw::fuel_v(L) == 13) {
        return ops::ldiw_prefix(U, 0x0200, true);
      } else if constexpr (lw::fuel_v(L) == 11) {
        return ops::movsb_batch(U, false);
      } else {
        return ops::yield(U);
      }
    } else {
      return ops::yield(U);
    }
  }();
};

inline constexpr auto full_memory = initial_window_memory<copy_full>();
static_assert(full_memory.segment_count == 32);
using full_state = state<lw::make(gates::defaults, 0, 0, 0, 0), 0,
                         meta_ios::transform<identity_fn>, gen3,
                         copy_full, full_memory>;
using full_step = step<full_state>;
static_assert(full_step::next::memory.bank.segments[0] ==
              0xFEDC'BA98'7654'3210ULL);
static_assert(full_step::next::memory.bank.segments[31] == 0);
static_assert(full_step::next::X == 0);

// ---- X persistence across windows, rounds and chunks ------------------------

struct persist_steps {
  static constexpr u64 memory[2] = {0x1122'3344'5566'7788ULL, 0};

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 value = [] {
    if constexpr (W == 0 && lw::pos_v(L) == 0) {
      if constexpr (!lw::ext_v(L)) {
        return ops::ldiw_prefix(U, 0x0800, true);
      } else if constexpr (isa::ack_payload(uw::mail_v(U))) {
        if constexpr (lw::fuel_v(L) == 14)
          return ops::ldiw_payload(U, 0, 0x0800);
        else if constexpr (lw::fuel_v(L) == 12)
          return ops::ldiw_payload(U, 1, 0x0004);
        else
          return ops::yield(U);
      } else if constexpr (lw::fuel_v(L) == 13) {
        return ops::ldiw_prefix(U, 0x0004, false);
      } else {
        return ops::yield(U);
      }
    } else if constexpr (W == 0 && lw::pos_v(L) == 1) {
      if constexpr (!lw::ext_v(L)) {
        return ops::movsb(U, false);
      } else {
        return ops::yield(U);
      }
    } else if constexpr (W == 0 && lw::pos_v(L) == 2) {
      if constexpr (!lw::ext_v(L)) {
        return ops::movsb_batch(U, false);
      } else {
        return ops::yield(U);
      }
    } else if constexpr (W == 1 && lw::pos_v(L) == 1) {
      if constexpr (!lw::ext_v(L)) {
        return ops::movsb(U, false);
      } else {
        return ops::yield(U);
      }
    } else {
      return ops::yield(U);
    }
  }();
};

inline constexpr auto persist_memory = initial_window_memory<persist_steps>();
using persist_state = state<lw::make(gates::defaults, 0, 0, 0, 0), 0,
                            meta_ios::transform<identity_fn>, gen3,
                            persist_steps, persist_memory>;
using persist_round0 = step<persist_state>;
// LDIW R0=src0/dst8, R1=count4 -> no copy yet.
static_assert(persist_round0::next::X == 0x0004'0800ULL);
static_assert(persist_round0::next::memory.bank.segments[1] == 0);
using persist_round1 = step<typename persist_round0::next>;
// W0 and W1 each copy one byte; X survives between windows.
static_assert(persist_round1::next::memory.bank.segments[1] == 0x7788ULL);
static_assert(persist_round1::next::X == 0x0002'0A02ULL);
using persist_round2 = step<typename persist_round1::next>;
// W0 batch copies the remaining two bytes; X survives across the round boundary.
static_assert(persist_round2::next::memory.bank.segments[1] ==
              0x0000'0000'5566'7788ULL);
static_assert(persist_round2::next::X == 0x0000'0C04ULL);

using persist_loop = meta_ios::stream_run<
    meta_ios::transform<identity_fn>, index_sequence_istream<3>,
    meta_ios::stream_states_co<persist_steps>>;
static_assert(persist_loop::type::memory.bank.segments[1] ==
              0x0000'0000'5566'7788ULL);

// ---- LDIW without window memory and unused word registers -------------------

struct load_aux_registers {
  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj>
  static constexpr u64 value = [] {
    if constexpr (W == 0) {
      if constexpr (!lw::ext_v(L)) {
        return ops::ldiw_prefix(U, 0xCAFE, true);  // R3
      } else if constexpr (isa::ack_payload(uw::mail_v(U))) {
        if constexpr (lw::fuel_v(L) == 14)
          return ops::ldiw_payload(U, 3, 0xCAFE);
        else if constexpr (lw::fuel_v(L) == 12)
          return ops::ldiw_payload(U, 2, 0xBEEF);
        else
          return ops::yield(U);
      } else if constexpr (lw::fuel_v(L) == 13) {
        return ops::ldiw_prefix(U, 0xBEEF, false);
      } else {
        return ops::yield(U);
      }
    } else {
      return ops::yield(U);
    }
  }();
};

using aux_state = state<lw::make(gates::defaults, 0, 0, 0, 0), 0,
                        meta_ios::transform<identity_fn>, gen3,
                        load_aux_registers>;
static_assert(aux_state::X == 0);
using aux_step = step<aux_state>;
static_assert(aux_step::next::X ==
              0xCAFE'BEEF'0000'0000ULL);

using aux_wrapped_condition = stream_cond64<load_aux_registers>;
using aux_wrapped_state = state<lw::make(gates::defaults, 0, 0, 0, 0), 0,
                                meta_ios::transform<identity_fn>, gen3,
                                aux_wrapped_condition>;
using aux_wrapped_step = step<aux_wrapped_state>;
static_assert(aux_wrapped_step::next::X ==
              0xCAFE'BEEF'0000'0000ULL);

// ---- MOVSB.BATCH with zero count is a no-op --------------------------------

struct batch_zero {
  static constexpr u64 memory[1] = {0x0123'4567'89AB'CDEFULL};

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 value = [] {
    if constexpr (W == 0) {
      if constexpr (!lw::ext_v(L)) {
        return ops::ldiw_prefix(U, 0x0400, true);  // R0: src=0, dst=4
      } else if constexpr (isa::ack_payload(uw::mail_v(U))) {
        if constexpr (lw::fuel_v(L) == 14)
          return ops::ldiw_payload(U, 0, 0x0400);
        else if constexpr (lw::fuel_v(L) == 12)
          return ops::ldiw_payload(U, 1, 0x0000);  // count=0
        else
          return ops::yield(U);
      } else if constexpr (lw::fuel_v(L) == 13) {
        return ops::ldiw_prefix(U, 0x0000, true);
      } else if constexpr (lw::fuel_v(L) == 11) {
        return ops::movsb_batch(U, false);
      } else {
        return ops::yield(U);
      }
    } else {
      return ops::yield(U);
    }
  }();
};

inline constexpr auto zero_memory = initial_window_memory<batch_zero>();
using zero_state = state<lw::make(gates::defaults, 0, 0, 0, 0), 0,
                         meta_ios::transform<identity_fn>, gen3, batch_zero,
                         zero_memory>;
using zero_step = step<zero_state>;
static_assert(zero_step::next::memory.bank.segments[0] ==
              0x0123'4567'89AB'CDEFULL);
static_assert(zero_step::next::X == 0x0400ULL);

// ---- type register / T_* flags survive LDIW ---------------------------------

struct preserve_type_flags {
  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj>
  using operand = int;

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj>
  static constexpr u64 value = [] {
    if constexpr (W == 0) {
      if constexpr (!lw::ext_v(L)) {
        return ops::uplcmpt(U, true);
      } else if constexpr (isa::ack_payload(uw::mail_v(U))) {
        static_assert(lw::t_ready_v(L),
                      "LDIW must preserve the type register flags");
        return ops::ldiw_payload(U, 2, 0x1234);
      } else if constexpr (lw::fuel_v(L) == 14) {
        return ops::ldiw_prefix(U, 0x1234, false);
      } else {
        return ops::yield(U);
      }
    } else {
      return ops::yield(U);
    }
  }();
};

using type_state = state<lw::make(gates::defaults, 0, 0, 0, 0), 0,
                         meta_ios::transform<identity_fn>, gen3,
                         preserve_type_flags>;
using type_step = step<type_state>;
static_assert(type_step::next::X == (u64{0x1234} << 32));

// ---- X survives the POP_GEN switch to a single-slot state -------------------

struct pop_then_step {
  static constexpr u64 memory[2] = {0x1122'3344'5566'7788ULL, 0};

  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj, u64 Memory>
  static constexpr u64 value = [] {
    if constexpr (W == 0 && lw::pos_v(L) == 0) {
      if constexpr (!lw::ext_v(L)) {
        return ops::ldiw_prefix(U, 0x0800, true);
      } else if constexpr (isa::ack_payload(uw::mail_v(U))) {
        if constexpr (lw::fuel_v(L) == 14)
          return ops::ldiw_payload(U, 0, 0x0800);
        else if constexpr (lw::fuel_v(L) == 12)
          return ops::ldiw_payload(U, 1, 0x0004);
        else
          return ops::yield(U);
      } else if constexpr (lw::fuel_v(L) == 13) {
        return ops::ldiw_prefix(U, 0x0004, false);
      } else {
        return ops::yield(U);
      }
    } else if constexpr (W == 1 && lw::pos_v(L) == 0) {
      if constexpr (!lw::ext_v(L)) {
        return ops::pop_gen(U);
      } else {
        return ops::yield(U);
      }
    } else if constexpr (W == 2 && lw::pos_v(L) == 1) {
      if constexpr (!lw::ext_v(L)) {
        return ops::movsb(U, false);
      } else {
        return ops::yield(U);
      }
    } else {
      return ops::yield(U);
    }
  }();
};

inline constexpr auto pop_memory = initial_window_memory<pop_then_step>();
using pop_state = state<lw::make(gates::defaults, 0, 0, 0, 0), 0,
                        meta_ios::transform<identity_fn>, gen3,
                        pop_then_step, pop_memory>;
using pop_round0 = step<pop_state>;
static_assert(pop_round0::next::X == 0x0004'0800ULL);

int main() {}
