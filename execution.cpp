#include"meta_execution_context.hpp"
#include "meta_iostream.hpp"
#include "meta_stream_control.hpp"
#include "type_safe_aligned_iterator.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include<cstdio>
#include <cstring>
#include <exception>
#include <expected>
#include <future>
#include<memory>
#include <minwindef.h>
#include <optional>
#include <processthreadsapi.h>
#include <span>
#include<cassert>
#include <string>
#include <stdexcept>
#include <thread>

using namespace meta_execution;

using fiber_type = fiber<16 * 1024, true>;

#if defined(_MSC_VER)
#define EXECUTION_NOINLINE __declspec(noinline)
#else
#define EXECUTION_NOINLINE __attribute__((noinline))
#endif

EXECUTION_NOINLINE std::optional<std::size_t> depth_with_local_buffer()
{
    volatile std::byte buffer[4096];
    buffer[0] = std::byte{1};
    buffer[sizeof(buffer) - 1] = std::byte{1};
    return current_stack_depth();
}

#undef EXECUTION_NOINLINE

void int_series(fiber_type& f)
{
    volatile std::size_t zero_mark = 0;
    auto depth = current_stack_depth();
    if(depth){
        f.yield<std::size_t>(depth.value());
    }else{
        f.yield<std::size_t>(zero_mark);
    }
    for(int i = 0; i < 10; ++i){
        f.yield<int>(i);
    }
    if(is_at_safe_depth(4096))
        depth = depth_with_local_buffer();
    if(depth){
        return f.yield_final<std::size_t>(depth.value());
    }else{
        return f.yield_final<std::size_t>(zero_mark);
    }
}

void string_series(fiber_type& f, std::string const& s)
{
    auto cursor = s.begin();
    for(auto iter = s.begin(); iter != s.end(); ++iter){
        if(*iter == '#' || iter == s.end() - 1){
            std::string sub(cursor, iter);
            f.yield<const char*>(sub.c_str());
            cursor = iter + 1;
        }
    }
}

#if defined(_WIN64) || defined(__linux__)
int test_async_thread_fiber()
{
    const auto caller_thread = std::this_thread::get_id();
    auto task = std::async(std::launch::async, [caller_thread] {
        const auto worker_thread = std::this_thread::get_id();
        if (worker_thread == caller_thread) {
            std::fprintf(stderr, "async fiber test did not run on a worker thread\n");
            return false;
        }

        stack_arena arena{512 * 1024};
        using async_fiber = fiber<64 * 1024, true>;
        constexpr int yield_count = 64;
        bool fiber_thread_matches = true;
        async_fiber values{arena, [&](async_fiber& self) {
            for (int i = 0; i < yield_count; ++i) {
                fiber_thread_matches =
                    fiber_thread_matches &&
                    std::this_thread::get_id() == worker_thread;
                self.yield<int>(i);
            }
            self.yield_final<int>(yield_count);
        }};

        for (int i = 0; i < yield_count; ++i) {
            if (!values.resume() || values.finished()) {
                std::fprintf(stderr, "async fiber stopped before yield %d\n", i);
                return false;
            }
            const auto* value = values.yielded_value<int>();
            if (value == nullptr || *value != i) {
                std::fprintf(stderr, "async fiber returned an invalid yield at %d\n", i);
                return false;
            }
        }
        if (!values.resume() || !values.finished()) {
            std::fprintf(stderr, "async fiber did not finish with its final yield\n");
            return false;
        }
        const auto* final_value = values.yielded_value<int>();
        if (final_value == nullptr || *final_value != yield_count ||
            values.resume() || !fiber_thread_matches) {
            std::fprintf(stderr, "async fiber final yield or thread affinity failed\n");
            return false;
        }

        fiber<64 * 1024> throwing{arena, [](fiber<64 * 1024>&) {
            throw std::runtime_error("async fiber exception probe");
        }};
        try {
            (void)throwing.resume();
            std::fprintf(stderr, "async fiber exception was not rethrown\n");
            return false;
        } catch (const std::runtime_error& error) {
            if (std::strcmp(error.what(), "async fiber exception probe") != 0 ||
                !throwing.finished()) {
                std::fprintf(stderr, "async fiber exception state was invalid\n");
                return false;
            }
        }

        std::puts("fiber yield/resume and exception checks passed on async worker thread");
        return true;
    });

    try {
        return task.get() ? 0 : 1;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "async fiber test failed: %s\n", error.what());
        return 1;
    }
}
#endif

#if defined(_WIN64) || defined(__linux__)
// Cross-thread handoff contract: one owning thread at a time, explicit
// release()/claim()/handoff_to(), and every misuse is a std::logic_error.
int test_fiber_handoff_checks() try {
    stack_arena arena{512 * 1024};
    using handoff_fiber = fiber<64 * 1024, true>;
    const auto thread_a = std::this_thread::get_id();

    handoff_fiber f{arena, [](handoff_fiber& self) {
        self.yield<int>(1);
        self.yield<int>(2);
        self.yield<int>(3);
    }};

    if (!f.resume() || f.finished() || *f.yielded_value<int>() != 1 ||
        !f.owned_by_this_thread() || !f.suspended() || f.running()) {
        std::fprintf(stderr, "handoff: the creating thread does not own the fiber\n");
        return 1;
    }

    // A foreign thread may neither resume nor release the suspended fiber.
    auto foreign = std::async(std::launch::async, [&] {
        bool resume_rejected = false;
        bool release_rejected = false;
        try {
            f.resume();
        } catch (const std::logic_error&) {
            resume_rejected = true;
        }
        try {
            f.release();
        } catch (const std::logic_error&) {
            release_rejected = true;
        }
        return resume_rejected && release_rejected && !f.owned_by_this_thread();
    });
    if (!foreign.get()) {
        std::fprintf(stderr, "handoff: a foreign thread was allowed to touch the fiber\n");
        return 1;
    }

    // The owner cannot claim a fiber it already owns.
    bool claim_rejected = false;
    try {
        f.claim();
    } catch (const std::logic_error&) {
        claim_rejected = true;
    }
    if (!claim_rejected) {
        std::fprintf(stderr, "handoff: claim() succeeded on an owned fiber\n");
        return 1;
    }

    // release() drops ownership; the resumed fiber must be claimed again.
    f.release();
    if (f.owner_thread() != std::thread::id{} || f.owned_by_this_thread()) {
        std::fprintf(stderr, "handoff: release() did not clear the owner\n");
        return 1;
    }
    bool resume_after_release_rejected = false;
    try {
        f.resume();
    } catch (const std::logic_error&) {
        resume_after_release_rejected = true;
    }
    if (!resume_after_release_rejected) {
        std::fprintf(stderr, "handoff: resume() succeeded on a released fiber\n");
        return 1;
    }
    f.claim();
    if (!f.owned_by_this_thread() || !f.resume() || *f.yielded_value<int>() != 2) {
        std::fprintf(stderr, "handoff: claim() did not restore the suspended value\n");
        return 1;
    }

    // Only a suspended fiber can be handed off: release() from inside the fiber
    // must be rejected instead of clearing the owner mid-run.
    bool release_inside_rejected = false;
    fiber<64 * 1024> inner{arena, [&](fiber<64 * 1024>& self) {
        try {
            self.release();
        } catch (const std::logic_error&) {
            release_inside_rejected = true;
        }
    }};
    if (inner.resume() || !inner.finished() || !release_inside_rejected) {
        std::fprintf(stderr, "handoff: release() inside the fiber was not rejected\n");
        return 1;
    }

    // handoff_to() rejects an empty destination id.
    bool empty_id_rejected = false;
    try {
        f.handoff_to(std::thread::id{});
    } catch (const std::logic_error&) {
        empty_id_rejected = true;
    }
    if (!empty_id_rejected) {
        std::fprintf(stderr, "handoff: handoff_to(empty) succeeded\n");
        return 1;
    }

    // A fiber that never ran may be handed off too: the receiver performs the
    // first resume, then hands it back for the final one.
    std::thread::id first_run_thread{};
    fiber<64 * 1024, true> fresh{arena, [&](fiber<64 * 1024, true>& self) {
        first_run_thread = std::this_thread::get_id();
        self.yield<int>(5);
    }};
    if (fresh.suspended() || !fresh.owned_by_this_thread()) {
        std::fprintf(stderr, "handoff: an unstarted fiber reports the wrong state\n");
        return 1;
    }
    const auto main_thread = std::this_thread::get_id();
    fresh.release();
    std::thread::id fresh_thread{};
    auto run_fresh = std::async(std::launch::async, [&] {
        fresh_thread = std::this_thread::get_id();
        fresh.claim();
        if (!fresh.resume() || *fresh.yielded_value<int>() != 5) {
            return false;
        }
        fresh.handoff_to(main_thread);
        return true;
    });
    if (!run_fresh.get() || first_run_thread != fresh_thread) {
        std::fprintf(stderr, "handoff: the unstarted fiber did not run on the receiver\n");
        return 1;
    }
    if (!fresh.owned_by_this_thread() || fresh.resume() || !fresh.finished()) {
        std::fprintf(stderr, "handoff: the unstarted fiber did not finish back on A\n");
        return 1;
    }

    // Full A -> B -> A handoff through handoff_to().
    std::promise<std::thread::id> b_ready;
    auto b_id = b_ready.get_future();
    std::promise<void> handoff_done;
    auto may_resume = handoff_done.get_future();
    auto on_b = std::async(std::launch::async, [&] {
        b_ready.set_value(std::this_thread::get_id());
        may_resume.wait();
        if (!f.owned_by_this_thread() || !f.resume() || f.finished()) {
            return false;
        }
        if (*f.yielded_value<int>() != 3) {
            return false;
        }
        f.handoff_to(thread_a);
        return true;
    });

    const auto thread_b = b_id.get();
    if (thread_b == thread_a) {
        std::fprintf(stderr, "handoff: the receiver is not a distinct thread\n");
        return 1;
    }
    f.handoff_to(thread_b);
    handoff_done.set_value();
    if (!on_b.get()) {
        std::fprintf(stderr, "handoff: the receiver failed after the handoff\n");
        return 1;
    }

    if (!f.owned_by_this_thread() || f.resume() || !f.finished()) {
        std::fprintf(stderr, "handoff: the fiber did not finish after returning to A\n");
        return 1;
    }

    // A fiber parked in yield_for() carries its pending request across the
    // handoff, and the value is delivered on the receiving thread.
    int received = 0;
    fiber<64 * 1024> waiter{arena, [&](fiber<64 * 1024>& self) {
        received = static_cast<int>(self.yield_for<unsigned long>());
    }};
    if (!waiter.resume() || received != 0 || !waiter.suspended()) {
        std::fprintf(stderr, "handoff: the waiter did not park in yield_for()\n");
        return 1;
    }
    waiter.release();
    auto deliver = std::async(std::launch::async, [&] {
        waiter.claim();
        return waiter.resume_with<unsigned long>(77) || waiter.finished();
    });
    if (!deliver.get() || received != 77) {
        std::fprintf(stderr, "handoff: the pending yield_for() value did not cross threads\n");
        return 1;
    }

    std::puts("fiber handoff ownership checks passed");
    return 0;
} catch (const std::exception& error) {
    std::fprintf(stderr, "handoff: %s\n", error.what());
    return 1;
}
// The Win64 exception dispatcher runs on the fiber's own stack and needs about
// 7.5 KiB before any handler can run, so a throw below min_stack_for_exceptions
// faults inside ntdll!chkstk and nothing can catch it. The library's own error
// paths therefore bounce the message to the resumer instead of throwing there.
// This pins both halves of that contract.
int test_fiber_exception_contract() try {
    stack_arena arena{512 * 1024};

    // 1) A body that throws on a big enough stack still reaches run()'s catch.
    fiber<64 * 1024> thrower{arena, [](fiber<64 * 1024>&) {
                                 throw std::runtime_error("boom-64k");
                             }};
    bool caught = false;
    try {
        thrower.resume();
    } catch (const std::runtime_error& error) {
        caught = std::strcmp(error.what(), "boom-64k") == 0;
    }
    if (!caught || !thrower.finished()) {
        std::fprintf(stderr, "exception: a throwing body did not reach the resumer\n");
        return 1;
    }

    // 2) The measured floor works: 8 KiB is min_stack_for_exceptions.
    fiber<meta_execution::min_stack_for_exceptions> floored{arena, [](auto&) {
        throw std::runtime_error("boom-floor");
    }};
    caught = false;
    try {
        floored.resume();
    } catch (const std::runtime_error& error) {
        caught = std::strcmp(error.what(), "boom-floor") == 0;
    }
    if (!caught) {
        std::fprintf(stderr, "exception: %zu bytes was not enough for a throw\n",
                     meta_execution::min_stack_for_exceptions);
        return 1;
    }

    // 3) A throw cannot be dispatched on a 4 KiB fiber, so the library's own
    //    misuse path has to arrive as a catchable logic_error at resume().
    fiber<4 * 1024, true> tiny{arena, [](fiber<4 * 1024, true>& self) {
        self.yield_final<int>(int{1});
        self.yield_final<int>(int{2});
    }};
    caught = false;
    try {
        tiny.resume();
    } catch (const std::logic_error& error) {
        caught = std::strcmp(error.what(), "a final yield is already pending") == 0;
    }
    if (!caught || !tiny.finished()) {
        std::fprintf(stderr, "exception: the small-stack error path did not bounce\n");
        return 1;
    }

    // 4) The predicate users consult before throwing on their own.
    bool tiny_fits = true;
    bool big_fits = false;
    fiber<4 * 1024> probe_tiny{arena, [&](auto& self) {
        tiny_fits = self.throw_fits_on_this_stack();
    }};
    (void)probe_tiny.resume();
    fiber<64 * 1024> probe_big{arena, [&](auto& self) {
        big_fits = self.throw_fits_on_this_stack();
    }};
    (void)probe_big.resume();
    if (tiny_fits || !big_fits) {
        std::fprintf(stderr, "exception: throw_fits_on_this_stack() misjudged\n");
        return 1;
    }

    std::puts("fiber exception contract passed");
    return 0;
} catch (const std::exception& error) {
    std::fprintf(stderr, "exception contract: %s\n", error.what());
    return 1;
}
#endif

#if defined (_WIN64)
int test_fiber_migration() try{
    stack_arena arena{512 * 1024};
    using migration_fiber = fiber<64 * 1024, true>;
    DWORD observe_thread = 0;
    bool fiber_limits_match = false;

    migration_fiber f{arena, [&](migration_fiber& self){
        int value = 40;
        for (int i = 0; i < 3; ++i) {
            observe_thread = ::GetCurrentThreadId();
            const auto limits = meta_execution::detail::read_stack_limits();
            fiber_limits_match = self.stack_high() && limits.limit == self.stack_low();
            self.yield<int>(++value);
        }
    }};
    
    const auto thread_a = std::this_thread::get_id();
    const DWORD thread_a_native = ::GetCurrentThreadId();
    const auto check_yield = [&](int expected,
                                 meta_execution::detail::stack_limits caller_limits) {
        const auto limits = meta_execution::detail::read_stack_limits();
        const int* value = f.yielded_value<int>();
        if (value == nullptr || *value != expected) {
            std::fprintf(stderr, "migration: expected %d, value = %d\n",
                         expected, value ? *value : -1);
            return false;
        }
        if (!fiber_limits_match) {
            std::fprintf(stderr, "migration: fiber stack is not the TEB stack at yield %d\n",
                         expected);
            return false;
        }
        if (observe_thread != ::GetCurrentThreadId()) {
            std::fprintf(stderr, "migration: yield %d resumed on the wrong thread\n", expected);
            return false;
        }
        if (limits.base != caller_limits.base || limits.limit != caller_limits.limit) {
            std::fprintf(stderr, "migration: TEB stack limits were not restored at yield %d\n",
                         expected);
            return false;
        }
        return true;
    };

    const auto a_limits = meta_execution::detail::read_stack_limits();
    if (!f.resume() || f.finished() || !check_yield(41, a_limits)) return 1;

    std::promise<std::thread::id> b_ready;
    auto b_id = b_ready.get_future();
    std::promise<void> handoff_done;
    auto may_resume = handoff_done.get_future();
    auto on_b = std::async(std::launch::async, [&]{
        b_ready.set_value(std::this_thread::get_id());
        may_resume.wait();
        const auto b_limits = meta_execution::detail::read_stack_limits();
        if (!f.owned_by_this_thread() || !f.resume() || f.finished()) return false;
        if (!check_yield(42, b_limits)) return false;
        f.handoff_to(thread_a);
        return true;
    });

    const auto thread_b = b_id.get();
    if (thread_b == thread_a) {
        std::fputs("migration: worker is not a distinct thread\n", stderr);
        return 1;
    }
    f.handoff_to(thread_b);
    handoff_done.set_value();
    if (!on_b.get()) return 1;

    const auto a_limits_again = meta_execution::detail::read_stack_limits();
    if (!f.owned_by_this_thread() || !f.resume() || f.finished() ||
        !check_yield(43, a_limits_again)) {
        return 1;
    }
    if (f.resume() || !f.finished()) {
        std::fputs("migration: expected normal completion\n", stderr);
        return 1;
    }
    if (thread_a_native != ::GetCurrentThreadId()) {
        std::fputs("migration: the last resume did not run on thread A\n", stderr);
        return 1;
    }

    std::puts("fiber migration A -> B -> A passed (41, 42, 43)");
    return 0;
} catch (const std::exception& error) {
    std::fprintf(stderr, "migration: %s\n", error.what());
    return 1;
}
namespace test_{
    using meta_execution::detail::plan_guarded_stack;
    void test(){
        auto stack_page = plan_guarded_stack(73728, 0, 64*1024+8, 4096);

        if (!stack_page){
            std::printf("plan guarded stack fail");
        }else{
            auto stack_page_layout = stack_page.value();
            assert(stack_page_layout.stack_begin == 4096 && 
                stack_page_layout.stack_end == 69640 && 
                stack_page_layout.next_offset ==73728);
        }
    }

    bool test_guarded_reset() {
        stack_arena arena{512 * 1024};
        constexpr std::size_t stack_bytes = 64 * 1024 + sizeof(void*);
        const auto first = arena.allocate(stack_bytes);
        const auto second = arena.allocate(stack_bytes);
        const auto first_low = reinterpret_cast<std::uintptr_t>(first.low);
        const auto second_low = reinterpret_cast<std::uintptr_t>(second.low);
        const auto base = reinterpret_cast<const void*>(
            first_low - meta_execution::detail::windows_page_size()
        );

        const auto expect_page = [base](std::uintptr_t address, DWORD state){
            MEMORY_BASIC_INFORMATION info{};
            if (::VirtualQuery(reinterpret_cast<const void*>(address), &info, sizeof(info)) == 0){
                const auto error = ::GetLastError();
                std::fprintf(stderr, "VirtualQuery failed: %lu\n", 
                            static_cast<unsigned long>(error));
                return false;

            }
            if(info.AllocationBase != base || info.State != state ||
            (state == MEM_COMMIT && info.Protect != PAGE_READWRITE)){
                std::fprintf(stderr, "unexpected arena page state\n");
                return false;
            }
            return true;
        };

        if(!expect_page(first_low, MEM_COMMIT) || !expect_page(second_low, MEM_COMMIT)){
            return false;
        }

        arena.reset();
        if(arena.used() != 0) {
            std::fprintf(stderr, "arena cursor was not reset\n");
            return false;
        }
        if(!expect_page(first_low, MEM_RESERVE) ||
           !expect_page(second_low, MEM_RESERVE)){
            return false;
        }

        const auto reused = arena.allocate(stack_bytes);
        if (reinterpret_cast<std::uintptr_t>(reused.low) != first_low) {
            std::fprintf(stderr, "arena did not reuse the first stack address\n");
            return false;
        }
        return expect_page(first_low - 1, MEM_RESERVE) &&
               expect_page(first_low, MEM_COMMIT) &&
               expect_page(second_low, MEM_RESERVE);
    }

    int test_cross_fiber_write(bool hit_guard) {
        stack_arena arena{512 * 1024};
        using test_fiber = fiber<64 * 1024>;
        constexpr std::byte changed{0x42};
        volatile std::byte* target = nullptr;
        bool observed_write = false;
        test_fiber victim{arena, [&](test_fiber& self) {
            volatile std::byte local{0x11};
            target = &local;
            self.yield();
            observed_write = local == changed;
        }};

        if (!victim.resume() || target == nullptr) {
            std::fprintf(stderr, "victim did not yield with a live stack byte\n");
            return 1;
        }
        const auto address = reinterpret_cast<std::uintptr_t>(target);
        const auto low = reinterpret_cast<std::uintptr_t>(victim.stack_low());
        const auto high = reinterpret_cast<std::uintptr_t>(victim.stack_high());
        if (address < low || address >= high) {
            std::fprintf(stderr, "test byte is not on the victim's stack\n");
            return 1;
        }

        if (hit_guard) {
            target = reinterpret_cast<volatile std::byte*>(low - 1);
            ::SetErrorMode(::GetErrorMode() | SEM_NOGPFAULTERRORBOX);
        }

        test_fiber writer{arena, [&](test_fiber&) {
            if (hit_guard) {
                std::fprintf(stderr, "writing to the victim's guard page\n");
                std::fflush(stderr);
            }
            *target = changed;
        }};
        if (writer.resume()) {
            std::fprintf(stderr, "writer unexpectedly yielded\n");
            return 1;
        }
        if (hit_guard) {
            std::fprintf(stderr, "guard page unexpectedly accepted the write\n");
            return 1;
        }
        if (victim.resume() || !observed_write) {
            std::fprintf(stderr, "victim did not observe the cross-fiber write\n");
            return 1;
        }
        std::puts("cross-fiber write to committed stack observed by victim");
        return 0;
    }
}
#endif
int main([[maybe_unused]] int argc, [[maybe_unused]] char* argv[])
{
#if defined (_WIN64)
    if (argc == 2 && std::strcmp(argv[1], "--probe-fiber-migration") == 0) {
        return test_fiber_migration();
    }
    if (argc == 2 && std::strcmp(argv[1], "--probe-cross-fiber-write") == 0) {
        return test_::test_cross_fiber_write(false);
    }
    if (argc == 2 && std::strcmp(argv[1], "--probe-guard-page") == 0) {
        return test_::test_cross_fiber_write(true);
    }
    test_::test(); 
    if(!test_::test_guarded_reset()) return 1;
#endif
#if defined(_WIN64) || defined(__linux__)
    if (test_async_thread_fiber() != 0) return 1;
    if (test_fiber_handoff_checks() != 0) return 1;
    if (test_fiber_exception_contract() != 0) return 1;
#endif
#if defined(_WIN64) || defined(__linux__)
    stack_arena memory_arena{512 * 1024};
#else
    std::unique_ptr<std::array<std::byte, 512 * 1024>> memory_ptr = std::make_unique<std::array<std::byte, 512 * 1024>>();
    stack_arena memory_arena(memory_ptr->data(), memory_ptr->size());
#endif

    
    
      
    //yielded_value only survive before next resume()
    fiber_type f(memory_arena, int_series);
    f.resume();
    std::size_t depth_before_loop = *f.yielded_value<std::size_t>();
    for(int i = 0; i < 10; ++i){
        f.resume();
        std::printf("%d\n", *f.yielded_value<int>());
    }
    if (!f.resume() || !f.finished()) {
        std::fprintf(stderr, "expected a final stack depth from the fiber\n");
        return 1;
    }
    std::size_t depth_with_buffer = *f.yielded_value<std::size_t>();

    if (depth_with_buffer < depth_before_loop) {
        std::fprintf(stderr, "stack depth unexpectedly decreased\n");
        return 1;
    }
    std::printf("f additional stack depth %zu bytes\n",
                depth_with_buffer - depth_before_loop);
    fiber_type f2(memory_arena, string_series, std::move(std::string("hello#world#")));
    while(f2.resume()){
        printf("%s\n", *f2.yielded_value<const char*>());
    }
    using range_type = type_safe_aligned::type_safe_aligned_range<0, int, double, char>;
    using type_safe_aligned::range_error;
    alignas(double) std::byte small[range_type::bytes - 1]{};
    alignas(double) std::byte full[range_type::bytes]{};
    using buffer_view = std::span<std::byte>;
    std::optional<std::expected<range_type, range_error>> result;
    fiber_type f3{memory_arena, [&](fiber_type& fi) {
        result.emplace(range_type::try_initialize(small, 10, 2.33, 'k'));
        if (!*result && result->error() == range_error::insufficient_storage) {
            auto replacement = fi.yield_for<buffer_view>();
            result.emplace(range_type::try_initialize(replacement, 10, 2.33, 'k'));
        }
    }};

    if (!f3.resume() || !result || *result ||
        result->error() != range_error::insufficient_storage) {
        std::fprintf(stderr, "expected the fiber to request a larger TSAR buffer\n");
        return 1;
    }
    std::puts("TSAR buffer too small; providing larger storage");
    if (f3.resume_with<buffer_view>(full) || !f3.finished() || !*result) {
        std::fprintf(stderr, "TSAR initialization failed after retry\n");
        return 1;
    }
    auto& range = **result;
    auto a = range.try_at<int>(0);
    auto b = range.try_at<double>(1);
    auto c = range.try_at<char>(2);
    if (!a || !b || !c) {
        std::fprintf(stderr, "TSAR slot access failed\n");
        return 1;
    }
    std::printf("%d, %.2lf, %c\n", **a, **b, **c);
    if (!type_safe_aligned::try_destroy_range(range)) {
        std::fprintf(stderr, "TSAR destruction failed\n");
        return 1;
    }
    std::printf("the fiber yield for values to construct type safe aligned range, then yield it out\n");
    std::printf("the yielded range only survive before next resume\n");
    using range_t = type_safe_aligned::type_safe_aligned_range<0, int, char, double>;
    // 8 KiB, not 4: this body prints, and printf needs ~3.5 KiB of its own on top
    // of the ~0.5 KiB already used here. 8 KiB leaves ~7.2 KiB under GCC and
    // clang at -O0/-O2; at 4 KiB clang 23 faults inside ucrtbase's printf (GCC
    // happens to fit). Anything that may throw needs min_stack_for_exceptions.
    fiber<8 * 1024, true> tiny_fiber{memory_arena, [](fiber<8 * 1024, true> & self){
        alignas(8) std::array<std::byte, range_t::bytes> data{};

        meta_ios::stream_run<range_t::slot_generator>::for_each_void([&](auto stream){
            auto cursor = stream.object();
            std::printf("address_of = %p\n",
                        static_cast<void*>(cursor.address_of(data.data())));
            cursor.emplace(data.data(), self.yield_for<typename decltype(cursor)::type>());
        });
        range_t R{data.data()};
        self.yield<range_t>(R);
        auto result = type_safe_aligned::try_destroy_range(R);
        std::printf("range_t is now destroyed! \n");
    }};

    try {
        tiny_fiber.resume();
        meta_ios::stream_run<meta_iostream::stream_timer<3>>::for_each_forward_void([&]([[maybe_unused]] auto stream, auto && arg){
            tiny_fiber.resume_with(arg);
        }, 10, 'k', 2.33);
    } catch (std::exception const& error) {
        std::fprintf(stderr, "%s\n", error.what());
    }

    range_t R = *tiny_fiber.yielded_value<range_t>();
    std::printf("%d, %c, %.2f\n", R.get<0>(), R.get<1>(), R.get<2>());
    tiny_fiber.resume();
}
