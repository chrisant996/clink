// Copyright (c) 2021 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "str.h"
#include "str_iter.h"
#include "str_transform.h"

#include <assert.h>

//------------------------------------------------------------------------------
#if defined(__MINGW32__) || defined(__MINGW64__)
inline int32 __ascii_towlower(int32 c)
{
    if (c >= 0 && c <= 127)
        return tolower(c);
    return c;
}

inline int32 __ascii_towupper(int32 c)
{
    if (c >= 0 && c <= 127)
        return toupper(c);
    return c;
}
#endif

//------------------------------------------------------------------------------
static void transform_to_utf8(const wstr_base& win, str_base& out, transform_mode mode)
{
    wstr<> wout;
    str_transform(win.c_str(), win.length(), wout, mode);
    out = wout.c_str();
}

//------------------------------------------------------------------------------
void str_transform(const char* in, str_base& out, transform_mode mode)
{
    wstr<> win;
    to_utf16(win, in);
    transform_to_utf8(win, out, mode);
}

//------------------------------------------------------------------------------
void str_transform(const char* in, size_t len, str_base& out, transform_mode mode)
{
    wstr<> win;
    to_utf16(win, in, len);
    transform_to_utf8(win, out, mode);
}

//------------------------------------------------------------------------------
void str_transform(const wchar_t* in, wstr_base& out, transform_mode mode)
{
    str_transform(in, wcslen(in), out, mode);
}

//------------------------------------------------------------------------------
void str_transform(const wchar_t* in, size_t len, wstr_base& out, transform_mode mode)
{
    DWORD mapflags;

    switch (mode)
    {
    case transform_mode::lower:     mapflags = LCMAP_LOWERCASE; break;
    case transform_mode::upper:     mapflags = LCMAP_UPPERCASE; break;
    case transform_mode::title:     mapflags = LCMAP_TITLECASE; break;
    default:                        assert(false); return;
    }

    out.reserve(len + max<size_t>(len / 10, 10));
    int32 cch = LCMapStringW(LOCALE_USER_DEFAULT, mapflags, in, int32(len), out.data(), int32(out.size()));
    if (!cch)
    {
        cch = LCMapStringW(LOCALE_USER_DEFAULT, mapflags, in, int32(len), nullptr, 0);
        out.reserve(cch + 1);
        cch = LCMapStringW(LOCALE_USER_DEFAULT, mapflags, in, int32(len), out.data(), int32(out.size()));
        if (!cch)
        {
            out.clear();
            bool title_char = true;
            for (size_t i = 0; i < len; ++i)
            {
                WCHAR c = in[i];

                switch (mode)
                {
                case transform_mode::lower:
                    out.data()[i] = __ascii_towlower(c);
                    break;
                case transform_mode::upper:
                    out.data()[i] = __ascii_towupper(c);
                    break;
                case transform_mode::title:
                    out.data()[i] = title_char ? __ascii_towupper(c) : __ascii_towlower(c);
                    break;
                }

                title_char = !!iswspace(c);
            }

            cch = int32(len);
        }
    }

    out.data()[cch] = '\0';
}
