#include "meta_looper_step.hpp"
#include "meta_iostream.hpp"

using namespace meta_isa32;
using namespace meta_looper;
using namespace meta_iostream;
using exp_utilities::exp_list;

// QUERY as a load: ONE program per window, no phase, no re-invocation.
// The QUERY instruction writes the packed POS into the condition's user word;
// the program then continues with the window's GATES.
struct load_pos_fn {
  template <class Flags, class W, class Obj>
  struct apply {
    using program = exp_list<instr<make_query(q_pos)>,
                             instr<make_gates(gates::defaults)>>;
    static constexpr u64 value = Flags::value & 0xFFFF'FFFFull;
  };
};

using cond_q = meta_objects::meta_states_object<u64{0}, load_pos_fn>;
using gen2 = index_sequence_istream<2>;
using S2 = state<meta_ufco::control_o, cond_q, meta_ostream<>::meta_set<exp_list<>>, gen2>;

using st0 = step<S2>;
// The load landed the reply in the condition's user word (POS 0).
static_assert((st0::e0::cond::flags::value & 0xFFFFu) == 0);
static_assert(st0::cont);

using st1 = step<typename st0::next>;
// Next round the load returns POS 1; the program is the same single list.
static_assert((st1::e0::cond::flags::value & 0xFFFFu) == 1);
static_assert(st1::cont);

int main() { return 0; }
