@echo off
setlocal EnableExtensions DisableDelayedExpansion
title Xiaomi Pad 5 Pro (elish) Win11 Auto-Provisioning
set "REPO=X:\windows_oem_xiaomi_elish"
set "PLAT=%REPO%\Platform"
set "ORDER=%PLAT%\driver-order.txt"
set "PELOG=%REPO%\elish-winpe.log"
set "LOG="
set "WINDRIVE="
set "FAILED_PACKAGE="
set "DISM_RC="
set "ESP="
set "SCRATCH="

rem Fully unattended PE payload. The fingerprint sensor sits behind QTEE, so
rem WinPE cannot probe its vendor and has no touch driver for a prompt. The
rem vendor is provisioned on the installer media (arg 1, then the config file).
set "FP_VENDOR="
if not "%~1"=="" set "FP_VENDOR=%~1"
if not defined FP_VENDOR if exist "%PLAT%\WinPE\fingerprint-vendor.txt" set /p "FP_VENDOR=" < "%PLAT%\WinPE\fingerprint-vendor.txt"
if not defined FP_VENDOR set "FP_VENDOR=Skip"
for /f "tokens=1" %%v in ("%FP_VENDOR%") do set "FP_VENDOR=%%v"
if /i "%FP_VENDOR%"=="Goodix" goto fingerprint_selected
if /i "%FP_VENDOR%"=="Fpc" goto fingerprint_selected
if /i "%FP_VENDOR%"=="Skip" goto fingerprint_selected
echo [ERROR] Invalid fingerprint configuration "%FP_VENDOR%". Expected Goodix, Fpc or Skip.
exit /b 1

:fingerprint_selected
if not exist "%ORDER%" (
    echo [ERROR] Missing %ORDER%
    exit /b 1
)
if not exist "%REPO%\install-all.ps1" (
    echo [ERROR] Missing %REPO%\install-all.ps1
    exit /b 1
)
if not exist "%PLAT%\WinPE\stage-gptguard.cmd" (
    echo [ERROR] Missing %PLAT%\WinPE\stage-gptguard.cmd
    exit /b 1
)
> "%PELOG%" echo === Elish WinPE storage discovery ===
>> "%PELOG%" echo Fingerprint vendor: %FP_VENDOR%
if not exist "%SystemRoot%\System32\drivers\storufs.sys" (
    echo [WARN] This WinPE has no inbox storufs.sys. Check the ARM64 WinPE image.
    >> "%PELOG%" echo Inbox storufs.sys missing from WinPE.
)
echo [1/6] Loading the UFS dependency in WinPE...
for /f "usebackq eol=# tokens=1,2 delims=," %%a in ("%ORDER%") do (
    call :load_if_phase "%%a" "%%b" "Storage"
)
call :wait_windows 10
if defined WINDRIVE goto found_windows
echo [WARN] SCM alone did not expose Windows. Loading the retained platform packages.
>> "%PELOG%" echo Platform driver fallback requested.
for /f "usebackq eol=# tokens=1,2 delims=," %%a in ("%ORDER%") do (
    call :load_if_phase "%%a" "%%b" "Platform"
)
call :wait_windows 20
if not defined WINDRIVE (
    echo [ERROR] Windows partition not found. See %PELOG%
    if exist X:\Windows\System32\listvol.txt diskpart /s X:\Windows\System32\listvol.txt
    goto failed
)

:found_windows
echo [2/6] Found Windows on %WINDRIVE%
set "TARGET=%WINDRIVE%\windows_oem_xiaomi_elish"
if not exist "%TARGET%\" mkdir "%TARGET%"
if not exist "%TARGET%\" (
    echo [ERROR] Cannot create the runtime payload directory %TARGET%
    goto failed
)
rem All provisioning logs live next to the runtime payload on the Windows
rem volume, never in the volume root or only on the volatile WinPE ramdisk.
set "LOG=%TARGET%\elish_install.log"
copy /y "%PELOG%" "%TARGET%\elish-winpe.log" >nul 2>&1
> "%LOG%" echo === Elish WinPE provisioning ===
>> "%LOG%" echo Target Windows volume: %WINDRIVE%
>> "%LOG%" echo Fingerprint vendor: %FP_VENDOR%
if exist "%PELOG%" type "%PELOG%" >> "%LOG%" 2>nul
>> "%LOG%" echo WinPE discovery log: %TARGET%\elish-winpe.log
>> "%LOG%" echo DISM log: %TARGET%\elish_dism.log
set "CA_REG=%PLAT%\WinPE\elish_ca.reg"
if not exist "%CA_REG%" goto failed
echo [3/6] Importing the test signing certificate into the offline Windows image...
reg query HKLM\OFFSW >nul 2>&1
if not errorlevel 1 reg unload HKLM\OFFSW >> "%LOG%" 2>&1
reg load HKLM\OFFSW "%WINDRIVE%\Windows\System32\config\SOFTWARE" >> "%LOG%" 2>&1
if errorlevel 1 (
    echo [ERROR] Cannot load the offline SOFTWARE hive.
    goto failed
)
reg import "%CA_REG%" >> "%LOG%" 2>&1
set "CA_RC=%ERRORLEVEL%"
reg unload HKLM\OFFSW >> "%LOG%" 2>&1
if errorlevel 1 (
    echo [ERROR] Cannot unload the offline SOFTWARE hive.
    goto failed
)
if not "%CA_RC%"=="0" (
    echo [ERROR] Cannot import the test signing certificate into the offline image.
    goto failed
)

rem DISM records each offline package's signer score from the running WinPE
rem trust stores. Trust the test certificate inside WinPE itself first by
rem importing the same cert blob without the OFFSW prefix, so offline
rem packages can be recorded as Authenticode instead of Unsigned (which
rem would lose to display.inf/input.inf at first Windows boot).
set "CA_PE_REG=%PLAT%\WinPE\elish_ca_pe.reg"
if exist "%CA_PE_REG%" reg import "%CA_PE_REG%" >> "%LOG%" 2>&1
if exist "%CA_PE_REG%" if errorlevel 1 echo [WARN] Importing the WinPE trust certificate failed; first-boot repair will re-import QCDX/keyboard online.
if not exist "%PLAT%\Drivers\ElishTestDriverCert.cer" goto pe_trust_done
if not exist "%SystemRoot%\System32\certutil.exe" goto pe_trust_done
certutil.exe -addstore -f Root "%PLAT%\Drivers\ElishTestDriverCert.cer" >> "%LOG%" 2>&1
certutil.exe -addstore -f TrustedPublisher "%PLAT%\Drivers\ElishTestDriverCert.cer" >> "%LOG%" 2>&1
:pe_trust_done

set "SCRATCH=%TARGET%\dism-scratch"
if not exist "%SCRATCH%\" mkdir "%SCRATCH%"
if not exist "%SCRATCH%\" (
    echo [ERROR] Cannot create the DISM scratch directory %SCRATCH%
    goto failed
)
echo [4/6] Injecting all driver packages into the offline Windows image...
rem Every manifest phase is injected offline: storage, platform providers,
rem early input, native board devices and the QCDX GPU/NPU/HVX plus camera,
rem GPS, torch and fingerprint packages. Lines are matched by exact phase name
rem so a BOM or comment can never be mistaken for a package path.
for /f "usebackq eol=# tokens=1,2 delims=," %%a in ("%ORDER%") do (
    call :inject_known_phase "%%a" "%%b"
    if errorlevel 1 goto failed
)
rem Seed the CDSP armed state before the first Windows boot so elish-npu can
rem start the DSP without a second provisioning pass. Files are 4-byte DWORD 2.
if exist "%PLAT%\QCDX\NPU\" if exist "%PLAT%\WinPE\state\startup.state" (
    if not exist "%WINDRIVE%\Windows\System32\drivers\elish-npu\" mkdir "%WINDRIVE%\Windows\System32\drivers\elish-npu"
    copy /y "%PLAT%\WinPE\state\startup.state" "%WINDRIVE%\Windows\System32\drivers\elish-npu\startup.state" >> "%LOG%" 2>&1
    if errorlevel 1 goto failed
    copy /y "%PLAT%\WinPE\state\compute.state" "%WINDRIVE%\Windows\System32\drivers\elish-npu\compute.state" >> "%LOG%" 2>&1
    if errorlevel 1 goto failed
)

echo Preparing GPT guard for the first Windows boot...
call "%PLAT%\WinPE\stage-gptguard.cmd" "%WINDRIVE%\Windows" "%PLAT%\Drivers\elish-gptguard" >> "%LOG%" 2>&1
if errorlevel 1 (
    echo [ERROR] GPT guard offline preparation failed.
    goto failed
)

echo [5/6] Copying the runtime driver packages and unattend.xml...
if not exist "%TARGET%\Platform\" mkdir "%TARGET%\Platform"
copy /y "%REPO%\install-all.ps1" "%TARGET%\install-all.ps1" >> "%LOG%" 2>&1
if errorlevel 1 goto failed
copy /y "%ORDER%" "%TARGET%\Platform\driver-order.txt" >> "%LOG%" 2>&1
if errorlevel 1 goto failed
for %%p in (Drivers Kona QCDX Scripts WinPE) do (
    xcopy "%PLAT%\%%p\*" "%TARGET%\Platform\%%p\" /E /I /Y /H /R /K >> "%LOG%" 2>&1
    if errorlevel 1 goto failed
)
if exist "%PLAT%\WinPE\unattend.xml" (
    if not exist "%WINDRIVE%\Windows\Panther\" mkdir "%WINDRIVE%\Windows\Panther"
    copy /y "%PLAT%\WinPE\unattend.xml" "%WINDRIVE%\Windows\Panther\unattend.xml" >> "%LOG%" 2>&1
    if errorlevel 1 goto failed
)

set "SPEC_XML=%WINDRIVE%\Windows\System32\Sysprep\ActionFiles\Specialize.xml"
if not exist "%SPEC_XML%" goto skip_spec
takeown /F "%SPEC_XML%" /A >> "%LOG%" 2>&1
icacls "%SPEC_XML%" /grant Administrators:F >> "%LOG%" 2>&1
if exist "%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" goto use_ps_spec
if exist "%SystemRoot%\System32\cscript.exe" goto use_vbs_spec
echo   [WARN] Neither PowerShell nor cscript.exe is present in this WinPE; Specialize.xml was not patched.
goto skip_spec

:use_ps_spec
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -Command "$p='%SPEC_XML%'; $d=New-Object Xml.XmlDocument; $d.Load($p); $d.SelectNodes(\"//imaging[assemblyIdentity[contains(@name,'SpBcd')]]\") | ForEach-Object { $null=$_.ParentNode.RemoveChild($_) }; $d.Save($p)" >> "%LOG%" 2>&1
if errorlevel 1 goto spec_vbs_fallback
goto verify_spec

:spec_vbs_fallback
if exist "%SystemRoot%\System32\cscript.exe" goto use_vbs_spec
goto done_spec

:use_vbs_spec
> "%TEMP%\rm_spbcd.vbs" echo Set x = CreateObject("Microsoft.XMLDOM")
>> "%TEMP%\rm_spbcd.vbs" echo x.async = False
>> "%TEMP%\rm_spbcd.vbs" echo x.setProperty "SelectionLanguage", "XPath"
>> "%TEMP%\rm_spbcd.vbs" echo x.load "%SPEC_XML%"
>> "%TEMP%\rm_spbcd.vbs" echo Set nodes = x.selectNodes("//imaging[assemblyIdentity[contains(@name,'SpBcd')]]")
>> "%TEMP%\rm_spbcd.vbs" echo For Each n In nodes
>> "%TEMP%\rm_spbcd.vbs" echo     n.parentNode.removeChild n
>> "%TEMP%\rm_spbcd.vbs" echo Next
>> "%TEMP%\rm_spbcd.vbs" echo x.save "%SPEC_XML%"
cscript.exe //nologo "%TEMP%\rm_spbcd.vbs" >> "%LOG%" 2>&1
del /f /q "%TEMP%\rm_spbcd.vbs" 2>nul
goto verify_spec

:verify_spec
find /i "spbcd" "%SPEC_XML%" >nul 2>&1
if not errorlevel 1 goto spec_unpatched
:done_spec
echo   [OK] Specialize.xml patched, SpBcd removed.
goto skip_spec

:spec_unpatched
echo   [WARN] SpBcd entries remain in Specialize.xml; first-logon BCD repair will re-apply test signing.
>> "%LOG%" echo [WARN] SpBcd entries remain in Specialize.xml
:skip_spec

echo.
echo [6/6] Fixing UEFI BCD on ESP...
for %%l in (S T U V W R Q P) do if not defined ESP (
    mountvol %%l: /S >nul 2>&1
    if exist "%%l:\EFI\" set "ESP=%%l:"
)
if not defined ESP (
    echo   [WARN] No free letter mounted the EFI system partition; trying S:.
    set "ESP=S:"
)
if not exist "%ESP%\EFI\" echo   [WARN] %ESP%\EFI not present, trying bcdboot anyway...
bcdboot %WINDRIVE%\Windows /s %ESP% /f UEFI >> "%LOG%" 2>&1
if errorlevel 1 (
    echo   [ERROR] bcdboot failed.
    goto failed
)
echo   [OK] bcdboot completed on %ESP%.
if not exist "%ESP%\EFI\Microsoft\Boot\BCD" goto bcd_missing
reg load HKLM\OFFBCD %ESP%\EFI\Microsoft\Boot\BCD >> "%LOG%" 2>&1
if errorlevel 1 goto failed
reg add "HKLM\OFFBCD\Description" /v System /t REG_DWORD /d 1 /f >> "%LOG%" 2>&1
reg unload HKLM\OFFBCD >> "%LOG%" 2>&1
bcdedit /store %ESP%\EFI\Microsoft\Boot\BCD /set {bootmgr} displayorder {default} >> "%LOG%" 2>&1
bcdedit /store %ESP%\EFI\Microsoft\Boot\BCD /set {bootmgr} displaybootmenu no >> "%LOG%" 2>&1
bcdedit /store %ESP%\EFI\Microsoft\Boot\BCD /timeout 0 >> "%LOG%" 2>&1
bcdedit /store %ESP%\EFI\Microsoft\Boot\BCD /set {default} testsigning on >> "%LOG%" 2>&1
if errorlevel 1 (
    echo   [ERROR] Cannot enable test signing in BCD.
    goto failed
)
bcdedit /store %ESP%\EFI\Microsoft\Boot\BCD /set {default} nointegritychecks on >> "%LOG%" 2>&1
bcdedit /store %ESP%\EFI\Microsoft\Boot\BCD /set {default} bootlog yes >> "%LOG%" 2>&1
bcdedit /store %ESP%\EFI\Microsoft\Boot\BCD /set {default} bootstatuspolicy ignoreallfailures >> "%LOG%" 2>&1
bcdedit /store %ESP%\EFI\Microsoft\Boot\BCD /set {default} recoveryenabled no >> "%LOG%" 2>&1
echo   [OK] BCD configured: timeout=0, testsigning=on, nointegritychecks=on.
goto register_runonce

:bcd_missing
echo   [ERROR] %ESP%\EFI\Microsoft\Boot\BCD not found after bcdboot.
goto failed

:register_runonce
reg query HKLM\OFFSW >nul 2>&1
if not errorlevel 1 reg unload HKLM\OFFSW >> "%LOG%" 2>&1
reg load HKLM\OFFSW "%WINDRIVE%\Windows\System32\config\SOFTWARE" >> "%LOG%" 2>&1
if errorlevel 1 goto failed
rem Single-shot first-logon task. RunOnce is consumed by Windows when the
rem command starts, so a failing script can never reboot-loop; install-all.ps1
rem clears any stale Run/RunOnce copy defensively and schedules at most one
rem final reboot after all runtime-only binding steps complete.
rem The console window is intentionally visible (maximized) so the user sees
rem progress and knows not to interact while the first-boot driver
rem installation is running. RunOnce launches the command directly with
rem CreateProcess semantics: environment variables such as %SystemRoot% are
rem NOT expanded there (only cmd.exe expands them). Always store the literal
rem drive-qualified paths expanded now by this script (%WINDRIVE%), otherwise
rem the entry silently does nothing at first logon.
set "RUN_PS=%WINDRIVE%\Windows\System32\WindowsPowerShell\v1.0\powershell.exe"
set "RUN_SCRIPT=%WINDRIVE%\windows_oem_xiaomi_elish\install-all.ps1"
if not exist "%RUN_PS%" (
    echo [ERROR] Windows PowerShell 5.1 not found: %RUN_PS%
    >> "%LOG%" echo [ERROR] Windows PowerShell 5.1 not found: %RUN_PS%
    goto failed
)
if not exist "%RUN_SCRIPT%" (
    echo [ERROR] First-boot installer not found: %RUN_SCRIPT%
    >> "%LOG%" echo [ERROR] First-boot installer not found: %RUN_SCRIPT%
    goto failed
)
reg delete "HKLM\OFFSW\Microsoft\Windows\CurrentVersion\Run" /v "ElishAutoInstallDrivers" /f >> "%LOG%" 2>&1
reg delete "HKLM\OFFSW\Microsoft\Windows\CurrentVersion\RunOnce" /v "ElishAutoInstallDrivers" /f >> "%LOG%" 2>&1
reg add "HKLM\OFFSW\Microsoft\Windows\CurrentVersion\RunOnce" /v "ElishAutoInstallDrivers" /t REG_SZ /d "\"%RUN_PS%\" -NoProfile -ExecutionPolicy Bypass -WindowStyle Maximized -File \"%RUN_SCRIPT%\" -FirstBoot -NoRebootPrompt -FingerprintVendor %FP_VENDOR% -AutoRebootSeconds 30" /f >> "%LOG%" 2>&1
set "RUN_RC=%ERRORLEVEL%"
>> "%LOG%" echo [OK] RunOnce command: "%RUN_PS%" -NoProfile -ExecutionPolicy Bypass -WindowStyle Maximized -File "%RUN_SCRIPT%" -FirstBoot -NoRebootPrompt -FingerprintVendor %FP_VENDOR% -AutoRebootSeconds 30
reg unload HKLM\OFFSW >> "%LOG%" 2>&1
if errorlevel 1 goto failed
if not "%RUN_RC%"=="0" goto failed
echo [OK] WinPE setup is complete. The first Windows logon continues unattended.
echo [OK] Logs: %LOG%, %TARGET%\elish_dism.log and %TARGET%\elish_firstboot.log
>> "%LOG%" echo [OK] First-logon single-shot entry queued: ElishAutoInstallDrivers
ping 127.0.0.1 -n 4 >nul
if exist "%SystemRoot%\System32\wpeutil.exe" (
    wpeutil reboot
) else (
    shutdown.exe /r /t 0 /f
)
exit /b 0

:failed
echo.
echo [ERROR] Provisioning stopped.
if not defined LOG set "LOG=%PELOG%"
>> "%LOG%" echo [ERROR] Provisioning stopped.
if defined FAILED_PACKAGE (
    echo [ERROR] Failed package: %FAILED_PACKAGE%  DISM code: %DISM_RC%
    >> "%LOG%" echo [ERROR] Failed package: %FAILED_PACKAGE%  DISM code: %DISM_RC%
)
if defined WINDRIVE if exist "%TARGET%\elish_dism.log" echo [ERROR] DISM log: %TARGET%\elish_dism.log
if defined WINDRIVE echo [ERROR] Install log: %LOG%
if not defined WINDRIVE echo [ERROR] WinPE log: %PELOG%
echo.
pause
exit /b 1

:load_if_phase
if /i not "%~1"=="%~3" exit /b 0
call :load_package "%~2"
exit /b 0

:load_package
if not exist "%PLAT%\%~1\" (
    >> "%PELOG%" echo Missing package %~1
    exit /b 1
)
for /r "%PLAT%\%~1" %%i in (*.inf) do (
    >> "%PELOG%" echo Loading %%i
    drvload "%%i" >> "%PELOG%" 2>&1
)
exit /b 0

:wait_windows
set "WINDRIVE="
set /a WAIT_COUNT=%~1
if not defined WAIT_COUNT set "WAIT_COUNT=10"
:wait_windows_loop
for %%d in (C D E F G H I J K L M N O P Q R T U V W Y Z) do if not defined WINDRIVE if exist "%%d:\Windows\System32\config\SYSTEM" if exist "%%d:\Windows\System32\winload.efi" set "WINDRIVE=%%d:"
if defined WINDRIVE exit /b 0
set /a WAIT_COUNT-=1
if %WAIT_COUNT% LEQ 0 exit /b 0
ping 127.0.0.1 -n 3 >nul
goto wait_windows_loop

:inject_known_phase
if /i "%~1"=="Storage" goto inject_go
if /i "%~1"=="Platform" goto inject_go
if /i "%~1"=="Early" goto inject_go
if /i "%~1"=="Native" goto inject_go
if /i "%~1"=="Offline" goto inject_go
exit /b 0
:inject_go
if "%~2"=="" exit /b 0
call :inject_package "%~2"
exit /b %ERRORLEVEL%

:inject_package
set "FAILED_PACKAGE=%~1"
if not exist "%PLAT%\%~1\" (
    echo   [ERROR] Missing package directory: %PLAT%\%~1
    >> "%LOG%" echo [ERROR] Missing package directory: %PLAT%\%~1
    exit /b 3
)
echo   Injecting %~1 ...
>> "%LOG%" echo Injecting %~1
"%SystemRoot%\System32\dism.exe" /Image:%WINDRIVE%\ /Add-Driver /Driver:"%PLAT%\%~1" /Recurse /ForceUnsigned /ScratchDir:"%SCRATCH%" /LogPath:"%TARGET%\elish_dism.log" >> "%LOG%" 2>&1
set "DISM_RC=%ERRORLEVEL%"
>> "%LOG%" echo DISM package=%~1 return=%DISM_RC%
if "%DISM_RC%"=="3010" goto inject_ok
if not "%DISM_RC%"=="0" (
    echo   [ERROR] DISM failed for %~1 with code %DISM_RC%
    exit /b %DISM_RC%
)
:inject_ok
echo   [OK] %~1
set "FAILED_PACKAGE="
exit /b 0
