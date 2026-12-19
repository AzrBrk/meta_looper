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

#include <array>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <ios>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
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
template<class Fn, bool observe_every_round = false>
struct choose_function_argument{
  using argument_list = typename exp_function_info<Fn>::argument_types;
  static constexpr std::size_t argument_count = exp_utilities::exp_size<argument_list>;
  // USER fields allocated by balloc: the next parameter index, this round's
  // match mark, and the invoked mark. MAIL and the low 16 USER bits reserved
  // for round_plan are excluded automatically.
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
    constexpr u8 observe_bits =
        static_cast<u8>(looper_bits |
                        (observe_every_round ? meta_core64::gates::obs : 0));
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
            observe_bits);
      }
    }
    if constexpr (W == 2 && (meta_core64::lw::pos_v(L) == 0)) {
      // Window 2: keep the receiver's initial index 0 aligned with the first candidate.
      return meta_stream64::ops::set_gates(U, 0, meta_core64::gates::rec);
    }
    if constexpr (W == 3 && (U & match_mask)) {
      // Window 3: submit the receiver's index. G_FORWARD accumulates indices
      // across rounds; OBS runs the callback only after the final match unless
      // observe_every_round requests it on every round. invoked_mask is only
      // set once all parameters are matched, so a partial match does not stop
      // the scan early.
      constexpr bool complete = type_index == argument_count;
      constexpr u8 observe =
          (complete || observe_every_round ? meta_core64::gates::obs : 0);
      return meta_stream64::ops::gates(
          (U & ~invoked_mask) | (complete ? invoked_mask : u64{0}),
          looper_bits | meta_core64::gates::fwd | observe);
    } else {
      return meta_stream64::ops::gates(U, observe_bits);
    }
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

//reverse stack frame, at top of stack
using x86_control_t = tsa::type_safe_aligned_range<0, std::uint32_t, std::uint16_t, std::uint16_t>;
using win64_xmm_regs = tsa::type_safe_aligned_range<16, std::byte[10][16]>;
using win64_gprs = tsa::type_safe_aligned_range<16, std::uint64_t[10]>;
using win64_function_stack_top = tsa::type_safe_aligned_range<0, std::uint64_t, std::byte[32][8]>;
//first gpr is used as the first ret_address of swap_context in first frame
using win64_x86_64_fiber_control_stack = tsa::type_safe_aligned_range<16, win64_gprs, win64_xmm_regs, x86_control_t>;
using win64_x86_64_fiber_stack = tsa::type_safe_aligned_range<16, win64_function_stack_top, win64_x86_64_fiber_control_stack>;

template<std::size_t N>
std::optional<win64_x86_64_fiber_stack> format_initial_stack(std::array<std::byte, N>& stack_buffer) {
  constexpr std::size_t fiber_bytes = win64_x86_64_fiber_stack::bytes;
  constexpr std::size_t fiber_align = win64_x86_64_fiber_stack::alignment;

  static_assert(((fiber_bytes) & (fiber_align - 1)) == 0);

  auto align_down = [](std::uintptr_t v, std::size_t a) noexcept {
    return v & ~(static_cast<std::uintptr_t>(a) - 1);
  };

  std::byte* stack_low = stack_buffer.data();
  std::byte* stack_high = stack_low + N;

  const auto top = align_down(reinterpret_cast<std::uintptr_t>(stack_high), fiber_align);
  const auto low = reinterpret_cast<std::uintptr_t>(stack_low);

  if (top < low || top - low < fiber_bytes) {
    std::cout << "no enough space" << std::endl;
    return std::nullopt;
  } else {
    const auto base_addr = align_down(top - fiber_bytes, fiber_align);
    if (base_addr < low) {
      std::cout << "no enough space after align down" << std::endl;
      return std::nullopt;
    } else {
      std::byte* base = reinterpret_cast<std::byte*>(base_addr);

      auto checked = win64_x86_64_fiber_stack::try_view(std::span<std::byte>{base, fiber_bytes});

      if (checked) {
        return checked.value();
      } else {
        return std::nullopt;
      }
    }
  }
}

alignas(16) std::array<std::byte, 64 * 1024> gbuffer{};

void my_entry(void * f) {
  volatile int i;
  
}

// win64_gprs slot map (uint64_t[10]):
//   [0]      ret_address : saved RIP; in the first frame, the entry point
//   [1..8]   rbx, rbp, rdi, rsi, r12, r13, r14, r15
//   [9]      saved rsp   : value restored into RSP; in the first frame it points
//                          at the return-address slot consumed by the entry's ret
inline constexpr std::size_t gpr_ret_address = 0;
inline constexpr std::size_t gpr_rbx = 1;
inline constexpr std::size_t gpr_rbp = 2;
inline constexpr std::size_t gpr_rdi = 3;
inline constexpr std::size_t gpr_rsi = 4;
inline constexpr std::size_t gpr_r12 = 5;
inline constexpr std::size_t gpr_r13 = 6;
inline constexpr std::size_t gpr_r14 = 7;
inline constexpr std::size_t gpr_r15 = 8;
inline constexpr std::size_t gpr_rsp = 9;

struct x86_fp_control_state {
  std::uint32_t mxcsr = 0;
  std::uint16_t x87_control_word = 0;
  std::uint16_t reserved = 0;
};

inline x86_fp_control_state current_fp_control() noexcept {
  x86_fp_control_state control{};
#if defined(__GNUC__) && (defined(__x86_64__) || defined(__i386__))
  __asm__ volatile("stmxcsr %0" : "=m"(control.mxcsr));
  __asm__ volatile("fnstcw %0" : "=m"(control.x87_control_word));
#else
  control.mxcsr = 0x1F80u;
  control.x87_control_word = 0x037Fu;
#endif
  return control;
}

#if defined(__GNUC__) && (defined(__x86_64__) || defined(__i386__))
[[noreturn, gnu::force_align_arg_pointer]]
#else
[[noreturn]]
#endif
void fiber_exit_trampoline() {
  std::puts("fiber entry returned");
  std::abort();
}

// Fill a range pointed at the top of a fiber stack with a Win64 first-frame:
//
//   base +   0  win64_function_stack_top:
//       +0      uint64_t      first slot below entry RSP; carries the entry argument
//       +8      byte[32][8]   entry stack top (base + 8 is 8 mod 16, the Win64 entry phase)
//           [rsp + 0]         return address for the entry function (exit trampoline)
//           [rsp + 8..+40)    32-byte Win64 shadow/home space (zero)
//           rest              zeroed stack-top area
//   base + 272  win64_x86_64_fiber_control_stack:
//       +0      gprs[10]      ret_address/entry, 8 callee-saved GPRs, saved rsp
//       +80     xmm[10][16]   xmm6..xmm15 (zero)
//       +240    x86_control   mxcsr, x87 control word, reserved
//
// A matching restore stub restores the xmm/control/GPR blocks, sets RSP from
// gprs[gpr_rsp], and jumps to gprs[gpr_ret_address] (for a normal saved frame,
// gprs[gpr_ret_address] is its caller return address and gprs[gpr_rsp] already
// accounts for the popped return slot). For the first frame it must also load
// RCX from the first uint64_t slot (base + 0) before jumping to my_entry.
void build_initial_fiber_frame(win64_x86_64_fiber_stack& frame,
                               void (*entry)(void*), void* argument) noexcept {
  using frame_t = win64_x86_64_fiber_stack;
  static_assert(frame_t::alignment == 16);
  static_assert(frame_t::bytes == 528);
  static_assert(tsa::slot_cursor_t<0, frame_t>::value == 0);
  static_assert(tsa::slot_cursor_t<1, frame_t>::value == 272);
  static_assert(tsa::slot_cursor_t<0, win64_x86_64_fiber_control_stack>::value == 0);
  static_assert(tsa::slot_cursor_t<1, win64_x86_64_fiber_control_stack>::value == 80);
  static_assert(tsa::slot_cursor_t<2, win64_x86_64_fiber_control_stack>::value == 240);
  static_assert(tsa::slot_cursor_t<0, x86_control_t>::value == 0);
  static_assert(tsa::slot_cursor_t<1, x86_control_t>::value == 4);
  static_assert(tsa::slot_cursor_t<2, x86_control_t>::value == 6);

  assert(frame.data() != nullptr);
  assert(reinterpret_cast<std::uintptr_t>(frame.data()) % frame_t::alignment == 0);

  std::memset(frame.data(), 0, frame_t::bytes);

  auto function_stack_top = frame.get<0>();
  auto control_stack = frame.get<1>();

  auto& first_stack_slot = function_stack_top.get<0>();
  auto& stack_top_bytes = function_stack_top.get<1>();
  auto& gprs = control_stack.get<0>().get<0>();
  auto fp_control = control_stack.get<2>();

  first_stack_slot = static_cast<std::uint64_t>(
      reinterpret_cast<std::uintptr_t>(argument));

  const auto exit_address = static_cast<std::uint64_t>(
      reinterpret_cast<std::uintptr_t>(&fiber_exit_trampoline));
  std::memcpy(&stack_top_bytes[0][0], &exit_address, sizeof(exit_address));

  const auto entry_rsp = reinterpret_cast<std::uintptr_t>(&stack_top_bytes[0][0]);
  assert(entry_rsp == reinterpret_cast<std::uintptr_t>(frame.data()) + 8);
  assert(entry_rsp % 16 == 8);

  gprs[gpr_ret_address] = static_cast<std::uint64_t>(
      reinterpret_cast<std::uintptr_t>(entry));
  gprs[gpr_rsp] = static_cast<std::uint64_t>(entry_rsp);

  const auto fp = current_fp_control();
  fp_control.get<0>() = fp.mxcsr;
  fp_control.get<1>() = fp.x87_control_word;
  fp_control.get<2>() = fp.reserved;

  assert(gprs[gpr_ret_address] == reinterpret_cast<std::uintptr_t>(entry));
  assert(gprs[gpr_rsp] == entry_rsp);
  assert(fp_control.get<0>() == fp.mxcsr && fp.mxcsr != 0);
  assert(fp_control.get<1>() == fp.x87_control_word && fp.x87_control_word != 0);
  assert(fp_control.get<2>() == 0);
  std::uint64_t return_slot = 0;
  std::memcpy(&return_slot, &stack_top_bytes[0][0], sizeof(return_slot));
  assert(return_slot == exit_address);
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

  stream_run<index_sequence_istream<7>, 
             meta_istream<exp_utilities::exp_list<int, std::size_t, double, long, long, int, char>>,
             stream_states_co<choose_function_argument<decltype(&count_char_f), true>>
  >::for_each([](auto stream, auto && ...args){
    constexpr auto U = decltype(stream)::states::U;
    std::cout << "step: " << stream.index() << ' ';
    std::cout << "arguments index: ";
    ((std::cout << args << ' '), ...);
    std::cout << "User word: " << std::bitset<64>(U) << std::endl;
  });

  using final_idx = 
  stream_run<index_sequence_istream<7>, 
             meta_istream<exp_utilities::exp_list<int, std::size_t, double, long, long, int, char, int>>,
             stream_states_co<choose_function_argument<decltype(&count_char_f), true>>>::type::to_cache;

  constexpr auto v = final_idx::value;

  //x86_64_fiber_stack::bytes;

 

  auto fiber_stack_frame = format_initial_stack(gbuffer);
  if (!fiber_stack_frame) {
    return -1;
  }

  stream_run<win64_x86_64_fiber_stack::generator>
  ::for_each(
    [&fiber_stack_frame](auto stream){
      std::cout << stream.value() << std::endl;
      std::cout << stream.object().address_of(fiber_stack_frame->data()) << std::endl;
    }
  );

  build_initial_fiber_frame(*fiber_stack_frame, &my_entry, gbuffer.data());

  const auto gprs = fiber_stack_frame->get<1>().get<0>().get<0>();
  std::uint64_t return_slot = 0;
  std::memcpy(&return_slot,
              reinterpret_cast<void*>(
                  static_cast<std::uintptr_t>(gprs[gpr_rsp])),
              sizeof(return_slot));
  auto fp_control = fiber_stack_frame->get<1>().get<2>();
  std::printf("fiber frame base=%p bytes=%zu align=%zu\n",
              static_cast<void*>(fiber_stack_frame->data()),
              win64_x86_64_fiber_stack::bytes,
              win64_x86_64_fiber_stack::alignment);
  std::printf("  ret_address=%#llx rsp=%#llx [rsp]=%#llx exit=%#llx\n",
              static_cast<unsigned long long>(gprs[gpr_ret_address]),
              static_cast<unsigned long long>(gprs[gpr_rsp]),
              static_cast<unsigned long long>(return_slot),
              static_cast<unsigned long long>(
                  reinterpret_cast<std::uintptr_t>(&fiber_exit_trampoline)));
  std::printf("  mxcsr=%#x x87cw=%#x\n",
              fp_control.get<0>(), fp_control.get<1>());
}