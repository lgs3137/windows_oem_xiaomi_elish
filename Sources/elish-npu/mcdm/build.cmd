@echo off
setlocal
for /f "usebackq delims=" %%I in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.ARM64 -property installationPath`) do set "VS=%%I"
if not defined VS exit /b 2
call "%VS%\VC\Auxiliary\Build\vcvarsall.bat" amd64_arm64 >nul || exit /b 1
set "K=%WindowsSdkDir%Include\%WindowsSDKVersion%km"
set "L=%WindowsSdkDir%Lib\%WindowsSDKVersion%km\arm64"
if not exist "%~1" mkdir "%~1"
cl /nologo /c /std:c++17 /O2 /GS /guard:cf /kernel /GR- /Zl /W3 /D_ARM64_ /DARM64 /DNTDDI_VERSION=0x0A000010 /I"%K%" /I"%K%\crt" /Fo"%~1\hvx.obj" "%~dp0hvx.cpp" || exit /b 1
rc /nologo /i "%~1" /fo "%~1\hvx.res" "%~dp0hvx.rc" || exit /b 1
link /nologo /incremental:no /driver /subsystem:native,10.00 /release /guard:cf /nodefaultlib /entry:GsDriverEntry /out:"%~1\elish-hvx.sys" "%~1\hvx.obj" "%~1\hvx.res" /libpath:"%L%" displib.lib ntoskrnl.lib hal.lib libcntpr.lib bufferoverflowfastfailk.lib || exit /b 1
rc /nologo /d HVX_UMD /i "%~1" /fo "%~1\hvx12.res" "%~dp0hvx.rc" || exit /b 1
cl /nologo /std:c++20 /EHsc /O2 /MT /LD /GS /guard:cf /W3 /I"%K%" /Fo"%~1\hvx12.obj" "%~dp0hvx12.cpp" /link /guard:cf /out:"%~1\elish-hvx12.dll" /implib:"%~1\hvx12.lib" "%~1\hvx12.res" || exit /b 1
