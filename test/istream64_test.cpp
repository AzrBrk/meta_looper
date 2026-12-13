// meta_istream is a cursor walk now (payload = is_list<Tys...>, state =
// is_list_iter<I, direction, payload>), the pop_front form is gone. These are the
// behavioural pins the swap must keep: forward/reverse order, empty and single
// element ends, arbitrary type-list inputs, the stage view's index()/left(), and
// meta_transform_istream riding the same walk.
#include "meta_states.hpp"
#include "meta_stream_control.hpp"

#include <type_traits>

using namespace meta_states;
using namespace meta_iostream;
using exp_utilities::exp_list;

// A locally declared list template stands in for the "foreign type-list"
// input shape: AGENTS.md rule 1 keeps std::tuple out of tests too, and this
// proves the payload re-tag is generic rather than exp_list-specific.
template <class...>
struct probe_typelist {};

struct A {};
struct B {};
struct C {};
struct D {};

using js = meta_jostream<exp_list<>>;
using co = meta_ios::stream_states_co<>;

template <class Gen>
using R = run<co, js, Gen>;

// ---- forward: 4 / 1 / 0 elements ----
static_assert(std::is_same_v<typename R<meta_istream_list<A, B, C, D>>::type::to_t,
                             exp_list<A, B, C, D>>);
static_assert(std::is_same_v<typename R<meta_istream_list<A>>::type::to_t,
                             exp_list<A>>);
static_assert(std::is_same_v<typename R<meta_istream_list<>>::type::to_t,
                             exp_list<>>);

// An explicit sentinel still stops before the cursor runs out in either direction.
using stop_at_eol = exp_list<A, exp_utilities::literal_types::end_of_list, B>;
static_assert(std::is_same_v<R<meta_istream<stop_at_eol>>::type::to_t,
                             exp_list<A>>);
static_assert(std::is_same_v<R<meta_istream<stop_at_eol, false>>::type::to_t,
                             exp_list<B>>);

// ---- direction = false walks from the last element ----
static_assert(std::is_same_v<
    typename R<meta_istream<exp_list<A, B, C, D>, false>>::type::to_t,
    exp_list<D, C, B, A>>);

// ---- any type-list shaped input still works (payload is re-tagged) ----
static_assert(std::is_same_v<
    typename R<meta_istream<probe_typelist<A, B>>>::type::to_t,
    exp_list<A, B>>);

// ---- index() / left() through the stage view, both directions ----
consteval bool positions() {
  std::size_t i = 0;
  bool forward_ok = true;
  run<co, meta_iterator, meta_istream_list<A, B, C>>::for_each([&](auto s) {
    forward_ok = forward_ok && (s.index() == i) && (s.left() == 3 - i);
    ++i;
  });
  std::size_t j = 0;
  bool reverse_ok = true;
  run<co, meta_iterator, meta_istream<exp_list<A, B, C>, false>>::for_each(
      [&](auto s) {
        reverse_ok = reverse_ok && (s.index() == j) && (s.left() == 3 - j);
        ++j;
      });
  return forward_ok && reverse_ok && i == 3 && j == 3;
}
static_assert(positions());

// ---- meta_transform_istream applies F to the round's element and still ends ----
struct add_ptr {
  template <class U>
  using apply = U*;
};
static_assert(std::is_same_v<
    typename R<meta_transform_istream<exp_list<A, B>, add_ptr>>::type::to_t,
    exp_list<A*, B*>>);

int main() { return 0; }
