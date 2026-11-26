#pragma once

// Minimal object-action helpers extracted from the old meta_loop64 so the
// sandbox does not pull the legacy 16-bit ISA. The sandbox will grow its own
// port instructions; these two templates stay as the "how to drive a meta
// object" primitive.

#include "meta_objects.hpp"

namespace loop_actions {

template <bool Init, bool Advance, class Gen>
struct gen_action {
  using type = Gen;
};

template <bool Advance, class Gen>
struct gen_action<true, Advance, Gen> {
  using type = meta_objects::meta_object_initialize<Gen>;
};

template <class Gen>
struct gen_action<false, true, Gen> {
  using type = meta_invoke<Gen>;
};

template <bool Init, bool Receive, class Rec, class Gen>
struct rec_action {
  using type = Rec;
};

template <bool Receive, class Rec, class Gen>
struct rec_action<true, Receive, Rec, Gen> {
  using type = meta_objects::meta_object_initialize<Rec>;
};

template <class Rec, class Gen>
struct rec_action<false, true, Rec, Gen> {
  using type = meta_objects::meta_object_invoke<Rec, Gen>;
};

}  // namespace loop_actions
