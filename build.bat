@echo off
setlocal EnableExtensions
cd /d "%~dp0"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (echo Install Visual Studio with "Desktop development with C++". & goto failed)

set "VCVARSALL="
for /f "usebackq delims=" %%V in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find VC\Auxiliary\Build\vcvarsall.bat`) do if not defined VCVARSALL set "VCVARSALL=%%V"
if not defined VCVARSALL (echo Visual Studio C++ tools not found. & goto failed)

call "%VCVARSALL%" x64 >nul 2>nul
if errorlevel 1 (echo Failed to set up x64 build environment. & goto failed)

if not exist "build\ml" mkdir "build\ml"
if not exist "build\mh" mkdir "build\mh"

set CFLAGS=/nologo /O2 /std:c++20 /EHsc /W3 /I"src" /I"lib\miniz" /I"lib\minhook\include" /D "WIN32" /D "NDEBUG" /D "_WINDOWS" /D "_USRDLL"
set MHFLAGS=/nologo /O2 /W3 /I"lib\minhook\include" /I"lib\minhook\src" /D "WIN32" /D "NDEBUG"

echo Compiling modloader sources...
cl.exe %CFLAGS% /c /Fo"build\ml\\" ^
    src\dllmain.cpp ^
    src\crc\bootstrap.cpp ^
    src\crc\memory.cpp ^
    src\crc\repatch.cpp ^
    src\crc\structural_finder.cpp ^
    src\crc\table.cpp ^
    src\hook\hook.cpp ^
    src\hook\protected.cpp ^
    src\hook\vmp.cpp ^
    src\log\logger.cpp ^
    src\mod\mod_files.cpp ^
    src\mod\mod_download.cpp ^
    lib\miniz\miniz.c ^
    lib\miniz\miniz_zip.c ^
    lib\miniz\miniz_tinfl.c ^
    lib\miniz\miniz_tdef.c ^
    src\mod\progress_window.cpp ^
    src\mod\mods_window.cpp ^
    src\mod\file_trace.cpp ^
    src\diag\guarded_call.c ^
    src\diag\crash_trace.cpp
if errorlevel 1 goto failed

echo Compiling MinHook...
cl.exe %MHFLAGS% /c /Fo"build\mh\\" ^
    lib\minhook\src\buffer.c ^
    lib\minhook\src\hook.c ^
    lib\minhook\src\trampoline.c ^
    lib\minhook\src\hde\hde64.c
if errorlevel 1 goto failed

echo Linking version.dll...
link.exe /nologo /DLL /DEF:"modloader.def" /OUT:"build\version.dll" ^
    build\ml\*.obj build\mh\*.obj ^
    kernel32.lib user32.lib advapi32.lib winhttp.lib bcrypt.lib gdi32.lib dwmapi.lib shell32.lib
if errorlevel 1 goto failed

echo.
echo Build succeeded: build\version.dll
echo Copy it to your XDefiant game folder next to XDefiant.exe.
exit /b 0

:failed
echo.
echo Build failed.
exit /b 1
