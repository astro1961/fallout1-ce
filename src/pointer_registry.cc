#include "pointer_registry.h"

#include <limits.h>

namespace fallout {

PointerRegistry* PointerRegistry::shared()
{
    static PointerRegistry* shared = new PointerRegistry();
    return shared;
}

PointerRegistry::PointerRegistry()
{
    // 0 is reserved for nullptr, so start with 1.
    _next = 1;
}

int PointerRegistry::store(void* ptr)
{
    if (ptr == nullptr) return 0;

    int ref = 0;
    do {
        if (_next == 0 || _next > static_cast<unsigned int>(INT_MAX)) {
            _next = 1;
        }
        ref = static_cast<int>(_next++);
    } while (_map.find(ref) != _map.end());

    _map.emplace(ref, ptr);
    return ref;
}

void* PointerRegistry::fetch(int ref, bool remove)
{
    if (ref == 0) return nullptr;

    auto it = _map.find(ref);
    if (it == _map.end()) {
        return nullptr;
    }

    void* ptr = it->second;
    if (remove) {
        _map.erase(it);
    }
    return ptr;
}

int ptrToInt(void* ptr)
{
    return PointerRegistry::shared()->store(ptr);
}

void* intToPtr(int ref, bool remove)
{
    return PointerRegistry::shared()->fetch(ref, remove);
}

} // namespace fallout
