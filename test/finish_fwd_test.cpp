#include "meta_stream64.hpp"
#include "meta_loop64.hpp"
#include "meta_iostream.hpp"
#include "meta_ios.hpp"
#include "type_safe_aligned_iterator.hpp"

#include <array>
#include <initializer_list>
#include <type_traits>

using namespace meta_core64;
using namespace meta_loop64;
using namespace meta_iostream;
using namespace meta_stream64;

using gen2 = index_sequence_istream<2>;

template <int N>
using number = std::integral_constant<int, N>;

struct increment {
  template <class T, class...>
  using apply = number<T::value + 1>;
};

struct receiver_product {
  template <class T>
  using apply = number<T::value + 100>;
};

struct forward_windows {
  template <u8 W, u64 L, u64 U, class Obj>
  static constexpr u64 value = [] {
    constexpr auto pos = lw::pos_v(L);
    if constexpr (pos == 10)
      return ops::stop(U);
    else if constexpr (pos == 8 && W == 0)
      return ops::set_gates(U, gates::fwd, 0);
    else if constexpr (pos == 8 && W == 3)
      return ops::with_obs(U, false);
    else if constexpr (pos == 6 && W == 0)
      return ops::delay_gates(U, 1, gates::defaults | gates::fwd, false, true);
    else if constexpr (pos == 6 && W == 1)
      return (isa::ack_mirror(uw::mail_v(U)) & gates::fwd) ? ops::yield(U) : U;
    else if constexpr (pos == 7 && W == 1)
      return ops::set_gates(U, gates::fwd | gates::finish, 0);
    else if constexpr (pos == 7 && W > 1)
      static_assert(W < 2, "FINISH must truncate the later windows");
    else if constexpr (pos == 1 && W == 1)
      return ops::timer(U, 1, 6); // Timer-only requests must not inherit FWD.
    else if constexpr (pos == u32{W} + 1 || (pos == 5 && (W == 0 || W == 2)))
      return ops::set_gates(U, gates::fwd, 0);
    else
      return U;
  }();
};

consteval bool forward_products() {
  using receiver = meta_objects::meta_ret_object<number<20>, increment, receiver_product>;
  using generator = meta_objects::meta_object<number<10>, increment>;
  using R = meta_states::run<window_condition<0, forward_windows>, receiver, generator>;
  int calls = 0;
  auto check = [&]<class Stream, class... Products>(Stream, int& sum, int scale,
                                                   Products&&...) -> int& {
    constexpr auto pos = Stream{}.index();
    static_assert(pos != 8, "G_FORWARD must not enable observation");
    constexpr std::size_t counts[] = {0, 1, 2, 3, 4, 5, 5, 6, 0, 7};
    constexpr int submitted[] = {0, 11, 13, 123, 125, 125, 18, 18};
    static_assert(sizeof...(Products) == counts[pos]);
    constexpr std::array actual{0, Products::value...};
    static_assert([](auto values, const auto& expected) {
      for (std::size_t i = 0; i < values.size(); ++i)
        if (values[i] != expected[i]) return false;
      return true;
    }(actual, submitted));
    ((sum += Products::value * scale), ...);
    static_assert((lw::gates_v(Stream::states::L) & gates::fwd) == 0);
    ++calls;
    return sum;
  };
  int sum = 0;
  auto& result = R::for_each(check, sum, 2);
  if (&result != &sum || calls != 9 || sum != 4192) return false;
  R::for_each_void([&](auto stage, int& sum, int scale, auto&&... products) {
    (void)check(stage, sum, scale, std::forward<decltype(products)>(products)...);
  }, sum, 1);
  if (calls != 18 || sum != 6288) return false;

  auto forward_result = R::for_each_forward([](auto, int value) { return value; },
                                            1, 2, 3, 4, 5, 6, 7, 8, 9, 10);
  int consumed = 0;
  R::for_each_forward_void([&](auto, int value) { consumed += value; },
                           1, 2, 3, 4, 5, 6, 7, 8, 9, 10);
  return forward_result == 10 && consumed == 46;
}
static_assert(forward_products());

// ---------- forward_direction=1: G_FORWARD 产物前插 ----------
struct forward_windows_directed {
  template <u8 W, u64 L, u64 U, class Obj>
  static constexpr u64 value = [] {
    if constexpr (lw::pos_v(L) == 0 && W == 0)
      return ops::set_forward_direction(U);
    else
      return forward_windows::template value<W, L, U, Obj>;
  }();
};

consteval bool directed_forward_products() {
  using receiver = meta_objects::meta_ret_object<number<20>, increment, receiver_product>;
  using generator = meta_objects::meta_object<number<10>, increment>;
  using R0 = meta_states::run<window_condition<0, forward_windows>, receiver, generator>;
  using R1 = meta_states::run<window_condition<0, forward_windows_directed>, receiver, generator>;
  // Same semantics across many chunk boundaries (budget 2).
  using R_small = meta_invoke<meta_states_looper_details::meta_states_looper<
      window_condition<0, forward_windows_directed>, receiver, generator,
      meta_states_looper_details::default_driver_policy<2>>>;

  int vals0[10][8]{};
  int cnt0[10]{};
  int n0 = 0;
  R0::for_each_void([&](auto, auto&&... ps) {
    int n = 0;
    (void)std::initializer_list<int>{
        (vals0[n0][n++] = std::remove_cvref_t<decltype(ps)>::value, 0)...};
    cnt0[n0++] = n;
  });

  int vals1[10][8]{};
  int cnt1[10]{};
  int n1 = 0;
  R1::for_each_void([&](auto, auto&&... ps) {
    int n = 0;
    (void)std::initializer_list<int>{
        (vals1[n1][n++] = std::remove_cvref_t<decltype(ps)>::value, 0)...};
    cnt1[n1++] = n;
  });

  int vals2[10][8]{};
  int cnt2[10]{};
  int n2 = 0;
  R_small::for_each_void([&](auto, auto&&... ps) {
    int n = 0;
    (void)std::initializer_list<int>{
        (vals2[n2][n++] = std::remove_cvref_t<decltype(ps)>::value, 0)...};
    cnt2[n2++] = n;
  });

  if (n0 != n1 || n0 != n2) return false;
  for (int i = 0; i < n0; ++i) {
    if (cnt0[i] != cnt1[i] || cnt0[i] != cnt2[i]) return false;
    for (int j = 0; j < cnt0[i]; ++j) {
      if (vals1[i][j] != vals0[i][cnt0[i] - 1 - j]) return false;
      if (vals2[i][j] != vals1[i][j]) return false;
    }
  }
  return true;
}
static_assert(directed_forward_products());

// ---------- G_FINISH：pre_gen 置位，本轮到此为止 ----------
struct finish_at_pre_gen {
  template <u8 W, u64 L, u64 U, class Obj>
  static constexpr u64 value = [] {
    u64 w = ops::yield(U);
    if constexpr (W == 0) {
      if (lw::pos_v(L) == 0) w = ops::set_gates(w, gates::finish, 0);
    }
    return w;
  }();
};

using S_fin = state<lw::make(gates::defaults, 0, 0, 0, 0), 0, meta_ios::transform<identity_fn>,
                    gen2, stream_cond64<finish_at_pre_gen>>;
using stf = step<S_fin>;

static_assert(stf::fin0);
static_assert(!stf::enter1);           // 后续窗口不再进入
static_assert(std::is_same_v<typename stf::next::gen, gen2>);       // 不推进
static_assert(std::is_same_v<typename stf::next::rec, meta_ios::transform<identity_fn>>); // 不接收
static_assert(lw::pos_v(stf::next::L) == 1);   // 只记账一次
static_assert((lw::gates_v(stf::next::L) & gates::finish) == 0);  // 一次性

// FINISH 只是提前收尾，不改本轮回调语义：收尾窗口的门位就是本轮的门位
// （OBS + CONT 决定回调，CONSUME 决定参数消耗，AGENTS.md 规则 10）。
static_assert(stf::obs && stf::observed && stf::consume);

// ---------- G_FINISH 短路：被截断的窗口连 communicate 都不再实例化 ----------
// 条件在“不该进入的窗口”上故意不可编译：引擎只要还给它一次实例化机会，编译就炸。
template <u8 W>
struct window_must_not_run {
  static_assert(W > 3, "truncated window was entered");
  static constexpr u64 value = 0;
};

// 窗口①置位：跳过窗口②③④。同步清 CONT/REC/GEN 让本轮就是最后一轮
// （门位必须自洽，否则 communicate 的 valid() 会先拒掉这条指令）。
struct finish_at_pre_gen_trap {
  template <u8 W, u64 L, u64 U, class Obj>
  static constexpr u64 value = [] {
    if constexpr (W != 0) {
      return window_must_not_run<W>::value;
    } else {
      return ops::set_gates(ops::yield(U), gates::finish,
                            static_cast<u8>(gates::cont | gates::rec |
                                            gates::gen));
    }
  }();
};

using S_trap0 = state<lw::make(gates::defaults, 0, 0, 0, 0), 0, meta_ios::transform<identity_fn>,
                      gen2, stream_cond64<finish_at_pre_gen_trap>>;
using stf0 = step<S_trap0>;
static_assert(stf0::fin0 && !stf0::enter1);
static_assert(!stf0::cont);                        // 本轮结束
static_assert(lw::pos_v(stf0::next::L) == 1);
static_assert(std::is_same_v<typename stf0::next::gen, gen2>);  // 不推进
static_assert((lw::gates_v(stf0::next::L) & gates::finish) == 0);  // 一次性

// 用户自己清了 CONT：回调随之关闭（"手动关闭"），但 CONSUME 仍按收尾窗口的门位
// 字节算 —— 参数消耗只由 CONSUME 决定，不被截断顺手改掉。
static_assert(!stf0::observed && stf0::consume);

// 窗口②置位：跳过窗口③④。
struct finish_at_post_gen_trap {
  template <u8 W, u64 L, u64 U, class Obj>
  static constexpr u64 value = [] {
    if constexpr (W > 1) {
      return window_must_not_run<W>::value;
    } else if constexpr (W == 0) {
      return ops::yield(U);
    } else {
      return ops::set_gates(ops::yield(U), gates::finish,
                            static_cast<u8>(gates::cont | gates::rec |
                                            gates::gen));
    }
  }();
};

using S_trap1 = state<lw::make(gates::defaults, 0, 0, 0, 0), 0, meta_ios::transform<identity_fn>,
                      gen2, stream_cond64<finish_at_post_gen_trap>>;
using stf1 = step<S_trap1>;
static_assert(!stf1::fin0 && stf1::fin1 && !stf1::enter2);
static_assert(!stf1::cont);
static_assert(std::is_same_v<typename stf1::next::rec, meta_ios::transform<identity_fn>>);  // 不接收
static_assert(!stf1::observed);        // CONT 被用户清掉 → 不回调
// CONSUME 仍按收尾窗口的门位字节算（这里用户保留了 CONSUME）：参数消耗只由
// CONSUME 决定，不被 FINISH 截断"顺手"关掉。
static_assert(stf1::consume);

// 窗口③置位：只跳过窗口④，自己的接收仍执行。
struct finish_at_pre_rec_trap {
  template <u8 W, u64 L, u64 U, class Obj>
  static constexpr u64 value = [] {
    if constexpr (W == 3) {
      return window_must_not_run<W>::value;
    } else if constexpr (W < 2) {
      return ops::yield(U);
    } else {
      return ops::set_gates(ops::yield(U), gates::finish,
                            static_cast<u8>(gates::cont | gates::rec |
                                            gates::gen));
    }
  }();
};

using S_trap2 = state<lw::make(gates::defaults, 0, 0, 0, 0), 0, meta_ios::transform<identity_fn>,
                      gen2, stream_cond64<finish_at_pre_rec_trap>>;
using stf2 = step<S_trap2>;
static_assert(!stf2::fin0 && !stf2::fin1 && stf2::fin2 && !stf2::enter3);
static_assert(!stf2::cont);
static_assert(lw::pos_v(stf2::next::L) == 1);

// ---------- G_FINISH 在 post_rec 置位：本来就到轮尾 ----------
struct finish_at_post_rec {
  template <u8 W, u64 L, u64 U, class Obj>
  static constexpr u64 value = [] {
    u64 w = ops::yield(U);
    if constexpr (W == 3) w = ops::set_gates(w, gates::finish, 0);
    return w;
  }();
};

using S_fin3 = state<lw::make(gates::defaults, 0, 0, 0, 0), 0, meta_ios::transform<identity_fn>,
                     gen2, stream_cond64<finish_at_post_rec>>;
using stf3 = step<S_fin3>;
static_assert(!stf3::fin0 && !stf3::fin1 && !stf3::fin2);
static_assert(lw::pos_v(stf3::next::L) == 1);
static_assert((lw::gates_v(stf3::next::L) & gates::finish) == 0);

// ---------- FINISH 截断不改变 for_each_forward 的实参推进 ----------
// 窗口①置 FINISH，但保留 OBS/CONT/CONSUME：本轮提前收尾，照样观察、照样消费
// 一个实参。截断只省实例化，不改运行期语义（AGENTS.md 规则 10）。
template <u64 I>
struct finish_keep_args {
  template <u8 W, u64 L, u64 U, meta_objects::meta_object_t Obj>
  static constexpr u64 value = [] {
    const u32 pos = lw::pos_v(L);
    if constexpr (pos == I) {
      return ops::set_gates(U, gates::finish, 0);            // 观察 + 消费
    } else if constexpr (pos == I + 1 && W == 0) {
      return ops::stop(U);                                   // 收工
    } else {
      return ops::set_gates(U, gates::finish | gates::consume, gates::obs);
    }
  }();
};

consteval bool finish_truncation_keeps_args() {
  using R = meta_states::run<meta_ios::stream_states_co<finish_keep_args<1>>,
                             meta_iostream::stream_timer<3>>;
  constexpr int v = R::for_each_forward(
      [](auto, int arg) { return arg; }, 10, 20, 30);
  // FINISH 轮也必须消费实参，否则被观察的 round 1 拿到的还是第一个参数。
  static_assert(v == 20, "FINISH must not stop argument consumption");
  return true;
}
static_assert(finish_truncation_keeps_args());

template <class Stream>
  requires (Stream{}.index() == 1)
using observed_index = std::integral_constant<int, Stream{}.index()>;

template <class Index>
using add_ten = std::integral_constant<int, Index::value + 10>;

consteval bool transformed_callbacks() {
  using R = meta_states::run<meta_ios::stream_states_co<finish_keep_args<1>>,
                             meta_iostream::stream_timer<3>>;
  int first = 0, second = 0;
  auto set = [](std::integral_constant<int, 11>, int& dest) -> int& {
    dest += 11;
    return dest;
  };
  auto set_void = [&](std::integral_constant<int, 11> index, int& dest) {
    set(index, dest);
  };

  auto& each = R::for_each<observed_index, add_ten>(set, first);
  auto& forward =
      R::for_each_forward<observed_index, add_ten>(set, first, second);
  R::for_each_void<observed_index, add_ten>(set_void, first);
  R::for_each_forward_void<observed_index, add_ten>(set_void, first, second);
  return &each == &first && &forward == &second && first == 22 && second == 22;
}
static_assert(transformed_callbacks());

template <class Stream>
  requires (Stream{}.index() == 0)
using first_index = std::integral_constant<int, Stream{}.index()>;

consteval bool transformed_callbacks_stop_lazily() {
  using R = meta_states::run<meta_ios::stream_states_co<>, meta_ios::transform<identity_fn>, gen2>;
  auto stop_on_first = [](std::integral_constant<int, 0>) {
    return meta_states_control::stop();
  };
  static_assert(std::is_same_v<decltype(R::for_each<first_index>(stop_on_first)),
                               meta_states_control::stop_t>);
  int calls = 0;
  const int result = R::for_each_forward<first_index>(
      [&](std::integral_constant<int, 0>, int value) { ++calls; return value; },
      42);
  R::for_each_forward_void<first_index>(
      [&](std::integral_constant<int, 0>, int) { ++calls; }, 42);
  return result == 42 && calls == 2;
}
static_assert(transformed_callbacks_stop_lazily());

constexpr std::size_t slot_count = 3;
constexpr std::size_t last_round = slot_count - 1;

template <class Stream>
  requires (Stream{}.index() == last_round)
using get_to_t = typename Stream::to_t;

bool invoke_aligned_range_on_last_round() {
  using range_t = type_safe_aligned::type_safe_aligned_range<0, int, double, char>;
  alignas(int) alignas(double) std::byte buffer[64]{};
  range_t r{buffer};
  type_safe_aligned::initialize(r, 10, 3.25, 'k');

  int calls = 0;
  auto f = [&](int& i, double& d, char& c) -> int& {
    ++calls;
    i += (d == 3.25 && c == 'k') ? 1 : 0;
    return i;
  };
  using run = meta_states::run<meta_ios::stream_states_co<exactly_at<last_round>>,
                               meta_ostream<>, index_sequence_istream<slot_count>>;
  int& result = run::for_each<get_to_t, exp_utilities::to_meta_array_t>(
      [&r, f]<std::size_t... I>(exp_utilities::meta_array<I...>) -> decltype(auto) {
        return std::invoke(f, r.get<I>()...);
      });
  return calls == 1 && &result == &r.get<0>() && result == 11;
}

int main() { return invoke_aligned_range_on_last_round() ? 0 : 1; }
