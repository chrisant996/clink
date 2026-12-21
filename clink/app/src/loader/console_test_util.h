// Copyright (c) 2017 Martin Ridgers
// License: http://opensource.org/licenses/MIT

// Helpers shared by loader commands that test drawing in a console:
// drawtest and reflowtest.

#pragma once

#include <core/settings.h>
#include <lib/line_editor.h>
#include <terminal/terminal.h>
#include <terminal/terminal_out.h>
#include <terminal/terminal_helpers.h>
#include <terminal/terminal_host.h>

#include <functional>

//------------------------------------------------------------------------------
struct handle
{
           handle()                 = default;
           handle(const handle&)    = delete;
           handle(const handle&&)   = delete;
           handle(HANDLE h)         { value = (h == INVALID_HANDLE_VALUE) ? nullptr : h; }
           ~handle()                { close(); }
           operator HANDLE () const { return value; }
    void   operator = (HANDLE h)    { close(); value = h; }
    void   close()                  { if (value != nullptr) CloseHandle(value); value = nullptr; }
    HANDLE value = nullptr;
};



//------------------------------------------------------------------------------
// Runs a line_editor on a separate thread, and lets the caller press keys.
class test_editor
{
public:
    // create() makes the editor without running it.  banner is written before
    // the editor starts, if not null.  init_readline initializes Readline
    // (which creates g_tib) before creating the editor.  before_edit is called
    // after the editor is created, if set.
    void            create(const char* prompt, const char* banner=nullptr, bool init_readline=false,
                           const std::function<void()>& before_edit=nullptr);
    // start() creates the editor and runs it on a separate thread.
    void            start(const char* prompt, const char* banner=nullptr, bool init_readline=false,
                          const std::function<void()>& before_edit=nullptr);
    // run() runs the created editor on the calling thread, until a line is
    // accepted.
    void            run();
    void            end();
    void            press_keys(const char* keys);
    bool            done() { return m_done; }

private:
    static DWORD WINAPI thread_proc(void* param);

    line_editor*    m_editor = nullptr;
    handle          m_thread;
    volatile bool   m_done = true;

    console_config* m_cc = nullptr;
};

//------------------------------------------------------------------------------
inline DWORD WINAPI test_editor::thread_proc(void* param)
{
    auto* self = (test_editor*)param;
    str<> tmp;
    self->m_editor->edit(tmp);
    self->m_done = true;
    return 0;
}

//------------------------------------------------------------------------------
inline void test_editor::create(const char* prompt, const char* banner, bool init_readline,
                                const std::function<void()>& before_edit)
{
#ifdef DEBUG
    settings::TEST_set_ever_loaded();
#endif

    init_terminal();
    terminal_begin();
    m_cc = new console_config();

    if (init_readline)
    {
        extern void initialise_readline(bool no_user, bool preserve_editing_mode);
        initialise_readline(true/*no_user*/, false/*preserve_editing_mode*/);
    }

    line_editor::desc desc(nullptr);
    desc.prompt = prompt;
    m_editor = line_editor_create(desc);

    if (banner)
        tib::term_out(banner);

    if (before_edit)
        before_edit();

    m_done = false;
}

//------------------------------------------------------------------------------
inline void test_editor::start(const char* prompt, const char* banner, bool init_readline,
                               const std::function<void()>& before_edit)
{
    create(prompt, banner, init_readline, before_edit);
    m_done = false;
    m_thread = CreateThread(nullptr, 0, thread_proc, this, 0, nullptr);
}

//------------------------------------------------------------------------------
inline void test_editor::run()
{
    m_done = false;
    str<> tmp;
    m_editor->edit(tmp);
    m_done = true;
}

//------------------------------------------------------------------------------
inline void test_editor::end()
{
    if (m_thread)
    {
        if (!m_done)
            press_keys("\n");
        WaitForSingleObject(m_thread, INFINITE);
        m_thread.close();
    }
    line_editor_destroy(m_editor);
    m_editor = nullptr;
    delete m_cc;
    m_cc = nullptr;
    uninit_terminal();
}

//------------------------------------------------------------------------------
inline void test_editor::press_keys(const char* keys)
{
    HANDLE handle = GetStdHandle(STD_INPUT_HANDLE);
    DWORD written;

    INPUT_RECORD input_record = { KEY_EVENT };
    KEY_EVENT_RECORD& key_event = input_record.Event.KeyEvent;
    key_event.bKeyDown = TRUE;
    while (int32 c = *keys++)
    {
        key_event.uChar.UnicodeChar = wchar_t(c);
        WriteConsoleInput(handle, &input_record, 1, &written);
    }
}
