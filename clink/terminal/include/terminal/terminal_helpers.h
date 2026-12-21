// Copyright (c) 2021 Christopher Antos
// License: http://opensource.org/licenses/MIT

#pragma once

#include "attributes.h"

#include <core/base.h>

class terminal_in;
class terminal_out;
class wstr_base;

//------------------------------------------------------------------------------
extern "C" int32 is_locked_cursor();
extern "C" int32 lock_cursor(int32 lock);
extern "C" int32 show_cursor(int32 visible);
extern bool is_enhanced_cursor();
extern "C" int32 cursor_style(HANDLE handle, int32 style, int32 visible);
extern "C" const char* get_popup_colors();
extern "C" const char* get_popup_desc_colors();
extern "C" const char* get_popup_border_colors(const char* preferred=nullptr);
extern "C" const char* get_popup_header_colors(const char* preferred=nullptr);
extern "C" const char* get_popup_footer_colors(const char* preferred=nullptr);
extern "C" const char* get_popup_select_colors(const char* preferred=nullptr);
extern "C" const char* get_popup_selectdesc_colors(const char* preferred=nullptr);
extern "C" void use_processed_input(int32 processed);
extern "C" DWORD cleanup_console_input_mode(DWORD mode);
extern "C" void use_host_input_mode(HANDLE h, DWORD current_mode);
extern "C" void use_clink_input_mode(HANDLE h);
extern "C" DWORD select_mouse_input(DWORD mode);
extern "C" void terminal_begin_command();
extern "C" void terminal_end_command();
extern void make_found_ansi_handler_string(str_base& out);
extern bool make_ftsc(const char* code, str_base& out);
extern const char* get_ansicon_problem();
extern void debug_show_console_mode(const DWORD* prev_mode=nullptr, const char* tag=nullptr);
extern void override_stdio_handles(HANDLE hin, HANDLE hout);
extern "C" HANDLE get_std_handle(DWORD n);

// Converts 1-based mouse input coordinates to 0-based console screen buffer
// coordinates.  See TIB_USE_MOUSE_BUFFER_COORDS in bldopts.h.
extern void mouse_to_screen_buffer_pos(uint32& x, uint32& y);

//------------------------------------------------------------------------------
// Scoped configuration of console mode.
//
// Clear 'processed input' flag so key presses such as Ctrl-C and Ctrl-S aren't
// swallowed.  We also want events about window size changes.
//
// Also initialize ENABLE_MOUSE_INPUT according to setting and terminal state.
class console_config
{
public:
                    console_config(HANDLE handle=nullptr, bool accept_mouse_input=false);
                    ~console_config();
    static void     fix_quick_edit_mode(DWORD& mode);

private:
    static bool     is_mouse_modifier();
    static bool     no_mouse_modifiers();
    const HANDLE    m_handle;
    DWORD           m_prev_mode;
    bool            m_prev_accept_mouse_input;

#ifdef DEBUG
    static int32    s_nested;
#endif
};

//------------------------------------------------------------------------------
enum class console_theme : uint8 { unknown, system, dark, light };
void detect_console_theme();
uint8 get_console_faint_text();
uint8 get_console_default_attr();
console_theme get_console_theme();

//------------------------------------------------------------------------------
bool adjust_console_title(const wchar_t* const _title, wstr_base& out);

//------------------------------------------------------------------------------
typedef const RGB_t (&PALETTE_t)[16];
inline const PALETTE_t& PALETTE_cast(const COLORREF (&ColorTable)[16])
{
    return *reinterpret_cast<const RGB_t (*)[16]>(&ColorTable);
}
int FindBestPaletteMatch(const RGB_t& input, const RGB_t (&palette)[16]);

//------------------------------------------------------------------------------
// Logs a consumed input value.  Callers must check g_debug_log_terminal first.
void log_read_key(int32 key, const char* src);

//------------------------------------------------------------------------------
class suppress_write_console_logging : public no_copy
{
public:
    suppress_write_console_logging();
    ~suppress_write_console_logging();
    static bool is_suppressed();
};

//------------------------------------------------------------------------------
class suppress_implicit_write_console_logging : public suppress_write_console_logging
{
public:
    suppress_implicit_write_console_logging();
    ~suppress_implicit_write_console_logging();
    static bool is_suppressed();
};

//------------------------------------------------------------------------------
class terminal_fwrite_context
{
public:
    terminal_fwrite_context(const char* ctx);
    ~terminal_fwrite_context();
    static const char* get_context();
private:
    const char* const m_old;
};
