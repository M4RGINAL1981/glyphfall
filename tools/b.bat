@echo off
call "%~dp0vsenv.bat" >nul 2>&1
if not defined VCINSTALLDIR (echo [ERROR] vcvars failed & exit /b 1)
"C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" --build build %*
