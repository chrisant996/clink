// Copyright (c) 2015 Martin Ridgers
// License: http://opensource.org/licenses/MIT

#pragma once

#include <core/object.h>
#include <core/str_iter.h>

#include <vector>

//------------------------------------------------------------------------------
#ifdef USE_32BIT_WORD_LENGTHS
typedef uint32 word_length_t;
#else
typedef uint16 word_length_t;
#endif

//------------------------------------------------------------------------------
struct word
{
    word() : is_merged_away(false) {} // Everything else is intentionally uninitialized.
    word(uint32 _offset, uint32 _length, bool _command_word, bool _is_cmd_command, bool _is_alias, bool _is_redir_arg, bool _quoted, uint8 _delim);
    word_length_t       offset;
    word_length_t       length;
    bool                command_word : 1;
    bool                is_cmd_command : 1;
    bool                is_alias : 1;
    bool                is_redir_arg : 1;
    bool                is_merged_away : 1;
    bool                quoted;
    uint8               delim;
};

//------------------------------------------------------------------------------
typedef std::vector<word> words;

//------------------------------------------------------------------------------
class line_state
#ifdef USE_DEBUG_OBJECT
: public object
#endif
{
public:
                        line_state(const char* line, size_t length, uint32 cursor, uint32 words_limit, uint32 command_offset, uint32 range_offset, uint32 range_length, const words& words);
    const char*         get_line() const;
    size_t              get_length() const;
    uint32              get_cursor() const;
    uint32              get_words_limit() const;
    uint32              get_command_offset() const;
    uint32              get_command_word_index() const;
    uint32              get_end_word_offset() const;
    uint32              get_range_offset() const;
    uint32              get_range_length() const;
    const words&        get_words() const;
    uint32              get_word_count() const;
    bool                get_word(uint32 index, str_base& out) const;    // MAY STRIP quotes, except during getworkbreakinfo().
    str_iter            get_word(uint32 index) const;                   // Never strips quotes.
    bool                get_end_word(str_base& out) const;              // MAY STRIP quotes, except during getworkbreakinfo().
    str_iter            get_end_word() const;                           // Never strips quotes.

    bool                overwrite_from(const line_state* other);

    static void         set_can_strip_quotes(bool can);

private:
    const words&        m_words;
    const char*         m_line;
    size_t              m_length;
    uint32              m_cursor;
    uint32              m_words_limit;
    uint32              m_command_offset;
    uint32              m_range_offset;
    uint32              m_range_length;
};

//------------------------------------------------------------------------------
class line_states : public std::vector<line_state>
{
public:
                        line_states() = default;
};
