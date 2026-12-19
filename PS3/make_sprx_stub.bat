@echo off
rem Finishes a library built as a PRX module (/p:SDLPS3Library=Shared); the
rem projects run it after linking, in the project's directory:
rem
rem   make_sprx_stub.bat <library> <IntDir> <OutDir>
rem
rem - signs <library>.prx as <library>.sprx;
rem - puts the stub library the linker wrote (-zgenstub) in OutDir twice:
rem   as <library>_prx_stub.a, for other modules that import the library,
rem   and as <library>_stub.a, for programs, with the loader
rem   (src\core\ps3\SDL_ps3sprx_loader.c) added to the object every stub
rem   refers to, and for SDL the C library's exports, which the modules use.

setlocal
set NAME=%~1
set INTDIR=%~2
set OUTDIR=%~3
set PPUBIN=%SCE_PS3_ROOT%\host-win32\ppu\bin
set HEAD=_%NAME%_0001_head.o
set STUB=%CD%\%NAME%_stub.a
set LIBENT=
if "%NAME%"=="SDL" set LIBENT="%SCE_PS3_ROOT%\target\ppu\lib\libc_libent.o"

"%SCE_PS3_ROOT%\host-win32\bin\ppu-lv2-prx-strip" "%OUTDIR%%NAME%.prx" -o "%OUTDIR%%NAME%.stripped.prx" || goto :error
"%SCE_PS3_ROOT%\host-win32\bin\make_fself" "%OUTDIR%%NAME%.stripped.prx" "%OUTDIR%%NAME%.sprx" || goto :error

copy /Y "%NAME%_stub.a" "%OUTDIR%%NAME%_prx_stub.a" >nul || goto :error
"%PPUBIN%\ppu-lv2-gcc" -c -O2 -Wall -DSDL_PS3_LOADER_LIBRARY=%NAME% -o "%INTDIR%%NAME%_loader.o" "%~dp0..\src\core\ps3\SDL_ps3sprx_loader.c" || goto :error
pushd "%INTDIR%" || goto :error
"%PPUBIN%\ppu-lv2-ar" x "%STUB%" %HEAD%
set RESULT=%ERRORLEVEL%
popd
if not "%RESULT%"=="0" goto :error
"%PPUBIN%\ppu-lv2-ld" -r -o "%INTDIR%%NAME%_head.o" "%INTDIR%%HEAD%" "%INTDIR%%NAME%_loader.o" %LIBENT% || goto :error
move /Y "%INTDIR%%NAME%_head.o" "%INTDIR%%HEAD%" >nul || goto :error
"%PPUBIN%\ppu-lv2-ar" r "%NAME%_stub.a" "%INTDIR%%HEAD%" || goto :error
move /Y "%NAME%_stub.a" "%OUTDIR%%NAME%_stub.a" >nul || goto :error
if exist "%NAME%_verlog.txt" move /Y "%NAME%_verlog.txt" "%INTDIR%%NAME%_verlog.txt" >nul
exit /b 0

:error
echo make_sprx_stub.bat: failed for %NAME%
exit /b 1
