// A small condition demo: pause the receiver for the first N rounds.
//
// It shows the current UFCO shape end to end:
//   - the condition only sees its own 32 user bits (no looper word),
//   - it emits a *program* (here one GATES instruction) per window,
//   - it counts rounds in its own bits (no POS query needed),
//   - the receiver is held by clearing REC in the pre_rec window.

#include "meta_looper_step.hpp"
#include "meta_iostream.hpp"

using namespace meta_isa32;
using namespace meta_looper;
using namespace meta_iostream;
using exp_utilities::exp_list;

template <unsigned N>
struct pause_receiver {
  template <class Flags, class W, class Obj>
  struct apply {
    static constexpr u8 Wv = W::value;
    static constexpr u32 u = static_cast<u32>(Flags::value);
    // Round counter in user bits 8..15: bumped once per round at window 0.
    static constexpr u32 round = (u >> 8) & 0xFFu;
    static constexpr u32 next_u = (Wv == 0) ? (u + 0x100u) : u;

    // pre_rec: the FIRST N rounds do not receive (REC cleared).
    static constexpr bool paused = (Wv == 2) && (round <= N);
    static constexpr u8 g =
        paused ? static_cast<u8>(gates::defaults & ~gates::rec)
               : gates::defaults;

    using program = exp_list<instr<make_gates(g)>>;

    static constexpr u64 value = next_u;  // commit the bumped counter
  };
};

using gen3 = index_sequence_istream<3>;
using cond = meta_objects::meta_states_object<u64{0}, pause_receiver<2>>;
using S = state<meta_ufco::control_o, cond, meta_ostream<>::meta_set<exp_list<>>, gen3>;

using st0 = step<S>;
static_assert((st0::g2 & gates::rec) == 0);   // round 0: receiver paused
static_assert(st0::cont);

using st1 = step<typename st0::next>;
static_assert((st1::g2 & gates::rec) == 0);   // round 1: still paused
static_assert(st1::cont);

using st2 = step<typename st1::next>;
static_assert((st2::g2 & gates::rec) != 0);   // round 2: receiver resumes
static_assert(st2::cont);

int main() { return 0; }
