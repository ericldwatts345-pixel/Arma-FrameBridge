@echo off
setlocal
"%~dp0WorldManager.exe" verify
set "status=%errorlevel%"
echo.
pause
exit /b %status%
