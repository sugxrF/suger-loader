@echo off
setlocal
cd /d "%~dp0"
title suger loader - build

set "VCVARS=C:\Program Files\Microsoft Visual Studio\18\Insiders\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" (
    for /f "delims=" %%i in ('dir /b /s "C:\Program Files\Microsoft Visual Studio\vcvars64.bat" 2^>nul') do set "VCVARS=%%i"
)
if not exist "%VCVARS%" (
    echo ERROR: vcvars64.bat not found
    exit /b 1
)

echo [1/2] toolchain
call "%VCVARS%" >nul 2>&1
where cl >nul 2>&1 || (echo ERROR: cl missing & exit /b 1)

echo [2/2] compile
if not exist bin mkdir bin
cl /nologo /O2 /MT /std:c++20 /EHsc /utf-8 /W4 /DNDEBUG /DUNICODE /D_UNICODE ^
   /Fobin\ /Fdbin\ ^
   src\main.cpp src\gui.cpp src\inject.cpp src\mapper.cpp src\remote.cpp src\resolve.cpp ^
   /link /SUBSYSTEM:WINDOWS /OUT:bin\suger-loader.exe ^
   /DYNAMICBASE /NXCOMPAT /HIGHENTROPYVA /OPT:REF /OPT:ICF ^
   dwmapi.lib comdlg32.lib shell32.lib gdi32.lib user32.lib
if errorlevel 1 exit /b 1

echo.
echo built : bin\suger-loader.exe
for %%f in (bin\suger-loader.exe) do echo size  : %%~zf bytes
exit /b 0
