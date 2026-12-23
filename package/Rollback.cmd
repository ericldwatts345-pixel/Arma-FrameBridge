@echo off
setlocal
"%~dp0WorldManager.exe" rollback
set "status=%errorlevel%"
echo.
pause
exit /b %status%
