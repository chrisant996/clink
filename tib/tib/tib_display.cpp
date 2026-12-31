// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

// vim: set et ts=4 sw=4 cino={0s:

#include "pch.h"
#include "maybe_windows.h"
#include "tib_base.h"
#include "tib_buffer.h"
#include "tib_terminal.h"
#include "tib_termcap.h"
#include "tib_display.h"
#include "tib_context.h"
#include "wcwidth.h"
#include <assert.h>

namespace tib {

#ifdef DEBUG
bool g_can_optimize_display_lines = true;
#endif

static bool s_show_statistics = false;

constexpr uint16_t c_right_text_padding = 2;
constexpr textpos_t c_padding_row_offset = int32_max;

const border_definition c_light_border =
{
    u8"┌",  u8"─",  u8"┐",
    u8"│",          u8"│",
    u8"└",  u8"─",  u8"┘",
};

bool owned_border_definition::is_valid() const
{
    if (has_left() && left_2 && m_left_width != m_left_2_width)
        return false;
    if (has_right() && right_2 && m_right_width != m_right_2_width)
        return false;
    return true;
}

static int8_t measure_border_string(const char* s) noexcept
{
    if (!s || !*s)
        return 0;
    return int8_t(min<uint32_t>(cell_count(s), INT8_MAX));
}

void owned_border_definition::measure_widths() noexcept
{
    m_top_left_width = measure_border_string(top_left);
    m_top_width = measure_border_string(top);
    m_top_right_width = measure_border_string(top_right);
    m_left_width = measure_border_string(left);
    m_right_width = measure_border_string(right);
    m_bottom_left_width = measure_border_string(bottom_left);
    m_bottom_width = measure_border_string(bottom);
    m_bottom_right_width = measure_border_string(bottom_right);
    m_left_2_width = measure_border_string(left_2);
    m_right_2_width = measure_border_string(right_2);
}

int8_t owned_border_definition::get_left_column_width() const
{
    const int8_t width = get_left_width();
    if (!width || !left_2)
        return width;
    return max(width, get_left_2_width());
}

int8_t owned_border_definition::get_right_column_width() const
{
    const int8_t width = get_right_width();
    if (!width || !right_2)
        return width;
    return max(width, get_right_2_width());
}

static void free_border_strings(border_definition& b) noexcept
{
    free(const_cast<char*>(b.top_left));
    free(const_cast<char*>(b.top));
    free(const_cast<char*>(b.top_right));
    free(const_cast<char*>(b.left));
    free(const_cast<char*>(b.right));
    free(const_cast<char*>(b.bottom_left));
    free(const_cast<char*>(b.bottom));
    free(const_cast<char*>(b.bottom_right));
    free(const_cast<char*>(b.left_2));
    free(const_cast<char*>(b.right_2));
}

owned_border_definition::~owned_border_definition() noexcept
{
    free_border_strings(*this);
}

static const char* copy_border_string(const char* s) noexcept
{
    if (!s)
        return nullptr;
    const size_t len = strlen(s);
    char* p = static_cast<char*>(malloc(len + 1));
    if (!p)
        return nullptr;
    memcpy(p, s, len + 1);
    return p;
}

owned_border_definition& owned_border_definition::operator=(const border_definition& other) noexcept
{
    if (this == &other)
        return *this;

    // Copy everything before freeing anything, in case other's strings point
    // into this.
    border_definition copy = other;
    copy.top_left = copy_border_string(other.top_left);
    copy.top = copy_border_string(other.top);
    copy.top_right = copy_border_string(other.top_right);
    copy.left = copy_border_string(other.left);
    copy.right = copy_border_string(other.right);
    copy.bottom_left = copy_border_string(other.bottom_left);
    copy.bottom = copy_border_string(other.bottom);
    copy.bottom_right = copy_border_string(other.bottom_right);
    copy.left_2 = copy_border_string(other.left_2);
    copy.right_2 = copy_border_string(other.right_2);

    free_border_strings(*this);
    border_definition::operator=(copy);
    measure_widths();

    return *this;
}

void show_display_manager_statistics(bool show)
{
    s_show_statistics = show;
}

struct stat_coll
{
    size_t total = 0;
    size_t action = 0;
    size_t nop = 0;
    size_t row_total = 0;
    size_t row_action = 0;
    size_t row_nop = 0;
    size_t addl_total = 0;
    size_t addl_action = 0;
    size_t addl_nop = 0;
    size_t error = 0;
};

static stat_coll s_build;
static stat_coll s_display;

static void display_statistics()
{
    assert(s_show_statistics);
    assert(s_build.total == s_build.action + s_build.nop + s_build.error);
    assert(s_display.total == s_display.action + s_display.nop + s_display.error);
    assert(s_display.row_total == s_display.row_action + s_display.row_nop);
    assert(s_display.addl_total == s_display.addl_action + s_display.addl_nop);

    cstring s;
    s.append("\x1b[s\x1b[H\x1b[0;48;2;80;0;80;97m\x1b[K");
    s.printf("build:    %u total, %u action, %u nop, %u row total, %u addl total, %u errors",
             s_build.total, s_build.action, s_build.nop, s_build.row_total, s_build.addl_total, s_build.error);
    s.append("\r\n\x1b[K");
    s.printf("display:  %u total, %u action, %u nop, %u errors",
             s_display.total, s_display.action, s_display.nop, s_display.error);
    s.append("\r\n\x1b[K");
    s.printf("   rows:  %u total, %u action, %u nop  /  addl:  %u total, %u action, %u nop",
             s_display.row_total, s_display.row_action, s_display.row_nop,
             s_display.addl_total, s_display.addl_action, s_display.addl_nop);
    s.append("\x1b[m\x1b[u");
    term_out(s.c_str(), s.length());
}

#define DISPLAY_STATISTICS() do { if (s_show_statistics) display_statistics(); } while (false)

static textpos_t back_up_by_amount(textpos_t pos, const char* s, size_t len, size_t backup)
{
    while (pos > 0 && backup)
    {
        uint16_t width;
        const textpos_t prev = backward_one_grapheme(s, len, pos, &width);
        if (backup < width)
            break;
        pos = prev;
        backup -= width;
    }
    return pos;
}

static int16_t get_horiz_scrolled_width(uint16_t width, uint16_t replaced_width)
{
    if (width < replaced_width)
        return width;
    return width - replaced_width + c_horz_scroll_indicator_chars;
}

void text_and_width::clear()
{
    m_text.clear();
    m_width = 0;
}

bool text_and_width::set(const char* text)
{
    return set_with_width(text, uint16_t(min<uint32_t>(cell_count(text), int16_max)));
}

bool text_and_width::set_with_width(const char* text, uint16_t width)
{
    const bool has_text = (text && *text);
    if (!has_text && !length())
        return false;
    if (has_text && length() && m_text == text && m_width == width)
        return false;
    m_text = text;
    m_width = width;
    assert(width == cell_count(m_text.c_str()));
    return true;
}

bool text_and_width::set(cstring&& text)
{
    return set_with_width(std::move(text), uint16_t(min<uint32_t>(cell_count(text.c_str()), int16_max)));
}

bool text_and_width::set_with_width(cstring&& text, uint16_t width)
{
    if (!text.length() && !length())
        return false;
    if (text.length() && length() && m_text == text && m_width == width)
        return false;
    m_text = std::move(text);
    m_width = width;
    assert(width == cell_count(m_text.c_str()));
    return true;
}

bool text_and_width::operator==(const text_and_width& other) const
{
    if (length() != other.length())
        return false;
    if (m_width != other.m_width)
        return false;
    if (!m_text.equals(other.m_text))
        return false;
    return true;
}

bool additional_display_line::operator==(const additional_display_line& other) const noexcept
{
    return width == other.width && bounded == other.bounded && text == other.text;
}

display_line::display_line(uint16_t x1)
: m_x1(x1)
, m_x2(x1)
{
    assert(m_x1);
}

void display_line::append(const char* p, uint32_t len, uint32_t width, char face)
{
    assert(len != c_auto_length);
    m_text.append(p, len);
    const size_t faces_len = m_faces.length();
    memset(m_faces.reserve(faces_len + len) + faces_len, face, len);
    m_faces.set_length(faces_len + len);

    this->m_x2 += width;
}

// When reserve_last_column is true, the marker's displaced area also covers
// the last column, and nothing is written there.  Writing the last column of
// the terminal can scroll the terminal.
void display_line::calculate_multiline_scroll_marker(uint16_t max_width, bool reserve_last_column)
{
    assert(!m_trail_scroller_width_displaced);
    assert(!m_trail_scroller_len_displayed);

    while (width() < max_width)
        append(" ", 1, 1, FACE_DEFAULT);

    // NOTE: max width should always be at least 8.
    if (width() > c_horz_scroll_indicator_chars)
    {
        const uint32_t num = c_horz_scroll_indicator_chars;
        const uint32_t reserve = reserve_last_column ? 1 : 0;
        uint32_t width_displaced = 0;
        uint32_t len_displaced = 0;
        uint32_t pos = uint32_t(m_text.length());
        while (pos > 0 && width_displaced < num + reserve)
        {
            uint16_t wc;
            const uint32_t new_pos = backward_one_grapheme(m_text.c_str(), m_text.length(), pos, &wc);
            width_displaced += wc;
            len_displaced += (pos - new_pos);
            pos = new_pos;
        }

        m_trail_scroller_width_displaced = width_displaced;
        m_trail_scroller_len_displayed = len_displaced;
        m_trail_scroller_reserve = (width_displaced >= num + reserve) ? reserve : 0;
    }
}

void display_lines::clear()
{
    m_top = 0;
    m_pos = 0;
    m_anchor = 0;
    m_left = 0;
    m_change_counter = 0;

    m_lines.clear();
    m_rows.clear();
    m_right_text.clear();
    m_right_text_row = -1;
    m_additional_lines.clear();
    m_cursor = { -1, -1 };

    m_inner_offset = { 0, 0 };
    m_extent = { 0, 0 };
    m_phantom_last_row = false;
}

void display_lines::apply_scroll_markers(int16_t x_extent, int32_t y_extent, int32_t total_rows, bool reserve_last_column)
{
    // NOTE:  Horizontal scroll markers work differently and are applied
    // separately.
    assert(!m_lines.empty());
    if (y_extent <= 1 || y_extent >= total_rows)
        return;

    const bool above = (m_top > 0);
    const bool below = (m_top + y_extent < total_rows);

    // Apply scroll marker to last row.  The caret's row is always visible and
    // is never a prompt-only row, so the last row is never a prompt-only row.
    if (below)
    {
        assert(m_rows.empty() || !m_rows.back().prompt_only);
        display_line& d = *m_lines.back();
        if (!d.m_trail_scroller_width_displaced && !d.m_trail_scroller_len_displayed)
            d.calculate_multiline_scroll_marker(x_extent, reserve_last_column);

        // NOTE: max width should always be at least 8.
        assert(d.width() > c_horz_scroll_indicator_chars);
        // if (d.width() > 2)
        if (d.m_trail_scroller_width_displaced && d.m_trail_scroller_len_displayed)
        {
            const uint32_t num = c_horz_scroll_indicator_chars;
            uint32_t width_displaced = d.m_trail_scroller_width_displaced;
            const uint32_t len_displaced = d.m_trail_scroller_len_displayed;

            d.m_text.set_length(d.m_text.length() - len_displaced);
            d.m_faces.set_length(d.m_faces.length() - len_displaced);
            d.m_x2 -= width_displaced;

            for (uint32_t i = num; i--;)
            {
                d.append(">", 1, 1, FACE_SCROLLER);
                --width_displaced;
            }
            width_displaced -= d.m_trail_scroller_reserve;
            while (width_displaced--)
                d.append(" ", 1, 1, FACE_DEFAULT);
        }
    }

    // Apply scroll marker to first row.
    if (above)
    {
        display_line& d = *m_lines[0].get();

        if (d.m_lead.width())
        {
            // display_manager::apply_lead_scroll_marker() handles this,
            // because it needs the scroller color.
        }
        else if (!d.m_text.length())
        {
            for (uint32_t num = c_horz_scroll_indicator_chars; num--;)
                d.append("<", 1, 1, FACE_SCROLLER);
        }
        else
        {
            const uint32_t num = c_horz_scroll_indicator_chars;
            uint32_t width_displaced = 0;
            uint32_t len_displaced = 0;
            wcwidth_iter iter_top(d.m_text.c_str(), d.m_text.length());
            while (iter_top.next())
            {
                auto wc = iter_top.character_wcwidth_onectrl();
                auto bytes = iter_top.character_length();

                width_displaced += wc;
                len_displaced += bytes;

                if (width_displaced >= num && len_displaced >= num)
                    break;
            }

            // d.m_lead_scroller_width = c_horz_scroll_indicator_chars;

            for (uint32_t i = 0; i < num && i < d.m_text.length(); ++i)
            {
                assert(width_displaced);
                assert(len_displaced);

                d.m_text.set_at(i, '<');
                d.m_faces.set_at(i, FACE_SCROLLER);
                --width_displaced;
                --len_displaced;
            }

            if (len_displaced > 0)
            {
                d.m_text.delete_range(num, len_displaced);
                d.m_faces.delete_range(num, len_displaced);
            }
            while (width_displaced-- > 0)
                d.append(" ", 1, 1, FACE_DEFAULT);
        }
    }
}

display_manager::display_manager()
{
    m_term_size = get_terminal_size();
}

void display_manager::init_layout(const layout_info* layout)
{
    m_layout = layout;
    m_displayed.clear();
    m_presentation.m_top = 0;
    invalidate();
    invalidate_border();
}

void display_manager::init_buffer(const input_buffer* buffer)
{
    m_buffer = buffer;
    m_presentation.m_top = 0;
    invalidate();
}

void display_manager::init_style(const style_info* style)
{
    m_style = style;
    force_redisplay();
    invalidate_border();
}

void display_manager::init_callbacks(editor_callbacks* callbacks)
{
    m_callbacks = callbacks;
    invalidate();
}

void display_manager::set_origin(int32_t x, int32_t y)
{
    assert(x != 0);
    assert(y != 0);
    m_origin.x = (x == uint32_t(-1)) ? 1 : x;
    m_origin.y = y;
    m_deepest_row = 0;
    m_displayed.clear();
    invalidate();
    invalidate_border();
}

std::shared_ptr<const color_table> display_manager::get_color_table() const
{
    return m_colors;
}

void display_manager::set_color_table(std::shared_ptr<const color_table> colors)
{
    m_colors = colors;
    force_redisplay();
    invalidate_border();
}

static const char* strip_line_breaks(const char* s, cstring& out)
{
    if (!s || !strpbrk(s, "\r\n"))
        return s;

    out.clear();
    while (*s)
    {
        if (*s != '\r' && *s != '\n')
            out.append_char(*s);
        ++s;
    }
    return out.c_str();
}

void display_manager::set_left_text(const char* left)
{
    cstring tmp;
    left = strip_line_breaks(left, tmp);

    auto& presentation = m_saved_input_presentation ? *m_saved_input_presentation : m_presentation;
    if (presentation.m_left_text.set(left))
    {
        if (m_saved_input_presentation)
            update_override_left_text();
        m_hwheel_exclusion = false;
        invalidate();
    }
}

void display_manager::set_right_text(const char* right)
{
    cstring tmp;
    right = strip_line_breaks(right, tmp);

    auto& presentation = m_saved_input_presentation ? *m_saved_input_presentation : m_presentation;
    if (presentation.m_right_text.set(right) && !m_saved_input_presentation)
        invalidate();
}

void display_manager::set_suggestion_text(const char* suggestion, size_t len)
{
    if (!m_presentation.m_suggestion_text.equals(suggestion, len) &&
        m_presentation.m_suggestion_text.set(suggestion, len))
    {
        invalidate();
        assert(!strpbrk(m_presentation.m_suggestion_text.c_str(), "\r\n"));
    }
}

void display_manager::set_usage_text(const char* usage)
{
    if (m_presentation.m_usage_text.set(usage))
    {
        invalidate();
        assert(!strpbrk(m_presentation.m_usage_text.c_str(), "\r\n"));
    }
}

void display_manager::set_message_text(const char* message)
{
    if (m_presentation.m_message_text.set(message))
    {
        m_hwheel_exclusion = false;
        invalidate();
        assert(!strpbrk(m_presentation.m_message_text.c_str(), "\r\n"));
    }
}

void display_manager::set_additional_lines(const std::vector<additional_display_line>& lines)
{
    m_presentation.m_additional_lines = lines;
    // TODO: assert that no lines contain \r\n characters.
}

void display_manager::clear_additional_lines()
{
    m_presentation.m_additional_lines.clear();
}

void display_manager::override_input_presentation(const char* override_prompt) noexcept
{
    if (override_prompt)
    {
        assert(!m_saved_input_presentation);
        if (!m_saved_input_presentation)
        {
            m_override_prompt.set(override_prompt);
            m_saved_input_presentation = std::make_unique<input_presentation>(std::move(m_presentation));
            m_presentation = input_presentation();
            update_override_left_text();
        }
    }
    else
    {
        if (!m_saved_input_presentation)
            return;
        m_presentation = std::move(*m_saved_input_presentation);
        m_saved_input_presentation.reset();
        m_override_prompt.clear();
    }
    m_hwheel_exclusion = false;
    force_redisplay();
}

void display_manager::update_override_left_text()
{
    const auto& left = m_saved_input_presentation->m_left_text;
    cstring text;
    text.set(left.c_str());
    m_colors->append_color(text, color_element::base, color_element::message);
    text.append(m_override_prompt.c_str());
    m_colors->append_color(text, color_element::base);
    m_presentation.m_left_text.set_with_width(std::move(text), left.width() + m_override_prompt.width());
}

coord display_manager::get_effective_max_size(bool omit_scroll_markers)
{
    assert(m_layout);
    if (!m_layout)
    {
nope:
        return { 0, 0 };
    }

    const owned_border_definition* b = m_style ? m_style->border.get() : nullptr;
    const uint16_t b_left_width = b->get_left_column_width();
    const uint16_t b_right_width = b->get_right_column_width();
    const uint16_t extra_border_width = b_left_width + b_right_width;
    const uint16_t b_height = !!b->has_top() + !!b->has_bottom();

    // The input rows, borders, and additional lines must all fit within the
    // terminal height; otherwise displaying them scrolls the terminal and the
    // top rows can't be reached anymore.  Keep at least one input row.
    int32_t term_height = m_term_size.y;
#ifdef _WIN32
    // When the terminal wraps immediately, writing the last column of the
    // last row scrolls the terminal.  Leave a spare row so that such a scroll
    // doesn't push the top of the display off the screen.
    if (term_wraps_immediately() && term_height > 1)
        --term_height;
#endif
    const int32_t addl_height = int32_t(m_presentation.m_additional_lines.size());
    const int32_t avail_height = max<int32_t>(term_height - b_height - addl_height,
                                              min<int32_t>(term_height - b_height, 1));

    coord max_size;
    max_size.x = m_layout->max_width;
    max_size.y = clamp<int32_t>(m_layout->max_height, 0, avail_height);
    if (m_origin.x + max_size.x + extra_border_width > m_term_size.x)
    {
        if (m_term_size.x <= m_origin.x + extra_border_width)
            goto nope;
        max_size.x = m_term_size.x - (m_origin.x + extra_border_width - 1);
        if (max_size.x < 8)
            goto nope;
    }
    if (max_size.y <= 0)
        goto nope;

    if (omit_scroll_markers && max_size.y == 1 && m_style->horiz_scroll_markers)
        max_size.x = (max_size.x > c_horz_scroll_indicator_chars) ? max_size.x - c_horz_scroll_indicator_chars : 0;

    assert(max_size.x >= 0);
    assert(max_size.y >= 0);
    return max_size;
}

coord display_manager::get_extent() const
{
    return m_displayed.m_extent;
}

coord display_manager::get_inner_extent() const
{
    const owned_border_definition* b = m_style ? m_style->border.get() : nullptr;
    const uint16_t b_left_width = b->get_left_column_width();
    const uint16_t b_right_width = b->get_right_column_width();
    const uint16_t extra_border_width = b_left_width + b_right_width;
    const uint16_t b_height = !!b->has_top() + !!b->has_bottom();

    coord inner_extent = m_displayed.m_extent;
    inner_extent.x -= extra_border_width;
    inner_extent.y -= b_height;
    inner_extent.y -= int32_t(m_displayed.m_additional_lines.size());
    assert(inner_extent.x >= 0);
    assert(inner_extent.y >= 0);
    return inner_extent;
}

displayed_row_counts display_manager::get_displayed_row_counts() const
{
    displayed_row_counts counts;
    if (!is_displayed())
        return counts;

    const int32_t line_count = int32_t(m_displayed.m_lines.size());
    counts.top_border = m_displayed.m_inner_offset.y;
    while (counts.left_text < line_count && m_displayed.m_rows[counts.left_text].prompt_only)
        ++counts.left_text;
    counts.phantom = !!m_displayed.m_phantom_last_row;
    counts.input = line_count - counts.left_text - counts.phantom;
    counts.additional_lines = int32_t(m_displayed.m_additional_lines.size());
    counts.bottom_border = m_displayed.m_extent.y - counts.top_border - line_count - counts.additional_lines;
    assert(counts.input >= 0);
    assert(counts.bottom_border >= 0);
    return counts;
}

int32_t display_manager::get_reflowed_cursor_row(int16_t new_width) const
{
    if (!is_displayed() || m_relative_cursor.y < 0)
        return 0;

    const int32_t old_width = m_term_size.x;
    if (new_width <= 0 || old_width <= 0 || new_width == old_width)
        return m_relative_cursor.y;

    const owned_border_definition* b = m_style ? m_style->border.get() : nullptr;
    const int32_t b_left_width = b->get_left_column_width();
    const int32_t b_right_width = b->get_right_column_width();

    // Rows are measured in columns from the terminal's first column.
    const int32_t origin_columns = max<int32_t>(m_origin.x, 1) - 1;
    const int32_t extent_x = m_displayed.m_extent.x;
    const int32_t inner_x = m_displayed.m_inner_offset.x;
    const int32_t inner_width = extent_x - b_left_width - b_right_width;
    const int32_t input_begin = m_displayed.m_inner_offset.y;
    const int32_t input_end = input_begin + int32_t(m_displayed.m_lines.size());
    const int32_t addl_begin = m_displayed.m_extent.y - int32_t(m_displayed.m_additional_lines.size());

    // A logical line is a row plus any rows it soft wraps into.  Rows are
    // measured in columns from the start of their logical line.
    int32_t rows = 0;
    int32_t line_start = 0;             // Columns before the current row.
    int32_t line_used = 0;              // Columns through the last non-blank cell.
    for (int32_t y = 0; y < m_relative_cursor.y; ++y)
    {
        // The row's columns through its last non-blank cell, and through its
        // last printed cell, counted from the terminal's first column.
        int32_t used = 0;
        int32_t reach = 0;
        int32_t column = 0;
        auto put = [&](const char* s, size_t len, int32_t width)
        {
            if (s)
            {
                int32_t x = column;
                ecma48_cell_iter iter(s, len);
                while (iter.next())
                {
                    if (iter.kind() != ecma48_kind::none || !iter.width())
                        continue;
                    if (iter.length() != 1 || *iter.pointer() != ' ')
                        used = max<int32_t>(used, x + iter.width());
                    x += iter.width();
                }
                reach = max<int32_t>(reach, x);
            }
            column += width;
        };

        if (y < addl_begin)
        {
            column = origin_columns;
            if (b && (y < input_begin || y >= input_end))
            {
                // Top or bottom border; see append_border().
                const bool top = (y < input_begin);
                const char* corner_left = top ? b->top_left : b->bottom_left;
                const char* fill = top ? b->top : b->bottom;
                const char* corner_right = top ? b->top_right : b->bottom_right;
                const int32_t corner_left_width = top ? b->get_top_left_width() : b->get_bottom_left_width();
                const int32_t fill_width = top ? b->get_top_width() : b->get_bottom_width();
                const int32_t corner_right_width = top ? b->get_top_right_width() : b->get_bottom_right_width();
                put(corner_left, c_auto_length, corner_left_width);
                if (fill_width > 0)
                {
                    for (int32_t i = extent_x - (corner_left_width + corner_right_width); i - fill_width >= 0; i -= fill_width)
                        put(fill, c_auto_length, fill_width);
                }
                put(corner_right, c_auto_length, corner_right_width);
            }
            else if (y >= input_begin && y < input_end)
            {
                const int32_t index = y - input_begin;
                const display_line& line = *m_displayed.m_lines[index];

                // Left border; see append_border().
                if (b_left_width)
                {
                    const bool use_2 = (b->left_2 && index > 0);
                    put(use_2 ? b->left_2 : b->left, c_auto_length, 0);
                }

                // Text.
                column = origin_columns + inner_x;
                put(line.m_lead.c_str(), line.m_lead.length(), line.m_lead.width());
                put(line.m_text.c_str(), line.m_text.length(), line.width() - line.m_lead.width());

                // Right text.
                if (index == m_displayed.m_right_text_row && m_displayed.m_right_text.width())
                {
                    const text_and_width& right = m_displayed.m_right_text;
                    column = origin_columns + inner_x + inner_width - right.width();
                    put(right.c_str(), right.length(), right.width());
                }

                // Right border; see append_border().
                if (b_right_width)
                {
                    const bool use_2 = (b->right_2 && index > 0);
                    const int32_t width = use_2 ? b->get_right_2_width() : b->get_right_width();
                    column = origin_columns + extent_x - width;
                    put(use_2 ? b->right_2 : b->right, c_auto_length, width);
                }
            }
        }
        else if (y < m_displayed.m_extent.y)
        {
            // Additional lines are printed only if they fit.
            const additional_display_line& line = m_displayed.m_additional_lines[y - addl_begin];
            column = line.bounded ? origin_columns : 0;
            if (line.width <= (line.bounded ? extent_x : old_width))
                put(line.text.c_str(), line.text.length(), line.width);
        }

        if (used)
            line_used = line_start + used;

        // A row that reaches the right edge is soft wrapped into the next
        // row, so the logical line continues.  Rows above the cursor are
        // never the display's last row, so none of them ends with a CR
        // instead of a soft wrap (see detect_pending_wrap()).
        if (reach >= old_width)
        {
            line_start += old_width;
            continue;
        }

        rows += max<int32_t>(1, (line_used + new_width - 1) / new_width);
        line_start = 0;
        line_used = 0;
    }

    // The cursor's row, within its logical line.
    const int32_t offset = line_start + origin_columns + m_relative_cursor.x;
    rows += max<int32_t>(offset, 0) / new_width;
    return rows;
}

void display_manager::clear_scroll_offsets()
{
    set_scroll_offsets(0, 0);
}

void display_manager::set_scroll_offsets(textpos_t left, uint32_t top)
{
    m_presentation.m_left = left;
    m_presentation.m_top = top;
    m_hwheel_exclusion = false;
}

bool display_manager::scroll_horizontally(int32_t columns, int32_t cursor_column, textpos_t& caret)
{
    if (!columns || get_effective_max_size().y != 1)
        return false;

    cursor_column -= m_displayed.m_inner_offset.x;

    const cstring& text = m_buffer->m_text;
    const textpos_t length = textpos_t(text.length());
    textpos_t left = m_presentation.m_left;
    uint32_t remaining = uint32_t(columns < 0 ? -columns : columns);

    if (columns > 0)
    {
        while (left < length && remaining)
        {
            uint16_t width;
            const textpos_t next = forward_one_grapheme(text.c_str(), text.length(), left, &width);
            if (next >= length || remaining < width)
                break;

            textpos_t test = next;
            uint32_t available = 0;
            if (m_style->horiz_scroll_markers)
            {
                test = forward_one_grapheme(text.c_str(), text.length(), test, nullptr);
                available = c_horz_scroll_indicator_chars;
            }
            while (test < length && available < uint32_t(max(cursor_column, 0)))
            {
                uint16_t test_width;
                test = forward_one_grapheme(text.c_str(), text.length(), test, &test_width);
                available += test_width;
            }
            if (available < uint32_t(max(cursor_column, 0)))
                break;

            left = next;
            remaining -= width;
        }
    }
    else
    {
        while (left > 0 && remaining)
        {
            uint16_t width;
            const textpos_t prev = backward_one_grapheme(text.c_str(), text.length(), left, &width);
            if (remaining < width)
                break;
            left = prev;
            remaining -= width;
        }
    }

    caret = left;
    uint32_t screen_column = 0;
    if (left && m_style->horiz_scroll_markers)
    {
        caret = forward_one_grapheme(text.c_str(), text.length(), left, nullptr);
        screen_column = c_horz_scroll_indicator_chars;
    }

    while (caret < length && screen_column < uint32_t(max(cursor_column, 0)))
    {
        uint16_t width;
        const textpos_t next = forward_one_grapheme(text.c_str(), text.length(), caret, &width);
        if (screen_column + width > uint32_t(cursor_column))
            break;
        caret = next;
        screen_column += width;
    }

    m_presentation.m_left = left;
    return true;
}

void display_manager::suppress_auto_horizontal_scroll(const selection_state& selection)
{
    if (get_effective_max_size().y != 1)
        return;

    m_hwheel_exclusion = true;
    m_hwheel_exclusion_left = m_presentation.m_left;
    m_hwheel_exclusion_caret = selection.get_caret();
    m_hwheel_exclusion_change_counter = m_buffer->m_change_counter;
}

bool display_manager::get_pos_vertically(int32_t rows, int32_t cursor_column, textpos_t& caret)
{
    const coord max_size = get_effective_max_size();
    if (!rows || max_size.y <= 1 || !m_displayed.m_change_counter)
        return false;

    // REVIEW: this seems more complicated and convoluted than necessary.

    // Rows of left text precede the first input row; the caret can't move
    // into them.
    std::vector<text_and_width> left_pieces;
    layout_left_text(max_size, left_pieces);
    const int32_t first_input_row = left_pieces.empty() ? 0 : int32_t(left_pieces.size() - 1);
    const uint16_t left_text_width = left_pieces.empty() ? 0 : left_pieces.back().width();

    const int32_t current_row = m_displayed.m_top + m_displayed.m_cursor.y;
    const int32_t wanted_row = max(current_row + rows, first_input_row);
    const cstring& text = m_buffer->m_text;
    display_row_start target = { 0, false };
    display_row_start last = target;
    int32_t row = first_input_row;
    uint16_t row_width = left_text_width;
    wcwidth_iter scan(text.c_str(), text.length());

    while (scan.more() && row < wanted_row)
    {
        scan.next();
        const char* const p = scan.character_pointer();
        const textpos_t offset = textpos_t(p - text.c_str());
        if (scan.character_wcwidth_signed() < 0)
        {
            if (*p == '\n')
            {
                last = { textpos_t(offset + scan.character_length()), false };
                ++row;
                row_width = 0;
                continue;
            }
            if (row_width + 1 > uint16_t(max_size.x))
            {
                last = { offset, false };
                ++row;
                row_width = 0;
                if (row >= wanted_row)
                    break;
            }
            ++row_width;
            if (row_width + 1 > uint16_t(max_size.x))
            {
                last = { offset, true };
                ++row;
                row_width = 0;
                if (row >= wanted_row)
                    break;
            }
            ++row_width;
        }
        else
        {
            const uint16_t width = scan.character_wcwidth_twoctrl();
            if (row_width + width > uint16_t(max_size.x))
            {
                last = { offset, false };
                ++row;
                row_width = 0;
                if (row >= wanted_row)
                    break;
            }
            row_width += width;
        }
    }

    target = last;
    if (row < wanted_row && row_width == uint16_t(max_size.x))
    {
        target = { textpos_t(text.length()), false };
        ++row;
    }

    cursor_column = max(cursor_column - m_displayed.m_inner_offset.x, 0);
    caret = target.offset;
    uint32_t screen_column = (wanted_row == first_input_row) ? left_text_width : 0;
    if (target.pending)
    {
        if (cursor_column)
        {
            caret = forward_one_grapheme(text.c_str(), text.length(), caret, nullptr);
            screen_column = 1;
        }
    }
    while (size_t(caret) < text.length() && screen_column < uint32_t(cursor_column))
    {
        wcwidth_iter iter(text.c_str() + caret, text.length() - caret);
        const char32_t c = iter.next();
        if (c == '\n')
            break;
        const uint32_t width = iter.character_wcwidth_twoctrl();
        if (screen_column + width > uint32_t(cursor_column))
            break;
        caret += iter.character_length();
        screen_column += width;
    }

    return true;
}

bool display_manager::get_pos_from_screen(uint32_t x, uint32_t y, textpos_t& pos, screen_scroll_info* scroll)
{
    if (!m_displayed.m_change_counter)
        return false;

    const owned_border_definition* const border = m_style ? m_style->border.get() : nullptr;
    int32_t screen_origin_x = m_origin.x;
    int32_t screen_origin_y = m_origin.y;
#ifdef _WIN32
    // The test terminal does not move the physical console cursor.  Use its
    // configured display origin instead of consulting the host console.
    if (!is_test_harness())
    {
        // BUGBUG: when the console wrapping is off and the console window is
        // narrower than the console buffer, the origin X is handled wrongly.
        CONSOLE_SCREEN_BUFFER_INFO csbi;
        if (!GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &csbi))
            return false;
#ifdef TIB_USE_MOUSE_BUFFER_COORDS
        screen_origin_x = csbi.dwCursorPosition.X + 1 - m_relative_cursor.x;
        screen_origin_y = csbi.dwCursorPosition.Y + 1 - m_relative_cursor.y;
#else
        screen_origin_x = csbi.dwCursorPosition.X - csbi.srWindow.Left + 1 - m_relative_cursor.x;
        screen_origin_y = csbi.dwCursorPosition.Y - csbi.srWindow.Top + 1 - m_relative_cursor.y;
#endif
    }
#endif
    if (screen_origin_y <= 0)
        return false;

    const int32_t left = screen_origin_x + m_displayed.m_inner_offset.x;
    const int32_t top = screen_origin_y + m_displayed.m_inner_offset.y;
    const int32_t width = m_displayed.m_extent.x - m_displayed.m_inner_offset.x - border->get_right_column_width();
    const int32_t height = m_displayed.m_extent.y - int32_t(m_displayed.m_additional_lines.size()) -
                           m_displayed.m_inner_offset.y - !!border->has_bottom();
    const bool multiline = get_effective_max_size().y > 1;
    int32_t column = int32_t(x) - left;
    int32_t row = int32_t(y) - top;

    if (scroll)
    {
        *scroll = {};
        if (multiline && (row < 0 || row >= height))
        {
            scroll->direction = row < 0 ? screen_scroll_direction::up : screen_scroll_direction::down;
            scroll->cursor_column = clamp(column, 0, width - 1) + m_displayed.m_inner_offset.x;
            const int32_t current_row = m_displayed.m_top + m_displayed.m_cursor.y;
            const int32_t target_row = row < 0 ? m_displayed.m_top - 1 : m_displayed.m_top + height;
            scroll->vertical_row_delta = target_row - current_row;
            return true;
        }
        if (!multiline)
        {
            row = 0;
            const bool over_left_indicator = m_presentation.m_left && m_style && m_style->horiz_scroll_markers &&
                                             column < c_horz_scroll_indicator_chars;
            if (column < 0 || over_left_indicator)
            {
                scroll->direction = screen_scroll_direction::left;
                scroll->cursor_column = m_displayed.m_inner_offset.x;
                return true;
            }

            const display_line* const line = m_displayed.m_lines.empty() ? nullptr : m_displayed.m_lines[0].get();
            const bool has_right_indicator = line && line->m_faces.length() &&
                                             line->m_faces.c_str()[line->m_faces.length() - 1] == FACE_SCROLLER;
            const bool over_right_indicator = has_right_indicator &&
                                              column >= width - c_horz_scroll_indicator_chars;
            if (column >= width || over_right_indicator)
            {
                scroll->direction = screen_scroll_direction::right;
                scroll->cursor_column = m_displayed.m_inner_offset.x + width - 1;
                return true;
            }
        }
    }

    // A row that contains only left text has no input positions.  Clicking
    // its scroll marker scrolls up; clicking elsewhere in it goes to the
    // beginning of the input.
    if (row >= 0 && row < height && size_t(row) < m_displayed.m_rows.size() &&
        m_displayed.m_rows[row].prompt_only)
    {
        if (scroll && multiline && row == 0 && m_displayed.m_top > 0 && column < c_horz_scroll_indicator_chars)
        {
            scroll->direction = screen_scroll_direction::up;
            scroll->cursor_column = m_displayed.m_inner_offset.x;
            scroll->vertical_row_delta = -(m_displayed.m_top + m_displayed.m_cursor.y);
            return true;
        }
        if (column < 0 || column >= width)
            return false;
        pos = 0;
        return true;
    }

    if (scroll && multiline && row == 0 && m_displayed.m_top > 0 && column < 0)
        column = 0;
    else if (scroll && multiline && row == height - 1 && column >= width &&
             !m_displayed.m_lines.empty() && m_displayed.m_lines.back()->m_trail_scroller_width_displaced)
        column = width - 1;

    if (column < 0 || column >= width || row < 0 || row >= height || size_t(row) >= m_displayed.m_rows.size())
        return false;

    const cstring& text = m_buffer->m_text;
    const display_row_start& start = m_displayed.m_rows[row];

    // If the row contains no input text, return the end of the input text.
    if (start.offset == c_padding_row_offset || start.virtual_text || size_t(start.offset) >= text.length())
    {
        pos = textpos_t(text.length());
        return true;
    }

    pos = start.offset;
    uint32_t screen_column = 0;

    if (const uint16_t lead_width = m_displayed.m_lines[row]->m_lead.width())
    {
        screen_column = lead_width;
        if (uint32_t(column) < screen_column)
            return true;
    }

    if (start.pending)
    {
        if (!column)
            return true;
        pos = forward_one_grapheme(text.c_str(), text.length(), pos);
        screen_column = 1;
    }
    else if (m_presentation.m_left && m_style && m_style->horiz_scroll_markers)
    {
        if (column < c_horz_scroll_indicator_chars)
            return true;
        pos = forward_one_grapheme(text.c_str(), text.length(), pos);
        screen_column = c_horz_scroll_indicator_chars;
    }

    while (size_t(pos) < text.length() && screen_column <= uint32_t(column))
    {
        wcwidth_iter iter(text.c_str() + pos, text.length() - pos);
        const char32_t c = iter.next();
        if (c == '\n' && multiline)
            break;

        const uint32_t char_width = iter.character_wcwidth_twoctrl();
        if (screen_column + char_width > uint32_t(column) || screen_column + char_width > uint32_t(width))
            break;

        pos += iter.character_length();
        screen_column += char_width;
    }

    return true;
}

void display_manager::ensure_left()
{
    // REVIEW: this smells overly complicated; I suspect that Codex may have
    // made a mess of this method and it might be worth manually rewriting it.

    const coord max_size = get_effective_max_size(true/*omit_scroll_markers*/);
    if (max_size.y != 1)
    {
        m_presentation.m_left = 0;
        return;
    }

    const selection_state& selection = m_buffer->m_selection;
    bool suppress_auto_scroll = false;
    if (m_hwheel_exclusion)
    {
        if (m_presentation.m_left == m_hwheel_exclusion_left &&
            selection.get_caret() == m_hwheel_exclusion_caret &&
            m_buffer->m_change_counter == m_hwheel_exclusion_change_counter)
        {
            suppress_auto_scroll = true;
        }
        else
        {
            m_hwheel_exclusion = false;
        }
    }

    m_presentation.m_left = min(m_presentation.m_left, selection.get_caret());

    const coord full_max_size = get_effective_max_size();
    const uint16_t left_text_width = get_single_line_left_text_width(full_max_size);
    const cstring& text = m_buffer->m_text;

    // Auto-scroll horizontally backward.
    if (!suppress_auto_scroll)
    {
        const textpos_t backup_left = back_up_by_amount(selection.get_caret(), text.c_str(), selection.get_caret(), 4);
        if (m_presentation.m_left > backup_left)
            m_presentation.m_left = backup_left;
    }

    // Auto-scroll horizontally forward.
    const uint32_t caret_offset = uint32_t(selection.get_caret() - m_presentation.m_left);
    parse_graphemes(text.c_str() + m_presentation.m_left, text.length() - m_presentation.m_left, caret_offset, m_tmp_graphemes);

    int16_t width = 0;
    uint32_t line_width = left_text_width;
    for (const auto& g : m_tmp_graphemes)
    {
        line_width += g.width;
        if (g.index + g.length <= caret_offset)
            width += g.width;
    }
    const bool unscrolled_right_marker = line_width > uint32_t(full_max_size.x);

    for (auto g = m_tmp_graphemes.cbegin(); true; ++g)
    {
        const uint16_t current_left_text_width = m_presentation.m_left ? 0 : left_text_width;
        // Reserve the right marker when the unscrolled line needs one;
        // otherwise reserve only the terminal cell needed by the caret.
        const int16_t caret_max_width = (m_presentation.m_left || unscrolled_right_marker) ? max_size.x : full_max_size.x - 1;
        int16_t display_width = width;
        if (m_presentation.m_left && m_style->horiz_scroll_markers && g != m_tmp_graphemes.cend())
            display_width = get_horiz_scrolled_width(width, g->width);
        if (display_width + current_left_text_width < caret_max_width)
            break;

        assert(g != m_tmp_graphemes.cend());
        width -= g->width;
        m_presentation.m_left += g->length;
    }
    assert(selection.get_caret() >= m_presentation.m_left);
}

void display_manager::begin_new_display()
{
    memset(&s_build, 0, sizeof(s_build));
    memset(&s_display, 0, sizeof(s_display));
    m_displayed.clear();
    m_relative_cursor = { -1, 0 };
    m_deepest_row = 0;
    m_display_ended = false;
    force_redisplay();
    invalidate_border();
}

bool display_manager::is_displayed() const
{
    return is_initialized() && !m_display_ended && m_displayed.m_change_counter;
}

bool display_manager::display()
{
    ++s_display.total;
    m_any_output = false;

    assert(is_initialized());
    if (!is_initialized())
    {
        ++s_display.error;
        return false;
    }

    // Is there nothing to display?
    if (m_display_ended || !m_buffer->m_change_counter)
    {
        ++s_display.nop;
        return false;
    }

    // If origin not set yet, then pin it "here".
    if (m_origin.x <= 0)
    {
        m_origin.x = 1;
        m_origin.y = -1;
        m_relative_cursor = { -1, 0 };   // Cursor is relative to origin.
        m_deepest_row = 0;
    }

    // Update awareness of the terminal size.
    const coord term_size = get_terminal_size();
    if (m_term_size != term_size)
    {
        invalidate();
        invalidate_border();
        m_term_size = term_size;
    }

    ensure_left();

    // If only the caret has changed, then the cursor can simply be updated.
    if (try_update_caret_only())
    {
        ++s_display.nop;
        return false;
    }

    // Format content into display structures.
    display_lines tmp;
    if (!build(tmp))
    {
        ++s_display.nop;
        DISPLAY_STATISTICS();
        return false;   // Nothing changed since last display (or OOM error).
    }

    return display_internal(tmp);
}

void display_manager::force_redisplay()
{
    invalidate();
    m_force_redisplay = true;
}

void display_manager::reset_origin_row()
{
    // m_deepest_row is relative to the origin, so rows it covered might not
    // exist relative to the new origin, e.g. if they would fall past the new
    // bottom of the terminal.  Only the cursor's row is certain.
    m_deepest_row = max<int32_t>(m_relative_cursor.y, 0);

    // The screen no longer matches m_displayed, so no rows can be reused.
    force_redisplay();
}

void display_manager::print_text_with_faces(coord& cursor, const char* t, const char* f, size_t len)
{
    static const char c_hyperlink[] = "\x1b]8;;";
    static const char c_BEL[] = "\a";

    // Always output the color for the first face, even if it's FACE_EMPTY.
    bool first = true;
    char face = FACE_EMPTY;
    bool hyperlink = false;
    while (len > 0)
    {
        if (first || *f != face)
        {
            first = false;
            if (hyperlink)
            {
                output(c_hyperlink);
                output(c_BEL);
            }
            const char* uri = get_face_hyperlink(*f);
            hyperlink = (uri && *uri);
            if (hyperlink)
            {
                output(c_hyperlink);
                output(uri);
                output(c_BEL);
            }
            output_color(get_face_def(*f));
            face = *f;
        }

        wcwidth_iter iter(t, len);
        if (!iter.more())
            break;

        const char32_t c = iter.next();
        const uint32_t clen = iter.character_length();
        assert(clen <= len);

        if (c == 0xfffd)
            output(c_replacement_character);
        else
            output(iter.character_pointer(), clen);

        t += clen;
        f += clen;
        len -= clen;
        cursor.x += iter.character_wcwidth_twoctrl();
    }
    if (hyperlink)
    {
        output(c_hyperlink);
        output(c_BEL);
    }
}

bool display_manager::try_update_caret_only()
{
    if (m_invalidated ||
        m_force_redisplay ||
        !m_displayed.m_change_counter ||
        m_buffer->m_change_counter != m_displayed.m_change_counter ||
        m_displayed.m_anchor != m_displayed.m_pos ||
        m_presentation.m_left != m_displayed.m_left ||
        int32_t(m_presentation.m_top) != m_displayed.m_top ||
        m_presentation.m_additional_lines != m_displayed.m_additional_lines ||
        m_displayed.m_rows.empty())
        return false;

    const selection_state& selection = m_buffer->m_selection;
    const textpos_t caret = selection.get_caret();
    if (selection.has_selection() ||
        caret == m_displayed.m_pos)
        return false;

    const cstring& text = m_buffer->m_text;
    if (size_t(caret) > text.length())
        return false;

    // Calculate the row containing the caret.
    size_t row = 0;
    while (row + 1 < m_displayed.m_rows.size() &&
           !m_displayed.m_rows[row + 1].virtual_text &&
           m_displayed.m_rows[row + 1].offset <= caret)
        ++row;

    const display_row_start* start = &m_displayed.m_rows[row];
    if (caret < start->offset)
        return false;

    // A pending row begins with the second displayed cell of a control
    // character.  The caret at its byte offset belongs before the control
    // character, on the preceding row.
    if (start->pending && caret == start->offset)
    {
        if (!row)
            return false;
        start = &m_displayed.m_rows[--row];
    }

    const coord max_size = get_effective_max_size();
    if (max_size.x <= 0 || max_size.y <= 0)
        return false;
    const bool multiline = (max_size.y > 1);

    // A full build may scroll more left text into view when the caret moves
    // to the first input row.  Defer to it when rows above are hidden.
    if (m_displayed.m_top > 0 &&
        start->offset == 0 &&
        (row == 0 || m_displayed.m_rows[row - 1].prompt_only))
        return false;

    uint32_t column = m_displayed.m_lines[row]->m_lead.width();
    textpos_t pos = start->offset;
    if (start->pending)
    {
        pos = forward_one_grapheme(text.c_str(), text.length(), pos, nullptr);
        column = 1;
    }

    while (pos < caret)
    {
        uint16_t width;
        const textpos_t next = forward_one_grapheme(text.c_str(), text.length(), pos, &width);
        if (next <= pos)
            return false;
        if (next > caret)
            break;
        if (multiline && text.c_str()[pos] == '\n')
            return false;
        if (column + width > uint32_t(max_size.x))
            return false;
        column += width;
        pos = next;
    }

    if (!multiline && m_presentation.m_left && m_style->horiz_scroll_markers)
    {
        uint16_t replaced_width;
        forward_one_grapheme(text.c_str(), text.length(), m_presentation.m_left, &replaced_width);
        column = get_horiz_scrolled_width(uint16_t(column), replaced_width);
    }
    if (column >= uint32_t(max_size.x))
        return false;

    // A full build moves the viewport rather than putting the caret under a
    // multiline scroll marker.  Defer to it in those cases.
    if (multiline && m_displayed.m_top && !row && column < c_horz_scroll_indicator_chars)
        return false;
    if (multiline && row + 1 == m_displayed.m_rows.size())
    {
        const display_line& line = *m_displayed.m_lines[row];
        if (line.m_trail_scroller_width_displaced &&
            column >= uint32_t(line.width() + line.m_trail_scroller_reserve - line.m_trail_scroller_width_displaced))
            return false;
    }

    m_displayed.m_pos = caret;
    m_displayed.m_anchor = caret;
    m_displayed.m_cursor = { int32_t(column), int32_t(row) };

    init_horizpos_workaround();
    move_to_caret_position();
    return true;
}

bool display_manager::display_internal(display_lines& lines)
{
    bool any_updates = false;

    if (lines.m_erase)
    {
        assert(lines.m_lines.empty());
        assert(lines.m_additional_lines.empty());
        lines.m_extent.x = m_displayed.m_extent.x;
        lines.m_extent.y = 0;
    }

    const coord input_extent = { lines.m_extent.x, lines.m_extent.y - int32_t(lines.m_additional_lines.size()) };
    const coord displayed_input_extent = { m_displayed.m_extent.x, m_displayed.m_extent.y - int32_t(m_displayed.m_additional_lines.size()) };
    assert(input_extent.y >= 0);
    assert(displayed_input_extent.y >= 0);
    if (m_force_redisplay || input_extent != displayed_input_extent)
        m_border_dirty = true;

    init_horizpos_workaround();
    preserve_window_horiz_scroll_position preserve(m_horizpos_workaround);

    display_accumulator coalesce;

#ifdef _WIN32
    m_wraps_immediately = term_wraps_immediately();
    m_pending_wrap = false;
    m_pending_wrap_cr = false;
    m_pending_wrap_display = &lines;
    // FUTURE: force_wrap: if prompt text above the display_lines ends with a
    // pending wrap, then m_pending_wrap needs to be forced true here.
#endif

    coord cursor = m_relative_cursor;
    const coord term_size = m_term_size;
    const coord max_size = get_effective_max_size();

    if (cursor.x < 0 && cursor.y < 0)
        cursor = { -1, 0 };             // -1 forces move_to_column.

#ifdef _WIN32
    // If the display grows, its previous last row may have ended with a CR
    // instead of a soft wrap (see detect_pending_wrap()).  Redraw that row
    // completely, so that if it reaches the right edge it is soft wrapped
    // like the other rows.
    const int32_t redraw_row = (!m_wraps_immediately && lines.m_extent.y > m_displayed.m_extent.y) ?
                               m_displayed.m_extent.y - 1 - lines.m_inner_offset.y : -1;
#endif

    auto erase_row = [&](int16_t width)
    {
        if (width <= 0)
            return;
        if (m_origin.x + cursor.x + width - 1 >= term_size.x)
        {
            clr_to_eol(term_size.x - (m_origin.x + cursor.x) + 1);
        }
        else
        {
            output_spaces(width);
            cursor.x += width;
        }
    };

#ifdef DEBUG
    {
        tib::cstring v;
        if (tib::getenv("TIB_SHOW_INCREMENTAL_UPDATES", v) && !v.empty())
        {
            move_to_row(cursor, 0, 0);
            move_to_column(cursor, 0, 0);
            output("\x1b[J");
        }
    }
#endif

    // Draw border if needed.
    if (!lines.m_erase && m_style && m_style->border && m_border_dirty)
    {
        any_updates = true;
        move_to_row(cursor, 0, 0);
        move_to_column(cursor, 0, 0);
        append_border(input_extent);
    }
    m_border_dirty = false;

    // Display the lines.
    for (uint16_t i = 0; i < lines.m_lines.size(); ++i)
    {
        auto const& line = lines.m_lines[i];

        ++s_display.row_total;

#ifdef _WIN32
        const bool can_optimize = g_can_optimize_display_lines && !m_horizpos_workaround;
#else
        const bool can_optimize = g_can_optimize_display_lines;
#endif

        // Does the new line exactly match the previously displayed line?
        size_t begin = 0;
        size_t end = line->m_text.length();
        uint16_t begin_width = 0;
        bool reuse_lead = false;
        bool reuse_right_text = false;
        int16_t right_gap_dirty_width = int16_max;
        int16_t rest_dirty_width = int16_max;
#ifdef _WIN32
        const bool redraw = (int32_t(i) == redraw_row);
#else
        const bool redraw = false;
#endif
        if (!m_force_redisplay && !redraw && can_optimize && i < m_displayed.m_lines.size())
        {
            const auto& displayed = m_displayed.m_lines[i];
            const bool has_right_text = int32_t(i) == lines.m_right_text_row && lines.m_right_text.length();
            const bool had_right_text = int32_t(i) == m_displayed.m_right_text_row && m_displayed.m_right_text.length();
            reuse_lead = (line->m_lead == displayed->m_lead);
            reuse_right_text = (!has_right_text && !had_right_text) ||
                               (has_right_text && had_right_text && lines.m_right_text == m_displayed.m_right_text);
            if (input_extent.x == displayed_input_extent.x)
            {
                rest_dirty_width = (displayed->width() > line->width() ?
                                    displayed->width() - line->width() : 0);

                // If this row owns the effective right-aligned text, prepare to
                // clear any stale portion of the gap and text.
                if (had_right_text)
                {
                    if (m_displayed.m_right_text.width() <= lines.m_right_text.width())
                        right_gap_dirty_width = rest_dirty_width;

                    const auto consumed_width = (displayed->width() +
                                                 c_right_text_padding +
                                                 m_displayed.m_right_text.width());
                    if (consumed_width <= displayed_input_extent.x)
                        rest_dirty_width = max_size.x - line->width();
                }
            }
            if (displayed->m_x1 == line->m_x1)
            {
                // First do a simple memcmp comparison to check if the new
                // line exactly matches the previously displayed line.  The
                // grapheme comparison for a whole line is more than 3 orders
                // of magnitude slower than the memcmp comparison.
                if (reuse_lead &&
                    line->m_text.equals(displayed->m_text) &&
                    line->m_faces.equals(displayed->m_faces) &&
                    reuse_right_text)
                {
                    ++s_display.row_nop;
                    continue;
                }

                const size_t limit_forward_skip = min(displayed->m_text.length(), line->m_text.length());

                // Walk forward past a leading portion that exactly matches.
                size_t candidate_begin = 0;
                uint16_t candidate_width = 0;
                char face = FACE_EMPTY;
                bool hyperlink = false;
                const size_t displayed_length = displayed->m_text.length();
                while (reuse_lead && candidate_begin < limit_forward_skip)
                {
                    uint16_t width;
                    const size_t next = forward_one_grapheme(line->m_text.c_str(), end, uint32_t(candidate_begin), &width);
                    const size_t displayed_next = forward_one_grapheme(displayed->m_text.c_str(), displayed_length, uint32_t(candidate_begin));
                    const size_t length = next - candidate_begin;
                    if (next != displayed_next ||
                        memcmp(line->m_text.c_str() + candidate_begin, displayed->m_text.c_str() + candidate_begin, length) != 0 ||
                        memcmp(line->m_faces.c_str() + candidate_begin, displayed->m_faces.c_str() + candidate_begin, length) != 0)
                        break;

                    candidate_begin = next;
                    candidate_width += width;
                    if (face != line->m_faces.c_str()[next - 1])
                    {
                        face = line->m_faces.c_str()[next - 1];
                        hyperlink = get_face_hyperlink(face) != nullptr;
                    }
                    if (!hyperlink || next == end || line->m_faces.c_str()[next] != face)
                    {
                        begin = candidate_begin;
                        begin_width = candidate_width;
                    }
                }

                // Walk backward past a trailing portion that exactly matches.
                // REVIEW: Instead of giving up if the x2 columns differ, it
                // could walk backwards to find the greatest column less than
                // or equal to `displayed->m_x2` that is a grapheme boundary
                // for both `displayed` and `line`.  It could always print
                // everything starting from there, but it could also walk
                // backwards from there to find a shorter middle region to
                // update.  But is that really a common enough case to justify
                // the extra complexity and effort?
                // REVIEW: But if the text is the full terminal width, then it
                // could use ICH (CSI Ps @) and DCH (CSI Ps P) to shift
                // characters instead of printing the whole line.  I'm not
                // sure how much it really matters for performance, but it
                // could reduce the number of bytes printed to the terminal.
                if (displayed->m_x2 == line->m_x2)
                {
                    size_t candidate_end = end;
                    size_t displayed_end = displayed_length;
                    face = FACE_EMPTY;
                    hyperlink = false;
                    while (candidate_end > begin && displayed_end > candidate_begin)
                    {
                        const size_t previous = backward_one_grapheme(line->m_text.c_str(), line->m_text.length(), uint32_t(candidate_end));
                        const size_t displayed_previous = backward_one_grapheme(displayed->m_text.c_str(), displayed_length, uint32_t(displayed_end));
                        const size_t length = candidate_end - previous;
                        const size_t displayed_grapheme_length = displayed_end - displayed_previous;
                        if (length != displayed_grapheme_length ||
                            memcmp(line->m_text.c_str() + previous, displayed->m_text.c_str() + displayed_previous, length) != 0 ||
                            memcmp(line->m_faces.c_str() + previous, displayed->m_faces.c_str() + displayed_previous, length) != 0)
                            break;

                        candidate_end = previous;
                        displayed_end = displayed_previous;
                        if (face != line->m_faces.c_str()[previous])
                        {
                            face = line->m_faces.c_str()[previous];
                            hyperlink = get_face_hyperlink(face) != nullptr;
                        }
                        if (!hyperlink || !previous || line->m_faces.c_str()[previous - 1] != face)
                            end = candidate_end;
                    }
                }
            }
        }

        any_updates = true;

        // Move the cursor to the start of the text to display.
        move_to_row(cursor, i, lines.m_inner_offset.y);
        const uint16_t lead_width = line->m_lead.width();

        // The lead (part of the left text) is kept separate from the input
        // text because it may contain terminal escape sequences.
        // BUGBUG: when the console wrapping is off and the console window is
        // narrower than the console buffer, the origin X is handled wrongly.
        if (!reuse_lead && begin == 0 && line->m_lead.length())
        {
            move_to_column(cursor, 0, lines.m_inner_offset.x);
            output_lead(line->m_lead);
            cursor.x += lead_width;
        }
        else
        {
            move_to_column(cursor, begin_width + lead_width, lines.m_inner_offset.x);
        }

        // Display the text.
        print_text_with_faces(cursor, line->m_text.c_str() + begin, line->m_faces.c_str() + begin, end - begin);

        // Fill remaining width.
        if (line->width() < max_size.x)
        {
            const bool has_right_text =
                int32_t(i) == lines.m_right_text_row &&
                lines.m_right_text.width() &&
                line->width() + c_right_text_padding + lines.m_right_text.width() <= max_size.x;

            if (has_right_text)
            {
                // Clear gap without disturbing reusable right-aligned text.
                const int16_t gap_width = max_size.x - (line->width() + lines.m_right_text.width());
                const int16_t erase_width = min(gap_width, right_gap_dirty_width);
                if (erase_width > 0 || !reuse_right_text)
                    output_color(get_face_def(m_style ? m_style->empty_face : FACE_EMPTY));
                if (erase_width > 0)
                {
                    move_to_column(cursor, line->width(), lines.m_inner_offset.x);
                    erase_row(min(gap_width, right_gap_dirty_width));
                }
                if (!reuse_right_text)
                {
                    move_to_column(cursor, max_size.x - lines.m_right_text.width(), lines.m_inner_offset.x);
                    output(lines.m_right_text.c_str(), lines.m_right_text.length());
                    cursor.x += lines.m_right_text.width();
                }
            }
            else
            {
                // Clear stale text through the rest of the row.
                const int16_t rest_width = max_size.x - line->width();
                const int16_t erase_width = min(rest_width, rest_dirty_width);
                if (erase_width > 0)
                {
                    move_to_column(cursor, line->width(), lines.m_inner_offset.x);
                    output_color(get_face_def(m_style ? m_style->empty_face : FACE_EMPTY));
                    erase_row(erase_width);
                }
            }
        }

        ++s_display.row_action;

#ifdef _WIN32
        // Update cursor position and deal with autowrap.
        detect_pending_wrap(cursor);
#endif
    }

    // Display additional lines, comparing by terminal row rather than by
    // vector index so lines can be reused when the input height changes.
    const int32_t additional_begin = input_extent.y;
    const int32_t displayed_additional_begin = displayed_input_extent.y;
    for (size_t i = 0; i < lines.m_additional_lines.size(); ++i)
    {
        const int32_t row = additional_begin + int32_t(i);
        const additional_display_line& line = lines.m_additional_lines[i];

        ++s_display.addl_total;

        // If the displayed line ends up the same then skip displaying it.
        const additional_display_line* displayed = nullptr;
        if (row >= displayed_additional_begin && row < m_displayed.m_extent.y)
            displayed = &m_displayed.m_additional_lines[row - displayed_additional_begin];
        if (!m_force_redisplay)
        {
            const bool reuse_displayed_line = displayed && line == *displayed &&
                (!line.bounded || input_extent.x == displayed_input_extent.x);
            if (reuse_displayed_line)
            {
                ++s_display.addl_nop;
                continue;
            }
        }
        any_updates = true;

        // Move the cursor.  Be sure to restore the default color first,
        // otherwise if the terminal scrolls it will fill the new line with
        // the wrong color.
        output_color("");
        move_to_row(cursor, uint16_t(row), 0);
        const bool erased_unbounded_line = line.bounded && displayed && !displayed->bounded;
        if (erased_unbounded_line)
        {
            output(term_col(1));
            cursor.x = 1 - m_origin.x;
            clr_to_eol(term_size.x);
        }
        if (line.bounded)
        {
            move_to_column(cursor, 0, 0);
        }
        else
        {
            output(term_col(1));
            cursor.x = 1 - m_origin.x;
        }

        // Print the line text if it fits.
        const uint16_t max_width = (line.bounded) ? input_extent.x : term_size.x;
        const bool line_overflow = line.width > max_width;
        const uint16_t width = line_overflow ? 0 : line.width;
        if (!line_overflow)
        {
            output(line.text.c_str(), line.text.length());
            cursor.x += line.width;
        }

        // Pad/clear to the appropriate width.
        if (line.bounded)
        {
            if (!line_overflow || !erased_unbounded_line)
            {
                erase_row(input_extent.x - width);
            }
        }
        else if (line.width < term_size.x)
        {
            clr_to_eol(term_size.x - line.width);
        }

        ++s_display.addl_action;

#ifdef _WIN32
        // Update cursor position and deal with autowrap.
        detect_pending_wrap(cursor);
#endif
    }

    // Erase rows in m_displayed but not in lines.
    if (lines.m_extent.y < m_displayed.m_extent.y)
    {
        any_updates = true;
        erase_displayed_rows(cursor, lines.m_extent.y);
    }

    // Position cursor at the caret position.
    if (lines.m_erase)
        lines.m_cursor = { 0, 0 };
    move_to_row(cursor, lines.m_cursor.y, lines.m_inner_offset.y);
    move_to_column(cursor, lines.m_cursor.x, lines.m_inner_offset.x);

    // Don't emit this unless there was some other output.  This lets the
    // display_accumulator completely suppress operations that would consist
    // only of the Synchronize Output codes.  And this can also reduce the
    // logging spew if a host logging all output.
    if (m_any_output)
        output_color("");

#ifdef _WIN32
    assert(!m_pending_wrap);
    m_pending_wrap_display = nullptr;
#endif

    ++s_display.action;

    m_presentation.m_top = lines.m_top;
    m_displayed = std::move(lines);
    m_relative_cursor = cursor;
    m_invalidated = false;
    m_force_redisplay = false;

    DISPLAY_STATISTICS();
    return any_updates;
}

// Erases the rows of m_displayed from first_row through the end of the
// display, using the default color.
void display_manager::erase_displayed_rows(coord& cursor, int32_t first_row)
{
    if (first_row >= m_displayed.m_extent.y)
        return;

    const int32_t displayed_additional_begin = m_displayed.m_extent.y - int32_t(m_displayed.m_additional_lines.size());
    const int16_t width = m_displayed.m_extent.x;

    output_color("");
    for (int32_t i = first_row; i < m_displayed.m_extent.y; ++i)
    {
        move_to_row(cursor, int16_t(i), 0);
        const bool unbounded = i >= displayed_additional_begin &&
            !m_displayed.m_additional_lines[i - displayed_additional_begin].bounded;
        if (unbounded)
        {
            output(term_col(1));
            cursor.x = 1 - m_origin.x;
            output(term_erase_to_eol());
        }
        else
        {
            move_to_column(cursor, 0, 0);
            if (width <= 0)
                continue;
            if (m_origin.x + cursor.x + width - 1 >= m_term_size.x)
            {
                clr_to_eol(m_term_size.x - (m_origin.x + cursor.x) + 1);
            }
            else
            {
                output_spaces(width);
                cursor.x += width;
            }
        }
    }
}

void display_manager::erase_display()
{
    if (m_displayed.m_extent.y > 0)
    {
        display_lines tmp;
        tmp.m_erase = true;

        ++s_display.total;
        display_internal(tmp);
    }
}

void display_manager::end_display_lf()
{
    if (m_display_ended)
        return;

    // Finish what is already displayed; don't display anything new.
    if (is_displayed())
    {
        init_horizpos_workaround();
        preserve_window_horiz_scroll_position preserve(m_horizpos_workaround);
        display_accumulator coalesce;

        // The input ends before the additional lines.  A phantom row exists
        // only for the caret to land in, so the input ends before it, too.
        int32_t end_row = m_displayed.m_extent.y - int32_t(m_displayed.m_additional_lines.size());
        if (m_displayed.m_phantom_last_row)
            --end_row;

        // Erase the additional lines, and the phantom row since its
        // background color may have been painted.
        erase_displayed_rows(m_relative_cursor, end_row);

        // Move to the start of the last row of the input.
        if (end_row > 0)
            move_to_row(m_relative_cursor, int16_t(end_row - 1), 0);
        move_to_column(m_relative_cursor, (0 - m_origin.x), 0);
    }

    m_displayed.clear();
    m_relative_cursor = { -1, 0 };
    m_deepest_row = 0;
    m_origin = { -1, -1 };
    m_hwheel_exclusion = false;
#ifdef _WIN32
    m_pending_wrap = false;
    m_pending_wrap_cr = false;
    m_pending_wrap_display = nullptr;
#endif

    // Completed output belongs to the terminal until begin_new_display().
    m_display_ended = true;
    output("\n");
}

void display_manager::move_to_origin(bool force_left_edge)
{
    if (!is_displayed())
        return;

    const uint16_t x = force_left_edge ? (0 - m_origin.x) : 0;
    move_to_row(m_relative_cursor, 0, 0);
    move_to_column(m_relative_cursor, x, 0);
}

void display_manager::move_to_end_of_display(bool cr)
{
    if (!is_displayed())
        return;

    if (m_displayed.m_extent.y > 0)
        move_to_row(m_relative_cursor, m_displayed.m_extent.y - 1, 0);
    if (cr)
        move_to_column(m_relative_cursor, (0 - m_origin.x), 0);
}

void display_manager::move_to_caret_position(bool force_column)
{
    if (m_displayed.m_extent.y > 0)
    {
        move_to_row(m_relative_cursor, m_displayed.m_cursor.y, m_displayed.m_inner_offset.y);
        move_to_column(m_relative_cursor, m_displayed.m_cursor.x, m_displayed.m_inner_offset.x, force_column);
    }
}

void display_manager::move_to_row(coord& cursor, int16_t y, uint16_t inner_offset)
{
#ifdef _WIN32
    if (m_pending_wrap)
        finish_pending_wrap(cursor);
#endif

    y += inner_offset;

    m_deepest_row = max<int32_t>(m_deepest_row, cursor.y);

    if (y == cursor.y)
        return;

#ifdef _WIN32
    preserve_window_horiz_scroll_position preserve(m_horizpos_workaround);
#endif

    if (y < cursor.y)
    {
        if (m_origin.y > 0)
        {
            output(term_row_col(m_origin.y + y, 1));
            cursor.x = 1 - m_origin.x;
        }
        else
        {
            output(term_move_up(cursor.y - y));
        }
    }
    else if (y > cursor.y)
    {
        // An LF clears the soft wrap of the row it leaves, so CUD moves down
        // through rows that exist already.  Past the deepest row reached so
        // far, LF moves down, so that the terminal scrolls if needed.
        const int32_t existing = min<int32_t>(y, m_deepest_row) - cursor.y;
        if (existing > 0)
        {
            output("\r", 1);
            output(term_move_down(existing));
        }
        for (int32_t n = y - max<int32_t>(cursor.y, m_deepest_row); n > 0; --n)
            output("\r\n", 2);
        cursor.x = 1 - m_origin.x;
        // REVIEW: AI thinks making m_origin.y go negative is appropriate
        // when (m_origin.y > 0 && m_origin.y + cursor.y > m_term_size.y).
        // But I'm not convinced yet...
    }
    else
    {
        assert(false);
    }

    cursor.y = y;
    m_deepest_row = max<int32_t>(m_deepest_row, cursor.y);
}

void display_manager::move_to_column(coord& cursor, int16_t x, uint16_t inner_offset, bool force)
{
#ifdef _WIN32
    if (m_pending_wrap)
        finish_pending_wrap(cursor);
#endif

    x += inner_offset;

    if (x == cursor.x && !force)
        return;

    const uint16_t term_x = m_origin.x + x;

#ifdef _WIN32
    if (m_horizpos_workaround)
    {
        display_accumulator::flush();

        CONSOLE_SCREEN_BUFFER_INFO csbi;
        GetConsoleScreenBufferInfo(m_horizpos_workaround, &csbi);
        csbi.dwCursorPosition.X = term_x - 1;

        preserve_window_horiz_scroll_position preserve(m_horizpos_workaround);
        SetConsoleCursorPosition(m_horizpos_workaround, csbi.dwCursorPosition);
    }
    else
#endif _WIN32
    {
        if (term_x > 0)
            output(term_col(term_x));
        else
            output("\r");
    }

    cursor.x = x;
}

const char* display_manager::get_face_hyperlink(char face) const
{
    if (!(face == FACE_EMPTY) &&
        m_callbacks &&
        !(m_style && face == m_style->empty_face))
    {
        const char* uri = m_callbacks->get_face_hyperlink(face);
        if (uri && *uri)
            return uri;
    }
    return nullptr;
}

const char* display_manager::get_face_def(char face) const
{
    if (m_callbacks)
    {
        const auto def = m_callbacks->get_face_def(*m_buffer, face);
        if (def)
            return def;
    }

    switch (face)
    {
    case FACE_INPUT:        return m_colors->get_color(tib::color_element::input);
    case FACE_SELECTION:    return m_colors->get_color(tib::color_element::input_selection);
    case FACE_MARK:         return m_colors->get_color(tib::color_element::input_mark);
    case FACE_SCROLLER:     return m_colors->get_color(tib::color_element::input_scroller);
    case FACE_SUGGESTION:   return m_colors->get_color(tib::color_element::suggestion);
    }

    return m_colors->get_color(tib::color_element::base);
}

// Splits text into pieces no wider than max_width, breaking at grapheme
// boundaries.  Each piece after the first begins with the SGR and OSC 8 state
// carried over from the preceding pieces, and each piece closes any open OSC 8
// hyperlink.  If the last piece is exactly max_width wide, then an empty piece
// is added after it.
static void split_left_text(const char* text, size_t len, uint16_t max_width, std::vector<text_and_width>& out)
{
    ecma48_carry carry;
    cstring piece;
    uint16_t width = 0;

    auto finish_piece = [&]()
    {
        carry.append_suffix(piece);
        out.emplace_back();
        out.back().set_with_width(std::move(piece), width);
        piece.clear();
        width = 0;
    };

    ecma48_cell_iter iter(text, len);
    while (iter.next())
    {
        if (iter.kind() != ecma48_kind::none)
        {
            piece.append(iter.pointer(), iter.length());
            carry.update(iter.pointer(), iter.length(), iter.kind());
            continue;
        }

        if (width && width + iter.width() > max_width)
        {
            finish_piece();
            carry.append_prefix(piece);
        }

        piece.append(iter.pointer(), iter.length());
        width += iter.width();
    }

    const bool full = (width >= max_width);
    finish_piece();
    if (full)
        out.emplace_back();
}

// Sets out to the tail end of text that fits within max_width.  If any of the
// text is omitted, the tail begins with the SGR and OSC 8 state carried over
// from the omitted part.
static void tail_left_text(const char* text, size_t len, uint16_t max_width, text_and_width& out)
{
    const uint32_t total = cell_count(text, len);
    if (total <= max_width)
    {
        out.set_with_width(cstring(text, len), uint16_t(total));
        return;
    }

    const uint32_t omit = total - max_width;
    uint32_t omitted = 0;
    ecma48_carry carry;
    cstring piece;

    ecma48_cell_iter iter(text, len);
    while (iter.next())
    {
        if (iter.kind() != ecma48_kind::none)
        {
            if (omitted < omit)
                carry.update(iter.pointer(), iter.length(), iter.kind());
            else
                piece.append(iter.pointer(), iter.length());
            continue;
        }

        if (omitted < omit)
        {
            omitted += iter.width();
            if (omitted >= omit)
            {
                carry.append_prefix(piece);
                // A wide grapheme split by the boundary becomes spaces.
                piece.append_spaces(omitted - omit);
            }
            continue;
        }

        piece.append(iter.pointer(), iter.length());
    }

    // Close any hyperlink opened by the omitted part or by the tail.
    ecma48_carry tail_carry;
    ecma48_cell_iter tail_iter(piece.c_str(), piece.length());
    while (tail_iter.next())
        tail_carry.update(tail_iter.pointer(), tail_iter.length(), tail_iter.kind());
    tail_carry.append_suffix(piece);

    out.set_with_width(std::move(piece), uint16_t(max_width));
}

void display_manager::layout_left_text(coord max_size, std::vector<text_and_width>& pieces) const
{
    pieces.clear();
    if (max_size.x <= 0 || max_size.y <= 0)
        return;

    // Message text replaces the left text.
    cstring message;
    const char* text;
    size_t len;
    if (m_presentation.m_message_text.length())
    {
        m_colors->append_color(message, color_element::base, color_element::message);
        message.append(m_presentation.m_message_text.c_str());
        text = message.c_str();
        len = message.length();
    }
    else if (m_presentation.m_left_text.length())
    {
        text = m_presentation.m_left_text.c_str();
        len = m_presentation.m_left_text.length();
    }
    else
    {
        return;
    }

    if (max_size.y > 1)
    {
        split_left_text(text, len, uint16_t(max_size.x), pieces);
    }
    else
    {
        // In single line mode, show the tail of the left text, leaving at
        // least half of the width available for the input.
        pieces.emplace_back();
        tail_left_text(text, len, uint16_t(max_size.x - max_size.x / 2), pieces.back());
    }
}

uint16_t display_manager::get_single_line_left_text_width(coord max_size) const
{
    std::vector<text_and_width> pieces;
    layout_left_text(max_size, pieces);
    return pieces.empty() ? 0 : pieces.back().width();
}

void display_manager::apply_lead_scroll_marker(display_line& line) const
{
    const text_and_width& lead = line.m_lead;
    const uint16_t num = c_horz_scroll_indicator_chars;

    // Replace the first cells of the lead with the scroll marker, keeping all
    // of the lead's escape sequences.
    cstring text;
    text.append_color(get_face_def(FACE_SCROLLER));
    text.append_char('<', num);
    text.append_color("");

    uint16_t skipped = 0;
    ecma48_cell_iter iter(lead.c_str(), lead.length());
    while (iter.next())
    {
        if (iter.kind() == ecma48_kind::none && skipped < num)
        {
            skipped += iter.width();
            // A wide grapheme split by the marker becomes spaces.
            if (skipped > num)
                text.append_spaces(skipped - num);
            continue;
        }
        text.append(iter.pointer(), iter.length());
    }

    const uint16_t width = max(lead.width(), num);
    line.m_x2 += width - lead.width();
    line.m_lead.set_with_width(std::move(text), width);
}

bool display_manager::build(display_lines& out)
{
    ++s_build.total;

    assert(is_initialized());
    if (!is_initialized())
    {
        ++s_build.error;
        return false;
    }

    // NOTE:  Terminal size change is noted inside get_effective_max_size()
    // inside editor_context::ensure_left() inside editor_context::display().
    // Waking immediately upon terminal resize requires a custom input hook,
    // but even the default input routine will at least allow redisplay the
    // next time some input becomes available.

    const uint32_t change_counter = m_buffer->m_change_counter;
    const selection_state& sel_state = m_buffer->m_selection;
    const textpos_t sel_begin = sel_state.get_sel_begin();
    const textpos_t sel_end = sel_state.get_sel_end();
    const textpos_t pos = sel_state.get_caret();
    const textpos_t anchor = sel_state.get_anchor();
    const textpos_t left = m_presentation.m_left;

    if (!m_invalidated &&
        change_counter == m_displayed.m_change_counter &&
        pos == m_displayed.m_pos &&
        anchor == m_displayed.m_anchor &&
        left == m_displayed.m_left &&
        m_presentation.m_additional_lines == m_displayed.m_additional_lines)
    {
        ++s_build.nop;
        return false;
    }

    const cstring& input = m_buffer->m_text;
    const size_t real_text_len = input.length();

    cstring faces;
    faces.append_char(FACE_INPUT, input.length());
    if (m_callbacks)
    {
        m_callbacks->provide_faces(*m_buffer, faces);

        assert(input.length() == faces.length());
        if (faces.length() < input.length())
            faces.append_spaces(input.length() - faces.length());
    }

    // Clip the suggestion the same way insert_text() clips input that would
    // exceed the max length.
    const cstring& suggestion = m_presentation.m_suggestion_text;
    size_t suggestion_len = 0;
    if (suggestion.length() && real_text_len < m_buffer->m_max_length)
    {
        const size_t available = m_buffer->m_max_length - real_text_len;
        wcwidth_iter iter(suggestion.c_str(), suggestion.length());
        while (iter.next())
        {
            const size_t clen = iter.character_length();
            if (suggestion_len + clen > available)
                break;
            suggestion_len += clen;
        }
    }

    // Render a copy of the input with the suggestion appended.
    cstring with_suggestion;
    if (suggestion_len)
    {
        with_suggestion.reserve(real_text_len + suggestion_len + 1);
        with_suggestion.append(input.c_str(), real_text_len);
        with_suggestion.append(suggestion.c_str(), suggestion_len);
        faces.append_char(FACE_SUGGESTION, suggestion_len);
    }
    const cstring& text = suggestion_len ? with_suggestion : input;

    // Overlay active mark color into faces.
    if (sel_state.is_mark_active())
    {
        const textpos_t mark = sel_state.get_mark();
        const textpos_t marked_begin = min(mark, pos);
        const textpos_t marked_end = max(mark, pos);
        memset(faces.reserve(0) + marked_begin, FACE_MARK, marked_end - marked_begin);
    }

    // Overlay selection color into faces.
    memset(faces.reserve(0) + sel_begin, FACE_SELECTION, sel_end - sel_begin);

    display_lines tmp;
    tmp.m_pos = pos;
    tmp.m_anchor = anchor;
    tmp.m_left = left;
    tmp.m_change_counter = change_counter;

    // Set up border.
    coord term_size = m_term_size;
    if (m_style && m_style->border)
    {
        const owned_border_definition& b = *m_style->border;
        const uint16_t b_height = !!b.has_top() + !!b.has_bottom();
        tmp.m_inner_offset.y = b.has_top() ? 1 : 0;
        tmp.m_inner_offset.x = b.get_left_column_width();
        tmp.m_extent.x += b.get_left_column_width() + b.get_right_column_width();
        tmp.m_extent.y += b_height;
        term_size.y -= b_height;
    }

    // Set up max height.
    const coord max_size = get_effective_max_size();
    const coord max_size_omit_scroll_markers = get_effective_max_size(true/*omit_scroll_markers*/);
    if (max_size.y < 1)
    {
        ++s_build.error;
        return false;
    }
    const bool multiline = (max_size.y > 1);
    assert(implies(multiline, !left));

    // Lay out the left text.  In multiline mode it wraps into rows that
    // precede the input, and its last piece shares the first input row.
    // REVIEW: should message be displayed regardless of left offset?
    std::vector<text_and_width> left_pieces;
    if (!left)
        layout_left_text(max_size, left_pieces);
    const int32_t first_input_row = left_pieces.empty() ? 0 : int32_t(left_pieces.size() - 1);
    const uint16_t left_text_width = left_pieces.empty() ? 0 : left_pieces.back().width();

    // Calculate row boundaries without allocating display_line strings.
    // Special cases:  (1) a control character can wrap between its '^' and
    // its second displayed byte, and (2) if the final row is full then an
    // extra phantom row is needed for the cursor to land in.
    std::vector<display_row_start> rows;
    for (int32_t i = 0; i < first_input_row; ++i)
        rows.push_back({ left, false, false, true/*prompt_only*/ });
    rows.push_back({ left, false });
    uint16_t row_width = left_text_width;
    int32_t y_extent = max_size.y;
    wcwidth_iter scan(text.c_str() + left, text.length() - left);
    const char* const cursor_ptr = text.c_str() + pos;
    while (scan.more())
    {
        scan.next();
        const char* const p = scan.character_pointer();
        const uint32_t clen = scan.character_length();
        const textpos_t offset = textpos_t(p - text.c_str());
        const bool cursor_in_character = (p <= cursor_ptr && cursor_ptr < p + clen);

        if (scan.character_wcwidth_signed() < 0)
        {
            if (cursor_in_character)
            {
                tmp.m_cursor.x = row_width;
                tmp.m_cursor.y = int16_t(rows.size() - 1);
            }

            // Newlines in multiline mode are literal line breaks.
            if (*p == '\n' && multiline)
            {
                rows.push_back({ textpos_t(offset + clen), false, size_t(offset) >= real_text_len });
                row_width = 0;
                continue;
            }

            // Otherwise control characters take two cells:  e.g. "^X".
            assert(clen == 1);
            if (row_width + 1 > uint16_t(max_size.x))
            {
                if (!multiline)
                    break;
                rows.push_back({ offset, false, size_t(offset) >= real_text_len });
                row_width = 0;
            }
            ++row_width;
            if (row_width + 1 > uint16_t(max_size.x))
            {
                if (!multiline)
                    break;
                rows.push_back({ offset, true, size_t(offset) >= real_text_len });
                row_width = 0;
            }
            ++row_width;
        }
        else
        {
            const uint16_t cwidth = scan.character_wcwidth_twoctrl();
            if (row_width + cwidth > uint16_t(max_size.x))
            {
                if (!multiline)
                    break;
                rows.push_back({ offset, false, size_t(offset) >= real_text_len });
                row_width = 0;
            }
            if (cursor_in_character)
            {
                tmp.m_cursor.x = row_width;
                tmp.m_cursor.y = int16_t(rows.size() - 1);
            }
            row_width += cwidth;
        }
    }

    // Determine cursor position.
    if (tmp.m_cursor.x < 0)
    {
        tmp.m_cursor.x = row_width;
        tmp.m_cursor.y = int16_t(rows.size() - 1);
    }
    if (!multiline && left && m_style->horiz_scroll_markers)
    {
        // The leading scroll marker replaces a whole grapheme, so account
        // for the difference between their displayed widths.
        wcwidth_iter iter(text.c_str() + left, text.length() - left);
        iter.next();
        const int16_t replaced_width = iter.character_wcwidth_twoctrl();
        tmp.m_cursor.x = get_horiz_scrolled_width(tmp.m_cursor.x, replaced_width);
    }
    if (tmp.m_cursor.x >= max_size.x)
    {
        assert(multiline);
        tmp.m_cursor.x = 0;
        ++tmp.m_cursor.y;
    }
    assert(implies(multiline, tmp.m_cursor.y >= 0));
    assert(implies(!multiline, tmp.m_cursor.y == 0));

    // In multiline mode, if the last line takes up the full width, then
    // there's a phantom blank line at the end.
    if (multiline && row_width == uint32_t(max_size.x))
    {
        rows.push_back({ textpos_t(text.length()), false, text.length() > real_text_len });
        row_width = 0;
        if (m_layout->variable_height && !m_style->border && m_presentation.m_additional_lines.empty())
            tmp.m_phantom_last_row = true;
    }
    assert(implies(!multiline, rows.size() == 1));

    // Usage text replaces ordinary right text and belongs to the final
    // logical input row.  If it cannot fit there, use one more input row
    // when the configured maximum height permits it.
    int32_t usage_text_row = -1;
    if (m_presentation.m_usage_text.length())
    {
        if (row_width + c_right_text_padding + m_presentation.m_usage_text.width() <= max_size.x)
        {
            usage_text_row = int32_t(rows.size() - 1);
            tmp.m_phantom_last_row = false;
        }
        else if (multiline &&
                 c_right_text_padding + m_presentation.m_usage_text.width() <= max_size.x &&
                 int32_t(rows.size()) < max_size.y)
        {
            rows.push_back({ textpos_t(text.length()), false, true });
            row_width = 0;
            usage_text_row = int32_t(rows.size() - 1);
            tmp.m_phantom_last_row = false;
        }
    }

    // Determine the height.
    const int32_t total_rows = int32_t(rows.size());
    if (m_layout->variable_height && y_extent > total_rows)
        y_extent = total_rows;
    assert(y_extent > 0);

    // Calculate the visible range before constructing its display lines.
    const int32_t min_top = max<int32_t>(tmp.m_cursor.y - (y_extent - 1), 0);
    const int32_t max_top = min<int32_t>(tmp.m_cursor.y, max<int32_t>(total_rows - y_extent, 0));
    tmp.m_top = clamp<int32_t>(m_presentation.m_top, min_top, max_top);

    // When the caret is on the first input row, show as much of the left
    // text above it as fits.
    if (tmp.m_cursor.y == first_input_row)
        tmp.m_top = min_top;

    // Lambda for building a display line.
    char pending = 0;
    bool expanding = false;
    auto build_row = [&](size_t index)
    {
        const display_row_start& start = rows[index];
        auto line = std::make_unique<display_line>(m_origin.x);
        wcwidth_iter iter(text.c_str() + start.offset, text.length() - start.offset);
        const char* face = faces.c_str() + start.offset;

        if (index < left_pieces.size())
        {
            line->m_lead = left_pieces[index];
            line->m_x2 += line->m_lead.width();
        }
        if (start.prompt_only)
            return line;

        if (start.pending)
        {
            iter.next();
            assert(iter.character_length() == 1);
            const char c = *iter.character_pointer();
            assert(uint8_t(c) < ' ' || uint8_t(c) == 0x7F);
            const char ctrl = (uint8_t(c) < ' ') ? c + '@' : '?';
            line->append(&ctrl, 1, 1, *face);
            face += iter.character_length();
        }

        if (left && m_style->horiz_scroll_markers)
        {
            // Skip the grapheme that the scroller replaces.
            iter.next();
            face += iter.character_length();

            // Append the scroller.
            for (uint16_t num = c_horz_scroll_indicator_chars; num--;)
                line->append("<", 1, 1, FACE_SCROLLER);
        }

        bool short_circuited = false;
        while (iter.more())
        {
            const char32_t c = iter.next();
            const char* p = iter.character_pointer();
            uint32_t clen = iter.character_length();
            uint32_t cwidth = iter.character_wcwidth_twoctrl();

            if (iter.character_wcwidth_signed() < 0)
            {
                if (*p == '\n' && multiline)
                {
                    face += clen;
                    break;
                }
                else
                {
                    assert(uint8_t(*p) < ' ' || uint8_t(*p) == 0x7F);
                    pending = (uint8_t(*p) < ' ') ? *p + '@' : '?';
                    expanding = true;
                    p = "^";
                    assert(clen == 1);
                    cwidth = 1;
                }
            }

again:
            if (!multiline)
            {
                if (line->width() + cwidth > uint32_t(max_size_omit_scroll_markers.x) &&
                    !(!expanding &&
                    !iter.more() &&
                    line->width() + cwidth <= uint32_t(max_size_omit_scroll_markers.x + c_horz_scroll_indicator_chars)))
                {
                    short_circuited = true;
                    break;
                }
            }
            else if (line->width() + cwidth > uint32_t(max_size.x))
            {
                break;
            }

            if (c == 0xfffd)
                line->append(c_replacement_character, c_replacement_character_length, cwidth, *face);
            else
                line->append(p, clen, cwidth, *face);

            if (expanding)
            {
                p = &pending;
                assert(clen == 1);
                assert(cwidth == 1);
                expanding = false;
                goto again;
            }

            face += clen;
        }

        if (!multiline) // Is inside the lambda because of short_circuited.
        {
            // Add horizontal scroll marker if needed.
            assert(tmp.m_lines.size() == 0);
            if (short_circuited || iter.more())
            {
                assert(!multiline);
                assert(int32_t(line->width()) < max_size.x);
                while (int32_t(line->width() + c_horz_scroll_indicator_chars) < max_size.x)
                    line->append(" ", 1, 1, FACE_DEFAULT);
                for (uint16_t num = c_horz_scroll_indicator_chars; num--;)
                    line->append(">", 1, 1, FACE_SCROLLER);
            }
        }
        return line;
    };

    // The bottom scroll marker must not write the last column of the last
    // line when that column is at the right edge of the terminal.  A bottom
    // border means the marker's row isn't the last line.  Additional lines
    // don't count, because they can come and go, and the marker's position
    // shouldn't move when they do.
    const bool has_bottom_border = (m_style && m_style->border && m_style->border->has_bottom());
    const bool reserve_last_column = (!has_bottom_border &&
                                      m_origin.x + tmp.m_inner_offset.x + max_size.x - 1 >= m_term_size.x);

    // Scroll vertically when cursor is on a multiline scroll marker.
    if (y_extent < total_rows)
    {
        if (tmp.m_top == tmp.m_cursor.y)
        {
            if (tmp.m_top > 0 && tmp.m_cursor.x < c_horz_scroll_indicator_chars)
                --tmp.m_top;
        }
        else if (tmp.m_top + y_extent - 1 == tmp.m_cursor.y &&
                 tmp.m_top + y_extent < total_rows)
        {
            // Must build a row to check precisely where the scroller is in
            // the row (it may not be at the very end, depending on grapheme
            // boundaries).
            auto bottom = build_row(tmp.m_top + y_extent - 1);
            bottom->calculate_multiline_scroll_marker(max_size.x, reserve_last_column);
            if (bottom->m_trail_scroller_width_displaced &&
                tmp.m_cursor.x >= bottom->width() - bottom->m_trail_scroller_width_displaced)
                ++tmp.m_top;
        }
    }
    else
    {
        tmp.m_top = 0;
    }

    // Build only the rows that will be visible.
    const int32_t end = min<int32_t>(tmp.m_top + y_extent, total_rows);
    if (end < total_rows)
        tmp.m_phantom_last_row = false;
    for (int32_t i = tmp.m_top; i < end; ++i)
    {
        tmp.m_lines.emplace_back(build_row(i));
        tmp.m_rows.emplace_back(rows[i]);
    }
    // Adjust the cursor to be relative to the origin.
    tmp.m_cursor.y -= tmp.m_top;

    // Apply scroll markers.
    tmp.apply_scroll_markers(max_size.x, y_extent, total_rows, reserve_last_column);
    if (y_extent > 1 && y_extent < total_rows && tmp.m_top > 0 && tmp.m_lines[0]->m_lead.width())
        apply_lead_scroll_marker(*tmp.m_lines[0]);

    // Record the effective right-aligned text in the built display snapshot.
    // Usage text supersedes ordinary right text and is attached only when its
    // target logical row is visible.  Without usage text, place right text on
    // the first displayed input row when it fits.
    if (m_presentation.m_usage_text.length())
    {
        if (usage_text_row >= tmp.m_top && usage_text_row < end)
        {
            tmp.m_right_text = m_presentation.m_usage_text;
            tmp.m_right_text_row = usage_text_row - tmp.m_top;
        }
    }
    else if (m_presentation.m_right_text.width())
    {
        size_t row = 0;
        while (row < tmp.m_rows.size() && tmp.m_rows[row].prompt_only)
            ++row;
        if (row < tmp.m_lines.size() &&
            tmp.m_lines[row]->width() + c_right_text_padding + m_presentation.m_right_text.width() <= max_size.x)
        {
            tmp.m_right_text = m_presentation.m_right_text;
            tmp.m_right_text_row = int32_t(row);
        }
    }

    // Handle fixed height mode.
    while (int32_t(tmp.m_lines.size()) < y_extent)
    {
        tmp.m_lines.emplace_back(std::move(std::make_unique<display_line>(m_origin.x)));
        tmp.m_rows.push_back({ c_padding_row_offset, false });
    }

    assert(implies(!multiline, !tmp.m_top));
    assert(implies(!multiline, y_extent == 1));
    assert(implies(!multiline, tmp.m_lines.size() == 1));

    tmp.m_extent.x += max_size.x;
    tmp.m_extent.y += y_extent;
    tmp.m_additional_lines = m_presentation.m_additional_lines;
    tmp.m_extent.y += int32_t(tmp.m_additional_lines.size());

    assert(tmp.m_cursor.y >= 0);
    assert(size_t(tmp.m_cursor.y) < tmp.m_lines.size());

    ++s_build.action;
    s_build.row_total += tmp.m_lines.size();

    out = std::move(tmp);
    return true;
}

void display_manager::append_border(coord extent)
{
    assert(is_initialized());
    assert(m_style);

    const owned_border_definition& b = *m_style->border;
#if 0
    assert(implies(!!m_style->border, b.is_valid()));
#endif

    const uint16_t b_left_width = b.get_left_column_width();
    const uint16_t b_right_width = b.get_right_column_width();
    const uint16_t extra_border_width = b_left_width + b_right_width;
    const uint16_t extra_border_height = b.has_top() + b.has_bottom();
    const coord max_size = get_effective_max_size();
    if (max_size.x <= 0 || max_size.y <= 0)
        return;
    assert(extent.x == max_size.x + extra_border_width);
    assert(max_size.y >= extent.y - extra_border_height);

    // When the right border ends at the terminal's right edge, finishing the
    // pending wrap soft wraps each border row into the next row.  The last
    // border row ends the border, and the cursor moves up from it
    // afterwards.  Finishing its pending wrap could scroll the terminal (when
    // the border ends at the bottom of the terminal), so instead a CR clears
    // the pending wrap.  When the terminal wraps immediately, it has already
    // wrapped, and finishing the pending wrap is still needed.
    const int32_t last_row = extent.y - 1;
    auto finish_border_wrap = [&](int32_t row)
    {
#ifdef _WIN32
        if (b_right_width && m_origin.x + extent.x - 1 == m_term_size.x)
        {
            if (row == last_row && !m_wraps_immediately)
            {
                output("\r");
                return false;
            }
            coord cursor = { extent.x, row };
            detect_pending_wrap(cursor);
            finish_pending_wrap(cursor);
            output_color(m_colors->get_color(color_element::border));
            return true;
        }
#endif
        return false;
    };

    bool wrapped = false;
    int32_t row = 0;
    output_color(m_colors->get_color(color_element::border));

    if (b.has_top())
    {
        output(term_col(m_origin.x));
        if (b.top_left)
            output(b.top_left);
        const int16_t top_width = b.get_top_width();
        for (int32_t i = extent.x - (b.get_top_left_width() + b.get_top_right_width()); i - top_width >= 0; i -= top_width)
            output(b.top);
        if (b.top_right)
            output(b.top_right);
        wrapped = finish_border_wrap(row);
    }

    bool first = true;
    for (uint32_t i = extent.y - extra_border_height; i--; first = false)
    {
        // Without a top border, the first row is the origin row, where the
        // cursor already is.
        if (!first || b.has_top())
        {
            // Finishing a pending wrap already advances to the next row.
            if (!wrapped)
                output("\r\n");
            ++row;
        }
        if (b_left_width)
        {
            const bool use_2 = (b.left_2 && !first);
            const uint16_t width = use_2 ? b.get_left_2_width() : b.get_left_width();
            output(term_col(m_origin.x));
            output(use_2 ? b.left_2 : b.left);
            if (width < b_left_width)
            {
                output_color(m_colors->get_color(color_element::border));
                output_spaces(b_left_width - width);
            }
        }
        if (b_right_width)
        {
            const bool use_2 = (b.right_2 && !first);
            const uint16_t width = use_2 ? b.get_right_2_width() : b.get_right_width();
            output(term_col(m_origin.x + extent.x - b_right_width));
            if (width < b_right_width)
            {
                output_color(m_colors->get_color(color_element::border));
                output_spaces(b_right_width - width);
            }
            output(use_2 ? b.right_2 : b.right);
        }
        wrapped = finish_border_wrap(row);
    }

    if (b.has_bottom())
    {
        if (!wrapped)
            output("\r\n");
        ++row;
        output(term_col(m_origin.x));
        if (b.bottom_left)
            output(b.bottom_left);
        const int16_t bottom_width = b.get_bottom_width();
        for (int32_t i = extent.x - (b.get_bottom_left_width() + b.get_bottom_right_width()); i - bottom_width >= 0; i -= bottom_width)
            output(b.bottom);
        if (b.bottom_right)
            output(b.bottom_right);
        wrapped = finish_border_wrap(row);
    }

    m_deepest_row = max<int32_t>(m_deepest_row, row + wrapped);

    // Return to the origin, where the caller expects the cursor to be.
    if (extent.y - 1 + wrapped > 0)
        output(term_move_up(extent.y - 1 + wrapped));
    output(term_col(m_origin.x));
}

void display_manager::output(const char* s, size_t len)
{
#ifdef _WIN32
    assert(!m_pending_wrap);
    m_pending_wrap = false;
#endif

    if (len)
    {
        term_out(s, len);
        m_any_output = true;
    }
}

void display_manager::outputf(const char* format, ...)
{
#ifdef _WIN32
    assert(!m_pending_wrap);
    m_pending_wrap = false;
#endif

    cstring s;

    va_list args;
    va_start(args, format);

    s.printfv(format, args);
    if (s.length())
    {
        term_out(s.c_str(), s.length());
        m_any_output = true;
    }

    va_end(args);
}

void display_manager::output_color(const char* sgr_params)
{
    // Printing VT color codes does not affect wrapping.
    cstring s;
    s.append_color(sgr_params);
    term_out(s.c_str(), s.length());
    m_any_output = true;
}

void display_manager::output_lead(const text_and_width& lead)
{
    // A lead may contain escape sequences, which assume the default colors
    // at the start of the lead.
    output_color("");
    output(lead.c_str(), lead.length());
}

void display_manager::output_spaces(size_t n)
{
#ifdef _WIN32
    assert(!m_pending_wrap);
    m_pending_wrap = false;
#endif

    if (n > 0)
    {
        cstring s;
        s.append_spaces(n);
        term_out(s.c_str(), s.length());
        m_any_output = true;
    }
}

bool display_manager::is_initialized() const
{
    return m_layout && m_buffer;
}

#ifdef _WIN32
void display_manager::init_horizpos_workaround()
{
    assert(is_initialized());

    m_horizpos_workaround = is_horizpos_workaround_needed();
}

void display_manager::detect_pending_wrap(coord& cursor)
{
    assert(is_initialized());

    // cursor.x identifies the next output column, so it advances one column
    // past the terminal width after the rightmost cell has been printed.
    if (m_origin.x + cursor.x > m_term_size.x)
    {
        // Finishing the pending wrap on the display's last row could scroll
        // the terminal (when the display ends at the bottom of the terminal),
        // so instead finish_pending_wrap() clears the pending wrap with a CR,
        // which leaves the cursor at the start of the row.  When the terminal
        // wraps immediately, it has already wrapped to the next row.
        cursor.x = 1 - m_origin.x;
        m_pending_wrap_cr = (!m_wraps_immediately &&
                             cursor.y + 1 >= m_pending_wrap_display->m_extent.y);
        if (!m_pending_wrap_cr)
            ++cursor.y;
        m_pending_wrap = true;
    }
    else
    {
        m_pending_wrap = false;
        m_pending_wrap_cr = false;
    }
}

void display_manager::finish_pending_wrap(coord& cursor)
{
    assert(is_initialized());

    // This finishes a pending wrap using a technique that works equally well
    // whether the terminal wraps immediately or defers the wrap.
    assert(m_pending_wrap);
    assert(m_pending_wrap_display);
    assert(cursor.x == 1 - m_origin.x);

    if (!m_pending_wrap)
        return;

    // Code below uses output() which participates in the pending wrap logic,
    // so m_pending_wrap must be cleared before proceeding.
    m_pending_wrap = false;

    // A CR clears the pending wrap without wrapping; see
    // detect_pending_wrap().
    if (m_pending_wrap_cr)
    {
        m_pending_wrap_cr = false;
        output("\r", 1);
        return;
    }

    uint32_t bytes = 0;

    // If the row begins with a border, then re-print the border's text to
    // force wrapping.
    const size_t index = cursor.y - m_pending_wrap_display->m_inner_offset.y;
    if (const char* border_text = get_pending_wrap_border_text(index))
    {
        // An empty string is drawn as padding spaces.
        output_color(m_colors->get_color(color_element::border));
        output(*border_text ? border_text : " ");
        output("\x1b[m\r", 4);
        return;
    }

    // If there's a display_line, then re-print its first character to force
    // wrapping.  Otherwise, print a placeholder.
    assert(index >= 0);
    if (index < m_pending_wrap_display->m_lines.size())
    {
        const display_line& d = *m_pending_wrap_display->m_lines[index];

        if (d.m_x1 == 1 && d.m_lead.width())
        {
            // The row begins with its lead, so re-print the lead through its
            // first visible grapheme, including any escape sequences before
            // it.
            bool osc8 = false;
            output_color("");
            ecma48_cell_iter iter(d.m_lead.c_str(), d.m_lead.length());
            while (iter.next())
            {
                output(iter.pointer(), iter.length());
                osc8 |= (iter.kind() == ecma48_kind::osc8);
                if (iter.kind() == ecma48_kind::none && iter.width())
                    break;
            }
            if (osc8)
                output("\x1b]8;;\x1b\\");
            output("\x1b[m\r", 4);
            return;
        }

        if (d.m_x1 == 1)
        {
            wcwidth_iter iter(d.m_text.c_str(), d.m_text.length());
            uint32_t cols = 0;
            while (iter.next())
            {
                const int32_t wc = iter.character_wcwidth_onectrl();
                cols += wc;
                if (wc)
                    break;
            }

            bytes = uint32_t(iter.get_pointer() - d.m_text.c_str());
            if (bytes)
            {
                // Forcing a wrap must also repaint the whole linked face run.
                const char face = d.m_faces.c_str()[bytes - 1];
                if (get_face_hyperlink(face))
                {
                    while (bytes < d.m_text.length() && d.m_faces.c_str()[bytes] == face)
                        ++bytes;
                }
                coord dummy = { 0, 0 };
                print_text_with_faces(dummy, d.m_text.c_str(), d.m_faces.c_str(), bytes);
                if (m_wraps_immediately && dummy.x >= m_term_size.x)
                    output(term_move_up(1));
                output("\r", 1);
            }
        }
    }

    if (!bytes)
    {
        if (m_wraps_immediately)
        {
            output("\r");
        }
        else
        {
            // If there's no display_line or it's empty, print a space to
            // force wrapping and a backspace to move the cursor to the
            // beginning of the line with the fewest possible side effects
            // (which potentially matters during terminal resize, which is
            // asynchronous with respect to the console application).
            // An input row may already be displayed, so match its padding.
            const bool input_row = (index < m_pending_wrap_display->m_lines.size());
            output_color(input_row ? get_face_def(m_style ? m_style->empty_face : FACE_EMPTY) : "");
            output(" \x08", 2);
        }
    }
}

const char* display_manager::get_pending_wrap_border_text(size_t index) const
{
    // The border is only in the terminal's first column when the origin is
    // in the first column.
    if (m_origin.x != 1)
        return nullptr;
    if (!m_style || !m_style->border || m_pending_wrap_display->m_erase)
        return nullptr;

    const owned_border_definition& b = *m_style->border;
    const size_t num_lines = m_pending_wrap_display->m_lines.size();

    // Input rows begin with the left border, as drawn by append_border().
    if (index < num_lines)
    {
        if (!b.get_left_column_width())
            return nullptr;
        return (!b.left_2 || index == 0) ? b.left : b.left_2;
    }

    // The bottom border row begins with the bottom left corner or the bottom
    // border, as drawn by append_border().
    if (index == num_lines && b.has_bottom())
        return (b.bottom_left && *b.bottom_left) ? b.bottom_left : b.bottom;

    return nullptr;
}
#endif // _WIN32

void display_manager::clr_to_eol(int32_t spaces)
{
    if (spaces <= 0)
        return;

#ifdef _WIN32
    if (!preserve_window_horiz_scroll_position::can_use_clreol())
    {
        output_spaces(spaces);
        return;
    }
#endif

    output(term_erase_to_eol());
}

} // namespace tib
