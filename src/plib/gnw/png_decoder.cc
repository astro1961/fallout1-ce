#include "plib/gnw/png_decoder.h"

#include <algorithm>
#include <cmath>
#include <stdio.h>
#include <string.h>

namespace fallout {

namespace {

constexpr int kMaxPngDimension = 8192;
constexpr size_t kMaxPngPixels = 33554432u; // 32M pixels (~128 MiB RGBA cap)
constexpr size_t kMaxInflatedBytes = 140u * 1024u * 1024u;

static inline uint32_t readBe32(const unsigned char* p)
{
    return (static_cast<uint32_t>(p[0]) << 24)
        | (static_cast<uint32_t>(p[1]) << 16)
        | (static_cast<uint32_t>(p[2]) << 8)
        | static_cast<uint32_t>(p[3]);
}

static inline uint16_t readLe16(const unsigned char* p)
{
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

static uint32_t computeAdler32(const unsigned char* data, size_t len)
{
    uint32_t s1 = 1;
    uint32_t s2 = 0;
    constexpr uint32_t kMod = 65521u;
    for (size_t i = 0; i < len; ++i) {
        s1 = (s1 + data[i]) % kMod;
        s2 = (s2 + s1) % kMod;
    }
    return (s2 << 16) | s1;
}

class BitReader {
public:
    BitReader(const unsigned char* data, size_t size)
        : _data(data)
        , _size(size)
        , _bytePos(0)
        , _bitBuf(0)
        , _bitCount(0)
    {
    }

    bool readBits(int count, uint32_t* outValue)
    {
        if (count < 0 || count > 24) {
            return false;
        }
        while (_bitCount < count) {
            if (_bytePos >= _size) {
                return false;
            }
            _bitBuf |= static_cast<uint32_t>(_data[_bytePos++]) << _bitCount;
            _bitCount += 8;
        }
        *outValue = _bitBuf & ((1u << count) - 1u);
        _bitBuf >>= count;
        _bitCount -= count;
        return true;
    }

    void alignToByte()
    {
        int discard = _bitCount & 7;
        _bitBuf >>= discard;
        _bitCount -= discard;
    }

    bool readAlignedBytes(unsigned char* dst, size_t count)
    {
        alignToByte();
        // Drain any whole bytes sitting in _bitBuf first.
        while (count > 0 && _bitCount >= 8) {
            *dst++ = static_cast<unsigned char>(_bitBuf & 0xFFu);
            _bitBuf >>= 8;
            _bitCount -= 8;
            --count;
        }
        if (count > _size - _bytePos) {
            return false;
        }
        if (count > 0) {
            memcpy(dst, _data + _bytePos, count);
            _bytePos += count;
        }
        return true;
    }

    size_t remainingBytes() const
    {
        return (_size - _bytePos) + static_cast<size_t>(_bitCount / 8);
    }

private:
    const unsigned char* _data;
    size_t _size;
    size_t _bytePos;
    uint32_t _bitBuf;
    int _bitCount;
};

struct HuffmanTree {
    static constexpr int kMaxBits = 15;
    static constexpr int kMaxSymbols = 288;

    int counts[kMaxBits + 1];
    uint16_t symbols[kMaxSymbols];
    int maxCodeLen = 0;

    bool build(const int* lengths, int numSymbols)
    {
        if (numSymbols <= 0 || numSymbols > kMaxSymbols) {
            return false;
        }

        memset(counts, 0, sizeof(counts));
        maxCodeLen = 0;

        for (int i = 0; i < numSymbols; ++i) {
            int len = lengths[i];
            if (len < 0 || len > kMaxBits) {
                return false;
            }
            if (len > 0) {
                counts[len]++;
                if (len > maxCodeLen) {
                    maxCodeLen = len;
                }
            }
        }

        if (maxCodeLen == 0) {
            return false;
        }

        // Verify tree isn't oversubscribed.
        int left = 1;
        for (int bits = 1; bits <= kMaxBits; ++bits) {
            left <<= 1;
            left -= counts[bits];
            if (left < 0) {
                return false;
            }
        }

        int offsets[kMaxBits + 1];
        offsets[1] = 0;
        for (int bits = 1; bits < kMaxBits; ++bits) {
            offsets[bits + 1] = offsets[bits] + counts[bits];
        }

        for (int sym = 0; sym < numSymbols; ++sym) {
            int len = lengths[sym];
            if (len > 0) {
                symbols[offsets[len]++] = static_cast<uint16_t>(sym);
            }
        }

        return true;
    }

    bool decode(BitReader& reader, int* outSymbol) const
    {
        int code = 0;
        int first = 0;
        int index = 0;

        for (int len = 1; len <= maxCodeLen; ++len) {
            uint32_t bit = 0;
            if (!reader.readBits(1, &bit)) {
                return false;
            }
            code |= static_cast<int>(bit);
            int count = counts[len];
            if (code - count < first) {
                *outSymbol = symbols[index + (code - first)];
                return true;
            }
            index += count;
            first += count;
            first <<= 1;
            code <<= 1;
        }

        return false;
    }
};

static bool buildFixedHuffman(HuffmanTree* litLenTree, HuffmanTree* distTree)
{
    int litLengths[288];
    for (int i = 0; i <= 143; ++i) litLengths[i] = 8;
    for (int i = 144; i <= 255; ++i) litLengths[i] = 9;
    for (int i = 256; i <= 279; ++i) litLengths[i] = 7;
    for (int i = 280; i <= 287; ++i) litLengths[i] = 8;

    int distLengths[32];
    for (int i = 0; i < 32; ++i) distLengths[i] = 5;

    return litLenTree->build(litLengths, 288) && distTree->build(distLengths, 32);
}

static bool buildDynamicHuffman(BitReader& reader, HuffmanTree* litLenTree, HuffmanTree* distTree)
{
    static constexpr int kOrder[19] = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
    };

    uint32_t hlitBits = 0;
    uint32_t hdistBits = 0;
    uint32_t hclenBits = 0;
    if (!reader.readBits(5, &hlitBits)
        || !reader.readBits(5, &hdistBits)
        || !reader.readBits(4, &hclenBits)) {
        return false;
    }

    int hlit = static_cast<int>(hlitBits) + 257;
    int hdist = static_cast<int>(hdistBits) + 1;
    int hclen = static_cast<int>(hclenBits) + 4;
    if (hlit > 286 || hdist > 30) {
        return false;
    }

    int codeLengths[19];
    memset(codeLengths, 0, sizeof(codeLengths));
    for (int i = 0; i < hclen; ++i) {
        uint32_t v = 0;
        if (!reader.readBits(3, &v)) {
            return false;
        }
        codeLengths[kOrder[i]] = static_cast<int>(v);
    }

    HuffmanTree codeTree;
    if (!codeTree.build(codeLengths, 19)) {
        return false;
    }

    int totalLengths = hlit + hdist;
    int lengths[286 + 30];
    int idx = 0;
    while (idx < totalLengths) {
        int sym = 0;
        if (!codeTree.decode(reader, &sym)) {
            return false;
        }
        if (sym < 16) {
            lengths[idx++] = sym;
        } else if (sym == 16) {
            if (idx == 0) {
                return false;
            }
            uint32_t extra = 0;
            if (!reader.readBits(2, &extra)) {
                return false;
            }
            int repeat = 3 + static_cast<int>(extra);
            int prev = lengths[idx - 1];
            if (idx + repeat > totalLengths) {
                return false;
            }
            for (int r = 0; r < repeat; ++r) {
                lengths[idx++] = prev;
            }
        } else if (sym == 17) {
            uint32_t extra = 0;
            if (!reader.readBits(3, &extra)) {
                return false;
            }
            int repeat = 3 + static_cast<int>(extra);
            if (idx + repeat > totalLengths) {
                return false;
            }
            for (int r = 0; r < repeat; ++r) {
                lengths[idx++] = 0;
            }
        } else if (sym == 18) {
            uint32_t extra = 0;
            if (!reader.readBits(7, &extra)) {
                return false;
            }
            int repeat = 11 + static_cast<int>(extra);
            if (idx + repeat > totalLengths) {
                return false;
            }
            for (int r = 0; r < repeat; ++r) {
                lengths[idx++] = 0;
            }
        } else {
            return false;
        }
    }

    if (!litLenTree->build(lengths, hlit)) {
        return false;
    }

    // Distance tree may legally be all-zeros if block contains only literals.
    bool anyDist = false;
    for (int i = 0; i < hdist; ++i) {
        if (lengths[hlit + i] != 0) {
            anyDist = true;
            break;
        }
    }
    if (anyDist) {
        if (!distTree->build(lengths + hlit, hdist)) {
            return false;
        }
    } else {
        distTree->maxCodeLen = 0;
    }

    return true;
}

static bool inflateZlib(const unsigned char* src, size_t srcSize, std::vector<unsigned char>* out, size_t expectedSize)
{
    if (src == NULL || srcSize < 6 || out == NULL) {
        return false;
    }

    unsigned char cmf = src[0];
    unsigned char flg = src[1];
    if ((cmf & 0x0Fu) != 8) {
        return false; // Not deflate
    }
    if ((cmf >> 4) > 7) {
        return false; // Invalid window size
    }
    if ((((static_cast<unsigned int>(cmf) << 8) | flg) % 31u) != 0u) {
        return false; // Bad zlib header checksum
    }
    if ((flg & 0x20u) != 0u) {
        return false; // Preset dictionary not used in PNG
    }

    static constexpr int kLenBase[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static constexpr int kLenExtra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static constexpr int kDistBase[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
        8193, 12289, 16385, 24577
    };
    static constexpr int kDistExtra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };

    out->clear();
    if (expectedSize > 0 && expectedSize <= kMaxInflatedBytes) {
        out->reserve(expectedSize);
    }

    // Exclude 2-byte zlib header and 4-byte trailing Adler-32.
    BitReader reader(src + 2, srcSize - 2);
    bool isFinal = false;

    while (!isFinal) {
        uint32_t bfinal = 0;
        uint32_t btype = 0;
        if (!reader.readBits(1, &bfinal) || !reader.readBits(2, &btype)) {
            return false;
        }
        isFinal = (bfinal != 0);

        if (btype == 0) {
            unsigned char hdr[4];
            if (!reader.readAlignedBytes(hdr, 4)) {
                return false;
            }
            uint16_t len = readLe16(hdr);
            uint16_t nlen = readLe16(hdr + 2);
            if (static_cast<uint16_t>(~len) != nlen) {
                return false;
            }
            if (out->size() + len > kMaxInflatedBytes) {
                return false;
            }
            size_t oldSize = out->size();
            out->resize(oldSize + len);
            if (len > 0 && !reader.readAlignedBytes(out->data() + oldSize, len)) {
                return false;
            }
        } else if (btype == 1 || btype == 2) {
            HuffmanTree litLenTree;
            HuffmanTree distTree;
            if (btype == 1) {
                if (!buildFixedHuffman(&litLenTree, &distTree)) {
                    return false;
                }
            } else {
                if (!buildDynamicHuffman(reader, &litLenTree, &distTree)) {
                    return false;
                }
            }

            while (true) {
                int sym = 0;
                if (!litLenTree.decode(reader, &sym)) {
                    return false;
                }
                if (sym < 256) {
                    if (out->size() + 1 > kMaxInflatedBytes) {
                        return false;
                    }
                    out->push_back(static_cast<unsigned char>(sym));
                } else if (sym == 256) {
                    break;
                } else {
                    int lenIdx = sym - 257;
                    if (lenIdx < 0 || lenIdx >= 29) {
                        return false;
                    }
                    uint32_t extraLen = 0;
                    if (kLenExtra[lenIdx] > 0 && !reader.readBits(kLenExtra[lenIdx], &extraLen)) {
                        return false;
                    }
                    int matchLen = kLenBase[lenIdx] + static_cast<int>(extraLen);

                    if (distTree.maxCodeLen == 0) {
                        return false;
                    }
                    int distSym = 0;
                    if (!distTree.decode(reader, &distSym)) {
                        return false;
                    }
                    if (distSym < 0 || distSym >= 30) {
                        return false;
                    }
                    uint32_t extraDist = 0;
                    if (kDistExtra[distSym] > 0 && !reader.readBits(kDistExtra[distSym], &extraDist)) {
                        return false;
                    }
                    size_t distance = static_cast<size_t>(kDistBase[distSym]) + static_cast<size_t>(extraDist);
                    if (distance == 0 || distance > out->size()) {
                        return false;
                    }
                    if (out->size() + static_cast<size_t>(matchLen) > kMaxInflatedBytes) {
                        return false;
                    }
                    size_t copyPos = out->size() - distance;
                    for (int k = 0; k < matchLen; ++k) {
                        unsigned char b = (*out)[copyPos + k];
                        out->push_back(b);
                    }
                }
            }
        } else {
            return false;
        }
    }

    // Verify trailing Adler-32 checksum if present.
    unsigned char adlerBytes[4];
    if (reader.readAlignedBytes(adlerBytes, 4)) {
        uint32_t expectedAdler = readBe32(adlerBytes);
        uint32_t actualAdler = computeAdler32(out->data(), out->size());
        if (expectedAdler != actualAdler) {
            return false;
        }
    }

    return true;
}

static inline unsigned char paethPredictor(unsigned char a, unsigned char b, unsigned char c)
{
    int ia = static_cast<int>(a);
    int ib = static_cast<int>(b);
    int ic = static_cast<int>(c);
    int p = ia + ib - ic;
    int pa = std::abs(p - ia);
    int pb = std::abs(p - ib);
    int pc = std::abs(p - ic);
    if (pa <= pb && pa <= pc) {
        return a;
    }
    if (pb <= pc) {
        return b;
    }
    return c;
}

static bool unfilterPass(
    const unsigned char* src,
    size_t srcOffset,
    size_t srcTotal,
    int width,
    int height,
    int bitsPerPixel,
    int bppBytes,
    std::vector<unsigned char>* rawOut,
    size_t* outNextOffset)
{
    size_t rowBytes = (static_cast<size_t>(width) * static_cast<size_t>(bitsPerPixel) + 7u) / 8u;
    size_t strideWithFilter = rowBytes + 1u;
    if (srcOffset > srcTotal || static_cast<size_t>(height) * strideWithFilter > srcTotal - srcOffset) {
        return false;
    }

    rawOut->assign(static_cast<size_t>(height) * rowBytes, 0);
    const unsigned char* inPtr = src + srcOffset;

    for (int y = 0; y < height; ++y) {
        unsigned char filter = *inPtr++;
        unsigned char* cur = rawOut->data() + static_cast<size_t>(y) * rowBytes;
        const unsigned char* prev = (y > 0) ? (cur - rowBytes) : NULL;

        switch (filter) {
        case 0: // None
            memcpy(cur, inPtr, rowBytes);
            break;
        case 1: // Sub
            for (size_t i = 0; i < rowBytes; ++i) {
                unsigned char left = (i >= static_cast<size_t>(bppBytes)) ? cur[i - bppBytes] : 0;
                cur[i] = static_cast<unsigned char>((inPtr[i] + left) & 0xFFu);
            }
            break;
        case 2: // Up
            for (size_t i = 0; i < rowBytes; ++i) {
                unsigned char up = (prev != NULL) ? prev[i] : 0;
                cur[i] = static_cast<unsigned char>((inPtr[i] + up) & 0xFFu);
            }
            break;
        case 3: // Average
            for (size_t i = 0; i < rowBytes; ++i) {
                unsigned char left = (i >= static_cast<size_t>(bppBytes)) ? cur[i - bppBytes] : 0;
                unsigned char up = (prev != NULL) ? prev[i] : 0;
                unsigned char avg = static_cast<unsigned char>((static_cast<int>(left) + static_cast<int>(up)) >> 1);
                cur[i] = static_cast<unsigned char>((inPtr[i] + avg) & 0xFFu);
            }
            break;
        case 4: // Paeth
            for (size_t i = 0; i < rowBytes; ++i) {
                unsigned char left = (i >= static_cast<size_t>(bppBytes)) ? cur[i - bppBytes] : 0;
                unsigned char up = (prev != NULL) ? prev[i] : 0;
                unsigned char upLeft = (prev != NULL && i >= static_cast<size_t>(bppBytes)) ? prev[i - bppBytes] : 0;
                cur[i] = static_cast<unsigned char>((inPtr[i] + paethPredictor(left, up, upLeft)) & 0xFFu);
            }
            break;
        default:
            return false;
        }
        inPtr += rowBytes;
    }

    *outNextOffset = srcOffset + static_cast<size_t>(height) * strideWithFilter;
    return true;
}

static inline unsigned char scaleSampleTo8(unsigned int sample, int bitDepth)
{
    if (bitDepth == 8) {
        return static_cast<unsigned char>(sample);
    }
    if (bitDepth == 16) {
        return static_cast<unsigned char>(sample >> 8);
    }
    unsigned int maxVal = (1u << bitDepth) - 1u;
    return static_cast<unsigned char>((sample * 255u + maxVal / 2u) / maxVal);
}

static inline unsigned int readSubByteSample(const unsigned char* row, int x, int bitDepth)
{
    int bitPos = x * bitDepth;
    unsigned char byte = row[bitPos >> 3];
    int shift = 8 - bitDepth - (bitPos & 7);
    return (static_cast<unsigned int>(byte) >> shift) & ((1u << bitDepth) - 1u);
}

struct PngMetadata {
    int width = 0;
    int height = 0;
    int bitDepth = 0;
    int colorType = 0;
    int interlace = 0;
    unsigned char palette[256 * 3];
    int paletteCount = 0;
    unsigned char paletteAlpha[256];
    bool hasTrnsColorKey = false;
    uint16_t trnsKey[3] = { 0, 0, 0 };
};

static void convertPassToRgba(
    const PngMetadata& meta,
    const std::vector<unsigned char>& rawPass,
    int passW,
    int passH,
    int xStart,
    int yStart,
    int xStep,
    int yStep,
    int bitsPerPixel,
    unsigned char* dstRgba)
{
    size_t rowBytes = (static_cast<size_t>(passW) * static_cast<size_t>(bitsPerPixel) + 7u) / 8u;

    for (int py = 0; py < passH; ++py) {
        const unsigned char* row = rawPass.data() + static_cast<size_t>(py) * rowBytes;
        int dy = yStart + py * yStep;
        unsigned char* dstRow = dstRgba + static_cast<size_t>(dy) * static_cast<size_t>(meta.width) * 4u;

        for (int px = 0; px < passW; ++px) {
            int dx = xStart + px * xStep;
            unsigned char* out = dstRow + static_cast<size_t>(dx) * 4u;
            unsigned char r = 0;
            unsigned char g = 0;
            unsigned char b = 0;
            unsigned char a = 255;

            switch (meta.colorType) {
            case 0: { // Grayscale
                unsigned int v = 0;
                if (meta.bitDepth < 8) {
                    v = readSubByteSample(row, px, meta.bitDepth);
                } else if (meta.bitDepth == 8) {
                    v = row[px];
                } else {
                    v = (static_cast<unsigned int>(row[px * 2]) << 8) | row[px * 2 + 1];
                }
                unsigned char g8 = scaleSampleTo8(v, meta.bitDepth);
                r = g = b = g8;
                if (meta.hasTrnsColorKey && v == meta.trnsKey[0]) {
                    a = 0;
                }
                break;
            }
            case 2: { // Truecolor RGB
                unsigned int rv = 0, gv = 0, bv = 0;
                if (meta.bitDepth == 8) {
                    rv = row[px * 3];
                    gv = row[px * 3 + 1];
                    bv = row[px * 3 + 2];
                } else {
                    rv = (static_cast<unsigned int>(row[px * 6]) << 8) | row[px * 6 + 1];
                    gv = (static_cast<unsigned int>(row[px * 6 + 2]) << 8) | row[px * 6 + 3];
                    bv = (static_cast<unsigned int>(row[px * 6 + 4]) << 8) | row[px * 6 + 5];
                }
                r = scaleSampleTo8(rv, meta.bitDepth);
                g = scaleSampleTo8(gv, meta.bitDepth);
                b = scaleSampleTo8(bv, meta.bitDepth);
                if (meta.hasTrnsColorKey && rv == meta.trnsKey[0] && gv == meta.trnsKey[1] && bv == meta.trnsKey[2]) {
                    a = 0;
                }
                break;
            }
            case 3: { // Indexed Palette
                unsigned int idx = (meta.bitDepth < 8)
                    ? readSubByteSample(row, px, meta.bitDepth)
                    : static_cast<unsigned int>(row[px]);
                if (static_cast<int>(idx) < meta.paletteCount) {
                    r = meta.palette[idx * 3];
                    g = meta.palette[idx * 3 + 1];
                    b = meta.palette[idx * 3 + 2];
                    a = meta.paletteAlpha[idx];
                } else {
                    r = g = b = 0;
                    a = 0;
                }
                break;
            }
            case 4: { // Grayscale + Alpha
                if (meta.bitDepth == 8) {
                    r = g = b = row[px * 2];
                    a = row[px * 2 + 1];
                } else {
                    r = g = b = row[px * 4];
                    a = row[px * 4 + 2];
                }
                break;
            }
            case 6: { // RGBA
                if (meta.bitDepth == 8) {
                    r = row[px * 4];
                    g = row[px * 4 + 1];
                    b = row[px * 4 + 2];
                    a = row[px * 4 + 3];
                } else {
                    r = row[px * 8];
                    g = row[px * 8 + 2];
                    b = row[px * 8 + 4];
                    a = row[px * 8 + 6];
                }
                break;
            }
            default:
                break;
            }

            out[0] = r;
            out[1] = g;
            out[2] = b;
            out[3] = a;
        }
    }
}

} // namespace

bool pngDecodeMemory(const unsigned char* data, size_t size, PngImage* outImage)
{
    if (data == NULL || size < 33 || outImage == NULL) {
        return false;
    }

    static constexpr unsigned char kPngSig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    if (memcmp(data, kPngSig, 8) != 0) {
        return false;
    }

    PngMetadata meta;
    memset(meta.palette, 0, sizeof(meta.palette));
    memset(meta.paletteAlpha, 255, sizeof(meta.paletteAlpha));

    bool sawIhdr = false;
    bool sawIend = false;
    std::vector<unsigned char> idat;

    size_t pos = 8;
    while (pos + 12 <= size) {
        uint32_t chunkLen = readBe32(data + pos);
        const unsigned char* chunkType = data + pos + 4;
        pos += 8;
        if (chunkLen > size - pos || pos + chunkLen + 4 > size) {
            return false;
        }
        const unsigned char* chunkData = data + pos;
        pos += chunkLen + 4; // skip chunk data + CRC

        if (memcmp(chunkType, "IHDR", 4) == 0) {
            if (sawIhdr || chunkLen != 13) {
                return false;
            }
            uint32_t w = readBe32(chunkData);
            uint32_t h = readBe32(chunkData + 4);
            if (w == 0 || h == 0 || w > static_cast<uint32_t>(kMaxPngDimension) || h > static_cast<uint32_t>(kMaxPngDimension)) {
                return false;
            }
            if (static_cast<size_t>(w) * static_cast<size_t>(h) > kMaxPngPixels) {
                return false;
            }
            meta.width = static_cast<int>(w);
            meta.height = static_cast<int>(h);
            meta.bitDepth = chunkData[8];
            meta.colorType = chunkData[9];
            unsigned char compression = chunkData[10];
            unsigned char filterMethod = chunkData[11];
            meta.interlace = chunkData[12];
            if (compression != 0 || filterMethod != 0 || (meta.interlace != 0 && meta.interlace != 1)) {
                return false;
            }
            sawIhdr = true;
        } else if (memcmp(chunkType, "PLTE", 4) == 0) {
            if (!sawIhdr || (chunkLen % 3u) != 0u || chunkLen > 768u) {
                return false;
            }
            meta.paletteCount = static_cast<int>(chunkLen / 3u);
            memcpy(meta.palette, chunkData, chunkLen);
        } else if (memcmp(chunkType, "tRNS", 4) == 0) {
            if (!sawIhdr) {
                return false;
            }
            if (meta.colorType == 3) {
                size_t n = std::min<size_t>(chunkLen, 256u);
                memcpy(meta.paletteAlpha, chunkData, n);
            } else if (meta.colorType == 0 && chunkLen == 2) {
                meta.hasTrnsColorKey = true;
                meta.trnsKey[0] = static_cast<uint16_t>((chunkData[0] << 8) | chunkData[1]);
            } else if (meta.colorType == 2 && chunkLen == 6) {
                meta.hasTrnsColorKey = true;
                meta.trnsKey[0] = static_cast<uint16_t>((chunkData[0] << 8) | chunkData[1]);
                meta.trnsKey[1] = static_cast<uint16_t>((chunkData[2] << 8) | chunkData[3]);
                meta.trnsKey[2] = static_cast<uint16_t>((chunkData[4] << 8) | chunkData[5]);
            }
        } else if (memcmp(chunkType, "IDAT", 4) == 0) {
            if (!sawIhdr) {
                return false;
            }
            if (idat.size() + chunkLen > kMaxInflatedBytes) {
                return false;
            }
            idat.insert(idat.end(), chunkData, chunkData + chunkLen);
        } else if (memcmp(chunkType, "IEND", 4) == 0) {
            sawIend = true;
            break;
        }
    }

    if (!sawIhdr || !sawIend || idat.empty()) {
        return false;
    }

    int channels = 0;
    bool depthValid = false;
    switch (meta.colorType) {
    case 0:
        channels = 1;
        depthValid = (meta.bitDepth == 1 || meta.bitDepth == 2 || meta.bitDepth == 4 || meta.bitDepth == 8 || meta.bitDepth == 16);
        break;
    case 2:
        channels = 3;
        depthValid = (meta.bitDepth == 8 || meta.bitDepth == 16);
        break;
    case 3:
        channels = 1;
        depthValid = (meta.bitDepth == 1 || meta.bitDepth == 2 || meta.bitDepth == 4 || meta.bitDepth == 8) && meta.paletteCount > 0;
        break;
    case 4:
        channels = 2;
        depthValid = (meta.bitDepth == 8 || meta.bitDepth == 16);
        break;
    case 6:
        channels = 4;
        depthValid = (meta.bitDepth == 8 || meta.bitDepth == 16);
        break;
    default:
        return false;
    }

    if (!depthValid) {
        return false;
    }

    int bitsPerPixel = channels * meta.bitDepth;
    int bppBytes = std::max(1, (bitsPerPixel + 7) / 8);

    size_t estSize = static_cast<size_t>(meta.height) * ((static_cast<size_t>(meta.width) * bitsPerPixel + 7u) / 8u + 1u);
    std::vector<unsigned char> inflated;
    if (!inflateZlib(idat.data(), idat.size(), &inflated, estSize)) {
        return false;
    }

    outImage->width = meta.width;
    outImage->height = meta.height;
    outImage->rgba.assign(static_cast<size_t>(meta.width) * static_cast<size_t>(meta.height) * 4u, 0);

    if (meta.interlace == 0) {
        std::vector<unsigned char> raw;
        size_t nextOffset = 0;
        if (!unfilterPass(inflated.data(), 0, inflated.size(), meta.width, meta.height, bitsPerPixel, bppBytes, &raw, &nextOffset)) {
            return false;
        }
        convertPassToRgba(meta, raw, meta.width, meta.height, 0, 0, 1, 1, bitsPerPixel, outImage->rgba.data());
    } else {
        static constexpr int kXStart[7] = { 0, 4, 0, 2, 0, 1, 0 };
        static constexpr int kYStart[7] = { 0, 0, 4, 0, 2, 0, 1 };
        static constexpr int kXStep[7] = { 8, 8, 4, 4, 2, 2, 1 };
        static constexpr int kYStep[7] = { 8, 8, 8, 4, 4, 2, 2 };

        size_t offset = 0;
        for (int pass = 0; pass < 7; ++pass) {
            int passW = (meta.width - kXStart[pass] + kXStep[pass] - 1) / kXStep[pass];
            int passH = (meta.height - kYStart[pass] + kYStep[pass] - 1) / kYStep[pass];
            if (passW <= 0 || passH <= 0) {
                continue;
            }
            std::vector<unsigned char> rawPass;
            if (!unfilterPass(inflated.data(), offset, inflated.size(), passW, passH, bitsPerPixel, bppBytes, &rawPass, &offset)) {
                return false;
            }
            convertPassToRgba(meta, rawPass, passW, passH, kXStart[pass], kYStart[pass], kXStep[pass], kYStep[pass], bitsPerPixel, outImage->rgba.data());
        }
    }

    return true;
}

bool pngDecodeFile(const char* path, PngImage* outImage)
{
    if (path == NULL || outImage == NULL) {
        return false;
    }

    FILE* fp = fopen(path, "rb");
    if (fp == NULL) {
        return false;
    }

    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return false;
    }
    long fileSize = ftell(fp);
    if (fileSize <= 0 || static_cast<size_t>(fileSize) > kMaxInflatedBytes) {
        fclose(fp);
        return false;
    }
    if (fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return false;
    }

    std::vector<unsigned char> bytes(static_cast<size_t>(fileSize));
    if (fread(bytes.data(), 1, bytes.size(), fp) != bytes.size()) {
        fclose(fp);
        return false;
    }
    fclose(fp);

    return pngDecodeMemory(bytes.data(), bytes.size(), outImage);
}

bool pngResampleRGBA(const PngImage& src, int targetWidth, int targetHeight, PngImage* outImage)
{
    if (src.width <= 0 || src.height <= 0 || targetWidth <= 0 || targetHeight <= 0 || outImage == NULL) {
        return false;
    }

    if (src.width == targetWidth && src.height == targetHeight) {
        *outImage = src;
        return true;
    }

    outImage->width = targetWidth;
    outImage->height = targetHeight;
    outImage->rgba.resize(static_cast<size_t>(targetWidth) * static_cast<size_t>(targetHeight) * 4u);

    const double scaleX = static_cast<double>(src.width) / static_cast<double>(targetWidth);
    const double scaleY = static_cast<double>(src.height) / static_cast<double>(targetHeight);

    if (scaleX >= 1.0 && scaleY >= 1.0) {
        // Area/box filter for crisp, alias-free downsampling of 2x/4x HD assets (premultiplied alpha).
        for (int dy = 0; dy < targetHeight; ++dy) {
            double y0 = static_cast<double>(dy) * scaleY;
            double y1 = static_cast<double>(dy + 1) * scaleY;
            int iy0 = std::max(0, static_cast<int>(std::floor(y0)));
            int iy1 = std::min(src.height - 1, static_cast<int>(std::ceil(y1)) - 1);
            if (iy1 < iy0) iy1 = iy0;

            for (int dx = 0; dx < targetWidth; ++dx) {
                double x0 = static_cast<double>(dx) * scaleX;
                double x1 = static_cast<double>(dx + 1) * scaleX;
                int ix0 = std::max(0, static_cast<int>(std::floor(x0)));
                int ix1 = std::min(src.width - 1, static_cast<int>(std::ceil(x1)) - 1);
                if (ix1 < ix0) ix1 = ix0;

                double sumR = 0.0, sumG = 0.0, sumB = 0.0, sumA = 0.0, weightSum = 0.0;
                for (int sy = iy0; sy <= iy1; ++sy) {
                    double wy = std::min(static_cast<double>(sy + 1), y1) - std::max(static_cast<double>(sy), y0);
                    if (wy <= 0.0) wy = 1.0;
                    const unsigned char* row = src.rgba.data() + static_cast<size_t>(sy) * static_cast<size_t>(src.width) * 4u;
                    for (int sx = ix0; sx <= ix1; ++sx) {
                        double wx = std::min(static_cast<double>(sx + 1), x1) - std::max(static_cast<double>(sx), x0);
                        if (wx <= 0.0) wx = 1.0;
                        double w = wx * wy;
                        const unsigned char* p = row + static_cast<size_t>(sx) * 4u;
                        double a = static_cast<double>(p[3]);
                        sumR += static_cast<double>(p[0]) * a * w;
                        sumG += static_cast<double>(p[1]) * a * w;
                        sumB += static_cast<double>(p[2]) * a * w;
                        sumA += a * w;
                        weightSum += w;
                    }
                }

                unsigned char* dst = outImage->rgba.data() + (static_cast<size_t>(dy) * static_cast<size_t>(targetWidth) + static_cast<size_t>(dx)) * 4u;
                double outA = weightSum > 0.0 ? (sumA / weightSum) : 0.0;
                if (sumA > 1e-6) {
                    dst[0] = static_cast<unsigned char>(std::clamp(std::lround(sumR / sumA), 0l, 255l));
                    dst[1] = static_cast<unsigned char>(std::clamp(std::lround(sumG / sumA), 0l, 255l));
                    dst[2] = static_cast<unsigned char>(std::clamp(std::lround(sumB / sumA), 0l, 255l));
                    dst[3] = static_cast<unsigned char>(std::clamp(std::lround(outA), 0l, 255l));
                } else {
                    dst[0] = dst[1] = dst[2] = dst[3] = 0;
                }
            }
        }
    } else {
        // Bilinear filter for upscaling / mixed aspect resampling.
        for (int dy = 0; dy < targetHeight; ++dy) {
            double fy = (static_cast<double>(dy) + 0.5) * scaleY - 0.5;
            int y0 = std::clamp(static_cast<int>(std::floor(fy)), 0, src.height - 1);
            int y1 = std::min(y0 + 1, src.height - 1);
            double ty = std::clamp(fy - static_cast<double>(y0), 0.0, 1.0);

            for (int dx = 0; dx < targetWidth; ++dx) {
                double fx = (static_cast<double>(dx) + 0.5) * scaleX - 0.5;
                int x0 = std::clamp(static_cast<int>(std::floor(fx)), 0, src.width - 1);
                int x1 = std::min(x0 + 1, src.width - 1);
                double tx = std::clamp(fx - static_cast<double>(x0), 0.0, 1.0);

                const unsigned char* p00 = src.rgba.data() + (static_cast<size_t>(y0) * src.width + x0) * 4u;
                const unsigned char* p10 = src.rgba.data() + (static_cast<size_t>(y0) * src.width + x1) * 4u;
                const unsigned char* p01 = src.rgba.data() + (static_cast<size_t>(y1) * src.width + x0) * 4u;
                const unsigned char* p11 = src.rgba.data() + (static_cast<size_t>(y1) * src.width + x1) * 4u;

                double w00 = (1.0 - tx) * (1.0 - ty);
                double w10 = tx * (1.0 - ty);
                double w01 = (1.0 - tx) * ty;
                double w11 = tx * ty;

                unsigned char* dst = outImage->rgba.data() + (static_cast<size_t>(dy) * targetWidth + dx) * 4u;
                for (int c = 0; c < 4; ++c) {
                    double v = p00[c] * w00 + p10[c] * w10 + p01[c] * w01 + p11[c] * w11;
                    dst[c] = static_cast<unsigned char>(std::clamp(std::lround(v), 0l, 255l));
                }
            }
        }
    }

    return true;
}

} // namespace fallout
