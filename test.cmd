@echo off
setlocal
set __DBG=
set __ME=%~dp0
set __CPU=x64
set __FLAVOR=debug
set __FLAGS=
set __TEST=

:arg
if "%~1" == "?" goto :usage
if "%~1" == "/?" goto :usage
if "%~1" == "-?" goto :usage
if "%~1" == "/h" goto :usage
if "%~1" == "-h" goto :usage
if "%~1" == "/help" goto :usage
if "%~1" == "--help" goto :usage
if "%~1" == "/x64" set __CPU=x64& goto :nextarg
if "%~1" == "--x64" set __CPU=x64& goto :nextarg
if "%~1" == "/x86" set __CPU=x86& goto :nextarg
if "%~1" == "--x86" set __CPU=x86& goto :nextarg
if "%~1" == "/dbg" set __DBG=call devenv /debugexe& goto:nextarg
if "%~1" == "--dbg" set __DBG=call devenv /debugexe& goto:nextarg
if "%~1" == "/rel" set __FLAVOR=release& goto:nextarg
if "%~1" == "--rel" set __FLAVOR=release& goto:nextarg
if "%~1" == "/release" set __FLAVOR=release& goto:nextarg
if "%~1" == "--release" set __FLAVOR=release& goto:nextarg
if "%~1" == "/ship" set __FLAVOR=release& goto:nextarg
if "%~1" == "--ship" set __FLAVOR=release& goto:nextarg
if "%~1" == "/tib" goto :use_tib_test
if "%~1" == "--tib" goto :use_tib_test
if "%~1" == "--list" set __FLAGS= --list& goto:nextarg

if "%~2" == "/rel" goto:oopsflag
if "%~2" == "--rel" goto:oopsflag
if "%~2" == "/release" goto:oopsflag
if "%~2" == "--release" goto:oopsflag
if "%~2" == "/ship" goto:oopsflag
if "%~2" == "--ship" goto:oopsflag

if not "%__TEST%" == "" goto have_test
if exist "%__ME%.build\vs2019\bin\%__FLAVOR%\clink_test_%__CPU%.exe" set __TEST=%__ME%.build\vs2019\bin\%__FLAVOR%\clink_test_%__CPU%.exe
if exist "%__ME%.build\vs2022\bin\%__FLAVOR%\clink_test_%__CPU%.exe" set __TEST=%__ME%.build\vs2022\bin\%__FLAVOR%\clink_test_%__CPU%.exe
if exist "%__ME%.build\vs2026\bin\%__FLAVOR%\clink_test_%__CPU%.exe" set __TEST=%__ME%.build\vs2026\bin\%__FLAVOR%\clink_test_%__CPU%.exe
if "%__TEST%" == "" goto no_exe

:have_test
if "%__FLAGS%" == "" echo %__DBG% %__TEST%%__FLAGS% %1 %2 %3
%__DBG% %__TEST%%__FLAGS% %1 %2 %3
goto :eof

:use_tib_test
if exist "%__ME%.build\vs2019\bin\%__FLAVOR%\tib_test_%__CPU%.exe" set __TEST=%__ME%.build\vs2019\bin\%__FLAVOR%\tib_test_%__CPU%.exe
if exist "%__ME%.build\vs2022\bin\%__FLAVOR%\tib_test_%__CPU%.exe" set __TEST=%__ME%.build\vs2022\bin\%__FLAVOR%\tib_test_%__CPU%.exe
if exist "%__ME%.build\vs2026\bin\%__FLAVOR%\tib_test_%__CPU%.exe" set __TEST=%__ME%.build\vs2026\bin\%__FLAVOR%\tib_test_%__CPU%.exe
if "%__TEST%" == "" goto no_tib
goto :nextarg

:nextarg
shift
goto :arg

:no_exe
echo Unable to find clink_test_%__CPU%.exe.
goto :eof

:no_tib
echo Unable to find tib_test_%__CPU%.exe.
goto :eof

:oopsflag
echo Options in wrong order; %2 belongs before %1.
goto :eof

:usage
echo Usage:  test [options1] [options2] [test name prefix]
echo.
echo   Run Clink tests (or tib tests).
echo.
echo Script options:
echo.  /?        Show usage info.
echo   /dbg      Run test app under the debugger.
echo   /x64      Run x64 test app (the default).
echo   /x86      Run x86 test app.
echo   /rel      Run release version (runs debug version by default).
echo   /tib      Run tib test app, instead of clink test app.
echo.
echo Test options:
echo   -d        Load Lua debugger.
echo   -k        Capture allocation stacks (only in debug version).
echo   -o        Use stdout for native assertions instead of GUI.
echo   -t        Show execution time.
echo   --list    List tests.
echo.
echo Script options must precede test options.
echo.
echo If [test name prefix] is included, then it only runs tests whose name begins
echo with the specified prefix.
goto :eof
