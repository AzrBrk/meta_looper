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
        constexpr auto gates = (L >> meta_core64::lw::gates_shift) & 0xff;
        constexpr auto turn_off_obs_rec = gates & ~(meta_core64::gates::obs | meta_core64::gates::rec);
        //at W2 turn off receiver, do not communicate, by turning off the receiver, it will not calculate the offset of reference type, which is ill-legel in cpp
        //delay instruction gates triggered in W1, works at W2.,obs off, the lambda is not invoked where there is reference type.
        constexpr meta_core64::u16 delay_instruction_at_w2 = 0b10101 | (turn_off_obs_rec << 5);

        return (U | (u64{1} << reference_mark_shft)) & ~0xffff | delay_instruction_at_w2;
      }
    }
    if constexpr (W == 3){//after receiver executed(/or not executed)
      constexpr u8 offset = static_cast<u8>(exp_utilities::value_of<get_type<obj>>);//the receiver meta_aligned_iterator receive a type from generator
                                                                                    //and calculate the offset in alignment, offered by its::value
      constexpr u8 read_bits = static_cast<u8>((U >> reject_bits_shift) & 0xff);
      static_assert(meta_core64::lw::pos_v(L) < 8);
      constexpr bool has_reference_mark = (U & reference_mark_mask) == 0;
      constexpr u8 reject_judge = has_reference_mark << meta_core64::lw::pos_v(L);
      constexpr u8 reject_bits = static_cast<u8>(read_bits | reject_judge);
      return meta_stream64::ops::yield(( U & clear_reject_mask) | (u64{ offset} << offset_shift) | (u64{ reject_bits} << reject_bits_shift));
    }
    return U;
  }();
};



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

  
}