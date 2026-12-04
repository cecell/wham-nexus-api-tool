@echo off
rem Configure, build and test with MSVC 14.44 + Ninja + vcpkg. Run from any shell:
rem   cmd /c build.cmd [Debug|Release]   (from the repo folder)
setlocal
set CFG=%~1
if "%CFG%"=="" set CFG=Release
rem vcvars replaces VCPKG_ROOT with Visual Studio's own copy, so keep the real one.
set VCPKG=%VCPKG_ROOT%
if "%VCPKG%"=="" set VCPKG=C:\vcpkg
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" -vcvars_ver=14.44 >nul
if errorlevel 1 exit /b 1
cd /d "%~dp0"
cmake -G Ninja -B build -DCMAKE_BUILD_TYPE=%CFG% "-DCMAKE_TOOLCHAIN_FILE=%VCPKG%\scripts\buildsystems\vcpkg.cmake" || exit /b 1
cmake --build build || exit /b 1
ctest --test-dir build --output-on-failure || exit /b 1
rem Local after-build step (not in git): build.local.cmd, if present, runs only after the tests pass,
rem e.g. to copy build\nexus-api-tool.exe somewhere on PATH.
if exist "%~dp0build.local.cmd" call "%~dp0build.local.cmd" || exit /b 1
