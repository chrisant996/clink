// Copyright (c) 2015 Martin Ridgers
// License: http://opensource.org/licenses/MIT

#pragma once

#include <core/str.h>

//------------------------------------------------------------------------------
class fs_fixture
{
public:
                    fs_fixture(const char** fs=nullptr);
                    ~fs_fixture() noexcept(false);
    const char*     get_root() const;
    void            make_current() const;

    static DWORD    get_total_retry_sleep_duration();

private:
    void            clean(const char* path);
    str<>           m_root;
    const char**    m_fs;
};
