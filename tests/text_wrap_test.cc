#include "game/fontmgr.h"
#include "game/wordwrap.h"
#include "plib/db/db.h"
#include "plib/gnw/text.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <vector>

namespace fallout {

unsigned char colorTable[32768];
int debug_printf(const char*, ...) { return 0; }
void* mymalloc(size_t size, const char*, int) { return malloc(size); }
void myfree(void* ptr, const char*, int) { free(ptr); }
void* mem_malloc(size_t size) { return malloc(size); }
void mem_free(void* ptr) { free(ptr); }
unsigned char* getColorBlendTable(int) { return NULL; }
void freeColorBlendTable(int) {}

} // namespace fallout

using namespace fallout;

namespace {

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

void writeSyntheticAaf(const char* path)
{
    // AAF header: "AAFF" + maxHeight(10) + letterSpacing(1) + wordSpacing(4) + lineSpacing(1)
    // + 256 glyph entries (width, height, offset) + 16 bytes dummy pixel data.
    std::vector<uint8_t> img;
    pushBE32(img, 0x41414646); // 'AAFF'
    pushBE16(img, 10);         // maxHeight
    pushBE16(img, 1);          // letterSpacing
    pushBE16(img, 4);          // wordSpacing
    pushBE16(img, 1);          // lineSpacing

    for (int i = 0; i < 256; ++i) {
        uint16_t w = (i == ' ') ? 4 : ((i >= 0x80) ? 7 : 6);
        pushBE16(img, w);  // width
        pushBE16(img, 8);  // height
        pushBE32(img, 0);  // offset
    }
    img.resize(img.size() + 64, 0);

    FILE* f = fopen(path, "wb");
    assert(f != NULL);
    assert(fwrite(img.data(), 1, img.size(), f) == img.size());
    fclose(f);
}

} // namespace

int main()
{
    char dirTemplate[] = "/tmp/fo-wrap-test-XXXXXX";
    char* tmpDir = mkdtemp(dirTemplate);
    assert(tmpDir != NULL);

    char fontPath[512];
    snprintf(fontPath, sizeof(fontPath), "%s/font1.aaf", tmpDir);
    writeSyntheticAaf(fontPath);

    DB_DATABASE* db = db_init(NULL, NULL, tmpDir, 0);
    assert(db != INVALID_DATABASE_HANDLE);
    assert(db_select(db) == 0);

    assert(FMInit() == 0);

    // Wire up FontMgr function pointers exactly as game.cc does.
    static FontMgr aliasMgr = {
        100,
        110,
        FMtext_font,
        FMtext_to_buf,
        FMtext_height,
        FMtext_width,
        FMtext_char_width,
        FMtext_mono_width,
        FMtext_spacing,
        FMtext_size,
        FMtext_max,
    };
    assert(text_add_manager(&aliasMgr) == 0);
    text_font(101);

    // 1. All Cyrillic CP866 bytes (0x80..0xFF) must return positive width without negative OOB read.
    for (int c = 0x80; c <= 0xFF; ++c) {
        assert(FMtext_char_width(static_cast<char>(c)) == 7);
        assert(text_char_width(static_cast<char>(c)) == 7);
    }
    assert(FMtext_char_width(' ') == 4);
    assert(FMtext_char_width('A') == 6);

    // 2. Wrap a long CP866 Russian description (including byte 0xA0 = 'а') into 140px box.
    // Heap-allocate exact size so ASan catches any 1-byte past-NUL read/write!
    const char* cp866Sample =
        "\x83\xae\xa2\xae\xe0\xe3\xad \xe3\xe1\xaf\xa5\xa2\xa0\xa5\xe2 "
        "\xa2\xe1\xe2\xa0\xa2\xab\xef\xe2\xec \xa4\xa2\xa0 \xe1\xab\xae\xa2\xa0 "
        "\xe2\xa0\xac, \xa3\xa4\xa5 \xa4\xe0\xe3\xa3\xa8\xa5 \xad\xa5 \xac\xae\xa3\xe3\xe2.";
    size_t len = strlen(cp866Sample);
    char* heapStr = static_cast<char*>(malloc(len + 1));
    assert(heapStr != NULL);
    memcpy(heapStr, cp866Sample, len + 1);

    short breakpoints[WORD_WRAP_MAX_COUNT];
    short count = 0;
    assert(word_wrap(heapStr, 140, breakpoints, &count) == 0);
    assert(count >= 3); // Must wrap into multiple lines!
    assert(breakpoints[0] == 0);
    assert(breakpoints[count - 1] == static_cast<short>(len)); // Must NOT exceed strlen (no +1 past NUL)!

    // Verify every wrapped line fits within 140px and simulates editor.cc's in-place NUL swap safely.
    for (int i = 0; i < count - 1; ++i) {
        short beg = breakpoints[i];
        short end = breakpoints[i + 1];
        assert(beg >= 0 && end >= beg && end <= static_cast<short>(len));
        char saved = heapStr[end];
        heapStr[end] = '\0';
        int lineW = text_width(heapStr + beg);
        assert(lineW <= 140);
        heapStr[end] = saved;
    }

    free(heapStr);
    FMExit();
    assert(db_close(db) == 0);
    unlink(fontPath);
    rmdir(tmpDir);

    printf("text_wrap_test: ALL PASSED (wrapped into %d lines)\n", count - 1);
    return 0;
}
