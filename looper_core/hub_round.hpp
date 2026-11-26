#pragma once

// ============================================================================
// hub_round: the looper's own per-round mutations.
//
// The old step rebuilt the whole control word at the round tail
// (with_pos(with_stage(with_gates(tick(L), ...)))). That is exactly the
// "rebuild" pattern that was rejected. Here the register file is *mutated* in
// place: POS += 1, each timer ticks, one-shot control bits are cleared, and the
// window index returns to 0. No word is reconstructed from scratch.
// ============================================================================

#include "meta_isa32_v2.hpp"

namespace hub {

using namespace meta_isa32;

// One 16-bit timer slot: count = count - (count != 0), target kept.
consteval u16 tick_slot(u16 slot) noexcept {
  const u16 c = static_cast<u16>(slot & 0x1FFFu);
  return static_cast<u16>((u64{c} - u64{c != 0}) | (u64{slot} & 0xE000u));
}

// Round tail: mutate the UFCO register file in place.
consteval u64 round_end(u64 f) noexcept {
  // r1 = POS + 1
  f = write_reg(f, reg::r1, static_cast<u16>(read_reg(f, reg::r1) + 1u));
  // r2 / r3 = timers ticked
  f = write_reg(f, reg::r2, tick_slot(read_reg(f, reg::r2)));
  f = write_reg(f, reg::r3, tick_slot(read_reg(f, reg::r3)));
  // r0: clear the one-shot gates and reset the window index to 0
  const u16 r0 = read_reg(f, reg::r0);
  const u16 oneshot = static_cast<u16>(u16{g::finish | g::fwd} |
                                       (u16{ctrl::window_mask} << 8));
  f = write_reg(f, reg::r0, static_cast<u16>(r0 & ~oneshot));
  return f;
}

}  // namespace hub
