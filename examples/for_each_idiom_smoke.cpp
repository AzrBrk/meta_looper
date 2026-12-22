// for_each / for_each_forward / for_each_void 的**业务逻辑**写法。
//
// 这三者的定位是"运行期回调接口"：轮次在编译期展开，但每一轮的回调体就是普通
// 运行期代码。业务逻辑写在回调里，用 stream.index() 拿本轮槽位号、
// stream.to_t 拿本轮类型；不要把逻辑搬进类型系统（不要先 collect 成 exp_list、
// 再在外面用 lambda 包 / 折叠语句一次性展开）。
//
// 自检：删掉类型层的展开、只留回调体，逻辑仍然完整 —— 那展开就是多余的。
#include "meta_ios.hpp"
#include "meta_states.hpp"
#include "meta_stream_control.hpp"
#include "type_safe_aligned_iterator.hpp"

#include <cassert>
#include <cstdio>

namespace for_each_idiom {
using namespace meta_states;
using namespace meta_iostream;
using namespace meta_ios;

// ---- 1) for_each_forward：一批运行期输入，每轮消耗一个，回调里直接做业务 ----
// 校验 + 加权累加 + 跳过坏数据，全是普通运行期语句；槽位号是编译期常量，
// 但不需要为它生成下标类型。
std::uint32_t weighted_sum() {
  std::uint32_t sum = 0;
  int rejected = 0;

  using loop = run<stream_states_co<>, meta_ios::transform<identity_fn>, index_sequence_istream<5>>;
  loop::for_each_forward(
      [&](auto stream, std::uint32_t v) {
        constexpr std::size_t slot = stream.index();  // 本轮槽位号（编译期）
        if (v == 0) {                                 // 普通运行期分支
          ++rejected;
          return;
        }
        sum += v * static_cast<std::uint32_t>(slot + 1);  // 直接算
      },
      3u, 0u, 5u, 7u, 0u);

  assert(rejected == 2);
  return sum;  // 3*1 + 5*3 + 7*4 = 46
}

// ---- 2) for_each_void：遍历对齐槽，回调里直接读写这一格 ----
// 不需要把槽类型收集成列表，也不需要为每个类型生成一个 lambda。
std::uint32_t sum_range(std::byte const* data) {
  using range = type_safe_aligned::type_safe_aligned_range<0, std::uint8_t,
                                                           std::uint16_t,
                                                           std::uint32_t>;
  using walk = stream_run<range::generator>;

  std::uint32_t total = 0;
  walk::for_each_void([&](auto stream) {
    auto cursor = stream.object();
    auto&& slot = cursor.get(data);  // 本轮槽引用，原生表示
    total += static_cast<std::uint32_t>(slot);
  });
  return total;
}

// ---- 3) for_each：整包实参每轮都在，返回值按 looper 的规则处理 ----
// 这里用它"边遍历边判定是否提前停"：最后一轮返回 stop_t，后面的轮次不执行。
int count_until_limit() {
  int calls = 0;
  using loop = run<stream_states_co<>, meta_ios::transform<identity_fn>, index_sequence_istream<16>>;
  loop::for_each([&](auto stream) {
    ++calls;
    // 每轮是独立实例，所以两行的返回类型可以不同；判定用 consteval 的槽位号。
    if constexpr (stream.index() == 4) return meta_states::stop_t{};
    else return meta_states::yield_t{};
  });
  return calls;
}

int run() {
  assert(weighted_sum() == 46u);

  std::array<std::byte, 7> buf{};
  type_safe_aligned::type_safe_aligned_range<0, std::uint8_t, std::uint16_t,
                                             std::uint32_t>
      range{buf.data()};
  type_safe_aligned::initialize(range, std::uint8_t{1}, std::uint16_t{2},
                                std::uint32_t{3});
  assert(sum_range(buf.data()) == 6u);
  type_safe_aligned::destroy_range(range);

  assert(count_until_limit() == 5);
  std::printf("for_each idiom ok\n");
  return 0;
}
}  // namespace for_each_idiom

int main() { return for_each_idiom::run(); }
