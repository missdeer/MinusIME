@echo off
setlocal EnableExtensions DisableDelayedExpansion

set "action=%~1"
if not defined action set "action=install"
if not "%~2"=="" goto usage
if /i "%action%"=="install" goto requireAdmin
if /i "%action%"=="uninstall" goto requireAdmin
if /i "%action%"=="check" goto prepare

:usage
echo Usage: deploy.bat [install^|uninstall^|check]
exit /b 2

:requireAdmin
set "MINUSIME_DEPLOY_DIR=%~dp0"
set "MINUSIME_DEPLOY_ACTION=%action%"
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoLogo -NoProfile -NonInteractive -Command ^
    "$identity = [Security.Principal.WindowsIdentity]::GetCurrent();" ^
    "$principal = [Security.Principal.WindowsPrincipal]::new($identity);" ^
    "if ($principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { exit 10 }" ^
    "try {" ^
    "    $arguments = '/d /v:off /c .\deploy.bat ' + $env:MINUSIME_DEPLOY_ACTION;" ^
    "    $process = Start-Process -FilePath (Join-Path $env:SystemRoot 'System32\cmd.exe') -ArgumentList $arguments -WorkingDirectory $env:MINUSIME_DEPLOY_DIR -Verb RunAs -Wait -PassThru -ErrorAction Stop;" ^
    "    exit $process.ExitCode" ^
    "} catch { Write-Error $_; exit 1 }"
set "result=%errorlevel%"
if "%result%"=="10" goto prepare
exit /b %result%

:prepare
set "output=%~dp0out"
set "wowReg="
set "native=%PROCESSOR_ARCHITECTURE%"
if defined PROCESSOR_ARCHITEW6432 set "native=%PROCESSOR_ARCHITEW6432%"
set "nativeReg=%SystemRoot%\System32\regsvr32.exe"
if exist "%SystemRoot%\Sysnative\regsvr32.exe" set "nativeReg=%SystemRoot%\Sysnative\regsvr32.exe"

if /i "%native%"=="x86" (
    set "arch=x86"
    goto preflight
)
if /i "%native%"=="AMD64" (
    set "arch=x64"
    if exist "%output%\x86\MinusIME.dll" set "wowReg=%SystemRoot%\SysWOW64\regsvr32.exe"
    goto preflight
)
echo Unsupported Windows architecture: %native%
exit /b 1

:preflight
call :check "%arch%" "%nativeReg%"
if errorlevel 1 exit /b 1
if defined wowReg (
    call :check x86 "%wowReg%"
    if errorlevel 1 exit /b 1
)
if /i "%action%"=="check" exit /b 0

set "flag="
if /i "%action%"=="uninstall" set "flag=/u"
set "failed="
if defined wowReg (
    call :run x86 "%wowReg%"
    if errorlevel 1 set "failed=1"
)
if defined failed if /i "%action%"=="install" exit /b 1
call :run "%arch%" "%nativeReg%"
if errorlevel 1 set "failed=1"
if defined failed exit /b 1
if /i "%action%"=="install" echo Reopen the test application and press Win+Space to select the input method.
exit /b 0

:check
if not exist "%~2" (
    echo Missing "%~2"
    exit /b 1
)
if not exist "%output%\%~1\MinusIME.dll" (
    echo Missing "%output%\%~1\MinusIME.dll"
    exit /b 1
)
if /i not "%action%"=="uninstall" (
    if not exist "%output%\%~1\LICENSE" (
        echo Missing "%output%\%~1\LICENSE"
        exit /b 1
    )
    for %%F in (
        association.txt association.bin association-NOTICE.txt pinyin-aux.txt
        pinyin.v1.dict qq_pinyin.v1.dict sogou_pinyin.v1.dict baidu_pinyin.v1.dict
        wanxiang_pinyin.v1.dict wanxiang-NOTICE.txt wanxiang-LICENSE
        rime_ice_pinyin.v1.dict rime_ice_pinyin.txt rime_ice-NOTICE.txt
        wubi.v1.dict qq_wubi86.v1.dict sogou_wubi86.v1.dict baidu_wubi.v1.dict
    ) do (
        if not exist "%output%\%~1\data\%%F" (
            echo Missing "%output%\%~1\data\%%F"
            exit /b 1
        )
    )
)
echo Found %~1 package at "%output%\%~1".
exit /b 0

:run
"%~2" /s %flag% "%output%\%~1\MinusIME.dll"
set "result=%errorlevel%"
if not "%result%"=="0" (
    echo %action% failed for %~1 with regsvr32 exit code %result%.
    echo Run deploy.bat from an Administrator terminal.
    exit /b 1
)
echo %action% succeeded for %~1.
exit /b 0
