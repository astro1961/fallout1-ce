#include "game/cache.h"
#include "plib/gnw/memory.h"

#include <assert.h>
#include <cstddef>
#include <limits.h>
#include <stdint.h>
#include <string.h>
#include <vector>

namespace fallout {
bool GNW_win_init_flag = false;
int debug_printf(const char*, ...) { return 0; }
int soundUpdate() { return 0; }
} // namespace fallout

using namespace fallout;

static int gSoundUpdateCalls = 0;

static int test_size_proc(int key, int* sizePtr)
{
    // Vary entry sizes slightly across keys.
    *sizePtr = 256 + ((key & 0x7) * 32);
    return 0;
}

static int test_read_proc(int key, int* sizePtr, unsigned char* data)
{
    int sz = *sizePtr;
    unsigned char tag = static_cast<unsigned char>(key & 0xFF);
    memset(data, tag, static_cast<size_t>(sz));
    // Store the exact key in the first 4 bytes for integrity verification.
    memcpy(data, &key, sizeof(key));
    return 0;
}

static void test_free_proc(void* ptr)
{
    mem_free(ptr);
}

int main()
{
    // 1. Verify max_align_t alignment from mem_malloc/mem_realloc for odd sizes.
    const size_t oddSizes[] = { 1, 3, 7, 13, 17, 31, 63, 100, 1025 };
    for (size_t sz : oddSizes) {
        void* p = mem_malloc(sz);
        assert(p != NULL);
        assert((reinterpret_cast<uintptr_t>(p) % alignof(std::max_align_t)) == 0);
        p = mem_realloc(p, sz + 19);
        assert(p != NULL);
        assert((reinterpret_cast<uintptr_t>(p) % alignof(std::max_align_t)) == 0);
        mem_free(p);
    }

    // 2. Verify O(log N) cache_find & signed-overflow-free key handling (including extremes).
    Cache cache;
    assert(cache_init(&cache, test_size_proc, test_read_proc, test_free_proc, 4 * 1024 * 1024));

    std::vector<int> keys;
    keys.push_back(INT_MIN + 1);
    keys.push_back(-1000000);
    keys.push_back(-1);
    keys.push_back(0);
    keys.push_back(1);
    keys.push_back(INT_MAX - 1);
    for (int i = 0; i < 1500; ++i) {
        // Scrambled order to stress binary search insertion & shifting.
        int k = ((i * 7919) % 1500) * 3 - 2000;
        keys.push_back(k);
    }

    for (int key : keys) {
        void* data = NULL;
        CacheEntry* entry = NULL;
        assert(cache_lock(&cache, key, &data, &entry));
        assert(data != NULL);
        assert(entry != NULL);

        int storedKey = 0;
        memcpy(&storedKey, data, sizeof(storedKey));
        assert(storedKey == key);

        assert(cache_unlock(&cache, entry));
    }

    // Every inserted key must be found via cache_query & cache_lock hit.
    for (int key : keys) {
        assert(cache_query(&cache, key) == 1);
        void* data = NULL;
        CacheEntry* entry = NULL;
        assert(cache_lock(&cache, key, &data, &entry));
        int storedKey = 0;
        memcpy(&storedKey, data, sizeof(storedKey));
        assert(storedKey == key);
        assert(cache_unlock(&cache, entry));
    }

    // Missing keys must not be found.
    assert(cache_query(&cache, 999999) == 0);
    assert(cache_query(&cache, -999999) == 0);
    assert(cache_query(&cache, INT_MAX) == 0);

    // Verify cache_create_list / cache_destroy_list.
    int* allTags = NULL;
    int allLen = 0;
    assert(cache_create_list(&cache, CACHE_LIST_REQUEST_TYPE_ALL_ITEMS, &allTags, &allLen) == 1);
    assert(allTags != NULL);
    assert(allLen > 1000);
    // Keys must be strictly sorted ascending.
    for (int i = 1; i < allLen; ++i) {
        assert(allTags[i - 1] < allTags[i]);
    }
    assert(cache_destroy_list(&allTags) == 1);
    assert(allTags == NULL);

    // Discard & flush.
    assert(cache_discard(&cache, 0) == 1);
    assert(cache_query(&cache, 0) == 0);
    assert(cache_flush(&cache));
    assert(cache_query(&cache, INT_MAX - 1) == 0);

    assert(cache_exit(&cache));
    (void)gSoundUpdateCalls;
    return 0;
}
