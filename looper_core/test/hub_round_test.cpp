#include "hub_round.hpp"

using namespace meta_isa32;

// pos = 5, timer0 count = 3, timer1 count = 0, gates = FINISH|OBS, window = 2
constexpr u64 f0 = [] {
  u64 f = 0;
  f = write_reg(f, reg::r1, 5);
  f = write_reg(f, reg::r2, static_cast<u16>((3u & 0x1FFFu) | (5u << 13)));
  f = write_reg(f, reg::r3, 0);
  f = write_reg(f, reg::r0,
                static_cast<u16>(u16{g::finish | g::obs} |
                                 (u16{ctrl::window_mask} << 8)));
  return f;
}();

constexpr u64 f1 = hub::round_end(f0);

static_assert(read_reg(f1, reg::r1) == 6);                    // POS += 1
static_assert((read_reg(f1, reg::r2) & 0x1FFF) == 2);         // tick
static_assert(((read_reg(f1, reg::r2) >> 13) & 7) == 5);      // target kept
static_assert((read_reg(f1, reg::r3) & 0x1FFF) == 0);         // saturates
static_assert(gates_of(f1) == g::obs);                        // FINISH one-shot
static_assert(ctrl_of(f1) == 0);                              // window reset

// Different registers are untouched by the tail.
static_assert(read_reg(f1, reg::r3) == 0);

int main() { return 0; }
