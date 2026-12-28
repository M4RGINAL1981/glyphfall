@echo off
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
cd /d C:\VSCode\Glyphfall
set "PATH=C:\VSCode\Glyphfall\tools;C:\Program Files\CMake\bin;%PATH%"
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
