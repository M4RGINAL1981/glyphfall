@echo off
rem Usage: tools\vsenv.bat <command...> - runs command inside MSVC x64 dev environment
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if "%*"=="" (cmd /k) else (call %*)
