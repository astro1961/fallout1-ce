#ifndef FALLOUT_PLIB_DB_LZSS_H_
#define FALLOUT_PLIB_DB_LZSS_H_

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

namespace fallout {

int lzss_decode_to_buf(FILE* in, unsigned char* dest, unsigned int length, size_t dest_capacity = SIZE_MAX);
void lzss_decode_to_file(FILE* in, FILE* out, unsigned int length);

} // namespace fallout

#endif /* FALLOUT_PLIB_DB_LZSS_H_ */
