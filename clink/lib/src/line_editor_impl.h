// Copyright (c) 2016 Martin Ridgers
// License: http://opensource.org/licenses/MIT

#pragma once

#include "editor_module.h"
#include "input_dispatcher.h"
#include "terminal/input_idle.h"
#include "terminal/key_tester.h"
#include "char_reader_impl.h"
#include "selectcomplete_impl.h"
#include "textlist_impl.h"
#include "suggestionlist_impl.h"
#include "line_editor.h"
#include "line_state.h"
#include "matches_impl.h"
#include "hinter.h"
#include "word_classifier.h"
#include "word_classifications.h"
#include "word_collector.h"
#include "rl/rl_module.h"
#include "rl/rl_buffer.h"

#include <core/array.h>
#include <core/str.h>

#include <tib.h>

enum class reclassify_reason : uint8;

namespace tib {
class input_box;
}

//------------------------------------------------------------------------------
class prev_buffer
{
public:
                    ~prev_buffer() { free(m_ptr); }
    void            clear() { free(m_ptr); m_ptr = nullptr; m_len = 0; }
    bool            equals(const char* s, int32 len) const;
    void            set(const char* s, int32 len);
    const char*     get() const { return m_ptr; }
    uint32          length() const { return m_len; }

private:
    char*           m_ptr = nullptr;
    uint32          m_len = 0;
};

//------------------------------------------------------------------------------
class line_editor_impl;

//------------------------------------------------------------------------------
// Wraps the editor's input_idle (if any) to defer handling a terminal resize
// until no resize has happened for a while.  While a resize is pending, the
// wrapped idle is held back, because it may draw.
class resize_idle : public input_idle
{
public:
                        resize_idle(line_editor_impl& editor) : m_editor(editor) {}
    void                set_inner(input_idle* inner) { m_inner = inner; }
    virtual void        reset() override;
    virtual uint32      get_timeout() override;
    virtual uint32      get_wait_events(void** events, size_t max) override;
    virtual void        do_deferred_refilter_prompt() override;
    virtual void        on_wait_event(uint32 index) override;
    virtual void        on_idle() override;
private:
    line_editor_impl&   m_editor;
    input_idle*         m_inner = nullptr;
};

//------------------------------------------------------------------------------
class line_editor_impl
    : public line_editor
    , public input_dispatcher
    , public tib::editor_callbacks
    , public key_tester
{
public:
                        line_editor_impl(const desc& desc);
                        ~line_editor_impl();

    // line_editor
    virtual bool        add_module(editor_module& module) override;
    virtual void        set_generator(match_generator& generator) override;
    virtual void        set_hinter(hinter& hinter) override;
    virtual void        set_classifier(word_classifier& classifier) override;
    virtual void        set_input_idle(input_idle* idle) override;
    virtual void        set_prompt(const char* prompt, const char* rprompt, bool redisplay, bool transient=false) override;
    virtual bool        get_line(str_base& out) override;
    virtual bool        edit(str_base& out, bool edit=true) override;
    virtual void        override_line(const char* line, const char* needle, int32 point) override;
    virtual bool        update() override;
    virtual void        update_matches() override;
#ifdef DEBUG
    virtual bool        is_line_overridden() override;
#endif

    // input_dispatcher
    virtual bool        dispatch() override;
    virtual bool        available(uint32 timeout) override;
    virtual int32       peek() override;

    // tib::editor_callbacks
    virtual void        provide_faces(const tib::input_buffer& buffer, tib::cstring& faces) override;
    virtual const char* get_face_def(const tib::input_buffer& buffer, char face) override;
    virtual const char* get_face_hyperlink(char face) override;
    virtual void        do_display(tib::editor_context& ctx) override;
    virtual bool        on_dispatch(tib::editor_context& ctx, const char* name) override;
    virtual void        on_dispatched(tib::editor_context& ctx, const char* name) override;
    virtual void        on_cursor_emphasis(tib::editor_context& ctx, bool& emphasize) override;
    virtual void        on_input_changing(tib::editor_context& ctx, tib::input_change change) override;

    // key_tester
    virtual bool        is_bound(const char* seq, int32 len) override;
    virtual bool        accepts_mouse_input(mouse_input_type type) override;
    virtual bool        translate(const char* seq, int32 len, str_base& out) override;

    void                reset_generate_matches();
    void                reset_menu_completion();
    void                reselect_matches();
    void                reclassify(reclassify_reason why);
    void                try_suggest();
    void                force_update_internal(bool restrict=false);
#ifdef DEBUG
    bool                need_collect_words() const;
#endif
    void                maybe_collect_words();
    bool                notify_matches_ready(int32 generation_id, matches* matches);
    matches*            maybe_regenerate_matches(const char* needle, display_filter_flags flags);
    bool                call_lua_rl_global_function(const char* func_name);
    uint32              collect_words(const line_buffer& buffer, words& words, collect_words_mode mode) const;
    DWORD               get_input_hint_timeout() const;
    void                clear_input_hint_timeout();
    const input_hint*   get_input_hint() const;

    // Terminal resizes are handled after no resize has happened for a while,
    // or before anything else that may draw.
    bool                is_resize_pending() const { return m_resize_pending; }
    DWORD               get_resize_pending_timeout() const;
    void                flush_pending_resize();

private:
    typedef editor_module                       module;
    typedef fixed_array<editor_module*, 16>     modules;
    friend void update_matches();
    friend matches* get_mutable_matches(bool nosort);
    friend matches* maybe_regenerate_matches(const char* needle, display_filter_flags flags);
    friend bool is_regen_blocked();
    friend void before_display_readline();

    enum flags : uint8
    {
        flag_init           = 1 << 0,
        flag_editing        = 1 << 1,
        flag_generate       = 1 << 2,
        flag_restrict       = 1 << 3,
        flag_select         = 1 << 4,
        flag_eof            = 1 << 5,
    };

    struct key_t
    {
        void            reset() { memset(this, 0xff, sizeof(*this)); }
        uint32          word_index : 16;
        uint32          word_offset : 16;
        uint32          word_length : 16;
        uint32          cursor_pos : 16;
    };

    void                initialise();
    void                begin_line();
    void                end_line();
    void                collect_words();
    command_line_states collect_command_line_states();
    uint32              collect_words(words& words, matches_impl* matches, collect_words_mode mode, command_line_states& command_line_states);
    void                before_display_readline();
    void                maybe_send_oncommand_event();
    void                notify_matches_changed(const char* needle);
    matches*            get_mutable_matches(bool nosort=false);
    void                update_internal(bool force=false);
    void                update_input();
    void                select(input_idle* idle=nullptr);
    module::context     get_context() const;
    line_state          get_linestate() const;
    line_states         get_linestates() const;
    void                set_flag(uint8 flag);
    void                clear_flag(uint8 flag);
    bool                check_flag(uint8 flag) const;
    bool                maybe_handle_signal();

    static bool         is_key_same(const key_t& prev_key, const char* prev_line, int32 prev_length,
                                    const key_t& next_key, const char* next_line, int32 next_length,
                                    bool compare_cursor);

    desc                m_desc;
    rl_module           m_module;
    rl_buffer           m_buffer;
    word_collector      m_collector;
    modules             m_modules;
    match_generator*    m_generator = nullptr;
    hinter*             m_hinter = nullptr;
    word_classifier*    m_classifier = nullptr;
    input_idle*         m_idle = nullptr;
    resize_idle         m_resize_idle;
    bool                m_resize_pending = false;
    DWORD               m_resize_tick = 0;  // Tick count of most recent resize.
    input_hint          m_input_hint;
    word_classifications m_classifications;
    matches_impl        m_regen_matches;
    matches_impl        m_matches;
    char_reader_impl m_codepoint_reader;
    selectcomplete_impl m_selectcomplete;
    suggestionlist_impl m_suggestionlist;
    key_t               m_prev_key;
    uint8               m_flags = 0;
    int32               m_matches_generation_id = 0;
    str<64>             m_needle;

    prev_buffer         m_prev_generate;
    words               m_words;
    unsigned short      m_command_offset = 0;
    command_line_states m_command_line_states;
    line_buffer_fingerprint m_prev_words_buffer_fingerprint;

    bool                m_prev_plain = false;
    int32               m_prev_cursor = 0;
    prev_buffer         m_prev_classify;
    words               m_classify_words;

    str<16>             m_prev_command_word;
    line_buffer_fingerprint m_prev_command_buffer_fingerprint;
    bool                m_prev_command_word_quoted;

    bool                m_in_maybe_send_oncommand_event = false;

    const char*         m_override_needle = nullptr;
    words               m_override_words;
    command_line_states m_override_command_line_states;

#ifdef DEBUG
    bool                m_in_matches_ready = false;
    bool                m_in_try_suggest = false;
    bool                m_signaled = false;
#endif

    const char*         m_insert_on_begin = nullptr;

    // State for dispatch().
    uint8               m_dispatching = 0;
    // The g_tib object that the constructor pushed onto the terminal's target
    // stack.  The destructor pops this instead of g_tib->weak_from_this(), so
    // that it still pops the right entry if g_tib has been replaced since the
    // push.  key_dispatcher::pop_target() matches entries by owner, so
    // this works even if the pushed object has expired.  Popping a weak_ptr
    // to a different object would fail to find the entry and leave the stale
    // entry on top of the stack.
    std::weak_ptr<tib::dispatcher_target> m_tib_target;
};
