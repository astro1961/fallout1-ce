#include "plib/db/db.h"
#include "plib/db/lzss.h"

#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

using namespace fallout;

static int gCallbackHits = 0;

static void onReadCallback()
{
    gCallbackHits++;
}

static void writeBE32(FILE* f, uint32_t v)
{
    fputc((v >> 24) & 0xFF, f);
    fputc((v >> 16) & 0xFF, f);
    fputc((v >> 8) & 0xFF, f);
    fputc(v & 0xFF, f);
}

static void writeBE16(FILE* f, uint16_t v)
{
    fputc((v >> 8) & 0xFF, f);
    fputc(v & 0xFF, f);
}

static void testLzss()
{
    // Encode: flag 0x07 (bits 0,1,2 literals 'A','B','C'; bit 3 match at offset 4078 len 3 -> "ABC")
    // offset 4078 = 0xFEE => low = 0xEE, high = 0xF0 | (3 - 3) = 0xF0
    unsigned char encoded[] = {
        0x07, 'A', 'B', 'C', 0xEE, 0xF0
    };

    FILE* in = tmpfile();
    assert(in != NULL);
    fwrite(encoded, 1, sizeof(encoded), in);
    rewind(in);

    unsigned char out[16];
    memset(out, 0, sizeof(out));
    int n = lzss_decode_to_buf(in, out, sizeof(encoded), sizeof(out));
    assert(n == 6);
    assert(memcmp(out, "ABCABC", 6) == 0);

    // Bounded capacity must stop safely without overflowing.
    rewind(in);
    unsigned char smallOut[4];
    memset(smallOut, 0, sizeof(smallOut));
    int nSmall = lzss_decode_to_buf(in, smallOut, sizeof(encoded), sizeof(smallOut));
    assert(nSmall == 4);
    assert(memcmp(smallOut, "ABCA", 4) == 0);

    // Truncated stream (1 byte left when match expects 2) must not underflow/loop.
    rewind(in);
    memset(out, 0, sizeof(out));
    int nTrunc = lzss_decode_to_buf(in, out, 5, sizeof(out));
    assert(nTrunc == 3);
    assert(memcmp(out, "ABC", 3) == 0);

    // lzss_decode_to_file must match lzss_decode_to_buf.
    rewind(in);
    FILE* outFile = tmpfile();
    assert(outFile != NULL);
    lzss_decode_to_file(in, outFile, sizeof(encoded));
    rewind(outFile);
    unsigned char fileOut[16] = {};
    assert(fread(fileOut, 1, sizeof(fileOut), outFile) == 6);
    assert(memcmp(fileOut, "ABCABC", 6) == 0);

    fclose(outFile);
    fclose(in);
}

static void testDbAndCallbacks()
{
    char dirTemplate[] = "/tmp/fo-db-test-XXXXXX";
    char* tmpDir = mkdtemp(dirTemplate);
    assert(tmpDir != NULL);

    // Create a patch file.
    char patchPath[512];
    snprintf(patchPath, sizeof(patchPath), "%s/sample.bin", tmpDir);
    FILE* pf = fopen(patchPath, "wb");
    assert(pf != NULL);
    const char payload[] = "Hello Fallout 1 CE!";
    fwrite(payload, 1, sizeof(payload) - 1, pf);
    fclose(pf);

    // Create a minimal valid Fallout 1 DAT archive with:
    //  1) RAW32.BIN (flags=32, uncompressed, 12 bytes: 3 big-endian ints)
    //  2) LZ64.BIN  (flags=64, chunked compressed + raw blocks)
    char datPath[512];
    snprintf(datPath, sizeof(datPath), "%s/test.dat", tmpDir);
    FILE* df = fopen(datPath, "wb");
    assert(df != NULL);

    // DAT header:
    // dir_count=1, unknown1=1, unknown2=0, timestamp=0
    writeBE32(df, 1);
    writeBE32(df, 1);
    writeBE32(df, 0);
    writeBE32(df, 0);

    // Directory name: "."
    fputc(1, df);
    fputc('.', df);

    // Entries in ".": 2 files (must be sorted alphabetically for assoc_search!)
    // size=2, max=2, datasize=sizeof(dir_entry)=16, list_ptr=0
    writeBE32(df, 2);
    writeBE32(df, 2);
    writeBE32(df, sizeof(dir_entry));
    writeBE32(df, 0);

    // Placeholder offsets: we compute exact offsets first.
    // Header = 16, dir name = 2, dir entries header = 16
    // Entry 1: name "LZ64.BIN" (1+8=9) + 16 bytes metadata = 25
    // Entry 2: name "RAW32.BIN" (1+9=10) + 16 bytes metadata = 26
    // Data starts at 16 + 2 + 16 + 25 + 26 = 85.
    unsigned char lzBlock[] = { 0x07, 'A', 'B', 'C', 0xEE, 0xF0 }; // decodes to "ABCABC" (6 bytes)
    const char rawBlock[] = "1234"; // 4 bytes raw block
    // Mode-64 stream:
    //   block 1 (compressed): 2-byte len (sizeof(lzBlock)=6) + lzBlock (6) = 8 bytes
    //   block 2 (raw): 2-byte len (0x8000 | 4) + rawBlock (4) = 6 bytes
    // Total mode-64 packed = 14 bytes, unpacked = 10 bytes ("ABCABC1234").
    uint32_t lz64Offset = 85;
    uint32_t raw32Offset = lz64Offset + 14;

    // Entry 1: LZ64.BIN
    fputc(8, df);
    fwrite("LZ64.BIN", 1, 8, df);
    writeBE32(df, 64);          // flags
    writeBE32(df, lz64Offset);  // offset
    writeBE32(df, 10);          // unpacked length
    writeBE32(df, 14);          // packed length

    // Entry 2: RAW32.BIN
    fputc(9, df);
    fwrite("RAW32.BIN", 1, 9, df);
    writeBE32(df, 32);          // flags
    writeBE32(df, raw32Offset); // offset
    writeBE32(df, 12);          // length
    writeBE32(df, 0);           // packed

    assert(ftell(df) == static_cast<long>(lz64Offset));

    // Write LZ64.BIN data
    writeBE16(df, sizeof(lzBlock));
    fwrite(lzBlock, 1, sizeof(lzBlock), df);
    writeBE16(df, static_cast<uint16_t>(0x8000u | 4u));
    fwrite(rawBlock, 1, 4, df);

    assert(ftell(df) == static_cast<long>(raw32Offset));

    // Write RAW32.BIN data: three 32-bit ints
    writeBE32(df, 0x01020304u);
    writeBE32(df, 0x80000001u);
    writeBE32(df, 0x3FC00000u); // 1.5f in IEEE 754

    fclose(df);

    DB_DATABASE* db = db_init(datPath, NULL, tmpDir, 0);
    assert(db != INVALID_DATABASE_HANDLE);
    assert(db_select(db) == 0);

    // Enable small read callback threshold to stress callback accounting & underflow protection.
    gCallbackHits = 0;
    db_register_callback(onReadCallback, 4);

    // db_read_to_buf with LARGER capacity must succeed (<= capacity, not == capacity!).
    unsigned char bigBuf[64];
    memset(bigBuf, 0, sizeof(bigBuf));
    assert(db_read_to_buf("sample.bin", bigBuf, sizeof(bigBuf)) == 0);
    assert(memcmp(bigBuf, payload, sizeof(payload) - 1) == 0);
    assert(gCallbackHits > 0);

    // db_read_to_buf with TOO-SMALL capacity must fail.
    assert(db_read_to_buf("sample.bin", bigBuf, 4) == -1);

    // db_read_to_buf on mode-64 DAT file with callback active (used to infinite-loop!).
    memset(bigBuf, 0, sizeof(bigBuf));
    assert(db_read_to_buf("LZ64.BIN", bigBuf, sizeof(bigBuf)) == 0);
    assert(memcmp(bigBuf, "ABCABC1234", 10) == 0);

    // Stream read + seek on mode-64 DAT file.
    DB_FILE* f64 = db_fopen("LZ64.BIN", "rb");
    assert(f64 != NULL);
    unsigned char buf64[16] = {};
    assert(db_fread(buf64, 1, 10, f64) == 10);
    assert(memcmp(buf64, "ABCABC1234", 10) == 0);
    assert(db_fseek(f64, 5, SEEK_SET) == 0);
    assert(db_ftell(f64) == 5);
    assert(db_fgetc(f64) == 'C');
    assert(db_fseek(f64, 7, SEEK_SET) == 0);
    assert(db_fgetc(f64) == '2');
    assert(db_fseek(f64, 2, SEEK_SET) == 0);
    assert(db_fgetc(f64) == 'C');
    assert(db_fgets(reinterpret_cast<char*>(buf64), 0, f64) == NULL);
    assert(db_fclose(f64) == 0);

    // Stream read on mode-32 DAT file with callback active (used to mis-decrement field_10 by size!).
    DB_FILE* f32 = db_fopen("RAW32.BIN", "rb");
    assert(f32 != NULL);
    int ints[3] = {};
    assert(db_freadInt32List(f32, ints, 3) == 0);
    assert(ints[0] == 0x01020304);
    assert(static_cast<uint32_t>(ints[1]) == 0x80000001u);
    assert(db_ftell(f32) == 12);

    // Float roundtrip via db_fwriteFloat / db_freadFloat (64-bit safe!).
    assert(db_fseek(f32, 8, SEEK_SET) == 0);
    float flt = 0.0f;
    assert(db_freadFloat(f32, &flt) == 0);
    assert(fabsf(flt - 1.5f) < 1e-6f);
    assert(db_fclose(f32) == 0);

    DB_FILE* wf = db_fopen("float_out.bin", "wb");
    assert(wf != NULL);
    assert(db_fwriteFloat(wf, -3.25f) == 0);
    assert(db_fclose(wf) == 0);

    DB_FILE* rf = db_fopen("float_out.bin", "rb");
    assert(rf != NULL);
    float readBack = 0.0f;
    assert(db_freadFloat(rf, &readBack) == 0);
    assert(fabsf(readBack - (-3.25f)) < 1e-6f);
    assert(db_fclose(rf) == 0);

    db_register_callback(NULL, 0);
    assert(db_close(db) == 0);

    // Clean up temporary files.
    char floatPath[512];
    snprintf(floatPath, sizeof(floatPath), "%s/float_out.bin", tmpDir);
    unlink(floatPath);
    unlink(patchPath);
    unlink(datPath);
    rmdir(tmpDir);
}

int main()
{
    testLzss();
    testDbAndCallbacks();
    return 0;
}
