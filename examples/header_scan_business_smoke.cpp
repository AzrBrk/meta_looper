// 一个业务单元 = 一个回调。
//
// 这个例子扫描一个 IPv4 头：字段级校验、wire→host 端序转换、写回输出缓冲、
// 累加校验和、错误计数，全部在 `for_each_void` 的同一个 lambda 里闭环。
// 外面不收集、不展开、不拆 helper，也不把任何一步留给循环之后统一处理。
//
// 对比"散开"的写法（不要这样写）：
//   std::vector<std::uint16_t> tmp;
//   walk::for_each_void([&](auto s) { tmp.push_back(...); });   // 回调只搬运
//   for (auto v : tmp) { /* 真正的校验、转换、累加都在这里 */ }  // 逻辑在循环外
#include "meta_states.hpp"
#include "meta_stream_control.hpp"
#include "type_safe_aligned_iterator.hpp"

#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>

namespace header_scan {
namespace tsa = type_safe_aligned;
using namespace meta_states;
using namespace meta_iostream;
using namespace meta_ios;

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;

// IPv4 头的前 20 字节：version/ihl, tos, total_len, id, frag, ttl, proto,
// checksum, src, dst。range 只提供"逐槽的原生表示"，字节序转换由回调决定。
using header_layout = tsa::type_safe_aligned_range<0, u8, u8, u16, u16, u16,
                                                    u8, u8, u16, u32, u32>;

struct stats {
  std::uint64_t sum = 0;  // 转换后各字段的累加（示例值，不是真正的 IP checksum）
  int rejected = 0;       // 字段级校验失败数
  int fields = 0;         // 实际扫过的槽数
};

stats scan(std::byte const* in, std::byte* out) {
  stats st;
  using walk = run<stream_states_co<>, meta_iterator, header_layout::generator>;

  walk::for_each_void([&](auto stream) {
    auto cursor = stream.object();
    auto&& raw = cursor.get(in);  // 本轮字段，原生字节序
    using field = std::remove_cvref_t<decltype(raw)>;
    constexpr std::size_t slot = stream.index();  // 本轮槽位号（编译期）

    // 1) 字段级校验：就在这一轮判，不攒到外面。
    if constexpr (slot == 0) {
      if ((static_cast<unsigned>(raw) >> 4) != 4) ++st.rejected;  // version
    } else if constexpr (slot == 5) {
      if (static_cast<unsigned>(raw) == 0) ++st.rejected;         // TTL
    } else if constexpr (slot == 6) {
      auto proto = static_cast<unsigned>(raw);
      if (proto != 6 && proto != 17) ++st.rejected;               // TCP / UDP
    }

    // 2) 端序转换 + 写进输出缓冲，同样在这一轮做完。
    field value = std::byteswap(static_cast<field>(raw));
    std::memcpy(out + cursor.value, &value, sizeof value);

    // 3) 累加与计数，仍然在这一轮。
    st.sum += static_cast<std::uint64_t>(static_cast<unsigned>(value));
    ++st.fields;
  });

  return st;
}

// 一段合法的 IPv4 头（跟 wire_ipv4_smoke 用的是同一份）。
std::array<std::byte, 20> valid_header() {
  return {std::byte{0x45}, std::byte{0x00}, std::byte{0x00}, std::byte{0x3C},
          std::byte{0x1C}, std::byte{0x46}, std::byte{0x40}, std::byte{0x00},
          std::byte{0x40}, std::byte{0x06}, std::byte{0x9B}, std::byte{0x22},
          std::byte{0xC0}, std::byte{0xA8}, std::byte{0x01}, std::byte{0x01},
          std::byte{0xC0}, std::byte{0xA8}, std::byte{0x01}, std::byte{0x02}};
}

int run() {
  std::array<std::byte, 20> out{};

  // 合法头：全部字段过校验，10 个槽都扫到。
  auto ok = scan(valid_header().data(), out.data());
  assert(ok.fields == 10);
  assert(ok.rejected == 0);

  // 校验确实是逐字段在回调里做的：换掉 version(0x45→0x55)、TTL(0x40→0x00)、
  // proto(0x06→0x01)，三处都应该各记一次失败。
  auto bad_wire = valid_header();
  bad_wire[0] = std::byte{0x55};
  bad_wire[8] = std::byte{0x00};
  bad_wire[9] = std::byte{0x01};
  auto bad = scan(bad_wire.data(), out.data());
  assert(bad.fields == 10);
  assert(bad.rejected == 3);

  return 0;
}
}  // namespace header_scan

int main() { return header_scan::run(); }
