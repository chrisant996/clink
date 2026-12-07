// Copyright (c) 2020 Christopher Antos, Martin Ridgers
// License: http://opensource.org/licenses/MIT

#pragma once

//------------------------------------------------------------------------------
class input_dispatcher
{
public:
    virtual void    dispatch(int32 bind_group) = 0;
    virtual bool    available(uint32 timeout) = 0;
    virtual int32   peek() = 0;

    // Reads one input and dispatches it.  Returns false when the caller's
    // nested input loop should stop (e.g. on a signal or abort).
    virtual bool    dispatch_input() = 0;
};
