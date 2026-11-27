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
    if constexpr (pos == I) return meta_stream64::ops::stop(w);
    else return w;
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

  std::cout << "break at second(the second round doesn't happen): " << std::endl;

  meta_states::run<stream_states_co<break_at<1>>, 
  meta_aligned_iterator<>, 
  meta_istream_list<int, char, std::string>>
  ::for_each([&R](auto ptr_stream){
      std::cout << ptr_stream.object().get(R.data()) << std::endl;
  });
  

  run<stream_states_co<>, stream_timer<3>>::for_each([](auto s){
    std::cout << s.index() << std::endl;
  });

  struct no_in_type{};
  
  static_assert(exp_utilities::no_exist<get_type<no_in_type>>);
  static_assert(meta_objects::uninitialized_meta_object_t<meta_aligned_iterator<>>);
  static_assert(exp_utilities::no_exist<get_type<meta_aligned_iterator<>>>);
  
  using used_aligned_iterator = run<
    stream_states_co<>, 
    meta_loop::to_timer<meta_aligned_iterator<>, 3>, 
    meta_istream_list<int, meta_core64::u32, meta_core64::u64, char>
    >::type::to;

  using iter = get_type<used_aligned_iterator>;
  static_assert(!exp_utilities::no_exist<iter>);

  constexpr auto value = iter::value;
  

  tsa::destroy_range(R);
  
}