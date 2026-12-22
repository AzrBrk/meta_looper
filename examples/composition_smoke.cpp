#include "meta_ios.hpp"

#include <array>
#include <type_traits>

namespace composition_tests {
using namespace meta_ios;
using namespace meta_iostream;
using namespace meta_objects;
using exp_utilities::exp_list;

struct twice {
  template<class T>
  using apply = std::integral_constant<std::size_t, T::value * 2>;
};

template<std::size_t Stride>
struct divisible {
  template<class T>
  using apply = std::bool_constant<(T::value % Stride == 0)>;
};

struct sum {
  template<class State, class Input>
  using apply = std::integral_constant<std::size_t, State::value + Input::value>;
};

template<std::size_t Rounds, std::size_t Stride, std::size_t Limit>
constexpr auto reference() {
  struct result {
    std::array<std::size_t, Rounds> values{};
    std::size_t size = 0;
    std::size_t total = 0;
  } out;
  for (std::size_t i = 0; i < Rounds && out.size < Limit; ++i) {
    if (i % Stride == 0) {
      out.values[out.size++] = i * 2;
      out.total += i * 2;
    }
  }
  return out;
}

template<class List, auto Expected>
struct matches;

template<class... Values, auto Expected>
struct matches<exp_list<Values...>, Expected> {
  static constexpr bool value = [] {
    constexpr std::array<std::size_t, sizeof...(Values)> actual{Values::value...};
    if (actual.size() != Expected.size) return false;
    for (std::size_t i = 0; i < actual.size(); ++i) {
      if (actual[i] != Expected.values[i]) return false;
    }
    return true;
  }();
};

template<class Source, std::size_t Rounds, std::size_t Stride, std::size_t Limit>
consteval bool check() {
  using pipeline = typename meta_pipe<Source>
      ::template all_to<filter<divisible<Stride>, transform<identity_fn>>, con<filter_con<true>>>
      ::template all_to<transform<twice>>
      ::template all_to<take<Limit, transform<identity_fn>>, con<take_con<>>>
      ::template run<collect<>>;
  constexpr auto expected = reference<Rounds, Stride, Limit>();
  static_assert(matches<typename pipeline::type::to_t, expected>::value);
  std::size_t calls = 0;
  bool valid = true;
  pipeline::for_each([&]<class Stage>(Stage) {
    constexpr auto actual = exp_utilities::exp_size<typename Stage::to_t>;
    ++calls;
    valid = valid && actual == calls;
  });
  return valid && calls == expected.size;
}

template<std::size_t Rounds>
consteval bool matrix() {
  using source = index_sequence_istream<Rounds>;
  return check<source, Rounds, 1, 100>() &&
         check<source, Rounds, 2, 3>() &&
         check<source, Rounds, 3, 1>() &&
         check<source, Rounds, 100, 0>();
}

static_assert(matrix<0>());
static_assert(matrix<1>());
static_assert(matrix<7>());
static_assert(matrix<65>());
static_assert(check<meta_istream_list<
    std::integral_constant<int, 0>, std::integral_constant<long, 1>,
    std::integral_constant<short, 2>, std::integral_constant<unsigned, 3>>,
    4, 2, 2>());

using folded = meta_pipe<index_sequence_istream<7>>
    ::all_to<filter<divisible<2>, transform<identity_fn>>, con<filter_con<true>>>
    ::all_to<transform<twice>>
    ::run<fold<std::integral_constant<std::size_t, 0>, sum>>;
static_assert(folded::type::to_t::value == reference<7, 2, 7>().total);

using flushed = meta_pipe<index_sequence_istream<5>>
    ::all_to<fold<std::integral_constant<std::size_t, 0>, sum>,
             con<wait_for_end_advance_con<>>>
    ::run<collect<>>;
static_assert(std::is_same_v<flushed::type::to_t,
                            exp_list<std::integral_constant<std::size_t, 10>>>);

struct add_pointer {
  template<class T>
  using apply = T*;
};
using heterogeneous = meta_pipe<meta_istream_list<int, const char, double>>
    ::all_to<transform<add_pointer>>
    ::all_to<take<2, transform<identity_fn>>, con<take_con<>>>
    ::run<collect<>>;
static_assert(std::is_same_v<heterogeneous::type::to_t,
                            exp_list<int*, const char*>>);

using source_take = meta_pipe<index_sequence_istream<10>>
    ::all_to<take<2, transform<identity_fn>>, con<take_con<true>>>
    ::run<collect<>>;
static_assert(std::is_same_v<source_take::type::to_t,
    exp_list<std::integral_constant<std::size_t, 0>,
             std::integral_constant<std::size_t, 1>>>);
static_assert(meta_produce_t<source_take::type::from>::value == 1);

using final_take = meta_pipe<index_sequence_istream<10>>
    ::run<take<2, transform<identity_fn>>, con<take_con<true>>>;
static_assert([] {
  std::size_t calls = 0;
  final_take::for_each([&](auto) { ++calls; });
  return calls == 2;
}());

using infinite_take = meta_pipe<meta_index_istream<0>>
    ::all_to<take<3, collect<exp_list<>>>, con<take_con<true>>>
    ::run<meta_ios::transform<identity_fn>>;
static_assert(exp_utilities::exp_size<infinite_take::type::to_t> == 3);

using sparse_match = meta_pipe<index_sequence_istream<7>>
    ::all_to<filter<divisible<100>, transform<identity_fn>>, con<filter_con<true>>>
    ::all_to<take<3, transform<identity_fn>>, con<take_con<>>>
    ::run<collect<>>;
static_assert(exp_utilities::exp_size<sparse_match::type::to_t> == 1);

struct invalid_predicate {
  template<class T>
  using apply = typename T::invalid_inactive_branch;
};
using empty_filter = meta_pipe<index_sequence_istream<0>>
    ::run<filter<invalid_predicate, transform<identity_fn>>, con<filter_con<true>>>;
static_assert(std::is_same_v<meta_produce_t<empty_filter::type::to>,
                            exp_utilities::literal_types::no_exist_type>);

struct odd {
  template<class T>
  using apply = std::bool_constant<(T::value % 2 != 0)>;
};
using consecutive_filters = meta_pipe<index_sequence_istream<7>>
    ::all_to<filter<odd, transform<identity_fn>>, con<filter_con<true>>>
    ::all_to<transform<twice>>
    ::all_to<filter<divisible<3>, transform<identity_fn>>, con<filter_con<>>>
    ::all_to<take<1, transform<identity_fn>>, con<take_con<>>>
    ::run<collect<>>;
static_assert(std::is_same_v<consecutive_filters::type::to_t,
    exp_list<std::integral_constant<std::size_t, 6>>>);

struct reject {
  template<class>
  using apply = std::false_type;
};
// A meta object that is still not a payload receiver: `meta_states_object`
// requires a meta function, and the receiver concepts reject the resulting MSO
// (it is an MSO, not a payload).
struct invalid_receiver_fn {
  template <class...>
  using apply = std::false_type;
};
using rejecting_filter = filter<reject, meta_object<char, invalid_receiver_fn>>;
using no_matches = meta_pipe<index_sequence_istream<7>>
    ::all_to<rejecting_filter, con<filter_con<true>>>
    ::all_to<filter<invalid_predicate, transform<identity_fn>>, con<filter_con<>>>
    ::run<collect<>>;
static_assert(std::is_same_v<no_matches::type::to_t, exp_list<>>);

template<class Receiver>
concept can_take = requires { typename take<2, Receiver>; };
template<class Receiver>
concept can_filter = requires { typename filter<reject, Receiver>; };
template<template<class...> class Adapter>
concept has_filter_default = requires { typename Adapter<reject>; };
template<template<std::size_t, class...> class Adapter>
concept has_take_default = requires { typename Adapter<2>; };
static_assert(!has_filter_default<filter>);
static_assert(!has_take_default<take>);
// Wrappers consume projected input, unlike an MSO receiver's whole-object call.
static_assert(!can_take<meta_states_object<0, invalid_receiver_fn>>);
static_assert(!can_filter<meta_states_object<0, invalid_receiver_fn>>);
static_assert(!can_take<meta_istream_list<int>>);
static_assert(!can_filter<meta_istream_list<int>>);
static_assert(can_take<meta_ios::transform<identity_fn>> && can_filter<meta_ios::transform<identity_fn>>);
}  // namespace composition_tests

int main() {}
