// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "key_dispatcher.h"
#include "terminal.h"
#include "terminal_in.h"
#include "terminal_host.h"

#include <core/base.h>
#include <core/log.h>

#include <assert.h>

//------------------------------------------------------------------------------
key_dispatcher g_key_dispatcher;

//------------------------------------------------------------------------------
static void format_input_bytes(str_base& out, const char* bytes, uint32 len)
{
    out.clear();
    for (uint32 i = 0; i < min<uint32>(len, 32); ++i)
        out.format_append("%02x ", uint8(bytes[i]));
    if (len > 32)
        out.concat("...");
    else
        out.trim();
}

//------------------------------------------------------------------------------
void key_dispatcher::reset_session()
{
    reset_dispatch();
    m_only_simple = false;
}

//------------------------------------------------------------------------------
void key_dispatcher::push_target(std::weak_ptr<tib::dispatcher_target> target)
{
    assert(!m_resolver.pending());
    m_targets.emplace_back(std::move(target));
    apply_top_target();
}

//------------------------------------------------------------------------------
void key_dispatcher::pop_target(const std::weak_ptr<tib::dispatcher_target>& target)
{
    // Compare owners so that an expired target can still be found.
    const auto same = [&target](const std::weak_ptr<tib::dispatcher_target>& t) {
        return !t.owner_before(target) && !target.owner_before(t);
    };

    for (size_t i = m_targets.size(); i-- > 0;)
    {
        if (same(m_targets[i]))
        {
            assert(i + 1 == m_targets.size()); // Should only pop the top.
            m_targets.erase(m_targets.begin() + i);
            apply_top_target();
            return;
        }
    }

    assert(false); // Not found.
}

//------------------------------------------------------------------------------
void key_dispatcher::apply_top_target()
{
    m_resolver.clear_targets();
    if (!m_targets.empty())
        m_resolver.add_target(m_targets.back());
    m_resolver.reset();
    m_ambiguous = false;
    m_timeout_pending = false;
}

//------------------------------------------------------------------------------
bool key_dispatcher::is_bound(const char* seq, int32 len)
{
    if (!len)
    {
nope:
        reset_dispatch();
        tib::ding();
        return false;
    }

    // The F2, F4, and F9 console compatibility implementations can accept
    // input, but extended keys are meaningless so don't accept them.  Allow
    // printable textual input, control characters, and ESC.
    if (m_only_simple)
    {
        if (is_bindable_esc(seq, len))
            return true;
        if (len > 1 && seq[0] == '\x1b')
            goto nope;
        return true;
    }

    // NOTE:  Checking tib's keymap is incorrect when a special bind group
    // is active that should block on_input from reaching readline.  The way
    // that blocking is achieved is by adding a "" catchall binding that
    // matches everything not explicitly bound in the keymap.  So it works out
    // naturally, without additional effort.

    if (m_resolver.is_keyseq_recognized(seq, size_t(len)))
        return true;
    goto nope;
}

//------------------------------------------------------------------------------
bool key_dispatcher::pending_input() const
{
    return m_resolver.pending();
}

//------------------------------------------------------------------------------
bool key_dispatcher::is_recording_kbd_macro() const
{
    return m_resolver.is_recording_kbd_macro();
}

//------------------------------------------------------------------------------
bool key_dispatcher::dispatch_timeout()
{
    assert(m_timeout_pending);
    if (!m_timeout_pending)
        return false;
    m_timeout_pending = false;

    auto resolved = m_resolver.resolve_pending();
    m_ambiguous = resolved.ambiguous();

    if (g_debug_log_input_pipeline)
        LOG("INPUT dispatcher.dispatch_timeout outcome=%d len=%zu ambiguous=%d", int32(resolved.outcome), resolved.sequence.length(), m_ambiguous);

    return !resolved.more() && resolved.dispatch();
}

//------------------------------------------------------------------------------
void key_dispatcher::dispatch(uint8 key)
{
    assert(!m_timeout_pending);
    if (g_debug_log_input_pipeline)
        LOG("INPUT dispatcher.dispatch step key=%u (0x%02x '%c') pending=%d", key, key, key, m_resolver.pending());

    auto resolved = m_resolver.step(key);
    m_ambiguous = resolved.ambiguous();

    if (g_debug_log_input_pipeline)
    {
        str<80> bytes;
        format_input_bytes(bytes, resolved.sequence.c_str(), uint32(resolved.sequence.length()));
        LOG("INPUT dispatcher.dispatch resolved outcome=%d bytes=(%s) len=%zu pending=%d ambiguous=%d",
            int32(resolved.outcome), bytes.c_str(), resolved.sequence.length(), m_resolver.pending(), m_ambiguous);
    }

    if (!resolved.more())
        resolved.dispatch();
}

//------------------------------------------------------------------------------
void key_dispatcher::reset_dispatch()
{
    m_resolver.reset();
    m_ambiguous = false;
    m_timeout_pending = false;
}

//------------------------------------------------------------------------------
void key_dispatcher::select(input_idle* idle)
{
    assert(term_active());
    assert(!m_timeout_pending);

    if (g_debug_log_input_pipeline)
        LOG("INPUT dispatcher.select begin pending=%d ambiguous=%d", m_resolver.pending(), m_ambiguous);

    // The end of macro text is a key sequence boundary, so an ambiguous key
    // sequence ends there.
    if (m_ambiguous && tib::term_at_end_of_playback())
    {
        if (g_debug_log_input_pipeline)
            LOG("INPUT dispatcher.select macro ended");
        m_timeout_pending = true;
        return;
    }

    // Must go through tib::term_in_available because of pushed input.
    if (tib::term_in_available(0))
    {
        if (g_debug_log_input_pipeline)
            LOG("INPUT dispatcher.select queued input ready");
        return;
    }

    if (m_ambiguous)
    {
        // Pure prefixes (without a complete fallback) continue waiting.
        term_select(idle, g_ambiguous_keyseq_timeout);
        if (!tib::term_in_available(0))
        {
            if (g_debug_log_input_pipeline)
                LOG("INPUT dispatcher.select timeout pending");
            m_timeout_pending = true;
            return;
        }
    }
    else
        term_select(idle);
    if (g_debug_log_input_pipeline)
        LOG("INPUT dispatcher.select select returned");
}

//------------------------------------------------------------------------------
int32 key_dispatcher::read_input(bool wait)
{
    assert(term_active());

    // Must go through tib::term_in_available because of pushed input.
    if (wait && !tib::term_in_available(0))
        term_select();

    const int32 c = tib::term_in();
    if (terminal_in::is_input_byte(c))
    {
        if (auto recorder = m_resolver.get_macro_recorder_if_recording())
        {
            const char byte = char(c);
            if (!recorder->record_kbd_macro_input(&byte, 1))
                tib::ding();
        }
    }

    if (g_debug_log_input_pipeline)
        LOG("INPUT dispatcher.read_input value=%d (0x%02x '%c')", c, c, c);
    return c;
}
