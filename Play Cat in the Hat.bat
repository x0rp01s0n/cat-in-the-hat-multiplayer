@echo off
setlocal
cd /d "%~dp0"
where py >nul 2>nul
if %ERRORLEVEL%==0 (
    py -3 "%~dp0cith_launcher.py" %*
) else (
    python "%~dp0cith_launcher.py" %*
)
if %ERRORLEVEL% neq 0 pause
