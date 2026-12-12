#include "game/object_types.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>

using namespace fallout;

namespace {

void test_critter_combat_data_x64_separation()
{
    CritterCombatData combat = {};

    // Synthetic 64-bit pointer whose low 32 bits are 0xFFFFFFFF (-1 as int32).
    // With the old union { Object* whoHitMe; int whoHitMeCid; }, checking
    // whoHitMeCid == -1 or writing whoHitMeCid corrupted the 64-bit pointer!
    uintptr_t fakeAddr = (sizeof(void*) >= 8)
        ? static_cast<uintptr_t>(0x00005555FFFFFFFFULL)
        : static_cast<uintptr_t>(0x12345678U);
    Object* fakePtr = reinterpret_cast<Object*>(fakeAddr);

    combat.whoHitMe = fakePtr;
    combat.whoHitMeCid = 42;
    assert(combat.whoHitMe == fakePtr);
    assert(combat.whoHitMeCid == 42);

    // Setting whoHitMeCid = -1 must NOT corrupt whoHitMe.
    combat.whoHitMeCid = -1;
    assert(combat.whoHitMe == fakePtr);
    assert(combat.whoHitMeCid == -1);

    // Clearing whoHitMe must NOT overwrite whoHitMeCid until explicitly updated.
    combat.whoHitMeCid = 77;
    combat.whoHitMe = nullptr;
    assert(combat.whoHitMe == nullptr);
    assert(combat.whoHitMeCid == 77);
}

void test_object_critter_combat_layout()
{
    Object obj = {};
    Object attacker = {};
    attacker.cid = 123;

    obj.data.critter.combat.whoHitMe = &attacker;
    obj.data.critter.combat.whoHitMeCid = attacker.cid;

    assert(obj.data.critter.combat.whoHitMe == &attacker);
    assert(obj.data.critter.combat.whoHitMeCid == 123);
    assert(sizeof(obj.data.critter.combat.whoHitMeCid) == 4);
}

} // namespace

int main()
{
    test_critter_combat_data_x64_separation();
    test_object_critter_combat_layout();
    std::printf("game_compat_test: ALL PASSED\n");
    return 0;
}
