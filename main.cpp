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

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <type_traits>
#include <typeinfo>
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
  static constexpr std::size_t offset_shift = 16;
  static constexpr std::size_t reject_bits_shift = 24;
  static constexpr std::size_t reference_mark_shft = 40;
  static constexpr u64 reference_mark_mask = u64{1} << reference_mark_shft;
  static constexpr u64 clear_reject_mask = ~(u64{0xff} << reject_bits_shift);
  template<auto W, auto L, auto U, meta_objects::meta_object_t obj>
  static constexpr meta_core64::u64 value = []{
    if constexpr (W == 0){
      // a new round: forget the last round's mark and offset
      return U & ~((u64{1} << reference_mark_shft) | (u64{0xff} << offset_shift));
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
      constexpr u8 read_bits = static_cast<u8>((U >> reject_bits_shift) & 0xff);
      static_assert(meta_core64::lw::pos_v(L) < 8);
      constexpr bool observe = (U & reference_mark_mask) == 0;
      constexpr u8 reject_judge = observe << meta_core64::lw::pos_v(L);
      constexpr u8 reject_bits = static_cast<u8>(read_bits | reject_judge);
      return meta_stream64::ops::with_obs(
          (U & clear_reject_mask) | (u64{offset} << offset_shift) |
              (u64{reject_bits} << reject_bits_shift),
          observe);
    }
    return U;
  }();
};

#include<iostream>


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

}