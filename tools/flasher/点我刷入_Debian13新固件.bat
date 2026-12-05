@echo off
setlocal
set "PS=%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe"
if exist "%SystemRoot%\Sysnative\WindowsPowerShell\v1.0\powershell.exe" set "PS=%SystemRoot%\Sysnative\WindowsPowerShell\v1.0\powershell.exe"
"%PS%" -NoProfile -ExecutionPolicy Bypass -File "%~dp0flash_debian13.ps1" %*
set "RC=%ERRORLEVEL%"
echo.
echo Launcher exit code: %RC%. Logs: %~dp0flash_logs
pause
exit /b %RC%
