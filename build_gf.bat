@echo off
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d C:\VSCode\Glyphfall\build
"C:\Program Files\CMake\bin\cmake.exe" --build . 2>&1
