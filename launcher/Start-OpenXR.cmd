@echo off
setlocal DisableDelayedExpansion
title DetroitVR - OpenXR
set "check="
if /i "%~1"=="--check" set "check=-CheckOnly"
if /i "%~1"=="--probe" set "check=-ProbeOnly"
if not "%~1"=="" if not defined check exit /b 2
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoLogo -NoProfile -File "%~dp0Launch.ps1" -Mode OpenXR -Stereo Ask %check%
set "result=%errorlevel%"
if not "%result%"=="0" if not defined check pause
exit /b %result%
