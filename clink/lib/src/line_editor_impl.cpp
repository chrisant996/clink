// Copyright (c) 2016 Martin Ridgers
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include <assert.h>
#include "line_editor_impl.h"
#include "line_buffer.h"
#include "match_generator.h"
#include "match_pipeline.h"
#include "pager.h"
#include "host_callbacks.h"
#include "reclassify.h"
#include "cmd_tokenisers.h"
#include "doskey.h"
#include "display_readline.h"
#include "clink_ctrlevent.h"
#include "clink_rl_signal.h"
#include "line_editor_integration.h"
#include "rl_integration.h"
#include "suggestions.h"
#include "recognizer.h"
#include "hinter.h"

#ifdef DEBUG
#include "ellipsify.h"
#include "terminal/ecma48_iter.h"
#endif

#include <core/base.h>
#include <core/os.h>
#include <core/path.h>
#include <core/str_iter.h>
#include <core/str_tokeniser.h>
#include <core/settings.h>
#include <core/log.h>
#include <terminal/terminal.h>
#include <terminal/terminal_in.h>
#include <terminal/terminal_out.h>
#include <terminal/input_idle.h>
#include <rl/rl_commands.h>
extern "C" {
#include <compat/config.h>
#include <readline/readline.h>
#include <readline/rlprivate.h>
#include <readline/rldefs.h>
#include <readline/history.h>
}

#include <tib.h>

//------------------------------------------------------------------------------
setting_bool g_comment_row_show_hints(
    "comment_row.show_hints",
    "Allow showing input hints in the comment row",
    false);

extern setting_bool g_classify_words;
extern setting_bool g_autosuggest_async;
extern setting_bool g_autosuggest_enable;
extern setting_bool g_history_autoexpand;
extern setting_enum g_expand_mode;
extern setting_bool g_history_show_preview;
extern setting_enum g_default_bindings;
extern setting_color g_color_histexpand;
extern bool g_debug_log_input_pipeline;
// TODO: line_editor_impl vs rl_module.
extern int32 g_suggestion_offset;
void before_display_readline();



//------------------------------------------------------------------------------
inline char get_closing_quote(const char* quote_pair)
{
    return quote_pair[1] ? quote_pair[1] : quote_pair[0];
}

//------------------------------------------------------------------------------
#ifdef TIB_TODO
static bool rl_vi_insert_mode_esc_special_case(int32 key)
{
    // This mirrors the conditions in the #if defined (VI_MODE) block in
    // _rl_dispatch_subseq() in readline.c.  This is so when `terminal.raw_esc`
    // is set the timeout hack can work for ESC in vi insertion mode.

    if (rl_editing_mode == vi_mode &&
        key == ESC &&
        _rl_keymap == vi_insertion_keymap &&
        _rl_keymap[key].type == ISKMAP &&
        (FUNCTION_TO_KEYMAP(_rl_keymap, key))[ANYOTHERKEY].type == ISFUNC &&
        (!RL_ISSTATE(RL_STATE_INPUTPENDING)) &&
        (!RL_ISSTATE(RL_STATE_MACROINPUT) || !_rl_peek_macro_key()) &&
        _rl_pushed_input_available() == 0 &&
        _rl_input_queued(0) == 0)
    {
        return true;
    }

    return false;
}
#endif



//------------------------------------------------------------------------------
line_editor* line_editor_create(const line_editor::desc& desc)
{
    if (!g_terminal) return nullptr;

    return new line_editor_impl(desc);
}

//------------------------------------------------------------------------------
void line_editor_destroy(line_editor* editor)
{
    assert(g_terminal); // Promote symmetry from callers.
    delete editor;
}



//------------------------------------------------------------------------------
void prev_buffer::set(const char* s, int32 len)
{
    free(m_ptr);

    m_ptr = (char*)malloc(len + 1);
    m_len = len;
    memcpy(m_ptr, s, len);
    m_ptr[len] = '\0';
}

//------------------------------------------------------------------------------
bool prev_buffer::equals(const char* s, int32 len) const
{
    return m_ptr && m_len == uint32(len) && memcmp(s, m_ptr, len) == 0 && !m_ptr[len];
}



//------------------------------------------------------------------------------
static void calc_history_expansions(const line_buffer& buffer, history_expansion*& list)
{
    list = nullptr;

    if (!g_history_autoexpand.get() || !g_expand_mode.get())
        return;

    const char* color = g_color_histexpand.get();
    if (!g_history_show_preview.get() && !(color && (*color)))
        return;

    // Counteract auto-suggestion, but restore it afterwards.
    char* p = const_cast<char*>(buffer.get_buffer());

    {
        // The history expansion library can have side effects on the global
        // history variables.  Must save and restore them.
        save_history_expansion_state();

        // Reset history offset so expansion is always relative to the end of
        // the history list.
        using_history();

        // Perform history expansion.
        char* output = nullptr;
        history_return_expansions = true;
        history_expand(p, &output);
        free(output);

        // Restore global history variables.
        restore_history_expansion_state();
    }

    list = history_expansions;
    history_expansions = nullptr;
}

//------------------------------------------------------------------------------
static void classify_history_expansions(const history_expansion* list, word_classifications& classifications)
{
    if (!list)
        return;

    if (is_null_or_empty(g_color_histexpand.get()))
        return;

    char face = FACE_HISTEXPAND1;
    for (const history_expansion* e = list; e; e = e->next)
    {
        classifications.apply_face(false, e->start, e->len, face, true);
        // Alternate face codes to separate the hyperlinks.
        face = FACE_HISTEXPAND1 + ((FACE_HISTEXPAND2 - FACE_HISTEXPAND1) - (face - FACE_HISTEXPAND1));
        assert(face == FACE_HISTEXPAND1 || face == FACE_HISTEXPAND2);
    }
}



//------------------------------------------------------------------------------
static bool is_endword_tilde(const line_state& line)
{
    // Tilde expansion is quirky:
    //  - Tilde by itself should generate completions.
    //  - Tilde followed by a path separator should generate completions.
    //  - Tilde followed by anything else should not.
    //  - Tilde by itself should not list possible completions.
    // Any time the end word is just a tilde it means it could be a bare tilde
    // or a tilde followed by something other than a path separator.  Since that
    // has conditional behavior, it violates the principle that generators
    // produce consistent results without being influenced by the word prefix.
    // Therefore it's necessary to reset match generation so subsequent
    // completions can work.

    bool tilde = false;
    for (uint32 offset = line.get_end_word_offset(); true; ++offset)
    {
        if (offset > line.get_cursor())
            break;
        if (offset == line.get_cursor())
            return tilde;

        char c = line.get_line()[offset];
        if (c == '"')
            continue;
        if (c == '~' && !tilde)
        {
            tilde = true;
            continue;
        }
        break;
    }

    return false;
}

//------------------------------------------------------------------------------
line_editor_impl::line_editor_impl(const desc& desc)
: m_desc(desc)
, m_collector(desc.command_tokeniser, desc.word_tokeniser, desc.get_quote_pair())
, m_pager(std::make_shared<pager_impl>(*this))
, m_suggestionlist(*this)
{
    assert(!g_textlist);
    g_textlist = std::make_shared<textlist_impl>(*this);

    add_module(m_module);
    add_module(*m_pager);
    add_module(m_selectcomplete);
    add_module(*g_textlist);
    add_module(m_suggestionlist);
    add_module(m_codepoint_reader);

    assert(g_terminal);

    g_tib->set_callbacks(this);

    // Remember the exact target pushed, so the destructor can pop it (see
    // m_tib_target in the header).
    m_tib_target = g_tib->weak_from_this();
    g_terminal->push_target(m_tib_target);

    key_tester* old_tester = g_terminal->get_in()->set_key_tester(this);
    assert(!old_tester);
}

//------------------------------------------------------------------------------
line_editor_impl::~line_editor_impl()
{
    // Ensure cleanup if/when clatch's REQUIRE throws.
    if (check_flag(flag_editing))
        end_line();

    g_tib->set_callbacks(nullptr);

    assert(g_terminal);
    if (g_terminal)
    {
        // Pop m_tib_target rather than g_tib->weak_from_this(); see
        // m_tib_target in the header.
        g_terminal->pop_target(m_tib_target);
        g_terminal->get_in()->set_key_tester(nullptr);
    }

    g_textlist.reset();
}

//------------------------------------------------------------------------------
void line_editor_impl::initialise()
{
    if (check_flag(flag_init))
        return;

    struct : public editor_module::binder {
        virtual int32 get_group(const char* name) const override
        {
            return binder->get_group(name);
        }

        virtual int32 create_group(const char* name) override
        {
            return binder->create_group(name);
        }

        virtual bool bind(uint32 group, const char* chord, uint8 key, bool has_params=false) override
        {
            return binder->bind(group, chord, *module, key, has_params);
        }

        ::binder*       binder;
        editor_module*  module;
    } binder_impl;

    binder_impl.binder = &m_binder;
    for (auto* module : m_modules)
    {
        binder_impl.module = module;
        module->bind_input(binder_impl);
    }

    set_flag(flag_init);
}

//------------------------------------------------------------------------------
void line_editor_impl::begin_line()
{
    {
        str<16> tmp;
        os::get_env("CLINK_LOG_INPUT_PIPELINE", tmp);
        g_debug_log_input_pipeline = (atoi(tmp.c_str()) > 0);
    }

    clear_flag(~flag_init);
    set_flag(flag_editing);

    assert(!m_in_maybe_send_oncommand_event);
    m_in_maybe_send_oncommand_event = false;

#ifdef DEBUG
    m_in_matches_ready = false;
    m_in_try_suggest = false;
    m_signaled = false;
#endif

    m_bind_resolver.reset();
    m_command_offset = 0;
    m_prev_key.reset();

    set_active_line_editor(this, m_desc.callbacks);

    match_pipeline pipeline(m_matches);
    pipeline.reset();

    assert(tib_terminal_bridge::get());
    assert(tib_terminal_bridge::get() == g_terminal);
    tib_terminal_bridge::get()->begin();
    m_terminal = g_terminal;
    assert(m_terminal);

    g_tib->set_callbacks(this);
    m_buffer.begin_line();

    static bool s_discover_terminal = true;
    if (s_discover_terminal)
    {
        s_discover_terminal = false;
        terminal_discover_config(m_terminal->get_in());
    }
    init_display_accumulator();

    m_prev_generate.clear();
    m_prev_plain = false;
    m_prev_cursor = 0;
    m_prev_classify.clear();
    m_prev_command_word.clear();
    m_prev_command_buffer_fingerprint.clear();
    m_prev_command_word_quoted = false;

    m_words.clear();
    m_command_line_states.clear();
    m_prev_words_buffer_fingerprint.clear();
    m_classify_words.clear();

    m_override_needle = nullptr;
    m_override_words.clear();
    m_override_command_line_states.clear();

    defer_refilter(false);

    editor_module::context context = get_context();
    for (auto module : m_modules)
        module->on_begin_line(context);
}

//------------------------------------------------------------------------------
void line_editor_impl::end_line()
{
    assert(check_flag(flag_editing));

    for (auto i = m_modules.rbegin(), n = m_modules.rend(); i != n; ++i)
        i->on_end_line();

    m_bind_resolver.set_group(m_binder.get_group()); // TODO-TIB: why?
    m_buffer.end_line();
    g_tib->set_callbacks(nullptr);
    m_terminal->end();
    m_terminal = nullptr;

    m_words.clear();
    m_command_line_states.clear();
    m_classify_words.clear();

    set_active_line_editor(nullptr, nullptr);

    clear_flag(flag_editing);

    assert(!m_in_maybe_send_oncommand_event);
    m_in_maybe_send_oncommand_event = false;

    assert(!m_in_matches_ready);
    assert(!m_buffer.has_override());
}

//------------------------------------------------------------------------------
bool line_editor_impl::add_module(editor_module& module)
{
    // Don't add duplicates.  This mainly matters for the test program.
    for (const auto& m : m_modules)
    {
        if (m == &module)
            return true;
    }

    // Add the module at the back of the list.
    editor_module** slot = m_modules.push_back();
    return (slot != nullptr) ? *slot = &module, true : false;
}

//------------------------------------------------------------------------------
void line_editor_impl::set_generator(match_generator& generator)
{
    m_generator = &generator;
    m_regen_matches.set_generator(&generator);
    m_matches.set_generator(&generator);
}

//------------------------------------------------------------------------------
void line_editor_impl::set_hinter(hinter& hinter)
{
    m_hinter = &hinter;
}

//------------------------------------------------------------------------------
void line_editor_impl::set_classifier(word_classifier& classifier)
{
    m_classifier = &classifier;
}

//------------------------------------------------------------------------------
void line_editor_impl::set_input_idle(input_idle* idle)
{
    m_idle = idle;
}

//------------------------------------------------------------------------------
void line_editor_impl::set_prompt(const char* prompt, const char* rprompt, bool redisplay, bool transient)
{
    m_desc.prompt = prompt;
    m_module.set_prompt(prompt, rprompt, redisplay, transient);
}

//------------------------------------------------------------------------------
bool line_editor_impl::get_line(str_base& out)
{
    if (check_flag(flag_editing))
        end_line();

    if (check_flag(flag_eof))
    {
        out.clear();
        return false;
    }

    m_module.next_line(out);
    return true;
}

//------------------------------------------------------------------------------
bool line_editor_impl::edit(str_base& out, bool edit)
{
    if (!check_flag(flag_editing))
        m_insert_on_begin = out.c_str();

    if (edit)
    {
        // Update first so the init state goes through.
        while (update())
            select(m_idle);
    }
    else
    {
        update();
// TODO-TIB: test this.
        assert(false);
        clink_newline(0, 0);
    }

    return get_line(out);
}

//------------------------------------------------------------------------------
void line_editor_impl::override_line(const char* line, const char* needle, int32 point)
{
    assert(!line || !m_buffer.has_override());
    assert(!line || point >= 0);
    assert(!line || point <= strlen(line));

    m_buffer.override(line, point);
    m_override_needle = line ? needle : nullptr;

    m_override_words.clear();
    m_override_command_line_states.clear();
    if (line)
    {
        collect_words(m_override_words, &m_matches, collect_words_mode::stop_at_cursor, m_override_command_line_states);
        set_flag(flag_generate);
    }
}

//------------------------------------------------------------------------------
#ifdef DEBUG
bool line_editor_impl::is_line_overridden()
{
    return m_buffer.has_override();
}
#endif

//------------------------------------------------------------------------------
bool line_editor_impl::update()
{
    if (!check_flag(flag_init))
        initialise();

    if (!check_flag(flag_editing))
    {
        begin_line();
        if (m_insert_on_begin)
        {
            m_buffer.insert(m_insert_on_begin);
            m_buffer.draw();
            m_insert_on_begin = nullptr;
        }
        update_internal(true/*force*/);
        return true;
    }

    update_input();

    maybe_handle_signal();

    if (!check_flag(flag_editing))
        return false;

    update_internal();
    return true;
}

//------------------------------------------------------------------------------
void line_editor_impl::reset_generate_matches()
{
    set_flag(flag_generate);
    set_flag(flag_select);
    m_prev_key.reset();
    m_prev_generate.clear();
}

//------------------------------------------------------------------------------
void line_editor_impl::reset_menu_completion()
{
    // Force freeing any cached matches.  This is called when a delayinit
    // function updates an argmatcher, which can change what completions will
    // be generated.
    //
    // NOTE:  The -2 means "only reset if no matches" -- if it reset after a
    // match had already been inserted then it would leave the current match
    // inserted in the argument slot and start generating completions for the
    // NEXT argument slot.
    rl_menu_complete(-1, -2);
    rl_old_menu_complete(-1, -2);
}

//------------------------------------------------------------------------------
void line_editor_impl::reselect_matches()
{
    set_flag(flag_select);
}

//------------------------------------------------------------------------------
void line_editor_impl::force_update_internal(bool restrict)
{
    update_internal(true/*force*/);
    if (restrict) set_flag(flag_restrict);
    set_flag(flag_select);
}

//------------------------------------------------------------------------------
#ifdef DEBUG
bool line_editor_impl::need_collect_words() const
{
    return !(m_buffer.get_fingerprint() == m_prev_words_buffer_fingerprint);
}
#endif

//------------------------------------------------------------------------------
void line_editor_impl::maybe_collect_words()
{
    const line_buffer_fingerprint fp = m_buffer.get_fingerprint();
    if (!(fp == m_prev_words_buffer_fingerprint))
        force_update_internal(false);
}

//------------------------------------------------------------------------------
bool line_editor_impl::notify_matches_ready(int32 generation_id, matches* matches)
{
    // Parameter prompts generate their own matches; deferred command-line
    // generators must not replace them or clear flag_generate.
    if (g_tib->is_read_parameter())
        return false;

#ifdef DEBUG
    assert(!m_in_matches_ready);
    rollback<bool> rb(m_in_matches_ready, true);
#endif

    // The generation matches, then use the newly generated matches.
    if (matches && generation_id == m_matches_generation_id)
    {
        assert(&m_matches != matches);
        m_matches.transfer(static_cast<matches_impl&>(*matches));
        m_matches.done_building();
        clear_flag(flag_generate);
        if (get_log_generators())
        {
            str<> tmp;
            int32 i = 0;
            for (matches_iter iter = m_matches.get_iter(); iter.next(); i++)
            {
                if (i >= 5)
                {
                    tmp.concat(", ...");
                    break;
                }
                else if (i > 0)
                    tmp.concat(", ");
                else
                    tmp.concat(" -> ");
                tmp.concat(iter.get_match());
            }
            assert(generation_id == m_matches.get_generation_id());
            LOG("TRANSFERED MATCHES: %u matches, gen %d%s%s", m_matches.get_match_count(), m_matches.get_generation_id(), m_matches.is_volatile() ? ", *VOLATILE*" : "", tmp.c_str());
        }
    }
    else
    {
        // There's a newer generation id, so force a new suggestion, since the
        // newer generation id's autosuggest will have been canceled due to the
        // match generator coroutine that was already running, and which has
        // just now signaled its completion.
        if (get_log_generators())
        {
            LOG("CLEAR MATCHES: matches gen %d vs editor gen %d", generation_id, m_matches_generation_id);
        }
        clear_suggestion();
    }

    // Trigger generating suggestion again.
    {
        // Don't generate matches again unless the input line has changed;
        // notify_matches_ready() is called when matches become available, but
        // try_suggest() invokes match generation when needed.  Volatile
        // matches can create an infinite cycle of notifying and regenerating.
        ignore_volatile_matches ignore(m_matches);
        try_suggest();
    }

    return true;
}

//------------------------------------------------------------------------------
void line_editor_impl::notify_matches_changed(const char* needle)
{
    line_state line = get_linestate();
    editor_module::context context = get_context();
    for (auto module : m_modules)
        module->on_matches_changed(context, line, needle);
}

//------------------------------------------------------------------------------
void line_editor_impl::update_matches()
{
    if (m_matches.is_volatile() || is_globbing_wild())
        reset_generate_matches();

    maybe_collect_words();

    // Get flag states because we're about to clear them.
    const bool generate = check_flag(flag_generate);
    const bool restrict = check_flag(flag_restrict);
    const bool select = (generate ||
                         restrict ||
                         check_flag(flag_select) ||
                         m_matches.get_completion_type() != rl_completion_type);

    // Clear flag states before running generators, so that generators can use
    // reset_generate_matches().
    clear_flag(flag_generate);
    clear_flag(flag_restrict);
    clear_flag(flag_select);

    if (generate)
    {
        const auto linestates = get_linestates();
        match_pipeline pipeline(m_matches);
        pipeline.reset();
        pipeline.generate(linestates, m_generator);
    }

    if (restrict && !m_buffer.has_override())
    {
        match_pipeline pipeline(m_matches);

        // Strip quotes so `"foo\"ba` can complete to `"foo\bar"`.  Stripping
        // quotes may seem surprising, but it's what CMD does and it works well.
        str_moveable tmp;
        concat_strip_quotes(tmp, m_needle.c_str(), m_needle.length());

        bool just_tilde = false;
        if (rl_complete_with_tilde_expansion && tmp.c_str()[0] == '~')
        {
            just_tilde = !tmp.c_str()[1];
            if (!path::tilde_expand(tmp))
                just_tilde = false;
            else if (just_tilde)
                path::maybe_strip_last_separator(tmp);
        }

        m_needle = tmp.c_str();
        if (!is_literal_wild() && !just_tilde)
            m_needle.concat("*", 1);
        pipeline.restrict(m_needle);
    }

    if (select)
    {
        const char* needle = m_buffer.has_override() ? m_override_needle : m_needle.c_str();
        match_pipeline pipeline(m_matches);
        pipeline.select(needle);
        pipeline.sort();
    }

    // Tell all the modules that the matches changed.
    if (generate || restrict || select)
    {
        const char* needle = m_buffer.has_override() ? m_override_needle : m_needle.c_str();
        notify_matches_changed(needle);
    }
}

//------------------------------------------------------------------------------
matches* line_editor_impl::maybe_regenerate_matches(const char* needle, display_filter_flags flags)
{
    if (is_reading_named_command() || m_matches.is_regen_blocked())
        return nullptr;

    // Check if a match display filter is active.
    matches_impl& regen = m_regen_matches;
    bool old_filtering = false;
    if (!regen.match_display_filter(nullptr, nullptr, nullptr, flags, &old_filtering))
        return nullptr;

#ifdef DEBUG
    int32 debug_filter = dbg_get_env_int("DEBUG_FILTER");
    if (debug_filter) puts("REGENERATE_MATCHES");
#endif

    command_line_states command_line_states;
    words words;
    uint32 command_offset = collect_words(words, &regen, collect_words_mode::stop_at_cursor, command_line_states);

    match_pipeline pipeline(regen);
    pipeline.reset();

#ifdef DEBUG
    if (debug_filter) puts("-- GENERATE");
#endif

    const auto linestates = command_line_states.get_linestates(m_buffer);
    pipeline.generate(linestates, m_generator, old_filtering);

#ifdef DEBUG
    if (debug_filter) puts("-- SELECT");
#endif

    pipeline.select(needle);
    pipeline.sort();

#ifdef DEBUG
    if (debug_filter)
    {
        matches_iter iter = regen.get_iter();
        while (iter.next())
            printf("match '%s'\n", iter.get_match());
        puts("-- DONE");
    }
#endif

    // Tell all the modules that the matches changed.
    notify_matches_changed(needle);

    if (old_filtering)
    {
        // Using old_filtering lets deprecated generators filter based on the
        // input needle.  That poisons the collected matches for any other use,
        // so the matches must be reset.
        reset_generate_matches();
    }

    return &regen;
}

//------------------------------------------------------------------------------
void line_editor_impl::dispatch(int32 bind_group)
{
    assert(check_flag(flag_init));
    assert(check_flag(flag_editing));

    // Claim any pending binding, otherwise we'll try to dispatch it again.

    if (m_pending_binding)
        m_pending_binding->claim();

    // Handle one input.

    const int32 prev_bind_group = m_bind_resolver.get_group();
    m_bind_resolver.set_group(bind_group);

    const bool was_signaled = clink_is_signaled();

    m_dispatching++;

    do
    {
        select();
        m_invalid_dispatch = false;
    }
    while (!update_input() || m_invalid_dispatch);

    m_dispatching--;

    assert(check_flag(flag_editing));

    m_bind_resolver.set_group(prev_bind_group);
}

//------------------------------------------------------------------------------
bool line_editor_impl::available(uint32 timeout)
{
    assert(check_flag(flag_init));
    return tib::term_in_avail(timeout);
}

//------------------------------------------------------------------------------
int32 line_editor_impl::peek()
{
    assert(check_flag(flag_init));
    return tib::term_in_peek();
}

//------------------------------------------------------------------------------
bool line_editor_impl::dispatch_input()
{
    assert(check_flag(flag_init));
    assert(check_flag(flag_editing));

    rollback<uint8> rb_dispatching(m_dispatching, m_dispatching + 1);

    select();

    if (clink_is_signaled())
        return false;

    if (m_terminal->timeout_pending())
    {
        m_terminal->dispatch_timeout();
        return true;
    }

    const int32 key = tib::term_in();
    if (g_debug_log_input_pipeline)
        LOG("INPUT editor.nested read key=%d (0x%02x '%c')", key, key, key);

    switch (key)
    {
    case terminal_in::input_none:
        return true;
    case terminal_in::input_terminal_resize:
        {
            assert(g_terminal);
            int32 columns = g_terminal->get_out()->get_columns();
            int32 rows = g_terminal->get_out()->get_rows();
            editor_module::context context = get_context();
            for (auto* module : m_modules)
                module->on_terminal_resize(columns, rows, context);
        }
        return true;
    }

    if (!terminal_in::is_input_byte(key))
        return false;

    m_terminal->dispatch(uint8(key));
    return true;
}

//------------------------------------------------------------------------------
bool line_editor_impl::is_bound(const char* seq, int32 len)
{
    // Check if clink has a binding; these override tib.
    int32 bound = m_bind_resolver.is_bound(seq, len);
    if (bound != 0)
        return (bound > 0);

    // Check if tib has a binding.
    return m_module.is_bound(seq, len);
}

//------------------------------------------------------------------------------
bool line_editor_impl::accepts_mouse_input(mouse_input_type type)
{
    if (m_pager->is_active())
        return false;
    if (m_selectcomplete.is_active())
        return m_selectcomplete.accepts_mouse_input(type);
    if (g_textlist && g_textlist->is_active())
        return g_textlist->accepts_mouse_input(type);
    if (m_suggestionlist.is_active())
        return m_suggestionlist.accepts_mouse_input(type) || m_module.accepts_mouse_input(type);
    if (m_bind_resolver.get_group() == m_binder.get_group())
        return m_module.accepts_mouse_input(type);
    return false;
}

//------------------------------------------------------------------------------
bool line_editor_impl::translate(const char* seq, int32 len, str_base& out)
{
    return m_module.translate(seq, len, out);
}

//------------------------------------------------------------------------------
// Returns false when a chord is in progress, otherwise returns true.  This is
// to help dispatch() be able to dispatch an entire chord.
bool line_editor_impl::update_input()
{
    if (maybe_handle_signal())
        return true;

    if (m_terminal->timeout_pending())
    {
        if (m_terminal->dispatch_timeout())
        {
// TODO-TIB: this shouldn't need to directly check g_tib.  clink_accept_line
// is still missing the analog to the rl_callback_handler_install handle which
// called `rl_module::get()->done(line);`.
            if (g_tib->is_done())
            {
                m_module.accept_line();
                if (!m_dispatching)
                {
                    // Timeout dispatch runs outside on_input(), so no module
                    // result will finish the line for us.
                    before_display_readline();
                    end_line();
                }
            }
            else
                m_buffer.draw();
        }
        return true;
    }

    // Give modules a chance to reassert themselves.  For example, the
    // suggestionlist_impl responds by re-enabling itself after having been
    // disabled by end_prompt_lf() or by selectcomplete_impl.
    if (!m_dispatching)
    {
        int32 bind_group = m_bind_resolver.get_group();
        for (auto* module : m_modules)
            module->on_need_input(bind_group);
        m_bind_resolver.set_group(bind_group);
    }

    assert(!m_module.is_done());

    int32 key;
    {
        key = tib::term_in();
        if (g_debug_log_input_pipeline)
            LOG("INPUT editor.read key=%d (0x%02x '%c') group=%d", key, key, key, m_bind_resolver.get_group());

        if (key == terminal_in::input_terminal_resize)
        {
            assert(g_terminal);
            int32 columns = g_terminal->get_out()->get_columns();
            int32 rows = g_terminal->get_out()->get_rows();
            editor_module::context context = get_context();
            for (auto* module : m_modules)
                module->on_terminal_resize(columns, rows, context);
        }

        if (key == terminal_in::input_abort)
        {
            if (!m_dispatching)
            {
                m_buffer.reset();
                end_line();
            }
            return true;
        }

        if (key == terminal_in::input_exit)
        {
            if (!m_dispatching)
            {
                m_buffer.reset();
                m_buffer.insert("exit 0");
#ifdef DEBUG
                ignore_column_in_uninit_display_readline();
#endif
                end_line();
            }
            return true;
        }
    }

    if (!terminal_in::is_input_byte(key))
        return true;

#ifdef DEBUG
#ifdef DEBUG_BIND_RESOLVER
    str_moveable group_name;
    if (!m_bind_resolver.get_group_name(group_name))
        group_name.format("<unknown group %d>", m_bind_resolver.get_group());
    dbg_printf_row(-1, "bind_resolver:  group '%s' (%d), key 0x%02x ('%c'), multikey %s",
        group_name.c_str(), m_bind_resolver.get_group(),
        key, (key < 32) ? '.' : key,
        m_module.pending_input() ? "true" : "false");
#endif
#endif

    // `quoted-insert` should always behave as though the key resolved a
    // binding, to ensure that tib gets to handle the key (even Esc).
    if (!m_bind_resolver.step(key) &&
        !m_module.is_quoted_insert_pending()
#ifdef TIB_TODO
        && !rl_vi_insert_mode_esc_special_case(key)
#endif
        )
    {
        if (g_debug_log_input_pipeline)
            LOG("INPUT editor.binding prefix key=%d group=%d", key, m_bind_resolver.get_group());
        return false;
    }

    struct result_impl : public editor_module::result
    {
        enum
        {
            flag_pass       = 1 << 0,
            flag_invalid    = 1 << 1,
            flag_done       = 1 << 2,
            flag_eof        = 1 << 3,
            flag_redraw     = 1 << 4,
        };

        virtual void    pass() override                           { flags |= flag_pass; }
        virtual void    loop() override                           { flags |= flag_invalid; }
        virtual void    done(bool eof) override                   { flags |= flag_done|(eof ? flag_eof : 0); }
        virtual void    redraw() override                         { flags |= flag_redraw; }
        virtual int32   set_bind_group(int32 id) override         { int32 t = group; group = id; return t; }
        unsigned short  group;  //        <! MSVC bugs; see connect
        uint8           flags;  // = 0;   <! issues about C2905
    };

    // Process what a result_impl has collected.  Returns false if the line
    // is no longer being edited.
    const auto apply_result = [this](const result_impl& result) -> bool
    {
        m_bind_resolver.set_group(result.group);

        if (m_dispatching)
        {
            if (result.flags & result_impl::flag_invalid)
                m_invalid_dispatch = true;
        }
        else
        {
            if (result.flags & result_impl::flag_done)
            {
                end_line();

                if (result.flags & result_impl::flag_eof)
                    set_flag(flag_eof);
            }

            if (!check_flag(flag_editing))
                return false;
        }

        if (result.flags & result_impl::flag_redraw)
            m_buffer.redraw();
        return true;
    };

    bool claimed = false;
    while (auto binding = m_bind_resolver.next())
    {
        // Binding found, dispatch it off to the module.
        result_impl result;
        result.flags = 0;
        result.group = m_bind_resolver.get_group();

        str<16> chord;
        editor_module* module = binding.get_module();
        uint8 id = binding.get_id();
        binding.get_chord(chord);

        if (g_debug_log_input_pipeline)
        {
            LOG("INPUT editor.binding id=%u chord_len=%u first=0x%02x group=%d more=%d",
                id, chord.length(), chord.length() ? uint8(chord.c_str()[0]) : 0,
                m_bind_resolver.get_group(), m_bind_resolver.more_than(chord.length()));
        }

        {
            rollback<bind_resolver::binding*> _(m_pending_binding, &binding);

            editor_module::context context = get_context();
            editor_module::input input = { chord.c_str(), uint32(chord.length()), id, m_bind_resolver.more_than(uint32(chord.length())), binding.get_params() };
            module->on_input(input, result, context);

            if (clink_is_signaled())
                return true;
        }

        if (binding) // May have been claimed already by dispatch() inside on_input().
        {
            if (result.flags & result_impl::flag_pass)
            {
                m_bind_resolver.set_group(result.group);

                // win_terminal_in avoids producing input that won't be handled.
                // But it can't predict when result.pass() might be used, so the
                // onus is on the pass() caller to make sure passing the binding
                // upstream won't leave it unhandled.  If it's unhandled, then
                // the key sequence gets split at the point of mismatch, and the
                // rest gets interpreted as a separate key sequence.
                //
                // For example, mouse input can be especially susceptible.
                continue;
            }
            binding.claim();
        }
        claimed = true;

        if (!apply_result(result))
            return true;
    }

    // Input that isn't claimed by a binding in the default group goes to tib,
    // via the rl_module.
    if (!claimed && m_bind_resolver.get_group() == m_binder.get_group())
    {
        result_impl result;
        result.flags = 0;
        result.group = m_bind_resolver.get_group();

        {
            editor_module::context context = get_context();
            m_module.dispatch_key(uint8(key), result, context);

            if (clink_is_signaled())
                return true;
        }

        if (!apply_result(result))
            return true;
    }

    m_buffer.draw();
    return true;
}

//------------------------------------------------------------------------------
void line_editor_impl::collect_words()
{
    m_prev_words_buffer_fingerprint = m_buffer.get_fingerprint();
    m_command_offset = collect_words(m_words, &m_matches, collect_words_mode::stop_at_cursor, m_command_line_states);
}

//------------------------------------------------------------------------------
command_line_states line_editor_impl::collect_command_line_states()
{
    command_line_states command_line_states;
    collect_words(m_classify_words, nullptr, collect_words_mode::whole_command, command_line_states);
    return command_line_states;
}

//------------------------------------------------------------------------------
#ifdef DEBUG
static void print_words(tib_terminal_bridge& terminal, int32 row, bool after_break, const words& words, const rl_buffer& buffer)
{
    str<> tmp;
    if (words.size() > 0)
    {
        bool command = true;
        int32 i_word = 1;
        const char* tag = after_break ? "after word break info:  " : "collected words:        ";
        tmp.format("\x1b[s\x1b[%dH%s", row, tag);
        terminal.write(tmp.c_str(), tmp.length());
        for (auto const& w : words)
        {
            tmp.format("\x1b[90m%u\x1b[m", i_word);
            terminal.write(tmp.c_str(), tmp.length());

            const char* q = w.quoted ? "\"" : "";
            const char* color = "37";
            if (w.command_word)
            {
                command = true;
                terminal.write("!");
            }
            if (w.is_redir_arg)
            {
                terminal.write(">");
                color = "33";
            }
            if (command && !w.is_redir_arg)
            {
                command = false;
                color = "4;32";
            }
            if (after_break && i_word == words.size())
                color = "35";
            tmp.format("%s\x1b[0;%s;7m%.*s\x1b[m%s ", q, color, w.length, buffer.get_buffer() + w.offset, q);
            terminal.write(tmp.c_str(), tmp.length());
            i_word++;
        }
        terminal.write("\x1b[K\x1b[u");
    }
    else if (!after_break)
    {
        tmp.format("\x1b[s\x1b[%dH\x1b[mno words collected\x1b[K\x1b[u", row);
        terminal.write(tmp.c_str(), tmp.length());
        tmp.format("\x1b[s\x1b[%dH\x1b[m\x1b[K\x1b[u", row + 1);
        terminal.write(tmp.c_str(), tmp.length());
    }
}
#endif

//------------------------------------------------------------------------------
uint32 line_editor_impl::collect_words(words& words, matches_impl* matches, collect_words_mode mode, command_line_states& command_line_states)
{
    commands commands;
    uint32 command_offset = m_collector.collect_words(m_buffer, words, mode, &commands);
    command_line_states.set(m_buffer, words, mode, commands);

#ifdef DEBUG
    const bool stop_at_cursor = (mode == collect_words_mode::stop_at_cursor);
    int32 dbg_row_stop = dbg_get_env_int("DEBUG_COLLECTWORDS");
    int32 dbg_row_whole = dbg_get_env_int("DEBUG_COLLECTWORDS_CLASSIFY");
    if (dbg_row_stop && dbg_row_whole)
    {
        // Don't let the two debug output modes overlap.
        if (dbg_row_whole == dbg_row_stop)
            ++dbg_row_stop;
        else if (dbg_row_whole == dbg_row_stop + 1)
            ++dbg_row_whole;
    }
    const int32 dbg_row = stop_at_cursor ? dbg_row_stop : dbg_row_whole;
    str<> tmp1;
    str<> tmp2;
    if (dbg_row > 0)
    {
        print_words(*m_terminal, dbg_row, false, words, m_buffer);
    }
#endif

    // The last word can be split by the match generators, to influence word
    // breaks. This is a little clunky but works well enough.  And because
    // "nowordbreakchars" allows unbreaking adjacent words and internal CMD
    // commands use different nowordbreakchars than other commands, it's now
    // necessary to call get_word_break_info() even when the last word is
    // empty.
    if (mode == collect_words_mode::stop_at_cursor)
    {
        word_break_info break_info;
        if (m_generator && !is_reading_named_command())
            m_generator->get_word_break_info(command_line_states.get_linestate(m_buffer), break_info);
        const uint32 end_word_offset = command_line_states.break_end_word(break_info.truncate, break_info.keep, break_info.discard);

#ifdef DEBUG
        if (dbg_row > 0)
        {
            auto const& after_break_words = command_line_states.get_linestate(m_buffer).get_words();
            print_words(*m_terminal, dbg_row + 1, true, after_break_words, m_buffer);
        }
#endif

        // Need to coordinate with Readline when we redefine word breaks.
        assert(matches);
        matches->set_word_break_position(end_word_offset);
    }

    words.clear();
    for (const auto& w : command_line_states.get_linestate(m_buffer).get_words())
        words.emplace_back(w);

    return command_offset;
}

//------------------------------------------------------------------------------
void line_editor_impl::provide_faces(const tib::input_buffer& buffer, tib::cstring& faces)
{
    m_module.provide_faces(buffer, faces);
}

//------------------------------------------------------------------------------
const char* line_editor_impl::get_face_def(const tib::input_buffer& buffer, char face)
{
    return m_module.get_face_def(face);
}

//------------------------------------------------------------------------------
const char* line_editor_impl::get_face_hyperlink(char face)
{
    return m_module.get_face_hyperlink(face);
}

//------------------------------------------------------------------------------
void line_editor_impl::do_display(tib::editor_context& ctx)
{
    display_readline();
}

//------------------------------------------------------------------------------
bool line_editor_impl::on_dispatch(tib::editor_context& ctx, const char* name)
{
    return luafunc_hook_func(name);
}

//------------------------------------------------------------------------------
void line_editor_impl::on_dispatched(tib::editor_context& ctx, const char* name)
{
    last_command_hook_func(!!name);
}

//------------------------------------------------------------------------------
void line_editor_impl::before_display_readline()
{
    if (!is_display_readline_initialized())
        return;

    str<> suffix;
    const char* usage;
    uint16 width;
    if (get_visible_suggestion(suffix, &usage, &width))
    {
        g_tib->set_suggestion_text(suffix.c_str(), suffix.length());
        g_tib->set_usage_text(usage, width);
    }
    else
    {
        g_tib->set_suggestion_text(nullptr);
        g_tib->set_usage_text(nullptr, 0);
    }

    // Skip parsing if the line buffer hasn't changed.
// TODO-TIB: special states.
    const bool plain = !!RL_ISSTATE(RL_STATE_NSEARCH|RL_STATE_READSTR);
    const bool plain_changed = (m_prev_plain != plain);
    const bool buffer_changed = (plain_changed || !m_prev_classify.equals(m_buffer.get_buffer(), m_buffer.get_length()));
    const bool skip_classifier = (!m_classifier || !buffer_changed);
    const bool skip_hinter = (!m_hinter || !g_comment_row_show_hints.get() || (!buffer_changed && m_prev_cursor == m_buffer.get_cursor()));
    if (skip_classifier && skip_hinter)
        return;

    bool calced_history_expansions = false;
    history_expansion* list = nullptr;
    command_line_states command_line_states = ((!skip_classifier && !plain) || (!skip_hinter)) ? collect_command_line_states() : ::command_line_states();

    if (!skip_classifier)
    {
        // Hang on to the old classifications so it's possible to detect changes.
        word_classifications old_classifications(std::move(m_classifications));
        m_classifications.init(m_buffer.get_length(), &old_classifications, m_module.is_showing_argmatchers());

#ifdef DEBUG
        const int32 dbgrow = dbg_get_env_int("DEBUG_CLASSIFY");
        const bool dbg_word_classes = !!dbgrow;
#else
        const bool dbg_word_classes = false;
#endif

        if (plain)
        {
            m_classifications.apply_face(false, 0, m_buffer.get_length(), tib::FACE_DEFAULT, true);
        }
        else
        {
            // Use the full line; don't stop at the cursor.
            m_classifier->classify(command_line_states.get_linestates(m_buffer), m_classifications, dbg_word_classes);
            if (g_history_autoexpand.get() &&
                g_expand_mode.get() &&
                (g_history_show_preview.get() ||
                !is_null_or_empty(g_color_histexpand.get())))
            {
                calc_history_expansions(m_buffer, list);
                classify_history_expansions(list, m_classifications);
                set_history_expansions(list);
                calced_history_expansions = true;
            }
        }

        m_classifications.finish();

#ifdef DEBUG
        if (dbgrow)
        {
            str<> c;
            str<> f;
            str<> tmp;
            static const char *const word_class_name[] = {"oother", "uunrecognized", "xexecutable", "ccommand", "ddoskey", "aarg", "fflag", "nnone"};
            static_assert(sizeof_array(word_class_name) == int32(word_class::max), "word_class flag count mismatch");
            const std::vector<word_class_info>* test_infos = m_classifications.get_test_infos();
            if (test_infos)
            {
                for (uint32 i = 0; i < test_infos->size(); ++i)
                {
                    const word_class wc = (*test_infos)[i].word_class;
                    if (wc < word_class::max)
                    {
                        const char* m = (*test_infos)[i].argmatcher ? "m" : "";
                        tmp.format(" \x1b[90m%d\x1b[m\x1b[7m%s%c\x1b[m", i + 1, m, word_class_name[int32(wc)][0]);
                        c.concat(tmp.c_str(), tmp.length());
                    }
                }
            }
            for (uint32 i = 0; i < m_classifications.length(); ++i)
            {
                char face = m_classifications.get_face(i);
                f.concat("\x1b[7m");
                if (face >= 0x20 && face <= 0x7f)
                    f.concat(&face, 1);
                else
                {
                    tmp.format("%X", uint8(face));
                    f.concat(tmp.c_str(), tmp.length());
                }
                f.concat("\x1b[m");
            }
            if (dbgrow < 0)
            {
                printf("CLASSIFICATIONS %s  FACES \"%s\"\n", c.c_str(), f.c_str());
            }
            else
            {
                printf("\x1b[s");
                printf("\x1b[%uHCLASSIFICATIONS %s\x1b[m\x1b[K", dbgrow, c.c_str());
                printf("\x1b[%uHFACES            %s\x1b[m\x1b[K", dbgrow + 1, f.c_str());
                printf("\x1b[u");
            }
        }
#endif

        if (!old_classifications.equals(m_classifications))
            m_buffer.set_need_draw();
    }

    if (!skip_hinter)
    {
        // Hang on to the old hint so it's possible to detect changes.
        const input_hint old_hint(std::move(m_input_hint));

        if (!calced_history_expansions && g_history_autoexpand.get() && g_expand_mode.get() && g_history_show_preview.get())
        {
            history_expansion* list = nullptr;
            calc_history_expansions(m_buffer, list);
            set_history_expansions(list);
        }

#ifdef DEBUG
        const double clock = os::clock();
#endif

        // Ensure a word covers the cursorpos, so onadvance has a chance to
        // run for the cursorpos.
        command_line_states.split_for_hinter();
        m_hinter->get_hint(command_line_states.get_linestate(m_buffer), m_input_hint);

#ifdef DEBUG
        const int32 dbgrow = dbg_get_env_int("DEBUG_HINTER");
        if (dbgrow)
        {
            static uint32 s_executed = 0;
            const double elapsed = os::clock() - clock;
            ++s_executed;

            str<> format;
            if (m_input_hint.empty())
                format.format("%u  HINT (none), elapsed %0.04f sec", s_executed, elapsed);
            else
                format.format("%u  HINT \"%%s\" pos %u, elapsed %0.04f sec", s_executed, m_input_hint.pos(), elapsed);

            str<> expanded;
            const int32 limit = (m_input_hint.empty() || dbgrow < 0) ? 9999 : _rl_screenwidth - 1 - cell_count(format.c_str());
            if (limit > 0)
            {
                ellipsify(m_input_hint.c_str(), max(1, limit), expanded, true);
                if (dbgrow < 0)
                {
                    printf("%s\n", format.c_str());
                }
                else
                {
                    printf("\x1b[s\x1b[%uH", dbgrow);
                    printf(format.c_str(), expanded.c_str());
                    printf("\x1b[m\x1b[K\x1b[u");
                }
            }
        }
#endif

        if (!old_hint.equals(m_input_hint))
            m_buffer.set_need_draw();
    }
    else
    {
        m_input_hint.clear();
    }

    m_prev_plain = plain;
    m_prev_cursor = m_buffer.get_cursor();
    m_prev_classify.set(m_buffer.get_buffer(), m_buffer.get_length());
}

//------------------------------------------------------------------------------
void line_editor_impl::maybe_send_oncommand_event()
{
    // Prevent reentrancy when called inside maybe_collect_words().
    if (m_in_maybe_send_oncommand_event)
        return;
    rollback<bool> rb(m_in_maybe_send_oncommand_event, true);

    if (!m_desc.callbacks)
        return;

    const line_buffer_fingerprint fp = m_buffer.get_fingerprint();
    if (fp == m_prev_command_buffer_fingerprint)
        return;

    maybe_collect_words();

    line_state line = get_linestate();
    if (line.get_word_count() <= 1)
        return;

    str<> command_word;
    bool quoted = false;
    if (m_desc.callbacks->has_event_handler("oncommand"))
    {
        str<> file;
        recognition recog;
        if (m_desc.callbacks->get_command_word(line, command_word, quoted, recog, file) &&
            file.empty())
        {
            bool ready;
            recog = recognize_command(line.get_line(), command_word.c_str(), quoted, ready, &file);
            if (!ready)
                return;
        }

        if (recog == recognition::unknown)
            return;

        if (!m_prev_command_word.equals(command_word.c_str()))
            m_desc.callbacks->send_oncommand_event(line, command_word.c_str(), quoted, recog, file.c_str());
    }

    m_prev_command_buffer_fingerprint = fp;
    m_prev_command_word = command_word.c_str();
    m_prev_command_word_quoted = quoted;
}

//------------------------------------------------------------------------------
void line_editor_impl::reclassify(reclassify_reason why)
{
    bool refresh = false;

    if (why != reclassify_reason::lazy_force)
    {
        // Test check_recognizer_refresh() first, to ensure its side effects
        // occur when necessary.
        refresh = check_recognizer_refresh();
        if (refresh)
        {
            why = reclassify_reason::force;
            maybe_send_oncommand_event();
        }
    }

    if (why == reclassify_reason::force || why == reclassify_reason::lazy_force)
    {
        m_prev_plain = false;
        m_prev_cursor = 0;
        m_prev_classify.clear();

        if (why == reclassify_reason::lazy_force)
        {
            want_redisplay_readline();
            return;
        }
    }

    if (refresh || why == reclassify_reason::force || why == reclassify_reason::hinter)
    {
        m_buffer.set_need_draw();
        m_buffer.draw();
    }
}

//------------------------------------------------------------------------------
line_state line_editor_impl::get_linestate() const
{
    assert(!need_collect_words());

    if (m_buffer.has_override())
        return m_override_command_line_states.get_linestate(m_buffer);

    return m_command_line_states.get_linestate(m_buffer);
}

//------------------------------------------------------------------------------
line_states line_editor_impl::get_linestates() const
{
    assert(!need_collect_words());

    if (m_buffer.has_override())
        return m_override_command_line_states.get_linestates(m_buffer);

    return m_command_line_states.get_linestates(m_buffer);
}

//------------------------------------------------------------------------------
editor_module::context line_editor_impl::get_context() const
{
    assert(g_terminal);
    auto& pger = static_cast<pager&>(*m_pager);
    auto& buffer = const_cast<rl_buffer&>(m_buffer);
    return { m_desc.prompt, m_desc.rprompt, pger, buffer, m_matches, m_classifications, m_input_hint };
}

//------------------------------------------------------------------------------
void line_editor_impl::set_flag(uint8 flag)
{
    m_flags |= flag;

    if (flag & flag_generate)
        m_matches_generation_id = max<int32>(m_matches_generation_id + 1, 1);
}

//------------------------------------------------------------------------------
void line_editor_impl::clear_flag(uint8 flag)
{
    m_flags &= ~flag;
}

//------------------------------------------------------------------------------
bool line_editor_impl::check_flag(uint8 flag) const
{
    return ((m_flags & flag) != 0);
}

//------------------------------------------------------------------------------
bool line_editor_impl::maybe_handle_signal()
{
    if (m_dispatching)
    {
        const int32 sig = clink_is_signaled();
        return !!sig;
    }
    else
    {
// TODO-TIB: wait, what?
        const int32 sig = clink_is_signaled();
        if (!sig)
            return false;

#ifdef DEBUG
        assert(!m_signaled);
        m_signaled = true;
#endif

// TODO-TIB: hmm...
        clink_set_signaled(0);
        rl_signal_event_hook = nullptr;
        if (tib::term_in_peek() == terminal_in::input_abort)
            tib::term_in();

// TODO-TIB: wait what?  Why?  This is a change in behavior.
        m_terminal->reset_dispatch();

        for (auto* module : m_modules)
            module->on_signal(sig);
        m_buffer.reset();

        end_line();
        return true;
    }
}

//------------------------------------------------------------------------------
bool line_editor_impl::is_key_same(const key_t& prev_key, const char* prev_line, int32 prev_length,
                                   const key_t& next_key, const char* next_line, int32 next_length,
                                   bool compare_cursor)
{
    // If the word indices are different, the keys are different.  Argmatchers
    // and generators may treat the same word differently based on its position.
    if (prev_key.word_index != next_key.word_index)
        return false;

    // If the key lengths are different, the keys are different.  Their content
    // can't be the same if their lengths aren't the same.
    if (prev_key.word_length != next_key.word_length)
        return false;

    // If the key offsets are different, the keys are different.  Different
    // offsets means the preceding input line content is different, which means
    // argmatchers and generators may need to parse the input line differently.
    if (prev_key.word_offset != next_key.word_offset)
        return false;

    // If the cursor positions are different, the keys are different.  Again,
    // argmatchers and generators may need to parse the input line differently.
    if (compare_cursor && prev_key.cursor_pos != next_key.cursor_pos)
        return false;

    // If the key contents are different, the keys are different.  This can
    // occur in various situations.  For example when `menu-complete` replaces
    // `dir\sub1\` with `dir\sub2\`.
    str_iter prev(prev_line + prev_key.word_offset, min(int32(prev_key.word_length), max(0, int32(prev_length - prev_key.word_offset))));
    str_iter next(next_line + next_key.word_offset, min(int32(next_key.word_length), max(0, int32(next_length - next_key.word_offset))));
    for (int32 i = prev.length(); i--;)
        if (prev.get_pointer()[i] != next.get_pointer()[i])
            return false;

    // The keys are the same.
#ifdef DEBUG
    if (dbg_get_env_int("DEBUG_KEYSAME"))
    {
        printf("SAME: prev '%.*s' %d,%d,%d,%d vs next '%.*s' %d,%d,%d,%d\n",
               int32(prev.length()), prev.get_pointer(), prev_key.word_index, prev_key.word_offset, prev_key.word_length, compare_cursor ? prev_key.cursor_pos : 0,
               int32(next.length()), next.get_pointer(), next_key.word_index, next_key.word_offset, next_key.word_length, compare_cursor ? next_key.cursor_pos : 0);
    }
#endif
    return true;
}

//------------------------------------------------------------------------------
matches* line_editor_impl::get_mutable_matches(bool nosort)
{
    collect_words();

    assert(m_words.size() > 0);
    const word& end_word = m_words.back();
    const key_t next_key = { (uint32)m_words.size() - 1, end_word.offset, end_word.length, m_buffer.get_cursor() };

    m_prev_key = next_key;
    m_prev_generate.set(m_buffer.get_buffer(), end_word.offset + end_word.length);

    match_pipeline pipeline(m_matches);
    pipeline.reset();
    if (nosort)
        pipeline.set_no_sort();

    m_matches.set_word_break_position(end_word.offset);
    m_matches.set_regen_blocked();

    clear_flag(flag_generate);
    set_flag(flag_select);

    return &m_matches;
}

//------------------------------------------------------------------------------
void line_editor_impl::update_internal(bool force)
{
    // This is responsible for updating the matches for the word under the
    // cursor.  It tries to call match generators only once for the current
    // word, and then repeatedly filter the results as the word is edited.

    if (!force)
    {
        // Optimization:  While in the middle of reading a key sequence, this
        // can be skipped because it's redundant:  this will get called again
        // when the key sequence is finished.  For example, in a key sequence
        // like "\e[27;5;32~" (Ctrl-Space) this is called 10 times, and the
        // first 9 are redundant since the line can't have changed yet.
        if (m_module.pending_input())
            return;     // The terminal is reading a multikey sequence.
        if (!m_bind_resolver.is_done())
            return;     // m_bind_resolver is reading a multikey sequence.
    }

    // Collect words.  To keep things simple for match generators, only text
    // to the cursor word is relevant, so that the "end word" is the word at
    // the cursor.  To separate the generate phase and select+sort phase, the
    // end word is always returned as empty.
    collect_words();

    assert(m_words.size() > 0);
    const word& end_word = m_words.back();

    const key_t next_key = { (uint32)m_words.size() - 1, end_word.offset, end_word.length, m_buffer.get_cursor() };
    const key_t prev_key = m_prev_key;

    // Should we generate new matches?  Matches are generated for the end word
    // position.  If the end word hasn't changed, then don't generate matches.
    // Since the end word is empty, don't compare the cursor position, so the
    // matches are only collected once for the word position.
    int32 update_prev_generate = -1;
    if (!is_key_same(prev_key, m_prev_generate.get(), m_prev_generate.length(),
                     next_key, m_buffer.get_buffer(), m_buffer.get_length(),
                     false/*compare_cursor*/))
    {
        line_state line = get_linestate();
        str_iter end_word = line.get_end_word();
        int32 len = int32(end_word.get_pointer() + end_word.length() - line.get_line());
        if (!m_prev_generate.equals(line.get_line(), len))
        {
            // While clink-select-complete is active, generating must be blocked
            // otherwise it will constantly generate in response to every input.
            if (!m_selectcomplete.is_active())
            {
                match_pipeline pipeline(m_matches);
                pipeline.reset();

                // Defer generating until update_matches().  Must set word break
                // position in the meantime because adjust_completion_word()
                // gets called before the deferred generate().
                set_flag(flag_generate);
                m_matches.set_word_break_position(line.get_end_word_offset());
            }
            update_prev_generate = len;
        }
    }

    // Should we select and sort matches?  Matches are filtered and sorted for
    // the portion of the end word up to the cursor.
    if (!is_key_same(prev_key, m_prev_generate.get(), m_prev_generate.length(),
                     next_key, m_buffer.get_buffer(), m_buffer.get_length(),
                     true/*compare_cursor*/))
    {
        int32 needle_start = end_word.offset;
        const char* buf_ptr = m_buffer.get_buffer();

        // Strip quotes so `"foo\"ba` can complete to `"foo\bar"`.  Stripping
        // quotes may seem surprising, but it's what CMD does and it works well.
        m_needle.clear();
        concat_strip_quotes(m_needle, buf_ptr + needle_start, next_key.cursor_pos - needle_start);

        if (!m_needle.empty() && end_word.quoted)
        {
            int32 i = m_needle.length();
            if (m_needle[i - 1] == get_closing_quote(m_desc.get_quote_pair()))
                m_needle.truncate(i - 1);
        }

        set_flag(flag_select);          // Defer selecting until update_matches().

        m_prev_key = next_key;
    }

    // Send oncommand event when command word changes.
    maybe_send_oncommand_event();

    // Should we collect suggestions?
    try_suggest();

    // In case a new argmatcher got registered during the oncommand event.
    // Wait until after try_suggest in case that already did a redisplay.
    maybe_redisplay_readline();

    // Must defer updating m_prev_generate since the old value is still needed
    // for deciding whether to sort/select, after deciding whether to generate.
    if (update_prev_generate >= 0)
        m_prev_generate.set(m_buffer.get_buffer(), update_prev_generate);

    if (is_endword_tilde(get_linestate()))
        reset_generate_matches();
}

//------------------------------------------------------------------------------
void line_editor_impl::try_suggest()
{
#ifdef DEBUG
    assert(!m_in_try_suggest);
    rollback<bool> guard(m_in_try_suggest, true);
#endif

    assert(g_tib);
    assert(g_terminal);
    if (!g_autosuggest_enable.get() || !g_tib || !g_terminal)
        return;

    // Suggestions use command-line generators, including an asynchronous
    // path that bypasses match_pipeline::generate().
    if (g_tib->is_read_parameter())
    {
        clear_suggestion();
        return;
    }

    // This prevents generating suggestions while navigating in the suggestion
    // list (UP, DOWN, etc).
    if (m_suggestionlist.test_frozen())
        return;

    // Don't generate suggestions if Readline is done or there is any pending
    // input.  This eventually reaches Clink's input_available_hook(), so it
    // ends up being aware of all possible input sources.
    // NOTE:  It's important to check rl_done first, to avoid dequeuing
    // console input that isn't for the current input line.  This ensures the
    // "More?" prompt receives all appropriate input.
    if (g_tib->is_done() || g_terminal->available(0))
        return;

    const line_states& lines = m_command_line_states.get_linestates(m_buffer);
    line_state line = lines.back();
    if (host_can_suggest(line))
    {
        matches_impl* matches = nullptr;
        matches_impl* empty_matches = nullptr;

        if (m_words.size())
        {
            const word& word = m_words.back();
            if (word.offset < m_buffer.get_length() && m_buffer.get_length() - word.offset >= 2)
            {
                // Use an empty set of matches when a UNC path is detected.
                // Or when a remote drive is detected (or unknown or invalid).
                // Removable drives are accepted because typically these are
                // thumb drives these days, which are fast.
                const char* end_word = m_buffer.get_buffer() + word.offset;
                bool no_matches = path::is_unc(end_word);
                if (!no_matches)
                {
                    str<> drive;
                    if (!path::get_drive(end_word, drive))
                    {
                        str<> cwd;
                        os::get_current_dir(cwd);
                        path::get_drive(cwd.c_str(), drive);
                    }
                    if (!drive.empty())
                    {
                        path::append(drive, ""); // Because get_drive_type() requires a trailing path separator.
                        no_matches = (os::get_drive_type(drive.c_str()) < os::drive_type_removable);
                    }
                }
                if (no_matches)
                    matches = empty_matches = new matches_impl;
            }
        }

        // Never generate matches here; let it be deferred and happen on demand
        // in a coroutine.
        if (!empty_matches && (!g_autosuggest_async.get() ||
                               (!check_flag(flag_generate) && !m_matches.is_volatile())))
        {
            // Suggestions must use the TAB completion type, because they
            // cannot work with wildcards or substrings.
            rollback<int32> rb_completion_type(rl_completion_type, TAB);

            if (get_log_generators())
            {
                LOG("try_suggest, update_matches");
            }

            update_matches();
            matches = &m_matches;
        }

        host_suggest(lines, matches, m_matches_generation_id);

        delete empty_matches;
    }
}

//------------------------------------------------------------------------------
bool line_editor_impl::call_lua_rl_global_function(const char* func_name)
{
    maybe_collect_words();

    line_state line = get_linestate();
    return host_call_lua_rl_global_function(func_name, &line);
}

//------------------------------------------------------------------------------
uint32 line_editor_impl::collect_words(const line_buffer& buffer, words& words, collect_words_mode mode) const
{
    return m_collector.collect_words(buffer, words, mode, nullptr);
}

//------------------------------------------------------------------------------
DWORD line_editor_impl::get_input_hint_timeout() const
{
    return m_input_hint.get_timeout();
}

//------------------------------------------------------------------------------
void line_editor_impl::clear_input_hint_timeout()
{
    m_input_hint.clear_timeout();
}

//------------------------------------------------------------------------------
const input_hint* line_editor_impl::get_input_hint() const
{
    return &m_input_hint;
}

//------------------------------------------------------------------------------
void line_editor_impl::select(input_idle* idle)
{
    assert(!m_module.is_done());
    m_terminal->select(idle);
}
