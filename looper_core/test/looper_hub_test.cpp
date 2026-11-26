#include "looper_hub.hpp"

using namespace meta_isa32;
using namespace looper;
using namespace looper_step_impl;

struct keep_all {
  template <class F, class...>
  struct apply {
    static constexpr u64 value = F::value;
  };
};

// UFCO's own fn: "mov <src_reg>, payload" addressed to port 0.
struct ufco_fn {
  template <class F, class Instr, class Payload>
  struct apply {
    static constexpr u32 w = Instr::value;
    static constexpr u64 value = [] {
      u64 f = F::value;
      if constexpr (family_of(w) == fam_mov)
        f = write_reg(f, static_cast<u8>(src_of(w) & 3u), Payload::value);
      return f;
    }();
  };
};

// Cond answers with ONE u64: has/end/instr/state are all inside it.
struct cond_fn {
  template <class F, class Sub, class Obj>
  struct apply {
    static constexpr u32 n = read_reg(F::value, reg::r0);
    static constexpr u32 instr = encode(fam_mov, 0, reg::r2, false, 40 + n);
    static constexpr bool has = true;
    static constexpr bool end = (n >= 1);
    static constexpr u64 value = emit_make(
        has, end, instr, static_cast<u32>(write_reg(F::value, reg::r0, n + 1)));
  };
};

struct sub_fn {
  template <class F, class...>
  struct apply {
    static constexpr u64 value = F::value;
  };
};

using ufco_t = meta_objects::meta_states_object<u64{0}, ufco_fn>;
using cond_t = meta_objects::meta_states_object<(u64{7} << 16), cond_fn>;
using sub_t = meta_objects::meta_states_object<u64{0}, sub_fn>;
using obj_t = meta_objects::meta_object<int, keep_all>;
using step_t = looper_step<ufco_t, cond_t, sub_t, obj_t, obj_t>;

// Collect: cond is called with (sub, obj); it yields 2 instructions.
using cl = collect<cond_t, sub_t, obj_t>;

using image = make_image<h_make(0, 0, hop::undefined, 0, false, 0, 0, 0, 2),
                         typename cl::list>;
static_assert(image::count == 2);
static_assert(instr_at<0, image::value>() == encode(fam_mov, 0, reg::r2, false, 40));
static_assert(instr_at<1, image::value>() == encode(fam_mov, 0, reg::r2, false, 41));

using ch = meta_objects::meta_states_object<image::value, hub_fn>;
static_assert(meta_objects::meta_states_object_t<ch>);
using h = step_t::hub<ch, ufco_t, cond_t, sub_t, obj_t>;

static_assert(read_reg(h::ufco::flags::value, reg::r2) == 41);
static_assert(read_reg(h::cond::flags::value, reg::r1) == 7);  // cond untouched by execution
static_assert(h_pc(h::hub_co_t::flags::value.read(0)) == 2);

int main() { return 0; }
