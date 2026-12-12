#include "int/intrpret.h"

#include <assert.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <string>
#include <vector>

#include "plib/db/db.h"

namespace fallout {

unsigned char cmap[768];
void fadeSystemPalette(unsigned char*, unsigned char*, int) {}
void mouse_show() {}
unsigned int get_time() { return 0; }
int debug_printf(const char*, ...) { return 0; }

void* mymalloc(size_t size, const char*, int) { return malloc(size); }
void* myrealloc(void* ptr, size_t size, const char*, int) { return realloc(ptr, size); }
void myfree(void* ptr, const char*, int) { free(ptr); }
char* mystrdup(const char* s, const char*, int) { return strdup(s); }

void initIntlib() {}
void intlibClose() {}
void updateIntLib() {}
void removeProgramReferences(Program*) {}

void initExport() {}
void exportClose() {}
int exportStoreVariable(Program*, const char*, ProgramValue&) { return -1; }
int exportFetchVariable(Program*, const char*, ProgramValue&) { return -1; }
int exportExportVariable(Program*, const char*) { return -1; }
int exportExportProcedure(Program*, const char*, int, int) { return -1; }
Program* exportFindProcedure(const char*, int*, int*) { return NULL; }

} // namespace fallout

using namespace fallout;

namespace {

static unsigned int gClockTicks = 100;
unsigned int fakeTimer() { return gClockTicks; }

void pushBE16(std::vector<uint8_t>& v, uint16_t x)
{
    v.push_back(static_cast<uint8_t>((x >> 8) & 0xFF));
    v.push_back(static_cast<uint8_t>(x & 0xFF));
}

void pushBE32(std::vector<uint8_t>& v, uint32_t x)
{
    v.push_back(static_cast<uint8_t>((x >> 24) & 0xFF));
    v.push_back(static_cast<uint8_t>((x >> 16) & 0xFF));
    v.push_back(static_cast<uint8_t>((x >> 8) & 0xFF));
    v.push_back(static_cast<uint8_t>(x & 0xFF));
}

// Build a valid Fallout 1 .INT script image matching real master.dat layout:
// [0..41]   42-byte preamble
// [42..]    proc table (4-byte count + N * 24 bytes)
//           ident table (4-byte size + names + 0xFFFFFFFF terminator)
//           static string table (0xFFFFFFFF if empty, OR 4-byte size + [uint16 len][chars\0]... + 0xFFFFFFFF)
//           code section
struct ScriptBuilder {
    std::vector<uint8_t> code;
    std::vector<std::string> procNames;
    std::vector<uint32_t> procOffsetsInCode; // offset relative to start of code section
    std::vector<std::string> staticStrings;

    void addProc(const std::string& name, uint32_t codeOffset)
    {
        procNames.push_back(name);
        procOffsetsInCode.push_back(codeOffset);
    }

    void writeToFile(const char* path) const
    {
        std::vector<uint8_t> img(42, 0);
        pushBE32(img, static_cast<uint32_t>(procNames.size()));

        std::vector<uint8_t> identPayload;
        std::vector<uint32_t> nameOffsets;
        for (const auto& name : procNames) {
            nameOffsets.push_back(static_cast<uint32_t>(identPayload.size() + 4));
            identPayload.insert(identPayload.end(), name.begin(), name.end());
            identPayload.push_back(0);
        }

        // Build real static strings section (after 0xFFFFFFFF identifier terminator).
        std::vector<uint8_t> staticSection;
        if (staticStrings.empty()) {
            pushBE32(staticSection, 0xFFFFFFFFu);
        } else {
            std::vector<uint8_t> payload;
            for (const auto& s : staticStrings) {
                // Fallout 1 pads string entries to even length including NUL.
                size_t slen = s.size() + 1;
                if (slen & 1) {
                    slen++;
                }
                pushBE16(payload, static_cast<uint16_t>(slen));
                payload.insert(payload.end(), s.begin(), s.end());
                payload.push_back(0);
                if ((s.size() + 1) & 1) {
                    payload.push_back(0);
                }
            }
            pushBE32(staticSection, static_cast<uint32_t>(payload.size()));
            staticSection.insert(staticSection.end(), payload.begin(), payload.end());
            pushBE32(staticSection, 0xFFFFFFFFu);
        }

        uint32_t codeBase = static_cast<uint32_t>(
            42 + 4 + procNames.size() * 24 + 4 + identPayload.size() + 4 + staticSection.size());

        for (size_t i = 0; i < procNames.size(); ++i) {
            pushBE32(img, nameOffsets[i]);                      // field_0: name offset
            pushBE32(img, 0);                                   // field_4: flags
            pushBE32(img, 0);                                   // field_8: timer
            pushBE32(img, 0);                                   // field_C: condition offset
            pushBE32(img, codeBase + procOffsetsInCode[i]);     // field_10: address
            pushBE32(img, 0);                                   // field_14: arg count
        }

        pushBE32(img, static_cast<uint32_t>(identPayload.size()));
        img.insert(img.end(), identPayload.begin(), identPayload.end());
        pushBE32(img, 0xFFFFFFFFu); // end-of-identifiers sentinel

        img.insert(img.end(), staticSection.begin(), staticSection.end());

        assert(img.size() == codeBase);
        img.insert(img.end(), code.begin(), code.end());

        FILE* f = fopen(path, "wb");
        assert(f != NULL);
        assert(fwrite(img.data(), 1, img.size(), f) == img.size());
        fclose(f);
    }
};

} // namespace

int main()
{
    char dirTemplate[] = "/tmp/fo-int-test-XXXXXX";
    char* tmpDir = mkdtemp(dirTemplate);
    assert(tmpDir != NULL);

    DB_DATABASE* db = db_init(NULL, NULL, tmpDir, 0);
    assert(db != INVALID_DATABASE_HANDLE);
    assert(db_select(db) == 0);

    initInterpreter();
    interpretSetTimeFunc(fakeTimer, 100); // 100 ticks/sec => 10 ms per tick

    // 1. Test arithmetic wraparound (INT_MIN - 1, -INT_MIN, INT_MIN % -1 == 0) + float pop + 64-bit ptr not!
    {
        ScriptBuilder sb;
        // Code at offset 0:
        //   push INT_MIN, push -1, MOD -> should push 0
        //   push INT_MIN, NEG -> should wrap cleanly (no UBSan!)
        //   EXIT_PROGRAM
        pushBE16(sb.code, VALUE_TYPE_INT);
        pushBE32(sb.code, static_cast<uint32_t>(INT_MIN));
        pushBE16(sb.code, VALUE_TYPE_INT);
        pushBE32(sb.code, static_cast<uint32_t>(-1));
        pushBE16(sb.code, OPCODE_MOD);

        pushBE16(sb.code, VALUE_TYPE_INT);
        pushBE32(sb.code, static_cast<uint32_t>(INT_MIN));
        pushBE16(sb.code, OPCODE_NEGATE);

        pushBE16(sb.code, OPCODE_EXIT_PROGRAM);
        sb.addProc("start", 0);

        char path[512];
        snprintf(path, sizeof(path), "%s/arith.int", tmpDir);
        sb.writeToFile(path);

        Program* prog = allocateProgram("arith.int");
        assert(prog != NULL);
        int startIdx = interpretFindProcedure(prog, "start");
        assert(startIdx == 0);
        // Set IP to start procedure address.
        unsigned char* p0 = prog->procedures + 4;
        uint32_t startAddr = (uint32_t(p0[16]) << 24) | (uint32_t(p0[17]) << 16) | (uint32_t(p0[18]) << 8) | p0[19];
        prog->instructionPointer = static_cast<int>(startAddr);

        interpret(prog, 20);
        assert((prog->flags & PROGRAM_FLAG_0x04) == 0); // no error!
        int negRes = programStackPopInteger(prog);
        int modRes = programStackPopInteger(prog);
        assert(modRes == 0);
        assert(negRes == INT_MIN);

        // Verify programStackPopFloat accepts VALUE_TYPE_FLOAT!
        programStackPushFloat(prog, 2.5f);
        assert(programStackPopFloat(prog) == 2.5f);

        // Verify 64-bit pointer with low 32 bits == 0 is NOT treated as empty by isEmpty()!
        ProgramValue pv = {};
        pv.opcode = VALUE_TYPE_PTR;
        pv.pointerValue = reinterpret_cast<void*>(static_cast<uintptr_t>(0x100000000ULL));
        assert(!pv.isEmpty());

        // Verify dynamic string is NOT treated as empty by isEmpty()!
        char dyn[] = "hello";
        programStackPushString(prog, dyn);
        ProgramValue sv = programStackPopValue(prog);
        assert(!sv.isEmpty());

        interpretFreeProgram(prog);
        unlink(path);
    }

    // 2. Invalid opcode >= OPCODE_MAX_COUNT (0x83FF) must fail cleanly without OOB opTable read!
    {
        ScriptBuilder sb;
        pushBE16(sb.code, 0x83FF);
        sb.addProc("bad", 0);

        char path[512];
        snprintf(path, sizeof(path), "%s/badop.int", tmpDir);
        sb.writeToFile(path);

        Program* prog = allocateProgram("badop.int");
        assert(prog != NULL);
        unsigned char* p0 = prog->procedures + 4;
        uint32_t startAddr = (uint32_t(p0[16]) << 24) | (uint32_t(p0[17]) << 16) | (uint32_t(p0[18]) << 8) | p0[19];
        prog->instructionPointer = static_cast<int>(startAddr);

        interpret(prog, 10);
        assert((prog->flags & PROGRAM_FLAG_0x04) != 0); // cleanly trapped error!

        interpretFreeProgram(prog);
        unlink(path);
    }

    // 3. Timed procedures & nested pause (suspend/resume) must shift ALL procedures (proc 0 AND proc 1)!
    {
        ScriptBuilder sb;
        // proc 0: CALL_AT(proc=0, delay=1s), CALL_AT(proc=1, delay=1s), STOP_PROGRAM
        pushBE16(sb.code, VALUE_TYPE_INT);
        pushBE32(sb.code, 1); // delay = 1s -> +1000ms
        pushBE16(sb.code, VALUE_TYPE_INT);
        pushBE32(sb.code, 0); // proc 0
        pushBE16(sb.code, OPCODE_CALL_AT);

        pushBE16(sb.code, VALUE_TYPE_INT);
        pushBE32(sb.code, 1); // delay = 1s -> +1000ms
        pushBE16(sb.code, VALUE_TYPE_INT);
        pushBE32(sb.code, 1); // proc 1
        pushBE16(sb.code, OPCODE_CALL_AT);

        pushBE16(sb.code, OPCODE_STOP_PROGRAM);
        uint32_t proc1Off = static_cast<uint32_t>(sb.code.size());
        pushBE16(sb.code, OPCODE_STOP_PROGRAM);

        sb.addProc("p0", 0);
        sb.addProc("p1", proc1Off);

        char path[512];
        snprintf(path, sizeof(path), "%s/timers.int", tmpDir);
        sb.writeToFile(path);

        gClockTicks = 100; // 1000 ms
        Program* prog = allocateProgram("timers.int");
        assert(prog != NULL);
        unsigned char* p0 = prog->procedures + 4;
        unsigned char* p1 = p0 + sizeof(Procedure);
        uint32_t startAddr = (uint32_t(p0[16]) << 24) | (uint32_t(p0[17]) << 16) | (uint32_t(p0[18]) << 8) | p0[19];
        prog->instructionPointer = static_cast<int>(startAddr);
        runProgram(prog);
        interpret(prog, 20);

        auto readTimer = [](const unsigned char* p) -> uint32_t {
            return (uint32_t(p[8]) << 24) | (uint32_t(p[9]) << 16) | (uint32_t(p[10]) << 8) | p[11];
        };
        assert(readTimer(p0) == 2000);
        assert(readTimer(p1) == 2000);

        // Nested pause for 50 ticks (= 500 ms).
        interpretSuspendEvents();
        gClockTicks = 120;
        interpretSuspendEvents();
        gClockTicks = 150;
        interpretResumeEvents(); // still suspended (depth 2 -> 1)
        assert(readTimer(p0) == 2000);
        assert(readTimer(p1) == 2000);

        interpretResumeEvents(); // resumed (depth 1 -> 0), +500 ms applied to BOTH p0 and p1!
        assert(readTimer(p0) == 2500);
        assert(readTimer(p1) == 2500);

        clearPrograms();
        unlink(path);
    }

    // 4. Real Fallout 1 .INT static strings layout: empty (0xFFFFFFFF) and populated (like ABEL.INT: "off").
    {
        ScriptBuilder emptySb;
        pushBE16(emptySb.code, OPCODE_EXIT_PROGRAM);
        emptySb.addProc("start", 0);

        char emptyPath[512];
        snprintf(emptyPath, sizeof(emptyPath), "%s/empty_str.int", tmpDir);
        emptySb.writeToFile(emptyPath);

        Program* emptyProg = allocateProgram("empty_str.int");
        assert(emptyProg != NULL);
        assert(interpretGetString(emptyProg, RAW_VALUE_TYPE_STATIC_STRING, 6) == NULL);
        interpretFreeProgram(emptyProg);
        unlink(emptyPath);

        ScriptBuilder strSb;
        strSb.staticStrings.push_back("off");
        pushBE16(strSb.code, OPCODE_EXIT_PROGRAM);
        strSb.addProc("start", 0);

        char strPath[512];
        snprintf(strPath, sizeof(strPath), "%s/with_str.int", tmpDir);
        strSb.writeToFile(strPath);

        Program* strProg = allocateProgram("with_str.int");
        assert(strProg != NULL);
        char* s = interpretGetString(strProg, RAW_VALUE_TYPE_STATIC_STRING, 6);
        assert(s != NULL && strcmp(s, "off") == 0);
        assert(interpretGetString(strProg, RAW_VALUE_TYPE_STATIC_STRING, 0) == NULL);
        assert(interpretGetString(strProg, RAW_VALUE_TYPE_STATIC_STRING, 10) == NULL);
        interpretFreeProgram(strProg);
        unlink(strPath);
    }

    // 5. Optional real-asset integration check: load ALL .INT scripts from FO_TEST_MASTER_DAT if set.
    const char* masterDat = getenv("FO_TEST_MASTER_DAT");
    if (masterDat != NULL && masterDat[0] != '\0') {
        DB_DATABASE* realDb = db_init(masterDat, NULL, NULL, 0);
        assert(realDb != INVALID_DATABASE_HANDLE);
        assert(db_select(realDb) == 0);

        char** files = NULL;
        int count = db_get_file_list("scripts\\*.int", &files, NULL, 0);
        assert(count > 0);
        int loaded = 0;
        for (int i = 0; i < count; ++i) {
            char relPath[256];
            snprintf(relPath, sizeof(relPath), "scripts\\%s", files[i]);
            Program* p = allocateProgram(relPath);
            assert(p != NULL);
            interpretFreeProgram(p);
            loaded++;
        }
        printf("interpreter_test: loaded %d/%d real .INT scripts from %s\n", loaded, count, masterDat);
        assert(loaded == count);
        db_free_file_list(&files, NULL);
        assert(db_select(db) == 0);
        assert(db_close(realDb) == 0);
    }

    interpretClose();
    assert(db_close(db) == 0);
    rmdir(tmpDir);
    return 0;
}
