#include "meta_core64.hpp"
#include "meta_ios.hpp"
#include "meta_iostream.hpp"
#include "meta_objects.hpp"
#include "meta_states.hpp"
#include "meta_stream.hpp"
#include "meta_stream64.hpp"
#include "meta_stream_control.hpp"
#include "meta_utilities.hpp"

#include <cstddef>
#include <cstdint>
#include <iostream>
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

template<std::size_t I>
struct break_at{
  template<auto W, auto L, auto U, class Obj>
  static constexpr meta_core64::u64 value = []{
    constexpr auto w = meta_stream64::ops::yield(U);
    constexpr auto pos = static_cast<std::size_t>(meta_core64::lw::pos_v(L));
    if constexpr (pos == I) return (w & ~0xffff | 0b0000000100000001);
    else return w;
  }(); 
};

//keep_bits: the bits still on while not at I
//emit_bits: the final bits emits on at I
template <u64 I, u8 keep_bits = meta_core64::gates::defaults & ~meta_core64::gates::obs, u8 emit_bits = meta_core64::gates::defaults>
struct exactly_at_keep_emit {
  static constexpr meta_core64::u16 gates_instruct = 0b0000000000000001; //shape of f_gates family instruction
  static constexpr meta_core64::u16 keep_gates_instruct = gates_instruct | (keep_bits << 3);
  static constexpr meta_core64::u16 emit_gates_instruct = gates_instruct | (emit_bits << 3);
  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj>
  static constexpr u64 value = [] {
    u64 w = U & ~0xffff; //clear instruction area;
    const meta_core64::u32 pos = meta_core64::lw::pos_v(L);
    if constexpr (pos == I){
      return w | emit_gates_instruct | (u64{1} << 41);
    }
    else if constexpr (pos == (I + 1) && W == 0){
      return meta_stream64::ops::stop(w) | (u64{1} << 42);
    }
    else return w | keep_gates_instruct | (u64{1} << 40);
  }();
};

int main() {
  std::byte data[f_size];
  range_t R{data};
  tsa::initialize(R, 1, 'k', std::string("hello"));

  for(auto i : R){
    std::cout << i << std::endl;
  }

  for(auto riter = R.rbegin(); riter != R.rend(); ++riter){
    std::cout << *riter << std::endl;
  }

  std::cout << "ignore first element: " << std::endl; 

  meta_states::run<stream_states_co<ignore_for<0, 1u, meta_core64::gates::obs>>, 
    meta_aligned_iterator<>, 
    meta_istream_list<int, char, std::string>>
    ::for_each([&R](auto ptr_stream){
      std::cout << ptr_stream.object().get(R.data()) << std::endl;
    });
  
  std::cout << "ignore first two elements: " << std::endl;
  meta_states::run<stream_states_co<ignore_for<0, 2u, meta_core64::gates::obs>>, 
  meta_aligned_iterator<>, 
  meta_istream_list<int, char, std::string>>
  ::for_each([&R](auto ptr_stream){
      std::cout << ptr_stream.object().get(R.data()) << std::endl;
  });

  std::cout << "ignore second elements: " << std::endl;
  meta_states::run<stream_states_co<ignore_for<1, 1u, meta_core64::gates::obs>>, 
  meta_aligned_iterator<>,                   //receiver
  meta_istream_list<int, char, std::string>  /*generator*/>
  ::for_each([&R](auto ptr_stream){
      std::cout << ptr_stream.object().get(R.data()) << std::endl;
  });

  std::cout << "select the I arguments, without tuple:" << std::endl;
  //with bit finish to optimize window communications, since they're not needed here
  constexpr auto i = run<
    stream_states_co<exactly_at_keep_emit<2, 
                        meta_core64::gates::finish | meta_core64::gates::cont | meta_core64::gates::consume, 
                        meta_core64::gates::defaults | meta_core64::gates::finish>
                    >,
    stream_timer<4>
  >::for_each_forward([](auto args_stream, auto && arg)->decltype(auto){
    return decltype(args_stream)::states::U;
  }, 1, std::string("hello world"), 3, 'k');
  std::cout << i << std::endl;
  for(unsigned int k = 0; k < 8; ++k){
    std::cout << std::bitset<8>((i >>( 8 * k)) & 0xff) << std::endl;
  }


  tsa::destroy_range(R);
  
}