@echo off
cd /d "%~dp0"
rem a module path inherited from PowerShell 7 makes Windows PowerShell lose its own commands
set "PSModulePath="
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0amdwow.ps1" %*
pause
