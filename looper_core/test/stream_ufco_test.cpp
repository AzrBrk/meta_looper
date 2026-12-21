#include "meta_stream_ufco.hpp"
#include "meta_iostream.hpp"

#include <type_traits>

using namespace meta_isa32;
using namespace meta_looper;
using namespace meta_iostream;
using exp_utilities::exp_list;

using gen2 = index_sequence_istream<2>;

// The condition is a plain MSO: its flags are the USER word, its Fn is the
// stream wrapper. No looper word anywhere in the condition.
using cond = meta_objects::meta_states_object<
    meta_stream_ufco::seed_word<gen2, meta_ostream<>::meta_set<exp_list<>>>(),
    meta_stream_ufco::stream_cond<>>;

using S = state<meta_ufco::control_o, cond, meta_ostream<>::meta_set<exp_list<>>, gen2>;

using st0 = step<S>;
// Round 0: the "started" bit was clear -> generator held (the old delay).
static_assert(std::is_same_v<typename st0::gen1, gen2>);
static_assert(st0::entered);
static_assert(st0::cont);

using st1 = step<typename st0::next>;
// Round 1: the bit is set -> the generator advances.
static_assert(!std::is_same_v<typename st1::gen1, gen2>);
static_assert(st1::cont);

using st2 = step<typename st1::next>;
// gen2 advances twice (rounds 1 and 2): eol then arrives in round 2's post_gen,
// and the wrapper drops CONT without any looper-word access from the condition.
static_assert(!st2::cont);

int main() { return 0; }
