@echo off
rem Configure Glyphfall (MSVC x64, Ninja, C++20)
call "%~dp0vsenv.bat" >nul 2>&1
if not defined VCINSTALLDIR (echo [ERROR] vcvars failed & exit /b 1)
set "CMAKE=C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
"%CMAKE%" -S "%~dp0.." -B "%~dp0..\build" -G Ninja -DCMAKE_MAKE_PROGRAM=%~dp0ninja.exe -DCMAKE_BUILD_TYPE=%~1
