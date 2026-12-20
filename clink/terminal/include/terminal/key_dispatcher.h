// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#pragma once

#include <tib.h>

#include <memory>
#include <vector>

class input_idle;

//------------------------------------------------------------------------------
// Resolves input into key bindings and dispatches them to the tib target on
// top of the target stack.  Shared by all tib targets, independently of
// Clink's module routing.
class key_dispatcher
{
public:
    // Resets the dispatch state when a terminal session begins or ends.
    void                reset_session();

    void                only_simple_input(bool only_simple) { m_only_simple = only_simple; }

    // Only the target on top of the stack is registered with the resolver.
    // Push and pop only when no key sequence is pending, e.g. from within a
    // dispatched binding.
    void                push_target(std::weak_ptr<tib::dispatcher_target> target);
    void                pop_target(const std::weak_ptr<tib::dispatcher_target>& target);
    bool                is_bound(const char* seq, int32 len);
    bool                pending_input() const;
    bool                is_recording_kbd_macro() const;
    bool                timeout_pending() const { return m_timeout_pending; }
    bool                dispatch_timeout();
    void                dispatch(uint8 key);
    void                reset_dispatch();
    std::shared_ptr<tib::macro_recorder> get_macro_recorder() const { return m_resolver.get_macro_recorder(); }
    std::shared_ptr<tib::macro_recorder> get_macro_recorder_if_recording() const { return m_resolver.get_macro_recorder_if_recording(); }

    // Waits for input or an ambiguous binding timeout; never dispatches.
    // The caller must dispatch a timeout before waiting or reading again.
    void                select(input_idle* idle=nullptr);

    // Reads input for code that consumes it outside of dispatch, such as a
    // "(y or n)" prompt.  Reads through tib, so it receives pushed input and
    // macro playback, and records each input byte while a keyboard macro is
    // being recorded.  When wait is true, waits until input is available.
    int32               read_input(bool wait);

private:
    void                apply_top_target();

private:
    std::vector<std::weak_ptr<tib::dispatcher_target>> m_targets;
    tib::binding_resolver m_resolver;
    bool                m_ambiguous = false;
    bool                m_timeout_pending = false;
    bool                m_only_simple = false;
};

//------------------------------------------------------------------------------
extern key_dispatcher g_key_dispatcher;
