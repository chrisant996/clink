// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

// vim: set et ts=4 sw=4 cino={0s:

#include "pch.h"
#include "maybe_windows.h"
#include "tib_base.h"
#include "tib_terminal.h"
#include "tib_termcap.h"
#include "tib_private.h"
#include "wcwidth.h"
#include <assert.h>

namespace tib {

bool g_coalesce_output = true;
bool g_show_hide_cursor = true;

#ifdef INCLUDE_BRACKETED_PASTE
bool g_bracketed_paste = false;
#endif

static terminal_host* s_host = nullptr;     // Null means no custom host.
bool g_term_log_read_key = false;
bool g_term_input_trace = false;

// All queued input is in s_pushed:  macro text in playback blocks, and what
// the terminal_in translates from OS input in the live block.  See
// pushed_input for how the blocks are ordered and freed.
static pushed_input s_pushed;

static terminal_in* s_terminal_in = nullptr;
static terminal_out* s_terminal_out = nullptr;
static terminal_out* s_terminal_old_out = nullptr;
static int32_t s_term_began = 0;
static bool s_term_zombie = false;

#ifdef INCLUDE_BRACKETED_PASTE
static bool s_bracketed_paste = false;
#endif

#ifdef _WIN32
#ifdef DEBUG
DWORD GetMainThreadId()
{
    static const DWORD c_idMainThread = GetCurrentThreadId();
    return c_idMainThread;
}
#endif
#endif

void terminal_in::show_cursor(bool show) noexcept
{
    const char* s;
    if (!show)
        s = c_hide_cursor;
    else if (m_cursor_emphasis)
        s = c_strong_cursor;
    else
        s = c_normal_cursor;
    term_out(s, strlen(s));
}

terminal_in* new_basic_terminal_in(pushed_input& pushed);
terminal_out* new_basic_terminal_out();

static void str_to_int16_memcpy(int16_t* dst, const char* src, size_t len)
{
    while (len--)
        *(dst++) = uint8_t(*(src++));
}

pushed_input::block::~block() noexcept
{
    tib_free(m_data);
}

pushed_input::block::block(block&& other) noexcept
: m_data(other.m_data)
, m_size(other.m_size)
, m_head(other.m_head)
, m_count(other.m_count)
, m_playback(other.m_playback)
{
    other.m_data = nullptr;
    other.m_size = 0;
    other.m_head = 0;
    other.m_count = 0;
}

pushed_input::block& pushed_input::block::operator=(block&& other) noexcept
{
    if (this != &other)
    {
        tib_free(m_data);
        m_data = other.m_data;
        m_size = other.m_size;
        m_head = other.m_head;
        m_count = other.m_count;
        m_playback = other.m_playback;
        other.m_data = nullptr;
        other.m_size = 0;
        other.m_head = 0;
        other.m_count = 0;
    }
    return *this;
}

bool pushed_input::block::append(int16_t c) noexcept
{
    if (!ensure_capacity(1))
        return false;

    m_data[(m_head + m_count) % m_size] = c;
    ++m_count;
    return true;
}

bool pushed_input::block::append(const char* text, size_t len) noexcept
{
    if (!ensure_capacity(len))
        return false;

    const size_t offset = (m_head + m_count) % m_size;
    const size_t first = min(len, m_size - offset);
    str_to_int16_memcpy(m_data + offset, text, first);
    if (len > first)
        str_to_int16_memcpy(m_data, text + first, len - first);
    m_count += len;
    return true;
}

bool pushed_input::block::prepend(int16_t c) noexcept
{
    if (!ensure_capacity(1))
        return false;

    m_head = m_head ? m_head - 1 : m_size - 1;
    m_data[m_head] = c;
    ++m_count;
    return true;
}

bool pushed_input::block::prepend(const char* text, size_t len) noexcept
{
    if (!ensure_capacity(len))
        return false;

    const size_t offset = len % m_size; // In case len == m_size.
    m_head = (m_head >= offset) ? m_head - offset : m_size - (offset - m_head);
    const size_t first = min(len, m_size - m_head);
    str_to_int16_memcpy(m_data + m_head, text, first);
    if (len > first)
        str_to_int16_memcpy(m_data, text + first, len - first);
    m_count += len;
    return true;
}

bool pushed_input::block::ensure_capacity(size_t num) noexcept
{
    if (m_size - m_count >= num)
        return true;

    if (num > size_t(-1) - m_count)
        return false;
    const size_t required = m_count + num;

#ifdef DEBUG
    constexpr size_t min_size = 1;
#else
    constexpr size_t min_size = 128;
#endif

    size_t new_size = m_size;
    if (m_size <= size_t(-1) - m_size / 2)
        new_size += m_size / 2;
    if (new_size < min_size)
        new_size = min_size;
    if (new_size < required)
        new_size = required;

    int16_t* const data = static_cast<int16_t*>(tib_malloc(new_size * sizeof(*m_data)));
    if (!data)
        return false;

    const size_t first = min(m_count, m_size - m_head);
    if (first)
        memcpy(data, m_data + m_head, first * sizeof(*m_data));
    if (m_count > first)
        memcpy(data + first, m_data, (m_count - first) * sizeof(*m_data));

    tib_free(m_data);
    m_data = data;
    m_size = new_size;
    m_head = 0;
    return true;
}

int32_t pushed_input::block::peek() const noexcept
{
    assert(m_count);
    return m_data[m_head];
}

int32_t pushed_input::block::at(size_t index) const noexcept
{
    assert(index < m_count);
    return m_data[(m_head + index) % m_size];
}

int32_t pushed_input::block::read() noexcept
{
    assert(m_count);
    const int16_t c = m_data[m_head];
    ++m_head;
    --m_count;
    m_head %= m_size;
    return c;
}

void pushed_input::block::truncate(size_t count) noexcept
{
    if (count < m_count)
        m_count = count;
}

pushed_input::block* pushed_input::live_block() noexcept
{
    // The live block is always the last block.
    if (m_blocks.empty() || m_blocks.back().is_playback())
        m_blocks.emplace_back(false/*playback*/);
    return &m_blocks.back();
}

const pushed_input::block* pushed_input::first_unread_block() const noexcept
{
    for (const auto& b : m_blocks)
    {
        if (b.size())
            return &b;
    }
    return nullptr;
}

bool pushed_input::push(int16_t c) noexcept
{
    assert(is_input_byte(c) || is_input_event(c) || c == c_input_error);

    if (m_high_surrogate && !push_invalid())
        return false;

    if (!live_block()->append(c))
        return false;
    ++m_count;
    return true;
}

bool pushed_input::push(const char* text, size_t len) noexcept
{
    len = resolve_auto_length(len, text);
    if (!len)
        return true;
    if (!live_block()->append(text, len))
        return false;
    m_count += len;
    return true;
}

bool pushed_input::push_front(int16_t c) noexcept
{
    assert(is_input_byte(c) || is_input_event(c));

    // Values pushed back were read from the front block.  With no blocks,
    // they were read directly from the terminal_in.
    if (m_blocks.empty())
        m_blocks.emplace_back(false/*playback*/);
    if (!m_blocks.front().prepend(c))
        return false;
    ++m_count;
    return true;
}

bool pushed_input::push_front(const char* text, size_t len) noexcept
{
    if (!len)
        return true;
    if (m_blocks.empty())
        m_blocks.emplace_back(false/*playback*/);
    if (!m_blocks.front().prepend(text, len))
        return false;
    m_count += len;
    return true;
}

bool pushed_input::push_playback(const char* text, size_t len) noexcept
{
    if (!len)
        return true;

    block b(true/*playback*/);
    if (!b.append(text, len))
        return false;
    m_blocks.insert(m_blocks.begin(), std::move(b));
    m_count += len;
    return true;
}

#ifdef _WIN32
int32_t pushed_input::push_utf16(WCHAR c) noexcept
{
    // If c is a high surrogate then cache it for later.
    if (IS_HIGH_SURROGATE(c))
    {
        const int32_t pushed = m_high_surrogate ? push_invalid() : -1;
        m_high_surrogate = c; // After push_invalid() because that clears it.
        return pushed;
    }

    // If a high surrogate is cached then complete it.
    if (m_high_surrogate)
    {
        if (!IS_LOW_SURROGATE(c))
        {
            if (!push_invalid())
                return false;

convert_c:
            if (!to_utf8(&c, 1, m_tmp_utf8))
                return false;

push_utf8:
            if (!live_block()->ensure_capacity(m_tmp_utf8.length()))
                return false;
            for (size_t i = 0; i < m_tmp_utf8.length(); ++i)
                push(uint8_t(m_tmp_utf8.c_str()[i]));
            return true;
        }

        WCHAR convert[2];
        convert[0] = m_high_surrogate;
        convert[1] = c;
        m_high_surrogate = 0;
        if (!to_utf8(convert, 2, m_tmp_utf8))
            return false;
        goto push_utf8;
    }

    goto convert_c;
}

int32_t pushed_input::push_key_event(const KEY_EVENT_RECORD& record) noexcept
{
    // Returns:
    //  -1  =   The first iteration hit an error.  Execution was aborted.
    //  0   =   No error, but all iterations pushed nothing.
    //  1   =   Something was pushed.  All preceding iterations returned 1,
    //          regardless what the last iteration returned.
    int32_t pushed = 0;
    for (WORD count = record.wRepeatCount; count; --count)
    {
        const int32_t result = push_utf16(record.uChar.UnicodeChar);
        if (result <= 0)
            return pushed > 0 ? pushed : result;
        pushed = result;
    }
    return pushed;
}
#endif

bool pushed_input::push_invalid() noexcept
{
    m_high_surrogate = 0;
    return push(0xef) && push(0xbf) && push(0xbd);
}

int32_t pushed_input::peek() const noexcept
{
    const block* const b = first_unread_block();
    assert(b);
    return b->peek();
}

int32_t pushed_input::at(size_t index) const noexcept
{
    for (const auto& b : m_blocks)
    {
        if (index < b.size())
            return b.at(index);
        index -= b.size();
    }
    assert(false);
    return c_input_error;
}

int32_t pushed_input::read() noexcept
{
#ifdef DEBUG
    size_t count = 0;
    for (const auto& b : m_blocks)
        count += b.size();
    assert(count == m_count);
#endif

    discard_exhausted_playback();
    assert(!m_blocks.empty() && m_blocks.front().size());
    --m_count;
    return m_blocks.front().read();
}

void pushed_input::truncate(size_t count) noexcept
{
    if (count >= m_count)
        return;
    m_count = count;
    for (auto& b : m_blocks)
    {
        const size_t keep = min(count, b.size());
        b.truncate(keep);
        count -= keep;
    }
}

void pushed_input::swap(pushed_input& other) noexcept
{
    std::swap(m_blocks, other.m_blocks);
    std::swap(m_count, other.m_count);
#ifdef _WIN32
    std::swap(m_high_surrogate, other.m_high_surrogate);
    std::swap(m_tmp_utf8, other.m_tmp_utf8);
#endif
}

void pushed_input::clear() noexcept
{
    m_blocks.clear();
    m_count = 0;
#ifdef _WIN32
    m_high_surrogate = 0;
#endif
}

bool pushed_input::next_is_playback() const noexcept
{
    const block* const b = first_unread_block();
    return b && b->is_playback();
}

bool pushed_input::at_end_of_playback() const noexcept
{
    return !m_blocks.empty() && m_blocks.front().is_playback() && !m_blocks.front().size();
}

size_t pushed_input::playback_depth() const noexcept
{
    size_t depth = 0;
    for (const auto& b : m_blocks)
        depth += b.is_playback();
    return depth;
}

void pushed_input::discard_exhausted_playback() noexcept
{
    size_t n = 0;
    while (n < m_blocks.size() && m_blocks[n].is_playback() && !m_blocks[n].size())
        ++n;
    m_blocks.erase(m_blocks.begin(), m_blocks.begin() + n);
}

terminal_in* terminal_host::new_terminal_in(pushed_input& pushed)
{
    return new_basic_terminal_in(pushed);
}

terminal_out* terminal_host::new_terminal_out()
{
    return new_basic_terminal_out();
}

coord terminal_host::get_terminal_size() const
{
    return get_real_terminal_size();
}

coord get_terminal_size()
{
    return s_host ? s_host->get_terminal_size() : get_real_terminal_size();
}

void set_terminal_host(terminal_host* host)
{
    assert(!s_term_began);
    s_host = host;
}

void term_input_trace(const char* event, int32_t value, size_t count)
{
    assert(g_term_input_trace);
    assert(s_host);
    s_host->on_input_trace(event, value, count);
}

void term_log_read_key(int32_t key, const char* src)
{
    assert(g_term_log_read_key);
    assert(s_host);
    s_host->on_read_key(key, src);
}

void term_begin()
{
#ifdef _WIN32
#ifdef DEBUG
    assert(GetMainThreadId() == GetCurrentThreadId());
#endif
#endif

    assert(s_term_began >= 0);
    if (s_term_began < 0)
    {
        assert(!s_terminal_in);
        assert(!s_terminal_out);
        assert(!s_terminal_old_out);
        s_term_began = 0;
    }

    const bool begin = !s_term_began;
    if (begin)
    {
        static bool s_init_wcwidths = true;
        if (s_init_wcwidths)
        {
            s_init_wcwidths = false;
            reset_wcwidths();
        }

        assert(!s_terminal_in);
        assert(!s_terminal_out);
        assert(!s_terminal_old_out);
        s_terminal_in = s_host ? s_host->new_terminal_in(s_pushed) : new_basic_terminal_in(s_pushed);
        s_terminal_out = s_host ? s_host->new_terminal_out() : new_basic_terminal_out();
        g_term_log_read_key = s_host && s_host->wants_read_key_log();
        g_term_input_trace = s_host && s_host->wants_input_trace();
    }

    ++s_term_began;

    if (begin)
    {
#ifdef INCLUDE_BRACKETED_PASTE
        if (g_bracketed_paste)
        {
            s_bracketed_paste = true;
            term_out("\x1b[?2004h", 8);
        }
#endif
    }
}

void term_end()
{
#ifdef _WIN32
#ifdef DEBUG
    assert(GetMainThreadId() == GetCurrentThreadId());
#endif
#endif

    // It's nonsensical to call term_end while a display_accumulator is
    // active, and it can potentially lead to a crash.
    assert(!display_accumulator::active());

    assert(s_term_began > 0);
    if (s_term_began <= 0)
        return;

    if (s_term_began == 1)
    {
#ifdef INCLUDE_BRACKETED_PASTE
        if (s_bracketed_paste)
        {
            s_bracketed_paste = false;
            term_out("\x1b[?2004l", 8);
        }
#endif

        if (g_show_hide_cursor)
        {
            term_out(c_show_cursor);
            // FUTURE: cursor shape.
        }
        term_out("\x1b[m");

        term_enable_mouse_input(mouse_input_mode::none, false);

        if (s_terminal_old_out)
            term_redirect(nullptr);

        if (s_host)
            s_host->on_terminal_end();
        g_term_log_read_key = false;
        g_term_input_trace = false;

        delete s_terminal_in;
        s_terminal_in = nullptr;
        delete s_terminal_out;
        s_terminal_out = nullptr;
    }

    --s_term_began;
}

bool term_redirect(terminal_out* redirect)
{
    if (s_terminal_out)
    {
        if (s_terminal_old_out && !redirect)
        {
            s_terminal_out = s_terminal_old_out;
            s_terminal_old_out = nullptr;
            return true;
        }
        else if (!s_terminal_old_out && redirect)
        {
            s_terminal_old_out = s_terminal_out;
            s_terminal_out = redirect;
            return true;
        }
    }
    return false;
}

void term_sigint()
{
    if (s_term_began)
    {
        s_term_began = 1;
        term_end();
    }
}

#ifdef _WIN32
void term_sigclose()
{
    s_term_zombie = true;
}

bool is_term_sigclose()
{
    return s_term_zombie;
}
#endif

int32_t term_in()
{
#ifdef _WIN32
#ifdef DEBUG
    assert(GetMainThreadId() == GetCurrentThreadId());
#endif
#endif

    assert(s_term_began);
    if (!s_terminal_in)
        return c_input_eof;

    if (!s_pushed.empty())
    {
has_pushed:
        const bool macro = s_pushed.next_is_playback();
        const int32_t c = s_pushed.read();
        if (g_term_input_trace)
            term_input_trace(macro ? "read macro" : "read queued", c, s_pushed.size());
        if (g_term_log_read_key)
            term_log_read_key(c, macro ? "macro" : "queued");
        return c;
    }

    if (g_show_hide_cursor)
    {
        s_terminal_in->available(-1);
        if (!s_pushed.empty())
            goto has_pushed;
    }

    const int32_t c = s_terminal_in->read();
    assert(c < 0 || is_input_byte(c) || is_input_event(c));
    if (g_term_input_trace)
        term_input_trace("direct", c, 0);
    return c;
}

int32_t term_in_peek()
{
#ifdef _WIN32
#ifdef DEBUG
    assert(GetMainThreadId() == GetCurrentThreadId());
#endif
#endif

    assert(s_term_began);
    if (!s_terminal_in)
        return c_input_eof;

    if (!s_pushed.empty())
    {
        const int32_t c = s_pushed.peek();
        if (g_term_input_trace)
            term_input_trace(s_pushed.next_is_playback() ? "peek macro" : "peek queued", c, s_pushed.size());
        return c;
    }

    if (!s_terminal_in->available())
        return c_input_error;

    // available() may queue the input it reads.
    if (!s_pushed.empty())
    {
        const int32_t c = s_pushed.peek();
        if (g_term_input_trace)
            term_input_trace("peek queued after available", c, s_pushed.size());
        return c;
    }

    const int32_t c = s_terminal_in->peek();
    if (g_term_input_trace)
        term_input_trace("peek terminal", c, 0);
    return c;
}

bool term_in_available(const DWORD _timeout)
{
#ifdef _WIN32
#ifdef DEBUG
    assert(GetMainThreadId() == GetCurrentThreadId());
#endif
#endif

    assert(s_term_began);
    if (!s_terminal_in)
        return false;

    if (!s_pushed.empty())
    {
        if (g_term_input_trace)
            term_input_trace(s_pushed.next_is_playback() ? "available macro" : "available queued", 1, s_pushed.size());
        return true;
    }

    return s_terminal_in->available(_timeout);
}

void term_set_cursor_emphasis(bool emphasis)
{
#ifdef _WIN32
#ifdef DEBUG
    assert(GetMainThreadId() == GetCurrentThreadId());
#endif
#endif

    assert(s_term_began);
    if (!s_term_began || !s_terminal_in)
        return;

    s_terminal_in->set_cursor_emphasis(emphasis);
}

bool term_enable_mouse_input(mouse_input_mode mode, bool sgr_encoding)
{
#ifdef _WIN32
#ifdef DEBUG
    assert(GetMainThreadId() == GetCurrentThreadId());
#endif
#endif

    assert(s_term_began);
    if (!s_term_began || !s_terminal_in)
        return false;

    return s_terminal_in->enable_mouse_input(mode, sgr_encoding);
}

bool term_has_macro_input()
{
    return s_pushed.next_is_playback();
}

bool term_at_end_of_playback()
{
    return s_pushed.at_end_of_playback();
}

int32_t term_push_macro(const char* text, size_t len)
{
#ifdef _WIN32
#ifdef DEBUG
    assert(GetMainThreadId() == GetCurrentThreadId());
#endif
#endif

    if (s_pushed.playback_depth() >= size_t(c_max_playback_depth))
    {
        term_clear_playback();
        return -1;
    }

    len = resolve_auto_length(len, text);
    if (!len)
        return true;

    if (!s_pushed.push_playback(text, len))
    {
        term_clear_playback();
        return false;
    }

    if (g_term_input_trace)
        term_input_trace("push macro", uint8_t(text[0]), len);
    return true;
}

int32_t term_unread(const char* text, size_t len)
{
#ifdef _WIN32
#ifdef DEBUG
    assert(GetMainThreadId() == GetCurrentThreadId());
#endif
#endif

    len = resolve_auto_length(len, text);
    if (!len)
        return true;

    if (!s_pushed.push_front(text, len))
    {
        term_clear_playback();
        return false;
    }

    if (g_term_input_trace)
        term_input_trace("unread", uint8_t(text[0]), len);
    if (g_term_log_read_key)
    {
        for (size_t i = 0; i < len; ++i)
            term_log_read_key(uint8_t(text[i]), "unread");
    }
    return true;
}

void term_clear_playback()
{
    if (s_pushed.next_is_playback())
        s_pushed.clear();
    else
        s_pushed.discard_exhausted_playback();
}

void term_out(const char* s, size_t len)
{
    if (!s_terminal_out)
        return;

    len = resolve_auto_length(len, s);

    if (display_accumulator::active())
        display_accumulator::append(s, len);
    else
        s_terminal_out->write(s, len);
}

void ding()
{
    if (s_terminal_out)
        s_terminal_out->ding();
}

bool term_wraps_immediately()
{
    return s_terminal_out && s_terminal_out->wraps_immediately();
}

int32_t display_accumulator::s_nested = 0;
bool display_accumulator::s_can_synchronize_output = false;
bool display_accumulator::s_active = false;
bool display_accumulator::s_synchronized_output = false;

static bool s_term_ended = false;
class auto_term_end
{
public:
    ~auto_term_end()
    {
        s_term_ended = true;
        // A custom host, or things it uses, may have already been destroyed.
        // So it's the host's responsibility to end the terminal before exit.
        if (!s_term_zombie)
        {
            // The host didn't end the terminal, so the cursor could stay hidden,
            // console modes might not be restored, etc.
            assert(!s_host || !s_term_began);
            if (!s_host)
                term_sigint();
        }
    }
};

// Order of uninitialization is sensitive!
static tib::cstring s_acc;              // Must be declared before s_auto_term_end.
static auto_term_end s_auto_term_end;   // Must be declared after s_acc.

display_accumulator::display_accumulator()
{
    if (!s_nested)
    {
        assert(!s_active);
        assert(!s_synchronized_output);
        if (!s_term_ended)
        {
            assert(s_acc.empty());
            s_acc.empty();
        }
    }

    assert(m_active);
    ++s_nested;

    if (s_nested == 1)
    {
        if (!g_coalesce_output || s_term_ended)
            return;

        s_synchronized_output = s_can_synchronize_output;
        s_active = true;

        if (s_synchronized_output)
            s_acc.append("\x1b[2026h");
    }
}

display_accumulator::~display_accumulator()
{
    end();
}

void display_accumulator::end()
{
    if (!m_active)
        return;

    m_active = false;
    --s_nested;

    if (s_active && s_nested == 0)
    {
        assert(!s_term_ended); // Should be impossible here.

        cancel();
        assert(!s_active);
        assert(!s_synchronized_output);
        assert(s_acc.empty());
    }
}

void display_accumulator::cancel()
{
    if (s_active)
    {
        assert(!s_term_ended); // Should be impossible here.

        flush();
        s_active = false;
        s_synchronized_output = false;
    }
}

void display_accumulator::flush()
{
    if (!s_active)
    {
        assert(implies(!s_active, s_acc.empty()));
        return;
    }

    static int32_t s_in_flush = 0;
    if (s_active && s_in_flush <= 0)
    {
        assert(!s_term_ended); // Should be impossible here.

        ++s_in_flush;
        assert(s_in_flush <= 3);
        if (s_synchronized_output)
        {
            if (s_acc.equals("\x1b[2026h"))
                s_acc.clear();
            else
                s_acc.append("\x1b[2026l");
        }
        if (!s_acc.empty())
        {
            s_active = false;
            term_out(s_acc.c_str(), s_acc.length());
            s_acc.clear();
            s_active = true;
        }
        if (s_nested > 0 && s_synchronized_output)
            s_acc.append("\x1b[2026h");
        assert(s_in_flush > 0);
        --s_in_flush;
    }
}

void display_accumulator::append(const char* s, size_t len)
{
    assert(!s_term_ended); // Should be impossible here.

    s_acc.append(s, len);
}

#ifdef _WIN32
// In some versions of Windows, the legacy console doesn't handle CSI K
// correctly when the visible area is not the full console width.
bool preserve_window_horiz_scroll_position::s_safe_clreol_when_horiz_scrolled = false;
int32_t preserve_window_horiz_scroll_position::s_nested = 0;
HANDLE preserve_window_horiz_scroll_position::s_h = nullptr;
CONSOLE_SCREEN_BUFFER_INFO preserve_window_horiz_scroll_position::s_window;

preserve_window_horiz_scroll_position::preserve_window_horiz_scroll_position(HANDLE h)
{
    assert(implies(!s_nested, !s_h));
    ++s_nested;
    if (!s_h && h)
    {
        s_h = h;
        display_accumulator::flush();
        GetConsoleScreenBufferInfo(s_h, &s_window);
    }
}

preserve_window_horiz_scroll_position::~preserve_window_horiz_scroll_position()
{
    assert(s_nested > 0);
    if (s_h)
    {
        display_accumulator::flush();
        CONSOLE_SCREEN_BUFFER_INFO cursor;
        GetConsoleScreenBufferInfo(s_h, &cursor);
        if (cursor.srWindow.Right - cursor.srWindow.Left == s_window.srWindow.Right - s_window.srWindow.Left &&
            cursor.srWindow.Bottom - cursor.srWindow.Top == s_window.srWindow.Bottom - s_window.srWindow.Top &&
            cursor.srWindow.Left != s_window.srWindow.Left &&
            cursor.dwCursorPosition.Y >= s_window.srWindow.Top &&
            cursor.dwCursorPosition.Y <= s_window.srWindow.Bottom)
        {
            // Only restore the horizontal scroll position.  If the vertical
            // scroll position is also restored, then this interferes with
            // text output scrolling the terminal vertically when it goes past
            // the bottom of the visible window.
            const SHORT currentLeft = cursor.srWindow.Left;
            SHORT delta = 0;
            cursor.srWindow.Left = s_window.srWindow.Left;
            cursor.srWindow.Right = s_window.srWindow.Right;
            if (cursor.dwCursorPosition.X < cursor.srWindow.Left)
                delta = cursor.dwCursorPosition.X - cursor.srWindow.Left;
            else if (cursor.dwCursorPosition.X > cursor.srWindow.Right)
                delta = cursor.dwCursorPosition.X - cursor.srWindow.Right;
            cursor.srWindow.Left += delta;
            cursor.srWindow.Right += delta;
            if (cursor.srWindow.Left != currentLeft)
                SetConsoleWindowInfo(s_h, true, &cursor.srWindow);
        }
    }
    --s_nested;
    if (!s_nested)
        s_h = nullptr;
}

HANDLE is_horizpos_workaround_needed()
{
    if (is_test_harness())
        return nullptr;
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    CONSOLE_SCREEN_BUFFER_INFO csbi;
    if (!GetConsoleScreenBufferInfo(h, &csbi))
        return nullptr;
    if (csbi.srWindow.Left == 0 && csbi.srWindow.Right == csbi.dwSize.X - 1)
        return nullptr;
    return h;
}
#endif

} // namespace tib
