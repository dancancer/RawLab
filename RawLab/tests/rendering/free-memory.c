// 替系统回答还剩多少内存。模拟器自己的回答是 0（查不到）；链接进测试后，应用和核心问到的都是测试给的数。
#include <os/proc.h>
#include <stdatomic.h>

static _Atomic size_t freeMemory;

void rawlab_test_set_free_memory(size_t bytes) { atomic_store(&freeMemory, bytes); }

static size_t answer(void) { return atomic_load(&freeMemory); }

__attribute__((used, section("__DATA,__interpose"))) static struct { const void *replacement, *original; } entry = {
    (const void *)answer, (const void *)os_proc_available_memory,
};
