#include "type_safe_aligned_iterator.hpp"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iostream>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>

using namespace type_safe_aligned;

namespace type_safe_tests {

using aligned_grandchild = type_safe_aligned_range<4, int, char>;
using aligned_child = type_safe_aligned_range<16, aligned_grandchild, char>;

struct aligned_filter {
  template <meta_states::u8 Window, meta_states::u64 L, meta_states::u64 U,
            meta_objects::meta_object_t Obj>
  static constexpr meta_states::u64 value = [] {
    using namespace meta_core64;
    namespace ops = meta_stream64::ops;
    if constexpr (Window == 2 && lw::pos_v(L) == 1) {
      return ops::delay_gates(U, 3, gates::defaults & ~gates::obs, false, false);
    } else {
      return ops::yield(U);
    }
  }();
};

void test_aligned_generator() {
  using range = type_safe_aligned_range<0, char, aligned_child, short, char, int>;
  using walk = meta_ios::stream_run<range::generator>;
  alignas(range::alignment) std::byte data[range::bytes];
  range r{data};
  type_safe_aligned::initialize(r, 'a', 10, 'b', 'd', short{20}, 'c', 30);
  std::size_t count = 0;
  walk::for_each_void([&](auto stream) {
    constexpr std::size_t offsets[]{0, 16, 20, 32, 48, 50, 52};
    constexpr std::size_t alignments[]{1, 4, 4, 16, 2, 1, 4};
    constexpr int values[]{'a', 10, 'b', 'd', 20, 'c', 30};
    constexpr auto i = stream.index();
    auto cursor = stream.object();
    using position = decltype(cursor);
    using result = meta_produce_t<typename decltype(stream)::to>;
    using leaves = exp_list<char, int, char, char, short, char, int>;
    static_assert(std::same_as<typename result::type, exp_select<i, leaves>>);
    static_assert(position::value == offsets[i] && result::value == offsets[i]);
    static_assert(position::align == alignments[i] && result::align == alignments[i]);
    assert(cursor.get(data) == values[i]);
    ++count;
  });
  assert(count == 7);

  count = 0;
  meta_ios::stream_run<range::slot_generator>::for_each_void([&](auto stream) {
    if constexpr (stream.index() == 1) {
      auto child = stream.object().get(data);
      static_assert(std::same_as<decltype(child), aligned_child>);
      assert(child.template get<0>().template get<0>() == 10);
    }
    ++count;
  });
  assert(count == 5);
  type_safe_aligned::destroy_range(r);

  using packed_range = type_safe_aligned_range<4, char, aligned_child, short, char, int>;
  using filtered = meta_states::run<stream_states_co<aligned_filter>, meta_iterator,
                                    packed_range::generator>;
  count = 0;
  filtered::for_each_void([&](auto stream) {
    constexpr std::size_t offsets[]{0, 16, 20, 32, 48, 52, 56};
    constexpr std::size_t alignments[]{4, 4, 4, 16, 4, 4, 4};
    constexpr auto i = stream.index();
    using cursor = decltype(stream.object());
    static_assert(std::same_as<cursor, typename decltype(stream)::cache>);
    static_assert(i != 1);
    static_assert(cursor::value == offsets[i] && cursor::align == alignments[i]);
    ++count;
  });
  assert(count == 6);
}

struct alignas(32) big_align {
  std::string s;
  double d;
};

// 用于验证 initialize 的异常清理：存活计数必须回到 0。
struct tracked {
  static inline int alive = 0;
  static inline int destroyed = 0;

  int v;
  explicit tracked(int x) : v{x} { ++alive; }
  tracked(tracked const& o) : v{o.v} { ++alive; }
  tracked(tracked&& o) noexcept : v{o.v} { ++alive; }
  ~tracked() {
    --alive;
    ++destroyed;
  }
};

struct boom {
  // 不用 explicit：seek_to::emplace 按目标类型取参，initialize 传的是用户给的实参。
  boom(int) { throw std::runtime_error("boom"); }
};

struct no_throw_slot {
  static inline int constructed = 0;
  static inline int destroyed = 0;
  int value;

  explicit no_throw_slot(int n) noexcept : value(n) { ++constructed; }
  no_throw_slot(no_throw_slot const&) = delete;
  ~no_throw_slot() noexcept { destroyed = destroyed * 10 + value; }
};

struct throwing_destructor {
  ~throwing_destructor() noexcept(false) {}
};

template <class Range>
concept accepts_int_in_expected = requires(std::span<std::byte> buffer) {
  { Range::try_initialize(buffer, 1) } noexcept;
};

template <class Range>
concept destroys_in_expected = requires(Range const& range) {
  { try_destroy_range(range) } noexcept;
};

static_assert(accepts_int_in_expected<type_safe_aligned_range<0, no_throw_slot>>);
static_assert(!accepts_int_in_expected<type_safe_aligned_range<0, boom>>);
static_assert(!destroys_in_expected<type_safe_aligned_range<0, throwing_destructor>>);

bool test_expected_range() {
  using range_t = type_safe_aligned_range<0, no_throw_slot, double, no_throw_slot>;
  alignas(double) alignas(no_throw_slot) std::byte storage[range_t::bytes + 1]{};
  no_throw_slot::constructed = 0;
  no_throw_slot::destroyed = 0;

  auto short_buffer = range_t::try_initialize(
      std::span{storage}.first(range_t::bytes - 1), 1, 2.0, 3);
  auto misaligned = range_t::try_initialize(std::span{storage}.subspan(1), 1, 2.0, 3);
  auto empty = range_t::try_view({});
  if (short_buffer || short_buffer.error() != range_error::insufficient_storage ||
      misaligned || misaligned.error() != range_error::misaligned_storage ||
      empty || empty.error() != range_error::null_pointer ||
      no_throw_slot::constructed != 0) return false;

  range_t null_view{nullptr};
  auto null_slot = null_view.try_at<double>(1);
  auto null_destroy = try_destroy_range(null_view);
  if (null_slot || null_slot.error() != range_error::null_pointer ||
      null_destroy || null_destroy.error() != range_error::null_pointer) return false;

  auto range = range_t::try_initialize(std::span{storage}.first(range_t::bytes), 1, 2.0, 3);
  if (!range) return false;
  auto first = range->try_at<no_throw_slot>(0);
  auto last = range->try_at<no_throw_slot const>(2);
  auto wrong_type = range->try_at<double>(0);
  auto out_of_bounds = range->try_at<double>(range_t::size());
  const bool access_ok = first && (*first)->value == 1 && last && (*last)->value == 3 &&
      !wrong_type && wrong_type.error() == range_error::type_not_safe &&
      !out_of_bounds && out_of_bounds.error() == range_error::index_exceed;
  const auto destroyed = try_destroy_range(*range);
  if (!access_ok || !destroyed || no_throw_slot::destroyed != 31) return false;

  using packed_t = type_safe_aligned_range<1, char, int>;
  alignas(int) std::byte packed[packed_t::bytes + alignof(int) - 1]{};
  auto unaligned_packed = packed_t::try_view(packed);
  auto aligned_packed = packed_t::try_view(std::span{packed}.subspan(alignof(int) - 1));
  return !unaligned_packed && unaligned_packed.error() == range_error::misaligned_storage &&
      aligned_packed.has_value();
}

void test_nested_range() {
  using inner = type_safe_aligned_range<8, int, double>;
  using middle = type_safe_aligned_range<2, char, inner, short>;
  using outer = type_safe_aligned_range<4, int, middle, char, inner, int>;
  static_assert(outer::alignment == 8 && outer::bytes == 72);
  static_assert(slot_cursor_t<1, outer>::value == 8);
  static_assert(slot_cursor_t<1, middle>::value == 8);
  static_assert(slot_cursor_t<3, outer>::value == 48);
  static_assert(std::same_as<decltype(std::declval<outer>().get<1>()), middle>);
  static_assert(std::same_as<decltype(std::declval<outer>().get<0>()), int&>);

  alignas(outer::alignment) std::byte storage[outer::bytes + 4]{};
  outer range{storage};
  type_safe_aligned::initialize(range, 1, 'a', 10, 2.33, short{4}, 'b', 20, 5.5, 2);
  auto [first, mid, letter, other, last] = range;
  assert(first == 1 && mid.get<0>() == 'a' && mid.get<2>() == 4);
  assert(mid.get<1>().get<0>() == 10 && mid.get<1>().get<1>() == 2.33);
  assert(letter == 'b' && other.get<0>() == 20 && other.get<1>() == 5.5 && last == 2);
  auto forward = range.begin();
  ++forward;
  auto child = (*forward).as<middle>().get<1>();
  assert(child.data() == storage + 16);
  child.get<0>() = 11;
  assert(range.get<1>().get<1>().get<0>() == 11);
  auto reverse = range.rbegin();
  ++reverse;
  assert((*reverse).as<inner>().data() == storage + 48);
  assert(range.at<inner>(3).data() == range[3].as<inner>().data());
  assert(!range[1].safe<inner>());
  auto checked_child = range.try_at<inner>(3);
  assert(checked_child && checked_child->data() == storage + 48);
  auto wrong_child = range.try_at<inner>(1);
  assert(!wrong_child && wrong_child.error() == range_error::type_not_safe);
  destroy_range(range);

  auto misaligned = outer::try_initialize(std::span{storage}.subspan(4),
      1, 'a', 10, 2.33, short{4}, 'b', 20, 5.5, 2);
  assert(!misaligned && misaligned.error() == range_error::misaligned_storage);
  auto checked = outer::try_initialize(storage,
      1, 'a', 10, 2.33, short{4}, 'b', 20, 5.5, 2);
  assert(checked && checked->get<3>().get<0>() == 20);
  const auto destroyed = try_destroy_range(*checked);
  assert(destroyed);
}

void test_nested_lifetime() {
  using child = type_safe_aligned_range<8, no_throw_slot, no_throw_slot>;
  using failing_child = type_safe_aligned_range<8, no_throw_slot, boom>;
  using outer = type_safe_aligned_range<0, no_throw_slot, child, failing_child, no_throw_slot>;
  alignas(outer::alignment) std::byte storage[outer::bytes]{};
  no_throw_slot::constructed = 0;
  no_throw_slot::destroyed = 0;
  bool threw = false;
  try {
    type_safe_aligned::initialize(outer{storage}, 1, 2, 3, 4, 0, 5);
  } catch (std::runtime_error const&) {
    threw = true;
  }
  assert(threw && no_throw_slot::constructed == 4 && no_throw_slot::destroyed == 4321);

  using complete = type_safe_aligned_range<0, no_throw_slot, child>;
  alignas(complete::alignment) std::byte complete_storage[complete::bytes]{};
  no_throw_slot::constructed = 0;
  no_throw_slot::destroyed = 0;
  auto checked = complete::try_initialize(complete_storage, 1, 2, 3);
  assert(checked && no_throw_slot::constructed == 3);
  auto it = checked->rbegin();
  it.destroy();
  assert(no_throw_slot::destroyed == 32);
  ++it;
  it.destroy();
  assert(no_throw_slot::destroyed == 321);
}

using array3 = std::uint16_t[3];
static_assert(field_size<0, std::uint8_t, array3, std::uint32_t>() == 12);

bool test_array_slots() {
  using range = type_safe_aligned_range<0, std::uint8_t, array3, std::uint32_t>;
  alignas(range::alignment) std::byte storage[range::bytes]{};
  auto checked = range::try_initialize(
      storage, std::uint8_t{7}, array3{1, 2, 3}, std::uint32_t{9});
  if (!checked) return false;
  auto& r = *checked;
  static_assert(std::is_same_v<decltype(r.template get<1>()), array3&>);
  array3& a = r.get<1>();
  if (a[0] != 1 || a[2] != 3) return false;
  r.at<array3>(1)[1] = 20;
  if (r.get<1>()[1] != 20) return false;
  auto p = r.try_at<array3>(1);
  if (!p) return false;
  array3* ptr = *p;
  if ((*ptr)[1] != 20) return false;

  auto proxy = r[1];
  proxy = array3{4, 5, 6};
  if (r.get<1>()[2] != 6) return false;
  proxy.emplace(array3{7, 8, 9});
  if (r.get<1>()[0] != 7) return false;
  std::ostringstream os;
  os << proxy;
  if (os.str() != "7 8 9") return false;

  using inner = type_safe_aligned_range<0, array3, std::uint16_t>;
  using outer = type_safe_aligned_range<0, std::uint8_t, inner>;
  alignas(outer::alignment) std::byte nested_storage[outer::bytes]{};
  auto nested = outer::try_initialize(
      nested_storage, std::uint8_t{1}, array3{10, 20, 30}, std::uint16_t{40});
  if (!nested || nested->get<1>().get<0>()[1] != 20) return false;
  if (!try_destroy_range(*nested)) return false;
  return static_cast<bool>(try_destroy_range(r));
}

// 布局：int@0, double@8, char@16，总大小按最大对齐（double=8）收尾 -> 24。
static_assert(field_size<0, int, double, char>() == 24);
static_assert(field_size<0, char>() == 1);
static_assert(field_size<0, double, char>() == 16);
static_assert(field_size<0, char, int, double, big_align>() ==
              ((32 + sizeof(big_align) + 31) / 32) * 32);  // 32 = big_align 的对齐

// Alignment 参数：0 = 按 alignof（内存布局，带 padding），2 的幂 = 统一边界。
// 1 = packed（线上/文件格式）：char 1 + int 4 + double 8 = 13，没有 padding。
static_assert(field_size<1, char, int, double>() == 13);
static_assert(field_size<2, char, int, double>() == 14);  // int/double 的对齐降到 2
static_assert(field_size<4, char, int, double>() == 16);  // double 的对齐降到 4

// 引用归一化：模板里写 T& / T const&，布局按 std::reference_wrapper 算。
static_assert(std::is_same_v<stored_type_t<int&>, std::reference_wrapper<int>>);
static_assert(std::is_same_v<stored_type_t<int const&>,
                             std::reference_wrapper<int const>>);
static_assert(std::is_same_v<stored_type_t<double>, double>);
static_assert(field_size<0, int&, double const&>() == 2 * sizeof(void*));

// 最大对齐：现在是纯值 fold（larger_alignment_calculator 已随旧 looper 退役）。
static_assert(max_alignof_v<char, int, double, big_align> == alignof(big_align));

// type_mask：重复类型也要有正确的位（两 u64 的 low/high）。
static_assert(type_mask_series<int, int, double, int, char>.low == 0b101);
static_assert(type_mask_series<double, int, double, int, char>.low == 0b010);
static_assert(type_mask_series<char, int, double, int, char>.low == 0b1000);
static_assert(type_mask_series<std::string, int, std::string, char>.low == 0b010);

// 槽位判据的 cv 方向：加 const 放行（& -> const&），去 const 拒绝。
static_assert(type_mask_series<int const, int, double, const int>.low == 0b101);
static_assert(type_mask_series<int, int, double, const int>.low == 0b001);
static_assert(is_slot_convertible<int const, int>);
static_assert(is_slot_convertible<int const&, int>);
static_assert(!is_slot_convertible<int, int const>);
static_assert(!is_slot_convertible<int&, int const>);

// 128 位位图：旧版 64 类型上限已去掉，第 100 个类型也能命中。
template <std::size_t... I>
constexpr auto wide_mask(std::index_sequence<I...>) {
  return type_mask_series<std::integral_constant<std::size_t, 100>,
                          std::integral_constant<std::size_t, I>...>;
}
static_assert(wide_mask(std::make_index_sequence<128>{}).low == 0);
static_assert(wide_mask(std::make_index_sequence<128>{}).high ==
              (std::uint64_t{1} << 36));

// 偏移列表（与 pipe 的静态断言互相印证）。
using offsets = aligned_offset_stream<0, int, double, char>;
static_assert(exp_utilities::exp_size<offsets> == 3);

bool run() {
  bool ok = true;

  // ---- 构造 / 取用 / 输出 ----
  alignas(big_align) std::byte buffer[64]{};
  using range_t = type_safe_aligned_range<0, int, double, char>;
  range_t range{buffer};
  type_safe_aligned::initialize(range, 10, 3.25, 'k');

  {
    std::ostringstream os;
    auto it = range.begin();
    os << *it;
    ++it;
    os << ' ' << *it;
    ++it;
    os << ' ' << *it;
    std::cout << "values: " << os.str() << '\n';
    ok = ok && (os.str() == "10 3.25 k");
  }

  // ---- Alignment = 1（packed）：同一套类型，没有 padding ----
  {
    std::byte packed_buf[16]{};
    type_safe_aligned_range<1, char, int, double> packed{packed_buf};
    type_safe_aligned::initialize(packed, 'x', 7, 1.5);

    auto it = packed.begin();
    ok = ok && static_cast<char&>(*it) == 'x';
    ++it;
    ok = ok && static_cast<int&>(*it) == 7;
    ++it;
    ok = ok && static_cast<double&>(*it) == 1.5;
    ++it;
    ok = ok && it == packed.end();

    // packed 布局：int 紧跟在 char 后面，从偏移 1 开始
    int raw = 0;
    std::memcpy(&raw, packed_buf + 1, sizeof(raw));
    ok = ok && raw == 7 && field_size<1, char, int, double>() == 13;
  }

  // 槽位类型校验：在 int 槽位上取 double 必须抛 type_not_safe。
  {
    auto it = range.begin();
    bool threw = false;
    try {
      (void)static_cast<double&>(*it);
    } catch (typename aligned_iterator_storage<int, double, char>::exception& e) {
      threw = e.code() ==
              aligned_iterator_storage<int, double, char>::error::type_not_safe;
    }
    ok = ok && threw;
  }

  // ---- 加 const 的读取：int 槽位可以当 const int& 用（反向不被接受）----
  {
    auto it = range.begin();
    int const& ci = static_cast<int const&>(*it);
    std::cout << "const view: " << ci << '\n';
    ok = ok && ci == 10;
  }

  // ---- 引用槽位：写 int& / double const&，值层面仍要 std::ref / std::cref ----
  {
    int a = 1;
    double d = 2.0;
    alignas(std::max_align_t) std::byte ref_buf[64]{};
    type_safe_aligned_range<0, int&, double const&> rr{ref_buf};
    type_safe_aligned::initialize(rr, std::ref(a), std::cref(d));

    auto it = rr.begin();
    static_cast<std::reference_wrapper<int>&>(*it).get() = 5;
    ++it;
    double const& back =
        static_cast<std::reference_wrapper<double const>&>(*it).get();
    std::cout << "reference slots: " << a << ' ' << back << '\n';
    ok = ok && a == 5 && back == 2.0;

    // 流运算符：代理解出来的 reference_wrapper 会隐式转回 T& 读写原对象。
    std::ostringstream os;
    auto out_it = rr.begin();
    os << *out_it;
    ++out_it;
    os << ' ' << *out_it;
    std::cout << "reference stream: " << os.str() << '\n';
    ok = ok && os.str() == "5 2";

    // 含 const 引用的类型列表不能整体 >>（const double& 槽位不可写），
    // 用单槽 range 验证写回路径：wrapper 隐式转回 int&，写的是外部对象。
    type_safe_aligned_range<0, int&> rr_write{ref_buf};
    std::istringstream is("9");
    is >> *rr_write.begin();
    std::cout << "reference read back: " << a << ' ' << d << '\n';
    ok = ok && a == 9 && d == 2.0;

    // 槽代理本身也接受引用列表：aligned_iterator_storage<int&> 与
    // aligned_iterator_storage<std::reference_wrapper<int>> 是同一套判据。
    aligned_iterator_storage<int&> proxy{ref_buf, 0};
    ok = ok && proxy.template safe<std::reference_wrapper<int>>() &&
         static_cast<std::reference_wrapper<int>&>(proxy).get() == a;

    // 均指回外部对象，析构不会消失
    for (auto rit = rr.rbegin(); rit != rr.rend(); ++rit) {
      rit.destroy();
    }
    ok = ok && a == 9;
  }

  // ---- 用受检代理写回 ----
  {
    auto it = range.begin();
    ++it;
    *it = 2.5;
    std::ostringstream os;
    os << *it;
    std::cout << "overwritten double: " << os.str() << '\n';
    ok = ok && (os.str() == "2.5");
  }

  // ---- range-for 正向遍历 ----
  {
    std::size_t count = 0;
    for (auto& slot : range) {
      (void)slot;
      ++count;
    }
    std::cout << "range-for slots: " << count << '\n';
    ok = ok && count == 3;
  }

  // ---- 反向迭代器的槽位号（在销毁之前读，保证对象仍然有效） ----
  {
    auto it = range.rbegin();
    std::ostringstream os;
    os << *it;  // 最后一个元素：char
    std::cout << "rbegin value: " << os.str() << '\n';
    ok = ok && (os.str() == "k");
  }

  // ---- 逆序销毁 ----
  {
    std::size_t destroyed = 0;
    for (auto it = range.rbegin(); it != range.rend(); ++it) {
      it.destroy();
      ++destroyed;
    }
    std::cout << "destroyed: " << destroyed << '\n';
    ok = ok && destroyed == 3;
  }

  // ---- 输入：operator>> ----
  {
    alignas(big_align) std::byte buffer2[64]{};
    type_safe_aligned_range<0, int, double, char> r2{buffer2};
    type_safe_aligned::initialize(r2, 0, 0.0, '\0');
    std::istringstream is("7 1.5 q");
    for (auto it = r2.begin(); it != r2.end(); ++it) {
      is >> *it;
    }
    bool values_ok = true;
    {
      auto it = r2.begin();
      int a = static_cast<int&>(*it);
      ++it;
      double b = static_cast<double&>(*it);
      ++it;
      char c = static_cast<char&>(*it);
      values_ok = a == 7 && b == 1.5 && c == 'q';
    }
    for (auto it = r2.rbegin(); it != r2.rend(); ++it) it.destroy();
    std::cout << "operator>> values: " << (values_ok ? "ok" : "bad") << '\n';
    ok = ok && values_ok;
  }

  // ---- 异常安全：构造中途抛异常时按逆序销毁已构造的部分 ----
  {
    alignas(64) std::byte buffer3[64]{};
    type_safe_aligned_range<0, tracked, int, boom> r3{buffer3};
    bool threw = false;
    try {
      type_safe_aligned::initialize(r3, tracked{11}, 22, 33);
    } catch (std::runtime_error const&) {
      threw = true;
    }
    ok = ok && threw && tracked::alive == 0 && tracked::destroyed > 0;
    // int 是平凡析构，无法计数；这里只验证 tracked 被清理、且没有继续构造。
    std::cout << "exception cleanup: alive=" << tracked::alive
              << " destroyed=" << tracked::destroyed << '\n';
  }

  return ok;
}

}  // namespace type_safe_tests

int main() {
  const bool legacy_ok = type_safe_tests::run();
  const bool expected_ok = type_safe_tests::test_expected_range();
  const bool array_ok = type_safe_tests::test_array_slots();
  type_safe_tests::test_nested_range();
  type_safe_tests::test_nested_lifetime();
  type_safe_tests::test_aligned_generator();
  const bool ok = legacy_ok && expected_ok && array_ok;
  std::cout << (ok ? "PASS" : "FAIL") << '\n';
  return ok ? 0 : 1;
}
