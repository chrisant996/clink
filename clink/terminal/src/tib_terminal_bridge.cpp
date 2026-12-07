// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "terminal.h"
#include "terminal_in.h"
#include "terminal_out.h"
#include "terminal_helpers.h"
#include "ecma48_terminal_out.h"
#include "win_screen_buffer.h"
#include "win_terminal_in.h"

#include <core/log.h>
#include <core/os.h>
#include <core/settings.h>
#include <core/callstack.h>

extern setting_bool g_debug_log_terminal;

uint32 g_ambiguous_keyseq_timeout = 500;
bool g_debug_log_input_pipeline = false;

#ifdef _MSC_VER
extern setting_bool g_debug_log_output_callstacks;
#endif

static_assert(terminal_in::input_eof == tib::c_input_eof);
static_assert(terminal_in::input_terminal_resize == tib::c_input_resize);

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

static void terminal_log_read_key(int32 key, const char* _src)
{
    str<16> src;
    if (_src)
        src << "  (" << _src << ")";

    if (key >= 0 && key < 0x80)
        LOG("INPUT 0x%02x \"%c\"%s", key, key, src.c_str());
    else
        LOG("INPUT 0x%02x%s", key, src.c_str());
}

static void terminal_log_input_pipeline(const char* event, int32_t value, size_t count)
{
    LOG("INPUT tib.%s value=%d (0x%02x '%c') count=%zu", event, value, value, value, count);
}

class input_adapter : public tib::terminal_in
{
public:
// TODO-TIB: why doesn't this use the passed-in tib::pushed_input at all?
    static tib::terminal_in* make_terminal_in(tib::pushed_input&) { return new input_adapter(*g_terminal); }
    int32_t read() noexcept override { return m_bridge.read(); }
    bool avail(uint32_t timeout) noexcept override { return m_bridge.available(timeout); }
private:
    explicit input_adapter(tib_terminal_bridge& bridge) : m_bridge(bridge) {}
    tib_terminal_bridge& m_bridge;
};

class output_adapter : public tib::terminal_out
{
public:
    static tib::terminal_out* make_terminal_out() { return new output_adapter(*g_terminal); }
    void write(const char* text, size_t len) noexcept override { m_bridge.write(text, len); }
    void ding() noexcept override { m_bridge.ding(); }
private:
    explicit output_adapter(tib_terminal_bridge& bridge) : m_bridge(bridge) {}
    tib_terminal_bridge& m_bridge;
};

//------------------------------------------------------------------------------

static bool get_cursor_visibility_mode()
{
#ifdef DEBUG
    // For this to take effect, it must be set before host is instantiated, so
    // before `clink inject`.
    str<16> value;
    return !(os::get_env("DEBUG_NO_HIDE_CURSOR", value) && atoi(value.c_str()) != 0);
#else
    return true;
#endif
}

bool init_terminal()
{
    return tib_terminal_bridge::init_terminal();
}

bool init_terminal(bool cursor_visibility)
{
    return tib_terminal_bridge::init_terminal(cursor_visibility);
}

bool init_terminal(terminal_in* in, terminal_out* out)
{
    return tib_terminal_bridge::init_terminal(in, out);
}

bool uninit_terminal()
{
    return tib_terminal_bridge::uninit_terminal();
}

//------------------------------------------------------------------------------

bool tib_terminal_bridge::init_terminal()
{
    assert(!get());
    if (get())
        return false;

    new tib_terminal_bridge();
    return true;
}

bool tib_terminal_bridge::init_terminal(bool cursor_visibility)
{
    assert(!get());
    if (get())
        return false;

    new tib_terminal_bridge(cursor_visibility);
    return true;
}

bool tib_terminal_bridge::init_terminal(terminal_in* in, terminal_out* out)
{
    assert(!get());
    if (get())
        return false;

    new tib_terminal_bridge(in, out);
    return true;
}

bool tib_terminal_bridge::uninit_terminal()
{
    const bool was_init = !!get();
    assert(get());
    delete get();
    assert(!get());
    return was_init;
}

tib_terminal_bridge::tib_terminal_bridge()
{
    init(get_cursor_visibility_mode());
}

tib_terminal_bridge::tib_terminal_bridge(bool cursor_visibility)
{
    init(cursor_visibility);
}

tib_terminal_bridge::tib_terminal_bridge(terminal_in* in, terminal_out* out)
{
    m_in = in;
    m_out = out;
}

tib_terminal_bridge::~tib_terminal_bridge()
{
    if (m_old_out)
        redirect(nullptr);

    while (m_began > 0)
        end();

    if (m_inout_owned)
    {
        delete m_out;
        delete m_in;
    }

    if (m_screen_owned)
    {
        delete m_screen;
    }
}

void tib_terminal_bridge::init(bool cursor_visibility)
{
    assert(!m_screen);
    assert(!m_in);
    assert(!m_out);

    m_screen = new win_screen_buffer();
    m_screen_owned = true;

    m_in = new win_terminal_in(cursor_visibility);
    m_out = new ecma48_terminal_out(*m_screen);
    m_inout_owned = true;
}

void tib_terminal_bridge::begin(bool can_hide_cursor)
{
    assert(!m_began == !g_terminal);
    assert(!m_old_out); // Because begin/end won't apply correctly.

    if (!m_began)
    {
        g_terminal = this;

        m_old_input_hook = tib::hook_new_terminal_in;
        m_old_output_hook = tib::hook_new_terminal_out;
        m_old_log_read_key_hook = tib::hook_log_read_key;
        m_old_input_trace_hook = tib::hook_input_trace;
        tib::hook_new_terminal_in = input_adapter::make_terminal_in;
        tib::hook_new_terminal_out = output_adapter::make_terminal_out;
        if (g_debug_log_terminal.get())
            tib::hook_log_read_key = terminal_log_read_key;
        if (g_debug_log_input_pipeline)
            tib::hook_input_trace = terminal_log_input_pipeline;

        reset_dispatch();
        m_only_simple = false;
    }

    if (m_in)
        m_in->begin(can_hide_cursor);
    if (m_out)
        m_out->begin();

    if (!m_began)
    {
        tib::term_begin();
    }

    ++m_began;
}

void tib_terminal_bridge::end(bool can_show_cursor)
{
    assert(!m_old_out); // Because begin/end won't apply correctly.

    if (!m_began)
        return;

    --m_began;

    if (!m_began)
    {
        tib::term_end();
    }

    if (m_out)
        m_out->end();
    if (m_in)
        m_in->end(can_show_cursor);

    if (!m_began)
    {
        reset_dispatch();
        m_only_simple = false;
        set_chord(nullptr, 0);

        tib::hook_new_terminal_in = m_old_input_hook;
        tib::hook_new_terminal_out = m_old_output_hook;
        tib::hook_log_read_key = m_old_log_read_key_hook;
        tib::hook_input_trace = m_old_input_trace_hook;

        g_terminal = nullptr;
    }
}

void tib_terminal_bridge::redirect(terminal_out* redirect)
{
    if (!m_old_out && redirect)
    {
        m_old_out = m_out;
        m_out = redirect;
    }
    else if (m_old_out && !redirect)
    {
        m_out = m_old_out;
        m_old_out = nullptr;
    }
}

void tib_terminal_bridge::push_target(std::weak_ptr<tib::dispatcher_target> target)
{
    assert(!m_resolver.pending());
    m_targets.emplace_back(std::move(target));
    apply_top_target();
}

void tib_terminal_bridge::pop_target(const std::weak_ptr<tib::dispatcher_target>& target)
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

void tib_terminal_bridge::apply_top_target()
{
    m_resolver.clear_targets();
    if (!m_targets.empty())
        m_resolver.add_target(m_targets.back());
    m_resolver.reset();
    m_ambiguous = false;
    m_timeout_pending = false;
}

bool tib_terminal_bridge::is_bound(const char* seq, int32 len)
{
    if (!len)
    {
nope:
        reset_dispatch();
        ding();
        return false;
    }

    // The F2, F4, and F9 console compatibility implementations can accept
    // input, but extended keys are meaningless so don't accept them.  Allow
    // printable textual input, control characters, and ESC.
    if (m_only_simple)
    {
        const char* bindableEsc = get_bindable_esc();
        if (bindableEsc && strcmp(seq, bindableEsc) == 0)
            return true;
        if (len > 1 && seq[0] == '\x1b')
            goto nope;
        return true;
    }

#ifdef TIB_TODO
    // Various states should only accept "simple" input, i.e. not CSI sequences,
    // so that unrecognized portions of key sequences don't bleed in as textual
    // input.
    if (RL_ISSTATE(RL_SIMPLE_INPUT_STATES))
    {
        if (seq[0] == '\x1b')
            goto LNope;
        return true;
    }
#endif

    // NOTE:  Checking tib's keymap is incorrect when a special bind group
    // is active that should block on_input from reaching readline.  The way
    // that blocking is achieved is by adding a "" catchall binding that
    // matches everything not explicitly bound in the keymap.  So it works out
    // naturally, without additional effort.

    if (m_resolver.is_keyseq_recognized(seq, size_t(len)))
        return true;
    goto nope;
}

bool tib_terminal_bridge::pending_input() const
{
    return m_resolver.pending();
}

bool tib_terminal_bridge::is_recording_kbd_macro() const
{
    return m_resolver.is_recording_kbd_macro();
}

bool tib_terminal_bridge::dispatch_timeout()
{
    assert(m_timeout_pending);
    if (!m_timeout_pending)
        return false;
    m_timeout_pending = false;

    auto resolved = m_resolver.resolve_pending();
    m_ambiguous = resolved.ambiguous();

    if (g_debug_log_input_pipeline)
        LOG("INPUT bridge.timeout outcome=%d len=%zu ambiguous=%d", int32(resolved.outcome), resolved.sequence.length(), m_ambiguous);

    return !resolved.more() && resolved.dispatch();
}

void tib_terminal_bridge::dispatch(uint8 key)
{
    assert(!m_timeout_pending);
    if (g_debug_log_input_pipeline)
        LOG("INPUT bridge.dispatch step key=%u (0x%02x '%c') pending=%d", key, key, key, m_resolver.pending());

    auto resolved = m_resolver.step(key);
    m_ambiguous = resolved.ambiguous();

    if (g_debug_log_input_pipeline)
    {
        str<80> bytes;
        format_input_bytes(bytes, resolved.sequence.c_str(), uint32(resolved.sequence.length()));
        LOG("INPUT bridge.dispatch resolved outcome=%d bytes=(%s) len=%zu pending=%d ambiguous=%d",
            int32(resolved.outcome), bytes.c_str(), resolved.sequence.length(), m_resolver.pending(), m_ambiguous);
    }

    if (!resolved.more())
        resolved.dispatch();
}

void tib_terminal_bridge::reset_dispatch()
{
    m_resolver.reset();
    m_ambiguous = false;
    m_timeout_pending = false;
}

void tib_terminal_bridge::set_chord(const char* keys, uint32 len)
{
    assert(m_in);
    if (!m_in)
        return;

    if (g_debug_log_input_pipeline)
    {
        str<80> bytes;
        if (keys && len)
            format_input_bytes(bytes, keys, len);
        LOG("INPUT bridge.set_chord bytes=(%s) len=%u old_remaining=%u",
            bytes.c_str(), len, m_chord_len);
    }

// TODO-TIB: this borrows the keys pointer; is that safe?
    m_chord = keys;
    m_chord_len = len;
}

void tib_terminal_bridge::select(input_idle* idle)
{
    assert(m_began);
    assert(!m_timeout_pending);

    if (g_debug_log_input_pipeline)
        LOG("INPUT bridge.wait begin pending=%d ambiguous=%d chord=%u", m_resolver.pending(), m_ambiguous, m_chord_len);

    // Must go through tib::term_in_avail because of pushed input.
// TODO-TIB: is this correctly integrated with m_chord_len?
    if (tib::term_in_avail(0))
    {
        if (g_debug_log_input_pipeline)
            LOG("INPUT bridge.wait queued input ready");
        return;
    }

    if (m_ambiguous)
    {
        // Pure prefixes (without a complete fallback) continue waiting.
        m_in->select(idle, g_ambiguous_keyseq_timeout);
        if (!tib::term_in_avail(0))
        {
            if (g_debug_log_input_pipeline)
                LOG("INPUT bridge.wait timeout pending");
            m_timeout_pending = true;
            return;
        }
    }
    else
        m_in->select(idle);
    if (g_debug_log_input_pipeline)
        LOG("INPUT bridge.wait select returned");
}

int32 tib_terminal_bridge::read()
{
    if (m_chord_len)
    {
        --m_chord_len;
        const int32 value = uint8(*m_chord++);
        if (g_debug_log_input_pipeline)
            LOG("INPUT bridge.read source=chord value=%d (0x%02x '%c') remaining=%u", value, value, value, m_chord_len);
        return value;
    }

    const int32 value = m_in ? m_in->read() : terminal_in::input_none;
    if (g_debug_log_input_pipeline)
        LOG("INPUT bridge.read source=driver value=%d (0x%02x '%c')", value, value, value);
    return value;
}

int32 tib_terminal_bridge::peek()
{
    if (m_chord_len)
    {
        const int32 value = uint8(*m_chord);
        if (g_debug_log_input_pipeline)
            LOG("INPUT bridge.peek source=chord value=%d (0x%02x '%c') remaining=%u", value, value, value, m_chord_len);
        return value;
    }

    const int32 value = m_in ? m_in->peek() : terminal_in::input_none;
    if (g_debug_log_input_pipeline)
        LOG("INPUT bridge.peek source=driver value=%d (0x%02x '%c')", value, value, value);
    return value;
}

bool tib_terminal_bridge::available(uint32 timeout)
{
    if (!m_in)
        return false;

    const bool result = (m_chord_len || m_in->available(timeout));
    if (g_debug_log_input_pipeline)
        LOG("INPUT bridge.available timeout=%u result=%d chord=%u", timeout, result, m_chord_len);
    return result;
}

void tib_terminal_bridge::write(const char* text, size_t len)
{
    if (!m_out)
        return;

    if (g_debug_log_terminal.get() &&
        !suppress_implicit_write_console_logging::is_suppressed())
    {
        LOGCURSORPOS(GetStdHandle(STD_OUTPUT_HANDLE));
        const char* ctx = terminal_fwrite_context::get_context();
        LOG("%s \"%.*s\", %d", ctx ? ctx : "RL_OUTSTREAM", int32(len), text, int32(len));
#ifdef _MSC_VER
        if (g_debug_log_output_callstacks.get())
        {
            char stk[8192];
            format_callstack(2, 20, stk, sizeof(stk), false);
            LOG("%s", stk);
        }
#endif
    }

    suppress_implicit_write_console_logging no_log;

    m_out->write(text, len);
    m_out->flush();
}

void tib_terminal_bridge::write(const char* text)
{
    write(text, strlen(text));
}

void tib_terminal_bridge::ding()
{
    switch (g_bell_preference)
    {
    default:
        assert(false && "unrecognized bell preference");
    case bell_preference::none:
        break;
    case bell_preference::visible:
        write("\x1bg", 2);
        break;
    case bell_preference::audible:
        write("\x07", 1);
        break;
    }
}

int32 tib_terminal_bridge::get_columns() const
{
    if (!m_out)
        return 80;
    return m_out->get_columns();
}

int32 tib_terminal_bridge::get_rows() const
{
    if (!m_out)
        return 25;
    return m_out->get_rows();
}

bool tib_terminal_bridge::get_cursor_pos(int16& x, int16& y) const
{
    assert(m_out);
    if (!m_out)
        return false;
    return m_out->get_cursor_pos(x, y);
}
