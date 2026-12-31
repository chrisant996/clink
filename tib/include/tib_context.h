// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

// vim: set et ts=4 sw=4 cino={0s:

#pragma once

#include "tib_base.h"
#include "tib_bindings.h"
#include "tib_buffer.h"
#include "tib_colors.h"
#include "tib_display.h"
#include <map>
#include <vector>

struct grapheme_info;

namespace tib {

extern bool g_optimize_self_insert;

// Returning negative from an editor_command_func_t signals that the binding
// was not handled and implies permission for something else to choose to
// handle the binding.
typedef int32_t (*editor_command_func_t)(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved);

struct editor_command
{
    const char*         name;
    editor_command_func_t func;
};

// One object represents one contextual operation.  It may have at most one
// active registration, and can be registered again after ending.  Command
// tables and their name strings are borrowed and must remain valid while
// registered; static const tables normally suffice.
struct contextual_mode : no_copy
{
    virtual             ~contextual_mode() = default;
    // Called after this scope and its inner scopes are detached, innermost
    // first.  Starting, ending, or cancelling modes is disallowed here.
    virtual void        on_end(editor_context& ctx, bool canceled) {}
    // Called at dispatch when resolution falls through this scope's bindings
    // (only possible with binding_policy::fallback).  The default cancels
    // this scope and its inner scopes; overrides may end it differently, or
    // not at all.  Bindings registered without a mode are reported instead
    // through editor_callbacks::on_binding_fallback.
    virtual void        on_fallback(editor_context& ctx);

    void                set_commands(const editor_command* commands, size_t num);
    template<size_t I> void set_commands(const editor_command (&commands)[I]) { set_commands(commands, I); }
    editor_command_func_t find_command(const char* name) const;

    const binding_handle& get_handle() const noexcept { return m_handle; }

    std::shared_ptr<const key_table_list> bindings;
    binding_policy      policy = binding_policy::overlay;

private:
    friend class editor_context;
    binding_handle      m_handle;
    const editor_command* m_commands = nullptr;
    size_t              m_num_commands = 0;
#ifdef DEBUG
    cstring             m_debug_name;
#endif
};

textpos_t pos_mover(const char* s, const size_t _len, textpos_t& pos, const bool forward, const uint8_t word);

struct editor_callbacks;

// Kinds of changes reported by editor_callbacks::on_input_changing().
enum class input_change : uint8_t
{
    edit,               // Inserting, removing, undo, redo, etc.
    replace,            // exchange_undo_history() replaces the text and its undo history.
};

struct editor_quirks
{
    bool                bash_digit_argument = false;    // Bash makes it impossible to enter -2 or -2345:  Alt-Minus Alt-2 becomes -12.
};

typedef uint32_t undo_id;   // Identifies an undo entry; 0 means none.

struct undo_entry
{
                        undo_entry() = default;
                        ~undo_entry();
    void                link_at_tail(undo_entry*& head, undo_entry*& tail);
    void                unlink(undo_entry*& head, undo_entry*& tail);

    cstring             m_text;
    selection_state     m_sel_before;
    selection_state     m_sel_after;
    textpos_t           m_left = 0;
    int32_t             m_top = 0;
    undo_id             m_id = 0;

    undo_entry*         m_prev = nullptr;
    undo_entry*         m_next = nullptr;
};

// Describes the typed input that produced the tail undo_entry, so that more
// typed input can decide whether to join the same entry.  Only meaningful
// while m_entry is the tail entry and the buffer has not changed since.
struct undo_join_state
{
    void                clear() noexcept { *this = undo_join_state(); }

    const undo_entry*   m_entry = nullptr;      // The entry typed input went into (nullptr means none).
    uint32_t            m_change_counter = 0;   // Buffer change counter after the typed input.
    textpos_t           m_end = 0;              // Caret position after the typed input.
    uint32_t            m_units = 0;            // Number of characters typed into the entry.
    double              m_time = 0;             // Time of the most recent typed input.
    bool                m_overwrite = false;    // Whether the typed input used overwrite mode.
};

// Undo entry ids are drawn from a single global counter, so an id is never
// reused, even by a different undo_history.
struct undo_history
{
                        undo_history() = default;
                        ~undo_history();
                        undo_history(const undo_history&) = delete;
    undo_history&       operator=(const undo_history&) = delete;
                        undo_history(undo_history&& other) noexcept;
    undo_history&       operator=(undo_history&& other) noexcept;
    void                clear() noexcept;

    bool                empty() const noexcept { return !m_head; }
    // Whether the current undo position is past the initial snapshot.
    bool                is_modified() const noexcept;
    // The text at the current undo position, or nullptr if there is none
    // (empty, or the initial snapshot is deferred).
    const cstring*      get_current_text() const noexcept;

    undo_entry*         m_head = nullptr;
    undo_entry*         m_tail = nullptr;
    undo_entry*         m_current = nullptr;
    undo_join_state     m_join;
    int16_t             m_grouping = 0;
    bool                m_defer_init = false;
};

struct editing_state
{
    struct cstring_less
    {
        using is_transparent = void;
        bool operator()(const cstring& lhs, const cstring& rhs) const { return strcmp(lhs.c_str(), rhs.c_str()) < 0; }
        bool operator()(const cstring& lhs, const char* rhs) const { return strcmp(lhs.c_str(), rhs) < 0; }
        bool operator()(const char* lhs, const cstring& rhs) const { return strcmp(lhs, rhs.c_str()) < 0; }
    };

    undo_history        undo;

    text_and_width      m_message_text;

    bool                m_auto_deactivate_mark = true;

    bool                m_overwrite_mode = false;
    bool                m_replaying_overwrite_input = false;
    cstring             m_overwrite_input;
    cstring             m_overwrite_input_original_text;
    selection_state     m_overwrite_input_original_selection;
    uint32_t            m_overwrite_input_change_counter = 0;
    uint32_t            m_overwrite_input_navigation_counter = 0;

    cstring             m_last_command_name;
    editor_command_func_t m_last_command_func = nullptr;

    struct named_value
    {
        cstring         text;
        uint32_t        change_counter = 0; // Zero means unpinned.
    };
    std::map<cstring, named_value, cstring_less> m_named_values;
};

// A parameter read is a contextual mode with private saved editing state.
// Subclasses call parameter_request::on_end() before their own end work so
// that the original editor state is restored first.
struct parameter_request : contextual_mode
{
                        parameter_request() { policy = binding_policy::exclusive; }
    void                on_end(editor_context& ctx, bool canceled) override;

    text_and_width      prompt;
    cstring             initial_text;
    uint32_t            max_length = int16_max;
    // Inherited bindings are additional tables; the selected base table is
    // prepended for each read without modifying the supplied list.
    bool                no_base_bindings = false;

private:
    friend class editor_context;
    input_buffer        m_orig_buffer;
    std::unique_ptr<editing_state> m_orig_editing_state;
    bool                m_had_argument = false;
    int32_t             m_orig_argument = 1;
};

// Selects which bindings editor_context::lookup_keyseq() and lookup_command()
// resolve against.
enum lookup_mode
{
    // The current binding stack as-is.
    live_bindings,
    // Only the bottom group in the binding stack, as though no contextual
    // modes, read parameter, numeric argument, or other groups were added
    // above it.
    root_bindings,
};

class editor_context
    : public dispatcher_target // enable_shared_from_this
{
public:
                        ~editor_context();
                        editor_context();

    // Initialization and "done" status.
    void                initialize(const char* text=nullptr, size_t len=c_auto_length);
    void                reset_state() noexcept;
    bool                is_done() const noexcept { return m_done; }
    void                set_done() noexcept;
    void                transfer_text(cstring& out);

    // tib::dispatcher_target interface...
    int32_t             dispatch(const cstring& sequence, int32_t key, const binding_target* binding, const resolved_binding* resolved) noexcept override;
    void                on_binding_fallback(const binding_handle& handle_crossed) noexcept override;
    void                report_error(const char* msg) noexcept override;

    // Configuration.
    void                set_max_length(uint32_t m);
    void                set_max_width(uint16_t m) { m_layout.max_width = static_cast<textpos_t>(min<uint16_t>(m, int16_max)); }
    void                set_max_height(uint16_t m) { m_layout.max_height = static_cast<textpos_t>(min<uint16_t>(m, int16_max)); }
    void                set_variable_height(bool v) { m_layout.variable_height = v; }
    void                set_callbacks(editor_callbacks* callbacks);
#if 0
    void                set_history(std::vector<StrW>* history);
#endif

    // Visual styling.
    const owned_border_definition* get_border() const { return m_style.border.get(); }
    void                set_border(const border_definition* border);
    std::shared_ptr<const color_table> get_color_table() const;
    void                set_color_table(std::shared_ptr<const color_table> colors);
    const editor_quirks& get_quirks() const noexcept { return m_quirks; }
    void                set_quirks(const editor_quirks& quirks) noexcept { m_quirks = quirks; }
    void                set_empty_face(char face);
    void                set_horiz_scroll_markers(bool show) { m_style.horiz_scroll_markers = show; }

    // Terminal metrics.
    coord               get_origin() const { return m_display.get_origin(); }
    void                set_origin(int16_t x=-1, int16_t y=-1) { m_display.set_origin(x, y); }
    coord               get_relative_cursor() const { return m_display.get_relative_cursor(); }
    coord               get_extent() const { return m_display.get_extent(); }
    coord               get_inner_extent() const { return m_display.get_inner_extent(); }
    displayed_row_counts get_displayed_row_counts() const { return m_display.get_displayed_row_counts(); }
    coord               get_effective_max_size() { return m_display.get_effective_max_size(); }
    coord               get_term_size() const { return m_display.get_term_size(); }
    int32_t             get_reflowed_cursor_row(int16_t new_width) const { return m_display.get_reflowed_cursor_row(new_width); }
    textpos_t           get_left() const { return m_display.get_left(); }
    uint32_t            get_top() const { return m_display.get_top(); }


    void                set_left_text(const char* left);
    void                set_right_text(const char* right);
    void                set_suggestion_text(const char* suggestion, size_t len=c_auto_length);
    void                set_usage_text(const char* usage);
    void                set_message_text(const char* message);
    void                set_additional_lines(const std::vector<additional_display_line>& lines);
    void                clear_additional_lines();

    // Content.
    const cstring&      get_text() const { return m_buffer.m_text; }
    size_t              get_length() const { return m_buffer.m_text.length(); }
    uint32_t            get_change_counter() const { return m_buffer.m_change_counter; }
    void                inc_change_counter();

    // Selection.
    textpos_t           get_caret() const { return m_buffer.m_selection.get_caret(); }
    textpos_t           get_anchor() const { return m_buffer.m_selection.get_anchor(); }
    textpos_t           get_sel_begin() const { return m_buffer.m_selection.get_sel_begin(); }
    textpos_t           get_sel_end() const { return m_buffer.m_selection.get_sel_end(); }
    textpos_t           get_word_anchor_begin() const { return m_buffer.m_selection.get_word_anchor_begin(); }
    textpos_t           get_word_anchor_end() const { return m_buffer.m_selection.get_word_anchor_end(); }
    textpos_t           get_mark() const { return m_buffer.m_selection.get_mark(); }
    bool                is_mark_active() const { return m_buffer.m_selection.is_mark_active(); }
    bool                has_selection() const { return m_buffer.m_selection.has_selection(); }
    const selection_state& get_selection_state() const { return m_buffer.m_selection; }
    void                clear_selection();
    bool                set_caret(textpos_t caret);
    bool                set_selection(textpos_t anchor, textpos_t caret);
    bool                extend_selection(textpos_t pos, uint8_t word);
    void                get_range_at_click(textpos_t pos, uint8_t word, textpos_t& begin, textpos_t& end);
    bool                select_word(bool bigword=false);
    bool                set_mark(textpos_t mark);
    bool                set_mark_active(bool active=true);
    void                reset_word_anchor() { m_buffer.m_selection.reset_word_anchor(); }
    textpos_t           clamp_in_range(textpos_t pos) const;
    void                clear_auto_deactivate_mark();

    // Display.
    void                begin_new_display();
    void                invalidate();
    void                invalidate_border();
    bool                is_displayed() const;
    void                display();
    void                force_redisplay();
    void                reset_origin_row();
    void                move_to_origin(bool force_left_edge=false);
    void                move_to_caret_position(bool force_column=false);
    void                move_to_end_of_display(bool cr=false);
    void                erase_display();
    void                end_display_lf();

    // Content modification.
    void                insert_char(char c, bool overwrite=false);
    void                insert_text(const char* text, size_t len=c_auto_length, bool overwrite=false);
    void                insert_typed_text(const char* text, size_t len, bool overwrite);
    void                remove_text(textpos_t begin, textpos_t end);
    bool                elide_selected_text();

    // Last command tracking.
    const char*         get_last_command_name() const noexcept { return m_edit->m_last_command_name.c_str(); }
    editor_command_func_t get_last_command_func() const noexcept { return m_edit->m_last_command_func; }
    void                set_last_command(const char* name, editor_command_func_t func);
    void                exclude_from_last_command() noexcept;

    // Named values (allows commands to store state in the editor_context).
    const char*         get_named_value(const char* name) const;
    int32_t             get_named_value_int(const char* name, int32_t def=0) const;
    // Pinned values appear unset after the input change counter advances.
    void                set_named_value(const char* name, const char* value, bool pin=true);
    void                set_named_value_int(const char* name, int32_t value, bool pin=true);
    void                clear_named_value(const char* name);

#pragma region Editing operations
    // Basic editing.
    void                begin_of_input(bool select=false);
    void                end_of_input(bool select=false);
    bool                move_left(uint8_t word=0, bool select=false);
    bool                move_right(uint8_t word=0, bool select=false);
    bool                backspace(uint8_t word=0);
    bool                del(uint8_t word=0);
    void                del_line();
    bool                transpose(uint8_t word=0);

    // Mark management.
    bool                exchange_caret_and_mark();

    // Clipboard operations.
#if _WIN32
    bool                copy_to_clipboard();
    bool                cut_to_clipboard();
    bool                paste_from_clipboard();
#endif

    // Overwrite mode.
    bool                get_overwrite_mode() const noexcept { return m_edit->m_overwrite_mode; }
    void                set_overwrite_mode(bool overwrite) noexcept;
    void                toggle_overwrite_mode() noexcept { set_overwrite_mode(!m_edit->m_overwrite_mode); }

    // Numeric arguments.
    void                set_auto_clear_numeric_argument(bool clear=true);
    void                clear_numeric_argument();
    bool                has_numeric_argument() const;
    bool                is_numeric_argument_mode() const;
    int32_t             get_argument_sign() const;
    void                set_argument_sign(int32_t sign);
    void                invert_argument_sign();
    int32_t             get_numeric_argument() const;
    void                set_numeric_argument(int32_t value);
    bool                numeric_digit(int32_t key);
    bool                universal_argument();

    // Each registration enters an inner scope, with at most 10 active scopes.
    // Binding tables are required.  Name is optional and only used in DEBUG.
    binding_handle      add_mode(const std::shared_ptr<contextual_mode>& mode, const char* name) noexcept;
    // Inner scopes are cancelled first.  canceled=false completes the named
    // scope; removing its binding handle cancels it and all its inner scopes.
    void                end_mode(const binding_handle& handle, bool canceled) noexcept;
    void                cancel_inner_modes(const binding_handle& handle) noexcept;
    void                cancel_modes() noexcept;
    // The number of active contextual modes, including the ones tib starts
    // itself (read parameter and quoted insert).
    size_t              count_modes() const noexcept { return m_modes.size(); }

    binding_handle      start_quoted_insert();
    bool                is_quoted_insert_pending() const noexcept { return bool(m_quoted_insert_mode); }

    // Read parameter string.
    void                set_read_parameter_base_bindings(std::shared_ptr<const key_table> table) { m_parameter_base_bindings = std::move(table); }
    bool                start_read_parameter(const std::shared_ptr<parameter_request>& request);
    bool                is_read_parameter() const noexcept { return !!m_reading_parameter; }
    bool                accept_read_parameter(cstring& parameter);
    void                cancel_read_parameter();

    // Scrolling.
    bool                scroll_horizontally(int32_t columns, int32_t cursor_column, bool exclude_auto_scroll=true);
    bool                move_caret_vertically(int32_t rows, int32_t cursor_column, bool select=false);
    bool                get_pos_from_screen(uint32_t x, uint32_t y, textpos_t& pos, screen_scroll_info* scroll=nullptr);
    bool                set_caret_from_screen(uint32_t x, uint32_t y, uint32_t drag_scroll_chars=0, bool word_drag=false);
    void                suppress_auto_horizontal_scroll();

    // Undo.
    void                clear_undo() { init_undo(); }
    void                begin_undo_group();
    void                end_undo_group();
    bool                undo();
    bool                undo_all();
    bool                redo();
    // Each undo entry has an id, which is never reused.  get_current_undo_id
    // returns the id of the current undo entry, or 0 if there is none or an
    // undo group is open.  merge_undo_since collapses the undo entries after
    // the entry with the given id, through the current undo entry, into a
    // single undo entry.  It returns false if the id is 0 or its entry is no
    // longer reachable (e.g. the undo history was cleared or the entry was
    // undone and discarded), or if an undo group is open.
    undo_id             get_current_undo_id();
    bool                merge_undo_since(undo_id id);
    const undo_history& get_undo_history() const noexcept { return m_edit->undo; }
    // Replaces the input text and its undo history together, and returns the
    // previous undo history.  The text comes from the incoming undo history's
    // current undo position; if the incoming undo history is empty then the
    // text comes from text and len, and the next change takes the initial undo
    // snapshot.  The caret moves to the end and the mark is deactivated.  An
    // open undo group continues in the incoming undo history, so later calls
    // to end_undo_group() stay balanced.
    undo_history        exchange_undo_history(undo_history&& incoming, const char* text, size_t len=c_auto_length);
#ifdef DEBUG
    void                dump_undo_stack();
#endif

#pragma endregion Editing operations

    // Self-insert optimization.
    bool                get_allow_optimized_self_insert() const { return m_allow_optimized_self_insert; }
    void                set_allow_optimized_self_insert(bool allow) { m_allow_optimized_self_insert = allow; }

    // Error reporting.
    const char*         get_error_message(int32_t index) const;
    int32_t             count_error_messages() const { return int32_t(m_error_messages.size()); }
    void                clear_error_messages() { m_error_messages.clear(); }

    // Look up a key sequence or named command.  This checks what binding the
    // keyseq or name would resolve to in this editor_context, using the
    // bindings selected by mode.
    resolved_binding    lookup_keyseq(lookup_mode mode, const char* keyseq, size_t len=c_auto_length);
    resolved_binding    lookup_command(lookup_mode mode, const char* name);

    struct stricmp_less
    {
        using is_transparent = void;
        bool operator()(const char* lhs, const char* rhs) const
        {
            return _stricmp(lhs, rhs) < 0;
        }
    };

    static void         ensure_commands();
    static void         clear_all_commands();
    static void         register_command(const char* name, editor_command_func_t func);
    static const std::map<const char*, editor_command_func_t, stricmp_less>& get_registered_commands();
    static editor_command_func_t lookup_registered_command(const char* name); // Global commands only.
    editor_command_func_t find_available_command(const char* name) const; // Newest contextual registrations first, then globals.

private:
    friend struct parameter_request;
    binding_handle      add_mode_internal(const std::shared_ptr<contextual_mode>& mode, const std::shared_ptr<const key_table_list>& tables, const char* name) noexcept;
    void                end_modes(size_t first, bool canceled) noexcept;
    void                on_bindings_removed(const binding_handle& handle) noexcept override;
    static int32_t      quoted_insert_byte_command(editor_context& ctx, int32_t key, const char* name, const resolved_binding* resolved) noexcept;

    void                init_undo();
    void                clear_undo_internal();
    void                unlink_endo_entry(undo_entry* p);
    void                begin_undo_group(bool merge);
    bool                is_typed_undo_joinable(bool overwrite) const;
    bool                is_overwrite_input_continuing(char c) const;
    void                insert_raw_char(char c);
    void                notify_input_changing(input_change change);
    void                clear_overwrite_input();
    void                apply_message_text();
    void                apply_argument_bindings();
    void                end_read_parameter();

private:
    // Configuration.
    editor_callbacks*   m_callbacks = nullptr;      // Borrowed.
    layout_info         m_layout;   // REVIEW: does tib_context actually need access to this?
    style_info          m_style;    // REVIEW: does tib_context actually need access to this?
    editor_quirks       m_quirks;
    std::shared_ptr<const key_table> m_parameter_base_bindings;

    // Input state.
    input_buffer        m_buffer;
    std::unique_ptr<editing_state> m_edit;

    // State.
    uint16_t            m_terminal_row = 0;
#if 0
    MouseHelper         m_mouse_helper;
#endif
    bool                m_done = false;
    bool                m_can_drag = false;
    bool                m_allow_optimized_self_insert = true;
    int32_t             m_dispatching = 0;
    bool                m_in_on_dispatched = false;
    bool                m_exclude_from_last_command = false;
    bool                m_can_notify_input_changing = true;

    // Numeric argument.
    uint8_t             m_numflags = 0;
    int8_t              m_sign_numeric_argument = 0;
    int32_t             m_numeric_argument = 0;
    binding_handle      m_argument_bindings;

    // Quoted insert.
    binding_handle      m_quoted_insert_mode;

    // Read parameter string.
    std::shared_ptr<parameter_request> m_reading_parameter;

    // Contextual modes.
    std::vector<std::shared_ptr<contextual_mode>> m_modes;
    bool                m_ending_modes = false; // Only guards the ending transaction; no deferred work.

    // Display.
    display_manager     m_display;

    // History.
#if 0
    std::vector<cstring>* m_history = nullptr;
    size_t              m_history_index = 0;
    cstring             m_curr_input_history;
#endif

    // Error messages.
    std::vector<cstring> m_error_messages;

    // Commands.
    static std::vector<cstring> s_command_names;
    static std::map<const char*, editor_command_func_t, stricmp_less> s_commands;
};

struct editor_callbacks
{
    virtual void        provide_faces(const input_buffer& buffer, cstring& faces) {}
    virtual const char* get_face_def(const input_buffer& buffer, char face) { return nullptr; }
    virtual const char* get_face_hyperlink(char face) { return nullptr; }
    virtual void        do_display(editor_context& ctx) { ctx.display(); }
    virtual bool        on_dispatch(editor_context& ctx, const char* name) { return false; }
    virtual void        on_dispatched(editor_context& ctx, const char* name) {}
    virtual void        on_binding_fallback(editor_context& ctx, const binding_handle& handle_crossed) {}
    virtual void        on_cursor_emphasis(editor_context& ctx, bool& emphasis) {}
    // Called before the input line's text changes; may be called more than
    // once for one change.  Not called during initialize(), nor while reading
    // a parameter (the buffer holds the parameter text then).
    virtual void        on_input_changing(editor_context& ctx, input_change change) {}
};

} // namespace tib
