@echo off
setlocal
"%~dp0WorldManager.exe" install
set "status=%errorlevel%"
echo.
pause
exit /b %status%
