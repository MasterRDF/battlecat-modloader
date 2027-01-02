@echo off
setlocal
cd /d "%~dp0"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%V in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find VC\Auxiliary\Build\vcvarsall.bat`) do set "VCVARSALL=%%V"
call "%VCVARSALL%" x64 >nul 2>nul
set ML=..\..
if not exist obj mkdir obj
cl.exe /nologo /O2 /std:c++20 /EHsc /W3 /D_CRT_SECURE_NO_WARNINGS /I"%ML%\src" /I"%ML%\lib\miniz" /c /Fo"obj\\" src\sync_test.cpp "%ML%\src\mod\mod_download.cpp" "%ML%\src\mod\progress_window.cpp" "%ML%\src\log\logger.cpp" "%ML%\lib\miniz\miniz.c" "%ML%\lib\miniz\miniz_zip.c" "%ML%\lib\miniz\miniz_tinfl.c" "%ML%\lib\miniz\miniz_tdef.c" || exit /b 1
link.exe /nologo /OUT:sync_test.exe obj\*.obj kernel32.lib user32.lib gdi32.lib advapi32.lib winhttp.lib bcrypt.lib || exit /b 1
echo built sync_test.exe
