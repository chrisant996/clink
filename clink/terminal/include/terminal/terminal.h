// Copyright (c) 2018 Martin Ridgers
// License: http://opensource.org/licenses/MIT

#pragma once

#include <core/base.h>

class screen_buffer;
class terminal_in;
class terminal_out;
class input_idle;

//------------------------------------------------------------------------------
enum class bell_preference { none, audible, visible };

//------------------------------------------------------------------------------
//extern uint32 g_ambiguous_keyseq_timeout;
#define g_ambiguous_keyseq_timeout _rl_keyseq_timeout
extern "C" int g_ambiguous_keyseq_timeout;
extern bell_preference g_bell_preference;
extern bool g_debug_log_input_pipeline;

//------------------------------------------------------------------------------
void                terminal_discover_config(terminal_in* in);
bool                terminal_has_synchronize_output();
extern "C" char*    tgetstr(const char* name, char** out);

//------------------------------------------------------------------------------
const char*         find_key_name(const char* keyseq, int32& len, int32& eqclass, int32& order);

//------------------------------------------------------------------------------
void                set_verbose_input(int32 verbose); // 1 = inline, 2 = at top of screen
void                interrupt_input();
void                clear_interrupt_input();
void                reset_keyseq_to_name_map();

//------------------------------------------------------------------------------
// The active terminal is the pair of Clink terminal objects in use by the
// current terminal session.  Whatever creates the session's terminal objects
// sets them, and clears them before the objects are destroyed.  Outside of a
// session they are nullptr.
void                set_active_terminal_in(terminal_in* in);
void                set_active_terminal_out(terminal_out* out);
terminal_in*        get_active_terminal_in();
terminal_out*       get_active_terminal_out();
