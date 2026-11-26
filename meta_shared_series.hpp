#pragma once

#include "meta_function_series.hpp"

namespace meta_bind {

namespace shared_details {

template <class F>
using callable_info = typename decltype([] {
  if constexpr (std::is_pointer_v<F>)
    return std::type_identity<detail::function_pointer_traits<F>>{};
  else
    return std::type_identity<exp_function_info<F>>{};
}())::type;

template <class... F>
inline constexpr auto starts = [] {
  std::array<std::size_t, sizeof...(F) + 1> result{};
  std::array counts{std::size_t{exp_size<typename callable_info<F>::argument_types>}...};
  for (std::size_t index = 0; index < counts.size(); ++index)
    result[index + 1] = result[index] + counts[index];
  return result;
}();

// Concatenate type lists: the source emits one list per round and meta_jostream
// flattens it, so this needs no index either.
template <class... List>
using flatten = typename meta_states::run<
    meta_ios::stream_states_co<>, meta_iostream::meta_jostream<exp_list<>>,
    meta_iostream::meta_istream_list<List...>>::type::to_t;

template <class... F>
using parameter_list = flatten<typename callable_info<F>::argument_types...>;

}

// One stage: the callable plus the slice of the argument stack it consumes. Its
// parameter list and slot count are a function of F (callable_info<F>), so
// neither is a template argument.
template <class Range, std::size_t Begin, class F, std::size_t StageId = 0>
class shared_function_binder {
  using parameters = typename shared_details::callable_info<F>::argument_types;

 public:
  using range_type = Range;
  // The stage's parameter list, exposed so the series can concatenate the slices.
  using argument_types = parameters;
  static constexpr std::size_t argument_begin = Begin;
  static constexpr std::size_t argument_end = Begin + exp_size<parameters>;

  explicit shared_function_binder(F callable) : callable_(std::move(callable)) {}

  decltype(auto) operator()(Range range) {
    return invoke(range, detail::slot_indices<exp_size<parameters>>{});
  }

 private:
  template <class... Index>
  decltype(auto) invoke([[maybe_unused]] Range range, exp_list<Index...>) {
    return std::invoke(callable_,
        detail::call_argument<exp_select<Index::value, parameters>>(
            range.template get<Begin + Index::value>())...);
  }

  [[no_unique_address]] F callable_;
};

namespace shared_details {

// Layout of a parameter list derived from the callables: an empty signature
// keeps the placeholder cell, so slot_list_t decides lazily.
template <class List>
using layout_of = detail::aligned_slot_layout<0, detail::slot_list_t<List>>;

// One stage base. Its begin offset comes from the callable pack and its stage
// number is "bases collected so far" (this_list::length), so neither an index
// list nor the parameter list is a template argument anywhere.
template <class Callables>
struct stage_base_of;

template <class... F>
struct stage_base_of<exp_list<F...>> {
  template <class this_list, class Fn>
  using apply = shared_function_binder<
      typename layout_of<parameter_list<F...>>::range_type,
      starts<F...>[this_list::length], Fn, this_list::length>;
};

template <class Callables>
struct stage_bases;

template <class... F>
struct stage_bases<exp_list<F...>> {
  using type = typename meta_ios::meta_pipe<meta_iostream::meta_istream_list<F...>>
      ::template all_to<meta_iostream::meta_transform_ostream<
          exp_list<>, stage_base_of<exp_list<F...>>>>
      ::template run<>::type::to_t;
};

// The stage bases unpacked into real bases. Each base carries its own parameter
// slice, and concatenating the slices gives the series' full argument list, so
// only the bases are passed in.
template <class Bases>
class series_impl;

template <class... Base>
class series_impl<exp_list<Base...>> : private Base... {
  using parameters = flatten<typename Base::argument_types...>;
  using slots = detail::slot_list_t<parameters>;
  using layout = detail::aligned_slot_layout<0, slots>;

 public:
  using range_type = typename layout::range_type;
  static constexpr std::size_t total_args = exp_size<parameters>;
  static constexpr std::size_t stage_count = sizeof...(Base);
  static constexpr std::size_t stack_bytes = total_args == 0 ? 0 : layout::bytes;

  template <std::size_t Index>
  using binder_type = exp_select<Index, exp_list<Base...>>;

  template <class... F>
    requires(sizeof...(F) == sizeof...(Base))
  explicit series_impl(F&&... callable)
      : Base(std::forward<F>(callable))... {}

  series_impl(series_impl const&) = delete;
  series_impl(series_impl&&) = delete;
  series_impl& operator=(series_impl const&) = delete;
  series_impl& operator=(series_impl&&) = delete;

  ~series_impl() { destroy(detail::reverse_slot_indices<total_args>{}); }

  template <class... Args>
    requires(sizeof...(Args) == total_args)
  void initialize(Args&&... args) {
    if (initialized_) throw exception{error::argument_overflow};
    try {
      initialize_slots(detail::slot_indices<total_args>{},
                       std::forward<Args>(args)...);
      initialized_ = true;
    } catch (...) {
      destroy(detail::reverse_slot_indices<total_args>{});
      throw;
    }
  }

  range_type arguments() & {
    if (!initialized_) throw exception{error::not_fully_bound};
    return range_type{storage_.data()};
  }

  template <std::size_t Index>
    requires(Index < stage_count)
  decltype(auto) call() {
    auto range = arguments();
    return static_cast<binder_type<Index>&>(*this)(range);
  }

 private:
  template <std::size_t Index, class Arg>
  void initialize_slot(Arg&& arg) {
    using parameter = exp_select<Index, parameters>;
    using cursor = typename layout::template cursor<Index>;
    using slot = typename cursor::type;
    static_assert(detail::slot_bindable_v<parameter, Arg&&>);
    if constexpr (detail::is_ref_slot_v<parameter>) {
      ::new (static_cast<void*>(cursor{}.address_of(storage_.data())))
          slot(detail::slot_address_from<parameter>(std::forward<Arg>(arg)));
    } else {
      ::new (static_cast<void*>(cursor{}.address_of(storage_.data())))
          slot(std::forward<Arg>(arg));
    }
    ++constructed_;
  }

  template <class... Index, class... Args>
  void initialize_slots(exp_list<Index...>, Args&&... args) {
    (initialize_slot<Index::value>(std::forward<Args>(args)), ...);
  }

  template <std::size_t Index>
  void destroy_slot(std::size_t constructed) noexcept {
    if (Index < constructed) {
      using cursor = typename layout::template cursor<Index>;
      cursor{}.destroy(storage_.data());
    }
  }

// meta_rostream hands the slots back last-first, so constructed_[0, n) is torn
// down in reverse construction order.
  template <class... Reverse>
  void destroy(exp_list<Reverse...>) noexcept {
    (destroy_slot<Reverse::value>(constructed_), ...);
    constructed_ = 0;
  }

  alignas(layout::alignment) std::array<std::byte, layout::bytes> storage_;
  std::size_t constructed_{};
  bool initialized_{};
};

// The public type carries only the callables: the parameter list and the
// per-stage bases are derived from them, so nothing deducible is written into
// the class name.
template <class... F>
using stage_bases_of = typename stage_bases<exp_list<F...>>::type;

template <class... F>
  requires(sizeof...(F) > 0)
class series : public series_impl<stage_bases_of<F...>> {
  using base = series_impl<stage_bases_of<F...>>;

 public:
  explicit series(F... callable) : base(std::move(callable)...) {}
};

}

template <class... F>
  requires(sizeof...(F) > 0)
auto link_shared(F&&... callable) {
  return shared_details::series<std::decay_t<F>...>(
      std::forward<F>(callable)...);
}

}