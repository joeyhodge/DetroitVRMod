@echo off
setlocal DisableDelayedExpansion
title DetroitVR - SteamVR
if not "%~2"=="" exit /b 2
set "check="
set "store="
set "mode=Ask"
if /i "%~1"=="--epic" set "store=-Store Epic"
if /i "%~1"=="--check" set "check=-CheckOnly"
if /i "%~1"=="--check-epic" set "check=-Store Epic -CheckOnly -InventoryOnly"
if /i "%~1"=="--probe" set "check=-ProbeOnly"
for %%M in (Native Synced AFR Mono) do if /i "%~1"=="%%M" set "mode=%%M"
if not "%~1"=="" if not defined check if not defined store if "%mode%"=="Ask" exit /b 2
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoLogo -NoProfile -File "%~dp0Launch.ps1" -Mode SteamVR -Stereo %mode% %store% %check%
set "result=%errorlevel%"
if not "%result%"=="0" if not defined check pause
exit /b %result%
