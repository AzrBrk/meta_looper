#include "meta_ios.hpp"

#ifndef BENCH_DELAY
#define BENCH_DELAY 0
#endif

namespace {
using namespace meta_core64;
using namespace meta_states;

template <std::size_t I>
using element = std::integral_constant<std::size_t, I>;

// Generate this list outside the compiler so list construction is not timed.
using input = exp_utilities::exp_list<
#include "istream_compile_input.inc"
    >;
constexpr auto length = exp_utilities::exp_size<input>;
static_assert(length > 1);
static_assert(BENCH_DELAY >= 0 && BENCH_DELAY <= 2);

#if BENCH_DELAY == 0
struct condition : meta_stream64::unchanged {};
#elif BENCH_DELAY == 1
using condition = meta_stream64::unchanged;
#else
struct condition {
  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj>
  static constexpr u64 value = [] {
    // Leave initialization and the terminal EOL probe on the normal path.
    if constexpr (W == pre_gen_exec && lw::pos_v(L) > 0 &&
                  lw::pos_v(L) < length) {
      return meta_stream64::ops::delay_gates(
          U, post_gen_exec, gates::defaults, true, false);
    } else {
      return meta_stream64::ops::yield(U);
    }
  }();
};
#endif

using loop = run<meta_ios::stream_states_co<condition>,
                 meta_ios::transform<identity_fn>, meta_iostream::meta_istream<input>>;
static_assert(loop::type::to_t::value == length - 1);
static_assert(loop::type{}.index() == length);

#ifdef BENCH_VERIFY
consteval bool visits_each_element() {
  std::size_t next = 0;
  bool in_order = true;
  loop::for_each_void([&](auto stream) {
    in_order &= stream.index() == next &&
                decltype(stream)::to_t::value == next;
    ++next;
  });
  return in_order && next == length;
}
static_assert(visits_each_element());
#endif
}  // namespace
