@echo off
setlocal EnableExtensions DisableDelayedExpansion
pushd "%~dp0" || exit /b 1
set "cmake="
set "vswhere=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%vswhere%" for /f "usebackq delims=" %%C in (`"%vswhere%" -products * -latest -version [17.0^,18.0^) -requires Microsoft.VisualStudio.Component.VC.CMake.Project -find Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe`) do set "cmake=%%C"
if not defined cmake for %%C in (cmake.exe) do set "cmake=%%~$PATH:C"
if not defined cmake (
    echo Install Visual Studio 2022 Desktop development with C++ and CMake.
    goto :fail
)
if "%~1"=="" (
    "%cmake%" -S . -B build -G "Visual Studio 17 2022" -A x64
) else (
    "%cmake%" -S . -B build -G "Visual Studio 17 2022" -A x64 "-DDETROITVR_SDK_BIN=%~f1"
)
if errorlevel 1 goto :fail
"%cmake%" --build build --config Release --target DetroitVRLayer --parallel 4
if errorlevel 1 goto :fail
echo DetroitVR ready: "%CD%\build\bin\DetroitVRLauncher.exe"
echo Command-line fallback: "%CD%\build\bin\Start-OpenXR.cmd"
popd
exit /b 0

:fail
popd
exit /b 1
