#include "meta_stream64.hpp"
#include "meta_stream_control.hpp"
#include "meta_iostream.hpp"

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
                                       meta_iterator, gen3>;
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
    L(0), 0, meta_iterator, meta_istream_list<int, char, double>, stream_cond64<>>>;
using planned_second = meta_loop64::step<planned::next>;
using planned_third = meta_loop64::step<planned_second::next>;
using planned_end = meta_loop64::step<planned_third::next>;
static_assert(planned::w0::staged && planned::w3::staged);
static_assert(!planned_second::w0::staged && !planned_second::w1::staged &&
              !planned_second::w2::staged && !planned_second::w3::staged);
static_assert(planned_third::observed && !planned_third::w0::staged);
static_assert(planned_end::w0::staged && planned_end::w1::staged && !planned_end::cont);

constexpr auto size = META_STATES_LOOPER_BUDGET + 3;
using cross_chunk = meta_ios::stream_run<meta_iterator, index_sequence_istream<size>>;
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
static_assert(std::same_as<meta_ios::stream_run<meta_iterator, gen3, int, observe_last>,
                          meta_states::run<observe_last, meta_iterator, gen3, int>>);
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
  constexpr u64 w = stream_cond64<armer>::value<2, L(4), U, meta_iterator>;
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
