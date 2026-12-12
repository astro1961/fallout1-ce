#include "pointer_registry.h"

#include <assert.h>

using namespace fallout;

int main()
{
    PointerRegistry reg;

    // nullptr maps to 0 and 0 fetches nullptr.
    assert(reg.store(nullptr) == 0);
    assert(reg.fetch(0) == nullptr);
    assert(reg.fetch(0, true) == nullptr);

    // Unknown refs must return nullptr without polluting the map.
    for (int i = 1; i <= 100; ++i) {
        assert(reg.fetch(i) == nullptr);
    }

    int a = 1;
    int b = 2;
    int refA = reg.store(&a);
    int refB = reg.store(&b);
    assert(refA > 0);
    assert(refB > 0);
    assert(refA != refB);

    assert(reg.fetch(refA) == &a);
    assert(reg.fetch(refA, true) == &a);
    // Repeated fetch after removal returns nullptr.
    assert(reg.fetch(refA) == nullptr);
    assert(reg.fetch(refB, true) == &b);
    assert(reg.fetch(refB) == nullptr);

    return 0;
}
