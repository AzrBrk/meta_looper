#include"meta_execution_context.hpp"
#include <cstddef>
#include<cstdio>
#include<memory>

using namespace meta_execution;

#if defined(__linux__)
stack_arena memory_arena{512 * 1024};
#else
std::unique_ptr<std::array<std::byte, 512 * 1024>> memory_ptr = std::make_unique<std::array<std::byte, 512 * 1024>>();
stack_arena memory_arena(memory_ptr->data(), memory_ptr->size());
#endif

void int_series(fiber<64 * 1024, true>& f)
{
    for(int i = 0; i < 10; ++i){
        f.yield<int>(i);
    }
}

void string_series(fiber<64 * 1024, true>& f)
{
    std::string s = "hello # world #";
    auto cursor = s.begin();
    for(auto iter = s.begin(); iter != s.end(); ++iter){
        if(*iter == '#' || iter == s.end() - 1){
            std::string sub(cursor, iter);
            f.yield<const char*>(sub.c_str());
            cursor = iter + 1;
        }
    }
}

int main()
{
    fiber<64 * 1024, true> f(memory_arena, int_series);
    while(f.resume()){
        printf("%d\n", *f.yielded_value<int>());
    }
    fiber<64 * 1024, true> f2(memory_arena, string_series);
    while(f2.resume()){
        printf("%s\n", *f2.yielded_value<const char*>());
    }
}
