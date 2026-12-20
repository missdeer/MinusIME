@echo off
setlocal DisableDelayedExpansion
pushd "%~dp0" || exit /b 1
call .\deploy.bat uninstall
set "result=%errorlevel%"
popd
if not "%result%"=="0" pause
exit /b %result%
