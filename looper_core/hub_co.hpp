#pragma once

// ============================================================================
// hub_co: the bus as its own MSO, connecting MSO ports only.
//
// PORTS ARE MSOs. They exchange flags; nothing else. `Gen`/`Rec` are
// meta_object_t (not necessarily MSO) and their type-level operations
// (advance / initialize / receive) belong to the looper's primitives
// (loop_actions::gen_action / rec_action). The hub never drives them.
//
// Port ids (3 bits, binary):
//   0 = UFCO        1 = stream_cond        2 = user_cond        3..7 reserved
//
// hub flags (u64 = four 16-bit registers, bits not types):
//   h0: dst[2:0] | src[5:3] | op[7:6] | status[11:8]
//       op: 00 undefined, 01 copy (read src[from], write dst[dest])
//       status: bit0 done, bit1 err_port, bit2 err_reg
//   h1: from_reg[1:0] | dest_reg[3:2]
//   h2: pc
//   h3: reserved (phase / nesting)
//
// A command moves one 16-bit register between two MSO ports. No payload
// register: from/dest are the whole payload. The executor does the single
// type replacement (meta_set on the destination MSO).
// ============================================================================

#include "meta_isa32_v2.hpp"
#include "meta_objects.hpp"

namespace hub {

using namespace meta_isa32;

// ===== ports (MSO ids) =====
namespace port {
inline constexpr u8 ufco   = 0b001;
inline constexpr u8 stream = 0b010;
inline constexpr u8 user   = 0b100;
}  // namespace port

// ===== ops =====
namespace op {
inline constexpr u8 undefined = 0;
inline constexpr u8 copy      = 1;
}  // namespace op

// ===== status bits =====
namespace st {
inline constexpr u16 done    = u16{1} << 0;
inline constexpr u16 err_port = u16{1} << 1;
inline constexpr u16 err_reg  = u16{1} << 2;
}  // namespace st

// ===== h0..h3 access =====
constexpr u8 h_dst(u64 hub) noexcept { return static_cast<u8>(hub & 7u); }
constexpr u8 h_src(u64 hub) noexcept { return static_cast<u8>((hub >> 3) & 7u); }
constexpr u8 h_op(u64 hub) noexcept { return static_cast<u8>((hub >> 6) & 3u); }
constexpr u16 h_status(u64 hub) noexcept { return static_cast<u16>((hub >> 8) & 0xFu); }
constexpr u8 h_from(u64 hub) noexcept { return static_cast<u8>((hub >> 16) & 3u); }
constexpr u8 h_dest(u64 hub) noexcept { return static_cast<u8>((hub >> 18) & 3u); }
constexpr u16 h_pc(u64 hub) noexcept { return static_cast<u16>(hub >> 32); }

constexpr u64 h_cmd(u8 dst, u8 src, u8 op_code, u8 from, u8 dest, u16 pc,
                    u16 status = 0) noexcept {
  return (u64{dst} & 7u) | ((u64{src} & 7u) << 3) | ((u64{op_code} & 3u) << 6) |
         ((u64{status} & 0xFu) << 8) | ((u64{from} & 3u) << 16) |
         ((u64{dest} & 3u) << 18) | (u64{pc} << 32);
}

// ===== transfer: one 16-bit register between two MSO ports =====
template <class P0, class P1, class P2>
struct ports {
  using p0 = P0;
  using p1 = P1;
  using p2 = P2;
};

template <u8 Id, class Ports>
struct at;
template <class Ports>
struct at<port::ufco, Ports> { using type = typename Ports::p0; };
template <class Ports>
struct at<port::stream, Ports> { using type = typename Ports::p1; };
template <class Ports>
struct at<port::user, Ports> { using type = typename Ports::p2; };
template <u8 Id, class Ports>
using at_t = typename at<Id, Ports>::type;

template <u64 Hub, class Ports>
struct transfer {
  static constexpr u8 dst_id = h_dst(Hub);
  static constexpr u8 src_id = h_src(Hub);
  static constexpr u8 from = h_from(Hub);
  static constexpr u8 dest = h_dest(Hub);

  using src_t = at_t<src_id, Ports>;
  using dst_t = at_t<dst_id, Ports>;
  static constexpr u16 moved = read_reg(src_t::flags::value, from);

  // Same port: read then write the same file.
  using same_t = typename dst_t::template meta_set<meta_objects::flags_operator<
      write_reg(dst_t::flags::value, dest, moved)>>;

  using new_p0 = select_if_t<dst_id == port::ufco, always_fn<same_t>,
                             always_fn<typename Ports::p0>>;
  using new_p1 = select_if_t<dst_id == port::stream, always_fn<same_t>,
                             always_fn<typename Ports::p1>>;
  using new_p2 = select_if_t<dst_id == port::user, always_fn<same_t>,
                             always_fn<typename Ports::p2>>;

  using ports_t = ports<new_p0, new_p1, new_p2>;
};

}  // namespace hub
