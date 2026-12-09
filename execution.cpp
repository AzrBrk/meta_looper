#include"meta_execution_context.hpp"
#include "meta_stream_control.hpp"
#include "type_safe_aligned_iterator.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include<cstdio>
#include <cstring>
#include <exception>
#include<memory>
#include <optional>
#include<cassert>
#include <stdexcept>
#include <string>

using namespace meta_execution;
using namespace meta_states;
using namespace meta_ios;
using namespace meta_iostream;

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
#if defined (_WIN64)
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
    alignas(8) std::byte f_data[10]{};
    alignas(8) std::byte f_big_data[100]{};
    std::byte* ptr_pool[2]{reinterpret_cast<std::byte*>(f_data),
        reinterpret_cast<std::byte*>(f_big_data)};
    using range_type = type_safe_aligned::type_safe_aligned_range<0, int, double, char>;
    static_assert(range_type::bytes == 24);
    
    fiber_type f3{memory_arena, [](fiber_type& fi, std::byte* ptr, std::size_t size, int a, double b, char c){
        volatile bool asked = false;
        std::byte* fit_ptr = ptr;
        if (size < 24) {
            asked = true;
            fi.yield<bool>(asked);
            fit_ptr = fi.yield_for<std::byte*>();
        }
        else {
            fi.yield<bool>(asked);
        }
        std::size_t before_ = current_stack_depth().value();
        std::printf("currently before for_each_forward:%zu\n", before_);
        run<stream_states_co<>, meta_aligned_iterator<>, meta_istream_list<int, double, char>>
        ::for_each_forward_void([&fit_ptr](auto stream, auto&& value){
            stream.object().emplace(fit_ptr, value);
            std::printf("currently in for_each_forward: %zu\n", current_stack_depth().value());
        }, a, b, c);
    }, reinterpret_cast<std::byte*>(f_data), sizeof(f_data),  10, 2.4, 'k'};

    f3.resume();

    bool asked = *f3.yielded_value<bool>();
    f3.resume();

    if(asked){
        std::printf("no enough space, providing larger space\n");
        f3.resume_with<std::byte*>(reinterpret_cast<std::byte*>(f_big_data));
    }
    range_type r{ptr_pool[asked?1:0]};
    std::printf("%d, %.2lf, %c\n",
        r.at<int>(0),
        r.at<double>(1),
        r.at<char>(2));
}
