#include "meta_looper_step.hpp"
#include "meta_iostream.hpp"

using namespace meta_isa32;
using namespace meta_looper;
using namespace meta_iostream;
using exp_utilities::exp_list;

// One window, TWO instructions: set gates, then arm both timers. The program's
// length is the number of instructions; nothing counts retries.
struct multi_fn {
  template <class Flags, class W, class Obj>
  struct apply {
    static constexpr u64 value = Flags::value & 0xFFFF'FFFFull;
    using program = exp_list<instr<make_gates(gates::defaults)>,
                             instr<make_arm2(1, 7, 6, 9)>>;

  };
};

using cond = meta_objects::meta_states_object<u64{0}, multi_fn>;
using S = state<meta_ufco::control_o, cond, meta_ostream<>::meta_set<exp_list<>>, index_sequence_istream<2>>;
using st = step<S>;

// Both timers were armed by the second instruction of the same window.
static_assert(lw::ts_count(lw::timer0_v(st::e0::state)) == 7);
static_assert(lw::ts_target(lw::timer0_v(st::e0::state)) == 1);
static_assert(lw::ts_count(lw::timer1_v(st::e0::state)) == 9);
static_assert(lw::ts_target(lw::timer1_v(st::e0::state)) == 6);

// The arming window suppressed both target gates at once.
static_assert((lw::gates_v(st::e0::state) & (u8{1} << 1)) == 0);
static_assert((lw::gates_v(st::e0::state) & (u8{1} << 6)) == 0);

// The round still continues and settles normally.
static_assert(st::cont);
static_assert(lw::pos_v(st::L) == 1);

int main() { return 0; }
