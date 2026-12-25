@echo off
rem The website on Windows (needs Python 3.10 or newer). First run: installs what it needs and makes its database user.
cd /d "%~dp0"
if not exist .venv\Scripts\waitress-serve.exe (
  py -3 -m venv .venv || goto failed
  .venv\Scripts\python -m pip install -r requirements.txt || goto failed
)
if not exist data\db_password (
  .venv\Scripts\python db_setup.py || goto failed
)
if "%AMDWEB_LISTEN%"=="" set AMDWEB_LISTEN=127.0.0.1:8088
echo Website on http://%AMDWEB_LISTEN%
set PROXY=
if not "%AMDWEB_TRUSTED_PROXY%"=="" set PROXY=--trusted-proxy=%AMDWEB_TRUSTED_PROXY% --trusted-proxy-headers=x-forwarded-for
.venv\Scripts\waitress-serve --listen=%AMDWEB_LISTEN% --threads=4 %PROXY% app:app
goto :eof
:failed
echo The website did not start, see the message above.
pause
