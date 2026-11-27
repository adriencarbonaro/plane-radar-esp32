#pragma once

#include <cstddef>
#include <cstring>

namespace services::text
{

/**
 * Converts UTF-8 to ASCII: the embedded font has no accented glyphs
 * ("Zurich" for "Z\u00fcrich"). Other characters are dropped.
 */
inline void toAscii(const char* in, char* out, size_t out_len)
{
    // Letters U+00C0..U+00FF ('?' = dropped)
    static const char kLatin1[] =
        "AAAAAAACEEEEIIIIDNOOOOO?OUUUUY?saaaaaaaceeeeiiiidnooooo?ouuuuy?y";
    // Letters U+0100..U+017F
    static const char kLatinA[] =
        "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIiIiJjKkkLlLlLlLlL"
        "lNnNnNnnNnOoOoOoOoRrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";
    if (out_len == 0)
    {
        return;
    }
    size_t n = 0;
    const unsigned char* p = reinterpret_cast<const unsigned char*>(in);
    while (*p != 0 && n + 1 < out_len)
    {
        const unsigned char c = *p++;
        if (c < 0x80)
        {
            if (c >= 0x20)
            {
                out[n++] = static_cast<char>(c);
            }
            continue;
        }
        if (c >= 0xC3 && c <= 0xC5 && (*p & 0xC0) == 0x80)
        {
            const unsigned cp = ((c & 0x1F) << 6) | (*p & 0x3F);
            const char r =
                cp < 0x100 ? kLatin1[cp - 0xC0] : kLatinA[cp - 0x100];
            if (r != '?')
            {
                out[n++] = r;
            }
        }
        while ((*p & 0xC0) == 0x80)
        {
            ++p;
        }
    }
    out[n] = '\0';
}

}  // namespace services::text
