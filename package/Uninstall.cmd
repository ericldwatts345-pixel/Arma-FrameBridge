@echo off
setlocal
"%~dp0WorldManager.exe" uninstall
set "status=%errorlevel%"
echo.
pause
exit /b %status%
