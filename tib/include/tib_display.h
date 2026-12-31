// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

// vim: set et ts=4 sw=4 cino={0s:

#pragma once

#include "tib_base.h"
#include "tib_buffer.h"
#include "tib_ecma48.h"
#include "tib_colors.h"
#include "tib_grapheme.h"
#include "tib_terminal.h"
#include "wcwidth.h"
#include <memory>
#include <vector>
#include <map>

class wcwidth_iter;

namespace tib {

#ifdef DEBUG
extern bool g_can_optimize_display_lines;
#else
constexpr bool g_can_optimize_display_lines = true;
#endif

struct border_definition
{
    bool                operator==(const border_definition&) const noexcept = delete;
    bool                operator!=(const border_definition&) const noexcept = delete;

    // FUTURE: Allow callback functions for header and footer, or for building
    // a custom strings for the top and bottom borders?

    bool                has_top() const { return this && top && *top; }
    bool                has_bottom() const { return this && bottom && *bottom; }
    bool                has_left() const { return this && left && *left; }
    bool                has_right() const { return this && right && *right; }

    const char*         top_left = nullptr;
    const char*         top = nullptr;
    const char*         top_right = nullptr;
    const char*         left = nullptr;
    const char*         right = nullptr;
    const char*         bottom_left = nullptr;
    const char*         bottom = nullptr;
    const char*         bottom_right = nullptr;

    const char*         left_2 = nullptr;
    const char*         right_2 = nullptr;
};

struct owned_border_definition : public border_definition
{
    ~owned_border_definition() noexcept;
    owned_border_definition(const border_definition& other) noexcept { *this = other; }
    owned_border_definition(const owned_border_definition& other) noexcept { *this = other; }
    owned_border_definition& operator=(const border_definition& other) noexcept;
    owned_border_definition& operator=(const owned_border_definition& other) noexcept { return *this = static_cast<const border_definition&>(other); }
    owned_border_definition(border_definition&&) noexcept = delete;
    owned_border_definition& operator=(border_definition&&) noexcept = delete;

    bool                is_valid() const;

    // These return the width of each border string, measured when the
    // strings are copied, skipping any embedded ECMA48 escape sequences.
    int8_t              get_top_left_width() const { return !this ? 0 : m_top_left_width; }
    int8_t              get_top_width() const { return !this ? 0 : m_top_width; }
    int8_t              get_top_right_width() const { return !this ? 0 : m_top_right_width; }
    int8_t              get_left_width() const { return !this ? 0 : m_left_width; }
    int8_t              get_right_width() const { return !this ? 0 : m_right_width; }
    int8_t              get_bottom_left_width() const { return !this ? 0 : m_bottom_left_width; }
    int8_t              get_bottom_width() const { return !this ? 0 : m_bottom_width; }
    int8_t              get_bottom_right_width() const { return !this ? 0 : m_bottom_right_width; }
    int8_t              get_left_2_width() const { return !this ? 0 : m_left_2_width; }
    int8_t              get_right_2_width() const { return !this ? 0 : m_right_2_width; }

    // The number of columns occupied by the left or right border, which is
    // the wider of left and left_2 (or right and right_2).  The left_2 and
    // right_2 strings are only used when left or right is present.  When
    // drawing the border, the narrower string is padded with spaces on the
    // side toward the input text.
    int8_t              get_left_column_width() const;
    int8_t              get_right_column_width() const;

private:
    void                measure_widths() noexcept;

    int8_t              m_top_left_width = 0;
    int8_t              m_top_width = 0;
    int8_t              m_top_right_width = 0;
    int8_t              m_left_width = 0;
    int8_t              m_right_width = 0;
    int8_t              m_bottom_left_width = 0;
    int8_t              m_bottom_width = 0;
    int8_t              m_bottom_right_width = 0;
    int8_t              m_left_2_width = 0;
    int8_t              m_right_2_width = 0;
};

extern const border_definition c_light_border;

constexpr char FACE_DEFAULT     = 0x20;
constexpr char FACE_SELECTION   = 0x1f;
constexpr char FACE_MARK        = 0x1e;
constexpr char FACE_SCROLLER    = 0x1d;
constexpr char FACE_SUGGESTION  = 0x1c;
constexpr char FACE_INPUT       = 0x1b;
constexpr char FACE_EMPTY       = 0;
struct editor_callbacks;

// REVIEW: allow runtime configuration of the horz scroll indicator width?
constexpr uint16_t c_horz_scroll_indicator_chars = 1;
static_assert(c_horz_scroll_indicator_chars >= 1);
static_assert(c_horz_scroll_indicator_chars <= 3);

struct layout_info
{
    uint16_t            max_width = int16_max;
    uint16_t            max_height = 1;
    bool                variable_height = false;
};

struct style_info
{
    bool                horiz_scroll_markers = true;
    std::unique_ptr<const owned_border_definition> border;
    char                empty_face = FACE_EMPTY;
};

class text_and_width
{
public:
    void                clear();
    bool                set(const char* text);
    bool                set(cstring&& text);
    bool                set_with_width(const char* text, uint16_t width);
    bool                set_with_width(cstring&& text, uint16_t width);
    bool                operator==(const text_and_width& other) const;
    const char*         c_str() const { return m_text.c_str(); }
    size_t              length() const { return m_text.length(); }
    uint16_t            width() const { return m_width; }

private:
    cstring             m_text;
    uint16_t            m_width = 0;
};

struct additional_display_line
{
    bool                operator==(const additional_display_line& other) const noexcept;

    cstring             text;
    uint16_t            width = 0;
    bool                bounded = true;
};

struct display_line
{
                        ~display_line() = default;
                        display_line(uint16_t x1);
    void                append(const char* p, uint32_t len, uint32_t width, char face);
    uint16_t            width() const { return m_x2 - m_x1; }
    void                calculate_multiline_scroll_marker(uint16_t max_width, bool reserve_last_column=false);

    text_and_width      m_lead;         // Text before m_text (part of the left text); may contain escape sequences.
    cstring             m_text;
    cstring             m_faces;
    uint16_t            m_x1 = 0;       // First column in the line (1-based, inclusive).
    uint16_t            m_x2 = 0;       // Last column in the line (1-based, EXCLUSIVE).
#if 0
    uint16_t            m_lead = 0;     // Number of leading columns (e.g. wrapped part of ^X).
    uint16_t            m_trail = 0;    // Number of trailing columns of spaces past m_lastcol.
#endif
    uint8_t             m_trail_scroller_width_displaced = 0;
    uint8_t             m_trail_scroller_len_displayed = 0;
    uint8_t             m_trail_scroller_reserve = 0;   // Columns left unwritten after the marker.
};

struct display_row_start
{
    textpos_t           offset;
    bool                pending;
    bool                virtual_text = false;
    bool                prompt_only = false;    // The row contains only left text.
};

enum class screen_scroll_direction
{
    none,
    up,
    down,
    left,
    right,
};

struct screen_scroll_info
{
    screen_scroll_direction direction = screen_scroll_direction::none;
    int32_t             cursor_column = 0;
    int32_t             vertical_row_delta = 0;
};

struct display_lines
{
    void                clear();
    void                apply_scroll_markers(int16_t x_extent, int32_t y_extent, int32_t total_rows, bool reserve_last_column=false);

    int32_t             m_top = 0;
    textpos_t           m_pos = 0;
    textpos_t           m_anchor = 0;
    textpos_t           m_mark = -1;
    textpos_t           m_left = 0;
    uint32_t            m_change_counter = 0;

    std::vector<std::unique_ptr<display_line>> m_lines;
    std::vector<display_row_start> m_rows;
    text_and_width      m_right_text;
    int32_t             m_right_text_row = -1;
    std::vector<additional_display_line> m_additional_lines;
    coord               m_cursor = { -1, -1 };  // Offset from m_inner_offset.

    coord               m_inner_offset = { 0, 0 };
    coord               m_extent = { 0, 0 };

    bool                m_phantom_last_row = false;
    bool                m_erase = false;
};

// The number of displayed rows of each kind, in order from the top down.
struct displayed_row_counts
{
    int32_t             top_border = 0;
    int32_t             left_text = 0;          // Rows containing only left text.
    int32_t             input = 0;              // Rows containing input text.
    int32_t             phantom = 0;            // Blank row that only the caret can be in.
    int32_t             bottom_border = 0;
    int32_t             additional_lines = 0;
};

struct input_presentation
{
    text_and_width      m_left_text;
    text_and_width      m_right_text;
    text_and_width      m_message_text;
    cstring             m_suggestion_text;
    text_and_width      m_usage_text;
    std::vector<additional_display_line> m_additional_lines;
    uint32_t            m_top = 0;
    textpos_t           m_left = 0;
};

class display_manager
{
    friend class preserve_window_horiz_scroll_position;

public:
                        ~display_manager() = default;
                        display_manager();

    void                init_layout(const layout_info* layout);
    void                init_buffer(const input_buffer* buffer);
    void                init_style(const style_info* style);
    void                init_callbacks(editor_callbacks* callbacks);

    coord               get_origin() const { return m_origin; }
    void                set_origin(int32_t x=-1, int32_t y=-1);

    std::shared_ptr<const color_table> get_color_table() const;
    void                set_color_table(std::shared_ptr<const color_table> colors);

    void                set_left_text(const char* left);
    void                set_right_text(const char* right);
    void                set_message_text(const char* message);
    void                set_suggestion_text(const char* suggestion, size_t len);
    void                set_usage_text(const char* usage);
    void                set_additional_lines(const std::vector<additional_display_line>& lines);
    void                clear_additional_lines();

    coord               get_effective_max_size(bool omit_scroll_markers=false);
    coord               get_relative_cursor() const { return m_relative_cursor; }
    coord               get_extent() const;
    coord               get_inner_extent() const;
    displayed_row_counts get_displayed_row_counts() const;

    // The terminal size as of the most recent display().
    coord               get_term_size() const { return m_term_size; }

    // Returns the cursor's row (relative to the origin row) after the
    // terminal reflows the displayed rows to new_width.  A row above the
    // cursor whose cells reach the terminal's right edge is soft wrapped (see
    // finish_pending_wrap()), so reflow joins it with the next row into one
    // logical line.  Each logical line takes as many rows as its cells
    // through its last non-blank cell need at new_width.  The origin row is
    // assumed to start a new line.
    int32_t             get_reflowed_cursor_row(int16_t new_width) const;

    textpos_t           get_left() const { return m_presentation.m_left; }
    uint32_t            get_top() const { return m_presentation.m_top; }
    void                set_scroll_offsets(textpos_t left, uint32_t top);
    void                clear_scroll_offsets();
    bool                scroll_horizontally(int32_t columns, int32_t cursor_column, textpos_t& caret);
    bool                get_pos_vertically(int32_t rows, int32_t cursor_column, textpos_t& pos);
    bool                get_pos_from_screen(uint32_t x, uint32_t y, textpos_t& pos, screen_scroll_info* scroll=nullptr);
    void                suppress_auto_horizontal_scroll(const selection_state& selection);

    void                begin_new_display();
    void                invalidate() { m_invalidated = true; }
    void                invalidate_border() { m_invalidated = true; m_border_dirty = true; }
    bool                is_displayed() const;
    bool                display();
    void                force_redisplay();

    // Call this after moving the origin row down without set_origin() or
    // begin_new_display(), e.g. after printing more rows above it.  Otherwise
    // at the bottom of the terminal the display can fail to scroll, and rows
    // can overwrite each other.  This forgets which rows exist below the
    // cursor, and forces the next display() to redraw everything.
    void                reset_origin_row();

    void                move_to_origin(bool force_left_edge=false);
    void                move_to_end_of_display(bool cr=false);
    void                move_to_caret_position(bool force_column=false);
    void                erase_display();
    void                end_display_lf();

    void                override_input_presentation(const char* override_prompt) noexcept;

private:
    void                move_to_row(coord& cursor, int16_t y, uint16_t inner_offset);
    void                move_to_column(coord& cursor, int16_t x, uint16_t inner_offset, bool force=false);
    void                erase_displayed_rows(coord& cursor, int32_t first_row);
    void                print_text_with_faces(coord& cursor, const char* text, const char* faces, size_t len);
    const char*         get_face_hyperlink(char face) const;
    const char*         get_face_def(char face) const;
    bool                try_update_caret_only();
    bool                display_internal(display_lines& lines);
    void                ensure_left();
    bool                build(display_lines& out);
    void                layout_left_text(coord max_size, std::vector<text_and_width>& pieces) const;
    uint16_t            get_single_line_left_text_width(coord max_size) const;
    void                apply_lead_scroll_marker(display_line& line) const;
    void                output_lead(const text_and_width& lead);
    void                append_border(coord extent);

    void                output(const char* s, size_t len=-1);
    void                outputf(const char* format, ...);
    void                output_color(const char* color);
    void                output_spaces(size_t n);

    bool                is_initialized() const;
    void                update_override_left_text();

#ifdef _WIN32
    void                init_horizpos_workaround();
    void                detect_pending_wrap(coord& cursor);
    void                finish_pending_wrap(coord& cursor);
    const char*         get_pending_wrap_border_text(size_t index) const;
#endif
    void                clr_to_eol(int32_t spaces);

private:
    const layout_info*  m_layout = nullptr;         // Borrowed.
    const input_buffer* m_buffer = nullptr;         // Borrowed.
    const style_info*   m_style = nullptr;          // Borrowed.
    editor_callbacks*   m_callbacks = nullptr;      // Borrowed.
    coord               m_origin = { -1, -1 };
    coord               m_term_size;
    std::shared_ptr<const color_table> m_colors;
    display_lines       m_displayed;
    input_presentation  m_presentation;
    bool                m_display_ended = false;
    bool                m_border_dirty = false;
    bool                m_invalidated = false;
    bool                m_force_redisplay = false;
    bool                m_any_output = false;
    bool                m_hwheel_exclusion = false;
    textpos_t           m_hwheel_exclusion_left = 0;
    textpos_t           m_hwheel_exclusion_caret = 0;
    uint32_t            m_hwheel_exclusion_change_counter = 0;
    coord               m_relative_cursor = { -1, -1 };
    int32_t             m_deepest_row = 0;      // Relative to the origin.

#ifdef _WIN32
    HANDLE              m_horizpos_workaround = 0;
    bool                m_wraps_immediately = false;
    bool                m_pending_wrap = false;
    bool                m_pending_wrap_cr = false;
    const display_lines* m_pending_wrap_display = nullptr;
#endif

    std::vector<grapheme_info> m_tmp_graphemes;

    std::unique_ptr<input_presentation> m_saved_input_presentation;
    text_and_width      m_override_prompt;
};

void show_display_manager_statistics(bool show);

} // namespace tib
