@echo off
setlocal
cd /d "%~dp0"

set "VCVARS=C:\Program Files\Microsoft Visual Studio\18\Insiders\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" (
    for /f "delims=" %%i in ('dir /b /s "C:\Program Files\Microsoft Visual Studio\vcvars64.bat" 2^>nul') do set "VCVARS=%%i"
)
call "%VCVARS%" >nul 2>&1

if not exist build mkdir build

echo [1/2] marker payload
cl /nologo /O2 /MT /std:c++20 /EHsc /utf-8 /W3 /LD payload.cpp ^
   /Febuild\payload.dll /Fobuild\payload.obj /link /DLL /EXPORT:DllMain kernel32.lib
if errorlevel 1 exit /b 1

echo [2/2] windowed host
cl /nologo /O2 /MT /std:c++20 /EHsc /utf-8 /W3 host.cpp ^
   /Febuild\host.exe /Fobuild\host.obj /link /SUBSYSTEM:WINDOWS user32.lib gdi32.lib
if errorlevel 1 exit /b 1

echo built: test\build\payload.dll + test\build\host.exe
