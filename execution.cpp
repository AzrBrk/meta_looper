#include"meta_execution_context.hpp"
#include "type_safe_aligned_iterator.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include<cstdio>
#include <cstring>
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
    
    const DWORD thread_a = ::GetCurrentThreadId();
    const auto resume_and_check = [&](int expected) {
        const DWORD caller = ::GetCurrentThreadId();
        if (!f.resume() || f.finished()) {
           const auto before = meta_execution::detail::read_stack_limits();
           const bool yielded = f.resume();
           const auto after = meta_execution::detail::read_stack_limits();

           if (::GetCurrentThreadId() != caller || after.base != before.base || after.limit != before.limit) {
            std::fprintf(stderr, "migration: wrong caller context at yield %d\n", expected);
            return false;
           } 
           if (!yielded || f.finished()) {
            std::fprintf(stderr, "migration: stopped before yield %d\n", expected);
            return false;
           }
           if (!fiber_limits_match) {
            std::fprintf(stderr, "migration: wrong fiber stack limits at yield %d\n", expected);
            return false;
           }
        }
        const int* value = f.yielded_value<int>();
        if (value == nullptr || *value != expected || observe_thread != caller) {
            std::fprintf(stderr, "migration: expected = %d, caller = %lu, fiber = %lu, value = %d\n",
                         expected, static_cast<unsigned long>(caller), 
                         static_cast<unsigned long>(observe_thread), value ? *value : -1);
            return false;
        }
        return true;
    };

    if (!resume_and_check(41)) return 1;

    auto on_b = std::async(std::launch::async, [&]{
        if (::GetCurrentThreadId() == thread_a) {
            std::fputs("migration: worker is not a distinct thread\n", stderr);
            return false;
        }
        return resume_and_check(42);
    });

    if (!on_b.get() || !resume_and_check(43)) return 1;
    if (f.resume() || !f.finished()) {
        std::fputs("migration: expected normal completion\n", stderr);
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
        result.emplace(range_type::try_initialize(small, 10, 2.4, 'k'));
        if (!*result && result->error() == range_error::insufficient_storage) {
            auto replacement = fi.yield_for<buffer_view>();
            result.emplace(range_type::try_initialize(replacement, 10, 2.4, 'k'));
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
}
