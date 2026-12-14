#include "meta_core64.hpp"
#include "meta_ios.hpp"
#include "meta_iostream.hpp"
#include "meta_objects.hpp"
#include "meta_states.hpp"
#include "meta_states_looper.hpp"
#include "meta_stream.hpp"
#include "meta_stream64.hpp"
#include "meta_stream_control.hpp"
#include "meta_utilities.hpp"

#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <ios>
#include <iostream>
#include <memory>
#include <string>
#include <type_traits>
#include <typeinfo>
#include <utility>
#include <bitset>

using namespace meta_ios;
using namespace meta_states;
using namespace meta_iostream;

#include "type_safe_aligned_iterator.hpp"

namespace tsa = type_safe_aligned;

constexpr std::size_t f_size = tsa::field_size<0, int, char, std::string>();
using range_t = tsa::type_safe_aligned_range<0, int, char, std::string>;

struct CMP_S{
  int a;
  char c;
  std::string s;
};

static_assert(f_size == sizeof(CMP_S));


struct ignore_reference{
  static constexpr u64 offset_mask = meta_stream64::balloc<u8>(0);
  static constexpr u64 reject_mask = meta_stream64::balloc<u8>(offset_mask);
  static constexpr u64 reference_mark_mask =
      meta_stream64::balloc<bool>(offset_mask | reject_mask);
  static constexpr std::size_t offset_shift = std::countr_zero(offset_mask);
  static constexpr std::size_t reject_bits_shift = std::countr_zero(reject_mask);
  template<auto W, auto L, auto U, meta_objects::meta_object_t obj>
  static constexpr meta_core64::u64 value = []{
    if constexpr (W == 0){
      // a new round: forget the last round's mark and offset
      return U & ~(reference_mark_mask | offset_mask);
    }
    if constexpr (W == 1) // after generator execution
    {
      if constexpr(std::is_reference_v<meta_loop::meta_produce_t<obj>>){//at W1 obj = executed generator, if generator is to output a reference type
        constexpr auto gates = static_cast<u8>(meta_core64::lw::gates_v(L) &
                                               ~meta_core64::gates::rec);
        // Skip the receive so the layout never computes an offset for a reference.
        return meta_stream64::ops::delay_gates(U | reference_mark_mask, 2, gates,
                                               false, false);
      }
    }
    if constexpr (W == 3){//after receiver executed(/or not executed)
      constexpr u8 offset = static_cast<u8>(exp_utilities::value_of<get_type<obj>>);//the receiver meta_aligned_iterator receive a type from generator
                                                                                    //and calculate the offset in alignment, offered by its::value
      constexpr u8 read_bits = static_cast<u8>((U & reject_mask) >> reject_bits_shift);
      static_assert(meta_core64::lw::pos_v(L) < 8);
      constexpr bool observe = (U & reference_mark_mask) == 0;
      constexpr u8 reject_judge = observe << meta_core64::lw::pos_v(L);
      constexpr u8 reject_bits = static_cast<u8>(read_bits | reject_judge);
      return meta_stream64::ops::with_obs(
          (U & ~(reject_mask | offset_mask)) |
              ((u64{offset} << offset_shift) & offset_mask) |
              ((u64{reject_bits} << reject_bits_shift) & reject_mask),
          observe);
    }
    return U;
  }();
};

using exp_utilities::exp_function_info;

// Match function parameters in order, scanning candidate arguments from left to right.
// The condition records matching indices; the for_each callback selects the
// actual arguments and invokes the function.
template<class Fn>
struct choose_function_argument{
  using argument_list = typename exp_function_info<Fn>::argument_types;
  static constexpr std::size_t argument_count = exp_utilities::exp_size<argument_list>;
  // USER fields allocated by balloc: the next parameter index, this round's
  // match mark, and the invoked mark. Bits 48..55 belong to stream_states_co
  // and are excluded.
  static constexpr u64 argument_type_index_mask = meta_stream64::balloc<u8>(0);
  static constexpr u64 match_mask =
      meta_stream64::balloc<bool>(argument_type_index_mask);
  static constexpr u64 invoked_mask =
      meta_stream64::balloc<bool>(argument_type_index_mask | match_mask);
  static constexpr std::size_t argument_type_index =
      std::countr_zero(argument_type_index_mask);
  static_assert(argument_count <= 0xff, "too many function parameters for the USER index");
  template<auto W, auto L, auto U, meta_objects::meta_object_t obj>
  static constexpr u64 value = []{
    constexpr u8 looper_bits = meta_core64::gates::defaults & ~meta_core64::gates::obs;
    constexpr std::size_t type_index =
        (U & argument_type_index_mask) >> argument_type_index;
    if constexpr (W == 0) {
      if constexpr ((U & invoked_mask) != 0) {
        return meta_stream64::ops::stop(U);
      }
      // Window 0: clear the previous round's match; do not observe yet.
      return meta_stream64::ops::gates(U & ~match_mask, looper_bits);
    }
    if constexpr (W == 1 && type_index < argument_count && (U & match_mask) == 0) {
      // Window 1: compare the generated candidate type after removing cv/ref,
      // without conversions. The handshake may revisit this window, so the
      // match mark prevents incrementing the parameter index more than once.
      using current_requesting_type = exp_utilities::exp_select<type_index, argument_list>;
      if constexpr (std::is_same_v<std::remove_cvref_t<current_requesting_type>,
                                   meta_loop::meta_produce_t<obj>>) {
        return meta_stream64::ops::gates(
            (U & ~argument_type_index_mask) | match_mask |
                ((u64{type_index + 1} << argument_type_index) &
                 argument_type_index_mask),
            looper_bits);
      }
    }
    if constexpr (W == 2 && (meta_core64::lw::pos_v(L) == 0)) {
      // Window 2: keep the receiver's initial index 0 aligned with the first candidate.
      return meta_stream64::ops::set_gates(U, 0, meta_core64::gates::rec);
    }
    if constexpr (W == 3 && (U & match_mask)) {
      // Window 3: submit the receiver's index. G_FORWARD accumulates indices
      // across rounds; OBS runs the callback only after the final match.
      constexpr u8 observe = type_index == argument_count ? meta_core64::gates::obs : 0;
      constexpr bool observed = observe != 0;
      return meta_stream64::ops::gates(
          (U & ~invoked_mask) | (observed ? invoked_mask : u64{0}),
          looper_bits | meta_core64::gates::fwd | observe);
    }
    return meta_stream64::ops::gates(U, looper_bits);
  }();
};


void count_char_f(std::size_t t, char c) {
  for (std::size_t i = 0; i < t; ++i){
    std::cout << c;
  }
  std::cout << std::endl;
}

constexpr decltype(auto) auto_choose_argument_for(auto && f, auto && ...args) {
  using chooser = choose_function_argument<std::decay_t<decltype(f)>>;
  if constexpr (chooser::argument_count == 0) {
    // A function with no parameters needs no candidate scan.
    return std::invoke(std::forward<decltype(f)>(f));
  } else if constexpr (sizeof...(args) == 0) {
    static_assert(sizeof...(args) != 0, "auto_choose_argument_for: unable to match all parameters");
  } else {
    // The generator supplies candidate types; the receiver tracks their indices.
    using stream = stream_run<index_sequence_istream<sizeof...(args)>,
                              meta_istream_list<std::remove_cvref_t<decltype(args)>...>,
                              stream_states_co<chooser>>;
    // Check the final state before instantiating the call; report missing matches.
    constexpr u64 final_user = stream::type::states::U;
    constexpr auto matched = (final_user & chooser::argument_type_index_mask) >>
                             chooser::argument_type_index;
    if constexpr (matched == chooser::argument_count) {
      return stream::for_each(
          [&f, &args...](auto, auto... f_args_index) -> decltype(auto) {
            // G_FORWARD supplies the accumulated indices. args_at selects from
            // the original arguments with their value categories intact, while
            // decltype(auto) preserves reference return values.
            return std::invoke(
                std::forward<decltype(f)>(f),
                args_at<decltype(f_args_index)::value>(std::forward<decltype(args)>(args)...)...);
          });
    } else {
      static_assert(matched == chooser::argument_count,
                    "auto_choose_argument_for: unable to match all parameters");
    }
  }
}




// Demonstrate ordered matching of repeated types, reference and void returns,
// and a function with no parameters.
static_assert([] {
  auto fn = [](int a, int b, char c) { return a * 100 + b * 10 + c - 'a'; };
  return auto_choose_argument_for(fn, 1.0, 3, 4, 2.0, 'd', 9) == 343;
}());

static_assert([] {
  int value = 7;
  int calls = 0;
  auto get = [](int& x) -> int& { return x; };
  auto set = [&](int& x, char) { x = 42; ++calls; };
  auto empty = [] { return 73; };
  int& selected = auto_choose_argument_for(get, 1.0, value);
  auto_choose_argument_for(set, value, 'x');
  return &selected == &value && value == 42 && calls == 1 &&
         auto_choose_argument_for(empty, 1, 'a') == 73;
}());
#include<iostream>
template<meta_objects::meta_object_t obj, class ...Args>
void add_argument(obj o, Args&& ...args){
  if constexpr (exp_utilities::eol<meta_loop::meta_produce_t<obj>>) {
    ((std::cout << exp_utilities::value_of<Args> << ' '), ...);
  } else {
    return add_argument(meta_invoke<obj>{}, std::forward<Args>(args)..., meta_loop::meta_produce_t<obj>{});
  }
}

int main() {

  int a = 10;
  int & ra = a;

  std::string s = "reference";
  std::string& rs = s;

  alignas(std::max_align_t) std::byte buffer[100];

  auto mask = meta_states::run<
  stream_states_co<ignore_reference>,                               //meta coroutine abstructed stream scheduler, with ignore_reference logic
  meta_aligned_iterator<>,                                          //receiver
  meta_istream_list<int&, char, std::string&, std::string, double>  //generator
  //when encounter reference types from meta_istream, turn off meta_aligned_iterator
  //obs is off when reference types encounter, no defence code needed in lambda
  >::for_each_forward([&buffer]<class loop_view, class args>(loop_view v, args&& arg){
    constexpr auto U = decltype(v)::states::U;
    std::printf("USER register: %llu\n", U);
    
    std::printf("emplaced at offset: %llu\n", ((U >> ignore_reference::offset_shift) & 0xff));
    v.object().emplace(buffer, arg);
    
    return static_cast<u8>((U >> ignore_reference::reject_bits_shift)&0xff);
  }, ra, 'k', rs, std::string("hello"), 2.33);

  std::printf("constructed mask = %b\n", mask);
  struct S{
    char a;
    std::string s;
    double d;
  };

  S* data = reinterpret_cast<S*>(buffer);
  std::printf("a = %c, s = %s, d = %.2f\n", data->a, data->s.data(), data->d);

  using nested_range = type_safe_aligned::type_safe_aligned_range<0, bool, char, int>;
  using outter_range = type_safe_aligned::type_safe_aligned_range<0, double, nested_range, std::string>;
  alignas(outter_range::alignment) std::byte nested_buffer[outter_range::bytes];
  outter_range outer{nested_buffer};

  std::puts("Entering stream_run (no_generator)");
  std::size_t callbacks = 0;
  stream_run<outter_range::generator>::for_each_forward_void(
      [data = outer.data(), &callbacks](auto ptrs, auto&& arg) {
        auto cursor = ptrs.object();
        cursor.emplace(data, std::forward<decltype(arg)>(arg));
        std::printf("  slot %zu: offset=%zu, alignment=%zu\n",
                    ptrs.index(), cursor.value, cursor.align);
        ++callbacks;
      }, 2.33, true, 'k', 10, std::string("hello"));
  std::printf("stream_run callbacks: %zu\n", callbacks);
  assert(callbacks == 5);

  auto child = outer.get<1>();
  std::printf("constructed: %.2f, %s, %c, %d, %s\n",
              outer.get<0>(), child.get<0>() ? "true" : "false",
              child.get<1>(), child.get<2>(), outer.get<2>().c_str());
  struct range_like{
    double d;
    struct inner{bool b; char c; int i;} in;
    std::string s;
  };
  //must true;
  static_assert(sizeof(range_like) == outter_range::bytes);
  callbacks = 0;
  stream_run<outter_range::generator, ignore_for_co<1, 3, meta_core64::gates::obs>>::for_each_void(
      [data = outer.data(), &callbacks](auto ptrs) {
        auto cursor = ptrs.object();
        std::cout << cursor.get(data) << std::endl;
        ++callbacks;
      });
  assert(callbacks == 2);
  tsa::destroy_range(outer);

  using namespace meta_iostream;

  auto tp = stream_run<
    meta_ostream<>, //receiver (accumulates into exp_list, AGENTS.md rule 1)
    meta_istream_list<int, double, char, long, int*>, //generator
    ignore_for_co<1, 3, meta_core64::gates::rec>>
  ::for_each([](auto stream){
    return stream.object();
  });

  std::cout << typeid(tp).name() << std::endl;

  auto_choose_argument_for(&count_char_f, 10, std::size_t{20}, 20, 'k');

  add_argument(index_sequence_istream<4>{});

}