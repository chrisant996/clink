// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

// vim: set et ts=4 sw=4 cino={0s:

#include "pch.h"
#include "maybe_windows.h"
#include "tib.h"
#include "tib_private.h"
#include "wcwidth.h"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cwctype>
#include <iterator>
#include <assert.h>

namespace tib {

bool g_optimize_self_insert = true;

constexpr size_t c_max_contextual_mode_depth = 10;

constexpr int32_t c_max_numeric_argument = 1000000; // REVIEW: add to editor_quirks?

constexpr uint8_t NUMFLAG_AUTO_CLEAR        = 0x01; // Clears numeric argument at end of dispatch.
constexpr uint8_t NUMFLAG_HAS_ARGUMENT      = 0x02; // An explicit numeric argument is present.
constexpr uint8_t NUMFLAG_ARGUMENT_MODE     = 0x04; // Digit-argument mode; behaves slightly differently than universal-argument mode.
constexpr uint8_t NUMFLAG_HAS_ARG_DIGITS    = 0x08; // Because minus sign is not a digit.
constexpr uint8_t NUMFLAG_UNIVERSAL_MODE    = 0x10; // Universal-argument mode; behaves slightly differently than digit-argument mode.
constexpr uint8_t NUMFLAG_HAS_UNI_DIGITS    = 0x20; // Digits entered since the last universal-argument.

static std::shared_ptr<const key_table> make_digit_argument_key_table(bool leading_minus=false)
{
    auto table = std::make_shared<key_table>();
    char seq[3] = { 0x1b, '0' };
    while (seq[1] <= '9')
    {
        table->add(seq, binding_target_func("digit-argument"));
        table->add(seq + 1, binding_target_func("digit-argument"));
        ++seq[1];
    }
    if (leading_minus)
    {
        seq[1] = '-';
        table->add(seq, binding_target_func("digit-argument"));
        table->add(seq + 1, binding_target_func("digit-argument"));
    }

    return table;
}

static std::shared_ptr<const key_table> make_parameter_base_bindings()
{
    auto t = make_default_key_table();
    t->remove("\r");
#ifdef DEBUG
    for (const auto b : *t)
    {
        assert(!b.target.is_func_name("accept-line"));
        assert(!b.target.is_func_name("call-last-kbd-macro"));
        assert(!b.target.is_func_name("end-kbd-macro"));
        assert(!b.target.is_func_name("lorem-ipsum"));
        assert(!b.target.is_func_name("start-kbd-macro"));
    }
#endif
    return t;
}

static std::shared_ptr<const key_table> get_digit_argument_key_table()
{
    static const auto s_digits_table = make_digit_argument_key_table();
    return s_digits_table;
}

static std::shared_ptr<const key_table> get_universal_argument_key_table()
{
    static const auto s_universal_table = make_digit_argument_key_table(true/*leading_minus*/);
    return s_universal_table;
}

undo_entry::~undo_entry()
{
    assert(!m_prev);
    assert(!m_next);
}

void undo_entry::link_at_tail(undo_entry*& head, undo_entry*& tail)
{
    assert(!m_prev);
    assert(!m_next);
    m_prev = tail;
    if (tail)
        tail->m_next = this;
    if (!head)
        head = this;
    tail = this;
}

static undo_id next_undo_id()
{
    static undo_id s_next_id = 1;
    const undo_id id = s_next_id++;
    if (!s_next_id)
        s_next_id = 1;
    return id;
}

void undo_entry::unlink(undo_entry*& head, undo_entry*& tail)
{
    if (m_prev)
        m_prev->m_next = m_next;
    else
        head = m_next;
    if (m_next)
        m_next->m_prev = m_prev;
    else
        tail = m_prev;
    m_prev = nullptr;
    m_next = nullptr;
}

static bool is_word_char(const char* s, textpos_t len, textpos_t pos, uint8_t word)
{
    assert(pos >= 0);
    assert(pos <= len);
    assert(word);
    str_iter iter(s + pos, len - pos);

    const char32_t c = iter.next();
    if (word > 1)
        return c > 0x7f || !std::isspace(uint8_t(c));

    if (c >= 0xd800)
        return true;

    return std::iswalnum(uint16_t(c));
}

textpos_t pos_mover(const char* s, const size_t _len, textpos_t& pos, const bool forward, const uint8_t word)
{
    assert(pos >= 0);
    const textpos_t len = textpos_t(_len);
    assert(len >= 0);
    assert(pos <= len);

    // Try to make sure pos is at a valid codepoint boundary.
    if (pos > 0 && pos < len)
    {
        const textpos_t prev = backward_one_grapheme(s, _len, pos);
        const textpos_t next = forward_one_grapheme(s, _len, prev);
        if (forward)
        {
            if (next > pos)
                pos = prev;
        }
        else
        {
            if (next > pos)
                pos = next;
        }
    }

    const textpos_t orig_pos = pos;

    if (forward)
    {
        if (pos < len)
        {
            if (!word)
            {
                pos = forward_one_grapheme(s, _len, pos);
            }
            else
            {
                while (pos < len)
                {
                    const textpos_t test_pos = forward_one_grapheme(s, _len, pos);
                    if (is_word_char(s, len, pos, word))
                        break;
                    pos = test_pos;
                }
                while (pos < len)
                {
                    const textpos_t test_pos = forward_one_grapheme(s, _len, pos);
                    if (!is_word_char(s, len, pos, word))
                        break;
                    pos = test_pos;
                }
            }

            if (pos > len)
                pos = len;
        }
    }
    else
    {
        if (pos > 0)
        {
            if (!word)
            {
                pos = backward_one_grapheme(s, _len, pos);
            }
            else
            {
                while (pos > 0)
                {
                    const textpos_t test_pos = backward_one_grapheme(s, _len, pos);
                    if (is_word_char(s, len, test_pos, word))
                        break;
                    pos = test_pos;
                }
                while (pos > 0)
                {
                    const textpos_t test_pos = backward_one_grapheme(s, _len, pos);
                    if (!is_word_char(s, len, test_pos, word))
                        break;
                    pos = test_pos;
                }
            }

            if (pos >= len)
                pos = 0;
        }
    }

    const textpos_t begin = min(pos, orig_pos);
    const textpos_t end = max(pos, orig_pos);
    const textpos_t moved = end - begin;
    return moved;
}

undo_history::~undo_history()
{
    clear();
}

void undo_history::clear() noexcept
{
    while (m_head)
    {
        undo_entry* entry = m_head;
        entry->unlink(m_head, m_tail);
        delete entry;
    }
    m_current = nullptr;
    m_join.clear();
}

undo_history::undo_history(undo_history&& other) noexcept
{
    *this = std::move(other);
}

undo_history& undo_history::operator=(undo_history&& other) noexcept
{
    if (this != &other)
    {
        clear();
        m_head = other.m_head;
        m_tail = other.m_tail;
        m_current = other.m_current;
        m_grouping = other.m_grouping;
        m_defer_init = other.m_defer_init;
        other.m_head = nullptr;
        other.m_tail = nullptr;
        other.m_current = nullptr;
        other.m_grouping = 0;
        other.m_defer_init = false;
        other.m_join.clear();
    }
    return *this;
}

bool undo_history::is_modified() const noexcept
{
    if (!m_head || m_defer_init)
        return false;
    const undo_entry* current = m_current ? m_current : m_tail;
    return current != m_head;
}

const cstring* undo_history::get_current_text() const noexcept
{
    assert(!m_grouping);
    if (!m_head || m_defer_init)
        return nullptr;
    const undo_entry* current = m_current ? m_current : m_tail;
    return &current->m_text;
}

bool can_join_typed_undo(double elapsed, uint32_t units, bool was_space, bool is_space)
{
    // Input arriving in a rapid burst (e.g. pasted or batched) always joins.
    if (elapsed < 0.1)
        return true;
    // Input after a pause of 5 seconds or more never joins.
    if (elapsed >= 5.0)
        return false;
    // Don't join if the entry already has 20 characters (codepoints, not
    // chars), or if it's the first non-space after a space (so undo tends to
    // operate on words).
    if (units >= 20)
        return false;
    if (was_space && !is_space)
        return false;
    // Otherwise join.
    return true;
}

static bool is_undo_join_space(char c)
{
    return c == ' ' || c == '\t';
}

static uint32_t count_typed_units(const char* s, size_t len)
{
    uint32_t units = 0;
    str_iter iter(s, len);
    while (iter.more())
    {
        iter.next();
        ++units;
    }
    return units;
}

void contextual_mode::on_fallback(editor_context& ctx)
{
    ctx.end_mode(m_handle, true);
}

void contextual_mode::set_commands(const editor_command* commands, size_t num)
{
    m_commands = commands;
    m_num_commands = commands ? num : 0;
}

editor_command_func_t contextual_mode::find_command(const char* name) const
{
    if (name)
    {
        size_t n = m_num_commands;
        for (const editor_command* c = m_commands; n--; ++c)
        {
            if (_stricmp(c->name, name) == 0)
                return c->func;
        }
    }
    return nullptr;
}

binding_handle editor_context::add_mode(const std::shared_ptr<contextual_mode>& mode, const char* name) noexcept
{
    return add_mode_internal(mode, mode ? mode->bindings : nullptr, name);
}

binding_handle editor_context::add_mode_internal(const std::shared_ptr<contextual_mode>& mode, const std::shared_ptr<const key_table_list>& tables, const char* name) noexcept
{
    assert(!m_ending_modes);
    if (m_ending_modes)
        return {};

    if (m_done ||
        (!mode || mode->m_handle) ||
        (!tables || tables->empty()) ||
        m_modes.size() >= c_max_contextual_mode_depth)
        return {};

    if (std::any_of(tables->begin(), tables->end(),
                    [](const auto& table) { return !table; }))
        return {};

#ifdef DEBUG
    mode->m_debug_name = name;
#endif
    mode->m_handle = add_bindings(tables, mode->policy);
    m_modes.push_back(mode);

    // The mode receives input now, so a drag must not continue a press that
    // mouse_input handled before the mode was added.
    reset_mouse_input(*this);

    return mode->m_handle;
}

void editor_context::end_modes(size_t first, bool canceled) noexcept
{
    if (first >= m_modes.size())
        return;

    // A single synchronous transaction: detach the entire suffix, then call
    // its states in reverse order.  on_end() cannot mutate contextual scopes.
    // Raw binding removal during on_end() is diagnosed by on_bindings_removed,
    // but must still detach the now-unbound scopes if execution continues.
    // Preserve the outer transaction's guard during that invalid use.
    rollback<bool> rb_ending(m_ending_modes, true);
    std::vector<std::shared_ptr<contextual_mode>> ended(
        std::make_move_iterator(m_modes.begin() + first),
        std::make_move_iterator(m_modes.end()));
    m_modes.erase(m_modes.begin() + first, m_modes.end());
    for (const auto& mode : ended)
        mode->m_handle.remove();
    for (size_t i = ended.size(); i-- > 0;)
        ended[i]->on_end(*this, i ? true : canceled);
}

void editor_context::end_mode(const binding_handle& handle, bool canceled) noexcept
{
    assert(!m_ending_modes);
    if (m_ending_modes)
        return;

    for (size_t i = m_modes.size(); i-- > 0;)
        if (m_modes[i]->m_handle == handle)
        {
            end_modes(i, canceled);
            return;
        }
}

void editor_context::cancel_inner_modes(const binding_handle& handle) noexcept
{
    assert(!m_ending_modes);
    if (m_ending_modes)
        return;

    for (size_t i = m_modes.size(); i-- > 0;)
        if (m_modes[i]->m_handle == handle)
        {
            end_modes(i + 1, true);
            return;
        }
}

void editor_context::cancel_modes() noexcept
{
    assert(!m_ending_modes);
    if (m_ending_modes)
        return;

    end_modes(0, true);
}

void editor_context::on_bindings_removed(const binding_handle& handle) noexcept
{
    for (size_t i = m_modes.size(); i-- > 0;)
        if (m_modes[i]->m_handle == handle)
        {
            // Removing a live mode's bindings during on_end() is a host bug.
            // Diagnose it, but still cancel the now-unbound scope if execution
            // continues.  Returning here would strand an active registration.
            // Framework removals cannot reach this branch: their registrations
            // were already detached before any bindings were removed.
            assert(!m_ending_modes && "contextual bindings removed during on_end");

            // clear_all_bindings() detaches every group before notifying.
            // Include any outer scopes whose bindings are already gone, so
            // all affected registrations disappear before the first on_end().
            for (size_t first = 0; first < i; ++first)
                if (!m_modes[first]->m_handle)
                {
                    i = first;
                    break;
                }
            end_modes(i, true);
            return;
        }
}

editor_context::~editor_context()
{
    clear_undo_internal();
}

editor_context::editor_context()
    : m_edit(new editing_state)
{
    ensure_commands();

    init_undo();
    m_display.init_buffer(&m_buffer);
    m_display.init_layout(&m_layout);
    m_display.init_style(&m_style);
}

void editor_context::set_overwrite_mode(bool overwrite) noexcept
{
    clear_overwrite_input();
    m_edit->m_overwrite_mode = overwrite;

    bool emphasis = overwrite;
    if (m_callbacks)
        m_callbacks->on_cursor_emphasis(*this, emphasis);
    term_set_cursor_emphasis(emphasis);
}

void editor_context::set_border(const border_definition* border)
{
    if (border && !border->has_top() && !border->has_bottom() && !border->has_left() && !border->has_right())
        border = nullptr;

    if (!border && !m_style.border)
        return;

    if (!border)
        m_style.border.reset();
    else
        m_style.border = std::make_unique<const owned_border_definition>(*border);

    m_display.invalidate_border();
}

#if 0
void editor_context::set_history(std::vector<cstring>* history)
{
    m_history = history;
    m_history_index = m_history ? m_history->size() : 0;
}
#endif

void editor_context::initialize(const char* text, size_t len)
{
    m_done = false;

    // The reset_state call may restore m_edit when canceling a parameter
    // so it must happen early otherwise adjustments to m_edit members further
    // below would be discarded.
    reset_state();

    if (!text)
    {
        text = "";
        len = 0;
    }
    else
    {
        len = min<size_t>(int16_max, resolve_auto_length(len, text));
    }

    clear_undo_internal();
    m_buffer.m_selection.set_caret(0);
    m_buffer.m_selection.set_mark(0);
    m_buffer.m_selection.set_mark_active(false);
    m_buffer.m_text.clear();

    set_overwrite_mode(false);
    m_edit->m_auto_deactivate_mark = true;

    {
        rollback<bool> rb(m_can_notify_input_changing, false);
        insert_text(text, len);
    }

    m_buffer.m_selection.clear_dirty();
    m_display.clear_scroll_offsets();
    init_undo();

    assert(!m_buffer.m_selection.is_dirty());
    assert(m_buffer.m_selection.get_caret() == len);
    assert(m_buffer.m_selection.get_anchor() == len);
    assert(m_buffer.m_text.length() == len);
    assert(!m_edit->undo.m_defer_init);

#if 0
    m_history_index = m_history ? m_history->size() : 0;
#endif
}

void editor_context::reset_state() noexcept
{
    cancel_modes();

    m_can_drag = false;
    clear_overwrite_input();
    m_edit->m_named_values.clear();
    m_edit->m_message_text.clear();
    clear_numeric_argument();

    m_edit->m_last_command_name.clear();
    m_edit->m_last_command_func = nullptr;
    if (m_callbacks)
        m_callbacks->on_dispatched(*this, nullptr);

    clear_was_kill_command();
    g_add_to_kill_ring = 0;
}

void editor_context::set_done() noexcept
{
    cancel_modes();
    m_done = true;
}

void editor_context::set_callbacks(editor_callbacks* callbacks)
{
    m_callbacks = callbacks;
    m_display.init_callbacks(m_callbacks);
}

std::shared_ptr<const color_table> editor_context::get_color_table() const
{
    return m_display.get_color_table();
}

void editor_context::set_color_table(std::shared_ptr<const color_table> colors)
{
    m_display.set_color_table(colors);
}

void editor_context::set_empty_face(char face)
{
    m_style.empty_face = face;
    m_display.force_redisplay();
}

void editor_context::set_left_text(const char* left)
{
    m_display.set_left_text(left);
}

void editor_context::set_right_text(const char* right)
{
    m_display.set_right_text(right);
}

void editor_context::set_suggestion_text(const char* suggestion, size_t len)
{
    len = resolve_auto_length(len, suggestion);
    m_display.set_suggestion_text(suggestion, len);
}

void editor_context::set_usage_text(const char* usage)
{
    m_display.set_usage_text(usage);
}

void editor_context::set_message_text(const char* message)
{
    if (message && *message)
        m_edit->m_message_text.set(message);
    else
        m_edit->m_message_text.clear();
    apply_message_text();
}

void editor_context::set_additional_lines(const std::vector<additional_display_line>& lines)
{
    m_display.set_additional_lines(lines);
}

void editor_context::clear_additional_lines()
{
    m_display.clear_additional_lines();
}

void editor_context::clear_selection()
{
    m_buffer.m_selection.clear_selection();
}

bool editor_context::set_caret(textpos_t caret)
{
    caret = clamp_in_range(caret);
    return m_buffer.m_selection.set_caret(caret);
}

bool editor_context::set_selection(textpos_t anchor, textpos_t caret)
{
    anchor = clamp_in_range(anchor);
    caret = clamp_in_range(caret);
    if (!m_buffer.m_selection.set_selection(anchor, caret))
        return false;
    m_buffer.m_selection.reset_word_anchor();
    return true;
}

bool editor_context::extend_selection(textpos_t pos, uint8_t word)
{
    textpos_t begin;
    textpos_t end;
    get_range_at_click(pos, word, begin, end);

    textpos_t apply_begin;
    textpos_t apply_end;
    if (begin < m_buffer.m_selection.get_word_anchor_begin())
    {
        apply_begin = m_buffer.m_selection.get_word_anchor_end();
        apply_end = begin;
    }
    else if (end > m_buffer.m_selection.get_word_anchor_end())
    {
        apply_begin = m_buffer.m_selection.get_word_anchor_begin();
        apply_end = end;
    }
    else
    {
        apply_begin = m_buffer.m_selection.get_word_anchor_begin();
        apply_end = m_buffer.m_selection.get_word_anchor_end();
    }

    return m_buffer.m_selection.set_selection(apply_begin, apply_end);
}

void editor_context::get_range_at_click(textpos_t pos, uint8_t word, textpos_t& begin, textpos_t& end)
{
    pos = clamp_in_range(pos);

    const textpos_t orig_pos = pos;

    // Look forward (for a word).
    pos_mover(m_buffer.m_text.c_str(), m_buffer.m_text.length(), pos, true/*forward*/, word);
    end = pos;
    pos_mover(m_buffer.m_text.c_str(), m_buffer.m_text.length(), pos, false/*forward*/, word);
    const textpos_t high_mid = pos;

    // Look backward (for a word).
    pos_mover(m_buffer.m_text.c_str(), m_buffer.m_text.length(), pos, false/*forward*/, word);
    begin = pos;
    pos_mover(m_buffer.m_text.c_str(), m_buffer.m_text.length(), pos, true/*forward*/, word);
    const textpos_t low_mid = pos;

    if (high_mid <= orig_pos)
    {
        begin = high_mid;
    }
    else if (low_mid > orig_pos)
    {
        end = low_mid;
    }
    else
    {
        // The position is in between (two words); select the text between.
        begin = low_mid;
        end = high_mid;
    }
}

bool editor_context::select_word(bool bigword)
{
    textpos_t begin;
    textpos_t end;

    const uint8_t word = bigword ? 2 : 1;
    get_range_at_click(m_buffer.m_selection.get_caret(), word, begin, end);

    return set_selection(begin, end);
}

bool editor_context::set_mark(textpos_t mark)
{
    if (mark < 0 || size_t(mark) > get_text().length())
        return false;
    if (!m_buffer.m_selection.set_mark(mark))
        return false;
    if (m_buffer.m_selection.is_mark_active())
        m_display.invalidate();
    return true;
}

bool editor_context::set_mark_active(bool active)
{
    if (!m_buffer.m_selection.set_mark_active(active))
        return false;
    m_display.invalidate();
    return true;
}

void editor_context::inc_change_counter()
{
    ++m_buffer.m_change_counter;
    if (!m_buffer.m_change_counter)
        ++m_buffer.m_change_counter;
}

textpos_t editor_context::clamp_in_range(textpos_t pos) const
{
    if (pos < 0)
        pos = textpos_t(m_buffer.m_text.length());
    return textpos_t(min<size_t>(pos, m_buffer.m_text.length()));
}

#if 0
int32_t editor_context::go(void* cookie)
{
    const HANDLE hin = GetStdHandle(STD_INPUT_HANDLE);
    const HANDLE hout = GetStdHandle(STD_OUTPUT_HANDLE);

    CONSOLE_SCREEN_BUFFER_INFO csbi;
    GetConsoleScreenBufferInfo(hout, &csbi);

    if (unsigned(csbi.dwCursorPosition.X) + 8 >= unsigned(csbi.dwSize.X))
        return false;
    if (unsigned(csbi.dwCursorPosition.X) + m_layout.max_width >= unsigned(csbi.dwSize.X))
        m_layout.max_width = csbi.dwSize.X - csbi.dwCursorPosition.X;

    if (m_layout.origin.X < 0 || m_layout.origin.Y < 0)
        SetOrigin(csbi.dwCursorPosition);

    AutoMouseConsoleMode mouse(g_options.allow_mouse);
    m_mouse_helper.ClearClicks();
    m_can_drag = false;

#ifdef DEBUG
    StrW prev_text(m_s);
    uint32 prev_counter = m_buffer.m_change_counter;
#endif

    while (true)
    {
        ensure_left();
        print_visible();

#ifdef DEBUG
        // Verify any time m_s changes then m_buffer.m_change_counter also increases.
        if (!prev_text.Equal(m_s))
        {
            assert(int32(m_buffer.m_change_counter) - int32(prev_counter) > 0);
            prev_text.Set(m_s);
            prev_counter = m_buffer.m_change_counter;
        }
#endif

        const InputRecord input = SelectInput(INFINITE, &mouse);
        switch (input.type)
        {
        case InputType::None:
        case InputType::Error:
            continue;
        case InputType::Resize:
            return false;

        case InputType::Key:
        case InputType::Char:
        case InputType::Mouse:
            if (m_callback)
            {
                const int32 result = (*m_callback)(input, *this, cookie);
                // Negative means break out of the loop.
                if (result < 0)
                    return -1;
                // Positive means do not process (already handled).
                if (result > 0)
                    continue;
                // Zero means allow normal processing.
            }
            switch (HandleInput(input))
            {
            case Outcome::Cancelled:
                return false;
            case Outcome::Done:
                return true;
            case Outcome::DontResetHistoryIndex:
                break;
            case Outcome::ResetHistoryIndex:
                if (m_history && m_history_index < m_history->size())
                    m_history_index = m_history->size();
                break;
            default:
                assert(false);
                break;
            }
            break;

        default:
            assert(false);
            break;
        }
    }
}
#endif

void editor_context::begin_new_display()
{
    inc_change_counter();
    m_display.begin_new_display();
}

void editor_context::invalidate()
{
    m_display.invalidate();
}

void editor_context::invalidate_border()
{
    m_display.invalidate_border();
}

bool editor_context::is_displayed() const
{
    return m_display.is_displayed();
}

void editor_context::display()
{
    m_display.display();
}

void editor_context::force_redisplay()
{
    m_display.force_redisplay();
}

void editor_context::reset_origin_row()
{
    m_display.reset_origin_row();
}

void editor_context::move_to_origin(bool force_left_edge)
{
    m_display.move_to_origin(force_left_edge);
}

void editor_context::move_to_caret_position(bool force_column)
{
    m_display.move_to_caret_position(force_column);
}

void editor_context::move_to_end_of_display(bool cr)
{
    m_display.move_to_end_of_display(cr);
}

void editor_context::erase_display()
{
    m_display.erase_display();
}

void editor_context::end_display_lf()
{
    m_display.end_display_lf();
}

void editor_context::begin_of_input(bool select)
{
    if (!select)
        set_caret(0);
    else if (!has_selection())
        set_selection(get_caret(), 0);
    else
        set_selection(get_anchor(), 0);

    m_display.clear_scroll_offsets();

    if (!select)
        reset_word_anchor();
}

void editor_context::end_of_input(bool select)
{
    if (!select)
        set_caret(textpos_t(m_buffer.m_text.length()));
    else if (!has_selection())
        set_selection(get_caret(), textpos_t(m_buffer.m_text.length()));
    else
        set_selection(get_anchor(), textpos_t(m_buffer.m_text.length()));

    if (!select)
        reset_word_anchor();
}

bool editor_context::move_left(uint8_t word, bool select)
{
    bool moved = false;
    if (!select && has_selection())
    {
        set_caret(get_sel_begin());
        moved = true;
    }
    else if (get_caret() > 0)
    {
        textpos_t caret = get_caret();
        textpos_t anchor = get_anchor();
        pos_mover(m_buffer.m_text.c_str(), m_buffer.m_text.length(), caret, false/*forward*/, word);
        moved = set_selection(select ? anchor : caret, caret);
    }
    if (!select)
        reset_word_anchor();
    return moved;
}

bool editor_context::move_right(uint8_t word, bool select)
{
    bool moved = false;
    if (!select && has_selection())
    {
        set_caret(get_sel_end());
        moved = true;
    }
    else if (size_t(get_caret()) < m_buffer.m_text.length())
    {
        textpos_t caret = get_caret();
        textpos_t anchor = get_anchor();
        pos_mover(m_buffer.m_text.c_str(), m_buffer.m_text.length(), caret, true/*forward*/, word);
        moved = set_selection(select ? anchor : caret, caret);
    }
    if (!select)
        reset_word_anchor();
    return moved;
}

bool editor_context::backspace(uint8_t word)
{
    reset_word_anchor();
    if (!has_selection() && get_caret() <= 0)
        return false;

    begin_undo_group();

    if (!elide_selected_text())
    {
#ifdef DEBUG
        const textpos_t old_pos = get_caret();
#endif
        textpos_t caret = get_caret();
        const textpos_t moved = pos_mover(m_buffer.m_text.c_str(), m_buffer.m_text.length(), caret, false/*forward*/, word);
        set_caret(caret);
#ifdef DEBUG
        assert(old_pos == get_caret() + moved);
#endif
        if (g_add_to_kill_ring)
            add_to_kill_ring(false, m_buffer.m_text.c_str() + get_caret(), moved);
        remove_text(get_caret(), get_caret() + moved);
    }

    end_undo_group();
    return true;
}

bool editor_context::del(uint8_t word)
{
    reset_word_anchor();
    if (!has_selection() && get_caret() >= textpos_t(m_buffer.m_text.length()))
        return false;

    begin_undo_group();

    if (!elide_selected_text())
    {
        textpos_t del_pos = get_caret();
        const textpos_t moved = pos_mover(m_buffer.m_text.c_str(), m_buffer.m_text.length(), del_pos, true/*forward*/, word);
        set_caret(del_pos - moved);
        if (g_add_to_kill_ring)
            add_to_kill_ring(true, m_buffer.m_text.c_str() + get_caret(), moved);
        remove_text(get_caret(), get_caret() + moved);
    }

    end_undo_group();
    return true;
}

void editor_context::del_line()
{
    if (g_add_to_kill_ring)
        add_to_kill_ring(-1, m_buffer.m_text.c_str(), m_buffer.m_text.length());
    remove_text(0, -1);

    assert(!get_caret());
    assert(!get_mark());
    assert(!get_text().length());
    assert(!get_selection_state().get_anchor());
}

void editor_context::clear_auto_deactivate_mark()
{
    m_edit->m_auto_deactivate_mark = false;
}

bool editor_context::exchange_caret_and_mark()
{
    const textpos_t mark = get_mark();
    if (mark < 0 || size_t(mark) > get_text().length())
    {
        set_mark(0);
        return false;
    }

    set_mark(get_caret());
    set_caret(mark);

    set_mark_active();
    clear_auto_deactivate_mark();
    return true;
}

bool editor_context::transpose(uint8_t word)
{
    const textpos_t anchor = m_buffer.m_selection.get_anchor();
    const textpos_t caret = m_buffer.m_selection.get_caret();

    clear_selection();
    move_right(word);
    move_left(word);
    const textpos_t second_begin = get_caret();
    move_left(word);
    const textpos_t first_begin = get_caret();
    move_right(word);
    const textpos_t first_end = get_caret();
    move_right(word);
    const textpos_t second_end = get_caret();

    if (first_begin >= first_end || first_end > second_begin || second_begin >= second_end)
    {
        set_selection(anchor, caret);
        return false;
    }

    cstring transposed;
    const char* const t = m_buffer.m_text.c_str();
    transposed.append(t + second_begin, second_end - second_begin);
    transposed.append(t + first_end, second_begin - first_end);
    transposed.append(t + first_begin, first_end - first_begin);

    set_selection(anchor, caret);
    begin_undo_group();
    clear_selection();
    set_caret(first_begin);
    remove_text(first_begin, second_end);
    assert(get_caret() == first_begin);
    insert_text(transposed.c_str(), transposed.length());
    set_caret(second_end);
    end_undo_group();
    return true;
}

#ifdef _WIN32
bool editor_context::copy_to_clipboard()
{
    if (!m_buffer.m_selection.has_selection())
        return false;

    const textpos_t begin = m_buffer.m_selection.get_sel_begin();
    const textpos_t end = m_buffer.m_selection.get_sel_end();
    const textpos_t len = (end - begin);

    cstring_t<WCHAR> tmp;
    if (!to_utf16(m_buffer.m_text.c_str() + begin, len, tmp))
        return false;

    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE|GMEM_ZEROINIT, (len + 1) * sizeof(WCHAR));
    if (mem == nullptr)
        return false;

    WCHAR* data = (WCHAR*)GlobalLock(mem);
    memcpy(data, tmp.c_str(), tmp.length() * sizeof(WCHAR));
    data[tmp.length()] = 0;
    GlobalUnlock(mem);

    if (!OpenClipboard(0))
    {
        GlobalFree(mem);
        return false;
    }

    EmptyClipboard();
    SetClipboardData(CF_UNICODETEXT, mem);
    CloseClipboard();
    return true;
}

bool editor_context::cut_to_clipboard()
{
    begin_undo_group();
    const bool copied = copy_to_clipboard();
    elide_selected_text();
    end_undo_group();
    return copied;
}

bool editor_context::paste_from_clipboard()
{
    if (!OpenClipboard(0))
        return false;

    bool pasted = false;
    HANDLE mem = GetClipboardData(CF_UNICODETEXT);
    if (mem)
    {
        size_t len = size_t(GlobalSize(mem) / sizeof(WCHAR));
        LPCWSTR data = LPCWSTR(GlobalLock(mem));

        while (len && !data[len - 1])
            --len;

        cstring tmp;
        if (to_utf8(data, len, tmp))
        {
            pasted = !tmp.empty();
            insert_text(tmp.c_str(), tmp.length());
        }

        GlobalUnlock(mem);
    }

    CloseClipboard();
    return pasted;
}
#endif

void editor_context::exclude_from_last_command() noexcept
{
    if (m_dispatching)
        m_exclude_from_last_command = true;
}

void editor_context::set_last_command(const char* name, editor_command_func_t func)
{
    assert(!(name && *name) == !func);

    if (!(name && *name) || !func)
    {
        m_edit->m_last_command_name.clear();
        m_edit->m_last_command_func = nullptr;
        return;
    }

    m_edit->m_last_command_name.set(name);
    m_edit->m_last_command_func = func;

    if (m_callbacks && !m_in_on_dispatched)
    {
        m_in_on_dispatched = true;
        m_callbacks->on_dispatched(*this, name);
        m_in_on_dispatched = false;
    }
}

const char* editor_context::get_named_value(const char* name) const
{
    const auto found = m_edit->m_named_values.find(name);
    if (found == m_edit->m_named_values.end())
        return nullptr;
    const auto& value = found->second;
    if (value.change_counter && value.change_counter != get_change_counter())
        return nullptr;
    return value.text.c_str();
}

int32_t editor_context::get_named_value_int(const char* name, int32_t def) const
{
    const char* value = get_named_value(name);
    if (!value)
        return def;
    return atoi(value);
}

void editor_context::set_named_value(const char* name, const char* value, bool pin)
{
    auto found = m_edit->m_named_values.find(name);
    if (found == m_edit->m_named_values.end())
        found = m_edit->m_named_values.emplace(cstring(name), editing_state::named_value{cstring(value)}).first;
    else
        found->second.text.set(value);
    found->second.change_counter = pin ? get_change_counter() : 0;
}

void editor_context::set_named_value_int(const char* name, int32_t value, bool pin)
{
    cstring tmp;
    tmp.printf("%d", value);

    auto found = m_edit->m_named_values.find(name);
    if (found == m_edit->m_named_values.end())
        found = m_edit->m_named_values.emplace(cstring(name), editing_state::named_value{std::move(tmp)}).first;
    else
        found->second.text = std::move(tmp);
    found->second.change_counter = pin ? get_change_counter() : 0;
}

void editor_context::clear_named_value(const char* name)
{
    m_edit->m_named_values.erase(name);
}

void editor_context::set_auto_clear_numeric_argument(bool clear)
{
    if (clear)
        m_numflags |= NUMFLAG_AUTO_CLEAR;
    else
        m_numflags &= ~NUMFLAG_AUTO_CLEAR;
}

void editor_context::clear_numeric_argument()
{
    m_numflags = 0;
    m_sign_numeric_argument = 1;
    m_numeric_argument = 0;
    apply_argument_bindings();
    apply_message_text();
}

bool editor_context::has_numeric_argument() const
{
    return !!(m_numflags & NUMFLAG_HAS_ARGUMENT);
}

bool editor_context::is_numeric_argument_mode() const
{
    return !!(m_numflags & NUMFLAG_ARGUMENT_MODE);
}

int32_t editor_context::get_argument_sign() const
{
    return m_sign_numeric_argument;
}

void editor_context::set_argument_sign(int32_t sign)
{
    if (is_read_parameter())
        return;
    m_sign_numeric_argument = (sign >= 0) ? 1 : -1;
    apply_message_text();
}

void editor_context::invert_argument_sign()
{
    if (is_read_parameter())
        return;
    m_sign_numeric_argument = 0 - m_sign_numeric_argument;
    apply_message_text();
}

int32_t editor_context::get_numeric_argument() const
{
    return has_numeric_argument() ? m_numeric_argument * m_sign_numeric_argument : 1;
}

void editor_context::set_numeric_argument(int32_t value)
{
    if (is_read_parameter())
        return;
    m_numflags |= NUMFLAG_HAS_ARGUMENT|NUMFLAG_HAS_ARG_DIGITS;
    m_sign_numeric_argument = (value >= 0) ? 1 : -1;
    m_numeric_argument = (value >= 0) ? value : 0 - value;
    apply_message_text();
}

bool editor_context::numeric_digit(int32_t key)
{
    if (is_read_parameter())
        return false;
    switch (key)
    {
    case '0':
    case '1':
    case '2':
    case '3':
    case '4':
    case '5':
    case '6':
    case '7':
    case '8':
    case '9':
        if (has_numeric_argument())
        {
            if (!m_quirks.bash_digit_argument && !(m_numflags & NUMFLAG_HAS_ARG_DIGITS))
                m_numeric_argument = 0;
            m_numeric_argument *= 10;
            m_numeric_argument += (key - '0');
            if (m_numeric_argument > c_max_numeric_argument)
            {
                clear_numeric_argument();
                return false;
            }
        }
        else
        {
            clear_numeric_argument();
            m_numflags |= NUMFLAG_HAS_ARGUMENT;
            m_numeric_argument = (key - '0');
        }
        m_numflags |= NUMFLAG_HAS_ARG_DIGITS;
        if (m_numflags & NUMFLAG_UNIVERSAL_MODE)
            m_numflags |= NUMFLAG_HAS_UNI_DIGITS;
        break;
    case '-':
        if ((m_numflags & NUMFLAG_UNIVERSAL_MODE) &&
            !(m_numflags & NUMFLAG_HAS_ARG_DIGITS) &&
            m_sign_numeric_argument > 0)
        {
            m_sign_numeric_argument = -1;
            m_numeric_argument = 1;
        }
        else if (has_numeric_argument())
        {
            int32_t repeat = get_numeric_argument();
            clear_numeric_argument();
            if (repeat > 0)
            {
                begin_undo_group();
                while (repeat-- > 0)
                    insert_text("-", 1, get_overwrite_mode());
                end_undo_group();
            }
            return true;
        }
        else
        {
            clear_numeric_argument();
            m_numflags |= NUMFLAG_HAS_ARGUMENT;
            m_sign_numeric_argument = -1;
            m_numeric_argument = 1;
        }
        break;
    default:
        return false;
    }

    set_auto_clear_numeric_argument(false);
    m_numflags |= NUMFLAG_ARGUMENT_MODE;
    apply_argument_bindings();
    apply_message_text();
    return true;
}

bool editor_context::universal_argument()
{
    if (is_read_parameter())
        return false;

    const bool uni_mode = !!(m_numflags & NUMFLAG_UNIVERSAL_MODE);
    const bool uni_digits = !!(m_numflags & NUMFLAG_HAS_UNI_DIGITS);
    assert(implies(!uni_mode, !uni_digits));

    if (uni_mode && uni_digits)
    {
        m_numflags &= ~(NUMFLAG_ARGUMENT_MODE|NUMFLAG_HAS_UNI_DIGITS);
    }
    else
    {
        if (uni_mode || !has_numeric_argument())
        {
            if (!uni_mode)
            {
                clear_numeric_argument();
                m_numflags |= NUMFLAG_HAS_ARGUMENT;
                m_sign_numeric_argument = 1;
                m_numeric_argument = 1;
            }

            m_numeric_argument *= 4;
            if (m_numeric_argument > c_max_numeric_argument)
            {
                clear_numeric_argument();
                return false;
            }

            m_numflags |= NUMFLAG_ARGUMENT_MODE;
            m_numflags &= ~NUMFLAG_HAS_ARG_DIGITS;
        }

        m_numflags |= NUMFLAG_UNIVERSAL_MODE;
    }

    set_auto_clear_numeric_argument(false);
    apply_argument_bindings();
    apply_message_text();
    return true;
}

bool editor_context::start_read_parameter(const std::shared_ptr<parameter_request>& request)
{
    // Note:  Ideally this would require at least one non-empty key_table and
    // one non-empty editor_command.  But that makes unit tests messy, and an
    // author should test their code, so they should realize very quickly
    // when they've forgotten to add key bindings and/or commands to accept
    // the parameter string.

    assert(!m_done);
    if (m_done)
        return false;

    assert(request);
    if (!request)
        return false;

    assert(!m_reading_parameter || is_test_harness());
    if (m_reading_parameter)
        return false; // REVIEW: Should it cancel the existing read and start a new one?

    assert(!m_edit->undo.m_grouping);
    if (m_edit->undo.m_grouping)
        return false;

    const auto max_length = min<uint32_t>(request->max_length, int16_max);
    if (request->initial_text.length() > max_length)
        return false;

    auto tables = std::make_shared<key_table_list>();
    if (!request->no_base_bindings)
    {
        if (m_parameter_base_bindings)
            tables->push_back(m_parameter_base_bindings);
        else
        {
            static const auto s_parameter_base_bindings = make_parameter_base_bindings();
            tables->push_back(s_parameter_base_bindings);
        }
    }
    if (request->bindings)
        tables->insert(tables->end(), request->bindings->begin(), request->bindings->end());

    if (!add_mode_internal(request, tables, "read-parameter"))
        return false;

    request->max_length = max_length;
    request->m_orig_buffer = std::move(m_buffer);
    request->m_orig_editing_state = std::move(m_edit);
    request->m_had_argument = has_numeric_argument();
    request->m_orig_argument = get_numeric_argument();
    m_reading_parameter = request;

    m_buffer.m_text = request->initial_text.c_str();
    m_buffer.m_selection.set_caret(0);
    m_buffer.m_max_length = max_length;
    inc_change_counter();

    m_edit = std::make_unique<editing_state>();
    m_display.override_input_presentation(request->prompt.c_str());

    clear_numeric_argument();
    set_overwrite_mode(get_overwrite_mode());
    clear_was_kill_command();

    force_redisplay();
    return true;
}

bool editor_context::accept_read_parameter(cstring& parameter)
{
    assert(m_reading_parameter || is_test_harness());
    if (!m_reading_parameter)
    {
        parameter.clear();
        return false;
    }

    parameter = std::move(m_buffer.m_text);
    end_mode(m_reading_parameter->get_handle(), false);
    return true;
}

void editor_context::cancel_read_parameter()
{
    assert(m_reading_parameter || is_test_harness());
    if (!m_reading_parameter)
        return;

    end_mode(m_reading_parameter->get_handle(), true);
}

void parameter_request::on_end(editor_context& ctx, bool)
{
    ctx.end_read_parameter();
}

void editor_context::end_read_parameter()
{
    assert(m_reading_parameter || is_test_harness());
    if (!m_reading_parameter)
        return;

    // Mark the request inactive before restoring argument bindings.
    // Keep its saved editing state alive locally through restoration.
    auto r = std::move(m_reading_parameter);

    m_buffer.m_selection = std::move(r->m_orig_buffer.m_selection);
    m_buffer.m_text = std::move(r->m_orig_buffer.m_text);
    m_buffer.m_max_length = r->m_orig_buffer.m_max_length;
    inc_change_counter();

    m_edit = std::move(r->m_orig_editing_state);
    m_display.override_input_presentation(nullptr);

    if (r->m_had_argument)
        set_numeric_argument(r->m_orig_argument);
    else
        clear_numeric_argument();
    set_overwrite_mode(get_overwrite_mode());
    clear_was_kill_command();

    apply_argument_bindings();
    force_redisplay();
}

bool editor_context::scroll_horizontally(int32_t columns, int32_t cursor_column, bool exclude_auto_scroll)
{
    const textpos_t old_left = get_left();
    textpos_t caret;
    if (!m_display.scroll_horizontally(columns, cursor_column, caret))
        return false;
    const bool changed = get_left() != old_left || caret != get_caret();
    set_caret(caret);
    if (exclude_auto_scroll)
        suppress_auto_horizontal_scroll();
    return changed;
}

bool editor_context::move_caret_vertically(int32_t rows, int32_t cursor_column, bool select)
{
    textpos_t caret;
    if (!m_display.get_pos_vertically(rows, cursor_column, caret))
        return false;
    const bool changed = caret != get_caret();
    if (select)
        set_selection(get_anchor(), caret);
    else
        set_caret(caret);
    return changed;
}

bool editor_context::get_pos_from_screen(uint32_t x, uint32_t y, textpos_t& pos, screen_scroll_info* scroll)
{
    return m_display.get_pos_from_screen(x, y, pos, scroll);
}

bool editor_context::set_caret_from_screen(uint32_t x, uint32_t y, uint32_t /*drag_scroll_chars*/, bool /*word_drag*/)
{
    textpos_t pos;
    if (!get_pos_from_screen(x, y, pos))
        return false;
    set_caret(pos);
    return true;
}

void editor_context::suppress_auto_horizontal_scroll()
{
    m_display.suppress_auto_horizontal_scroll(m_buffer.m_selection);
}

static size_t count_graphemes(const char* s, size_t len)
{
    size_t count = 0;
    wcwidth_iter iter(s, len);
    while (iter.next())
        ++count;
    return count;
}

void editor_context::clear_overwrite_input()
{
    m_edit->m_overwrite_input.clear();
    m_edit->m_overwrite_input_original_text.clear();
}

void editor_context::apply_message_text()
{
    if (has_numeric_argument() && (m_numflags & NUMFLAG_ARGUMENT_MODE))
    {
        static const char c_normal[] = "\x1b[m";
        cstring msg;
        msg.printf("(arg: %d) ", get_numeric_argument());
        m_display.set_message_text(msg.c_str());
    }
    else
    {
        m_display.set_message_text(m_edit->m_message_text.c_str());
    }
}

void editor_context::apply_argument_bindings()
{
    if (!m_reading_parameter && (m_numflags & NUMFLAG_ARGUMENT_MODE))
    {
        const bool uni = ((m_numflags & NUMFLAG_UNIVERSAL_MODE) &&
                          !(m_numflags & NUMFLAG_HAS_ARG_DIGITS) &&
                          m_sign_numeric_argument > 0);
        auto table = (uni ? get_universal_argument_key_table() : get_digit_argument_key_table());
        m_argument_bindings.remove();
        m_argument_bindings = add_bindings(std::move(table), binding_policy::fallback);
    }
    else
    {
        m_argument_bindings.remove();
    }
}

void editor_context::notify_input_changing(input_change change)
{
    if (m_callbacks && m_can_notify_input_changing && !m_reading_parameter)
        m_callbacks->on_input_changing(*this, change);
}

void editor_context::insert_raw_char(char c)
{
    notify_input_changing(input_change::edit);

    const bool merge = (uint8_t(c) & 0xc0) == 0x80;
    begin_undo_group(merge);

    m_buffer.m_selection.reset_word_anchor();

    elide_selected_text();

    inc_change_counter();

    if (m_buffer.m_text.length() < m_buffer.m_max_length)
    {
        if (m_buffer.m_selection.get_caret() == m_buffer.m_text.length())
        {
            m_buffer.m_text.append(&c, 1);
            m_buffer.m_selection.set_caret(textpos_t(m_buffer.m_text.length()));
        }
        else
        {
            cstring tmp;
            const int32_t insert_pos = m_buffer.m_selection.get_caret();
            tmp.set(m_buffer.m_text.c_str(), insert_pos);
            tmp.append(&c, 1);
            m_buffer.m_selection.set_caret(textpos_t(tmp.length()));
            tmp.append(m_buffer.m_text.c_str() + insert_pos, m_buffer.m_text.length() - insert_pos);
            m_buffer.m_text = std::move(tmp);
        }
    }

    end_undo_group();
}

void editor_context::insert_char(char c, bool overwrite)
{
    if (!c)
        return;

    if (!overwrite)
    {
        clear_overwrite_input();
        insert_raw_char(c);
        return;
    }

    // FUTURE:  The overwrite mode was added by AI, and it's becoming
    // increasingly clear that it's a bit jumbled and poorly factored.
    notify_input_changing(input_change::edit);
    const bool continuing = is_overwrite_input_continuing(c);
    if (continuing)
    {
        m_edit->m_overwrite_input.append(&c, 1);
        begin_undo_group(true);
        m_buffer.m_text.set(m_edit->m_overwrite_input_original_text);
        m_buffer.m_selection = m_edit->m_overwrite_input_original_selection;
    }
    else
    {
        clear_overwrite_input();
        m_edit->m_overwrite_input.append(&c, 1);
        m_edit->m_overwrite_input_original_text.set(m_buffer.m_text);
        m_edit->m_overwrite_input_original_selection = m_buffer.m_selection;
    }

    m_edit->m_replaying_overwrite_input = true;
    insert_text(m_edit->m_overwrite_input.c_str(), m_edit->m_overwrite_input.length(), true);
    m_edit->m_replaying_overwrite_input = false;

    if (continuing)
        end_undo_group();

    m_edit->m_overwrite_input_change_counter = m_buffer.m_change_counter;
    m_edit->m_overwrite_input_navigation_counter = m_buffer.m_selection.get_navigation_counter();
}

bool editor_context::is_overwrite_input_continuing(char c) const
{
    // Whether c continues composing the character most recently overwritten.
    if (m_edit->m_overwrite_input.empty() ||
        m_edit->m_overwrite_input_change_counter != m_buffer.m_change_counter ||
        m_edit->m_overwrite_input_navigation_counter != m_buffer.m_selection.get_navigation_counter() ||
        m_buffer.m_selection.has_selection())
        return false;

    cstring candidate(m_edit->m_overwrite_input);
    candidate.append(&c, 1);
    str_iter iter(candidate.c_str(), candidate.length());
    iter.next();
    return !iter.more();
}

bool editor_context::is_typed_undo_joinable(bool overwrite) const
{
    // Typed input can only join the tail entry if the preceding typed input
    // created it, nothing has changed the buffer since, the caret is still at
    // the end of the typed input, the input mode is the same, and there has
    // been no undo or redo since.
    const undo_join_state& join = m_edit->undo.m_join;
    return (join.m_entry &&
            join.m_entry == m_edit->undo.m_tail &&
            join.m_entry != m_edit->undo.m_head &&
            !m_edit->undo.m_current &&
            join.m_change_counter == m_buffer.m_change_counter &&
            join.m_end == m_buffer.m_selection.get_caret() &&
            !m_buffer.m_selection.has_selection() &&
            join.m_overwrite == overwrite);
}

void editor_context::insert_typed_text(const char* s, size_t len, bool overwrite)
{
    if (!len)
        return;

    // Typed input nested inside some other undo group (e.g. a repeated insert
    // due to a numeric argument) is part of that group, and doesn't join.
    if (!m_edit->undo.m_head || m_edit->undo.m_grouping)
    {
        if (len == 1)
            insert_char(s[0], overwrite);
        else
            insert_text(s, len, overwrite);
        return;
    }

    if (m_edit->undo.m_defer_init)
        init_undo();

    // A single byte that continues composing a character always merges, the
    // same as insert_raw_char() and insert_char() do on their own.  It
    // doesn't add to the number of typed characters.
    const bool continues = (len == 1 &&
                            (overwrite ?
                             is_overwrite_input_continuing(s[0]) :
                             (uint8_t(s[0]) & 0xc0) == 0x80));

    const bool joinable = is_typed_undo_joinable(overwrite);
    const double now = clock();
    bool join = false;
    if (continues)
    {
        join = joinable;
    }
    else if (joinable)
    {
        const undo_join_state& state = m_edit->undo.m_join;
        const double elapsed = (now >= 0 && state.m_time >= 0) ? now - state.m_time : 1.0;
        const textpos_t caret = m_buffer.m_selection.get_caret();
        const bool was_space = (caret > 0 && is_undo_join_space(m_buffer.m_text.c_str()[caret - 1]));
        const bool is_space = (len == 1 && is_undo_join_space(s[0]));
        join = can_join_typed_undo(elapsed, state.m_units, was_space, is_space);
    }

    begin_undo_group(join || continues);
    if (len == 1)
        insert_char(s[0], overwrite);
    else
        insert_text(s, len, overwrite);
    end_undo_group();

    undo_join_state& state = m_edit->undo.m_join;
    if (continues && !joinable)
    {
        // Merged into an entry that typed input didn't create.
        state.clear();
        return;
    }

    if (!join && !continues)
        state.m_units = 0;
    if (!continues)
        state.m_units += count_typed_units(s, len);
    state.m_entry = m_edit->undo.m_tail;
    state.m_change_counter = m_buffer.m_change_counter;
    state.m_end = m_buffer.m_selection.get_caret();
    state.m_time = now;
    state.m_overwrite = overwrite;
}

void editor_context::insert_text(const char* s, size_t available, bool overwrite)
{
    available = min<size_t>(int16_max, resolve_auto_length(available, s));
    if (!available)
        return;

    // insert_char() notifies before replaying overwrite input.
    if (!m_edit->m_replaying_overwrite_input)
    {
        notify_input_changing(input_change::edit);
        clear_overwrite_input();
    }

    begin_undo_group();

    m_buffer.m_selection.reset_word_anchor();

    const bool had_selection = m_buffer.m_selection.has_selection();
    const textpos_t replace_begin = had_selection ? m_buffer.m_selection.get_sel_begin() : m_buffer.m_selection.get_caret();
    const textpos_t selection_end = had_selection ? m_buffer.m_selection.get_sel_end() : replace_begin;

    cstring base;
    base.append(m_buffer.m_text.c_str(), replace_begin);
    base.append(m_buffer.m_text.c_str() + selection_end, m_buffer.m_text.length() - selection_end);

    textpos_t replace_end = replace_begin;
    size_t accepted = 0;
    const textpos_t context_begin = backward_one_grapheme(base.c_str(), base.length(), replace_begin);
    cstring context(base.c_str() + context_begin, replace_begin - context_begin);
    size_t context_graphemes = count_graphemes(context.c_str(), context.length());

    wcwidth_iter iter(s, static_cast<textpos_t>(available));
    while (iter.next())
    {
        const size_t source_length = iter.character_length();
        const size_t old_context_graphemes = context_graphemes;
        context.append(s + accepted, source_length);
        context_graphemes = count_graphemes(context.c_str(), context.length());

        textpos_t candidate_end = replace_end;
        if (overwrite && !had_selection && s[accepted] != '\n')
        {
            size_t contributed = (context_graphemes > old_context_graphemes) ?
                                 context_graphemes - old_context_graphemes : 0;
            while (contributed-- && size_t(candidate_end) < base.length() && base.c_str()[candidate_end] != '\n')
                candidate_end = forward_one_grapheme(base.c_str(), base.length(), candidate_end);
        }

        const size_t candidate_length = base.length() - (candidate_end - replace_begin) + accepted + source_length;
        if (candidate_length > m_buffer.m_max_length)
        {
            context.set_length(context.length() - source_length);
            context_graphemes = old_context_graphemes;
            break;
        }

        accepted += source_length;
        replace_end = candidate_end;
    }

    inc_change_counter();

    cstring tmp;
    tmp.append(base.c_str(), replace_begin);
    tmp.append(s, accepted);
    m_buffer.m_selection.set_caret(textpos_t(tmp.length()));
    tmp.append(base.c_str() + replace_end, base.length() - replace_end);
    m_buffer.m_text = std::move(tmp);

    end_undo_group();
}

void editor_context::remove_text(const textpos_t _begin, textpos_t end)
{
    const auto begin = min(max(_begin, 0), textpos_t(m_buffer.m_text.length()));
    if (end <= begin)
        end = -1;

    notify_input_changing(input_change::edit);

    begin_undo_group();

    m_buffer.m_selection.reset_word_anchor();

    inc_change_counter();

    if (end < 0 || size_t(end) >= m_buffer.m_text.length())
    {
        m_buffer.m_text.set_length(begin);
    }
    else
    {
        cstring tmp;
        tmp.append(m_buffer.m_text.c_str(), begin);
        tmp.append(m_buffer.m_text.c_str() + end, m_buffer.m_text.length() - end);
        m_buffer.m_text = std::move(tmp);
    }

    m_buffer.m_selection.set_caret(begin);

    end_undo_group();
}

bool editor_context::elide_selected_text()
{
    if (!m_buffer.m_selection.has_selection())
        return false;

    const textpos_t begin = m_buffer.m_selection.get_sel_begin();
    const textpos_t end = m_buffer.m_selection.get_sel_end();
    remove_text(begin, end);
    return true;
}

void editor_context::set_max_length(uint32_t m)
{
    // While reading a parameter, the max length applies to the original
    // buffer, which is restored when the parameter read ends.
    input_buffer& buffer = m_reading_parameter ? m_reading_parameter->m_orig_buffer : m_buffer;
    const uint32_t max_length = min<uint32_t>(m, int16_max);
    if (buffer.m_max_length != max_length)
    {
        buffer.m_max_length = max_length;
        if (&buffer == &m_buffer)
            m_display.invalidate();
    }
}

void editor_context::init_undo()
{
    clear_undo_internal();
    m_edit->undo.m_head = m_edit->undo.m_tail = new undo_entry;
    m_edit->undo.m_tail->m_id = next_undo_id();
    m_edit->undo.m_tail->m_text = m_buffer.m_text;
    m_edit->undo.m_tail->m_sel_before = m_buffer.m_selection;
    m_edit->undo.m_tail->m_sel_after = m_buffer.m_selection;
    m_edit->undo.m_tail->m_left = m_display.get_left();
    m_edit->undo.m_tail->m_top = m_display.get_top();
    m_edit->undo.m_defer_init = false;
}

void editor_context::clear_undo_internal()
{
    m_edit->undo.clear();
}

void editor_context::unlink_endo_entry(undo_entry* p)
{
    p->unlink(m_edit->undo.m_head, m_edit->undo.m_tail);
}

void editor_context::begin_undo_group()
{
    begin_undo_group(false);
}

void editor_context::begin_undo_group(bool merge)
{
    if (!m_edit->undo.m_head)
        return;

    assert(m_edit->undo.m_grouping >= 0);
    if (!m_edit->undo.m_grouping)
    {
        if (m_edit->undo.m_defer_init)
            init_undo();

        undo_entry* current = m_edit->undo.m_current ? m_edit->undo.m_current : m_edit->undo.m_tail;
        current->m_left = m_display.get_left();
        current->m_top = m_display.get_top();

        if (m_edit->undo.m_current)
        {
            // Keep current, discard everything after current.
            m_edit->undo.m_current = m_edit->undo.m_current->m_next;
            while (m_edit->undo.m_current)
            {
                undo_entry* del = m_edit->undo.m_current;
                m_edit->undo.m_current = m_edit->undo.m_current->m_next;
                unlink_endo_entry(del);
                delete del;
            }
            assert(!m_edit->undo.m_current);
        }

        if (!merge || m_edit->undo.m_tail == m_edit->undo.m_head)
        {
            undo_entry* p = new undo_entry;
            p->m_id = next_undo_id();
            p->m_sel_before = m_buffer.m_selection;
            p->m_left = m_display.get_left();
            p->m_top = m_display.get_top();
            p->link_at_tail(m_edit->undo.m_head, m_edit->undo.m_tail);
            assert(p == m_edit->undo.m_tail);
        }
    }
    ++m_edit->undo.m_grouping;
}

void editor_context::end_undo_group()
{
    if (!m_edit->undo.m_head)
        return;

    assert(m_edit->undo.m_grouping > 0);
    --m_edit->undo.m_grouping;
    if (!m_edit->undo.m_grouping)
    {
        m_edit->undo.m_tail->m_text.set(m_buffer.m_text);
        m_edit->undo.m_tail->m_sel_after = m_buffer.m_selection;
    }
}

bool editor_context::undo()
{
    assert(!m_edit->undo.m_grouping);
    if (m_edit->undo.m_grouping)
        return false;
    if (!m_edit->undo.m_head)
        return false;

    if (!m_edit->undo.m_current)
        m_edit->undo.m_current = m_edit->undo.m_tail;
    m_edit->undo.m_current->m_left = m_display.get_left();
    m_edit->undo.m_current->m_top = m_display.get_top();
    undo_entry* p = m_edit->undo.m_current->m_prev;
    if (!p)
        return false;

    notify_input_changing(input_change::edit);
    inc_change_counter();
    m_edit->undo.m_join.clear();
    m_buffer.m_text.set(p->m_text);
    m_buffer.m_selection = m_edit->undo.m_current->m_sel_before;
    m_edit->undo.m_current = p;
    m_display.set_scroll_offsets(p->m_left, p->m_top);
    return true;
}

bool editor_context::undo_all()
{
    assert(!m_edit->undo.m_grouping);
    if (m_edit->undo.m_grouping)
        return false;
    if (!m_edit->undo.m_head)
        return false;

    undo_entry* current = m_edit->undo.m_current ? m_edit->undo.m_current : m_edit->undo.m_tail;
    if (current == m_edit->undo.m_head)
        return false;

    current->m_left = m_display.get_left();
    current->m_top = m_display.get_top();

    undo_entry* first = m_edit->undo.m_head->m_next;
    assert(first);

    notify_input_changing(input_change::edit);
    inc_change_counter();
    m_edit->undo.m_join.clear();
    m_buffer.m_text.set(m_edit->undo.m_head->m_text);
    m_buffer.m_selection = first->m_sel_before;
    m_edit->undo.m_current = m_edit->undo.m_head;
    m_display.set_scroll_offsets(m_edit->undo.m_head->m_left, m_edit->undo.m_head->m_top);
    return true;
}

bool editor_context::redo()
{
    assert(!m_edit->undo.m_grouping);
    if (m_edit->undo.m_grouping)
        return false;
    if (!m_edit->undo.m_tail)
        return false;

    if (!m_edit->undo.m_current || m_edit->undo.m_current == m_edit->undo.m_tail)
        return false;

    m_edit->undo.m_current->m_left = m_display.get_left();
    m_edit->undo.m_current->m_top = m_display.get_top();
    undo_entry* r = m_edit->undo.m_current->m_next;
    assert(r);

    notify_input_changing(input_change::edit);
    inc_change_counter();
    m_edit->undo.m_join.clear();
    m_buffer.m_text.set(r->m_text);
    m_buffer.m_selection = r->m_sel_after;

    m_edit->undo.m_current = r;
    m_display.set_scroll_offsets(r->m_left, r->m_top);
    return true;
}

undo_id editor_context::get_current_undo_id()
{
    if (m_edit->undo.m_grouping)
        return 0;

    // A deferred init would discard the entries, so do the init now.  The
    // buffer already holds the text the deferred init would snapshot.
    if (m_edit->undo.m_defer_init)
        init_undo();
    if (!m_edit->undo.m_head)
        return 0;

    const undo_entry* current = m_edit->undo.m_current ? m_edit->undo.m_current : m_edit->undo.m_tail;
    return current->m_id;
}

bool editor_context::merge_undo_since(undo_id id)
{
    assert(!m_edit->undo.m_grouping);
    if (!id || m_edit->undo.m_grouping || !m_edit->undo.m_head || m_edit->undo.m_defer_init)
        return false;

    // Find the entry with the id, searching only up to the current entry.
    undo_entry* const end = m_edit->undo.m_current ? m_edit->undo.m_current : m_edit->undo.m_tail;
    undo_entry* first = nullptr;
    for (undo_entry* p = m_edit->undo.m_head; p; p = p->m_next)
    {
        if (p->m_id == id)
        {
            first = p;
            break;
        }
        if (p == end)
            break;
    }
    if (!first)
        return false;

    // Nothing to merge unless at least two entries follow the entry.
    if (first == end || first->m_next == end)
        return true;

    // Keep the end entry, which already holds the final text, selection after,
    // and scroll offsets.  Give it the selection before of the first merged
    // entry, and delete the entries in between.
    undo_entry* const begin = first->m_next;
    end->m_sel_before = begin->m_sel_before;
    while (first->m_next != end)
    {
        undo_entry* del = first->m_next;
        unlink_endo_entry(del);
        delete del;
    }

    m_edit->undo.m_join.clear();
    return true;
}

undo_history editor_context::exchange_undo_history(undo_history&& incoming, const char* text, size_t len)
{
    notify_input_changing(input_change::replace);

    undo_history& live = m_edit->undo;
    const int16_t grouping = live.m_grouping;

    // Finish the outgoing undo history:  remember the scroll offsets of its
    // current entry, and complete an open group's entry the same way
    // end_undo_group() does when the outermost group ends.
    if (live.m_head)
    {
        undo_entry* current = live.m_current ? live.m_current : live.m_tail;
        current->m_left = m_display.get_left();
        current->m_top = m_display.get_top();
        if (grouping)
        {
            live.m_tail->m_text.set(m_buffer.m_text);
            live.m_tail->m_sel_after = m_buffer.m_selection;
        }
    }
    undo_history outgoing(std::move(live));
    outgoing.m_grouping = 0;

    live = std::move(incoming);
    live.m_grouping = 0;
    live.m_join.clear();

    // Replace the text.
    inc_change_counter();
    const cstring* current_text = live.get_current_text();
    if (current_text)
    {
        m_buffer.m_text.set(*current_text);
    }
    else
    {
        len = min<size_t>(m_buffer.m_max_length, resolve_auto_length(len, text ? text : ""));
        m_buffer.m_text.set(text ? text : "", len);
    }
    m_buffer.m_selection.set_caret(textpos_t(m_buffer.m_text.length()));
    m_buffer.m_selection.set_mark(0);
    m_buffer.m_selection.set_mark_active(false);
    clear_overwrite_input();

    if (current_text)
    {
        const undo_entry* current = live.m_current ? live.m_current : live.m_tail;
        m_display.set_scroll_offsets(current->m_left, current->m_top);
    }
    else
    {
        // Snapshot the new text now so the undo history has a head, but let
        // the next change take the initial snapshot again, after the caller
        // has finished positioning the caret.
        m_display.clear_scroll_offsets();
        init_undo();
        live.m_defer_init = true;
    }

    // Continue an open group in the incoming undo history.
    if (grouping)
    {
        begin_undo_group(false);
        live.m_grouping = grouping;
    }

    return outgoing;
}

void editor_context::transfer_text(cstring& out)
{
    cancel_modes();
    out = std::move(m_buffer.m_text);
    initialize();
}

const char* editor_context::get_error_message(int32_t index) const
{
    if (size_t(index) < m_error_messages.size())
        return m_error_messages[index].c_str();
    return nullptr;
}

resolved_binding editor_context::lookup_keyseq(lookup_mode mode, const char* keyseq, size_t len)
{
    len = resolve_auto_length(len, keyseq);

    binding_prober resolver(mode == root_bindings);
    resolver.add_target(weak_from_this());

    for (size_t i = 0; i < len; ++i)
    {
        auto resolved = resolver.step(uint8_t(keyseq[i]));
        if (resolved.ambiguous() && i + 1 == len)
            resolved = resolver.resolve_pending();

        switch (resolved.outcome)
        {
        case dispatch_outcome::more:
            break;
        case dispatch_outcome::match:
            // A shadow fallback or retry may have consumed only part of the
            // input.  A lookup must match the entire requested sequence.  A
            // resolved sequence is always a prefix of the input, so comparing
            // the length is sufficient.
            if (i + 1 == len && resolved.sequence.length() == len)
                return resolved;
            return {};
        default:
            return {};
        }
    }

    return {};
}

resolved_binding editor_context::lookup_command(lookup_mode mode, const char* name)
{
    // Later groups and tables have priority.  Let the resolver determine
    // whether a candidate is reachable through the active binding policies.
    const auto& groups = get_bindings();
    auto group = groups.rbegin();
    if (mode == root_bindings && group != groups.rend())
        group = std::prev(groups.rend());
    for (; group != groups.rend(); ++group)
    {
        const auto& tables = *group->tables;
        for (auto table = tables.rbegin(); table != tables.rend(); ++table)
        {
            for (const auto& binding : **table)
            {
                if (binding.pattern || !binding.target.is_func_name(name))
                    continue;

                auto resolved = lookup_keyseq(mode, binding.sequence.c_str(), binding.sequence.length());
                if (resolved.is_func_name(name))
                    return resolved;
            }
        }
    }

    return {};
}

int32_t editor_context::dispatch(const cstring& sequence, int32_t key, const binding_target* binding, const resolved_binding* resolved) noexcept
{
    int32_t ret = -1;

    if (!m_dispatching)
        clear_error_messages();

    rollback<int32_t> rb_dispatching(m_dispatching, m_dispatching + 1);
    rollback<bool> rb_exclusion(m_exclude_from_last_command, false);

    set_auto_clear_numeric_argument();
    clear_error_messages();

    const auto was_kill_command = get_was_kill_command();
    bool prefix_meta_dispatched = false;
    bool redirected = false;

    if (binding && *binding)
    {
        switch (binding->get_type())
        {
        case binding_type::func:
            {
                const char* const name = binding->get_text();
                if (m_callbacks && m_callbacks->on_dispatch(*this, name))
                    break;

                editor_command_func_t func = find_available_command(name);
                if (func)
                {
                    ret = func(*this, key, name, resolved);
                    prefix_meta_dispatched = (func == prefix_meta);
                    redirected = (func == do_lowercase_version);
                    if (!m_exclude_from_last_command)
                        set_last_command(name, func);
                }
                else
                {
                    ret = 0;
                    ding();
                }
            }
            break;

        default:
            assert("unexpected binding_type" == false);
            break;
        }
    }
    else
    {
        ding();
    }

    if (prefix_meta_dispatched)
    {
        set_auto_clear_numeric_argument(false);
        return ret;
    }

    // do_lowercase_version redirects to the lowercase key sequence's binding.
    // For a command (or no binding) a nested dispatch already did the
    // post-dispatch processing.  For a macro it pushed the macro text, which
    // matches resolved_binding::dispatch() for a macro binding.
    if (redirected)
        return ret;

    if (was_kill_command >= get_was_kill_command())
        clear_was_kill_command();

    if (m_numflags & NUMFLAG_AUTO_CLEAR)
        clear_numeric_argument();

    if (m_edit->m_auto_deactivate_mark)
        set_mark_active(false);
    else
        m_edit->m_auto_deactivate_mark = true;

    return ret;
}

void editor_context::on_binding_fallback(const binding_handle& handle_crossed) noexcept
{
    if (m_argument_bindings &&
        handle_crossed == m_argument_bindings &&
        (m_numflags & NUMFLAG_ARGUMENT_MODE))
    {
        m_numflags &= ~NUMFLAG_ARGUMENT_MODE;
        apply_argument_bindings();
        apply_message_text();
        if (m_callbacks)
            m_callbacks->do_display(*this);
        else
            display();
    }
    else
    {
        // A contextual mode owns its fallback boundary.  Hold a reference,
        // since the mode may end itself.
        for (size_t i = m_modes.size(); i-- > 0;)
            if (m_modes[i]->m_handle == handle_crossed)
            {
                const auto mode = m_modes[i];
                mode->on_fallback(*this);
                return;
            }

        if (m_callbacks)
            m_callbacks->on_binding_fallback(*this, handle_crossed);
    }
}

void editor_context::report_error(const char* msg) noexcept
{
    if (m_error_messages.size() >= 8)
        m_error_messages.resize(8 - 1);
    m_error_messages.insert(m_error_messages.begin(), msg);
}

#ifdef DEBUG
void editor_context::dump_undo_stack()
{
    puts("");
    for (undo_entry* p = m_edit->undo.m_head; p; p = p->m_next)
    {
        cstring tag;
        if (p == m_edit->undo.m_head) tag.append("H");
        if (p == m_edit->undo.m_tail) tag.append("T");
        if (p == m_edit->undo.m_current) tag.append("C");
        printf("%s\tcaret %u/%u, anchor %u/%u, text '%s'\n", tag.c_str(), p->m_sel_before.get_caret(), p->m_sel_after.get_caret(), p->m_sel_before.get_anchor(), p->m_sel_after.get_anchor(), p->m_text.c_str());
    }
    printf("----\n");
}
#endif

} // namespace tib
