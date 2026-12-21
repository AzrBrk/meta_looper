#pragma once

// ============================================================================
// meta_stream: a compile-time pipeline (meta_pipe) on the two-word model.
//
// Each stage is a node (con, rec): the con is a condition Fn
//   template <u8 Window, u64 L, u64 U, class Obj> -> u64
// (the user Fn wrapped in meta_stream64::stream_cond64), the rec is a meta
// object receiver. One round folds from the generator toward the output: each
// node runs meta_loop64::step over its own (L, U) state, and the upstream
// produce becomes the next node's generator.
//
// Pipe-reserved USER bits (in the user word):
//   USER[45] = PIPE_UPSTREAM_DIED   read-only projection of the upstream liveness
//   USER[46] = PIPE_EMIT   whether a value received this round is passed downstream
//   USER[47] = PIPE_FLUSH  flush the final product on the round the node dies
//
// State. AGENTS.md rule 2: the pipe keeps no numeric or bool state in template
// parameters. Everything that survives a round boundary is a bit field of one of
// these words:
//   pipe register (pipe_control): PHASE(8) REMAINING(8) POS(32)   <- the pipe's own run state
//   liveness map  (pipe_control): bit k = node k alive, bit 0 = input-most node
//   node words    (pipe_node):    ::looper / ::user, one flag pair per node
// The fold threads one more word instead of a pile of bools:
//   fold word (pipe_control): HAS_VALUE / DIED of whatever feeds this node
// It is rebuilt at every level from the previous level's results, so it is a
// projection, never state: nothing in it outlives the level that made it. The
// same goes for the fold's node index, which is just sizeof...(Rest).
//
// 64 nodes stay supported because the liveness map is its own u64 and never
// travels through the 48-bit USER field. A node's death clears its bit; the main
// condition stops the pipe once the map is empty.
// ============================================================================

#include <functional>
#include <typeinfo>

#include "meta_stream64.hpp"
#include "meta_loop64.hpp"
#include "meta_iostream.hpp"

namespace meta_ios {
template <class C>
struct con {};
template <class M>
struct main_con {};
}  // namespace meta_ios

namespace meta_stream_details {
using namespace exp_utilities;
using namespace literal_types;
using namespace meta_objects;
using namespace meta_invoke_protocols;
using namespace meta_core64;

// ============================================================================
// 1) Pipe USER bits + seed words
// ============================================================================
inline constexpr u64 pipe_upstream_died_bit =
    meta_stream64::details::pipe_upstream_died_bit;
inline constexpr u64 pipe_emit_bit = meta_stream64::details::pipe_emit_bit;
inline constexpr u64 pipe_flush_bit = meta_stream64::details::pipe_flush_bit;

constexpr bool pipe_upstream_died(u64 word) noexcept {
  return (uw::user_v(word) & pipe_upstream_died_bit) != 0;
}

constexpr u64 with_pipe_upstream_died(u64 word, bool died) noexcept {
  return uw::with_user(word, (uw::user_v(word) & ~pipe_upstream_died_bit) |
                                (mask64(died) & pipe_upstream_died_bit));
}

// A freshly built node starts at POS 0 with a NOP mail; the gates are rebuilt by
// the con every window, so the seed gates byte is irrelevant.
inline constexpr u64 node_seed_L = lw::make(0, 0, 0, 0, 0);

// The seed USER bits: EMIT for a normal node, FLUSH for wait-for-end. The con's
// `yield` keeps USER untouched, so these survive the whole round and the engine
// reads them from the final user word.
constexpr u64 node_seed_U(bool flush) noexcept {
  const u64 bits = select64(flush, pipe_flush_bit, pipe_emit_bit);
  return uw::make(isa::encode(isa::f_nop, 0), bits);
}

// ============================================================================
// 2) Node condition
// ============================================================================
// node_con_t is the raw window Fn; the public aliases wrap it in the
// value-plane condition carrier (seed zero here: the stream rules latch their
// own bits) plus this Fn. The carrier is not a meta object, so the type-plane
// protocol never sees a half-usable object (AGENTS.md rule 9).
template <window_fn_t Fn, bool Advance, bool Flush, bool StopOnUpstreamEnd = true>
struct node_con_t : meta_stream64::forward_operand<Fn> {
  static constexpr bool flush = Flush;
  using stream = meta_stream64::stream_cond64<Fn, Advance>;

  template <u8 Window, u64 L, u64 U, meta_object_t Obj>
  static constexpr u64 value = [] {
    u64 w = stream::template value<Window, L, U, Obj>;
    if constexpr (!Advance) {
      w = meta_stream64::ops::with_gen(w, false);
    }
    // stream_cond64's window-2 init-failure rule is already gated on
    // `no_generator`: with a live upstream produce a receive-to-init receiver
    // (meta_aligned_iterator / meta_wire_iterator) initializes by receiving, so
    // no undo is needed here anymore.
    return w;
  }();

  template <u8 Window, u64 L, u64 U, meta_object_t Obj>
  static constexpr u64 pipe_request = stream::template request<Window, L, U, Obj>;

  template <u8 Window, u64 L, u64 U, meta_object_t Obj>
  static constexpr u8 pipe_drop_gates = static_cast<u8>(
      meta_stream64::details::drop_mask<Window, Obj>(L, U) |
      (Advance ? u8{0} : gates::gen));

  template <u8 Window>
  static constexpr u8 pipe_stop_gates(u64 word) noexcept {
    if constexpr (StopOnUpstreamEnd && Window == 3)
      return static_cast<u8>(mask8(pipe_upstream_died(word)) & gates::stop_mask);
    else
      return u8{0};
  }
};

template <window_fn_t Con>
using node_con_mso = meta_loop64::window_condition<u64{0}, Con>;

template <bool Advance>
using default_node_con =
    node_con_mso<node_con_t<meta_stream64::unchanged, Advance, false>>;
template <window_fn_t Fn = meta_stream64::unchanged, bool Advance = false,
          bool StopOnUpstreamEnd = true>
using node_con = node_con_mso<node_con_t<Fn, Advance, false, StopOnUpstreamEnd>>;
template <window_fn_t Fn = meta_stream64::unchanged, bool Advance = false,
          bool StopOnUpstreamEnd = true>
using wait_for_end_con = node_con_mso<node_con_t<Fn, Advance, true, StopOnUpstreamEnd>>;
// Node 0: wait-for-end while also advancing the source generator.
template <window_fn_t Fn = meta_stream64::unchanged, bool StopOnUpstreamEnd = true>
using wait_for_end_advance_con = wait_for_end_con<Fn, true, StopOnUpstreamEnd>;

// ============================================================================
// 3) Nodes and node lists (output -> input; head is the output node)
// ============================================================================
template <class Con, u64 L, u64 U, class Rec>
struct pipe_node {
  using con = Con;
  static constexpr u64 looper = L;
  static constexpr u64 user = U;
  using rec = Rec;
};

template <class... Nodes>
struct pipe_nodes {
  static constexpr std::size_t size = sizeof...(Nodes);
};

template <class Node, class List>
struct prepend_impl;
template <class Node, class... Nodes>
struct prepend_impl<Node, pipe_nodes<Nodes...>> {
  using type = pipe_nodes<Node, Nodes...>;
};
template <class Node, class List>
using prepend = typename prepend_impl<Node, List>::type;

template <class Nodes>
struct output_rec;
template <class Head, class... Rest>
struct output_rec<pipe_nodes<Head, Rest...>> {
  using type = typename Head::rec;
};

// The produce the output node would consume before any round runs: the second
// node's receiver (the node feeding the output), or the source for a single
// node. Carried in pipe_state::prev so the final view exposes it.
template <class Nodes, class Gen>
struct output_prev;
template <class Head, class Gen>
struct output_prev<pipe_nodes<Head>, Gen> {
  using type = Gen;
};
template <class Head, class Second, class... Rest, class Gen>
struct output_prev<pipe_nodes<Head, Second, Rest...>, Gen> {
  using type = typename Second::rec;
};

// ============================================================================
// 3b) Fork: one branch and the main line share the same source element frame.
// ============================================================================
template <std::size_t N>
inline constexpr u64 low_mask = N >= 64 ? ~u64{0} : ((u64{1} << N) - 1);

// The two end receivers merged into one product; pipe_view exposes .main() /
// .branch() through this.
template <class Main, class Branch>
struct pipe_fork {
  using main_t = Main;
  using branch_t = Branch;
};

template <class T>
struct fork_parts {
  using main_t = T;
  using branch_t = void;
  static constexpr bool forked = false;
};
template <class M, class B>
struct fork_parts<pipe_fork<M, B>> {
  using main_t = M;
  using branch_t = B;
  static constexpr bool forked = true;
};

template <class T>
struct branch_size_of { static constexpr std::size_t value = 0; };
template <class... Nodes>
struct branch_size_of<pipe_nodes<Nodes...>> {
  static constexpr std::size_t value = sizeof...(Nodes);
};

// Branch output receiver, or void when there is no branch.
template <class T>
struct branch_rec { using type = void; };
template <class Head, class... Rest>
struct branch_rec<pipe_nodes<Head, Rest...>> {
  using type = typename output_rec<pipe_nodes<Head, Rest...>>::type;
};

// ============================================================================
// 4) Pipe state layout: the register, the liveness map, and the chunk budget
// ============================================================================
// Everything that must survive a round boundary lives here as a bit field of one
// of two u64 words (AGENTS.md rule 2 - no numeric/bool state in template
// parameters, and flags are integers, never constexpr structs):
//
//   pipe register (u64):  PHASE(8) REMAINING(8) POS(32)
//   liveness map  (u64):  bit k = node k alive, bit 0 = input-most node
//
// The per-node words are flags as well (pipe_node::looper / ::user). A fold's
// induction values are recomputed from these words on every level, so they are
// projections and stay out of this page; the one exception is the fold word
// below, which is a word precisely so the fold threads no bools.
#ifndef META_PIPE_BUDGET
#define META_PIPE_BUDGET 64
#endif
inline constexpr std::size_t pipe_budget = META_PIPE_BUDGET;
static_assert(pipe_budget >= 1 && pipe_budget <= 255,
              "meta_pipe: the chunk budget must fit the u8 REMAINING field");

namespace pipe_control {
inline constexpr std::size_t phase_shift     = 0;   // u8
inline constexpr std::size_t remaining_shift = 8;   // u8
inline constexpr std::size_t pos_shift       = 16;  // u32

inline constexpr u64 phase_mask = u64{0xFF} << phase_shift;

inline constexpr u8 phase_run  = 0;   // rounds may run
inline constexpr u8 phase_more = 1;   // chunk spent, the loop lives on
inline constexpr u8 phase_done = 2;   // no round may run again

constexpr u64 make(u8 phase, u8 remaining, u32 pos) noexcept {
  return (u64{phase} << phase_shift) | (u64{remaining} << remaining_shift) |
         (u64{pos} << pos_shift);
}
constexpr u8 phase_v(u64 r) noexcept {
  return static_cast<u8>((r >> phase_shift) & 0xFF);
}
constexpr u8 remaining_v(u64 r) noexcept {
  return static_cast<u8>((r >> remaining_shift) & 0xFF);
}
constexpr u32 pos_v(u64 r) noexcept { return static_cast<u32>(r >> pos_shift); }

constexpr u64 with_phase(u64 r, u8 v) noexcept {
  return (r & ~phase_mask) | (u64{v} << phase_shift);
}

constexpr bool done(u64 r) noexcept { return phase_v(r) == phase_done; }
// This round is the last one this chunk may run.
constexpr bool spent(u64 r) noexcept { return remaining_v(r) <= 1; }
// No rounds left in this chunk.
constexpr bool empty(u64 r) noexcept { return remaining_v(r) == 0; }

// Round tail: POS + 1, REMAINING - 1 (saturating; 0 means "this chunk is spent").
constexpr u64 tick(u64 r) noexcept {
  const u8 left = remaining_v(r);
  return make(phase_v(r), static_cast<u8>(left - static_cast<u8>(left != 0)),
              pos_v(r) + 1);
}
// Enter a chunk: a state handed over by the previous chunk arrives empty
// (REMAINING 0, PHASE more) and gets a full budget back; a state inside a chunk
// (and a fresh pipe) is left alone.
constexpr u64 refill(u64 r) noexcept {
  return select64(empty(r), make(phase_run, static_cast<u8>(pipe_budget), pos_v(r)),
                  r);
}
constexpr u64 more_value(u64 r) noexcept { return with_phase(r, phase_more); }
constexpr u64 done_value(u64 r) noexcept { return with_phase(r, phase_done); }

// Liveness map accessors: bit k = node k alive.
constexpr u64 live_bit(std::size_t index) noexcept { return u64{1} << index; }
constexpr bool alive(u64 live, std::size_t index) noexcept {
  return ((live >> index) & 1) != 0;
}

// The fold word: the two upstream signals a node fold consumes, packed so the
// fold threads one u64 instead of a pile of bools (AGENTS.md rule 2). It is
// rebuilt at every level from the previous level's results - never stored.
//   bit 0  HAS_VALUE  the value entering this node exists
//   bit 1  DIED       the node that produced it is gone
inline constexpr u64 fold_has_value_bit = u64{1} << 0;
inline constexpr u64 fold_died_bit      = u64{1} << 1;

constexpr u64 fold_bits(bool has_value, bool died) noexcept {
  return (mask64(has_value) & fold_has_value_bit) |
         (mask64(died) & fold_died_bit);
}
constexpr bool fold_has_value(u64 f) noexcept {
  return (f & fold_has_value_bit) != 0;
}
constexpr bool fold_died(u64 f) noexcept { return (f & fold_died_bit) != 0; }
// The main line enters the fold with a value and no dead upstream.
inline constexpr u64 fold_seed = fold_has_value_bit;
}  // namespace pipe_control

// ============================================================================
// 5) One node step (meta_loop64::step over the node's own two words)
// ============================================================================

// The con actually run for one round: the node's con, plus the upstream signals.
// Both signals are bits of the fold word (pipe_control::fold_bits):
//   DIED      projected into USER for the condition's termination policy.
//   !HAS_VALUE upstream produced nothing -> skip default receive and observation.
//             Explicit gates still apply.
template <meta_loop64::window_condition_t Con, u64 Fold>
struct node_step_cond : meta_stream64::forward_operand<typename Con::function> {
  template <u64 L, meta_object_t Rec>
  static constexpr u64 single_looper =
      meta_stream64::stream_cond64<>::template single_looper<L, Rec>;

  static constexpr bool has_value = pipe_control::fold_has_value(Fold);
  static constexpr bool upstream_died = pipe_control::fold_died(Fold);
  using fn = typename Con::function;

  template <u8 Window, u64 L, u64 U, meta_object_t Obj>
  static constexpr u64 value = [] {
    if constexpr (requires { fn::template pipe_request<Window, L, U, Obj>; })
      return with_pipe_upstream_died(fn::template pipe_request<Window, L, U, Obj>,
                                     upstream_died);
    else
      return with_pipe_upstream_died(fn::template value<Window, L, U, Obj>,
                                     upstream_died);
  }();

  template <u8 Window>
  static constexpr u8 stop_gates(u64 word) noexcept {
    if constexpr (requires { fn::template pipe_stop_gates<Window>(word); })
      return fn::template pipe_stop_gates<Window>(word);
    else
      return u8{0};
  }

  template <u8 Window, u64 L, u64 U, meta_object_t Obj>
  static constexpr u8 stream_drop_gates = [] {
    if constexpr (requires { fn::template pipe_drop_gates<Window, L, U, Obj>; })
      return fn::template pipe_drop_gates<Window, L, U, Obj>;
    else
      return u8{0};
  }();

  template <u8 Window, u16 Seed, u64 L, u64 U, meta_object_t Obj>
  static constexpr u8 post_drop_gates = [] {
    u8 drop = stream_drop_gates<Window, L, U, Obj>;
    if constexpr (!has_value && (Window == 2 || Window == 3)) {
      constexpr u16 mail = uw::mail_v(U);
      // A non-rebuilding instruction (e.g. TIMER) keeps the seed's gate request.
      constexpr u16 gate_mail = select16(isa::d_rebuild_v(isa::decode(mail)),
                                         mail, Seed);
      constexpr u8 explicit_gates = select8(isa::is_nop(gate_mail), u8{0},
                                           isa::d_gates_v(isa::decode(gate_mail)));
      constexpr u8 defaults = Window == 2 ? gates::rec | gates::obs : gates::obs;
      drop |= static_cast<u8>(defaults & ~explicit_gates);
    }
    return static_cast<u8>(drop | stop_gates<Window>(U));
  }();
};

// One node step. The node's own words are L / U; everything the fold threads in
// is the fold word `Fold`.
template <class Con, u64 L, u64 U, class Rec, class Gen, u64 Fold>
struct pipe_node_step {
  static constexpr bool fold_has_value_ = pipe_control::fold_has_value(Fold);

  using cond = node_step_cond<Con, Fold>;
  static constexpr u64 input = with_pipe_upstream_died(U, cond::upstream_died);
  // The fold rebinds upstream every round. A popped slot stays disconnected.
  using bound = decltype([] {
    if constexpr (lw::flag_v(L, meta_stream64::details::no_generator_flag))
      return meta_loop64::single_state<L, input, Rec, cond>{};
    else
      return meta_loop64::state<L, input, Rec, Gen, cond>{};
  }());
  using st = meta_loop64::step<bound>;

  // Death depends solely on the con clearing CONT.
  static constexpr bool just_died = !st::cont;

  // The emit/flush bits the con left in the final user word.
  static constexpr u64 out_U = st::next::U;
  static constexpr bool emit_flag  = (uw::user_v(out_U) & pipe_emit_bit) != 0;
  static constexpr bool flush_flag = (uw::user_v(out_U) & pipe_flush_bit) != 0;

  static constexpr bool has_produce = exp_utilities::has_type<typename st::next::rec>;

  // A live node can emit when upstream produced this round; an explicit
  // receive without new input only updates local state. A dying node may flush.
  static constexpr bool emitted =
      has_produce &&
      ((fold_has_value_ && st::cont && emit_flag) || (just_died && flush_flag));

  using node = pipe_node<Con, st::next::L, with_pipe_upstream_died(out_U, false),
                         typename st::next::rec>;
  using rec_out = typename st::next::rec;
  using gen_out = typename st::next::source;
  static constexpr bool observed = [] {
    if constexpr (!st::halt2 && st::w3::staged &&
                  (cond::template stop_gates<3>(st::R3) & gates::cont) != 0) {
      // A stop-after-receive policy does not hide a callback requested in W3.
      constexpr u8 stream_drop =
          cond::template stream_drop_gates<3, st::L3, st::R3, typename st::rec1>;
      return st::obs && (lw::gates_v(st::w3::applied) & ~stream_drop & gates::cont) != 0;
    } else {
      return st::observed;
    }
  }();

  // What the next node (closer to the output) sees from this one.
  static constexpr u64 fold_out = pipe_control::fold_bits(emitted, just_died);
};

// ============================================================================
// 6) The fold: input-most -> output, threading the upstream produce.
// ============================================================================

// Only the input-most node owns the source generator; its advanced form becomes
// the pipe's generator for the next round. Middle nodes keep the threaded form.
template <bool IsInputMost, class StepGen, class ThreadedGen>
struct fold_gen_out {
  using type = ThreadedGen;
};
template <class StepGen, class ThreadedGen>
struct fold_gen_out<true, StepGen, ThreadedGen> {
  using type = StepGen;
};

template <bool Alive, u64 Bit, u64 Mask, u64 Fold, class GenOut, class InValue,
          class Node>
struct pipe_fold_node;

// A dead node is not called, stays verbatim and emits nothing.
template <u64 Bit, u64 Mask, u64 Fold, class GenOut, class InValue, class Node>
struct pipe_fold_node<false, Bit, Mask, Fold, GenOut, InValue, Node> {
  using node = Node;
  using out = typename Node::rec;
  using gen_out = GenOut;
  static constexpr bool observed = false;
  static constexpr u64 mask = Mask;
  static constexpr u64 fold_out = pipe_control::fold_bits(false, false);
};

// A live node takes one step.
template <u64 Bit, u64 Mask, u64 Fold, class GenOut, class InValue, class Node>
struct pipe_fold_node<true, Bit, Mask, Fold, GenOut, InValue, Node> {
  using step = pipe_node_step<typename Node::con, Node::looper, Node::user,
                              typename Node::rec, InValue, Fold>;
  using node = typename step::node;
  using out = typename step::rec_out;
  // Bit == 1 is the input-most node: only it owns the source generator.
  using gen_out = typename fold_gen_out<(Bit == 1), typename step::gen_out,
                                        GenOut>::type;
  static constexpr bool observed = step::observed;
  // just_died is 0/1; multiplying by this node's one-hot Bit clears it.
  static constexpr u64 mask = Mask & ~(u64{step::just_died} * Bit);
  static constexpr u64 fold_out = step::fold_out;
};

// `Fold` is the fold word entering the fold: HAS_VALUE / DIED of whatever feeds
// the input-most node (a filter's swallow, or the branch source dying).
template <class Nodes, u64 Mask, class InValue, u64 Fold>
struct pipe_fold;

template <u64 Mask, class InValue, u64 Fold>
struct pipe_fold<pipe_nodes<>, Mask, InValue, Fold> {
  using nodes = pipe_nodes<>;
  using out = InValue;
  using prev = InValue;
  using gen_out = InValue;
  static constexpr bool observed = false;
  static constexpr u64 mask = Mask;
  static constexpr u64 fold_out = Fold;   // the seed reaches the input-most node
};

template <class Head, class... Rest, u64 Mask, class InValue, u64 Fold>
struct pipe_fold<pipe_nodes<Head, Rest...>, Mask, InValue, Fold> {
  // The input-most node is index 0, so the number of nodes still unprocessed is
  // this node's index - a projection of the fold position, not pipe state.
  static constexpr std::size_t index = sizeof...(Rest);
  static constexpr bool is_input_most = (sizeof...(Rest) == 0);
  static constexpr bool alive = pipe_control::alive(Mask, index);

  // Fold the input side first, then this head (closer to the output).
  using inner = pipe_fold<pipe_nodes<Rest...>, Mask, InValue, Fold>;

  // The fold word this node runs with: the seed for the input-most node, the
  // inner level's own results otherwise. Death keeps reading the liveness map,
  // as it always has: nodes below die one round before the ones above them.
  static constexpr u64 node_fold = pipe_control::fold_bits(
      is_input_most ? pipe_control::fold_has_value(Fold)
                    : pipe_control::fold_has_value(inner::fold_out),
      is_input_most ? pipe_control::fold_died(Fold)
                    : !pipe_control::alive(inner::mask, index - 1));

  using node_result =
      pipe_fold_node<alive, pipe_control::live_bit(index), inner::mask, node_fold,
                     typename inner::gen_out, typename inner::out, Head>;

  using nodes = prepend<typename node_result::node, typename inner::nodes>;
  using out = typename node_result::out;
  // The produce the output node consumed this round: the inner fold's result.
  // Only the outermost level's value is used (by pipe_round).
  using prev = typename inner::out;
  using gen_out = typename node_result::gen_out;

  static constexpr bool observed = node_result::observed;
  static constexpr u64 mask = node_result::mask;
  static constexpr u64 fold_out = node_result::fold_out;
};

// ============================================================================
// 7) Pipe state, one round, and the view
// ============================================================================
// The whole resumable state: the pipe register + the liveness map (both
// pipe_control bit fields) plus types. No loose numeric/bool parameter.
template <class Main, class Nodes, class Gen, class Branch, u64 Reg, u64 Live,
          class Prev>
struct pipe_state {
  using main = Main;
  using nodes = Nodes;
  using gen = Gen;
  using branch = Branch;
  // The produce the output node consumed last round (threaded from the input
  // side by the fold), not the source generator.
  using prev = Prev;
  static constexpr u64 reg = Reg;    // pipe_control: PHASE / REMAINING / POS
  static constexpr u64 live = Live;  // liveness map
};

// The default main: stop once every node is dead (liveness map == 0).
struct pipe_main_fn {
  template <u64 Bitmap, class Out>
  static constexpr bool cont = (Bitmap != 0);
};

// Forked product: pipe_fork<Main, Branch>, otherwise the main product alone.
template <bool Forked, class MainOut, class BranchOut>
struct fork_out { using type = MainOut; };
template <class MainOut, class BranchOut>
struct fork_out<true, MainOut, BranchOut> {
  using type = pipe_fork<MainOut, BranchOut>;
};

// Branch produce: meta_produce_t when forked, void otherwise (never instantiate
// the void branch product).
template <bool Forked, class Branch>
struct branch_produce { using type = void; };
template <class Branch>
struct branch_produce<true, Branch> { using type = meta_produce_t<Branch>; };

// The per-round view a for_each callback receives. The round number is the
// register's POS field, so the view carries the register word, not a bare index.
template <class To, class From, u64 Reg, std::size_t BranchNodes = 0>
struct pipe_view {
  using to = To;
  using from = From;
  using to_t = get_type<to>;
  using from_t = get_type<from>;
  using cache = meta_produce_t<from>;
  static constexpr u64 reg = Reg;   // pipe_control bit fields
  static constexpr u32 index_v = pipe_control::pos_v(Reg);
  static constexpr std::size_t branch_nodes = BranchNodes;

  using parts = fork_parts<to>;
  static constexpr bool forked = parts::forked;
  using main_t = meta_produce_t<typename parts::main_t>;
  using branch_t = typename branch_produce<forked, typename parts::branch_t>::type;

  consteval u32 index() const noexcept { return index_v; }
  consteval auto value() const { return value_of<to_t>; }
  consteval std::size_t left() const { return exp_size<from_t>; }
  constexpr auto object() const { return to_t{}; }
  constexpr auto main() const { return main_t{}; }
  constexpr auto branch() const requires forked { return branch_t{}; }
  consteval const std::type_info& target_type() const { return typeid(to_t); }
};

// A branch round: run the whole fold over the branch, feeding it the element the
// main line consumed this round. `Fold`'s DIED bit = the main source node died.
template <bool Forked, class Branch, class InValue, u64 Mask, u64 Fold>
struct pipe_branch_fold {
  using nodes = void;
  using out = void;
  static constexpr u64 mask = 0;
};
template <class Branch, class InValue, u64 Mask, u64 Fold>
struct pipe_branch_fold<true, Branch, InValue, Mask, Fold> {
  using folded = pipe_fold<Branch, Mask, InValue, Fold>;
  using nodes = typename folded::nodes;
  using out = typename folded::out;
  static constexpr u64 mask = folded::mask;
};

// One round over `State`, with the register it starts from. `Reg` is the entry
// state's own register, except inside a chunk, where it is the same state with
// its budget refilled - so a chunk never needs a second pipe_state type.
template <class State, u64 Reg = State::reg>
struct pipe_round {
  using main = typename State::main;
  using nodes = typename State::nodes;
  using gen = typename State::gen;
  using branch = typename State::branch;
  static constexpr u64 reg = Reg;
  static constexpr u64 live = State::live;

  static constexpr bool forked = !std::is_void_v<branch>;
  static constexpr std::size_t main_nodes = nodes::size;
  static constexpr std::size_t branch_nodes = branch_size_of<branch>::value;

  // The liveness map has two segments: main bits 0..M-1, branch M..M+B-1.
  static constexpr u64 mask_main = live & low_mask<main_nodes>;
  static constexpr u64 mask_branch =
      forked ? ((live >> main_nodes) & low_mask<branch_nodes>) : u64{0};

  using folded = pipe_fold<nodes, mask_main, gen, pipe_control::fold_seed>;
  using branch_fold = pipe_branch_fold<
      forked, branch, typename folded::gen_out, mask_branch,
      pipe_control::fold_bits(true, (folded::mask & 1) == 0)>;

  using new_nodes = typename folded::nodes;
  using new_branch = typename branch_fold::nodes;
  using out = typename fork_out<forked, typename folded::out,
                                typename branch_fold::out>::type;
  using prev = typename folded::prev;
  using gen_out = typename folded::gen_out;

  static constexpr u64 new_live =
      folded::mask | (branch_fold::mask << main_nodes);

  // main reads the main-line mask only; branch liveness never keeps the pipe
  // alive by itself.
  static constexpr bool main_cont = main::template cont<folded::mask, out>;

  // Observe once per round, gated by the output node's own OBS/CONT, before
  // any stop-after-receive policy. main_cont is the loop
  // continuation, a separate decision, not a callback gate.
  static constexpr bool observe_ = folded::observed;

  // The next register: one tick, then the PHASE for whoever reads it next.
  //   !main_cont          -> done   (nothing may run again)
  //   budget exhausted    -> more   (a chunk boundary; the driver hands over)
  //   otherwise           -> run
  static constexpr u64 ticked = pipe_control::tick(reg);
  static constexpr u64 new_reg = select64(
      !main_cont, pipe_control::done_value(ticked),
      select64(pipe_control::empty(ticked), pipe_control::more_value(ticked),
               ticked));

  using next = pipe_state<main, new_nodes, gen_out, new_branch, new_reg, new_live,
                          prev>;
  using view = pipe_view<out, prev, reg, branch_nodes>;
};

// ============================================================================
// 8) Chunked driver: bound the per-round template recursion.
// ============================================================================
// The pipe is data-driven (runs until the liveness map is empty), so a deep pipe
// recurses one template level per round. A chunk budget bounds that: one chunk
// runs up to `pipe_budget` rounds (the REMAINING field) and stops on a resumable
// state; the outer driver opens the next chunk. The per-round walk is lazy
// (consteval functions over the `rest` alias), so the template depth is the
// chunk count, not the round count.

// Final view of a terminated pipe.
template <class State>
struct pipe_final_view {
  using main_out = typename output_rec<typename State::nodes>::type;
  using branch_out = typename branch_rec<typename State::branch>::type;
  using final_out =
      typename fork_out<!std::is_void_v<typename State::branch>, main_out,
                        branch_out>::type;
  using view =
      pipe_view<final_out, typename State::prev, State::reg,
                branch_size_of<typename State::branch>::value>;
};

template <class State, bool Ended>
struct pipe_driver_impl;

// Phase dispatch: `Ended` is read from the state's own register, so no caller
// has to thread a continuation flag alongside the state.
template <class State>
using pipe_driver = pipe_driver_impl<State, pipe_control::done(State::reg)>;

// One chunk: up to REMAINING rounds of the register's budget. The recursion is
// lazy (consteval functions over the `rest` alias), so the template depth stays
// bounded by the budget, not the round count.
template <class State>
struct pipe_chunk {
  // A fresh state arrives with a full budget; one handed over by the previous
  // chunk arrives spent (REMAINING 0, PHASE more) and is refilled here. `refill`
  // is a pure register rewrite, so no extra pipe_state type is produced.
  static constexpr u64 start_reg = pipe_control::refill(State::reg);
  using round = pipe_round<State, start_reg>;
  using next_state = typename round::next;
  using rest = pipe_chunk<next_state>;

  static constexpr bool ended = !round::main_cont;               // loop ended this round
  static constexpr bool spent = pipe_control::spent(start_reg);   // last round of this chunk

  // Does the loop continue past this chunk?
  static consteval bool has_more_fn() {
    if constexpr (spent) return round::main_cont;
    else if constexpr (ended) return false;
    else return rest::has_more_fn();
  }

  // The resumable state (the state after this chunk's rounds). pipe_round has
  // already stamped its PHASE (done / more / run).
  static consteval auto next_state_fn() {
    if constexpr (spent || ended)
      return std::type_identity<next_state>{};
    else
      return rest::next_state_fn();
  }

  // The final view if the loop ends within this chunk.
  static consteval auto feed_fn() {
    if constexpr (spent || ended)
      return std::type_identity<typename pipe_final_view<next_state>::view>{};
    else
      return rest::feed_fn();
  }

  // Does any round observe from here to the end of this chunk? Keep the search
  // behind a function so type-only pipe evaluation does not instantiate it.
  // `if constexpr` bounds the search to this chunk and stops at the first hit.
  static consteval bool observes_fn() {
    if constexpr (round::observe_) return true;
    else if constexpr (ended || spent) return false;
    else return rest::observes_fn();
  }

  // Does any of the next N rounds observe? (N arguments remain to consume)
  template <std::size_t N, bool Across = false>
  static consteval bool observes_within_fn() {
    if constexpr (N == 0) return false;
    else if constexpr (round::observe_) return true;
    else if constexpr (ended) return false;
    else if constexpr (spent)
      return Across &&
             pipe_driver<next_state>::template observes_within_fn<N>();
    else if constexpr (N == 1) return false;
    else return rest::template observes_within_fn<N - 1, Across>();
  }

  // for_each (value plane).
  template <class F, class... A>
  static constexpr decltype(auto) for_each(F&& f, A&&... a) {
    if constexpr (spent || ended) {
      if constexpr (round::observe_)
        return std::invoke(f, typename round::view{}, std::forward<A>(a)...);
      else return;
    } else if constexpr (round::observe_) {
      using view = typename round::view;
      using R = std::invoke_result_t<F&, view, A...>;
      using D = std::remove_cvref_t<R>;
      if constexpr (std::is_same_v<D, meta_core64::control::stop_t>) {
        return std::invoke(f, view{}, std::forward<A>(a)...);
      } else if constexpr (std::is_same_v<D, meta_core64::control::skip_t> ||
                           std::is_same_v<D, meta_core64::control::yield_t>) {
        (void)std::invoke(f, view{}, std::forward<A>(a)...);
        return rest::for_each(std::forward<F>(f), std::forward<A>(a)...);
      } else {
        if constexpr (!rest::observes_fn()) {
          return std::invoke(f, view{}, std::forward<A>(a)...);
        } else {
          (void)std::invoke(f, view{}, std::forward<A>(a)...);
          return rest::for_each(std::forward<F>(f), std::forward<A>(a)...);
        }
      }
    } else {
      return rest::for_each(std::forward<F>(f), std::forward<A>(a)...);
    }
  }

  // forward_tail: consume `first`, recurse into the rest or the next chunk.
  template <class F, class First, class... Rest>
  static constexpr decltype(auto) forward_tail(F&& f, First&&, Rest&&... rest) {
    if constexpr (spent)
      return pipe_driver<next_state>::for_each_forward(
          std::forward<F>(f), std::forward<Rest>(rest)...);
    else
      return rest::for_each_forward(std::forward<F>(f),
                                    std::forward<Rest>(rest)...);
  }

  // for_each_forward (consuming).
  template <class F, class First, class... Rest>
  static constexpr decltype(auto) for_each_forward(F&& f, First&& first,
                                                   Rest&&... rest) {
    constexpr bool no_more = sizeof...(Rest) == 0;
    if constexpr (no_more) {
      if constexpr (round::observe_) {
        using view = typename round::view;
        using R = std::invoke_result_t<F&, view, First>;
        using D = std::remove_cvref_t<R>;
        if constexpr (std::is_same_v<D, meta_core64::control::stop_t> ||
                      std::is_same_v<D, meta_core64::control::skip_t> ||
                      std::is_same_v<D, meta_core64::control::yield_t>) {
          (void)std::invoke(f, view{}, std::forward<First>(first));
          return;
        } else {
          return std::invoke(f, view{}, std::forward<First>(first));
        }
      } else {
        return;
      }
    } else if constexpr (round::observe_) {
      using view = typename round::view;
      using R = std::invoke_result_t<F&, view, First>;
      using D = std::remove_cvref_t<R>;
      if constexpr (std::is_same_v<D, meta_core64::control::stop_t>) {
        return std::invoke(f, view{}, std::forward<First>(first));
      } else if constexpr (std::is_same_v<D, meta_core64::control::skip_t> ||
                           std::is_same_v<D, meta_core64::control::yield_t>) {
        (void)std::invoke(f, view{}, std::forward<First>(first));
        return forward_tail(std::forward<F>(f), std::forward<First>(first),
                            std::forward<Rest>(rest)...);
      } else {
        constexpr bool future = [] {
          if constexpr (spent)
            return pipe_driver<next_state>::
                template observes_within_fn<sizeof...(Rest)>();
          else
            return rest::template observes_within_fn<sizeof...(Rest)>();
        }();
        if constexpr (!future) {
          return std::invoke(f, view{}, std::forward<First>(first));
        } else {
          (void)std::invoke(f, view{}, std::forward<First>(first));
          return forward_tail(std::forward<F>(f), std::forward<First>(first),
                              std::forward<Rest>(rest)...);
        }
      }
    } else {
      return forward_tail(std::forward<F>(f), std::forward<First>(first),
                          std::forward<Rest>(rest)...);
    }
  }
};

// The outer driver: opens chunks until the loop ends.
// The outer driver: opens chunks until the loop ends. PHASE lives in the state's
// register, so `Ended` is a projection of it, not a separate piece of state.
template <class State, bool Ended>
struct pipe_driver_impl;

// Ended: no round runs; the final view is the state itself.
template <class State>
struct pipe_driver_impl<State, true> {
  using type = typename pipe_final_view<State>::view;
  template <class F, class... A>
  static constexpr void for_each(F&&, A&&...) noexcept {}
  template <class F, class First, class... A>
  static constexpr void for_each_forward(F&&, First&&, A&&...) noexcept {}
  static consteval bool observes_fn() { return false; }
  template <std::size_t N>
  static consteval bool observes_within_fn() { return false; }
};

template <class State>
struct pipe_driver_impl<State, false> {
  using chunk = pipe_chunk<State>;

  static consteval bool has_more_fn() { return chunk::has_more_fn(); }
  static consteval auto resume_state_fn() { return chunk::next_state_fn(); }
  using resume_state = typename decltype(resume_state_fn())::type;
  using next = pipe_driver_impl<resume_state,
                                pipe_control::done(resume_state::reg)>;

  using type = typename decltype([] {
    if constexpr (has_more_fn())
      return std::type_identity<typename next::type>{};
    else
      return chunk::feed_fn();
  }())::type;

  // Cross-chunk observation lookahead is only needed by the callback path.
  static consteval bool observes_fn() {
    if constexpr (chunk::observes_fn()) return true;
    else if constexpr (has_more_fn()) return next::observes_fn();
    else return false;
  }
  template <std::size_t N>
  static consteval bool observes_within_fn() {
    return chunk::template observes_within_fn<N, true>();
  }

  template <class F, class... A>
  static constexpr decltype(auto) for_each(F&& f, A&&... a) {
    if constexpr (has_more_fn()) {
      using r = decltype(chunk::for_each(std::forward<F>(f), std::forward<A>(a)...));
      if constexpr (std::is_same_v<std::remove_cvref_t<r>,
                                   meta_core64::control::stop_t>) {
        return chunk::for_each(std::forward<F>(f), std::forward<A>(a)...);
      } else if constexpr (next::observes_fn()) {
        (void)chunk::for_each(std::forward<F>(f), std::forward<A>(a)...);
        return next::for_each(std::forward<F>(f), std::forward<A>(a)...);
      } else {
        return chunk::for_each(std::forward<F>(f), std::forward<A>(a)...);
      }
    } else {
      return chunk::for_each(std::forward<F>(f), std::forward<A>(a)...);
    }
  }

  template <class F, class First, class... A>
  static constexpr decltype(auto) for_each_forward(F&& f, First&& first,
                                                   A&&... a) {
    return chunk::for_each_forward(std::forward<F>(f),
                                   std::forward<First>(first),
                                   std::forward<A>(a)...);
  }
};

// ============================================================================
// 9) Public runner: initial register + liveness map, for_each / type
// ============================================================================
template <class Main, class Nodes, class Gen, class Branch = void>
struct meta_pipe_runner {
  static_assert(Nodes::size >= 1, "meta_pipe: run<> needs at least one node");
  static constexpr std::size_t main_nodes = Nodes::size;
  static constexpr std::size_t branch_nodes = branch_size_of<Branch>::value;
  static_assert(main_nodes + branch_nodes <= 64,
                "meta_pipe: the liveness map has only 64 bits "
                "(main + branch)");

  static constexpr u64 initial_mask =
      low_mask<main_nodes> |
      (branch_nodes != 0 ? (low_mask<branch_nodes> << main_nodes) : u64{0});
  // A fresh pipe starts at POS 0 with a full chunk budget. When the main closes
  // the master gate up front, PHASE starts at done and no round runs at all (the
  // receivers stay uninitialized) - the old `start` flag is now a register bit.
  static constexpr bool start = Main::template cont<initial_mask, void>;
  static constexpr u64 initial_reg = pipe_control::make(
      static_cast<u8>(select8(start, pipe_control::phase_run,
                              pipe_control::phase_done)),
      static_cast<u8>(pipe_budget), 0);
  using state = pipe_state<Main, Nodes, Gen, Branch, initial_reg, initial_mask,
                           typename output_prev<Nodes, Gen>::type>;
  using engine = pipe_driver<state>;
  using type = typename engine::type;

  template <class F, class... A>
  static constexpr decltype(auto) for_each(F&& f, A&&... a) {
    return engine::for_each(std::forward<F>(f), std::forward<A>(a)...);
  }

  template <class F, class First, class... A>
  static constexpr decltype(auto) for_each_forward(F&& f, First&& first,
                                                   A&&... a) {
    return engine::for_each_forward(std::forward<F>(f),
                                    std::forward<First>(first),
                                    std::forward<A>(a)...);
  }
};

// Explicit default-con marker unwrapping: accepts con<C> and a bare con type.
template <class T>
struct unwrap_con {
  using type = T;
};
template <class C>
struct unwrap_con<meta_ios::con<C>> {
  using type = C;
};
template <class T>
struct unwrap_main {
  using type = T;
};
template <class M>
struct unwrap_main<meta_ios::main_con<M>> {
  using type = M;
};

// Build a node from a con descriptor + receiver, seeding the words.
template <class Con, class Rec>
struct make_pipe_node {
  using node = pipe_node<Con, node_seed_L, node_seed_U(Con::function::flush), Rec>;
};

// run<Rec, Con>: append the final node (Rec == void appends nothing).
struct unwrap_con_fn {
  template <class T>
  using apply = typename unwrap_con<T>::type;
};

template <class Nodes, class Rec, class Con>
struct builder_run_nodes {
  using type = Nodes;
};
template <class Nodes, class Rec, class Con>
  requires(!std::is_void_v<Rec>)
struct builder_run_nodes<Nodes, Rec, Con> {
  using con = select_if_t<
      std::is_void_v<Con>,
      always_fn<default_node_con<Nodes::size == 0>>,
      unwrap_con_fn,
      Con>;
  using type = prepend<typename make_pipe_node<con, Rec>::node, Nodes>;
};

// After fork, all_to attaches to the branch (the main line is already written).
template <bool Forked, class Nodes, class Branch, class Node>
struct builder_append {
  using nodes = prepend<Node, Nodes>;
  using branch = Branch;
};
template <class Nodes, class Branch, class Node>
struct builder_append<true, Nodes, Branch, Node> {
  using nodes = Nodes;
  using branch = prepend<Node, Branch>;
};

template <class Nodes, class Gen, class Branch = void>
struct meta_pipe_builder {
  static constexpr bool forked = !std::is_void_v<Branch>;

  // all_to<Rec, Con>: prepend a node (ranges style: gen -> output order).
  // After fork it attaches to the branch; the con's `Advance` keeps using the
  // main-line size (branch nodes never advance the source).
  template <class Rec, class Con = default_node_con<Nodes::size == 0>>
  using all_to = meta_pipe_builder<
      typename builder_append<
          forked, Nodes, Branch,
          typename make_pipe_node<typename unwrap_con<Con>::type, Rec>::node>::nodes,
      Gen,
      typename builder_append<
          forked, Nodes, Branch,
          typename make_pipe_node<typename unwrap_con<Con>::type, Rec>::node>::branch>;

  // fork<Rec, Con>: attach a branch, sharing the source element with the main line.
  template <class Rec, class Con = default_node_con<false>>
  using fork = meta_pipe_builder<
      Nodes, Gen,
      pipe_nodes<typename make_pipe_node<typename unwrap_con<Con>::type,
                                         Rec>::node>>;

  template <class Rec = void, class Con = void, class Main = pipe_main_fn>
  using run = meta_pipe_runner<
      typename unwrap_main<Main>::type,
      typename builder_run_nodes<Nodes, Rec, Con>::type, Gen, Branch>;

  using gen = Gen;
};

}  // namespace meta_stream_details

namespace meta_ios {
using meta_stream_details::pipe_node;
using meta_stream_details::pipe_nodes;
using meta_stream_details::node_con;
using meta_stream_details::wait_for_end_con;
using meta_stream_details::wait_for_end_advance_con;
using meta_stream_details::default_node_con;
using meta_stream_details::pipe_main_fn;
using meta_stream_details::pipe_view;
using meta_stream_details::pipe_upstream_died;
using meta_stream_details::pipe_emit_bit;
using meta_stream_details::pipe_flush_bit;

// A node con's user Fn may return skip_t / yield_t / stop_t.
using meta_core64::control::skip_t;
using meta_core64::control::yield_t;
using meta_core64::control::stop_t;
using meta_core64::control::skip;
using meta_core64::control::yield;
using meta_core64::control::stop;

template <class Gen = meta_objects::meta_empty_o>
  requires meta_objects::meta_object_t<Gen>
struct meta_pipe {
  template <class Rec, class Con = meta_stream_details::default_node_con<true>>
  using all_to = meta_stream_details::meta_pipe_builder<
      meta_stream_details::pipe_nodes<
          typename meta_stream_details::make_pipe_node<
              typename meta_stream_details::unwrap_con<Con>::type, Rec>::node>,
      Gen>;

  // fork<Rec, Con>: several main nodes plus several branch nodes sharing the
  // same source element; all_to written after fork attaches to the branch.
  template <class Rec, class Con = meta_stream_details::default_node_con<false>>
  using fork = meta_stream_details::meta_pipe_builder<
      meta_stream_details::pipe_nodes<>, Gen,
      meta_stream_details::pipe_nodes<
          typename meta_stream_details::make_pipe_node<
              typename meta_stream_details::unwrap_con<Con>::type, Rec>::node>>;

  template <class Rec = void, class Con = void,
            class Main = meta_stream_details::pipe_main_fn>
  using run = meta_stream_details::meta_pipe_runner<
      typename meta_stream_details::unwrap_main<Main>::type,
      typename meta_stream_details::builder_run_nodes<
          meta_stream_details::pipe_nodes<>, Rec, Con>::type,
      Gen>;

  using gen = Gen;
};

}  // namespace meta_ios

