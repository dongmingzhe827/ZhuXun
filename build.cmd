@echo off
setlocal
pushd "%~dp0"
if not "%~1"=="" set "VSROOT=%~1"
if not defined VSCMD_VER if not defined VSROOT (
    for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%i"
)
if not defined VSCMD_VER if not exist "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat" (
    echo Open an x64 Visual Studio developer prompt or run build.cmd "path to Visual Studio edition".
    exit /b 1
)
if not defined VSCMD_VER call "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 exit /b 1
if defined VSROOT set "PATH=%VSROOT%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;%VSROOT%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%"
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
if errorlevel 1 exit /b 1
cmake --build build --parallel 5
if errorlevel 1 exit /b 1
ctest --test-dir build --output-on-failure
if errorlevel 1 exit /b 1
popd
