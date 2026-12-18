@echo off
rem Builds fast3dthumbs.dll, refresh.exe and bench.exe (x64) from src\ into this folder.
rem Needs Visual Studio 2019+ or Build Tools with the "Desktop development with C++" workload.
setlocal
cd /d "%~dp0"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VSDIR="
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (echo Visual Studio C++ build tools not found. & exit /b 1)
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if not exist obj mkdir obj
set CFLAGS=/nologo /O2 /EHsc /std:c++17 /MT /W3 /Foobj\
cl %CFLAGS% /Oi /GL /LD src\fast3dthumbs.cpp /Fe:fast3dthumbs.dll ^
   /link /DEF:src\fast3dthumbs.def /LTCG /IMPLIB:obj\fast3dthumbs.lib ole32.lib oleaut32.lib shlwapi.lib windowscodecs.lib gdi32.lib advapi32.lib || exit /b 1
cl %CFLAGS% src\refresh.cpp /Fe:refresh.exe /link ole32.lib shlwapi.lib shell32.lib || exit /b 1
cl %CFLAGS% src\bench.cpp /Fe:bench.exe /link ole32.lib shlwapi.lib windowscodecs.lib gdi32.lib || exit /b 1
echo BUILD OK
