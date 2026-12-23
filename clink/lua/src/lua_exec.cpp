/* Copyright (c) 2013 Martin Ridgers
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#include "pch.h"
#include "core/str.h"

// Lua includes.
extern "C" {
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
} // extern "C"

////////////////////////////////////////////////////////////////////////////////
//                                                                            //
//  DEPRECATED:  THE lua_execute FUNCTION EXISTS FOR BACKWARD COMPATABILITY.  //
//               USE os_execute INSTEAD.                                      //
//                                                                            //
////////////////////////////////////////////////////////////////////////////////

#if defined(__MINGW32__) && !defined(__MINGW64__)
#   define JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE 0x00002000
#endif

//------------------------------------------------------------------------------
typedef struct
{
    HANDLE  read;
    HANDLE  write;
} pipe_t;

enum
{
    ReadHandleInheritable   = 1 << 0,
    WriteHandleInheritable  = 1 << 1,
};

//------------------------------------------------------------------------------
typedef struct
{
   PROCESS_INFORMATION  pi;
   HANDLE               job;
   int32                timeout;
} exec_state_t;

//------------------------------------------------------------------------------
int32 create_pipe(int32 flags, pipe_t* pipe)
{
    BOOL ok;
    SECURITY_ATTRIBUTES sa;

    // Init data.
    pipe->read = nullptr;
    pipe->write = nullptr;

    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = nullptr;
    sa.bInheritHandle = !!(flags & (ReadHandleInheritable|WriteHandleInheritable));

    // Create the pipe.
    ok = CreatePipe(&pipe->read, &pipe->write, &sa, 0);
    if (ok == FALSE)
    {
        return 0;
    }

    // Adjust inherit flags on the handles.
    if (!(flags & ReadHandleInheritable))
    {
        SetHandleInformation(pipe->read, HANDLE_FLAG_INHERIT, 0);
    }

    if (!(flags & WriteHandleInheritable))
    {
        SetHandleInformation(pipe->write, HANDLE_FLAG_INHERIT, 0);
    }

    return 1;
}

//------------------------------------------------------------------------------
void destroy_pipe(pipe_t* pipe)
{
    if (pipe->read)
    {
        CloseHandle(pipe->read);
        pipe->read = nullptr;
    }

    if (pipe->write)
    {
        CloseHandle(pipe->write);
        pipe->write = nullptr;
    }
}

//------------------------------------------------------------------------------
static HANDLE create_job()
{
    HANDLE handle;

    handle = CreateJobObject(nullptr, nullptr);
    if (handle != nullptr)
    {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit_ex = { 0 };
        JOBOBJECT_BASIC_LIMIT_INFORMATION* limit = &limit_ex.BasicLimitInformation;

        limit->LimitFlags |= JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;

        if (SetInformationJobObject(handle, JobObjectExtendedLimitInformation,
            &limit_ex, sizeof(limit_ex)) == FALSE)
        {
            CloseHandle(handle);
            handle = nullptr;
        }
    }

    return handle;
}

//------------------------------------------------------------------------------
// Ends the job when the process exits or the timeout elapses.  Ending the job
// also ends any descendants that may still hold the stdout pipe open.  The
// main thread owns the handles and closes them.
static DWORD WINAPI thread_proc(exec_state_t* state)
{
    WaitForSingleObject(state->pi.hProcess, state->timeout);
    TerminateJobObject(state->job, DWORD(-1));
    return 0;
}

//------------------------------------------------------------------------------
static char* next_line(char* str)
{
    static const char* EOLS = "\r\n";
    char* eol;

    if (eol = strpbrk(str, EOLS))
    {
        do
        {
            *eol = '\0';
            ++eol;
        }
        while (*eol == '\r' || *eol == '\n');
    }
    else
    {
        eol = str + strlen(str);
    }

    return *eol ? eol : nullptr;
}

//------------------------------------------------------------------------------
static HANDLE open_nul(DWORD access)
{
    SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
    HANDLE h = CreateFileW(L"NUL", access, FILE_SHARE_READ|FILE_SHARE_WRITE, &sa,
        OPEN_EXISTING, 0, nullptr);
    return (h == INVALID_HANDLE_VALUE) ? nullptr : h;
}

//------------------------------------------------------------------------------
static void close_handle(HANDLE& h)
{
    if (h)
    {
        CloseHandle(h);
        h = nullptr;
    }
}

//------------------------------------------------------------------------------
// Gets the full path to the command processor:  %COMSPEC% if it's set,
// otherwise cmd.exe in the system directory.
static bool get_cmd_exe(wchar_t* out, DWORD max_count)
{
    DWORD len = GetEnvironmentVariableW(L"COMSPEC", out, max_count);
    if (len && len < max_count)
        return true;

    static const wchar_t c_cmd_exe[] = L"\\cmd.exe";
    len = GetSystemDirectoryW(out, max_count);
    if (!len || len + _countof(c_cmd_exe) > max_count)
        return false;
    wcscpy_s(out + len, max_count - len, c_cmd_exe);
    return true;
}

//------------------------------------------------------------------------------
int32 lua_execute(lua_State* state)
{
    static const DWORD process_flags = NORMAL_PRIORITY_CLASS|CREATE_NO_WINDOW|CREATE_SUSPENDED;

    const char* cmd;
    int32 arg_count;
    BOOL ok;
    STARTUPINFOW si = { sizeof(si) };
    pipe_t pipe_stdout;
    HANDLE std_err;
    HANDLE std_in;
    exec_state_t exec_state;
    DWORD proc_ret;
    HANDLE thread;

    // Get the command line to execute.
    arg_count = lua_gettop(state);
    if (arg_count == 0 || !lua_isstring(state, 1))
    {
        return 0;
    }

    cmd = lua_tostring(state, 1);

    // Get the execution timeout.
    if (arg_count > 1 && lua_isnumber(state, 2))
    {
        exec_state.timeout = (int32)lua_tointeger(state, 2);
    }
    else
    {
        exec_state.timeout = 1000;
    }

    // Create a job object to manage the processes we'll spawn.
    exec_state.job = create_job();
    if (exec_state.job == nullptr)
    {
        return 0;
    }

    // Create a pipe to capture stdout.  Stdin and stderr are NUL, so that the
    // process won't hang if it tries to read stdin or write stderr.
    ok = create_pipe(WriteHandleInheritable, &pipe_stdout);
    std_err = open_nul(GENERIC_WRITE);
    std_in = open_nul(GENERIC_READ);
    if (!ok || !std_err || !std_in)
    {
        destroy_pipe(&pipe_stdout);
        close_handle(std_err);
        close_handle(std_in);
        CloseHandle(exec_state.job);
        return 0;
    }

    // Launch the process.
    si.hStdError = std_err;
    si.hStdOutput = pipe_stdout.write;
    si.hStdInput = std_in;
    si.dwFlags = STARTF_USESTDHANDLES;

    wstr<> wcmd;
    to_utf16(wcmd, cmd);
    ok = CreateProcessW(nullptr, wcmd.data(), nullptr, nullptr, TRUE, process_flags, NULL,
        nullptr, &si, &exec_state.pi
    );
    if (ok == FALSE)
    {
        // Did it fail because the executable wasn't found? Maybe it's a batch
        // file? Best try running through the command processor.
        wchar_t cmd_exe[MAX_PATH + 1];
        if (GetLastError() == ERROR_FILE_NOT_FOUND &&
            get_cmd_exe(cmd_exe, _countof(cmd_exe)))
        {
            wstr<> buffer;
            buffer << L"\"" << cmd_exe << L"\" /c ";
            to_utf16(buffer, cmd);
            ok = CreateProcessW(cmd_exe, buffer.data(), nullptr, nullptr, TRUE,
                process_flags, nullptr, nullptr, &si, &exec_state.pi);
        }

        if (ok == FALSE)
        {
            destroy_pipe(&pipe_stdout);
            close_handle(std_err);
            close_handle(std_in);
            CloseHandle(exec_state.job);
            return 0;
        }
    }

    // The process was created suspended, so that it's in the job before it
    // can start any child processes, and so that it can be terminated before
    // it runs if assigning it to the job or creating the timeout thread fails.
    thread = nullptr;
    if (AssignProcessToJobObject(exec_state.job, exec_state.pi.hProcess))
    {
        thread = CreateThread(nullptr, 0, (LPTHREAD_START_ROUTINE)thread_proc,
            &exec_state, 0, nullptr
        );
    }
    if (thread == nullptr)
    {
        TerminateProcess(exec_state.pi.hProcess, DWORD(-1));
        CloseHandle(exec_state.pi.hThread);
        CloseHandle(exec_state.pi.hProcess);
        destroy_pipe(&pipe_stdout);
        close_handle(std_err);
        close_handle(std_in);
        CloseHandle(exec_state.job);
        return 0;
    }
    ResumeThread(exec_state.pi.hThread);
    CloseHandle(exec_state.pi.hThread);
    exec_state.pi.hThread = nullptr;

    // Release our references to the child-side pipes. We don't use them, and
    // it means ReadFile() will leave the loop below once the child closes
    // the stdout pipe.
    CloseHandle(pipe_stdout.write);
    close_handle(std_err);
    close_handle(std_in);

    pipe_stdout.write = nullptr;

    // Create a lua table.
    lua_newtable(state);

    // Read process' stdout, adding completed lines to Lua.
    bool failed = false;
    {
        static const uint32 RESERVE = 4 * 1024 * 1024;

        void* buffer;
        char* write;
        int32 remaining;
        int32 page_size;
        SYSTEM_INFO sys_info;
        static const uint32 DISCARD_SIZE = 4096;
        char* discard;

        GetSystemInfo(&sys_info);
        page_size = sys_info.dwAllocationGranularity;
        buffer = VirtualAlloc(nullptr, RESERVE, MEM_RESERVE, PAGE_READWRITE);
        discard = (char*)malloc(DISCARD_SIZE);
        failed = (buffer == nullptr || discard == nullptr);

        write = (char*)buffer;
        remaining = 0;

        // Collect all the process's output.
        while (!failed)
        {
            DWORD bytes_read;
            BOOL ok;

            // Commit the next page if we're out of buffer space.  Once the
            // reserved space is full, keep reading but discard the output, so
            // that the process isn't blocked writing to a full pipe.
            if (remaining <= 1)
            {
                if (write + page_size > (char*)buffer + RESERVE)
                {
                    ok = ReadFile(pipe_stdout.read, discard, DISCARD_SIZE, &bytes_read, nullptr);
                    if (ok != TRUE)
                    {
                        break;
                    }
                    continue;
                }

                remaining = page_size;
                if (!VirtualAlloc(write, page_size, MEM_COMMIT, PAGE_READWRITE))
                {
                    failed = true;
                    break;
                }
            }

            // Read from the pipe ("- 1" to keep a null terminator around)
            ok = ReadFile(pipe_stdout.read, write, remaining - 1, &bytes_read, nullptr);
            if (ok != TRUE)
            {
                break;
            }

            remaining -= bytes_read;
            write += bytes_read;
        }

        // Extract lines from the process's output.
        if (!failed)
        {
            int32 line_count = 0;
            char* line = (char*)buffer;
            char* next = nullptr;

            do
            {
                next = next_line(line);

                lua_pushinteger(state, ++line_count);
                lua_pushstring(state, line);
                lua_rawset(state, -3);

                line = next;
            }
            while (next);
        }

        free(discard);
        VirtualFree(buffer, 0, MEM_RELEASE);
    }

    // If the output can't be collected, then end the job instead of waiting
    // for the timeout.
    if (failed)
    {
        TerminateJobObject(exec_state.job, DWORD(-1));
    }

    // Reaching the end of stdout doesn't mean the process has ended.  Wait
    // for thread_proc to end the job, and then wait for the process, since
    // terminating a process is asynchronous.
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    WaitForSingleObject(exec_state.pi.hProcess, INFINITE);

    proc_ret = -1;
    GetExitCodeProcess(exec_state.pi.hProcess, &proc_ret);
    lua_pushinteger(state, proc_ret);

    CloseHandle(exec_state.pi.hProcess);
    CloseHandle(exec_state.job);

    destroy_pipe(&pipe_stdout);

    return failed ? 0 : 2;
}
