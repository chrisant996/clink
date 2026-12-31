// Copyright (c) 2022 Christopher Antos
// License: http://opensource.org/licenses/MIT

#pragma once

#define NOMINMAX
#define VC_EXTRALEAN
#ifndef BUILD_READLINE
#define WIN32_LEAN_AND_MEAN
#endif

#if defined(DEBUG) && defined(_MSC_VER)
#define INCLUDE_CALLSTACKS
#define USE_RTTI
#endif

#if defined(DEBUG) && defined(_MSC_VER)
#if !defined(__SANITIZE_ADDRESS__) && !defined(USE_ASAN)
#define USE_MEMORY_TRACKING
#endif
#endif

//------------------------------------------------------------------------------
// Define FISH_ARROW_KEYS to make arrow keys in clink-select-complete move as in
// fish shell completion.  Otherwise they move as in powershell completion.
#define FISH_ARROW_KEYS

//------------------------------------------------------------------------------
// Define to use "..." rather than "…" when truncating things.
//#define USE_ASCII_ELLIPSIS

//------------------------------------------------------------------------------
// Define to show vertical scrollbars in clink-select-complete and popup lists.
#define SHOW_VERT_SCROLLBARS

//------------------------------------------------------------------------------
// Define to include the match.coloring_rules setting.
// The %CLINK_MATCH_COLORS% environment variable is included regardless.
#define INCLUDE_MATCH_COLORING_RULES

//------------------------------------------------------------------------------
// Define to include Detours support.
#define INCLUDE_DETOURS 1

//------------------------------------------------------------------------------
// Define to make the horizontal scroll markers be 2 characters wide, instead
// of 1 character wide.  These are the "<" and ">" markers displayed when the
// input line exceeds the allotted screen area for the input line.
//#define WIDE_HORZ_SCROLL_MARKERS

//------------------------------------------------------------------------------
// Define to store word offsets and lengths as 32 bits instead of 16 bits (see
// word_length_t in line_state.h).
#define USE_32BIT_WORD_LENGTHS

//------------------------------------------------------------------------------
// Define to make mouse input coordinates be 1-based positions in the console
// screen buffer.  Otherwise they're 1-based positions in the console window,
// as in the VT mouse protocols.  This affects both Clink and tib.
#define TIB_USE_MOUSE_BUFFER_COORDS

//------------------------------------------------------------------------------
// Debugging options.
#ifdef DEBUG
//#define TRACE_ASSERT_STACK
//#define SHOW_DISPLAY_GENERATION
//#define DEBUG_RESOLVEIMPL
//#define USE_OS_UTF_CONVERSION
#endif

//------------------------------------------------------------------------------
// Define this to maintain a clink._internal._loaded_scripts table tracking an
// array of scripts that have been loaded during the session.
#define LUA_TRACK_LOADED_FILES

//------------------------------------------------------------------------------
// Define this to run `pushd` repeatedly and expose the directory stack.
// However, it relys on writing temporary batch scripts, which adds possible
// failure points and performance degradation.
//#define CAPTURE_PUSHD_STACK

//------------------------------------------------------------------------------
// Define this to only load Lua scripts whose long name has an exact ".lua"
// extension.  This counteracts 8.3 short names compatibility in Windows.
// It's disabled for consistency with everything else that uses "*.lua".
//#define LUA_FILTER_8DOT3_SHORT_NAMES

//------------------------------------------------------------------------------
// Define this to attempt to automatically choose an appropriate default for
// `color.suggestion` based on the current console color table.  This can't be
// enabled by default because it requires the terminal to support 8-bit or
// 24-bit color; some terminals don't, and there's no way to check whether a
// terminal supports them.  Maybe once Windows Terminal supports returning the
// console color table then this could be enabled for Windows Terminal.
// https://github.com/microsoft/terminal/issues/10639
//#define AUTO_DETECT_CONSOLE_COLOR_THEME

//------------------------------------------------------------------------------
// Clink doesn't support rl_byte_oriented mode.  Defining it to 0 lets the
// compiler optimize away any code specific to that mode.
#define rl_byte_oriented    (0)

//------------------------------------------------------------------------------
// Override CRT/STL doom.
// This requires __msvc_doom_core.hpp, which MSVC 14.44 (VS2022) doesn't have.
// MSVC 14.52 (VS2026) has it; versions in between haven't been checked.
#if defined(USE_CUSTOM_DOOM_FUNCTION) && (!defined(_MSC_VER) || _MSC_VER < 1952)
#undef USE_CUSTOM_DOOM_FUNCTION
#endif
#ifdef USE_CUSTOM_DOOM_FUNCTION
#ifdef __cplusplus
#include <__msvc_doom_core.hpp>
namespace assertion_detail
{
    [[noreturn]] inline void original_stl_doom(const char* message)
    {
        _MSVC_STL_DOOM_FUNCTION(message);
    }

    [[noreturn]] void custom_stl_doom(const char* message);
}
#undef _MSVC_STL_DOOM_FUNCTION
#define _MSVC_STL_DOOM_FUNCTION(msg) ::assertion_detail::custom_stl_doom(msg)
#endif
#endif
