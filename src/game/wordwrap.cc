#include "game/wordwrap.h"

#include <ctype.h>
#include <stddef.h>
#include <string.h>

#include "plib/gnw/text.h"

namespace fallout {

// 0x4A91C0
int word_wrap(const char* string, int width, short* breakpoints, short* breakpointsLengthPtr)
{
    breakpoints[0] = 0;
    *breakpointsLengthPtr = 1;

    for (int index = 1; index < WORD_WRAP_MAX_COUNT; index++) {
        breakpoints[index] = -1;
    }

    if (text_max() > width) {
        return -1;
    }

    if (text_width(string) < width) {
        breakpoints[*breakpointsLengthPtr] = (short)strlen(string);
        *breakpointsLengthPtr += 1;
        return 0;
    }

    int gap = text_spacing();

    int accum = 0;
    const char* prevSpaceOrHyphen = NULL;
    const char* pch = string;
    while (*pch != '\0') {
        unsigned char uch = static_cast<unsigned char>(*pch);
        accum += gap + text_char_width(static_cast<char>(uch));
        if (accum <= width) {
            // Use explicit ASCII whitespace so CP866 0xA0 (Cyrillic 'а') is never treated as space.
            if (uch == ' ' || uch == '\t' || uch == '\r' || uch == '\n' || uch == '-') {
                prevSpaceOrHyphen = pch;
            }
        } else {
            if (*breakpointsLengthPtr == WORD_WRAP_MAX_COUNT) {
                return -1;
            }

            if (prevSpaceOrHyphen != NULL) {
                // Word wrap.
                breakpoints[*breakpointsLengthPtr] = static_cast<short>(prevSpaceOrHyphen - string + 1);
                *breakpointsLengthPtr += 1;

                pch = prevSpaceOrHyphen;
            } else {
                // Character wrap: ensure forward progress of at least 1 character.
                short lineStart = breakpoints[*breakpointsLengthPtr - 1];
                if (pch - string <= lineStart) {
                    breakpoints[*breakpointsLengthPtr] = static_cast<short>(pch - string + 1);
                    *breakpointsLengthPtr += 1;
                } else {
                    breakpoints[*breakpointsLengthPtr] = static_cast<short>(pch - string);
                    *breakpointsLengthPtr += 1;
                    pch--;
                }
            }

            prevSpaceOrHyphen = NULL;
            accum = 0;
        }
        pch++;
    }

    if (*breakpointsLengthPtr == WORD_WRAP_MAX_COUNT) {
        return -1;
    }

    breakpoints[*breakpointsLengthPtr] = static_cast<short>(pch - string);
    *breakpointsLengthPtr += 1;

    return 0;
}

} // namespace fallout
