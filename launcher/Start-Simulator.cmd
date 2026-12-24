@echo off
setlocal DisableDelayedExpansion
title DetroitVR - Simulator
set "check="
if /i "%~1"=="--check" set "check=-CheckOnly"
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoLogo -NoProfile -File "%~dp0Launch.ps1" -Mode Simulator -Stereo Ask %check%
set "result=%errorlevel%"
if not "%result%"=="0" if not defined check pause
exit /b %result%
