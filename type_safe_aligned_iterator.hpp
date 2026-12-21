#pragma once

// ============================================================================
// type_safe_aligned_iterator: type-safe aligned byte-buffer iterators.
//
// Ported from type_safe_aligned_iterator.hpp (meta_stream_head_only) onto meta_looper.
// The public API:
//
//   type_safe_aligned_iterator<Alignment, Ty...>         forward iterator (operator* / ++ / ==)
//   type_safe_aligned_reverse_iterator<Alignment, Ty...> reverse iterator (used by destroy)
//   type_safe_aligned_range<Alignment, Ty...>            begin/end/rbegin/rend adapter
//   aligned_iterator_storage<Ty...>                     checked proxy for a single slot
//   initialize(range, args...)                          constructs every element by layout
//   field_size<Alignment, Ty...>()                      byte size of the whole layout
//
// Alignment: 0 = each cell aligned by alignof (memory layout, the default); a given
// power of two uses that boundary for every slot (1 = packed, for wire/file formats).
//
// References: Ty... may spell T& / T const& directly; layout, masks and streams all use
// stored_type_t<Ty> (std::reference_wrapper). Nothing is wrapped at the value level:
// construction and assignment still require std::ref / std::cref.
//
// The implementation is built entirely on meta_looper:
//
//   - The slot generator advances the type stream and layout iterator together.
//     The public generator descends into child slots; top-level cursor types and
//     offsets are collected with G_FORWARD + for_each in a single-slot receiver
//     loop (the last observed round returns the accumulated result). Reverse
//     order uses forward_direction.
//   - Total size rounds the final seek_to's advance_t by the layout alignment.
//   - type_mask: a direct pack fold over const_convertible, packed into two u64 halves
//     (low = bits 0..63, high = 64..127). The old class-type 128-bit MSO bitmap is retired (D1);
//     the two-word shape keeps the 128-type limit with no class-type arithmetic.
// ============================================================================

#include <array>
#include <bit>
#include <cmath>
#include <compare>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <functional>
#include <istream>
#include <limits>
#include <memory>
#include <new>
#include <ostream>
#include <span>
#include <tuple>
#include <type_traits>
#include <utility>

#include "meta_core64.hpp"
#include "meta_states.hpp"
#include "meta_iostream.hpp"
#include "meta_stream_control.hpp"

namespace type_safe_aligned {

using namespace exp_utilities;
using namespace meta_iostream;
using namespace meta_objects;
using namespace meta_states;
using namespace meta_ios;

// ============================================================================
// 0) Reference normalization
// ============================================================================
// A reference spelled at the template level becomes std::reference_wrapper:
//   Ty&         -> std::reference_wrapper<Ty>
//   Ty const&   -> std::reference_wrapper<Ty const>
// Only the type is converted, never a value: construction and assignment still require
// the user to write std::ref / std::cref, so "this cell holds a reference" stays
// explicit. For non-reference types the mapping is the identity, hence idempotent.
// Lazily evaluated thunk (same shape as select_if_t): the branch not taken is
// never instantiated, so std::reference_wrapper is only formed for real
// references. AGENTS.md rule 3 forbids std::conditional_t here.
template <class T>
consteval auto stored_type_of() {
  if constexpr (std::is_reference_v<T>) {
    return std::type_identity<
        std::reference_wrapper<std::remove_reference_t<T>>>{};
  } else {
    return std::type_identity<T>{};
  }
}

template <class T>
using stored_type_t = typename decltype(stored_type_of<T>())::type;

template <std::size_t Alignment, class... Ty>
class type_safe_aligned_range;

template <std::size_t Alignment, class... Ty>
void destroy_range(type_safe_aligned_range<Alignment, Ty...> const&);

// ============================================================================
// 1) Layout computation
// ============================================================================

// Strictest alignment across the (stored) types: field_size rounds by this when
// Alignment == 0. A plain fold; the old larger_alignment_calculator looper is
// gone because max-align is a value, not a type (no looper needed to fold it).
template <class... Ty>
constexpr std::size_t max_alignof_v = [] {
  std::size_t result = 1;
  ((result = alignof(Ty) > result ? alignof(Ty) : result), ...);
  return result;
}();

namespace layout_details {

template <class T>
inline constexpr bool is_range = false;

template <std::size_t Alignment, class... Ty>
inline constexpr bool is_range<type_safe_aligned_range<Alignment, Ty...>> = true;

template <class T>
concept range_slot = is_range<std::remove_cv_t<T>>;

// Array slots accept the array itself (a C array cannot be constructed or
// assigned by value); construction is element-wise via the same aligned
// iterator primitive. Scalars keep their normal constructibility rules.
template <class T, class Arg>
inline constexpr bool can_emplace_slot = [] {
  if constexpr (std::is_array_v<T>) {
    using leaf = std::remove_all_extents_t<T>;
    return std::is_same_v<std::remove_cvref_t<Arg>, std::remove_cv_t<T>> &&
           std::is_constructible_v<leaf, leaf const&>;
  } else {
    return std::is_constructible_v<T, Arg>;
  }
}();

template <class T, class Arg>
inline constexpr bool nothrow_emplace_slot = [] {
  if constexpr (std::is_array_v<T>) {
    using leaf = std::remove_all_extents_t<T>;
    return std::is_same_v<std::remove_cvref_t<Arg>, std::remove_cv_t<T>> &&
           std::is_nothrow_constructible_v<leaf, leaf const&>;
  } else {
    return std::is_nothrow_constructible_v<T, Arg>;
  }
}();

// Layout-only type: no instance (and no view pointer) is stored in the buffer.
template <class T, std::size_t Align, std::size_t Bytes>
struct alignas(Align) layout_slot {
  std::byte storage[Bytes];
};

template <std::size_t Alignment, class... Ty>
struct layout_spec {
  static constexpr bool nested = (range_slot<stored_type_t<Ty>> || ...);
  static constexpr std::size_t iterator_alignment = nested ? 0 : Alignment;

  template <class T>
  struct cell {
    static auto select() {
      if constexpr (range_slot<T>) {
        return std::type_identity<layout_slot<T,
            (Alignment > T::alignment ? Alignment : T::alignment), T::bytes>>{};
      } else if constexpr (nested && Alignment != 0) {
        return std::type_identity<layout_slot<T, Alignment, sizeof(T)>>{};
      } else {
        return std::type_identity<T>{};
      }
    }
    using type = typename decltype(select())::type;
  };

  using source = meta_istream_list<typename cell<stored_type_t<Ty>>::type...>;
  using receiver = meta_aligned_iterator<iterator_alignment>;
  static constexpr std::size_t slot_count = sizeof...(Ty);
  static constexpr std::size_t alignment = iterator_alignment == 0
      ? max_alignof_v<typename cell<stored_type_t<Ty>>::type...> : Alignment;
};

template <class Seek, class Cell = typename Seek::type>
struct logical_cursor {
  using type = Seek;
};

template <class Seek, class T, std::size_t Align, std::size_t Bytes>
struct logical_cursor<Seek, layout_slot<T, Align, Bytes>> {
  struct cursor : Seek {
    using type = T;

    template <class Byte>
      requires std::same_as<std::remove_cv_t<Byte>, std::byte> &&
               (!range_slot<T> || !std::is_const_v<Byte>)
    decltype(auto) get(Byte* base) const noexcept {
      if constexpr (range_slot<T>) {
        return T{this->address_of(base)};
      } else if constexpr (std::is_const_v<Byte>) {
        return *std::launder(reinterpret_cast<T const*>(base + Seek::value));
      } else {
        return *std::launder(reinterpret_cast<T*>(base + Seek::value));
      }
    }

    // noexcept when the slot's own construction/destruction is noexcept:
    // that makes the looper callback path provably throw-free for trivial slots,
    // which is what a fiber body needs (a throw cannot cross swap_context).
    template <class Arg>
      requires (!range_slot<T> && can_emplace_slot<T, Arg>)
    void emplace(std::byte* base, Arg&& arg) const
        noexcept(nothrow_emplace_slot<T, Arg>) {
      if constexpr (std::is_array_v<T>) {
        meta_iostream::aligned_iterator_detail::seek_to<0, T>{}.emplace(
            this->address_of(base), std::forward<Arg>(arg));
      } else {
        ::new (static_cast<void*>(this->address_of(base))) T(std::forward<Arg>(arg));
      }
    }

    void destroy(std::byte* base) const
        noexcept(!range_slot<T> && std::is_nothrow_destructible_v<T>) {
      if constexpr (range_slot<T>) {
        destroy_range(get(base));
      } else if constexpr (std::is_array_v<T>) {
        meta_iostream::aligned_iterator_detail::seek_to<0, T>{}.destroy(
            this->address_of(base));
      } else {
        std::destroy_at(reinterpret_cast<T*>(this->address_of(base)));
      }
    }
  };
  using type = cursor;
};

template <class Seek>
using logical_cursor_t = typename logical_cursor<Seek>::type;

// In a receiver-only run, pack_stream::object() constructs the payload. Give
// it the same cursor interface as the result without exposing the stream state.
template <meta_ret_object_t Input, pure_meta_object_t Layout>
struct seek_position : logical_cursor_t<meta_produce_t<Layout>>, end_of_stream<false> {
  using input = Input;
  using layout = Layout;
  using cursor = logical_cursor_t<meta_produce_t<Layout>>;
};

struct seek_result {
  template <class Position>
  using apply = typename Position::cursor;
};

template <class Spec>
struct advance_layout {
 private:
  template <meta_ret_object_t Input, pure_meta_object_t Layout>
  static auto select() {
    if constexpr (eol<meta_produce_t<Input>>) {
      return std::type_identity<end_of_stream<true>>{};
    } else {
      return std::type_identity<seek_position<Input, meta_object_invoke<Layout, Input>>>{};
    }
  }

  template <end_of_stream_t Position>
  static auto advance() {
    if constexpr (Position::end) {
      return std::type_identity<Position>{};
    } else {
      return select<meta_invoke<typename Position::input>, typename Position::layout>();
    }
  }

 public:
  template <no_arguments>
  using initialize = typename decltype(
      select<meta_invoke<typename Spec::source>, typename Spec::receiver>())::type;

  template <end_of_stream_t Position, class...>
  using apply = typename decltype(advance<Position>())::type;
};

template <class Spec>
using layout_generator = meta_ret_object<advance_layout<Spec>, end_of_ret<seek_result>>;

// Layout extraction condition. G_FORWARD at post_rec publishes the cursor
// produced by this round; only the last round observes the callback, so its
// product pack is the complete slot sequence. Reverse sets forward_direction
// (GATES A8, set-only), which makes for_each prepend each product instead.
template <u16 Last, bool Reverse>
struct offset_extract_condition {
  template <u8 W, u64 L, u64 U, meta_object_t Obj>
  static constexpr u64 value = [] {
    using namespace meta_core64;
    constexpr u16 pos = lw::pos_v(L);
    constexpr u8 base = static_cast<u8>(
        pos == Last ? gates::defaults
                    : static_cast<u8>(gates::defaults & ~gates::obs));
    constexpr u8 g = static_cast<u8>(
        base | ((W == post_rec_exec) ? gates::fwd : u8{0}));
    u64 word = meta_stream64::ops::gates(U, g);
    if constexpr (Reverse)
      word = meta_stream64::ops::set_forward_direction(word);
    return word;
  }();
};

template <u16 Last, bool Reverse, class Spec>
using offset_extract_run = meta_states::run<
    meta_ios::stream_states_co<offset_extract_condition<Last, Reverse>>,
    layout_generator<Spec>>;

template <bool Reverse, class Spec>
consteval auto offset_type_identity() {
  static_assert(Spec::slot_count > 0,
                "layout extraction requires at least one slot");
  using extract =
      offset_extract_run<static_cast<u16>(Spec::slot_count - 1), Reverse, Spec>;
  return extract::for_each([](auto, auto&&... products) {
    return std::type_identity<exp_list<
        std::remove_cvref_t<decltype(products)>...>>{};
  });
}

template <bool Reverse, class Spec>
using offset_types_t =
    typename decltype(offset_type_identity<Reverse, Spec>())::type;

template <bool Reverse, class Spec>
consteval std::array<std::size_t, Spec::slot_count> offset_array() {
  static_assert(Spec::slot_count > 0,
                "layout extraction requires at least one slot");
  using extract =
      offset_extract_run<static_cast<u16>(Spec::slot_count - 1), Reverse, Spec>;
  return extract::for_each([](auto, auto&&... products) {
    static_assert(sizeof...(products) == Spec::slot_count);
    return std::array<std::size_t, Spec::slot_count>{
        std::remove_cvref_t<decltype(products)>::value...};
  });
}

template <meta_ret_object_t Slots, class Cursor, meta_object_t Child = meta_empty_o>
struct leaf_position : Cursor, end_of_stream<false> {
  using slots = Slots;
  using child = Child;
  using cursor = Cursor;
};

template <meta_ret_object_t Slots>
struct advance_leaves {
 private:
  template <meta_ret_object_t Parent, meta_ret_object_t Child>
  static auto select_child() {
    using child_cursor = meta_produce_t<Child>;
    if constexpr (eol<child_cursor>) {
      return select<meta_invoke<Parent>>();
    } else {
      using slot_cursor = meta_produce_t<Parent>;
      using cursor = meta_iostream::aligned_iterator_detail::seek_to<
          slot_cursor::value + child_cursor::value, typename child_cursor::type,
          child_cursor::align>;
      return std::type_identity<leaf_position<Parent, cursor, Child>>{};
    }
  }

  template <meta_ret_object_t Current>
  static auto select() {
    using cursor = meta_produce_t<Current>;
    if constexpr (eol<cursor>) {
      return std::type_identity<end_of_stream<true>>{};
    } else if constexpr (range_slot<typename cursor::type>) {
      using range = std::remove_cv_t<typename cursor::type>;
      return select_child<Current, meta_invoke<typename range::generator>>();
    } else {
      return std::type_identity<leaf_position<Current, cursor>>{};
    }
  }

  template <end_of_stream_t Position>
  static auto advance() {
    if constexpr (Position::end) {
      return std::type_identity<Position>{};
    } else if constexpr (meta_empty_object_t<typename Position::child>) {
      return select<meta_invoke<typename Position::slots>>();
    } else {
      return select_child<typename Position::slots, meta_invoke<typename Position::child>>();
    }
  }

 public:
  template <no_arguments>
  using initialize = typename decltype(select<meta_invoke<Slots>>())::type;

  template <end_of_stream_t Position, class...>
  using apply = typename decltype(advance<Position>())::type;
};

struct flatten_layout {
  template <meta_ret_object_t Slots>
  using apply = meta_ret_object<advance_leaves<Slots>, end_of_ret<seek_result>>;
};

template <u16 Last>
struct layout_end_condition {
  template <u8 W, u64 L, u64 U, meta_object_t Obj>
  static constexpr u64 value = [] {
    using namespace meta_core64;
    if constexpr (W == post_rec_exec && lw::pos_v(L) == Last)
      return meta_stream64::ops::stop(U);
    else
      return meta_stream64::ops::yield(U);
  }();
};

template <class Spec>
using layout_result = meta_produce_t<
    typename run<
        stream_states_co<
            layout_end_condition<static_cast<u16>(Spec::slot_count - 1)>>,
        layout_generator<Spec>>::type::to>;

template <class T, class Key = std::remove_cv_t<T>>
struct leaf_types {
  using type = exp_list<T>;
};

template <class T>
struct append_leaves {
  template <pure_meta_object_t Output>
  using apply = meta_invoke<Output, typename leaf_types<T>::type>;
};

template <class T, std::size_t Alignment, class... Ty>
struct leaf_types<T, type_safe_aligned_range<Alignment, Ty...>> {
  using type = typename decltype([] {
    if constexpr ((range_slot<stored_type_t<Ty>> || ...)) {
      return std::type_identity<meta_produce_t<meta_fold<meta_jostream<exp_list<>>,
          append_leaves<stored_type_t<Ty>>::template apply...>>>{};
    } else {
      return std::type_identity<exp_list<stored_type_t<Ty>...>>{};
    }
  }())::type;
};

template <class T>
using leaf_types_t = typename leaf_types<T>::type;

template <class T, class... Args>
inline constexpr bool nothrow_initialize = false;

template <class... Ty, class... Args>
  requires (sizeof...(Ty) == sizeof...(Args))
inline constexpr bool nothrow_initialize<exp_list<Ty...>, Args...> =
    (layout_details::nothrow_emplace_slot<Ty, Args> && ...);

template <class List>
inline constexpr bool nothrow_destroy = false;

template <class... Ty>
inline constexpr bool nothrow_destroy<exp_list<Ty...>> =
    (std::is_nothrow_destructible_v<Ty> && ...);

}  // namespace layout_details

// Byte size of the whole layout: advance past the last slot, then round by the layout boundary.
// For flat layouts, Alignment == 0 rounds by the strictest type alignment
// and Alignment != 0 rounds by that boundary. Nested slots can raise it.
// References are normalized to std::reference_wrapper first (pointer size and alignment).
template <std::size_t Alignment = 0, class... Ty>
consteval std::size_t field_size() {
  static_assert(sizeof...(Ty) > 0, "field_size requires at least one type");
  static_assert(Alignment == 0 || std::has_single_bit(Alignment),
                "field_size alignment must be 0 or a power of two");
  using spec = layout_details::layout_spec<Alignment, Ty...>;
  using end_seek = layout_details::layout_result<spec>;
  constexpr std::size_t raw_end = end_seek::advance_t::value;
  constexpr std::size_t align = spec::alignment;
  return raw_end + ((0 - raw_end) & (align - 1));
}

// ============================================================================
// 2) type_mask: the "slot usable as T" bitmap, as two u64 words
// ============================================================================
//
// Bit i is 1 iff Ty[i] is usable as T (identical, or equal after adding const).
// The bitmap used to be a class-type 128-bit value accumulated through an MSO looper;
// that carrier is retired (D1), so it is now two plain u64 words built directly over the
// pack. low holds bits 0..63, high bits 64..127, which keeps the 128-type limit
// without any class-type arithmetic.

namespace mask_details {

// Whether type U on a slot is usable as T: only the "add const" direction is allowed.
//   U = int,       T = int        -> yes (identical)
//   U = int,       T = const int  -> yes (& to const& qualification conversion)
//   U = const int, T = int        -> no (would drop const; the reverse is rejected)
// A reference itself has no cv; const applies to the referred type, so cv is judged after remove_reference.
template <class T, class U>
inline constexpr bool const_convertible =
    std::is_same_v<std::remove_cvref_t<T>, std::remove_cvref_t<U>> &&
    (std::is_const_v<std::remove_reference_t<T>> ||
     !std::is_const_v<std::remove_reference_t<U>>);

// The 128-bit match bitmap as two u64 halves (class-type carrier retired; D1).
struct type_mask {
  std::uint64_t low = 0;
  std::uint64_t high = 0;
};

}  // namespace mask_details

// Bit i is 1 iff Ty[i] is usable as T: identical, or equal after adding const to Ty[i].
// Adding const matches (& -> const&); removing const does not.
// T may repeat in the list; the limit is 128 types (low = bits 0..63, high = 64..127).
template <class T, class... Ty>
inline constexpr mask_details::type_mask type_mask_series = [] {
  static_assert(sizeof...(Ty) <= 128,
                "type_safe_aligned_range supports at most 128 types");
  mask_details::type_mask m{};
  constexpr bool hits[] = {mask_details::const_convertible<T, Ty>...};
  for (std::size_t i = 0; i < sizeof...(Ty); ++i) {
    if (!hits[i]) continue;
    if (i < 64) m.low |= (std::uint64_t{1} << i);
    else m.high |= (std::uint64_t{1} << (i - 64));
  }
  return m;
}();

// The "member of the pack" test, with the same criterion as type_mask_series:
// can T be read from a slot of Ty... (adding const is fine, removing const is not).
template <class T, class... Ty>
inline constexpr bool is_slot_convertible =
    (mask_details::const_convertible<T, Ty> || ...);

// ============================================================================
// 3.0) Run-time numeric operand
// ============================================================================
// The proxy is heterogeneous: whether "slot + ?" is int or double is only known at run time,
// so operands must travel one uniform channel. A floating-point overload family per operator
// would double the proxy overload set and instantiate one more thunk per slot type; a small
// operand type keeps operators non-templated on one operation-table signature, and new
// operand kinds only add fields here.
//
// The channel carries exactly two interpretations:
//   - std::uint64_t: exact integers, preserving the original semantics (no double detour)
//   - double      : floating-point increments
// Other arithmetic types (int, std::uint32_t, float, ...) do not satisfy numeric_operand and
// have no viable overload; construction is explicit, so no accidental conversions happen.
struct operand {
  union {
    std::uint64_t u;
    double d;
  };
  bool is_float{false};

  constexpr explicit operand(std::uint64_t value) noexcept
      : u(value), is_float(false) {}
  constexpr explicit operand(double value) noexcept : d(value), is_float(true) {}

// Arithmetic uses double (matching the existing results); comparison uses long double, which
// represents both std::uint64_t and double exactly, so nothing is lost while comparing.
  constexpr double as_double() const noexcept {
    return is_float ? d : static_cast<double>(u);
  }
  constexpr long double as_long_double() const noexcept {
    return is_float ? static_cast<long double>(d)
                    : static_cast<long double>(u);
  }
};

// Operand constraint: exactly std::uint64_t or double. The proxy has operator T&(), and a
// non-template operator+=(operand) would need a user-defined conversion for the right operand,
// which makes Clang treat the built-in candidate (left operand through operator T&()) as
// equivalent and report ambiguity. Keeping one template per operator makes both sides identity
// conversions so the member wins, and the overload set does not grow.
template <class U>
concept numeric_operand =
    std::same_as<U, std::uint64_t> || std::same_as<U, double>;

// ============================================================================
// 3) Checked proxy for a single slot
// ============================================================================
// The criterion is "slot type U usable as T", allowing only the const-adding direction:
//   U == T                -> yes
//   U with const == T     -> yes (& to const& qualification conversion)
//   U without const == T  -> no (const& to & is rejected)
// References in Ty... are normalized to std::reference_wrapper (stored_type_t), so
// aligned_iterator_storage<int&> equals <std::reference_wrapper<int>>.
template <class... Ty>
struct aligned_iterator_storage {
// type_mask_series now uses all 128 flag bits; more than 128 types cannot be expressed.
// Such a list is rejected outright instead of silently producing a wrong safe().
  static_assert(sizeof...(Ty) <= 128,
                "aligned_iterator_storage: at most 128 types "
                "(type_mask_series is a 128-bit mask)");

  enum class error {
    null_pointer, type_not_safe, index_exceed,
    unsupported_operation, arithmetic_overflow, division_by_zero
  };

  class exception : public std::exception {
   public:
    explicit exception(error code) noexcept : code_(code) {}
    error code() const noexcept { return code_; }

    const char* what() const noexcept override {
      switch (code_) {
        case error::null_pointer:
          return "aligned_iterator_storage: null pointer";
        case error::type_not_safe:
          return "aligned_iterator_storage: type is not safe at this index";
        case error::index_exceed:
          return "aligned_iterator_storage: index exceeds type list";
        case error::unsupported_operation:
          return "aligned_iterator_storage: unsupported slot operation";
        case error::arithmetic_overflow:
          return "aligned_iterator_storage: arithmetic write exceeds slot range";
        case error::division_by_zero:
          return "aligned_iterator_storage: division by zero";
      }
      return "aligned_iterator_storage: unknown error";
    }

   private:
    error code_;
  };

  std::byte* ptr{nullptr};
  std::size_t m_type_index{0};
// Non-null means ptr is the buffer base and the slot address is
// ptr + offset_table[m_type_index]; null means ptr already is the slot address
// (directly constructed proxy / iterator legacy path).
  std::size_t const* offset_table{nullptr};

// Reject *it1 = *it2 (assigning one slot proxy to another): the implicit copy assignment
// would silently copy ptr/index (rebinding the iterator) instead of writing the value into the
// target slot. Write a value with *it = value; copy a proxy with an explicit copy ctor.
  aligned_iterator_storage& operator=(aligned_iterator_storage const&) = delete;

// The copy constructor is explicitly defaulted: operator[] returns the proxy by value and
// depends on it, and with copy assignment deleted Clang reports -Wdeprecated-copy on the
// implicit one. Declaring the copy constructor forces the default and two-argument aggregate
// constructors to be re-declared as well.
  aligned_iterator_storage() = default;
  aligned_iterator_storage(std::byte* base, std::size_t type_index) noexcept
      : ptr(base), m_type_index(type_index) {}
  aligned_iterator_storage(std::byte* base, std::size_t type_index,
                           std::size_t const* offsets) noexcept
      : ptr(base), m_type_index(type_index), offset_table(offsets) {}
  aligned_iterator_storage(aligned_iterator_storage const&) = default;

  std::byte* slot_ptr() const noexcept {
    return offset_table == nullptr || ptr == nullptr
               ? ptr
               : ptr + offset_table[m_type_index];
  }

// Whether T is allowed on this slot. T must be one of Ty... (or the const-qualified version);
// out-of-range indices and null pointers throw.
  template <class T>
  bool safe() const {
    if constexpr (!slot_type_allowed<T>()) {
      static_assert(slot_type_allowed<T>(),
                    "T must be one of aligned_iterator_storage's types "
                    "(or a const-qualified version of one)");
    } else {
      if (m_type_index >= sizeof...(Ty)) {
        throw exception(error::index_exceed);
      }
      if (ptr == nullptr) {
        throw exception(error::null_pointer);
      }
      return slot_mask_hit<T>();
    }
  }

// Starts the lifetime of T on the current slot with placement new.
  template <class T>
  requires (!layout_details::range_slot<std::remove_cvref_t<T>>)
  bool emplace(T&& val) {
    using value_type = std::remove_cvref_t<T>;
    if constexpr (!slot_type_allowed<value_type>()) {
      static_assert(slot_type_allowed<value_type>(),
                    "T must be one of aligned_iterator_storage's types");
    } else {
      if (m_type_index >= sizeof...(Ty)) {
        throw exception(error::index_exceed);
      }
      if (ptr == nullptr) {
        throw exception(error::null_pointer);
      }
      if (!slot_mask_hit<value_type>()) {
        throw exception(error::type_not_safe);
      }
      if constexpr (std::is_array_v<value_type>) {
        meta_iostream::aligned_iterator_detail::seek_to<0, value_type>{}.emplace(
            slot_ptr(), std::forward<T>(val));
      } else {
        ::new (static_cast<void*>(slot_ptr())) value_type(std::forward<T>(val));
      }
      return true;
    }
  }

// Checked T& on the current slot (adding const is allowed: an int slot reads as const int&).
  template <class T>
    requires (!layout_details::range_slot<std::remove_cvref_t<T>>)
  operator T&() const {
    if constexpr (!slot_type_allowed<T>()) {
      static_assert(slot_type_allowed<T>(),
                    "T must be one of aligned_iterator_storage's types "
                    "(or a const-qualified version of one)");
    } else {
      if (m_type_index >= sizeof...(Ty)) {
        throw exception(error::index_exceed);
      }
      if (ptr == nullptr) {
        throw exception(error::null_pointer);
      }
      if (!slot_mask_hit<T>()) {
        throw exception(error::type_not_safe);
      }
      return *reinterpret_cast<T*>(slot_ptr());
    }
  }

// Checked assignment of a T already constructed on the current slot.
// Writes do not use the const-adding match (T must be the slot type itself, not its const version).
  template <class T>
    requires (!layout_details::range_slot<T>)
  void operator=(T const& val) {
    using value_type = std::remove_cv_t<T>;
    if constexpr (!slot_type_allowed<value_type>()) {
      static_assert(slot_type_allowed<value_type>(),
                    "T must be one of aligned_iterator_storage's types");
    } else {
      if (m_type_index >= sizeof...(Ty)) {
        throw exception(error::index_exceed);
      }
      if (ptr == nullptr) {
        throw exception(error::null_pointer);
      }
      if (!slot_mask_hit<value_type>()) {
        throw exception(error::type_not_safe);
      }
      if constexpr (std::is_array_v<value_type>) {
        assign_array(*std::launder(reinterpret_cast<value_type*>(slot_ptr())), val);
      } else {
        *reinterpret_cast<value_type*>(slot_ptr()) = val;
      }
    }
  }

  template <class T>
  decltype(auto) as() const {
    if (!safe<T>()) {
      throw exception(error::type_not_safe);
    }
    if constexpr (layout_details::range_slot<std::remove_reference_t<T>>) {
      return std::remove_reference_t<T>{slot_ptr()};
    } else {
      return *std::launder(reinterpret_cast<std::remove_reference_t<T>*>(slot_ptr()));
    }
  }

  template <numeric_operand U>
  double operator+(U k) const {
    check_runtime();
    return operations::add[m_type_index](slot_ptr(), operand{k});
  }

  template <numeric_operand U>
  double operator-(U k) const {
    check_runtime();
    return operations::subtract[m_type_index](slot_ptr(), operand{k});
  }

  template <numeric_operand U>
  double operator*(U k) const {
    check_runtime();
    return operations::multiply[m_type_index](slot_ptr(), operand{k});
  }

  template <numeric_operand U>
  double operator/(U k) const {
    check_runtime();
    return operations::divide[m_type_index](slot_ptr(), operand{k});
  }

  template <numeric_operand U>
  std::partial_ordering operator<=>(U k) const {
    check_runtime();
    return operations::compare[m_type_index](slot_ptr(), operand{k});
  }

  template <numeric_operand U>
  bool operator==(U k) const {
    return (*this <=> k) == 0;
  }

  template <numeric_operand U>
  aligned_iterator_storage& operator+=(U k) {
    check_runtime();
    operations::add_assign[m_type_index](slot_ptr(), operand{k});
    return *this;
  }

  template <numeric_operand U>
  aligned_iterator_storage& operator-=(U k) {
    check_runtime();
    operations::subtract_assign[m_type_index](slot_ptr(), operand{k});
    return *this;
  }

 private:
  void check_runtime() const {
    if (m_type_index >= sizeof...(Ty)) {
      throw exception(error::index_exceed);
    }
    if (ptr == nullptr) {
      throw exception(error::null_pointer);
    }
  }

  template <class Arr, std::size_t I = 0>
  static void assign_array(Arr& dst, Arr const& src) {
    if constexpr (I < std::extent_v<Arr>) {
      using element = std::remove_extent_t<Arr>;
      if constexpr (std::is_array_v<element>) {
        assign_array(dst[I], src[I]);
      } else {
        dst[I] = src[I];
      }
      assign_array<Arr, I + 1>(dst, src);
    }
  }

  template <class T>
  struct op_set {
    template <char Op>
    static double arithmetic(std::byte* slot, operand k) {
      if constexpr (std::is_arithmetic_v<T>) {
        if constexpr (Op == '/') {
          if (k.is_float ? k.d == 0.0 : k.u == 0) {
            throw exception(error::division_by_zero);
          }
        }
        const double value = static_cast<double>(
            *std::launder(reinterpret_cast<T*>(slot)));
        const double rhs = k.as_double();
        if constexpr (Op == '+') return value + rhs;
        if constexpr (Op == '-') return value - rhs;
        if constexpr (Op == '*') return value * rhs;
        if constexpr (Op == '/') return value / rhs;
      } else {
        throw exception(error::unsupported_operation);
      }
    }

    static std::partial_ordering compare(std::byte* slot, operand k) {
      if constexpr (std::is_arithmetic_v<T>) {
        const auto value = *std::launder(reinterpret_cast<T*>(slot));
        if (k.is_float) {
// Floating operand: long double represents uint64 and double exactly, so integer slots need
// no narrowing to double first; NaN falls out of the float comparison as unordered.
          return static_cast<long double>(value) <=> k.as_long_double();
        }
        if constexpr (std::is_floating_point_v<T>) {
          if (std::isnan(value)) return std::partial_ordering::unordered;
          if (value < 0) return std::partial_ordering::less;
          // Check before converting: UINT64_MAX rounds up to 2^64 in double.
          if (value >= static_cast<T>(0x1p64L)) {
            return std::partial_ordering::greater;
          }
          const auto integer = static_cast<std::uint64_t>(value);
          if (integer < k.u) return std::partial_ordering::less;
          if (integer > k.u) return std::partial_ordering::greater;
          return value == static_cast<T>(integer)
              ? std::partial_ordering::equivalent
              : std::partial_ordering::greater;
        } else {
          if constexpr (std::is_signed_v<T>) {
            if (value < 0) return std::partial_ordering::less;
          }
          return static_cast<std::uint64_t>(value) <=> k.u;
        }
      } else {
        throw exception(error::unsupported_operation);
      }
    }

    template <bool Subtract>
    static void update(std::byte* slot, operand k) {
      if constexpr (std::is_arithmetic_v<T> && !std::is_const_v<T>) {
        auto& target = *std::launder(reinterpret_cast<T*>(slot));
        using value_type = std::remove_cv_t<T>;
        const value_type value = target;
        if constexpr (std::is_integral_v<T>) {
// Normalize the operand into sign/magnitude first, so integers and floats share one range check.
// A floating operand must be integral: non-integral increments are rejected, never truncated.
          bool subtract = Subtract;
          std::uint64_t delta = 0;
          if (k.is_float) {
            long double exact = static_cast<long double>(k.d);
            if (Subtract) exact = -exact;
            if (std::trunc(exact) != exact) {
              throw exception(error::unsupported_operation);
            }
            if (exact < 0) {
              subtract = !subtract;
              exact = -exact;
            }
            if (exact >= static_cast<long double>(0x1p64L)) {
              throw exception(error::arithmetic_overflow);
            }
            delta = static_cast<std::uint64_t>(exact);
          } else {
            delta = k.u;
          }
          bool negative = false;
          auto magnitude = static_cast<std::uint64_t>(value);
          if constexpr (std::is_signed_v<T>) {
            if (value < 0) {
              negative = true;
              magnitude = std::uint64_t{0} - magnitude;
            }
          }
          // Sign/magnitude arithmetic avoids signed overflow and rhs narrowing.
          if (negative == subtract) {
            if (delta > std::numeric_limits<std::uint64_t>::max() - magnitude) {
              throw exception(error::arithmetic_overflow);
            }
            magnitude += delta;
          } else if (delta > magnitude) {
            magnitude = delta - magnitude;
            negative = !negative;
          } else {
            magnitude -= delta;
          }
          if (negative && magnitude != 0) {
            if constexpr (std::is_signed_v<T>) {
              constexpr auto limit = std::uint64_t{0} -
                  static_cast<std::uint64_t>(std::numeric_limits<T>::min());
              if (magnitude > limit) {
                throw exception(error::arithmetic_overflow);
              }
              target = static_cast<value_type>(
                  -1 - static_cast<value_type>(magnitude - 1));
            } else {
              throw exception(error::arithmetic_overflow);
            }
          } else {
            if (magnitude > static_cast<std::uint64_t>(
                                std::numeric_limits<T>::max())) {
              throw exception(error::arithmetic_overflow);
            }
            target = static_cast<value_type>(magnitude);
          }
        } else {
          const value_type rhs = static_cast<value_type>(k.as_double());
          const value_type result = Subtract ? value - rhs : value + rhs;
          if (std::isfinite(value) && !std::isfinite(result)) {
            throw exception(error::arithmetic_overflow);
          }
          target = result;
        }
      } else {
        throw exception(error::unsupported_operation);
      }
    }
  };

  template <class... Ops>
  struct operation_tables {
    using arithmetic_fn = double (*)(std::byte*, operand);
    using compare_fn = std::partial_ordering (*)(std::byte*, operand);
    using update_fn = void (*)(std::byte*, operand);

    inline static constexpr std::array<arithmetic_fn, sizeof...(Ops)> add = {
        &Ops::template arithmetic<'+'>...};
    inline static constexpr std::array<arithmetic_fn, sizeof...(Ops)> subtract = {
        &Ops::template arithmetic<'-'>...};
    inline static constexpr std::array<arithmetic_fn, sizeof...(Ops)> multiply = {
        &Ops::template arithmetic<'*'>...};
    inline static constexpr std::array<arithmetic_fn, sizeof...(Ops)> divide = {
        &Ops::template arithmetic<'/'>...};
    inline static constexpr std::array<compare_fn, sizeof...(Ops)> compare = {
        &Ops::compare...};
    inline static constexpr std::array<update_fn, sizeof...(Ops)> add_assign = {
        &Ops::template update<false>...};
    inline static constexpr std::array<update_fn, sizeof...(Ops)> subtract_assign = {
        &Ops::template update<true>...};
  };

  using op_sets =
      typename exp_list<stored_type_t<Ty>...>::template for_each<op_set>;
  using operations = typename op_sets::template to<operation_tables>;

 public:
// Stream IO dispatch: one function per stored type, indexed by m_type_index.
// A lambda cannot live in an array (every lambda has its own closure type), so
// each entry is a plain static function, and the pack expansion builds the
// array. This is the same shape as `operations` above: O(1) indirect call
// instead of walking the type list to find the one matching index.
  template <class T>
  struct io_entry {
    template <class Arr, std::size_t I = 0>
    static void out_array(std::ostream& os, Arr const& arr) {
      if constexpr (I < std::extent_v<Arr>) {
        if constexpr (I != 0) os << ' ';
        using element = std::remove_extent_t<Arr>;
        if constexpr (std::is_array_v<element>) {
          out_array<element>(os, arr[I]);
        } else {
          os << arr[I];
        }
        out_array<Arr, I + 1>(os, arr);
      }
    }
    template <class Arr, std::size_t I = 0>
    static void in_array(std::istream& is, Arr& arr) {
      if constexpr (I < std::extent_v<Arr>) {
        using element = std::remove_extent_t<Arr>;
        if constexpr (std::is_array_v<element>) {
          in_array<element>(is, arr[I]);
        } else {
          is >> arr[I];
        }
        in_array<Arr, I + 1>(is, arr);
      }
    }
    static void out(std::ostream& os, std::byte* p) {
      if constexpr (layout_details::range_slot<std::remove_cvref_t<T>>) {
        throw exception(error::unsupported_operation);
      } else if constexpr (std::is_array_v<T>) {
        out_array(os, *std::launder(reinterpret_cast<T*>(p)));
      } else {
        os << *std::launder(reinterpret_cast<T*>(p));
      }
    }
    static void in(std::istream& is, std::byte* p) {
      if constexpr (layout_details::range_slot<std::remove_cvref_t<T>>) {
        throw exception(error::unsupported_operation);
      } else if constexpr (std::is_array_v<T>) {
        using leaf = std::remove_all_extents_t<T>;
        if constexpr (std::is_const_v<leaf>) {
          throw exception(error::unsupported_operation);
        } else {
          in_array(is, *std::launder(reinterpret_cast<T*>(p)));
        }
      } else {
        is >> *std::launder(reinterpret_cast<T*>(p));
      }
    }
  };
  using out_fn = void (*)(std::ostream&, std::byte*);
  using in_fn = void (*)(std::istream&, std::byte*);
  inline static constexpr std::array<out_fn, sizeof...(Ty)> out_table{
      &io_entry<stored_type_t<Ty>>::out...};
  inline static constexpr std::array<in_fn, sizeof...(Ty)> in_table{
      &io_entry<stored_type_t<Ty>>::in...};

// All slot tests go through here: Ty... is normalized first (Ty& -> std::reference_wrapper<Ty>).
  template <class T>
  static constexpr bool slot_type_allowed() {
    return is_slot_convertible<T, stored_type_t<Ty>...>;
  }

// Whether the current slot is usable as T (bitmap only; the caller guarantees the index is in range).
// With <= 64 types this stays one 64-bit shift (identical to the 64-bit version);
// wider lists take the bit from one half with index & 63, which also performs the minus 64.
  template <class T>
  bool slot_mask_hit() const {
    constexpr auto mask = type_mask_series<T, stored_type_t<Ty>...>;
    if constexpr (sizeof...(Ty) <= 64) {
      return ((mask.low >> m_type_index) & 1) != 0;
    } else {
      const std::uint64_t half = m_type_index < 64 ? mask.low : mask.high;
      return ((half >> (m_type_index & 63)) & 1) != 0;
    }
  }
};

// ============================================================================
// 4) Forward and reverse iterators
// ============================================================================

// Forward and reverse tables collect absolute cursors from the same generator.
template <std::size_t Alignment = 0, class... Ty>
using aligned_offset_stream = layout_details::offset_types_t<
    false, layout_details::layout_spec<Alignment, Ty...>>;

// Reverse table: reverse G_FORWARD prepends each cursor (forward_direction=1),
// so entry j is the seek_to of reverse slot j, with value as the offset from the
// buffer start, type as that slot type and destroy built in.
template <std::size_t Alignment = 0, class... Ty>
using reverse_aligned_offset_stream = layout_details::offset_types_t<
    true, layout_details::layout_spec<Alignment, Ty...>>;

namespace layout_detail {

template <std::size_t Alignment, class T>
constexpr bool slot_access_aligned() {
  if constexpr (layout_details::range_slot<T>) return true;
  else return meta_iostream::layout_is_aligned<T, Alignment>;
}

template <std::size_t Alignment, class... Ty>
struct aligned_layout;

template <class Range>
struct view_layout;

template <std::size_t Alignment, class... Ty>
struct view_layout<type_safe_aligned_range<Alignment, Ty...>>
    : aligned_layout<Alignment, Ty...> {};

template <std::size_t Alignment, class T>
constexpr bool slot_naturally_aligned() {
  if constexpr (layout_details::range_slot<T>) {
    return view_layout<std::remove_cv_t<T>>::naturally_aligned;
  } else {
    return slot_access_aligned<Alignment, T>();
  }
}

}  // namespace layout_detail

// Whether the layout can be accessed safely: Alignment keeps every cell aligned to alignof(T), or
// the target accepts unaligned access. On weakly aligned CPUs (old ARM/MIPS/SPARC) a packed
// layout is a compile-time error instead of a run-time fault. The test matches
// meta_iostream::layout_is_aligned: alignof(T) | Alignment.
// Note: type_safe_aligned_range uses reference semantics (get/emplace dereference), so it needs
// this check; for wire data use meta_wire_iterator (by value plus byte copies, no dereference).
template <std::size_t Alignment, class... Ty>
inline constexpr bool layout_access_ok =
    meta_iostream::unaligned_access_ok ||
    (layout_detail::slot_access_aligned<Alignment, stored_type_t<Ty>>() && ...);

namespace layout_detail {

// Static facts of the aligned layout: both iterators share this one, and addresses always use absolute offsets.
template <std::size_t Alignment, class... Ty>
struct aligned_layout {
  using spec = layout_details::layout_spec<Alignment, Ty...>;
  static constexpr bool naturally_aligned =
      (slot_naturally_aligned<Alignment, stored_type_t<Ty>>() && ...);
// offsets[i] is the absolute byte offset of slot i from the buffer start (not a neighbour delta).
  static constexpr auto offsets =
      layout_details::offset_array<false, spec>();
  static constexpr std::size_t size = sizeof...(Ty);
// Total layout bytes = the position after the last slot, which is also where end / rend point.
  static constexpr std::size_t total_size = field_size<Alignment, Ty...>();

  static constexpr std::size_t offset_at(std::size_t index) {
    return index == size ? total_size : offsets[index];
  }

  static bool is_aligned(std::byte* base) noexcept {
    const auto address = reinterpret_cast<std::uintptr_t>(base);
    if (address % spec::alignment != 0) return false;
    if constexpr (!naturally_aligned) {
      // A packed layout can still be naturally aligned at a particular address.
      bool aligned = true;
      meta_states::run<stream_states_co<>, layout_details::layout_generator<spec>>::for_each_void(
          [base, &aligned](auto stream) noexcept {
            using cursor = decltype(stream.object());
            using T = typename cursor::type;
            if constexpr (layout_details::range_slot<T>) {
              if constexpr (!view_layout<std::remove_cv_t<T>>::naturally_aligned) {
                aligned = aligned && view_layout<std::remove_cv_t<T>>::is_aligned(
                    cursor{}.address_of(base));
              }
            } else if constexpr (!slot_naturally_aligned<Alignment, T>()) {
              aligned = aligned && reinterpret_cast<std::uintptr_t>(
                  cursor{}.address_of(base)) % alignof(T) == 0;
            }
          });
      return aligned;
    }
    return true;
  }
};

template <class T>
struct checked_slot {
  using type = std::remove_reference_t<T>*;
};

template <class T>
  requires layout_details::range_slot<std::remove_reference_t<T>>
struct checked_slot<T> {
  using type = std::remove_reference_t<T>;
};

template <bool Checked, std::size_t Alignment, class... Ty, class... Args>
void initialize_nested(type_safe_aligned_range<Alignment, Ty...> const& range,
                       Args&&... args) noexcept(Checked);

// Every entry in the coordinate table remembers its cell type (seek_to<absolute offset, T>::type).
template <class Seek>
using seek_type = typename Seek::type;

// One destroy thunk per coordinate: seek_to already carries offset and type, so
// the thunk only fills in the base pointer. exp_list::for_each maps every seek to
// its thunk and to<> packs them, giving the run-time index an O(1) indirect call
// instead of a compare chain (the same shape as operation_tables below).
template <class Seek>
struct seek_destroyer {
  static void destroy(std::byte* base_ptr) { Seek{}.destroy(base_ptr); }
};

template <class... Destroyer>
struct destroy_table {
  using fn = void (*)(std::byte*);
  inline static constexpr std::array<fn, sizeof...(Destroyer)> value{
      &Destroyer::destroy...};
};

}  // namespace layout_detail

template <std::size_t Alignment = 0, class... Ty>
class type_safe_aligned_iterator {
  static_assert(sizeof...(Ty) > 0,
                "type_safe_aligned_iterator requires at least one type");
  static_assert(layout_access_ok<Alignment, Ty...>,
                "type_safe_aligned_iterator: packed layout on a target without "
                "unaligned access (use meta_wire_iterator for wire data, or "
                "alignment >= alignof(T))");

  using layout = layout_detail::aligned_layout<Alignment, Ty...>;

  std::byte* base_ptr_{nullptr};
// storage_.ptr keeps the buffer base; the slot address is resolved through
// layout::offsets at access time so constant callers only pay a constant offset.
  aligned_iterator_storage<Ty...> storage_{};

// Advance one slot: the slot address is resolved lazily from the shared base,
// so ++ only advances the slot index. Dereferencing past end is still caught by
// the proxy's index check.
  type_safe_aligned_iterator& advance() noexcept {
    ++storage_.m_type_index;
    return *this;
  }

 public:
// The constructor is explicit: both the buffer start and the slot index must be given.
// type_index == sizeof...(Ty) marks end(); a null pointer is only diagnosed when a slot is accessed.
  explicit type_safe_aligned_iterator(std::byte* base_ptr,
                                      std::size_t type_index) : base_ptr_(base_ptr) {
    if (type_index > layout::size) {
      using storage_type = aligned_iterator_storage<Ty...>;
      throw typename storage_type::exception(storage_type::error::index_exceed);
    }
    storage_.ptr = base_ptr_;
    storage_.m_type_index = type_index;
    storage_.offset_table = layout::offsets.data();
  }

// Dereferencing yields the checked proxy of the current slot; the proxy resolves
// its address from the buffer base and slot index at access time.
  aligned_iterator_storage<Ty...>& operator*() { return storage_; }

// Prefix ++: move to the next slot of the aligned layout.
  type_safe_aligned_iterator& operator++() { return advance(); }

  bool operator==(type_safe_aligned_iterator const& other) const {
    return base_ptr_ == other.base_ptr_ &&
           storage_.m_type_index == other.storage_.m_type_index;
  }

  bool operator!=(type_safe_aligned_iterator const& other) const {
    return !(*this == other);
  }
};

// Reverse iterator: consumes the reversed absolute coordinate table produced by reverse G_FORWARD.
//   - the state is the reverse index: ++ increments it, rend is sizeof...(Ty), same as std::reverse_iterator;
//   - addresses come from that table offsets[j] (absolute), never through the forward table;
//   - the checked proxy is instantiated over the reversed type list, so reverse index j is its bitmap bit;
//     no conversion to a forward index is needed;
//   - destroy lets that slot seek_to do the work.
template <std::size_t Alignment = 0, class... Ty>
class type_safe_aligned_reverse_iterator {
  static_assert(sizeof...(Ty) > 0,
                "type_safe_aligned_reverse_iterator requires at least one type");
  static_assert(layout_access_ok<Alignment, Ty...>,
                "type_safe_aligned_reverse_iterator: packed layout on a target "
                "without unaligned access (use meta_wire_iterator for wire data, "
                "or alignment >= alignof(T))");

  using spec = layout_details::layout_spec<Alignment, Ty...>;
  using seek_list = reverse_aligned_offset_stream<Alignment, Ty...>;
  static constexpr auto offsets = layout_details::offset_array<true, spec>();
// Reversed type list: reverse slot j maps to bit j of aligned_iterator_storage<Ty_reversed...>.
  using reversed_types =
      typename seek_list::template for_each<layout_detail::seek_type>;
  using proxy_type = typename reversed_types::template to<aligned_iterator_storage>;
// Reverse slot j -> its destroy thunk (built from the already reversed table).
  using destroyer_list =
      typename seek_list::template for_each<layout_detail::seek_destroyer>;
  using destroy_table =
      typename destroyer_list::template to<layout_detail::destroy_table>;

  std::byte* base_ptr_{nullptr};
// Reverse index: 0 = the last cell of the layout, sizeof...(Ty) = rend.
  std::size_t reverse_index_{0};
// The checked proxy materialized by operator* (reference semantics, hence a member).
  proxy_type storage_{};

 public:
  explicit type_safe_aligned_reverse_iterator(std::byte* base_ptr,
                                              std::size_t reverse_index)
      : base_ptr_(base_ptr), reverse_index_(reverse_index) {
    if (reverse_index > sizeof...(Ty)) {
      using storage_type = proxy_type;
      throw typename storage_type::exception(storage_type::error::index_exceed);
    }
  }

// Dereference: the proxy keeps the buffer base, reverse slot index and the
// reversed offset table; the slot address is resolved lazily on access.
  proxy_type& operator*() {
    storage_.ptr = base_ptr_;
    storage_.m_type_index = reverse_index_;
    storage_.offset_table = offsets.data();
    return storage_;
  }

// Destroys the object on the current slot: one indirect call through the reverse
// slot's destroy thunk, so the run-time reverse index costs a table load, not a
// walk over the slots.
  void destroy() {
    using storage_type = proxy_type;
    if (reverse_index_ >= sizeof...(Ty)) {
      throw typename storage_type::exception(storage_type::error::index_exceed);
    }
    if (base_ptr_ == nullptr) {
      throw typename storage_type::exception(storage_type::error::null_pointer);
    }
    destroy_table::value[reverse_index_](base_ptr_);
  }

  type_safe_aligned_reverse_iterator& operator++() {
    using storage_type = proxy_type;
    if (reverse_index_ >= sizeof...(Ty)) {
      throw typename storage_type::exception(storage_type::error::index_exceed);
    }
    if (base_ptr_ == nullptr) {
      throw typename storage_type::exception(storage_type::error::null_pointer);
    }
    ++reverse_index_;
    return *this;
  }

  bool operator==(type_safe_aligned_reverse_iterator const& other) const {
    return base_ptr_ == other.base_ptr_ && reverse_index_ == other.reverse_index_;
  }

  bool operator!=(type_safe_aligned_reverse_iterator const& other) const {
    return !(*this == other);
  }
};

// ============================================================================
// 5) Range adapters
// ============================================================================
enum class range_error {
  null_pointer, insufficient_storage, misaligned_storage, index_exceed, type_not_safe
};

// Alignment is also used by the iterators and field_size. A nested slot may
// require a stricter boundary, without changing the alignment of scalar slots.
template <std::size_t Alignment = 0, class... Ty>
class type_safe_aligned_range {
  static_assert(layout_access_ok<Alignment, Ty...>,
                "type_safe_aligned_range: packed layout on a target without "
                "unaligned access (use meta_wire_iterator for wire data, or "
                "alignment >= alignof(T))");

  using spec = layout_details::layout_spec<Alignment, Ty...>;

 public:
  using slot_generator = layout_details::layout_generator<spec>;
  using generator =
      select_if_t<spec::nested, layout_details::flatten_layout, identity_fn, slot_generator>;
  static constexpr std::size_t bytes = field_size<Alignment, Ty...>();
  static constexpr std::size_t alignment = spec::alignment;
  type_safe_aligned_range() = delete;  // no default construction; a base pointer is required
  // base_ptr must address storage large enough for the whole Ty... layout.
  // References may be written directly in Ty... (int&, say): layout and storage use
  // std::reference_wrapper, but values still require std::ref / std::cref.
  explicit type_safe_aligned_range(std::byte* base_ptr) noexcept : base_ptr_(base_ptr) {}

  // Validates storage, not the lifetime of the objects it may hold.
  [[nodiscard]] static std::expected<type_safe_aligned_range, range_error>
  try_view(std::span<std::byte> buffer) noexcept {
    if (buffer.data() == nullptr) return std::unexpected(range_error::null_pointer);
    if (buffer.size() < bytes) return std::unexpected(range_error::insufficient_storage);
    if (!layout_detail::aligned_layout<Alignment, Ty...>::is_aligned(buffer.data())) {
      return std::unexpected(range_error::misaligned_storage);
    }
    return type_safe_aligned_range{buffer.data()};
  }

  template <class... Args>
    requires layout_details::nothrow_initialize<
        layout_details::leaf_types_t<type_safe_aligned_range>, Args&&...>
  [[nodiscard]] static std::expected<type_safe_aligned_range, range_error>
  try_initialize(std::span<std::byte> buffer, Args&&... args) noexcept {
    auto range = try_view(buffer);
    if (!range) return range;

    if constexpr (spec::nested) {
      layout_detail::initialize_nested<true>(*range, std::forward<Args>(args)...);
    } else {
      meta_states::run<stream_states_co<>, generator>::for_each_forward_void(
          [data = range->data()](auto stream, auto&& arg) noexcept {
            auto cursor = stream.object();
            using slot_type = typename decltype(cursor)::type;
            if constexpr (std::is_array_v<slot_type>) {
              cursor.emplace(data, std::forward<decltype(arg)>(arg));
            } else {
              ::new (static_cast<void*>(cursor.address_of(data)))
                  slot_type(std::forward<decltype(arg)>(arg));
            }
          }, std::forward<Args>(args)...);
    }
    return range;
  }

  type_safe_aligned_iterator<Alignment, Ty...> begin() const {
    return type_safe_aligned_iterator<Alignment, Ty...>(base_ptr_, 0);
  }

  type_safe_aligned_iterator<Alignment, Ty...> end() const {
    return type_safe_aligned_iterator<Alignment, Ty...>(base_ptr_,
                                                       sizeof...(Ty));
  }

  type_safe_aligned_reverse_iterator<Alignment, Ty...> rbegin() const {
    return type_safe_aligned_reverse_iterator<Alignment, Ty...>(base_ptr_, 0);
  }

  type_safe_aligned_reverse_iterator<Alignment, Ty...> rend() const {
    return type_safe_aligned_reverse_iterator<Alignment, Ty...>(
        base_ptr_, sizeof...(Ty));
  }

  std::byte* data() const { return base_ptr_; }

// Number of slots (elements in the layout).
  static constexpr std::size_t size() noexcept { return sizeof...(Ty); }

// ---- Run-time index: r[i] ----
// Returns the checked proxy by value (buffer base, slot index, offset table).
// Resolving the offset lazily lets constant-index callers fold it to an
// immediate instead of loading the offset table eagerly.
  //
// Why not Ty_i&: the cells are heterogeneous, so a range element has no single type. Returning a
// reference would require a mutable proxy member inside the range (mutable state in a const
// object, two iterators sharing one proxy, races under concurrency), so it returns by value.
  //
// This does not conflict with range semantics: std::array has both operator[] and std::get<I>;
// here "uniform run-time access" and "exact compile-time access" are two entry points
// (run time cannot yield Ty_i& - see get<I> below).
  //
// Dereferencing keeps the same checks: out-of-range throws at operator[], null or type mismatch at the proxy.
  aligned_iterator_storage<Ty...> operator[](std::size_t index) const {
    using storage_type = aligned_iterator_storage<Ty...>;
    if (index >= sizeof...(Ty)) {
      throw typename storage_type::exception(storage_type::error::index_exceed);
    }
    return storage_type{
        base_ptr_, index,
        layout_detail::aligned_layout<Alignment, Ty...>::offsets.data()};
  }

// Type known, index still run time: validate the slot first, then access through a constant
// absolute offset. Exception priority matches the proxy: out of range, null, type mismatch.
  template <class T>
  decltype(auto) at(std::size_t index) const {
    using storage_type = aligned_iterator_storage<Ty...>;
    using exception = typename storage_type::exception;
    if constexpr (!is_slot_convertible<T, stored_type_t<Ty>...>) {
      static_assert(is_slot_convertible<T, stored_type_t<Ty>...>,
                    "T must be one of aligned_iterator_storage's types "
                    "(or a const-qualified version of one)");
    } else {
      constexpr auto mask = type_mask_series<T, stored_type_t<Ty>...>;
      constexpr bool unique =
          (mask.high == 0 && std::has_single_bit(mask.low)) ||
          (mask.low == 0 && std::has_single_bit(mask.high));
      if constexpr (unique) {
        constexpr std::size_t slot = mask.low != 0
            ? std::countr_zero(mask.low)
            : 64 + std::countr_zero(mask.high);
// Matching a unique slot also proves the index is in range; the failure branch keeps the original priority.
        if (index != slot || base_ptr_ == nullptr) {
          throw exception(index >= sizeof...(Ty) ? storage_type::error::index_exceed
              : base_ptr_ == nullptr ? storage_type::error::null_pointer
                                    : storage_type::error::type_not_safe);
        }
        using cursor =
            typename aligned_offset_stream<Alignment, Ty...>::template at<slot>;
        if constexpr (layout_details::range_slot<std::remove_reference_t<T>>) {
          return std::remove_reference_t<T>{cursor{}.address_of(base_ptr_)};
        } else {
          return *std::launder(reinterpret_cast<std::remove_reference_t<T>*>(
              cursor{}.address_of(base_ptr_)));
        }
      } else {
        return (*this)[index].template as<T>();
      }
    }
  }

  template <class T>
    requires is_slot_convertible<T, stored_type_t<Ty>...>
  [[nodiscard]] std::expected<typename layout_detail::checked_slot<T>::type, range_error>
  try_at(std::size_t index) const noexcept {
    if (index >= size()) return std::unexpected(range_error::index_exceed);
    if (base_ptr_ == nullptr) return std::unexpected(range_error::null_pointer);

    using slot_type = std::remove_reference_t<T>;
    constexpr auto mask = type_mask_series<slot_type, stored_type_t<Ty>...>;
    const auto word = index < 64 ? mask.low : mask.high;
    if (((word >> (index & 63)) & 1) == 0) {
      return std::unexpected(range_error::type_not_safe);
    }
    if constexpr (!std::is_volatile_v<slot_type> &&
                  (std::is_volatile_v<stored_type_t<Ty>> || ...)) {
      constexpr bool volatile_slots[] = {std::is_volatile_v<stored_type_t<Ty>>...};
      if (volatile_slots[index]) return std::unexpected(range_error::type_not_safe);
    }
    auto* address = base_ptr_ + layout_detail::aligned_layout<Alignment, Ty...>::offsets[index];
    if constexpr (layout_details::range_slot<slot_type>) {
      if (!layout_detail::view_layout<std::remove_cv_t<slot_type>>::is_aligned(address)) {
        return std::unexpected(range_error::misaligned_storage);
      }
      return slot_type{address};
    } else {
      if (reinterpret_cast<std::uintptr_t>(address) % alignof(slot_type) != 0) {
        return std::unexpected(range_error::misaligned_storage);
      }
      return std::launder(reinterpret_cast<slot_type*>(address));
    }
  }

// ---- Compile-time index: r.get<I>() / get<I>(r) / structured bindings ----
// Returns a scalar slot by reference or a nested range view by value.
// The cursor is the same seek_to used by slot_at<I>: base + constant offset + launder, with
// no run-time checks and no extra table lookup for any Alignment.
  //
// Note const: the range is a view and constness does not propagate to elements (as with
// std::span, whose data() const returns a writable pointer), so get<I>() on a const range is still T&.
  template <std::size_t I>
  decltype(auto) get() const noexcept {
    static_assert(I < sizeof...(Ty), "type_safe_aligned_range::get<I>: slot index out of range");
    using cursor = typename aligned_offset_stream<Alignment, Ty...>::template at<I>;
    return cursor{}.get(base_ptr_);
  }

 private:
  std::byte* base_ptr_;
};

// The cursor of cell I (that cell seek_to): the offset is a compile-time constant, so run time
// is just base + value. Never walk I steps with a run-time iterator for a constant index.
template <std::size_t I, class Range>
struct slot_cursor;

template <std::size_t I, std::size_t Alignment, class... Ty>
struct slot_cursor<I, type_safe_aligned_range<Alignment, Ty...>> {
  static_assert(I < sizeof...(Ty), "slot_cursor: slot index out of range");
  using type = typename aligned_offset_stream<Alignment, Ty...>::template at<I>;
};

template <std::size_t I, class Range>
using slot_cursor_t = typename slot_cursor<I, Range>::type;

// Convenience: slot_at<I>(range).get(range.data()) / .address_of(range.data());
// the range only participates in type deduction and costs nothing at run time.
template <std::size_t I, class Range>
constexpr slot_cursor_t<I, Range> slot_at(Range const&) noexcept {
  return {};
}

// get<I>(range): the ADL entry for compile-time indexing, equivalent to range.get<I>().
// Structured bindings and generic code use it (together with tuple_size / tuple_element below).
template <std::size_t I, std::size_t Alignment, class... Ty>
decltype(auto) get(type_safe_aligned_range<Alignment, Ty...> const& range) noexcept {
  static_assert(I < sizeof...(Ty), "get<I>(range): slot index out of range");
  return range.template get<I>();
}


// ============================================================================
// 6) Construct every element (on exception, clean up the constructed prefix in reverse)
// ============================================================================
// The first Count slots are constructed and have to go in reverse: walk the
// reversed seek table (the same walk destroy_range uses) and destroy only the
// rounds that belong to those slots. Count is a compile-time constant, so this
// is a compile-time-expanded loop, not a run-time one.
template <std::size_t Count, std::size_t Alignment, class... Ty>
void destroy_constructed(std::byte* data) {
  using source =
      meta_iostream::meta_istream<reverse_aligned_offset_stream<Alignment, Ty...>>;
  meta_states::run<meta_ios::stream_states_co<>, source>::for_each_void([data](auto ptr_stream) {
    if constexpr (ptr_stream.index() >= sizeof...(Ty) - Count) {
      ptr_stream.object().destroy(data);
    }
  });
}

namespace layout_detail {

// W3 publishes the end of this slot's argument slice. The next layout round
// starts there, even when a child consumes several inputs in a single round.
struct initialize_arguments {
  static constexpr u64 end_mask = 0xFFFF'FFFF;

  template <u8 Window, u64 L, u64 U, meta_object_t Obj>
  static constexpr u64 value = [] {
    using namespace meta_core64;
    if constexpr (Window == post_rec_exec) {
      using cursor = meta_produce_t<Obj>;
      constexpr auto user = uw::user_v(U);
      constexpr auto end = (user & end_mask) +
          exp_size<layout_details::leaf_types_t<typename cursor::type>>;
      static_assert(end <= end_mask, "initialize argument index exceeds USER field");
      // Reissue the seed NOP with the updated USER bits; the repeated key
      // settles that word without another increment.
      return uw::with_user(meta_stream64::ops::yield(U), (user & ~end_mask) | end);
    } else {
      return U;
    }
  }();
};

template <std::size_t Count>
using argument_indices = typename meta_states::run<stream_states_co<>,
    meta_ostream<>, index_sequence_istream<Count>>::type::to_t;

template <bool Checked, std::size_t Alignment, class... Ty, class... Args>
void initialize_nested(type_safe_aligned_range<Alignment, Ty...> const& range,
                       Args&&... args) noexcept(Checked) {
  using source = typename type_safe_aligned_range<Alignment, Ty...>::slot_generator;
  using condition = stream_states_co<initialize_arguments>;
  meta_states::run<condition, source>::for_each_void(
      [data = range.data()](auto stream, auto&&... values) noexcept(Checked) {
        using cursor = decltype(stream.object());
        using T = typename cursor::type;
        constexpr auto end = meta_core64::uw::user_v(decltype(stream)::states::U) &
                             initialize_arguments::end_mask;
        constexpr auto count = exp_size<layout_details::leaf_types_t<T>>;
        static_assert(end >= count && end <= sizeof...(Args));
        constexpr auto first = end - count;
        auto construct = [&] {
          if constexpr (layout_details::range_slot<T>) {
            // 子 range 的构造要把这一段参数包摊给 initialize_nested：
            // 整包类型列表就是下游要的输入（规则 8 例外）。
            [&]<class... I>(exp_list<I...>) {  // for-each-ok: 见上一行
              initialize_nested<Checked>(cursor{}.get(data),
                  args_at<first + I::value>(
                      std::forward<decltype(values)>(values)...)...);
            }(argument_indices<count>{});
          } else if constexpr (std::is_array_v<T>) {
            cursor{}.emplace(data,
                args_at<first>(std::forward<decltype(values)>(values)...));
          } else {
            ::new (static_cast<void*>(cursor{}.address_of(data)))
                T(args_at<first>(std::forward<decltype(values)>(values)...));
          }
        };
        if constexpr (Checked) {
          construct();
        } else {
          try {
            construct();
          } catch (...) {
            destroy_constructed<stream.index(), Alignment, Ty...>(data);
            throw;
          }
        }
      }, std::forward<Args>(args)...);
}

}  // namespace layout_detail

template <std::size_t Alignment, class... Ty, class... Args>
void initialize(type_safe_aligned_range<Alignment, Ty...> const& range,
                Args&&... args) {
  using leaves = layout_details::leaf_types_t<type_safe_aligned_range<Alignment, Ty...>>;
  if constexpr (exp_size<leaves> != sizeof...(Args)) {
    static_assert(exp_size<leaves> == sizeof...(Args),
                  "initialize requires one argument for each leaf element");
  } else if constexpr (layout_details::layout_spec<Alignment, Ty...>::nested) {
    layout_detail::initialize_nested<false>(range, std::forward<Args>(args)...);
  } else {
    auto* data = range.data();
// Reference slots are normalized to std::reference_wrapper:
// std::ref(x) / std::cref(x) must be passed here; passing x itself fails to construct.
    using source = typename type_safe_aligned_range<Alignment, Ty...>::generator;
    meta_states::run<meta_ios::stream_states_co<>, source>::for_each_forward_void(
        [data]<class Stream, class Arg>(Stream ptr_stream, Arg&& value) {
          try {
            ptr_stream.object().emplace(data, std::forward<Arg>(value));
          } catch (...) {
// ptr_stream.index() is this round (0-based) slot index: the first index elements are
// constructed, so destroy exactly those, in reverse.
            destroy_constructed<ptr_stream.index(), Alignment, Ty...>(data);
            throw;
          }
        },
        std::forward<Args>(args)...);
  }
}
// ============================================================================
// 6.b) Destroy every element (on exception, clean up the constructed prefix in reverse)
// ============================================================================
template <std::size_t Alignment, class... Ty>
void destroy_range(type_safe_aligned_range<Alignment, Ty...>const& range) {
  using source = meta_iostream::meta_istream<reverse_aligned_offset_stream<Alignment, Ty...>>;
  meta_states::run<
    meta_ios::stream_states_co<>,
    source>
    ::for_each_void([&](auto ptr_stream){
      ptr_stream.object().destroy(range.data());
    });
}

template <std::size_t Alignment, class... Ty>
  requires layout_details::nothrow_destroy<
      layout_details::leaf_types_t<type_safe_aligned_range<Alignment, Ty...>>>
[[nodiscard]] std::expected<void, range_error>
try_destroy_range(type_safe_aligned_range<Alignment, Ty...> const& range) noexcept {
  if (range.data() == nullptr) return std::unexpected(range_error::null_pointer);
  if (!layout_detail::aligned_layout<Alignment, Ty...>::is_aligned(range.data())) {
    return std::unexpected(range_error::misaligned_storage);
  }
  destroy_range(range);
  return {};
}

// ============================================================================
// 7) Read and write by the current slot type
// ============================================================================
template <class... Ty>
std::ostream& operator<<(std::ostream& os,
                         aligned_iterator_storage<Ty...> const& storage) {
  using storage_type = aligned_iterator_storage<Ty...>;
  if (!os) return os;
  if (storage.m_type_index >= sizeof...(Ty)) {
    throw typename storage_type::exception(storage_type::error::index_exceed);
  }
  if (storage.ptr == nullptr) {
    throw typename storage_type::exception(storage_type::error::null_pointer);
  }
  storage_type::out_table[storage.m_type_index](os, storage.slot_ptr());
  return os;
}

template <class... Ty>
std::istream& operator>>(std::istream& is,
                         aligned_iterator_storage<Ty...>& storage) {
  using storage_type = aligned_iterator_storage<Ty...>;
  if (!is) return is;
  if (storage.m_type_index >= sizeof...(Ty)) {
    throw typename storage_type::exception(storage_type::error::index_exceed);
  }
  if (storage.ptr == nullptr) {
    throw typename storage_type::exception(storage_type::error::null_pointer);
  }
  storage_type::in_table[storage.m_type_index](is, storage.slot_ptr());
  return is;
}

}  // namespace type_safe_aligned

// ============================================================================
// 7) tuple-like protocol: structured bindings / std::tuple_size / std::tuple_element
// ============================================================================
// type_safe_aligned_range is two things at once:
//   - a range: begin/end/rbegin/rend plus the run-time r[i] (uniform checked proxy)
//   - tuple-like: the compile-time get<I>(r) (scalar reference or child view, no checks)
// std::array has exactly this shape - operator[] and get<I> coexist because "uniform run-time
// access" and "compile-time heterogeneous access" are different entry points.
//
// With the two specializations below, structured bindings bind straight to the real objects in the buffer:
//   auto& [magic, version, kind, flags, device, ts, value, length] = range;
//
// View semantics: elements of a const range stay writable (data() const returns a writable pointer,
// as with std::span), so the const version maps to the same element type, not const T.
// That also keeps auto const& [..] = range; bindings writable, matching get<I>().
namespace std {

template <std::size_t Alignment, class... Ty>
struct tuple_size<type_safe_aligned::type_safe_aligned_range<Alignment, Ty...>>
    : integral_constant<std::size_t, sizeof...(Ty)> {};

template <std::size_t Alignment, class... Ty>
struct tuple_size<
    type_safe_aligned::type_safe_aligned_range<Alignment, Ty...> const>
    : tuple_size<type_safe_aligned::type_safe_aligned_range<Alignment, Ty...>> {
};

template <std::size_t I, std::size_t Alignment, class... Ty>
struct tuple_element<
    I, type_safe_aligned::type_safe_aligned_range<Alignment, Ty...>> {
  static_assert(I < sizeof...(Ty), "tuple_element: slot index out of range");
// at<I> is that cell seek_to; its type is the normalized stored type.
  using type = typename type_safe_aligned::aligned_offset_stream<
      Alignment, Ty...>::template at<I>::type;
};

template <std::size_t I, std::size_t Alignment, class... Ty>
struct tuple_element<
    I, type_safe_aligned::type_safe_aligned_range<Alignment, Ty...> const>
    : tuple_element<I,
                    type_safe_aligned::type_safe_aligned_range<Alignment,
                                                              Ty...>> {};

}  // namespace std
