// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"

#ifdef USE_CUSTOM_DOOM_FUNCTION

#include <core/base.h>
#include <core/callstack.h>

#include <stdio.h>
#include <stdlib.h>

namespace assertion_detail
{
    [[noreturn]] void custom_stl_doom(const char* message)
    {
        if (!g_use_gui_assertions)
        {
            // Print the doom message (which should be printed already).
            puts("");
            puts(message);

            // Print the callstack.
            constexpr int32 c_total_frames = 20;
            char stack[4096];
            void* frames[c_total_frames];
            const int32 captured = get_callstack_frames(1, c_total_frames, frames, nullptr);
            format_frames(captured, frames, 0, stack, _countof(stack), true/*newlines*/);
            puts("\nCallstack:");
            puts(stack);

            // Make sure the output is flushed before exiting.
            fflush(stdout);

            // The same exit code as __fastfail(5/*FAST_FAIL_INVALID_ARG*/)
            // uses in the default doom function, for consistency.
            _exit(0xC0000409 /*STATUS_STACK_BUFFER_OVERRUN*/);
        }

        original_stl_doom(message);
    }
}

#endif // USE_CUSTOM_DOOM_FUNCTION
