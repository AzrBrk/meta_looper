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

#include <bit>
#include <iostream>
#include <type_traits>

using namespace meta_iostream;
using namespace meta_ios;
using namespace meta_loop64;
using namespace meta_core64;
using namespace meta_objects;
using namespace meta_stream64;

// Create a struct with fields stored into looper window memory.
template<std::size_t align, auto... args>
struct create_structure {
    static_assert(align >= 1 && std::has_single_bit(align),
                  "align must be a power of two");
    static constexpr std::size_t field_count = sizeof...(args);
    static_assert(field_count >= 1, "structure needs at least one field");
    static constexpr std::size_t memory_count = 32;
    static constexpr u64 memory[memory_count] = {};

    template<u8 W, u64 L, u64 U, meta_object_t obj, u64 Memory>
    static constexpr u64 value = [] {
        constexpr u16 pos = lw::pos_v(L);
        if constexpr (W == 3 && pos < field_count) {
            using field_type = typename meta_produce_t<obj>::type;
            constexpr std::size_t off = meta_produce_t<obj>::value;
            constexpr std::size_t end = meta_produce_t<obj>::advance_t::value;
            static_assert(end <= memory_count * sizeof(u64),
                          "structure exceeds window memory capacity");
            constexpr std::size_t byte_count = sizeof(field_type);
            if constexpr (!lw::ext_v(L)) {
                return ops::mem_sel(
                    U, static_cast<u8>(off / sizeof(u64)), true);
            } else {
                constexpr std::size_t initial_fuel =
                    static_cast<std::size_t>(lw::fuel_mask >> lw::fuel_shift);
                constexpr std::size_t op_index =
                    initial_fuel - static_cast<std::size_t>(lw::fuel_v(L));
                static_assert(op_index < byte_count * 2,
                              "unexpected EXT chain depth");
                constexpr std::size_t byte_index = op_index / 2;
                constexpr std::size_t abs_byte = off + byte_index;
                constexpr u8 segment =
                    static_cast<u8>(abs_byte / sizeof(u64));
                constexpr u8 byte_offset =
                    static_cast<u8>(abs_byte % sizeof(u64));
                if constexpr ((op_index % 2) == 0) {
                    return ops::mem_sel(U, segment, true);
                } else {
                    constexpr bool more = (op_index + 1) < byte_count * 2;
                    return ops::mem_set(U, segment, byte_offset,
                                        isa::mem_width::bits8, more);
                }
            }
        } else {
            return meta_stream64::ops::gates(U, gates::defaults);
        }
    }();

    template<u8 W, u64 L, u64 U, meta_object_t obj, u64 Memory>
    static constexpr u64 memory_value = [] {
        constexpr u16 pos = lw::pos_v(L);
        if constexpr (pos < field_count) {
            using field_type = typename meta_produce_t<obj>::type;
            constexpr std::size_t initial_fuel =
                static_cast<std::size_t>(lw::fuel_mask >> lw::fuel_shift);
            constexpr std::size_t op_index =
                initial_fuel - static_cast<std::size_t>(lw::fuel_v(L));
            constexpr std::size_t byte_index = op_index / 2;
            if constexpr (lw::ext_v(L) && byte_index < sizeof(field_type)) {
                constexpr u64 written =
                    static_cast<u64>(meta_states::args_at<pos>(args...));
                return (written >> (byte_index * 8)) & 0xFF;
            } else {
                return u64{0};
            }
        } else {
            return u64{0};
        }
    }();
};

template<std::size_t align, auto... args>
using structure_loop = stream_run<
    meta_aligned_iterator<align>,
    meta_istream_list<decltype(args)...>,
    stream_states_co<create_structure<align, args...>>>;

template<std::size_t align, auto... args>
using structure_result = typename structure_loop<align, args...>::type;

int main() {
    using creation_loop = structure_loop<4, 0x12, 0x34, 0x56>;

    using final_state = typename creation_loop::type;
    static_assert(final_state::memory_bank.segments[0] ==
                  (u64{0x34} << 32 | u64{0x12}));
    static_assert(final_state::memory_bank.segments[1] == 0x56);
    static_assert(final_state::memory_bank.segments[2] == 0);

    using mixed = structure_result<4, 10, 'k', 20>;
    static_assert(mixed::memory_bank.segments[0] ==
                  (u64{0x6B} << 32 | u64{0x0A}));
    static_assert(mixed::memory_bank.segments[1] == 0x14);
    static_assert(mixed::memory_bank.segments[2] == 0);

    using align8 = structure_result<8, 10, 'k', 20>;
    static_assert(align8::memory_bank.segments[0] == 0x0A);
    static_assert(align8::memory_bank.segments[1] == 0x6B);
    static_assert(align8::memory_bank.segments[2] == 0x14);

    using align2 = structure_result<2, 10, 'k', 20>;
    static_assert(align2::memory_bank.segments[0] ==
                  (u64{0x14} << 48 | u64{0x6B} << 32 | u64{0x0A}));
    static_assert(align2::memory_bank.segments[1] == 0);

    creation_loop::for_each(
        [](auto s) {
            constexpr auto bank = decltype(s)::memory_bank;
            constexpr auto memory = decltype(s)::memory;
            std::cout << "segments = [0x" << std::hex << bank.segments[0]
                      << ", 0x" << bank.segments[1]
                      << ", 0x" << bank.segments[2] << "], selected = "
                      << std::dec << static_cast<int>(memory.selected) << '\n';
        });
}