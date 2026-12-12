#include "plib/db/lzss.h"

#include <string.h>

namespace fallout {

namespace {

constexpr size_t kLzssDictSize = 4096;
constexpr size_t kLzssDictMask = kLzssDictSize - 1;
constexpr size_t kLzssDictInitPos = 4078;
constexpr size_t kLzssReadBufferSize = 4096;
constexpr size_t kLzssWriteBufferSize = 4096;

struct LzssReader {
    FILE* stream;
    unsigned int bytes_left;
    unsigned char* pos;
    unsigned char* end;
    unsigned char buffer[kLzssReadBufferSize];

    LzssReader(FILE* in, unsigned int length)
        : stream(in)
        , bytes_left(length)
        , pos(buffer)
        , end(buffer)
    {
    }

    bool refill()
    {
        if (bytes_left == 0) {
            return false;
        }

        size_t avail = static_cast<size_t>(end - pos);
        if (avail != 0 && pos != buffer) {
            memmove(buffer, pos, avail);
        }
        pos = buffer;
        end = buffer + avail;

        size_t to_read = kLzssReadBufferSize - avail;
        if (to_read > bytes_left) {
            to_read = bytes_left;
        }

        size_t n = fread(end, 1, to_read, stream);
        if (n == 0) {
            bytes_left = 0;
            return avail != 0;
        }

        end += n;
        bytes_left -= static_cast<unsigned int>(n);
        return true;
    }

    inline bool readByte(unsigned char* out)
    {
        if (pos == end) {
            if (!refill() || pos == end) {
                return false;
            }
        }
        *out = *pos++;
        return true;
    }

    inline bool readTwoBytes(unsigned char* out0, unsigned char* out1)
    {
        if (static_cast<size_t>(end - pos) < 2) {
            if (!refill() || static_cast<size_t>(end - pos) < 2) {
                return false;
            }
        }
        *out0 = *pos++;
        *out1 = *pos++;
        return true;
    }
};

} // namespace

// 0x4CA260
int lzss_decode_to_buf(FILE* in, unsigned char* dest, unsigned int length, size_t dest_capacity)
{
    if (in == NULL || dest == NULL || length == 0 || dest_capacity == 0) {
        return 0;
    }

    unsigned char ring_buffer[kLzssDictSize];
    memset(ring_buffer, ' ', kLzssDictInitPos);
    unsigned int ring_idx = kLzssDictInitPos;

    LzssReader reader(in, length);
    unsigned char* curr = dest;
    unsigned char* dest_end = (dest_capacity == SIZE_MAX) ? NULL : (dest + dest_capacity);

    unsigned char flags;
    while (reader.readByte(&flags)) {
        for (int bit = 0; bit < 8; bit++) {
            if ((flags & (1u << bit)) != 0) {
                unsigned char literal;
                if (!reader.readByte(&literal)) {
                    return static_cast<int>(curr - dest);
                }
                if (dest_end != NULL && curr >= dest_end) {
                    return static_cast<int>(curr - dest);
                }
                *curr++ = literal;
                ring_buffer[ring_idx] = literal;
                ring_idx = (ring_idx + 1) & kLzssDictMask;
            } else {
                unsigned char low;
                unsigned char high;
                if (!reader.readTwoBytes(&low, &high)) {
                    return static_cast<int>(curr - dest);
                }

                unsigned int dict_offset = static_cast<unsigned int>(low)
                    | (static_cast<unsigned int>(high & 0xF0) << 4);
                unsigned int chunk_length = static_cast<unsigned int>(high & 0x0F) + 3;

                if (dest_end != NULL) {
                    size_t space = static_cast<size_t>(dest_end - curr);
                    if (chunk_length > space) {
                        chunk_length = static_cast<unsigned int>(space);
                    }
                }

                for (unsigned int i = 0; i < chunk_length; i++) {
                    unsigned char b = ring_buffer[(dict_offset + i) & kLzssDictMask];
                    *curr++ = b;
                    ring_buffer[ring_idx] = b;
                    ring_idx = (ring_idx + 1) & kLzssDictMask;
                }

                if (dest_end != NULL && curr >= dest_end) {
                    return static_cast<int>(curr - dest);
                }
            }
        }
    }

    return static_cast<int>(curr - dest);
}

// 0x4CB570
void lzss_decode_to_file(FILE* in, FILE* out, unsigned int length)
{
    if (in == NULL || out == NULL || length == 0) {
        return;
    }

    unsigned char ring_buffer[kLzssDictSize];
    memset(ring_buffer, ' ', kLzssDictInitPos);
    unsigned int ring_idx = kLzssDictInitPos;

    unsigned char write_buffer[kLzssWriteBufferSize];
    size_t write_pos = 0;

    auto flush = [&]() -> bool {
        if (write_pos == 0) {
            return true;
        }
        size_t written = fwrite(write_buffer, 1, write_pos, out);
        bool ok = (written == write_pos);
        write_pos = 0;
        return ok;
    };

    LzssReader reader(in, length);
    unsigned char flags;
    while (reader.readByte(&flags)) {
        for (int bit = 0; bit < 8; bit++) {
            if ((flags & (1u << bit)) != 0) {
                unsigned char literal;
                if (!reader.readByte(&literal)) {
                    flush();
                    return;
                }
                if (write_pos == kLzssWriteBufferSize && !flush()) {
                    return;
                }
                write_buffer[write_pos++] = literal;
                ring_buffer[ring_idx] = literal;
                ring_idx = (ring_idx + 1) & kLzssDictMask;
            } else {
                unsigned char low;
                unsigned char high;
                if (!reader.readTwoBytes(&low, &high)) {
                    flush();
                    return;
                }

                unsigned int dict_offset = static_cast<unsigned int>(low)
                    | (static_cast<unsigned int>(high & 0xF0) << 4);
                unsigned int chunk_length = static_cast<unsigned int>(high & 0x0F) + 3;

                if (write_pos + chunk_length > kLzssWriteBufferSize && !flush()) {
                    return;
                }

                for (unsigned int i = 0; i < chunk_length; i++) {
                    unsigned char b = ring_buffer[(dict_offset + i) & kLzssDictMask];
                    write_buffer[write_pos++] = b;
                    ring_buffer[ring_idx] = b;
                    ring_idx = (ring_idx + 1) & kLzssDictMask;
                }
            }
        }
    }

    flush();
}

} // namespace fallout
