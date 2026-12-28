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
rem The elevated shell can start in System32. Keep the script path quoted after cmd /s strips the outer quotes.
set "MINUSIME_DEPLOY_COMMAND=/d /v:off /s /c ""%~f0" %action%""
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoLogo -NoProfile -NonInteractive -Command ^
    "$identity = [Security.Principal.WindowsIdentity]::GetCurrent();" ^
    "$principal = [Security.Principal.WindowsPrincipal]::new($identity);" ^
    "if ($principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { exit 10 }" ^
    "try {" ^
    "    $process = Start-Process -FilePath (Join-Path $env:SystemRoot 'System32\cmd.exe') -ArgumentList $env:MINUSIME_DEPLOY_COMMAND -Verb RunAs -Wait -PassThru -ErrorAction Stop;" ^
    "    exit $process.ExitCode" ^
    "} catch { [Console]::Error.WriteLine($_.Exception.Message); exit 1 }"
set "result=%errorlevel%"
if "%result%"=="10" goto prepare
if not "%result%"=="0" echo Administrator %action% failed or was cancelled. Exit code: %result%.
exit /b %result%

:mixed
echo Extract each ZIP into a separate directory.
exit /b 1

:prepare
set "product="
for %%P in (PinyinMinus WubiMinus MinusIME) do if exist "%~dp0bin\%%P-x86.dll" (
    if defined product goto mixed
    set "product=%%P"
)
if not defined product if exist "%~dp0bin\" (
    echo Missing 32-bit portable DLL. Extract the complete ZIP.
    exit /b 1
)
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
    if defined product set "wowReg=%SystemRoot%\SysWOW64\regsvr32.exe"
    if exist "%~dp0out\x86\MinusIME.dll" set "wowReg=%SystemRoot%\SysWOW64\regsvr32.exe"
    goto preflight
)
echo Unsupported Windows architecture: %native%
exit /b 1

:preflight
set "pinyin=pinyin-aux.txt pinyin.v1.dict qq_pinyin.v1.dict sogou_pinyin.v1.dict baidu_pinyin.v1.dict"
set "pinyin=%pinyin% wanxiang_pinyin.v1.dict"
set "pinyin=%pinyin% rime_ice_pinyin.v1.dict rime_ice_pinyin.txt rime_ice-NOTICE.txt"
set "wubi=wubi.v1.dict qq_wubi86.v1.dict sogou_wubi86.v1.dict baidu_wubi.v1.dict"
set "wubi=%wubi% jidian_wubi86.v1.dict jidian-LICENSE"
set "wubi=%wubi% wubi98.v1.dict qq_wubi98.v1.dict sogou_wubi98.v1.dict baidu_wubi98.v1.dict jidian_wubi98.v1.dict"
set "wubi=%wubi% wubixsj.v1.dict qq_wubixsj.v1.dict sogou_wubixsj.v1.dict baidu_wubixsj.v1.dict jidian_wubixsj.v1.dict"
set "wubi=%wubi% wubi98-codes.txt wubixsj-codes.txt wubi-codes-NOTICE.txt wubi98-LICENSE"
set "wubi=%wubi% wanxiang_wubi86.v1.dict wanxiang_wubi98.v1.dict wanxiang_wubixsj.v1.dict"
if "%product%"=="PinyinMinus" set "wubi="
if "%product%"=="WubiMinus" set "pinyin="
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
if /i "%action%"=="install" echo Reopen your application and press Win+Space to select the input method.
exit /b 0

:locate
if defined product (
    set "package=%~dp0bin"
    set "dll=%product%-%~1.dll"
) else (
    set "package=%~dp0out\%~1"
    set "dll=MinusIME.dll"
)
exit /b 0

:check
call :locate %~1
if not exist "%~2" (
    echo Missing "%~2"
    exit /b 1
)
if not exist "%package%\%dll%" (
    echo Missing "%package%\%dll%"
    exit /b 1
)
if /i not "%action%"=="uninstall" (
    if not exist "%package%\MinusOnline-%~1.exe" (
        echo Missing "%package%\MinusOnline-%~1.exe"
        exit /b 1
    )
    if not exist "%package%\LICENSE" (
        echo Missing "%package%\LICENSE"
        exit /b 1
    )
    for %%F in (association.txt association.bin association-NOTICE.txt wanxiang-NOTICE.txt wanxiang-LICENSE %pinyin% %wubi%) do (
        if not exist "%package%\data\%%F" (
            echo Missing "%package%\data\%%F"
            exit /b 1
        )
    )
)
echo Found "%package%\%dll%".
exit /b 0

:run
call :locate %~1
"%~2" /s %flag% "%package%\%dll%"
set "result=%errorlevel%"
if not "%result%"=="0" (
    echo %action% failed for %~1 with regsvr32 exit code %result%.
    echo Run deploy.bat from an Administrator terminal.
    exit /b 1
)
echo %action% succeeded for %~1.
exit /b 0
