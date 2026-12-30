@echo off
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 exit /b %errorlevel%
set "PATH=C:\src\glyphfall\tools;C:\VulkanSDK\1.4.304.0\Bin;%PATH%"
"C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" -S C:\src\glyphfall -B C:\src\glyphfall\build -G Ninja -DCMAKE_MAKE_PROGRAM=C:\src\glyphfall\tools\ninja.exe -DCMAKE_BUILD_TYPE=Release
if errorlevel 1 exit /b %errorlevel%
ninja -C C:\src\glyphfall\build
