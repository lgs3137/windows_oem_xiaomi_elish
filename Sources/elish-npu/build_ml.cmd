@echo off
setlocal
for /f "usebackq delims=" %%I in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.ARM64 -property installationPath`) do set "VS=%%I"
if not defined VS exit /b 2
call "%VS%\VC\Auxiliary\Build\vcvarsall.bat" amd64_arm64 >nul || exit /b 1
cl /nologo /O2 /EHsc /std:c++20 /MT /permissive- /Fo"%~1\winml_test.obj" /Fe"%~1\winml_test.exe" "%~dp0winml_test.cpp" /link windows.ai.machinelearning.lib windowsapp.lib || exit /b 1
cl /nologo /O2 /EHsc /std:c++20 /MT /Fo"%~1\directml_probe.obj" /Fe"%~1\directml_probe.exe" "%~dp0directml_probe.cpp" /link dxcore.lib d3d12.lib directml.lib gdi32.lib || exit /b 1
python "%~dp0test_model.py" "%~1\hvx.onnx"

