@echo off
setlocal DisableDelayedExpansion
title DetroitVR - Synced
set "check="
set "store="
if not "%~2"=="" exit /b 2
if /i "%~1"=="--epic" set "store=-Store Epic"
if /i "%~1"=="--check" set "check=-CheckOnly"
if /i "%~1"=="--check-epic" set "check=-Store Epic -CheckOnly -InventoryOnly"
if not "%~1"=="" if not defined check if not defined store exit /b 2
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoLogo -NoProfile -File "%~dp0Launch.ps1" -Mode OpenXR -Stereo Synced %store% %check%
set "result=%errorlevel%"
if not "%result%"=="0" if not defined check pause
exit /b %result%
