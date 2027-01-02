@echo off
setlocal EnableExtensions DisableDelayedExpansion
rem Offline only. Uses native WinPE tools; PowerShell/WMI are not required.
rem Usage: stage-gptguard.cmd D:\Windows X:\repo\Platform\Drivers\elish-gptguard
if "%~2"=="" exit /b 1
for %%p in ("%~1") do set "OSROOT=%%~fp"
for %%p in ("%~2") do set "PACKAGE=%%~fp"
if /i "%OSROOT%"=="%SystemRoot%" (
    echo [ERROR] Refusing to modify the running Windows installation.
    exit /b 1
)
if not exist "%OSROOT%\System32\config\SYSTEM" exit /b 1
if not exist "%OSROOT%\System32\winload.efi" exit /b 1
for %%f in (elish-gptguard.sys elish-gptguard.inf elish-gptguard.cat) do if not exist "%PACKAGE%\%%f" (
    echo [ERROR] Missing GPT guard package file: %%f
    exit /b 1
)
set "HIVE=HKLM\ELISH_GPT_SYSTEM"
set "CLASS=Control\Class\{4d36e967-e325-11ce-bfc1-08002be10318}"
set "VERSION="
for /f "tokens=2 delims=," %%v in ('findstr /i /r /c:"^[ ]*DriverVer[ ]*=" "%PACKAGE%\elish-gptguard.inf"') do set "VERSION=%%v"
if not defined VERSION exit /b 1
set "VERSION=%VERSION: =%"
echo(%VERSION%| findstr /r /x "[0-9][0-9]*\.[0-9][0-9]*\.[0-9][0-9]*\.[0-9][0-9]*" >nul
if errorlevel 1 exit /b 1
set "IMAGE=System32\drivers\elish-gptguard-firstboot-%VERSION%.sys"
set "BACKUP=%OSROOT%\System32\config\SYSTEM.elish-gptguard-before"
set "UNDO=%TEMP%\elish-gptguard-%RANDOM%-%RANDOM%.hiv"
set "LOADED="
set "CHANGED="
set "RC=1"
if exist "%UNDO%" exit /b 1
rem A stale mount must be handled explicitly, never unloaded or reused here.
reg query "%HIVE%" >nul 2>&1
if not errorlevel 1 (
    echo [ERROR] %HIVE% is already mounted.
    exit /b 1
)
reg load "%HIVE%" "%OSROOT%\System32\config\SYSTEM"
if errorlevel 1 exit /b 1
set "LOADED=1"
rem Use Select\Default, not CurrentControlSet, in an offline SYSTEM hive.
set "DEFAULT="
for /f "tokens=2,*" %%a in ('reg query "%HIVE%\Select" /v Default 2^>nul') do if /i "%%a"=="REG_DWORD" set "DEFAULT=%%b"
if not defined DEFAULT goto failed
set /a DEFAULT_NUMBER=%DEFAULT% >nul 2>&1
if errorlevel 1 goto failed
if %DEFAULT_NUMBER% LSS 1 goto failed
if %DEFAULT_NUMBER% GTR 999 goto failed
set "DEFAULT_SET=00%DEFAULT_NUMBER%"
set "DEFAULT_SET=ControlSet%DEFAULT_SET:~-3%"
call :control_set "%DEFAULT_SET%" CHECK
if errorlevel 1 goto failed
rem Validate every stored control set before changing any of them, including LKG.
for /f "tokens=3 delims=\" %%c in ('reg query "%HIVE%"') do (
    call :control_set "%%c" CHECK
    if errorlevel 1 goto failed
)
reg save "%HIVE%" "%UNDO%" /y
if errorlevel 1 goto failed
if not exist "%BACKUP%" (
    copy /b /v "%UNDO%" "%BACKUP%" >nul
    if errorlevel 1 goto failed
)
rem Keep this image separate from the INF's ordinary destination. Do not
rem overwrite a binary selected by a previous online installation.
if exist "%OSROOT%\%IMAGE%" (
    fc /b "%PACKAGE%\elish-gptguard.sys" "%OSROOT%\%IMAGE%" >nul
    if errorlevel 1 (
        echo [ERROR] Existing GPT guard image differs at the same DriverVer. Rebuild the package with a new version.
        goto failed
    )
) else (
    copy /b /v "%PACKAGE%\elish-gptguard.sys" "%OSROOT%\%IMAGE%" >nul
    if errorlevel 1 goto failed
)
fc /b "%PACKAGE%\elish-gptguard.sys" "%OSROOT%\%IMAGE%" >nul
if errorlevel 1 goto failed
set "CHANGED=1"
for /f "tokens=3 delims=\" %%c in ('reg query "%HIVE%"') do (
    call :control_set "%%c" WRITE
    if errorlevel 1 goto failed
)
set "RC=0"
goto unload

:failed
echo [ERROR] Offline GPT guard preparation failed.
if defined CHANGED (
    reg restore "%HIVE%" "%UNDO%"
    if errorlevel 1 (
        echo [ERROR] SYSTEM rollback failed. Do not boot Windows; retain %UNDO%.
        goto unload
    )
    echo [OK] Restored SYSTEM to its state before this preparation attempt.
)
if exist "%UNDO%" del /f /q "%UNDO%"

:unload
if defined LOADED (
    reg unload "%HIVE%"
    if errorlevel 1 (
        echo [ERROR] Cannot unload offline SYSTEM. Do not reboot until it is unloaded.
        exit /b 1
    )
)
if not "%RC%"=="0" exit /b 1
if exist "%UNDO%" del /f /q "%UNDO%"
echo [OK] GPT guard configured for the first Windows boot. PE itself is not filtered.
echo [OK] Original SYSTEM backup: %BACKUP%
exit /b 0

:control_set
setlocal DisableDelayedExpansion
echo(%~1| findstr /r /x "ControlSet[0-9][0-9][0-9]" >nul
if errorlevel 1 exit /b 0
set "KEY=%HIVE%\%~1"
set "FILTERS="
for /f "tokens=2,*" %%a in ('reg query "%KEY%\%CLASS%" /v UpperFilters 2^>nul') do if /i "%%a"=="REG_MULTI_SZ" set "FILTERS=%%b"
if not defined FILTERS (
    echo [ERROR] Missing DiskDrive UpperFilters in %~1.
    exit /b 1
)
setlocal EnableDelayedExpansion
rem reg.exe represents REG_MULTI_SZ separators as the literal two bytes \0.
rem Boundaries avoid matching a substring of another service's name.
set "FILTERS=\0!FILTERS!\0"
:remove_guard
set "NEXT=!FILTERS:\0elish-gptguard\0=\0!"
if not "!NEXT!"=="!FILTERS!" (
    set "FILTERS=!NEXT!"
    goto remove_guard
)
set "NEXT=!FILTERS:\0partmgr\0=\0!"
if "!NEXT!"=="!FILTERS!" (
    echo [ERROR] partmgr is absent in %~1.
    exit /b 1
)
set "CHECK=!NEXT:\0partmgr\0=\0!"
if not "!CHECK!"=="!NEXT!" (
    echo [ERROR] Duplicate partmgr entries in %~1.
    exit /b 1
)
if /i "%~2"=="CHECK" exit /b 0
set "NEXT=!FILTERS:\0partmgr\0=\0elish-gptguard\0partmgr\0!"
set "NEXT=!NEXT:~2,-2!"
set "SVC=!KEY!\Services\elish-gptguard"
reg add "!SVC!" /v ImagePath /t REG_EXPAND_SZ /d "%IMAGE%" /f >nul
if errorlevel 1 exit /b 1
for %%v in ("Type 1" "Start 0" "ErrorControl 1") do (
    for /f "tokens=1,2" %%a in (%%v) do reg add "!SVC!" /v %%a /t REG_DWORD /d %%b /f >nul
    if errorlevel 1 exit /b 1
)
reg add "!SVC!" /v Group /t REG_SZ /d Filter /f >nul
if errorlevel 1 exit /b 1
reg query "!SVC!\StartOverride" >nul 2>&1
if not errorlevel 1 (
    reg delete "!SVC!\StartOverride" /f >nul
    if errorlevel 1 exit /b 1
)
reg add "!KEY!\%CLASS%" /v UpperFilters /t REG_MULTI_SZ /d "!NEXT!" /f >nul
if errorlevel 1 exit /b 1
set "ACTUAL="
for /f "tokens=2,*" %%a in ('reg query "!KEY!\%CLASS%" /v UpperFilters') do if /i "%%a"=="REG_MULTI_SZ" set "ACTUAL=%%b"
if /i not "!ACTUAL!"=="!NEXT!" exit /b 1
call :expect_value "!SVC!" ImagePath REG_EXPAND_SZ "%IMAGE%"
if errorlevel 1 exit /b 1
call :expect_value "!SVC!" Type REG_DWORD 0x1
if errorlevel 1 exit /b 1
call :expect_value "!SVC!" Start REG_DWORD 0x0
if errorlevel 1 exit /b 1
call :expect_value "!SVC!" ErrorControl REG_DWORD 0x1
if errorlevel 1 exit /b 1
call :expect_value "!SVC!" Group REG_SZ Filter
if errorlevel 1 exit /b 1
echo [OK] %~1: !NEXT!
exit /b 0

:expect_value
setlocal DisableDelayedExpansion
set "KIND="
set "DATA="
for /f "tokens=2,*" %%a in ('reg query "%~1" /v "%~2" 2^>nul') do (
    set "KIND=%%a"
    set "DATA=%%b"
)
if /i not "%KIND%"=="%~3" exit /b 1
if /i not "%DATA%"=="%~4" exit /b 1
exit /b 0
