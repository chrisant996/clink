// Copyright (c) 2023 Christopher Antos
// License: http://opensource.org/licenses/MIT

#pragma once

#include <core/base.h>

extern void (*after_signal_hook_fn)();

// See the comment in clink_ctrlevent.h for how code participates in signal
// detection and response.
void clink_handle_signal(int32 sig);
