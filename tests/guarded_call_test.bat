@echo off
setlocal
cd /d "%~dp0\.."
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%V in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find VC\Auxiliary\Build\vcvarsall.bat`) do set "VCVARSALL=%%V"
if not defined VCVARSALL exit /b 1
call "%VCVARSALL%" x64 >nul 2>nul || exit /b 1
if not exist build mkdir build
cl.exe /nologo /W3 /Isrc tests\guarded_call_test.c src\diag\guarded_call.c /Fe"build\guarded_call_test.exe" /Fo"build\\" || exit /b 1
build\guarded_call_test.exe || exit /b 1
