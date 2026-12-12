#include "plib/gnw/memory.h"

#include <assert.h>
#include <limits.h>
#include <stdint.h>
#include <string.h>

namespace fallout {
bool GNW_win_init_flag = false;
int debug_printf(const char*, ...) { return 0; }
} // namespace fallout

using namespace fallout;

int main()
{
    // Overflow must fail cleanly without allocating a small wrapped buffer.
    assert(mem_malloc(SIZE_MAX) == NULL);
    assert(mem_malloc(SIZE_MAX - 1) == NULL);
    assert(mem_malloc(SIZE_MAX - sizeof(size_t)) == NULL);
    assert(mem_malloc(0) == NULL);

    // Normal allocation and exact-multiple alignment sizes.
    void* p = mem_malloc(16);
    assert(p != NULL);
    memset(p, 0xAB, 16);

    // Overflowing realloc must fail and preserve original block intact.
    assert(mem_realloc(p, SIZE_MAX) == NULL);
    assert(mem_realloc(p, SIZE_MAX - sizeof(size_t)) == NULL);
    for (int i = 0; i < 16; ++i) {
        assert(static_cast<unsigned char*>(p)[i] == 0xAB);
    }

    // Grow and shrink via realloc.
    p = mem_realloc(p, 64);
    assert(p != NULL);
    for (int i = 0; i < 16; ++i) {
        assert(static_cast<unsigned char*>(p)[i] == 0xAB);
    }

    p = mem_realloc(p, 7);
    assert(p != NULL);
    for (int i = 0; i < 7; ++i) {
        assert(static_cast<unsigned char*>(p)[i] == 0xAB);
    }

    // Realloc to size 0 frees the block and returns NULL.
    assert(mem_realloc(p, 0) == NULL);

    // Realloc with NULL behaves like malloc.
    void* p2 = mem_realloc(NULL, 32);
    assert(p2 != NULL);
    mem_free(p2);

    // mem_strdup normal & NULL.
    assert(mem_strdup(NULL) == NULL);
    char* dup = mem_strdup("fallout-ce");
    assert(dup != NULL);
    assert(strcmp(dup, "fallout-ce") == 0);
    mem_free(dup);

    mem_check();
    return 0;
}
