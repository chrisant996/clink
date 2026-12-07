// Copyright (c) 2015 Martin Ridgers
// License: http://opensource.org/licenses/MIT

#pragma once

#include <stdio.h>
#include <sys/stat.h>
#ifdef CAPTURE_PUSHD_STACK
#include <vector>
class str_moveable;
#endif

class str_base;

#ifndef _S_IFLNK
#define _S_IFLNK        (0x0800)
#define S_IFLNK         _S_IFLNK
#define S_ISLNK(m)      (((m)&S_IFLNK) == S_IFLNK)
#endif

//------------------------------------------------------------------------------
namespace os
{

enum {
    path_type_invalid,
    path_type_file,
    path_type_dir,
};

enum {
    drive_type_unknown,
    drive_type_invalid,
    drive_type_remote,      // Remote (network) drive.
    drive_type_removable,   // Floppy, thumb drive, flash card reader, CD-ROM, etc.
    drive_type_fixed,       // Hard drive, flash drive, etc.
    drive_type_ramdisk,     // RAM disk.
};

enum temp_file_mode {
    normal              = 0x0000,   // text mode (translate line endings)
    binary              = 0x0001,   // binary mode (no translation)
    delete_on_close     = 0x0002,   // delete on close (requires FILE_SHARE_DELETE)
};

enum argv_quote_mode {
    for_createprocess   = 0x0000,   // quote for CreateProcess, if arg requires quoting
    for_cmd             = 0x0001,   // quote for cmd.exe, if arg requires quoting
    force               = 0x0002,   // force arg to be quoted
};

enum subsystem_type {
    unknown,
    console,
    GUI
};

DEFINE_ENUM_FLAG_OPERATORS(temp_file_mode);

class high_resolution_clock
{
public:
                high_resolution_clock();
    double      elapsed() const;
private:
    double      m_freq;
    int64       m_start;
};

struct clipboard_provider
{
    virtual bool get_clipboard_text(str_base& out) = 0;
    virtual bool set_clipboard_text(const char* text, int32 length) = 0;
};

DWORD   get_file_attributes(const wchar_t* path, bool* symlink=nullptr);
DWORD   get_file_attributes(const char* path, bool* symlink=nullptr);
int32   get_path_type(const char* path);
int32   get_drive_type(const char* path);
int32   get_drive_type(const char* path, size_t len);
int32   get_file_size(const char* path);
bool    is_hidden(const char* path);
bool    get_current_dir(str_base& out);
bool    set_current_dir(const char* dir);
bool    make_dir(const char* dir);
bool    remove_dir(const char* dir);
bool    unlink(const char* path);
bool    move(const char* src_path, const char* dest_path);
bool    copy(const char* src_path, const char* dest_path);
bool    get_temp_dir(str_base& out);
FILE*   create_temp_file(str_base* out=nullptr, const char* prefix=nullptr, const char* ext=nullptr, temp_file_mode mode=normal, const char* path=nullptr);
bool    expand_env(const char* in, str_base& out, int32* point=nullptr);
bool    expand_env(const char* in, size_t in_len, str_base& out, int32* point=nullptr);
bool    get_env(const char* name, str_base& out);
bool    set_env(const char* name, const char* value);
bool    get_alias(const char* name, str_base& out);
bool    set_alias(const char* name, const char* command);
bool    get_short_path_name(const char* path, str_base& out);
bool    get_long_path_name(const char* path, str_base& out);
bool    get_full_path_name(const char* path, str_base& out);
bool    get_full_path_name(const char* path, str_base& out, size_t len);
bool    is_remote(const char* path, bool path_is_full=false);
bool    get_net_connection_name(const char* path, str_base& out);
double  clock();
time_t  filetime_to_time_t(const FILETIME& ft);
bool    get_clipboard_text(str_base& out);
bool    set_clipboard_text(const char* text, int32 length);
bool    disambiguate_abbreviated_path(const char*& in, str_base& out);
bool    is_elevated();
bool    run_as_admin(HWND hwnd, const wchar_t* file, const wchar_t* args);
subsystem_type get_executable_subsystem(const char* file);

#if 0
void    append_argv(str_base& out, const char* arg, argv_quote_mode mode);
#endif

void    set_clipboard_provider(clipboard_provider* clip);

void    map_errno();
void    map_errno(unsigned long const oserrno);

void    set_errorlevel(int32 errorlevel);
int32   get_errorlevel();
bool    format_error_message(DWORD code, str_base& out, const char* tag=nullptr, const char* sep=nullptr);

#ifdef CAPTURE_PUSHD_STACK
void    set_pushd_stack(std::vector<str_moveable>& stack);
void    get_pushd_stack(std::vector<str_moveable>& stack);
#else
void    set_pushd_depth(int32 depth);
#endif
int32   get_pushd_depth();

void    set_shellname(const wchar_t* shell_name);
const wchar_t* get_shellname();

int32   system(const char* command, const char* cwd);
HANDLE  spawn_internal(const char* command, const char* cwd=nullptr, HANDLE hin=0, HANDLE hout=0, bool create_no_window=false);
HRESULT shell_unzip(const char* zip, const char* dest, str_base& err_msg);

HANDLE  dup_handle(HANDLE process_handle, HANDLE h, bool inherit=false);

void    make_version_string(str_base& out);

}; // namespace os
