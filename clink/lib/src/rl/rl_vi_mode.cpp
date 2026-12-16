// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"

#include <core/base.h>
#include <core/str.h>
#include <terminal/terminal_helpers.h>
#include "rl_vi_mode.h"
#include "rl_commands.h"
#include "rl_integration.h"
#include "char_reader_impl.h"

extern "C" {
#include <readline/readline.h>
#include <readline/rlconf.h>
#include <readline/rldefs.h>
#include <readline/rlprivate.h>
extern void clear_suggestion_list_index(void);
}

#include <tib.h>
#include <tib_grapheme.h>
#include <tib_killring.h>

#include <functional>
#include <string>
#include <assert.h>
#include <wctype.h>

//------------------------------------------------------------------------------
// Provided by rl_module.cpp.
void select_editing_key_table(bool force=false);
void refresh_prompt_mode_string();
// Provided by rl_commands.cpp.
int32 vi_do_yank_arg(tib::editor_context& ctx, int32 count, const std::function<void()>& before_insert);
int32 vi_noninc_search(tib::editor_context& ctx, bool reverse, const char* prompt);
int32 vi_noninc_search_again(tib::editor_context& ctx, bool reverse);



//------------------------------------------------------------------------------
using textpos_t = tib::textpos_t;
using redo_func = std::function<void(tib::editor_context& ctx, int32 count)>;

//------------------------------------------------------------------------------
struct vi_redo_record
{
    redo_func       func;
    int32           count = 1;
};

//------------------------------------------------------------------------------
struct vi_insert_session
{
    bool            active = false;
    int32           key = 0;                // Key that started the session.
    textpos_t       start = 0;              // Caret where the session started.
    std::string     start_text;             // Text when the session started.
    tib::undo_id    before_id = 0;          // Id of the current undo entry before the session (and before any change it belongs to).
};

//------------------------------------------------------------------------------
struct vi_operator_state
{
    bool            active = false;
    char            op = 0;                 // 'd', 'c', or 'y'.
    int32           key = 0;                // Invoking key.
    int32           op_count = 1;
    bool            has_op_count = false;
    int32           motion_count = 0;
    bool            has_motion_count = false;
    std::string     line_seq;               // Key sequence that repeats the operator (e.g. dd).

    int32           count() const { return op_count * (has_motion_count ? motion_count : 1); }
    bool            has_count() const { return has_op_count || has_motion_count; }
};

//------------------------------------------------------------------------------
struct motion_spec
{
    int32           key = 0;                // The motion key, as in Readline's vi_motion string.
    std::string     ch;                     // Character for f/F/t/T/` motions.
};

//------------------------------------------------------------------------------
struct vi_state
{
    vi_keymap       keymap = vi_keymap::insert;
    textpos_t       marks[26];
    bool            cmd_once = false;       // Whether command mode has been entered on this line.
    bool            redoing = false;

    // Character search.
    int32           cs_dir = 0;
    int32           cs_orig_dir = 0;
    std::string     cs_char;

    // Last replacement character for 'r'.
    std::string     last_replacement;

    // Replace mode.
    std::vector<std::string> overstruck;    // Original text replaced by each overstrike ("" means appended).
    std::string     replace_typed;          // Text typed in replace mode.

    vi_insert_session insert;
    vi_operator_state op;
};

//------------------------------------------------------------------------------
static vi_state s_vi;
static vi_redo_record s_redo;
static std::string s_insert_buffer;         // Text inserted by the last insert session.
static std::string s_replace_buffer;        // Text typed by the last replace session.

//------------------------------------------------------------------------------
static void start_insert(tib::editor_context& ctx, int32 key, tib::undo_id before_id=0);
static void begin_operator(tib::editor_context& ctx, char op, int32 key, const tib::resolved_binding* resolved);
static void redo_insert(tib::editor_context& ctx, int32 key, int32 count);



//------------------------------------------------------------------------------
// Text helpers.

//------------------------------------------------------------------------------
static inline bool is_blank(char c)
{
    return c == ' ' || c == '\t';
}

//------------------------------------------------------------------------------
static char32_t codepoint_at(const char* s, textpos_t end, textpos_t pos)
{
    if (pos >= end)
        return 0;

    const uint8 c = uint8(s[pos]);
    if (c < 0x80)
        return c;

    int32 more;
    char32_t cp;
    if (c >= 0xf0)      { cp = c & 0x07; more = 3; }
    else if (c >= 0xe0) { cp = c & 0x0f; more = 2; }
    else if (c >= 0xc0) { cp = c & 0x1f; more = 1; }
    else                return c;

    for (++pos; more && pos < end; --more, ++pos)
    {
        const uint8 cc = uint8(s[pos]);
        if ((cc & 0xc0) != 0x80)
            break;
        cp = (cp << 6) | (cc & 0x3f);
    }
    return cp;
}

//------------------------------------------------------------------------------
static bool isident(const char* s, textpos_t end, textpos_t pos)
{
    const char32_t cp = codepoint_at(s, end, pos);
    if (cp == '_')
        return true;
    if (cp > 0xffff)
        return true;
    return !!iswalnum(wint_t(cp));
}

//------------------------------------------------------------------------------
static inline textpos_t next_pos(const char* s, textpos_t end, textpos_t pos)
{
    if (pos >= end)
        return pos;
    return textpos_t(tib::forward_one_grapheme(s, end, pos));
}

//------------------------------------------------------------------------------
static inline textpos_t prev_pos(const char* s, textpos_t end, textpos_t pos)
{
    if (pos <= 0)
        return 0;
    return textpos_t(tib::backward_one_grapheme(s, end, pos));
}

//------------------------------------------------------------------------------
// Mirrors _rl_vi_advance_point:  advances and returns the old position.
static inline textpos_t advance(const char* s, textpos_t end, textpos_t& pos)
{
    const textpos_t old = pos;
    if (pos < end)
        pos = next_pos(s, end, pos);
    return old;
}

//------------------------------------------------------------------------------
// Mirrors _rl_vi_backup_point:  backs up and returns the old position.
static inline textpos_t backup(const char* s, textpos_t end, textpos_t& pos)
{
    const textpos_t old = pos;
    if (pos > 0)
        pos = prev_pos(s, end, pos);
    return old;
}

//------------------------------------------------------------------------------
static inline char at(const char* s, textpos_t end, textpos_t pos)
{
    return (pos >= 0 && pos < end) ? s[pos] : '\0';
}

//------------------------------------------------------------------------------
static inline bool is_upper_key(int32 key)
{
    return key >= 'A' && key <= 'Z';
}

//------------------------------------------------------------------------------
static inline int32 to_upper_key(int32 key)
{
    return (key >= 'a' && key <= 'z') ? key - 'a' + 'A' : key;
}

//------------------------------------------------------------------------------
static textpos_t forward_chars(const char* s, textpos_t end, textpos_t pos, int32 count)
{
    while (count-- > 0 && pos < end)
        pos = next_pos(s, end, pos);
    return pos;
}

//------------------------------------------------------------------------------
static textpos_t backward_chars(const char* s, textpos_t end, textpos_t pos, int32 count)
{
    while (count-- > 0 && pos > 0)
        pos = prev_pos(s, end, pos);
    return pos;
}

//------------------------------------------------------------------------------
// Start of the last character, i.e. the furthest the caret may go in command
// mode.
static textpos_t last_char_pos(const char* s, textpos_t end)
{
    return end > 0 ? prev_pos(s, end, end) : 0;
}



//------------------------------------------------------------------------------
// Motions.  These operate on a text and end position, and return the new
// position.  In operator-pending mode, the text has a blank appended (as in
// Readline), so motions can reach the real end of the line.

//------------------------------------------------------------------------------
static textpos_t motion_fWord(const char* s, textpos_t end, textpos_t pos, int32 count)
{
    while (count-- > 0 && pos < end - 1)
    {
        while (!is_blank(at(s, end, pos)) && pos < end)
            advance(s, end, pos);
        while (is_blank(at(s, end, pos)) && pos < end)
            advance(s, end, pos);
    }
    return pos;
}

//------------------------------------------------------------------------------
static textpos_t motion_bWord(const char* s, textpos_t end, textpos_t pos, int32 count)
{
    while (count-- > 0 && pos > 0)
    {
        if (!is_blank(at(s, end, pos)) && is_blank(at(s, end, pos - 1)))
            pos--;

        while (pos > 0 && is_blank(at(s, end, pos)))
            backup(s, end, pos);

        if (pos > 0)
        {
            do
                backup(s, end, pos);
            while (pos > 0 && !is_blank(at(s, end, pos)));
            if (pos > 0)
                pos++;
        }
    }
    return pos;
}

//------------------------------------------------------------------------------
static textpos_t motion_eWord(const char* s, textpos_t end, textpos_t pos, int32 count)
{
    while (count-- > 0 && pos < end - 1)
    {
        if (!is_blank(at(s, end, pos)))
            advance(s, end, pos);

        while (pos < end && is_blank(at(s, end, pos)))
            advance(s, end, pos);

        if (pos && pos < end)
        {
            textpos_t opoint = pos;
            while (pos < end && is_blank(at(s, end, pos)))
                opoint = advance(s, end, pos);
            while (pos < end && !is_blank(at(s, end, pos)))
                opoint = advance(s, end, pos);
            pos = opoint;
        }
    }
    return pos;
}

//------------------------------------------------------------------------------
static textpos_t motion_fword(const char* s, textpos_t end, textpos_t pos, int32 count)
{
    while (count-- > 0 && pos < end - 1)
    {
        if (isident(s, end, pos))
        {
            while (isident(s, end, pos) && pos < end)
                advance(s, end, pos);
        }
        else
        {
            while (!isident(s, end, pos) && !is_blank(at(s, end, pos)) && pos < end)
                advance(s, end, pos);
        }

        while (is_blank(at(s, end, pos)) && pos < end)
            advance(s, end, pos);
    }
    return pos;
}

//------------------------------------------------------------------------------
static textpos_t motion_bword(const char* s, textpos_t end, textpos_t pos, int32 count)
{
    while (count-- > 0 && pos > 0)
    {
        if (!is_blank(at(s, end, pos)) && is_blank(at(s, end, pos - 1)))
        {
            if (--pos == 0)
                break;
        }

        const bool cur_is_ident = isident(s, end, pos);
        textpos_t opoint = backup(s, end, pos);
        const bool prev_is_ident = isident(s, end, pos);
        if (cur_is_ident == prev_is_ident)
            pos = opoint;

        while (pos > 0 && is_blank(at(s, end, pos)))
            backup(s, end, pos);

        if (pos > 0)
        {
            opoint = pos;
            if (isident(s, end, pos))
            {
                do
                    opoint = backup(s, end, pos);
                while (pos > 0 && isident(s, end, pos));
            }
            else
            {
                do
                    opoint = backup(s, end, pos);
                while (pos > 0 && !isident(s, end, pos) && !is_blank(at(s, end, pos)));
            }

            if (pos > 0)
                pos = opoint;
        }
    }
    return pos;
}

//------------------------------------------------------------------------------
static textpos_t motion_eword(const char* s, textpos_t end, textpos_t pos, int32 count)
{
    while (count-- > 0 && pos < end - 1)
    {
        if (!is_blank(at(s, end, pos)))
            advance(s, end, pos);

        while (pos < end && is_blank(at(s, end, pos)))
            advance(s, end, pos);

        textpos_t opoint = pos;
        if (pos < end)
        {
            if (isident(s, end, pos))
            {
                do
                    opoint = advance(s, end, pos);
                while (pos < end && isident(s, end, pos));
            }
            else
            {
                do
                    opoint = advance(s, end, pos);
                while (pos < end && !isident(s, end, pos) && !is_blank(at(s, end, pos)));
            }
        }
        pos = opoint;
    }
    return pos;
}

//------------------------------------------------------------------------------
static textpos_t motion_first_print(const char* s, textpos_t end)
{
    textpos_t pos = 0;
    while (pos < end && is_blank(s[pos]))
        pos++;
    return pos;
}

//------------------------------------------------------------------------------
static int32 bracktype(char c)
{
    switch (c)
    {
    case '(':   return 1;
    case ')':   return -1;
    case '[':   return 2;
    case ']':   return -2;
    case '{':   return 3;
    case '}':   return -3;
    default:    return 0;
    }
}

//------------------------------------------------------------------------------
static bool motion_match(const char* s, textpos_t end, textpos_t& point)
{
    textpos_t pos = point;
    int32 brack = bracktype(at(s, end, pos));
    if (!brack)
    {
        while (!(brack = bracktype(at(s, end, pos))))
        {
            const textpos_t pre = pos;
            pos = next_pos(s, end, pos);
            if (pre == pos)
                break;
        }
        if (brack <= 0)
            return false;
    }

    int32 count = 1;
    if (brack < 0)
    {
        while (count)
        {
            if (pos <= 0)
                return false;
            pos = prev_pos(s, end, pos);
            const int32 b = bracktype(at(s, end, pos));
            if (b == -brack)
                count--;
            else if (b == brack)
                count++;
        }
    }
    else
    {
        while (count)
        {
            pos = next_pos(s, end, pos);
            if (pos >= end)
                return false;
            const int32 b = bracktype(at(s, end, pos));
            if (b == -brack)
                count--;
            else if (b == brack)
                count++;
        }
    }

    point = pos;
    return true;
}

//------------------------------------------------------------------------------
// Mirrors _rl_char_search_internal.  Returns false (after possibly moving) if
// the search ran out of text.
static bool motion_char_search(const char* s, textpos_t end, textpos_t& point, int32 count, int32 dir, const std::string& target)
{
    if (!dir || target.empty())
        return false;

    textpos_t pos = point;
    while (count)
    {
        if ((dir < 0 && pos <= 0) || (dir > 0 && pos >= end))
            return false;

        pos = (dir > 0) ? next_pos(s, end, pos) : prev_pos(s, end, pos);
        while (true)
        {
            if (pos + textpos_t(target.length()) <= end &&
                memcmp(s + pos, target.c_str(), target.length()) == 0)
            {
                count--;
                if (dir < 0)
                    point = (dir == BTO) ? next_pos(s, end, pos) : pos;
                else
                    point = (dir == FTO) ? prev_pos(s, end, pos) : pos;
                break;
            }

            const textpos_t prepos = pos;
            pos = (dir > 0) ? next_pos(s, end, pos) : prev_pos(s, end, pos);
            if (pos == prepos)
                break;
        }
    }
    return true;
}

//------------------------------------------------------------------------------
static textpos_t motion_column(const char* s, textpos_t end, int32 count)
{
    if (count > end)
        return end;
    return min<textpos_t>(forward_chars(s, end, 0, count - 1), last_char_pos(s, end));
}

//------------------------------------------------------------------------------
static bool set_char_search_dir(int32 key)
{
    switch (key)
    {
    case ';':
    case ',':
        if (!s_vi.cs_orig_dir || s_vi.cs_char.empty())
            return false;
        s_vi.cs_dir = (key == ';') ? s_vi.cs_orig_dir : -s_vi.cs_orig_dir;
        return true;
    case 't':   s_vi.cs_orig_dir = s_vi.cs_dir = FTO; return true;
    case 'T':   s_vi.cs_orig_dir = s_vi.cs_dir = BTO; return true;
    case 'f':   s_vi.cs_orig_dir = s_vi.cs_dir = FFIND; return true;
    case 'F':   s_vi.cs_orig_dir = s_vi.cs_dir = BFIND; return true;
    default:    return false;
    }
}

//------------------------------------------------------------------------------
static bool is_char_search_key(int32 key)
{
    return key == 'f' || key == 'F' || key == 't' || key == 'T' || key == ';' || key == ',';
}

//------------------------------------------------------------------------------
static bool needs_motion_char(int32 key)
{
    return key == 'f' || key == 'F' || key == 't' || key == 'T' || key == '`';
}

//------------------------------------------------------------------------------
// Computes the target of a motion for an operator.  Returns false if the
// motion failed.
static bool compute_motion(tib::editor_context& ctx, const char* s, textpos_t end, textpos_t& pos,
                           const motion_spec& m, int32 count, bool has_count)
{
    switch (m.key)
    {
    case ' ':
    case 'l':
        pos = min(forward_chars(s, end, pos, count), end - 1);
        return true;
    case 'h':
        pos = backward_chars(s, end, pos, count);
        return true;
    case '$':
        pos = end;
        return true;
    case '0':
        pos = 0;
        return true;
    case '^':
        pos = motion_first_print(s, end);
        return true;
    case '|':
        pos = motion_column(s, end, count);
        return true;
    case '%':
        return motion_match(s, end, pos);
    case 'w':
    case 'W':
        if (count < 0 || pos >= end - 1)
            return false;
        pos = (m.key == 'W') ? motion_fWord(s, end, pos, count) : motion_fword(s, end, pos, count);
        return true;
    case 'b':
    case 'B':
        if (count < 0 || pos == 0)
            return false;
        pos = (m.key == 'B') ? motion_bWord(s, end, pos, count) : motion_bword(s, end, pos, count);
        return true;
    case 'e':
    case 'E':
        if (count < 0)
            return false;
        pos = (m.key == 'E') ? motion_eWord(s, end, pos, count) : motion_eword(s, end, pos, count);
        return true;
    case 'f':
    case 'F':
    case 't':
    case 'T':
    case ';':
    case ',':
        if (!set_char_search_dir(m.key))
            return false;
        if (needs_motion_char(m.key))
            s_vi.cs_char = m.ch;
        return motion_char_search(s, end, pos, count, s_vi.cs_dir, s_vi.cs_char);
    case '`':
        {
            if (m.ch == "`")
            {
                pos = ctx.get_mark();
                return pos >= 0;
            }
            if (m.ch.length() != 1 || m.ch[0] < 'a' || m.ch[0] > 'z')
                return false;
            const textpos_t mark = s_vi.marks[m.ch[0] - 'a'];
            if (mark < 0)
                return false;
            pos = mark;
            return true;
        }
    default:
        assert(false);
        return false;
    }
}



//------------------------------------------------------------------------------
// Editing helpers.

//------------------------------------------------------------------------------
static void kill_range(tib::editor_context& ctx, textpos_t begin, textpos_t end, bool add_to_kill_ring=true)
{
    if (begin > end)
        std::swap(begin, end);
    if (begin == end)
    {
        ctx.set_caret(begin);
        return;
    }

    if (add_to_kill_ring)
        tib::add_to_kill_ring(-1, ctx.get_text().c_str() + begin, end - begin);

    ctx.begin_undo_group();
    ctx.remove_text(begin, end);
    ctx.set_caret(begin);
    ctx.end_undo_group();
}

//------------------------------------------------------------------------------
static void insert_repeated(tib::editor_context& ctx, const std::string& text, int32 count)
{
    if (text.empty())
        return;
    ctx.begin_undo_group();
    while (count-- > 0)
        ctx.insert_text(text.c_str(), text.length());
    ctx.end_undo_group();
}

//------------------------------------------------------------------------------
static void set_redo(int32 count, redo_func func)
{
    if (s_vi.redoing)
        return;
    s_redo.func = std::move(func);
    s_redo.count = count;
}

//------------------------------------------------------------------------------
static void backup_caret(tib::editor_context& ctx)
{
    const auto& text = ctx.get_text();
    const textpos_t caret = ctx.get_caret();
    if (caret > 0)
        ctx.set_caret(prev_pos(text.c_str(), textpos_t(text.length()), caret));
}

//------------------------------------------------------------------------------
static void clamp_caret_for_command_mode(tib::editor_context& ctx)
{
    const auto& text = ctx.get_text();
    const textpos_t len = textpos_t(text.length());
    const textpos_t caret = ctx.get_caret();
    if (caret > 0 && caret >= len)
        ctx.set_caret(last_char_pos(text.c_str(), len));
}

//------------------------------------------------------------------------------
static int32 get_count(tib::editor_context& ctx)
{
    return ctx.get_numeric_argument();
}



//------------------------------------------------------------------------------
// Keymap switching.

//------------------------------------------------------------------------------
static void set_keymap(vi_keymap keymap)
{
    s_vi.keymap = keymap;
    if (!is_vi_editing_mode())
        return;

    select_editing_key_table();
    refresh_prompt_mode_string();
}

//------------------------------------------------------------------------------
static void end_operator_mode();

//------------------------------------------------------------------------------
static void finish_insert(tib::editor_context& ctx)
{
    vi_insert_session& ins = s_vi.insert;
    if (!ins.active)
        return;
    ins.active = false;

    if (ins.before_id)
        ctx.merge_undo_since(ins.before_id);

    if (s_vi.keymap == vi_keymap::replace)
    {
        s_replace_buffer = s_vi.replace_typed;
    }
    else
    {
        // Find the inserted text by comparing with the text at the start.
        const std::string& before = ins.start_text;
        const auto& now = ctx.get_text();
        const size_t old_len = before.length();
        const size_t new_len = now.length();
        size_t prefix = 0;
        while (prefix < old_len && prefix < new_len && before[prefix] == now.c_str()[prefix])
            ++prefix;
        size_t suffix = 0;
        while (suffix < old_len - prefix && suffix < new_len - prefix &&
               before[old_len - 1 - suffix] == now.c_str()[new_len - 1 - suffix])
            ++suffix;

        if (prefix + suffix == old_len)
        {
            s_insert_buffer.assign(now.c_str() + prefix, new_len - prefix - suffix);
        }
        else
        {
            const textpos_t caret = ctx.get_caret();
            if (caret >= ins.start && size_t(caret) <= new_len)
                s_insert_buffer.assign(now.c_str() + ins.start, caret - ins.start);
            else
                s_insert_buffer.clear();
        }
    }

    s_vi.overstruck.clear();
    s_vi.replace_typed.clear();
}

//------------------------------------------------------------------------------
// Mirrors rl_vi_start_inserting:  starts an insert session and enters insert
// mode.  before_id is the id of the current undo entry before any change the
// insert belongs to (e.g. the delete of 'c').
static void start_insert(tib::editor_context& ctx, int32 key, tib::undo_id before_id)
{
    vi_insert_session& ins = s_vi.insert;
    ins.active = true;
    ins.key = key;
    ins.start = ctx.get_caret();
    ins.start_text.assign(ctx.get_text().c_str(), ctx.get_text().length());
    ins.before_id = before_id ? before_id : ctx.get_current_undo_id();
    s_vi.overstruck.clear();
    s_vi.replace_typed.clear();
    set_keymap(key == 'R' ? vi_keymap::replace : vi_keymap::insert);
}

//------------------------------------------------------------------------------
static void enter_command_mode(tib::editor_context& ctx)
{
    finish_insert(ctx);
    if (!s_vi.cmd_once)
    {
        // Posix:  the first switch to command mode on a line discards the
        // undo history.
        ctx.clear_undo();
        s_vi.cmd_once = true;
    }
    set_keymap(vi_keymap::command);
}



//------------------------------------------------------------------------------
// Operator-pending mode.

//------------------------------------------------------------------------------
class vi_operator_mode : public tib::contextual_mode
{
public:
    void on_end(tib::editor_context& ctx, bool canceled) override
    {
        s_vi.op.active = false;
    }
};

//------------------------------------------------------------------------------
static std::shared_ptr<vi_operator_mode> s_operator_mode;

//------------------------------------------------------------------------------
static void end_operator_mode()
{
    if (s_operator_mode && s_operator_mode->get_handle())
        g_tib->end_mode(s_operator_mode->get_handle(), false);
    s_vi.op.active = false;
}

//------------------------------------------------------------------------------
// Applies an operator to the range from the caret to the motion's target.
// Mirrors rl_domove_motion_callback, _rl_vi_domove_motion_cleanup, and the
// vi_*_dispatch functions.  Returns false if the motion failed.
static bool apply_operator(tib::editor_context& ctx, char op, int32 opkey, const motion_spec& m, int32 count, bool has_count)
{
    // Append a blank temporarily so motions work right at the end of the line.
    std::string ext(ctx.get_text().c_str(), ctx.get_text().length());
    const textpos_t len = textpos_t(ext.length());
    ext.push_back(' ');
    const char* s = ext.c_str();
    const textpos_t ext_end = len + 1;

    const textpos_t start = ctx.get_caret();
    textpos_t point = start;
    const bool ok = compute_motion(ctx, s, ext_end, point, m, count, has_count);

    // Remove the blank.
    point = max<textpos_t>(0, min(point, len));
    textpos_t mark = start;

    if (point == mark && !ok)
        return false;

    if (point != mark)
    {
        // w and W leave the cursor on the first character of the next word.
        // Unless at the end of the line, move back one onto the whitespace.
        if (to_upper_key(m.key) == 'W' && point < len && point > mark && !is_blank(s[point]))
            point = prev_pos(s, len, point);

        // cw and cW act like ce and cE.
        if (opkey == 'c' && point >= mark && to_upper_key(m.key) == 'W')
        {
            while (point > mark && is_blank(s[point]))
                point = prev_pos(s, len, point);

            if (point == mark)
                point = next_pos(s, len, point);
            else if (point >= 0 && point < len - 1 && !is_blank(s[point]))
                point = next_pos(s, len, point);
        }

        if (mark < point)
            std::swap(point, mark);
    }

    // These motions are exclusive; others include the character at the end
    // when moving forward.  % is inclusive in both directions, so it includes
    // both brackets.
    const char* exclusive;
    switch (op)
    {
    default:
    case 'd':   exclusive = " l|h^0bBFT`"; break;
    case 'c':   exclusive = " l|hwW^0bBFT`"; break;
    case 'y':   exclusive = " l|h^0bBFT`"; break;
    }
    if (!strchr(exclusive, char(m.key)) && (point >= start || m.key == '%') && mark < len)
        mark = next_pos(s, len, mark);

    switch (op)
    {
    case 'd':
        kill_range(ctx, point, mark);
        break;

    case 'y':
        if (point != mark)
            tib::add_to_kill_ring(-1, s + point, mark - point);
        ctx.set_caret(start);
        break;

    case 'c':
        {
            // The cursor never moves with c[wW].
            if (to_upper_key(m.key) == 'W' && point < start)
                point = start;

            if (s_vi.redoing)
            {
                ctx.begin_undo_group();
                if (point < mark)
                    ctx.remove_text(point, mark);
                ctx.set_caret(point);
                if (!s_insert_buffer.empty())
                    ctx.insert_text(s_insert_buffer.c_str(), s_insert_buffer.length());
                ctx.end_undo_group();
            }
            else
            {
                const tib::undo_id before_id = ctx.get_current_undo_id();
                kill_range(ctx, point, mark);
                start_insert(ctx, opkey, before_id);
            }
        }
        break;
    }

    return true;
}

//------------------------------------------------------------------------------
// Applies an operator to the whole line (dd, cc, yy).
static void apply_operator_line(tib::editor_context& ctx, char op, int32 opkey)
{
    const auto& text = ctx.get_text();
    const textpos_t len = textpos_t(text.length());
    switch (op)
    {
    case 'd':
        kill_range(ctx, 0, len);
        break;
    case 'y':
        {
            const textpos_t start = ctx.get_caret();
            if (len)
                tib::add_to_kill_ring(-1, text.c_str(), len);
            ctx.set_caret(start);
        }
        break;
    case 'c':
        if (s_vi.redoing)
        {
            ctx.begin_undo_group();
            if (len)
                ctx.remove_text(0, len);
            ctx.set_caret(0);
            if (!s_insert_buffer.empty())
                ctx.insert_text(s_insert_buffer.c_str(), s_insert_buffer.length());
            ctx.end_undo_group();
        }
        else
        {
            const tib::undo_id before_id = ctx.get_current_undo_id();
            kill_range(ctx, 0, len);
            start_insert(ctx, opkey, before_id);
        }
        break;
    }
}

//------------------------------------------------------------------------------
static void do_operator_motion(tib::editor_context& ctx, char op, int32 opkey, const motion_spec& m, int32 count, bool has_count)
{
    if (!apply_operator(ctx, op, opkey, m, count, has_count))
    {
        tib::ding();
        return;
    }

    set_redo(count, [op, opkey, m, has_count](tib::editor_context& ctx, int32 count) {
        apply_operator(ctx, op, opkey, m, count, has_count);
    });

    vi_on_dispatched(ctx, nullptr);
}

//------------------------------------------------------------------------------
// Called by the motion command overrides in operator-pending mode.
static int32_t operator_motion(tib::editor_context& ctx, int32 motion_key)
{
    const vi_operator_state op = s_vi.op;
    end_operator_mode();

    const int32 count = op.count();
    const bool has_count = op.has_count();

    if (needs_motion_char(motion_key))
    {
        const char opc = op.op;
        const int32 opkey = op.key;
        bool r = read_one_codepoint([&ctx, opc, opkey, motion_key, count, has_count](char_reader_result result) {
            if (!result.success)
                return;
            motion_spec m;
            m.key = motion_key;
            m.ch.assign(result.utf8.c_str(), result.utf8.length());
            do_operator_motion(ctx, opc, opkey, m, count, has_count);
        });
        if (!r)
            tib::ding();
        return 0;
    }

    motion_spec m;
    m.key = motion_key;
    do_operator_motion(ctx, op.op, op.key, m, count, has_count);
    return 0;
}

//------------------------------------------------------------------------------
static int32_t op_forward_char(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return operator_motion(ctx, (key == ' ') ? ' ' : 'l');
}

//------------------------------------------------------------------------------
static int32_t op_backward_char(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return operator_motion(ctx, 'h');
}

//------------------------------------------------------------------------------
static int32_t op_end_of_line(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return operator_motion(ctx, '$');
}

//------------------------------------------------------------------------------
static int32_t op_beginning_of_line(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return operator_motion(ctx, '0');
}

//------------------------------------------------------------------------------
static int32_t op_first_print(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return operator_motion(ctx, '^');
}

//------------------------------------------------------------------------------
static int32_t op_column(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return operator_motion(ctx, '|');
}

//------------------------------------------------------------------------------
static int32_t op_match(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return operator_motion(ctx, '%');
}

//------------------------------------------------------------------------------
static int32_t op_char_search(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (!is_char_search_key(key))
    {
        end_operator_mode();
        tib::ding();
        return 0;
    }
    return operator_motion(ctx, key);
}

//------------------------------------------------------------------------------
static int32_t op_next_word(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return operator_motion(ctx, is_upper_key(key) ? 'W' : 'w');
}

//------------------------------------------------------------------------------
static int32_t op_prev_word(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return operator_motion(ctx, is_upper_key(key) ? 'B' : 'b');
}

//------------------------------------------------------------------------------
static int32_t op_end_word(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return operator_motion(ctx, is_upper_key(key) ? 'E' : 'e');
}

//------------------------------------------------------------------------------
static int32_t op_goto_mark(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return operator_motion(ctx, '`');
}

//------------------------------------------------------------------------------
static int32_t op_line(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const vi_operator_state op = s_vi.op;
    end_operator_mode();

    const char opc = op.op;
    const int32 opkey = op.key;
    apply_operator_line(ctx, opc, opkey);
    set_redo(op.count(), [opc, opkey](tib::editor_context& ctx, int32) {
        apply_operator_line(ctx, opc, opkey);
    });
    return 0;
}

//------------------------------------------------------------------------------
static int32_t op_digit(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    ctx.exclude_from_last_command();
    vi_operator_state& op = s_vi.op;
    if (key == '0' && !op.has_motion_count)
        return operator_motion(ctx, '0');

    if (key < '0' || key > '9')
        return 0;

    const int32 digit = key - '0';
    if (op.motion_count < 1000000)
        op.motion_count = op.motion_count * 10 + digit;
    op.has_motion_count = true;
    return 0;
}

//------------------------------------------------------------------------------
static int32_t op_cancel(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    ctx.exclude_from_last_command();
    end_operator_mode();
    return 0;
}

//------------------------------------------------------------------------------
static void begin_operator(tib::editor_context& ctx, char op, int32 key, const tib::resolved_binding* resolved)
{
    static const tib::editor_command c_operator_commands[] =
    {
        { "forward-char",           op_forward_char },
        { "backward-char",          op_backward_char },
        { "end-of-line",            op_end_of_line },
        { "beginning-of-line",      op_beginning_of_line },
        { "vi-first-print",         op_first_print },
        { "vi-column",              op_column },
        { "vi-match",               op_match },
        { "vi-char-search",         op_char_search },
        { "vi-next-word",           op_next_word },
        { "vi-prev-word",           op_prev_word },
        { "vi-end-word",            op_end_word },
        { "vi-goto-mark",           op_goto_mark },
        { "vi-operator-line",       op_line },
        { "vi-operator-digit",      op_digit },
        { "vi-operator-cancel",     op_cancel },
    };

    if (!s_operator_mode)
    {
        s_operator_mode = std::make_shared<vi_operator_mode>();
        s_operator_mode->policy = tib::binding_policy::overlay;
        s_operator_mode->set_commands(c_operator_commands);
    }

    end_operator_mode();

    vi_operator_state& state = s_vi.op;
    state = vi_operator_state();
    state.op = op;
    state.key = key;
    state.has_op_count = ctx.has_numeric_argument();
    state.op_count = ctx.get_numeric_argument();
    if (resolved && !resolved->sequence.empty())
        state.line_seq.assign(resolved->sequence.c_str(), resolved->sequence.length());
    else
        state.line_seq.assign(1, char(key));

    auto table = std::make_shared<tib::key_table>();
    table->add(state.line_seq.c_str(), state.line_seq.length(), tib::binding_target_func("vi-operator-line"));
    for (char digit = '0'; digit <= '9'; ++digit)
    {
        const char seq[2] = { digit, '\0' };
        table->add(seq, tib::binding_target_func("vi-operator-digit"));
    }
    table->add("\x1b", tib::binding_target_func("vi-operator-cancel"));
    table->add("\x07", tib::binding_target_func("vi-operator-cancel"));
    if (const char* esc = get_bindable_esc())
        table->add(esc, tib::binding_target_func("vi-operator-cancel"));

    auto tables = std::make_shared<tib::key_table_list>();
    tables->push_back(std::move(table));
    s_operator_mode->bindings = std::move(tables);

    if (!g_tib->add_mode(s_operator_mode, "vi-operator"))
    {
        tib::ding();
        return;
    }
    state.active = true;
}

//------------------------------------------------------------------------------
// Operators with an implied '$' motion (D, C, Y).
static void operator_to_end(tib::editor_context& ctx, char op, int32 key)
{
    motion_spec m;
    m.key = '$';
    do_operator_motion(ctx, op, key, m, get_count(ctx), ctx.has_numeric_argument());
}



//------------------------------------------------------------------------------
// Editing mode and hooks.

//------------------------------------------------------------------------------
bool is_vi_editing_mode()
{
    return rl_editing_mode == vi_mode;
}

//------------------------------------------------------------------------------
vi_keymap get_vi_keymap()
{
    return s_vi.keymap;
}

//------------------------------------------------------------------------------
const char* get_editing_mode_string()
{
    if (!_rl_show_mode_in_prompt)
        return nullptr;
    if (!is_vi_editing_mode())
        return _rl_emacs_mode_str ? _rl_emacs_mode_str : RL_EMACS_MODESTR_DEFAULT;
    if (s_vi.keymap == vi_keymap::insert)
        return _rl_vi_ins_mode_str ? _rl_vi_ins_mode_str : RL_VI_INS_MODESTR_DEFAULT;
    return _rl_vi_cmd_mode_str ? _rl_vi_cmd_mode_str : RL_VI_CMD_MODESTR_DEFAULT;
}

//------------------------------------------------------------------------------
void vi_on_begin_line()
{
    for (auto& mark : s_vi.marks)
        mark = -1;
    s_vi.cmd_once = false;
    s_vi.redoing = false;
    s_vi.insert = vi_insert_session();
    s_vi.op = vi_operator_state();
    s_vi.overstruck.clear();
    s_vi.replace_typed.clear();

    // The default last command is 'i'.
    if (!s_redo.func)
    {
        s_redo.func = [](tib::editor_context& ctx, int32 count) { redo_insert(ctx, 'i', count); };
        s_redo.count = 1;
    }

    // Each line starts in insert mode, without resetting the last command.
    // The text inserted before the first switch to command mode is still
    // remembered for redo.
    s_vi.keymap = vi_keymap::insert;
    if (is_vi_editing_mode())
    {
        s_vi.insert.active = true;
        s_vi.insert.key = 'i';
    }
    select_editing_key_table();
}

//------------------------------------------------------------------------------
void vi_on_end_line()
{
    s_vi.insert = vi_insert_session();
    s_vi.op = vi_operator_state();
}

//------------------------------------------------------------------------------
void vi_on_accept_line(tib::editor_context& ctx)
{
    if (!is_vi_editing_mode())
        return;
    end_operator_mode();
    finish_insert(ctx);
}

//------------------------------------------------------------------------------
bool vi_on_dispatch(tib::editor_context& ctx, const char* name)
{
    // A command that is not a motion cancels operator-pending mode, without
    // running the command.
    if (s_vi.op.active && name && !is_char_reader_active() &&
        s_operator_mode && !s_operator_mode->find_command(name))
    {
        end_operator_mode();
        return true;
    }

    return false;
}

//------------------------------------------------------------------------------
void vi_on_dispatched(tib::editor_context& ctx, const char* name)
{
    if (!is_vi_editing_mode() || s_vi.keymap != vi_keymap::command)
        return;
    if (s_vi.op.active || is_char_reader_active() || ctx.is_read_parameter())
        return;
    clamp_caret_for_command_mode(ctx);
}



//------------------------------------------------------------------------------
// Mode commands.

//------------------------------------------------------------------------------
int32_t vi_editing_mode(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    ctx.set_overwrite_mode(false);
    rl_editing_mode = vi_mode;
    start_insert(ctx, 'i');
    select_editing_key_table();
    return 0;
}

//------------------------------------------------------------------------------
int32_t emacs_editing_mode(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (is_vi_editing_mode())
    {
        end_operator_mode();
        finish_insert(ctx);
    }
    ctx.set_overwrite_mode(false);
    rl_editing_mode = emacs_mode;
    s_vi.keymap = vi_keymap::insert;
    select_editing_key_table(true/*force*/);
    refresh_prompt_mode_string();
    return 0;
}

//------------------------------------------------------------------------------
int32_t vi_movement_mode(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    // When bound in emacs mode, this switches to vi command mode.
    if (!is_vi_editing_mode())
    {
        ctx.set_overwrite_mode(false);
        rl_editing_mode = vi_mode;
    }

    end_operator_mode();
    if (ctx.get_caret() > 0)
        backup_caret(ctx);
    enter_command_mode(ctx);
    select_editing_key_table();
    return 0;
}

//------------------------------------------------------------------------------
static void redo_insert(tib::editor_context& ctx, int32 key, int32 count)
{
    if (s_insert_buffer.empty())
        return;

    const auto& text = ctx.get_text();
    const textpos_t len = textpos_t(text.length());
    switch (key)
    {
    case 'I':
        ctx.set_caret(0);
        break;
    case 'A':
        ctx.set_caret(len);
        break;
    case 'a':
        ctx.set_caret(next_pos(text.c_str(), len, ctx.get_caret()));
        break;
    }

    insert_repeated(ctx, s_insert_buffer, count);
    backup_caret(ctx);
}

//------------------------------------------------------------------------------
static void begin_insert_command(tib::editor_context& ctx, int32 key)
{
    start_insert(ctx, key);
    set_redo(1, [key](tib::editor_context& ctx, int32 count) {
        redo_insert(ctx, key, count);
    });
}

//------------------------------------------------------------------------------
int32_t vi_insertion_mode(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    begin_insert_command(ctx, 'i');
    return 0;
}

//------------------------------------------------------------------------------
int32_t vi_append_mode(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const auto& text = ctx.get_text();
    const textpos_t len = textpos_t(text.length());
    ctx.set_caret(next_pos(text.c_str(), len, ctx.get_caret()));
    begin_insert_command(ctx, 'a');
    return 0;
}

//------------------------------------------------------------------------------
int32_t vi_append_eol(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    ctx.set_caret(textpos_t(ctx.get_length()));
    begin_insert_command(ctx, 'A');
    return 0;
}

//------------------------------------------------------------------------------
int32_t vi_insert_beg(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    ctx.set_caret(0);
    begin_insert_command(ctx, 'I');
    return 0;
}

//------------------------------------------------------------------------------
static void redo_replace(tib::editor_context& ctx, int32 count)
{
    if (s_replace_buffer.empty())
        return;

    ctx.begin_undo_group();
    while (count-- > 0)
    {
        const auto& text = ctx.get_text();
        const textpos_t len = textpos_t(text.length());
        const textpos_t caret = ctx.get_caret();
        textpos_t end = caret;
        for (size_t i = 0; i < s_replace_buffer.length() && end < len;)
        {
            const textpos_t next = textpos_t(tib::forward_one_grapheme(s_replace_buffer.c_str(), s_replace_buffer.length(), uint32(i)));
            end = next_pos(text.c_str(), len, end);
            i = next;
        }
        if (end > caret)
            ctx.remove_text(caret, end);
        ctx.set_caret(caret);
        ctx.insert_text(s_replace_buffer.c_str(), s_replace_buffer.length());
    }
    ctx.end_undo_group();
    backup_caret(ctx);
}

//------------------------------------------------------------------------------
int32_t vi_replace(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    start_insert(ctx, 'R');
    set_redo(1, [](tib::editor_context& ctx, int32 count) {
        redo_replace(ctx, count);
    });
    return 0;
}

//------------------------------------------------------------------------------
int32_t vi_overstrike(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (!resolved || resolved->sequence.empty())
        return 0;

    const char* in = resolved->sequence.c_str();
    const size_t in_len = resolved->sequence.length();
    int32 count = max(1, get_count(ctx));

    ctx.begin_undo_group();
    while (count-- > 0)
    {
        const auto& text = ctx.get_text();
        const textpos_t len = textpos_t(text.length());
        const textpos_t caret = ctx.get_caret();
        const textpos_t end = next_pos(text.c_str(), len, caret);
        s_vi.overstruck.emplace_back(text.c_str() + caret, end - caret);
        if (end > caret)
            ctx.remove_text(caret, end);
        ctx.set_caret(caret);
        ctx.insert_text(in, in_len);
        s_vi.replace_typed.append(in, in_len);
    }
    ctx.end_undo_group();
    return 0;
}

//------------------------------------------------------------------------------
int32_t vi_overstrike_delete(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    int32 count = max(1, get_count(ctx));
    while (count-- > 0)
    {
        if (s_vi.overstruck.empty())
        {
            tib::ding();
            break;
        }

        const auto& text = ctx.get_text();
        const textpos_t len = textpos_t(text.length());
        const textpos_t caret = ctx.get_caret();
        const textpos_t begin = prev_pos(text.c_str(), len, caret);

        // Remove the last typed character from the replace text.
        if (!s_vi.replace_typed.empty())
        {
            const uint32 last = tib::backward_one_grapheme(s_vi.replace_typed.c_str(), s_vi.replace_typed.length(), uint32(s_vi.replace_typed.length()));
            s_vi.replace_typed.resize(last);
        }

        const std::string original = std::move(s_vi.overstruck.back());
        s_vi.overstruck.pop_back();

        ctx.begin_undo_group();
        if (begin < caret)
            ctx.remove_text(begin, caret);
        ctx.set_caret(begin);
        if (!original.empty())
            ctx.insert_text(original.c_str(), original.length());
        ctx.set_caret(begin);
        ctx.end_undo_group();
    }
    return 0;
}



//------------------------------------------------------------------------------
// Motion commands.

//------------------------------------------------------------------------------
using motion_func = textpos_t (*)(const char* s, textpos_t end, textpos_t pos, int32 count);

//------------------------------------------------------------------------------
static int32_t do_motion(tib::editor_context& ctx, motion_func func, int32 count)
{
    const auto& text = ctx.get_text();
    ctx.set_caret(func(text.c_str(), textpos_t(text.length()), ctx.get_caret(), count));
    return 0;
}

//------------------------------------------------------------------------------
int32_t vi_arg_digit(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (key == '0' && !ctx.has_numeric_argument())
    {
        ctx.set_caret(0);
        return 0;
    }

    ctx.exclude_from_last_command();
    if (!ctx.numeric_digit(key))
        tib::ding();
    return 0;
}

//------------------------------------------------------------------------------
int32_t vi_forward_word(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return do_motion(ctx, motion_fword, get_count(ctx));
}

//------------------------------------------------------------------------------
int32_t vi_forward_bigword(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return do_motion(ctx, motion_fWord, get_count(ctx));
}

//------------------------------------------------------------------------------
int32_t vi_backward_word(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return do_motion(ctx, motion_bword, get_count(ctx));
}

//------------------------------------------------------------------------------
int32_t vi_backward_bigword(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return do_motion(ctx, motion_bWord, get_count(ctx));
}

//------------------------------------------------------------------------------
int32_t vi_end_bigword(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return do_motion(ctx, motion_eWord, get_count(ctx));
}

//------------------------------------------------------------------------------
int32_t vi_eword(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return do_motion(ctx, motion_eword, get_count(ctx));
}

//------------------------------------------------------------------------------
int32_t vi_end_word(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const int32 count = get_count(ctx);
    if (count < 0)
    {
        tib::ding();
        return 0;
    }
    return do_motion(ctx, is_upper_key(key) ? motion_eWord : motion_eword, count);
}

//------------------------------------------------------------------------------
int32_t vi_next_word(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const int32 count = get_count(ctx);
    if (count < 0)
    {
        ctx.set_numeric_argument(-count);
        return vi_prev_word(ctx, key, name, resolved);
    }

    if (ctx.get_caret() >= textpos_t(ctx.get_length()) - 1)
    {
        tib::ding();
        return 0;
    }
    return do_motion(ctx, is_upper_key(key) ? motion_fWord : motion_fword, count);
}

//------------------------------------------------------------------------------
int32_t vi_prev_word(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const int32 count = get_count(ctx);
    if (count < 0)
    {
        ctx.set_numeric_argument(-count);
        return vi_next_word(ctx, key, name, resolved);
    }

    if (ctx.get_caret() == 0)
    {
        tib::ding();
        return 0;
    }
    return do_motion(ctx, is_upper_key(key) ? motion_bWord : motion_bword, count);
}

//------------------------------------------------------------------------------
int32_t vi_first_print(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const auto& text = ctx.get_text();
    ctx.set_caret(motion_first_print(text.c_str(), textpos_t(text.length())));
    return 0;
}

//------------------------------------------------------------------------------
int32_t vi_back_to_indent(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const auto& text = ctx.get_text();
    ctx.set_caret(motion_first_print(text.c_str(), textpos_t(text.length())));
    return 0;
}

//------------------------------------------------------------------------------
int32_t vi_column(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const auto& text = ctx.get_text();
    ctx.set_caret(motion_column(text.c_str(), textpos_t(text.length()), get_count(ctx)));
    return 0;
}

//------------------------------------------------------------------------------
int32_t vi_match(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const auto& text = ctx.get_text();
    textpos_t pos = ctx.get_caret();
    if (!motion_match(text.c_str(), textpos_t(text.length()), pos))
    {
        tib::ding();
        return 0;
    }
    ctx.set_caret(pos);
    return 0;
}

//------------------------------------------------------------------------------
static void do_char_search(tib::editor_context& ctx, int32 count)
{
    const auto& text = ctx.get_text();
    textpos_t pos = ctx.get_caret();
    if (!motion_char_search(text.c_str(), textpos_t(text.length()), pos, count, s_vi.cs_dir, s_vi.cs_char))
        tib::ding();
    ctx.set_caret(pos);
}

//------------------------------------------------------------------------------
int32_t vi_char_search(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (!set_char_search_dir(key))
        return 0;

    const int32 count = get_count(ctx);
    if (!needs_motion_char(key) || s_vi.redoing)
    {
        do_char_search(ctx, count);
        return 0;
    }

    const bool r = read_one_codepoint([&ctx, count](char_reader_result result) {
        if (!result.success)
            return;
        s_vi.cs_char.assign(result.utf8.c_str(), result.utf8.length());
        do_char_search(ctx, count);
        vi_on_dispatched(ctx, nullptr);
    });
    if (!r)
        tib::ding();
    return 0;
}

//------------------------------------------------------------------------------
int32_t vi_set_mark(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const bool r = read_one_codepoint([&ctx](char_reader_result result) {
        if (!result.success)
            return;
        if (result.utf8.length() != 1 || result.utf8.c_str()[0] < 'a' || result.utf8.c_str()[0] > 'z')
        {
            tib::ding();
            return;
        }
        s_vi.marks[result.utf8.c_str()[0] - 'a'] = ctx.get_caret();
    });
    if (!r)
        tib::ding();
    return 0;
}

//------------------------------------------------------------------------------
int32_t vi_goto_mark(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const bool r = read_one_codepoint([&ctx](char_reader_result result) {
        if (!result.success)
            return;

        textpos_t pos;
        if (result.utf8.length() == 1 && result.utf8.c_str()[0] == '`')
        {
            pos = ctx.get_mark();
        }
        else if (result.utf8.length() == 1 && result.utf8.c_str()[0] >= 'a' && result.utf8.c_str()[0] <= 'z')
        {
            pos = s_vi.marks[result.utf8.c_str()[0] - 'a'];
        }
        else
        {
            tib::ding();
            return;
        }

        if (pos < 0)
        {
            tib::ding();
            return;
        }

        ctx.set_caret(min<textpos_t>(pos, textpos_t(ctx.get_length())));
        vi_on_dispatched(ctx, nullptr);
    });
    if (!r)
        tib::ding();
    return 0;
}



//------------------------------------------------------------------------------
// Editing commands.

//------------------------------------------------------------------------------
static void do_delete(tib::editor_context& ctx, int32 count);

//------------------------------------------------------------------------------
static void do_rubout(tib::editor_context& ctx, int32 count)
{
    if (count < 0)
    {
        do_delete(ctx, -count);
        return;
    }

    const textpos_t caret = ctx.get_caret();
    if (caret == 0)
    {
        tib::ding();
        return;
    }

    const auto& text = ctx.get_text();
    const textpos_t begin = backward_chars(text.c_str(), textpos_t(text.length()), caret, count);
    kill_range(ctx, begin, caret);
}

//------------------------------------------------------------------------------
static void do_delete(tib::editor_context& ctx, int32 count)
{
    if (count < 0)
    {
        do_rubout(ctx, -count);
        return;
    }

    if (!ctx.get_length())
    {
        tib::ding();
        return;
    }

    const auto& text = ctx.get_text();
    const textpos_t len = textpos_t(text.length());
    const textpos_t caret = ctx.get_caret();
    const textpos_t end = forward_chars(text.c_str(), len, caret, count);
    kill_range(ctx, caret, end);

    const textpos_t new_len = textpos_t(ctx.get_length());
    if (caret > 0 && caret >= new_len)
        backup_caret(ctx);
}

//------------------------------------------------------------------------------
int32_t vi_delete(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const int32 count = get_count(ctx);
    do_delete(ctx, count);
    set_redo(count, [](tib::editor_context& ctx, int32 count) { do_delete(ctx, count); });
    return 0;
}

//------------------------------------------------------------------------------
int32_t vi_rubout(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const int32 count = get_count(ctx);
    do_rubout(ctx, count);
    set_redo(count, [](tib::editor_context& ctx, int32 count) { do_rubout(ctx, count); });
    return 0;
}

//------------------------------------------------------------------------------
int32_t vi_delete_to(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (is_upper_key(key))
        operator_to_end(ctx, 'd', key);
    else
        begin_operator(ctx, 'd', key, resolved);
    return 0;
}

//------------------------------------------------------------------------------
int32_t vi_change_to(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (is_upper_key(key))
        operator_to_end(ctx, 'c', key);
    else
        begin_operator(ctx, 'c', key, resolved);
    return 0;
}

//------------------------------------------------------------------------------
int32_t vi_yank_to(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (is_upper_key(key))
        operator_to_end(ctx, 'y', key);
    else
        begin_operator(ctx, 'y', key, resolved);
    return 0;
}

//------------------------------------------------------------------------------
int32_t vi_subst(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    // s is cl, and S is cc.
    if (is_upper_key(key))
    {
        apply_operator_line(ctx, 'c', 'c');
        set_redo(1, [](tib::editor_context& ctx, int32) { apply_operator_line(ctx, 'c', 'c'); });
    }
    else
    {
        motion_spec m;
        m.key = 'l';
        do_operator_motion(ctx, 'c', 'c', m, get_count(ctx), ctx.has_numeric_argument());
    }
    return 0;
}

//------------------------------------------------------------------------------
static void do_change_case(tib::editor_context& ctx, int32 count)
{
    if (ctx.get_caret() >= textpos_t(ctx.get_length()))
        return;

    while (count-- > 0)
    {
        const auto& text = ctx.get_text();
        const textpos_t len = textpos_t(text.length());
        const textpos_t caret = ctx.get_caret();
        if (caret >= len)
            break;

        const textpos_t end = next_pos(text.c_str(), len, caret);
        const char32_t cp = codepoint_at(text.c_str(), len, caret);
        tib::transform_mode mode;
        if (iswupper(wint_t(cp)))
            mode = tib::transform_mode::lower;
        else if (iswlower(wint_t(cp)))
            mode = tib::transform_mode::upper;
        else
        {
            ctx.set_caret(end);
            continue;
        }

        tib::cstring out;
        if (!tib::str_transform(text.c_str() + caret, end - caret, out, mode))
        {
            ctx.set_caret(end);
            continue;
        }

        ctx.begin_undo_group();
        ctx.remove_text(caret, end);
        ctx.set_caret(caret);
        ctx.insert_text(out.c_str(), out.length());
        ctx.end_undo_group();
    }

    clamp_caret_for_command_mode(ctx);
}

//------------------------------------------------------------------------------
int32_t vi_change_case(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const int32 count = get_count(ctx);
    do_change_case(ctx, count);
    set_redo(count, [](tib::editor_context& ctx, int32 count) { do_change_case(ctx, count); });
    return 0;
}

//------------------------------------------------------------------------------
static void do_change_char(tib::editor_context& ctx, int32 count, const std::string& replacement)
{
    if (replacement.empty())
        return;

    ctx.begin_undo_group();
    while (count-- > 0)
    {
        const auto& text = ctx.get_text();
        const textpos_t len = textpos_t(text.length());
        const textpos_t caret = ctx.get_caret();
        if (caret >= len)
            break;
        const textpos_t end = next_pos(text.c_str(), len, caret);
        ctx.remove_text(caret, end);
        ctx.set_caret(caret);
        ctx.insert_text(replacement.c_str(), replacement.length());
    }
    ctx.end_undo_group();
    backup_caret(ctx);
}

//------------------------------------------------------------------------------
int32_t vi_change_char(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const int32 count = get_count(ctx);
    const bool r = read_one_codepoint([&ctx, count](char_reader_result result) {
        if (!result.success)
            return;
        s_vi.last_replacement.assign(result.utf8.c_str(), result.utf8.length());
        do_change_char(ctx, count, s_vi.last_replacement);
        set_redo(count, [](tib::editor_context& ctx, int32 count) {
            do_change_char(ctx, count, s_vi.last_replacement);
        });
        vi_on_dispatched(ctx, nullptr);
    });
    if (!r)
        tib::ding();
    return 0;
}

//------------------------------------------------------------------------------
static bool do_put(tib::editor_context& ctx, int32 count, bool before)
{
    const char* kill = tib::get_kill_ring_text(tib::get_kill_ring_index());
    const size_t kill_len = tib::get_kill_ring_text_length(tib::get_kill_ring_index());
    if (!kill || !kill_len)
    {
        tib::ding();
        return false;
    }

    const auto& text = ctx.get_text();
    const textpos_t len = textpos_t(text.length());
    if (!before && ctx.get_caret() < len)
        ctx.set_caret(next_pos(text.c_str(), len, ctx.get_caret()));

    ctx.begin_undo_group();
    ctx.set_mark(ctx.get_caret());
    while (count-- > 0)
        ctx.insert_text(kill, kill_len);
    ctx.end_undo_group();

    backup_caret(ctx);
    return true;
}

//------------------------------------------------------------------------------
int32_t vi_put(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const int32 count = get_count(ctx);
    const bool before = is_upper_key(key);
    do_put(ctx, count, before);
    set_redo(count, [before](tib::editor_context& ctx, int32 count) { do_put(ctx, count, before); });
    return 0;
}

//------------------------------------------------------------------------------
int32_t vi_yank_pop(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const auto last = ctx.get_last_command_func();
    if (last != vi_put && last != vi_yank_pop)
    {
        tib::ding();
        return 0;
    }

    const char* kill = tib::get_kill_ring_text(tib::get_kill_ring_index());
    const size_t kill_len = tib::get_kill_ring_text_length(tib::get_kill_ring_index());
    if (!kill || !kill_len)
    {
        tib::ding();
        return 0;
    }

    // The put leaves the cursor on the last character of the text.
    const auto& text = ctx.get_text();
    const textpos_t len = textpos_t(text.length());
    const textpos_t end = next_pos(text.c_str(), len, ctx.get_caret());
    const textpos_t begin = end - textpos_t(kill_len);
    if (begin < 0 || memcmp(text.c_str() + begin, kill, kill_len) != 0)
    {
        tib::ding();
        return 0;
    }

    ctx.begin_undo_group();
    ctx.remove_text(begin, end);
    ctx.set_caret(begin);
    tib::pop_kill_ring_index();
    // The removal moved the cursor onto the following character; put before it.
    do_put(ctx, 1, true);
    ctx.end_undo_group();
    return 0;
}

//------------------------------------------------------------------------------
static inline bool unix_word_boundary(char c)
{
    return is_blank(c) || ispunct(uint8(c));
}

//------------------------------------------------------------------------------
int32_t vi_unix_word_rubout(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const auto& text = ctx.get_text();
    const char* s = text.c_str();
    const textpos_t len = textpos_t(text.length());
    const textpos_t orig = ctx.get_caret();
    if (orig == 0)
    {
        tib::ding();
        return 0;
    }

    int32 count = get_count(ctx);
    if (count <= 0)
        count = 1;

    textpos_t pos = orig;
    while (count--)
    {
        if (pos > 0 && at(s, len, pos) == 0 && is_blank(s[pos - 1]))
        {
            while (--pos > 0 && is_blank(s[pos]))
            {}
        }

        if (pos > 0 && !unix_word_boundary(at(s, len, pos)) && unix_word_boundary(s[pos - 1]))
            pos--;

        if (pos > 0 && unix_word_boundary(at(s, len, pos)))
        {
            while (pos && unix_word_boundary(s[pos - 1]))
                pos--;
        }
        else if (pos > 0 && !unix_word_boundary(at(s, len, pos)))
        {
            while (pos > 0 && !unix_word_boundary(s[pos - 1]))
                backup(s, len, pos);
        }
    }

    kill_range(ctx, pos, orig);
    return 0;
}

//------------------------------------------------------------------------------
int32_t vi_undo(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    clear_suggestion_list_index();
    int32 count = get_count(ctx);
    if (count <= 0)
        count = 1;
    while (count-- > 0)
    {
        if (!ctx.undo())
        {
            tib::ding();
            break;
        }
    }
    return 0;
}

//------------------------------------------------------------------------------
int32_t vi_redo(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    if (!s_redo.func)
    {
        tib::ding();
        return 0;
    }

    const int32 count = ctx.has_numeric_argument() ? ctx.get_numeric_argument() : s_redo.count;
    if (ctx.has_numeric_argument())
        s_redo.count = count;

    rollback<bool> rb(s_vi.redoing, true);
    redo_func func = s_redo.func;
    func(ctx, count);
    return 0;
}



//------------------------------------------------------------------------------
// Commands that delegate to other commands.

//------------------------------------------------------------------------------
static void do_vi_complete(tib::editor_context& ctx, int32 key)
{
    const auto& text = ctx.get_text();
    const char* s = text.c_str();
    const textpos_t len = textpos_t(text.length());
    textpos_t caret = ctx.get_caret();
    if (caret < len - 1 && !is_blank(s[caret]) && !is_blank(at(s, len, next_pos(s, len, caret))))
        caret = motion_eWord(s, len, caret, 1);
    ctx.set_caret(next_pos(s, len, caret));

    ctx.clear_numeric_argument();
    switch (key)
    {
    case '*':
        insert_completions(ctx, key, nullptr, nullptr);
        break;
    case '=':
        possible_completions(ctx, key, nullptr, nullptr);
        break;
    default:
        complete(ctx, key, nullptr, nullptr);
        break;
    }

    if (key == '*' || key == '\\')
        start_insert(ctx, key);
}

//------------------------------------------------------------------------------
int32_t vi_complete(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    do_vi_complete(ctx, key);
    set_redo(1, [key](tib::editor_context& ctx, int32) { do_vi_complete(ctx, key); });
    return 0;
}

//------------------------------------------------------------------------------
static void do_vi_tilde_expand(tib::editor_context& ctx)
{
    ctx.clear_numeric_argument();
    clink_tilde_expand(ctx, 0, nullptr, nullptr);
    start_insert(ctx, '&');
}

//------------------------------------------------------------------------------
int32_t vi_tilde_expand(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    do_vi_tilde_expand(ctx);
    set_redo(1, [](tib::editor_context& ctx, int32) { do_vi_tilde_expand(ctx); });
    return 0;
}

//------------------------------------------------------------------------------
static void do_vi_yank_arg(tib::editor_context& ctx, int32 count, bool has_count)
{
    // Readline thinks that the first word on a line is the 0th, while vi
    // thinks the first word on a line is the 1st.  Compensate.
    const int32 n = has_count ? count - 1 : '$';
    const bool command_mode = is_vi_editing_mode() && s_vi.keymap == vi_keymap::command;
    vi_do_yank_arg(ctx, n, [&ctx, command_mode]() {
        if (command_mode)
        {
            // Vi mode inserts a space before yanking the argument, and inserts
            // it right after the cursor.
            const auto& text = ctx.get_text();
            ctx.set_caret(next_pos(text.c_str(), textpos_t(text.length()), ctx.get_caret()));
            ctx.insert_text(" ", 1);
        }
    });
    if (command_mode)
        start_insert(ctx, '_');
}

//------------------------------------------------------------------------------
int32_t vi_yank_arg(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const int32 count = get_count(ctx);
    const bool has_count = ctx.has_numeric_argument();
    do_vi_yank_arg(ctx, count, has_count);
    set_redo(count, [has_count](tib::editor_context& ctx, int32 count) { do_vi_yank_arg(ctx, count, has_count); });
    return 0;
}

//------------------------------------------------------------------------------
int32_t vi_fetch_history(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    const int32 r = fetch_history(ctx, key, name, resolved);
    if (is_vi_editing_mode() && s_vi.keymap != vi_keymap::insert)
        ctx.set_caret(0);
    return r;
}

//------------------------------------------------------------------------------
int32_t vi_eof_maybe(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    return clink_accept_line(ctx, '\n', name, resolved);
}

//------------------------------------------------------------------------------
int32_t vi_search(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    switch (key)
    {
    case '?':
        return vi_noninc_search(ctx, false, "?");
    case '/':
        return vi_noninc_search(ctx, true, "/");
    default:
        tib::ding();
        return 0;
    }
}

//------------------------------------------------------------------------------
int32_t vi_search_again(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding* resolved) noexcept
{
    switch (key)
    {
    case 'n':
        return vi_noninc_search_again(ctx, true);
    case 'N':
        return vi_noninc_search_again(ctx, false);
    default:
        tib::ding();
        return 0;
    }
}
