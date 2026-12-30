// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

// vim: set et ts=4 sw=4 cino={0s:

#pragma once

#include "tib_base.h"

namespace tib {

extern bool g_coalesce_output;
extern bool g_show_hide_cursor;

#ifdef INCLUDE_BRACKETED_PASTE
extern bool g_bracketed_paste;
#endif

constexpr int16_t c_input_error         = -1;
constexpr int16_t c_input_eof           = 0x0100;
constexpr int16_t c_input_resize        = 0x0200;

inline bool is_input_event(int32_t c) { return (c & 0x00000f00) && !(c & 0xfffff0ff); }
inline bool is_input_byte(int32_t c) { return !(c & 0xffffff00); }

enum class mouse_input_mode { none, VT200, DRAG, ANY };

class pushed_input;

// A terminal_in reads OS input and delivers it through the pushed_input queue
// it was given:  read() queues the input it reads and returns the result of
// reading the queue.  Only status codes (such as c_input_error, c_input_eof,
// or c_input_resize) may be returned without going through the queue.
class terminal_in
{
public:
    virtual             ~terminal_in() = default;
    virtual int32_t     read() noexcept = 0;
    virtual bool        available(uint32_t timeout=0) noexcept = 0;
    // Returns the next input value without consuming it, or c_input_error if
    // none is available.  Must not wait.  A terminal_in whose available()
    // queues the input it reads does not need to override this.
    virtual int32_t     peek() noexcept { return c_input_error; }
    virtual void        set_cursor_emphasis(bool emphasis) noexcept { m_cursor_emphasis = emphasis; }
    virtual bool        enable_mouse_input(mouse_input_mode mode, bool sgr_encoding) noexcept { return false; }

protected:
    virtual void        show_cursor(bool show) noexcept;

protected:
    bool                m_cursor_emphasis = false;
};

class terminal_out
{
public:
    virtual             ~terminal_out() = default;
    virtual void        write(const char* s, size_t len) noexcept = 0;
    virtual void        ding() noexcept = 0;
    // Returns true if printing in the terminal's last column moves the cursor
    // to the next row immediately (scrolling the terminal when the cursor is
    // on the last row), instead of deferring the wrap until the next
    // printable character.
    virtual bool        wraps_immediately() const noexcept { return false; }
};

// A host can supply a terminal_host to customize the terminal.  The default
// implementations provide tib's stock behavior.
//
// The outermost term_begin() calls new_terminal_in() and new_terminal_out(),
// and tib owns the returned objects.  The outermost term_end() (including a
// forced end via term_sigint()) calls on_terminal_end() and then deletes the
// objects.  A host that keeps pointers to the objects it created must let go
// of them in on_terminal_end().
class terminal_host
{
public:
    virtual             ~terminal_host() = default;
    virtual terminal_in* new_terminal_in(pushed_input& pushed);
    virtual terminal_out* new_terminal_out();
    virtual void        on_terminal_end() noexcept {}
    // This can be called at any time, including when no terminal is active and
    // while output is being accumulated.  It must not write any output.
    virtual coord       get_terminal_size() const;
    // Queried once at the outermost term_begin(); the answers apply until the
    // matching term_end().  on_read_key() and on_input_trace() are called
    // only while the corresponding answer is true.
    virtual bool        wants_read_key_log() const noexcept { return false; }
    virtual bool        wants_input_trace() const noexcept { return false; }
    // Called for consumed input and for input pushed back to be read again,
    // not for peeks.  Tib's term_in() reports what it reads from the queue,
    // tib's terminal_in reports what its read() returns, and term_unread()
    // reports each value it pushes back, with src "unread".
    virtual void        on_read_key(int32_t key, const char* src) noexcept {}
    virtual void        on_input_trace(const char* event, int32_t value, size_t count) noexcept {}
};

// The host owns the terminal_host object, which must outlive any terminal
// created through it.  Pass nullptr for no custom host, which uses tib's
// stock behavior.  Must not be called while a terminal is active.
//
// When there is a custom host, the program must call term_end() or
// term_sigint() before it exits.  Tib automatically ends a terminal that's
// still active during exit only when there is no custom host.
void set_terminal_host(terminal_host* host);

void term_begin();
void term_end();
bool term_redirect(terminal_out* redirect); // Only one at a time.
void term_sigint();
#ifdef _WIN32
void term_sigclose();
bool is_term_sigclose();
#endif

int32_t term_in();
int32_t term_in_peek();
bool term_in_available(DWORD timeout=0);
void term_set_cursor_emphasis(bool emphasis);
bool term_enable_mouse_input(mouse_input_mode mode, bool sgr_encoding=true);

bool term_has_macro_input();       // The next input comes from macro text.
bool term_at_end_of_playback();    // The last input read ended macro text.

void term_out(const char* s, size_t len=c_auto_length);
void ding();
bool term_wraps_immediately();

size_t fits_in_wcwidth(const char* s, const size_t len, const uint16_t truncate_width, uint16_t* truncated_width);

bool ensure_term_caps();
coord get_terminal_size();

// Queued input is a sequence of blocks, read from the front.  Each block is
// either playback text or live input.  Each playback text is its own block,
// pushed at the front.  Live input is appended to the live block at the back.
// Values pushed back after being read go back into the front block.
//
// A playback block is freed by the first read that finds it exhausted, not by
// reading its last value.  So until the next read, the exhausted block marks
// the end of its playback text, and playback pushed by its last key sequence
// is nested within it.
class pushed_input
{
public:
                        ~pushed_input() noexcept = default;
                        pushed_input() = default;
                        pushed_input(const pushed_input&) = delete;
    pushed_input&       operator=(const pushed_input&) = delete;
    bool                empty() const noexcept { return !m_count; }
    size_t              size() const noexcept { return m_count; } // Unread values.
    bool                push(int16_t c) noexcept;           // Appends live input.
    bool                push(const char* text, size_t len=c_auto_length) noexcept;
    bool                push_front(int16_t c) noexcept;     // Pushes back read values.
    bool                push_front(const char* text, size_t len) noexcept;
    bool                push_playback(const char* text, size_t len) noexcept;
#ifdef _WIN32
    int32_t             push_utf16(WCHAR c) noexcept;
    int32_t             push_key_event(const KEY_EVENT_RECORD& record) noexcept;
#endif
    bool                push_invalid() noexcept;
    int32_t             peek() const noexcept;
    int32_t             at(size_t index) const noexcept;    // Index from the front.
    int32_t             read() noexcept;
    void                truncate(size_t count) noexcept;    // Keeps the first count values.
    void                swap(pushed_input& other) noexcept;
    void                clear() noexcept;

    bool                next_is_playback() const noexcept;
    bool                at_end_of_playback() const noexcept;
    size_t              playback_depth() const noexcept;    // Includes exhausted blocks.
    void                discard_exhausted_playback() noexcept;

private:
    class block
    {
    public:
                        ~block() noexcept;
                        block(bool playback) noexcept : m_playback(playback) {}
                        block(block&& other) noexcept;
        block&          operator=(block&& other) noexcept;
                        block(const block&) = delete;
        block&          operator=(const block&) = delete;
        bool            is_playback() const noexcept { return m_playback; }
        size_t          size() const noexcept { return m_count; }
        bool            append(int16_t c) noexcept;
        bool            append(const char* text, size_t len) noexcept;
        bool            prepend(int16_t c) noexcept;
        bool            prepend(const char* text, size_t len) noexcept;
        bool            ensure_capacity(size_t num) noexcept;
        int32_t         peek() const noexcept;
        int32_t         at(size_t index) const noexcept;
        int32_t         read() noexcept;
        void            truncate(size_t count) noexcept;
    private:
        int16_t*        m_data = nullptr;
        size_t          m_size = 0;
        size_t          m_head = 0;
        size_t          m_count = 0;
        bool            m_playback;
    };

    block*              live_block() noexcept;
    const block*        first_unread_block() const noexcept;

    std::vector<block>  m_blocks;   // m_blocks[0] is the front.
    size_t              m_count = 0; // Unread values in all blocks.

#ifdef _WIN32
    WCHAR               m_high_surrogate = 0;
    cstring             m_tmp_utf8;
#endif
};

class display_accumulator
{
    friend void term_out(const char*, size_t);
public:
                        ~display_accumulator();
                        display_accumulator();
    void                end();
    void                cancel();
    static void         synchronize_output(bool sync) { s_can_synchronize_output = sync; }
    static bool         active() { return s_active; }
    static bool         synchronized_output() { return s_synchronized_output; }
    static void         flush();
private:
    static void         append(const char* s, size_t len);
private:
    static int32_t      s_nested;
    static bool         s_can_synchronize_output;
    static bool         s_active;
    static bool         s_synchronized_output;
    bool                m_active = true;
};

#ifdef _WIN32
// When the Windows legacy console window's visible area is a subset of the
// console width, then the visible area can jitter around or can accidentally
// clip the region that gets cleared by CSI K (Erase in Line, aka EL).  The
// technique encapsulated in preserve_window_horiz_scroll_position minimizes
// the amount of jitter.
class preserve_window_horiz_scroll_position
{
public:
                        preserve_window_horiz_scroll_position(HANDLE h);
                        ~preserve_window_horiz_scroll_position();
    static void         set_clreol_is_safe(bool safe) { s_safe_clreol_when_horiz_scrolled = safe; }
    static bool         can_use_clreol() { return !s_h || s_safe_clreol_when_horiz_scrolled; }
private:
    static bool         s_safe_clreol_when_horiz_scrolled;
    static int32_t      s_nested;
    static HANDLE       s_h;
    static CONSOLE_SCREEN_BUFFER_INFO s_window;
};

HANDLE is_horizpos_workaround_needed();
#endif

} // namespace tib
