#include "meta_looper_step.hpp"
#include "meta_iostream.hpp"

#include <type_traits>

using namespace meta_isa32;
using namespace meta_looper;
using namespace meta_iostream;
using exp_utilities::exp_list;

// Condition sees ONLY its own user bits; it emits a program (one GATES here).
struct yield_cond {
  template <class Flags, class W, class Obj>
  struct apply {
    static constexpr u64 value = Flags::value & 0xFFFF'FFFFull;
    using program = exp_list<instr<make_gates(gates::defaults)>>;

  };
};
using cond_o = meta_objects::meta_states_object<u64{0}, yield_cond>;
using gen2 = index_sequence_istream<2>;

using S0 = state<meta_ufco::control_o, cond_o, meta_ostream<>::meta_set<exp_list<>>, gen2>;
using st0 = step<S0>;

static_assert(st0::entered);
static_assert(st0::cont);
static_assert(st0::observed);
static_assert(st0::consume);
static_assert(!st0::swap_);

// Gates come from UFCO's high byte after executing the program.
static_assert(lw::gates_v(st0::e0::state) == gates::defaults);

// Generator advanced; receiver received.
static_assert(std::is_same_v<typename st0::gen1, meta_invoke<gen2>>);
static_assert(std::is_same_v<typename st0::next::gen, meta_invoke<gen2>>);

// Accounting: POS incremented once, stage reset, one-shots consumed.
static_assert(lw::pos_v(st0::L) == 1);
static_assert(lw::stage_v(st0::L) == lw::stage_pre_gen);
static_assert((lw::gates_v(st0::L) & gates::finish) == 0);
static_assert((lw::gates_v(st0::L) & gates::fwd) == 0);

// The condition keeps its own user bits; the window committed them.
static_assert((st0::e0::cond::flags::value & 0xFFFF'FFFFull) == 0);

int main() { return 0; }
