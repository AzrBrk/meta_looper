// meta_pipe::fork 冒烟测试：一条源流，主线用 wire 游标（packed + 大端），
// 支线用 meta_aligned_iterator（原生对齐），两边共享同一轮的 index 帧；
// 产物合并成 pipe_fork<主线, 支线>，用 s.main() / s.branch() 取。
//
//   g++ -std=c++23 -O0 -I. -o smoke examples/pipe_fork_smoke.cpp
#include "meta_ios.hpp"
#include "type_safe_aligned_iterator.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <type_traits>

using namespace meta_states;
using namespace meta_iostream;
using namespace meta_ios;

namespace fork_tests {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;

// 协议：u8 / u32 / u16。wire 布局 packed（0/1/5），原生对齐布局 0/4/8。
using source = meta_istream_list<u8, u32, u16>;

// 主线 wire（packed + 大端），支线 aligned（按 alignof），跑完合成一对。
using forked_pipe = meta_pipe<source>::all_to<meta_wire_iterator<>>
                        ::fork<meta_aligned_iterator<>>
                        ::run<>;

using view_t = typename forked_pipe::type;

// ---- 视图必须是 fork 视图，两边游标类型不同 ----
static_assert(view_t::forked, "fork 之后的视图应该是 pipe_fork");
static_assert(!std::is_same_v<typename view_t::main_t,
                              typename view_t::branch_t>,
              "一条线是 wire 游标，另一条是对齐游标");

// 主线有按值解码，支线只有引用语义。
template <class C>
concept cursor_has_read = requires(C c, std::byte const* p) { c.read(p); };
template <class C>
concept cursor_has_get = requires(C c, std::byte* p) { c.get(p); };
static_assert(cursor_has_read<typename view_t::main_t>);
static_assert(cursor_has_get<typename view_t::branch_t>);

// 同一轮里两个游标指的是同一个字段类型（同一个 index 帧）。
static_assert(std::is_same_v<typename view_t::main_t::type,
                             typename view_t::branch_t::type>);

// 最后一格是 u16：wire 偏移 5，对齐偏移 8。
static_assert(view_t::main_t::value == 5);
static_assert(view_t::branch_t::value == 8);

// ---- 支链可以继续接节点：fork 之后的 all_to 接在支链上 ----
using chained_pipe = meta_pipe<source>::all_to<meta_wire_iterator<>>
                         ::fork<meta_aligned_iterator<>>
                         ::all_to<meta_ios::transform<identity_fn>>
                         ::run<>;
using chained_view = typename chained_pipe::type;
static_assert(chained_view::forked);
static_assert(cursor_has_read<typename chained_view::main_t>);
// 主线 1 个节点、支链 2 个节点；两条链共用同一个 index 帧。
static_assert(chained_view::branch_nodes == 2);

constexpr bool chained_rounds_match() {
  std::size_t main_rounds = 0;
  std::size_t branch_rounds = 0;
  chained_pipe::for_each([&]<class Stream>(Stream) {
    ++main_rounds;
    ++branch_rounds;   // 同一轮回调：两条链共用 index 帧
  });
  return main_rounds == branch_rounds && main_rounds >= 3;
}
static_assert(chained_rounds_match());

struct latest_type {
  template <class Input>
    requires (!meta_objects::no_arguments<Input>)
  using initialize = Input;
  template <class Previous, class Input>
  using apply = Input;
};

using projected_receiver = meta_objects::meta_ret_object<
    latest_type, meta_quote::unary<std::type_identity>>;
using projected_pipe = meta_pipe<source>::all_to<projected_receiver>
    ::fork<projected_receiver>::run<>;
using projected_view = typename projected_pipe::type;
static_assert(std::is_same_v<projected_view::main_t, std::type_identity<u16>>);
static_assert(std::is_same_v<projected_view::branch_t, std::type_identity<u16>>);
static_assert(std::is_same_v<decltype(projected_view{}.main()), projected_view::main_t>);
static_assert(std::is_same_v<decltype(projected_view{}.branch()), projected_view::branch_t>);

constexpr bool projected_rounds_match() {
  std::size_t rounds = 0;
  projected_pipe::for_each([&](auto view) {
    using expected = std::type_identity<exp_utilities::exp_select<view.index(),
        exp_utilities::exp_list<u8, u32, u16>>>;
    static_assert(std::is_same_v<decltype(view.main()), expected>);
    static_assert(std::is_same_v<decltype(view.branch()), expected>);
    ++rounds;
  });
  return rounds == 3;
}
static_assert(projected_rounds_match());

using unforked_projected = typename meta_pipe<source>
    ::all_to<projected_receiver>::run<>::type;
template <class View>
concept has_branch = requires(View view) { view.branch(); };
static_assert(!unforked_projected::forked);
static_assert(!has_branch<unforked_projected>);
static_assert(std::is_same_v<unforked_projected::branch_t, void>);
static_assert(std::is_same_v<decltype(unforked_projected{}.main()),
                             std::type_identity<u16>>);
static_assert(std::is_same_v<unforked_projected::to_t, u16>);

struct preserve_flags {
  template <class Flags, meta_objects::meta_object_t Object>
  using apply = Flags;
};
using observer = meta_objects::meta_states_object<
    meta_objects::u64{7}, preserve_flags>;
using timed_receiver = meta_objects::meta_timer_object<
    8, latest_type, always_fn<std::false_type>>;
using protocol_pipe = meta_pipe<source>::all_to<observer>
    ::fork<timed_receiver>::run<>;
using protocol_view = typename protocol_pipe::type;
static_assert(std::is_same_v<decltype(protocol_view{}.main()),
                             meta_objects::meta_produce_t<observer>>);
static_assert(std::is_same_v<decltype(protocol_view{}.branch()), u16>);
static_assert([] {
  std::size_t rounds = 0;
  protocol_pipe::for_each([&](auto view) {
    static_assert(std::is_same_v<decltype(view.main()),
                                 meta_objects::meta_produce_t<observer>>);
    static_assert(std::is_same_v<decltype(view.branch()),
        exp_utilities::exp_select<view.index(),
                                 exp_utilities::exp_list<u8, u32, u16>>>);
    ++rounds;
  });
  return rounds == 3;
}());

// A main that closes the master gate up front: no round ever runs.
struct stopped_main {
  template <meta_core64::u64 Bitmap, class Out>
  static constexpr bool cont = false;
};
using pending_view = typename meta_pipe<source>::all_to<projected_receiver>
    ::fork<projected_receiver>::run<void, void, main_con<stopped_main>>::type;
static_assert(std::is_same_v<decltype(pending_view{}.main()),
                             meta_objects::meta_uninitialized>);
static_assert(std::is_same_v<decltype(pending_view{}.branch()),
                             meta_objects::meta_uninitialized>);

// ---- 运行时：一轮里 wire 读、aligned 写 ----
struct buffers {
  // 线格式：u8@0, u32@1..5, u16@5..7（packed 大端）
  std::array<std::byte, 8> wire{
      std::byte{0x12},
      std::byte{0xDE}, std::byte{0xAD}, std::byte{0xBE}, std::byte{0xEF},
      std::byte{0x56}, std::byte{0x78},
      std::byte{0x00},
  };
  // 原生布局：u8@0, u32@4..8, u16@8..10
  std::array<std::byte, 16> native{};
};

bool run_pipe() {
  buffers b{};
  std::size_t rounds = 0;

  forked_pipe::for_each([&]<class Stream>(Stream s) {
    using wire_cursor = typename Stream::main_t;
    using native_cursor = typename Stream::branch_t;
    using field = typename wire_cursor::type;

    // 两边偏移不同、字段类型相同、轮次相同（同一个 index 帧）。
    static_assert(!std::is_same_v<wire_cursor, native_cursor>);
    static_assert(std::is_same_v<field, typename native_cursor::type>);

    // wire：按值解码；native：就地构造。
    s.branch().emplace(b.native.data(), s.main().read(b.wire.data()));
    ++rounds;
  });

  // 结果核对：原生缓冲里必须是解出来的本机值。
  using native_layout =
      type_safe_aligned::type_safe_aligned_range<0, u8, u32, u16>;
  native_layout view{b.native.data()};
  auto* base = b.native.data();
  bool const values_ok =
      type_safe_aligned::slot_at<0>(view).get(base) == u8{0x12} &&
      type_safe_aligned::slot_at<1>(view).get(base) == u32{0xDEAD'BEEF} &&
      type_safe_aligned::slot_at<2>(view).get(base) == u16{0x5678};

  return rounds >= 3 && values_ok;
}

}  // namespace fork_tests

int main() {
  bool const ok = fork_tests::run_pipe();
  std::cout << (ok ? "pipe fork ok" : "pipe fork FAILED") << '\n';
  return ok ? 0 : 1;
}
