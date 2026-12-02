#include "hub_co.hpp"

using namespace meta_isa32;
using namespace hub;

struct keep {
  template <class F, class...>
  struct apply {
    static constexpr u64 value = F::value;
  };
};

// UFCO: r0 = 0x1111, r1 = 5 ; stream_cond: r1 = 42 ; user_cond: r0 = 7
using ufco_t = meta_objects::meta_states_object<(u64{5} << 16) | 0x1111u, keep>;
using stream_t = meta_objects::meta_states_object<u64{42} << 16, keep>;
using user_t = meta_objects::meta_states_object<u64{7}, keep>;
using ps = ports<ufco_t, stream_t, user_t>;

// stream_cond.r1 -> UFCO.r2
constexpr u64 cmd =
    h_cmd(port::ufco, port::stream, op::copy, 1, 2, 0);
static_assert(h_src(cmd) == port::stream);
static_assert(h_dst(cmd) == port::ufco);
static_assert(h_op(cmd) == op::copy);
static_assert(h_from(cmd) == 1);
static_assert(h_dest(cmd) == 2);
static_assert(h_pc(cmd) == 0);

using t = transfer<cmd, ps>;
static_assert(read_reg(t::new_p0::flags::value, reg::r2) == 42);   // moved
static_assert(read_reg(t::new_p0::flags::value, reg::r0) == 0x1111);  // untouched
static_assert(read_reg(t::new_p1::flags::value, reg::r1) == 42);   // source untouched
static_assert(read_reg(t::new_p2::flags::value, reg::r0) == 7);    // user port untouched

// Same-port copy: UFCO.r1 -> UFCO.r3
constexpr u64 cmd2 = h_cmd(port::ufco, port::ufco, op::copy, 1, 3, 0);
using t2 = transfer<cmd2, ps>;
static_assert(read_reg(t2::new_p0::flags::value, reg::r3) == 5);
static_assert(read_reg(t2::new_p0::flags::value, reg::r1) == 5);

int main() { return 0; }
