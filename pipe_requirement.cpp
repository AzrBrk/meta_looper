#include <cstdio>

#include "meta_core64.hpp"
#include "meta_stream.hpp"
#include "meta_objects.hpp"
#include "meta_iostream.hpp"
#include "meta_states.hpp"
#include "meta_stream64.hpp"
#include "meta_utilities.hpp"

using namespace meta_objects;
using namespace meta_iostream;
using namespace exp_utilities;

template<std::size_t Index, class TL>
struct simple_istream_payload : end_of_stream<Index == exp_size<TL>>
{
    static constexpr std::size_t index = Index;
    using list = TL;
};

struct ret_type {
    template<class this_payload>
    using apply = exp_select<this_payload::index, typename this_payload::list>;
};

struct advance_index {
    template<class this_payload, class ...>
    using apply = simple_istream_payload<this_payload::index + 1, typename this_payload::list>;
    template<class payload_from_is> requires (!no_arguments<payload_from_is>)
    using initialize = simple_istream_payload<0, payload_from_is>;
};

using simple_istream = meta_ret_object<advance_index, end_of_ret<ret_type>>;

struct node_survive {
    template<meta_core64::u8 W, meta_core64::u64, meta_core64::u64 U, meta_object_t Obj>
    static constexpr meta_core64::u64 value = [] {
        using namespace meta_stream64;
        if constexpr (W == meta_states::post_rec_exec) {
            if constexpr (uninitialized_meta_object_t<Obj> && meta_ios::pipe_upstream_died(U))
                return ops::with_obs(ops::stop(U), false);
            return ops::with_obs(ops::yield(U), initialized_meta_object_t<Obj>);
        } else if constexpr (W != meta_states::pre_rec_exec ||
                             uninitialized_meta_object_t<Obj>) {
            return ops::yield(U);
        } else if constexpr (eol<meta_produce_t<meta_invoke<Obj>>>) {
            return ops::stop(U);
        } else {
            return ops::gates(U, meta_core64::gates::defaults);
        }
    }();
};

int main(){
    using pipe_t = meta_ios::meta_pipe<meta_istream_list<int, double, char>>
            ::all_to<meta_aligned_iterator<>>
            ::all_to<meta_rostream<>, meta_ios::wait_for_end_con<>>
            ::run<simple_istream, meta_ios::node_con<node_survive, false, false>>;

    pipe_t::for_each([](auto pipe_view) {
        using view = decltype(pipe_view);
        using item = typename view::main_t;
        const auto round = static_cast<std::size_t>(pipe_view.index());
        std::printf("index of %zu offset = %zu\n", round, static_cast<std::size_t>(value_of<item>));
    });
}