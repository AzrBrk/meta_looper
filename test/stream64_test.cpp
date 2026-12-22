#include "meta_stream64.hpp"
#include "meta_stream_control.hpp"
#include "meta_iostream.hpp"
#include "meta_stream_algorithms.hpp"

#include <bit>

using namespace meta_core64;
using namespace meta_stream64;
using namespace meta_objects;
using namespace meta_iostream;

// 初始化过的 generator，advance 后 produce 为 eol
using gen1     = index_sequence_istream<1>;
using gen1_adv = meta_invoke<gen1>;
using gen3 = index_sequence_istream<3>;
// 计时器：1 次机会，用掉后 timer 为 false
using timer1     = to_timer<meta_empty_o, 1>;
using timer1_used = meta_invoke<timer1>;

constexpr u64 L(u32 pos) { return lw::make(0, 0, 0, 0, pos); }
constexpr u64 U = uw::make(isa::encode(isa::f_gates, gates::defaults), 0xDEAD'BEEF'1234ull);

constexpr u64 allocated_byte = balloc<u8>(0);
constexpr u64 allocated_flag = balloc<bool>(allocated_byte);
constexpr u64 allocated_word = balloc<u16>(allocated_byte | allocated_flag);
static_assert(allocated_byte == (u64{0xff} << 32));
static_assert(allocated_flag == (u64{1} << 40));
static_assert(allocated_word == (u64{0xffff} << 41));
static_assert(balloc<u32>(0) == (u64{0xffff'ffff} << 32));
static_assert(balloc<u8>(u64{1} << 18) == (u64{0xff} << 32));
static_assert(balloc<u16>(~(u64{0xffff} << 32)) == (u64{0xffff} << 32));
static_assert(balloc<u8>(u64{0xffff'ffff} << 16) == (u64{0xff} << 48));
static_assert(balloc<bool>(u64{0xffff'ffff} << 16, bit_scope::pipe) ==
              (u64{1} << 48));
static_assert(balloc<bool>((u64{0xffff'ffff} << 16) | (u64{0xf} << 56),
                           bit_scope::pipe) == (u64{1} << 48));
static_assert(balloc<bool>((u64{0xffff'ffff} << 16) | (u64{0x1f} << 56)) ==
              (u64{1} << 48));
static_assert(balloc<bool>((u64{0xffff'ffff} << 16) | (u64{0x7f} << 56)) ==
              (u64{1} << 48));

constexpr u64 high_byte = balloc<u8>(~(u64{0xff} << 56));
struct allocated_user_state {
  template <u8 Window, u64 Lw, u64 Uw, meta_object_t Obj>
  static constexpr u64 value = ops::yield(
      (Uw & ~high_byte) | (u64{lw::pos_v(Lw) + 1} << std::countr_zero(high_byte)));
};
using allocated_run = meta_states::run<meta_ios::stream_states_co<allocated_user_state>,
                                       meta_ios::transform<identity_fn>, gen3>;
static_assert([] {
  unsigned count = 0;
  allocated_run::for_each_void([&](auto stream) {
    constexpr auto state = decltype(stream)::states::U;
    if (((state & high_byte) >> std::countr_zero(high_byte)) == stream.index() + 1)
      ++count;
  });
  return count == 3;
}());

consteval bool pre_gen_delay() {
  // 第一轮：initialized generator 被压一次（GEN 掉）
  constexpr u64 w0 = stream_cond64<>::value<0, L(0), U, gen1>;
  static_assert((uw::mail_v(w0) >> 3 & 0xFF) == (gates::defaults & ~gates::gen));
  // 第二轮：GEN 恢复
  constexpr u64 w1 = stream_cond64<>::value<0, L(1), U, gen1>;
  static_assert(lw::gates_v(apply(L(1), uw::mail_v(w1))) == gates::defaults);
  return true;
}
static_assert(pre_gen_delay());

using finite_list = meta_invoke<meta_istream_list<int, char, double>>;
constexpr u16 skip_post_gen = isa::delay(1, gates::defaults, false, false);
static_assert(uw::mail_v(stream_cond64<>::value<0, L(1), U, gen3>) ==
              skip_post_gen);
static_assert(uw::mail_v(stream_cond64<>::value<0, L(1), U, finite_list>) ==
              skip_post_gen);
static_assert(isa::is_nop(uw::mail_v(
    stream_cond64<>::value<0, L(1), U, meta_repeat_istream<int>>)));
static_assert(isa::is_nop(uw::mail_v(
    stream_cond64<>::value<0, lw::with_t0(L(1), 1), U, gen3>)));

using planned = meta_loop64::step<meta_loop64::state<
    L(0), 0, meta_ios::transform<identity_fn>, meta_istream_list<int, char, double>, stream_cond64<>>>;
using planned_second = meta_loop64::step<planned::next>;
using planned_third = meta_loop64::step<planned_second::next>;
using planned_end = meta_loop64::step<planned_third::next>;
static_assert(planned::w0::staged && planned::w3::staged);
static_assert(!planned_second::w0::staged && !planned_second::w1::staged &&
              !planned_second::w2::staged && !planned_second::w3::staged);
static_assert(planned_third::observed && !planned_third::w0::staged);
static_assert(planned_end::w0::staged && planned_end::w1::staged && !planned_end::cont);

constexpr auto size = META_STATES_LOOPER_BUDGET + 3;
using cross_chunk = meta_ios::stream_run<meta_ios::transform<identity_fn>, index_sequence_istream<size>>;
static_assert([] {
  std::size_t next = 0;
  bool ordered = true;
  cross_chunk::for_each_forward_void(
      [&](auto stream, auto arg) {
        using view = decltype(stream);
        ordered &= stream.index() == next++ && view::to_t::value == arg;
      },
      0u, 1u, 2u, 3u);
  return ordered && next == 4;
}());
static_assert([] {
  std::size_t next = 0;
  bool ordered = true;
  cross_chunk::for_each_void([&](auto stream) {
    using view = decltype(stream);
    ordered &= stream.index() == next++ && view::to_t::value == stream.index();
  });
  return ordered && next == size;
}());

using receiver_only = meta_istream_list<int, char, double>;
constexpr u64 user_mark = u64{1} << 40;
using observe_last = meta_ios::stream_states_co<ignore_rounds<0, 1, gates::obs>,
                                                uw::make(0, user_mark)>;
using receiver_only_run = meta_ios::stream_run<receiver_only, int, observe_last>;
template <class State>
concept has_generator_slot = requires { typename State::gen; };

struct terminal_trap {
  template <u8 W, u64 Lw, u64 Uw, meta_object_t Obj>
  static constexpr u64 value = [] {
    if constexpr (W == 1 || W == 3)
      static_assert(!exp_utilities::eol<meta_produce_t<Obj>>,
                    "terminal output must not reach the child condition");
    return ops::yield(Uw);
  }();
};

using single_finite = meta_states::run<meta_ios::stream_states_co<terminal_trap>,
                                       meta_istream_list<int, char>>;
using single_empty = meta_states::run<meta_ios::stream_states_co<terminal_trap>,
                                      meta_istream_list<>>;
using dual_finite = meta_states::run<meta_ios::stream_states_co<terminal_trap>,
    meta_ios::transform<identity_fn>, meta_istream_list<int, char>>;
using dual_empty = meta_states::run<meta_ios::stream_states_co<terminal_trap>,
    meta_ios::transform<identity_fn>, meta_istream_list<>>;
static_assert([] {
  unsigned count = 0;
  single_finite::for_each_void([&](auto s) {
    using output = meta_produce_t<typename decltype(s)::to>;
    if constexpr (s.index() == 0) static_assert(std::same_as<output, int>);
    else static_assert(std::same_as<output, char>);
    ++count;
  });
  single_empty::for_each_void([&](auto) { ++count; });
  dual_finite::for_each_void([&](auto) { ++count; });
  dual_empty::for_each_void([&](auto) { ++count; });
  return count == 4;
}());

constexpr u8 preset_gates = static_cast<u8>(
    (gates::defaults & ~gates::obs) | gates::fwd);
constexpr u64 terminal_L = lw::with_flags(
    lw::make(preset_gates, 3, 0, 0, 1),
    meta_stream64::details::no_generator_flag);
constexpr u64 terminal_U = uw::make(isa::ack(preset_gates, 0, false, false), 23);
constexpr u64 terminal_word = stream_cond64<terminal_trap>::value<
    3, terminal_L, terminal_U, meta_invoke<meta_istream_list<>>>;
static_assert(ops::gates_of(terminal_word) ==
              (preset_gates & ~meta_stream64::details::stop_mask));
static_assert(uw::user_v(terminal_word) == 23);

using no_argument_receiver = meta_aligned_iterator<>;
struct missing_initializer_trap {
  template <u8 W, u64 Lw, u64 Uw, meta_object_t Obj>
  static constexpr u64 value = [] {
    if constexpr (W == 2 || W == 3)
      static_assert(!std::same_as<Obj, no_argument_receiver>,
                    "failed initialization must not reach the child condition");
    return ops::yield(Uw);
  }();
};
using missing_initializer = meta_states::run<
    meta_ios::stream_states_co<missing_initializer_trap>, no_argument_receiver>;
static_assert([] {
  unsigned count = 0;
  missing_initializer::for_each_void([&](auto) { ++count; });
  return count == 0;
}());

struct failed_receive_trap {
  template <u8 W, u64 Lw, u64 Uw, meta_object_t Obj>
  static constexpr u64 value = [] {
    if constexpr (W == 0) return ops::with_gen(Uw, false);
    else if constexpr (W == 3) {
      static_assert(initialized_meta_object_t<Obj>,
                    "failed receive must not reach the child condition");
      return ops::yield(Uw);
    } else return ops::yield(Uw);
  }();
};

using failed_rec = meta_ios::transform<identity_fn>;
using failed_gen = meta_aligned_iterator<>;
using failed_condition = stream_cond64<failed_receive_trap>;
constexpr u64 failed_L = lw::with_flags(
    lw::make(gates::defaults, 0, 0, 0, 0),
    failed_condition::seed_looper_flags<failed_rec, failed_gen>());
using failed_step = meta_loop64::step<meta_loop64::state<
    failed_L, 0, failed_rec, failed_gen, failed_condition>>;
static_assert((failed_step::g2 & gates::rec) != 0 && !failed_step::cont);

struct accept_receive {
  template <u8 W, u64 Lw, u64 Uw, meta_object_t Obj>
  static constexpr u64 value = [] {
    if constexpr (W == 2) return Uw;
    else return failed_receive_trap::value<W, Lw, Uw, Obj>;
  }();
};
constexpr u64 protected_bits = window_balloc<u32>(0);
using accepted_step = meta_loop64::step<meta_loop64::state<
    failed_L, protected_bits, failed_rec, failed_gen, stream_cond64<accept_receive>>>;
static_assert(!accepted_step::cont && (accepted_step::g2 & gates::rec) != 0);
static_assert((accepted_step::U4 & protected_bits) == protected_bits);

struct future_receive {
  template <u8 W, u64 Lw, u64 Uw, meta_object_t Obj>
  static constexpr u64 value = [] {
    if constexpr (W == 2)
      return ops::delay_gates(Uw, 3, gates::defaults & ~gates::rec, false, true);
    else return failed_receive_trap::value<W, Lw, Uw, Obj>;
  }();
};
using future_step = meta_loop64::step<meta_loop64::state<
    failed_L, protected_bits, failed_rec, failed_gen, stream_cond64<future_receive>>>;
static_assert((future_step::g2 & gates::rec) != 0 && !future_step::cont);
static_assert((future_step::U4 & protected_bits) == protected_bits);

struct held_receive {
  template <u8 W, u64 Lw, u64 Uw, meta_object_t Obj>
  static constexpr u64 value = [] {
    if constexpr (W == 0) return ops::with_gen(Uw, false);
    else if constexpr (W == 2) return ops::with_rec(Uw, false);
    else if constexpr (W == 3) return ops::user(Uw, 77);
    else return ops::yield(Uw);
  }();
};
using held_condition = stream_cond64<held_receive>;
using held_step = meta_loop64::step<meta_loop64::state<
    failed_L, 0, failed_rec, failed_gen, held_condition>>;
static_assert((held_step::g2 & gates::rec) == 0 && held_step::cont);
static_assert(uw::user_v(held_step::U4) == 77);

struct quiet_held_receive {
  template <u8 W, u64 Lw, u64 Uw, meta_object_t Obj>
  static constexpr u64 value = [] {
    if constexpr (W == 1)
      return ops::delay_gates(Uw, 2, gates::defaults & ~gates::rec, false, false);
    else return held_receive::value<W, Lw, Uw, Obj>;
  }();
};
using quiet_held_step = meta_loop64::step<meta_loop64::state<
    failed_L, 0, failed_rec, failed_gen, stream_cond64<quiet_held_receive>>>;
static_assert(!quiet_held_step::w2::staged && quiet_held_step::cont);
static_assert(uw::user_v(quiet_held_step::U4) == 77);

struct suppressed_receive {
  template <u8 W, u64 Lw, u64 Uw, meta_object_t Obj>
  static constexpr u64 value = [] {
    if constexpr (W == 2) return ops::gates_arm(Uw, gates::defaults, 1, 1);
    else return held_receive::value<W, Lw, Uw, Obj>;
  }();
};
using suppressed_step = meta_loop64::step<meta_loop64::state<
    failed_L, 0, failed_rec, failed_gen, stream_cond64<suppressed_receive>>>;
static_assert((suppressed_step::g2 & gates::rec) == 0 && suppressed_step::cont);
static_assert(uw::user_v(suppressed_step::U4) == 77);

struct reinitialize_receiver {
  template <u8 W, u64 Lw, u64 Uw, meta_object_t Obj>
  static constexpr u64 value = [] {
    if constexpr (W == 0) return ops::with_gen(Uw, false);
    else if constexpr (W == 2)
      return ops::gates(Uw, static_cast<u8>(gates::defaults | gates::init));
    else if constexpr (W == 3) return ops::user(Uw, 42);
    else return ops::yield(Uw);
  }();
};
using init_step = meta_loop64::step<meta_loop64::state<
    failed_L, 0, failed_rec, failed_gen, stream_cond64<reinitialize_receiver>>>;
static_assert((init_step::g2 & (gates::init | gates::rec)) ==
              (gates::init | gates::rec));
static_assert(init_step::cont && uw::user_v(init_step::U4) == 42);

constexpr u16 terminal_delay = isa::delay(3, preset_gates, false, true);
using delayed_terminal = meta_loop64::window_exchange<
    true, true, 3, terminal_delay, terminal_L, terminal_U,
    meta_invoke<meta_istream_list<>>, stream_cond64<terminal_trap>>;
static_assert(lw::gates_v(delayed_terminal::looper) ==
              (preset_gates & ~meta_stream64::details::stop_mask));
static_assert(uw::user_v(delayed_terminal::word) == 23);
using quiet_terminal = meta_loop64::window_exchange<
    true, false, 3, terminal_delay, terminal_L, terminal_U,
    meta_invoke<meta_istream_list<>>, stream_cond64<terminal_trap>>;
static_assert(lw::gates_v(quiet_terminal::looper) == preset_gates);

struct terminal_memory_trap {
  static constexpr u64 memory[1] = {7};
  template <u8 W, u64 Lw, u64 Uw, meta_object_t Obj, u64 Memory>
  static constexpr u64 value = [] {
    if constexpr (W == 3) {
      static_assert(!exp_utilities::eol<meta_produce_t<Obj>>,
                    "terminal output must not reach the memory condition");
      return ops::mem_set(Uw, 0, 0, isa::mem_width::bits64);
    } else {
      return ops::yield(Uw);
    }
  }();
  template <u8 W, u64 Lw, u64 Uw, meta_object_t Obj, u64 Memory>
  static constexpr u64 memory_value = Memory + 1;
};
using single_memory = meta_states::run<
    meta_ios::stream_states_co<terminal_memory_trap>, meta_istream_list<int, char>>;
static_assert(single_memory::type::memory_bank.segments[0] == 9);

struct unary_only {
  template <class N>
  using apply = std::integral_constant<int, N::value + 1>;
};
using counter = meta_object<std::integral_constant<int, 0>, unary_only>;
struct single_windows {
  template <u8 W, u64 Lw, u64 Uw, meta_object_t Obj>
  static constexpr u64 value = [] {
    if constexpr (std::same_as<Obj, meta_empty_o>)
      static_assert(W >= 2, "no generator windows");
    if constexpr (W == 2 && lw::pos_v(Lw) == 2) return ops::stop(Uw);
    else return ops::yield(Uw);
  }();
};
using single_run = meta_states::run<meta_ios::stream_states_co<single_windows>, counter>;
static_assert(std::same_as<single_run, meta_states::run<
    meta_ios::stream_states_co<single_windows>, counter, meta_empty_o>>);
static_assert([] {
  int calls = 0;
  single_run::for_each_void([&](auto s) {
    using view = decltype(s);
    static_assert(!has_generator_slot<typename view::states>);
    static_assert(std::same_as<typename view::from, typename view::to>);
    static_assert(view::to_t::value == s.index() + 1);
    ++calls;
  });
  return calls == 2;
}());

struct receive_number {
  template <class, class Input>
  using apply = Input;
};
struct number_pointer {
  template <class Input>
  using apply = Input*;
};
using ret_receiver = meta_ret_object<void, receive_number, number_pointer>;
using pure_generator_run = meta_states::run<
    meta_ios::stream_states_co<single_windows>, ret_receiver, counter>;
static_assert([] {
  unsigned calls = 0;
  pure_generator_run::for_each_void([&](auto s) {
    using view = decltype(s);
    using number = std::integral_constant<int, s.index()>;
    static_assert(std::same_as<meta_produce_t<typename view::from>, number>);
    static_assert(std::same_as<meta_produce_t<typename view::to>, number*>);
    ++calls;
  });
  return calls == 2;
}());

struct pop_on_second {
  template <u8 W, u64 Lw, u64 Uw, meta_object_t Obj>
  static constexpr u64 value = [] {
    constexpr auto pos = lw::pos_v(Lw);
    if constexpr (pos >= 2) {
      static_assert(W >= 2);
      static_assert(lw::flag_v(Lw, meta_stream64::details::no_generator_flag));
      static_assert(!lw::flag_v(Lw, lw::pop_gen));
    }
    if constexpr (pos == 1 && W == 1 && !lw::ext_v(Lw))
      return ops::pop_gen(Uw, true);
    else if constexpr (pos == 1 && W == 1) {
      static_assert(lw::flag_v(Lw, lw::pop_gen));
      return ops::user(Uw, 77);
    } else if constexpr (pos == 2 && W == 2) {
      static_assert(uw::user_v(Uw) == 77);
      return ops::delay_gates(Uw, 3, gates::defaults & ~gates::obs, false, false);
    } else return ops::yield(Uw);
  }();
};
using transition = meta_states::run<meta_ios::stream_states_co<pop_on_second>,
    meta_istream_list<int, char, float, double>, gen3>;
static_assert([] {
  unsigned calls = 0;
  transition::for_each_forward_void([&](auto s, int arg) {
    using view = decltype(s);
    static_assert(has_generator_slot<typename view::states> == (s.index() == 0));
    if constexpr (s.index() == 3) {
      static_assert(std::same_as<typename view::to_cache, double>);
      if (arg == 4) ++calls;
    } else ++calls;
  }, 1, 2, 3, 4);
  return calls == 3;
}());
static_assert(std::same_as<receiver_only_run,
                          meta_states::run<observe_last, receiver_only, meta_empty_o, int>>);
static_assert(std::same_as<meta_ios::stream_run<meta_ios::transform<identity_fn>, gen3, int, observe_last>,
                          meta_states::run<observe_last, meta_ios::transform<identity_fn>, gen3, int>>);
static_assert([] {
  unsigned calls = 0;
  receiver_only_run::for_each_void([&](auto stream) {
    using view = decltype(stream);
    static_assert(stream.index() == 2);
    static_assert(std::same_as<meta_produce_t<typename view::to>, double>);
    static_assert((uw::user_v(view::states::U) & user_mark) != 0);
    ++calls;
  });
  return calls == 1;
}());

consteval bool empty_generator() {
  constexpr u64 w = stream_cond64<>::value<0, L(5), U, meta_empty_o>;
  static_assert(uw::mail_v(w) == isa::encode(isa::f_gates, gates::defaults & ~gates::gen));
  return true;
}
static_assert(empty_generator());

consteval bool exhausted_timer() {
  constexpr u64 w = stream_cond64<>::value<0, L(5), U, timer1_used>;
  static_assert((uw::mail_v(w) >> 3 & 0xFF) == (gates::defaults & static_cast<u8>(~meta_stream64::details::stop_mask)));
  return true;
}
static_assert(exhausted_timer());

consteval bool eol_after_gen() {
  constexpr u64 w = stream_cond64<>::value<1, L(0), U, gen1_adv>;
  static_assert((uw::mail_v(w) >> 3 & 0xFF) == (gates::defaults & static_cast<u8>(~meta_stream64::details::stop_mask)));
  return true;
}
static_assert(eol_after_gen());

consteval bool receiver_timer() {
  constexpr u64 w = stream_cond64<>::value<2, L(0), U, timer1_used>;
  static_assert((uw::mail_v(w) >> 3 & 0xFF) == (gates::defaults & static_cast<u8>(~meta_stream64::details::stop_mask)));
  return true;
}
static_assert(receiver_timer());

struct stopper {
  template <u8 Window, u64 Lw, u64 Uw, class Obj>
  static constexpr u64 value = ops::stop(Uw);
};

consteval bool user_stop_kept() {
  constexpr u64 w = stream_cond64<stopper>::value<0, L(3), U, gen3>;
  static_assert((uw::mail_v(w) >> 3 & 0xFF) == gates::obs);
  return true;
}
static_assert(user_stop_kept());

consteval bool user_bits_survive() {
  constexpr u64 w = stream_cond64<>::value<1, L(0), U, gen1_adv>;
  static_assert(uw::user_v(w) == 0xDEAD'BEEF'1234ull);
  return true;
}
static_assert(user_bits_survive());

// 没有规则触发时，TIMER 指令原样保留
struct armer {
  template <u8 Window, u64 Lw, u64 Uw, class Obj>
  static constexpr u64 value = ops::timer(Uw, 5, 3);
};

consteval bool timer_request_survives() {
  constexpr u64 w = stream_cond64<armer>::value<2, L(4), U, meta_ios::transform<identity_fn>>;
  static_assert((uw::mail_v(w) & 0x7) == isa::f_timer);
  constexpr u16 m = uw::mail_v(w);
  static_assert(isa::valid(m));
  constexpr u64 d = isa::decode(m);
  static_assert(isa::d_count_v(d) == 5 && isa::d_target_v(d) == 3);
  return true;
}
static_assert(timer_request_survives());

// 规则触发时，TIMER 被改写成 GATES（arm 丢弃），USER 仍保留
consteval bool timer_overridden_on_rule() {
  constexpr u64 w = stream_cond64<armer>::value<2, L(4), U, timer1_used>;
  static_assert((uw::mail_v(w) & 0x7) == isa::f_gates);
  static_assert(uw::user_v(w) == 0xDEAD'BEEF'1234ull);
  return true;
}
static_assert(timer_overridden_on_rule());

// ---- 便利构造函数 ----
consteval bool ops_checks() {
  constexpr u64 w = uw::make(isa::encode(isa::f_gates, gates::defaults), 0x1234);
  static_assert(ops::gates_of(w) == gates::defaults);
  static_assert(ops::gates_of(ops::set_gates(w, gates::fwd, gates::gen)) ==
                ((gates::defaults | gates::fwd) & ~gates::gen));
  static_assert(ops::gates_of(ops::with_obs(w, false)) ==
                (gates::defaults & ~gates::obs));
  static_assert(uw::user_v(ops::with_gen(w, false)) == 0x1234);   // USER 不动
  static_assert(ops::gates_of(ops::skip(w)) ==
                (gates::cont | gates::gen | gates::consume));
  static_assert(ops::gates_of(ops::stop(w)) == gates::obs);
  static_assert(ops::gates_of(ops::yield(w)) == gates::defaults);
  return true;
}
static_assert(ops_checks());

int main() { return 0; }
