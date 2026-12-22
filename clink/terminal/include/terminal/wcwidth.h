// Copyright (c) 2023 Christopher Antos
// License: http://opensource.org/licenses/MIT

#pragma once

#include <core/str_iter.h>

//------------------------------------------------------------------------------
typedef int32 wcwidth_t (char32_t);
extern "C" wcwidth_t *wcwidth;
extern bool g_color_emoji;
extern void detect_ucs2_limitation(bool force=false);
extern "C" void reset_wcwidths();
extern "C" int32 test_ambiguous_width_char(char32_t ucs);
extern "C" int32 is_CJK_codepage(UINT cp);
extern "C" void reset_measured_wcwidths();
bool is_measuring_wcwidths();
bool get_measured_wcwidth(char32_t ucs, int32& width);
void get_east_asian_ambiguous_diagnostics(str_base& measure, str_base& width);
bool is_variant_selector(char32_t ucs);
bool is_possible_unqualified_half_width(char32_t ucs);
bool is_emoji(char32_t ucs);
bool is_only_ucs2();

//------------------------------------------------------------------------------
class combining_mark_width_scope
{
public:
    enum combining_mark_width_mode { mode_normal, mode_emoji };
    combining_mark_width_scope(combining_mark_width_mode mode);
    ~combining_mark_width_scope();
private:
    const int32 m_old_combining_mark_width;
    const int32 m_old_fe0f_width;
};

//------------------------------------------------------------------------------
extern "C" uint32 clink_wcswidth(const char* s, size_t len);
extern "C" uint32 clink_wcswidth_expandctrl(const char* s, size_t len);
uint32 cell_count(const char*, size_t len, size_t* end_offset=nullptr);

//------------------------------------------------------------------------------
class wcwidth_iter
{
public:
    explicit        wcwidth_iter(const char* s);
    explicit        wcwidth_iter(const str_impl<char>& s);
    explicit        wcwidth_iter(const char* s, size_t len);
    explicit        wcwidth_iter(const str_impl<char>& s, size_t len);
                    wcwidth_iter(const wcwidth_iter& i);
    char32_t        next();
    void            unnext();
    const char*     character_pointer() const { return m_chr_ptr; }
    uint32          character_length() const { return uint32(m_chr_end - m_chr_ptr); }
    int32           character_wcwidth_signed() const { return m_chr_wcwidth; }
    uint32          character_wcwidth_zeroctrl() const { return (m_chr_wcwidth < 0) ? 0 : m_chr_wcwidth; }
    uint32          character_wcwidth_onectrl() const { return (m_chr_wcwidth < 0) ? 1 : m_chr_wcwidth; }
    uint32          character_wcwidth_twoctrl() const { return (m_chr_wcwidth < 0) ? 2 : m_chr_wcwidth; }
    bool            character_is_emoji() const { return m_emoji; }
    const char*     get_pointer() const;
    void            reset_pointer(const char* s);
    bool            more() const;
    size_t          length() const;

private:
    void            consume_emoji_sequence();

private:
    str_iter        m_iter;
    char32_t        m_next;
    const char*     m_chr_ptr;
    const char*     m_chr_end;
    int32           m_chr_wcwidth = 0;
    bool            m_emoji = false;
};
