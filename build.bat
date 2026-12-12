@echo off
rem Build with VS toolchain + bundled CMake + Ninja. Output: build\mouse_clicker.exe
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set CMAKE="C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
%CMAKE% -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release || exit /b 1
%CMAKE% --build build || exit /b 1
