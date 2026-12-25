@echo off
rem Builds the client patch from your own game files. Put this folder into your World of Warcraft folder.
where py >nul 2>nul && (set "PY=py -3") || (set "PY=python")
%PY% -I "%~dp0builder\build_item_patch.py" %*
if errorlevel 9009 echo Python 3 is needed: get it from python.org or the Microsoft Store, or use amdwow-patch.exe.
pause
