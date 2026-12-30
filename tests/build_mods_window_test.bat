@echo off
setlocal
cd /d "%~dp0"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%V in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find VC\Auxiliary\Build\vcvarsall.bat`) do set "VCVARSALL=%%V"
call "%VCVARSALL%" x64 >nul 2>nul
if not exist obj mkdir obj
cl.exe /nologo /O2 /std:c++20 /EHsc /W3 /D UNICODE /I"..\src" /c /Fo"obj\\" mods_window_test.cpp ..\src\mod\mods_window.cpp || exit /b 1
link.exe /nologo /SUBSYSTEM:CONSOLE /OUT:mods_window_test.exe obj\mods_window_test.obj obj\mods_window.obj kernel32.lib user32.lib gdi32.lib gdiplus.lib winhttp.lib dwmapi.lib shell32.lib || exit /b 1
echo built mods_window_test.exe
