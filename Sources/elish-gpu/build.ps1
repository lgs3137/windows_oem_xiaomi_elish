[CmdletBinding()]
param(
    [string]$Out = "$PSScriptRoot\out",
    [string]$SignThumbprint = '',
    [string]$WdkRoot = 'C:\Program Files (x86)\Windows Kits\10',
    [string]$WdkVersion = '10.0.28000.0',
    [string]$VsMsvcRoot = 'C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC',
    [string]$LlvmBin = '',
    [string]$PackageDirectory = ''
)
$ErrorActionPreference = 'Continue'
Set-StrictMode -Version 2.0
$kmdRoot = Join-Path $PSScriptRoot 'kmd'
$srcRoot = Join-Path $kmdRoot 'src'
if (-not (Test-Path -LiteralPath (Join-Path $srcRoot 'ddi.c'))) { throw "A650 KMD source missing: $srcRoot" }
if ([string]::IsNullOrWhiteSpace($LlvmBin)) {
    if ($env:ELISH_LLVM_MINGW_BIN) { $LlvmBin = $env:ELISH_LLVM_MINGW_BIN }
    elseif ($env:ELISH_LLVM_BIN) { $LlvmBin = $env:ELISH_LLVM_BIN }
    elseif (Test-Path 'C:\tools\llvm-mingw\bin') { $LlvmBin = 'C:\tools\llvm-mingw\bin' }
    else { $LlvmBin = 'D:\Tools\llvm-mingw\bin' }
}
$LlvmBin = [IO.Path]::GetFullPath($LlvmBin)
if (-not (Test-Path -LiteralPath $LlvmBin -PathType Container)) { throw "LLVM bin directory missing: $LlvmBin" }
$clang = Join-Path $LlvmBin 'clang.exe'
if (-not (Test-Path -LiteralPath $clang -PathType Leaf)) {
    $clang = Join-Path $LlvmBin 'aarch64-w64-mingw32-clang.exe'
}
if (-not (Test-Path -LiteralPath $clang -PathType Leaf)) { throw "LLVM clang missing under $LlvmBin (expected clang.exe or aarch64-w64-mingw32-clang.exe)" }
$lldLink = Join-Path $LlvmBin 'lld-link.exe'
if (-not (Test-Path -LiteralPath $lldLink -PathType Leaf)) {
    $lldLink = Join-Path $LlvmBin 'lld-link'
}
if (-not (Test-Path -LiteralPath $lldLink -PathType Leaf)) {
    $vsBin = $null
    if (Test-Path -LiteralPath $VsMsvcRoot) {
        $msvc = Get-ChildItem -LiteralPath $VsMsvcRoot -Directory | Sort-Object { try { [version]$_.Name } catch { [version]'0.0' } } -Descending | Select-Object -First 1
        if ($msvc) { $candidate = Join-Path $msvc.FullName 'bin\Hostx64\arm64\link.exe'; if (Test-Path $candidate) { $vsBin = $candidate } }
    }
    if (-not $vsBin) { throw "Neither lld-link.exe nor MSVC ARM64 link.exe was found. LLVM bin: $LlvmBin; VS root: $VsMsvcRoot" }
    $lldLink = $vsBin
}
$wdkInclude = Join-Path $WdkRoot "Include\$WdkVersion"
$wdkLib = Join-Path $WdkRoot "Lib\$WdkVersion\km\arm64"
foreach ($item in @((Join-Path $wdkInclude 'km\ntddk.h'), (Join-Path $wdkLib 'ntoskrnl.lib'))) {
    if (-not (Test-Path -LiteralPath $item)) { throw "Required WDK file missing: $item" }
}
$inc = @(
    (Join-Path $kmdRoot ''), (Join-Path $srcRoot ''),
    (Join-Path $wdkInclude 'km'), (Join-Path $wdkInclude 'km\crt'),
    (Join-Path $wdkInclude 'shared'), (Join-Path $wdkInclude 'um'),
    (Join-Path $wdkInclude 'wdkshared'), (Join-Path $wdkInclude 'ucrt')
) | Where-Object { Test-Path -LiteralPath $_ }
if ([string]::IsNullOrWhiteSpace($PackageDirectory)) { $pkg = Join-Path $Out 'package-r' } else { $pkg = $PackageDirectory }
$objDir = Join-Path $Out 'kmd\obj-arm64'
if (Test-Path -LiteralPath $objDir) { Remove-Item -LiteralPath $objDir -Recurse -Force }
New-Item -ItemType Directory -Force -Path $objDir,$pkg | Out-Null
$defs = @(
    '_ARM64_=1','ARM64=1','_WIN64=1','_KERNEL_MODE=1','WINNT=1','_WIN32_WINNT=0x0A00',
    'WINVER=0x0A00','NTDDI_VERSION=0x0A000010','POOL_ZERO_DOWN_LEVEL_SUPPORT=1','ELISH_KERNEL_MODE=1'
)
$common = @('--target=aarch64-pc-windows-msvc','-ffreestanding','-fno-stack-protector','-mno-stack-arg-probe','-O2',
    '-fms-extensions','-fms-compatibility','-fms-compatibility-version=19.40','-D_USE_DECLSPECS_FOR_SAL=0',
    '-D__ptr32=','-D__ptr64=','-Wno-microsoft-anon-tag','-Wno-pragma-pack','-Wno-ignored-pragma-intrinsic',
    '-Wno-unknown-pragmas','-Wno-nonportable-include-path','-Wno-ignored-attributes','-Wno-unused-function',
    '-Wno-unused-parameter','-Wno-missing-braces','-Wno-incompatible-pointer-types-discards-qualifiers')
foreach ($d in $defs) { $common += "-D$d" }
foreach ($i in $inc) { $common += "-I$i" }
$sourceNames = @('ddi','hw','disp','disp_mpo','dp','eng','msm','a650_sched','log')
# dp.c includes dp_hw_core.c; it is intentionally one translation unit to preserve private symbols.
$objects = @()
foreach ($name in $sourceNames) {
    $source = Join-Path $srcRoot "$name.c"
    if (-not (Test-Path -LiteralPath $source)) { throw "Required KMD translation unit missing: $source" }
    $obj = Join-Path $objDir "$name.obj"
    Write-Host "[KMD] clang $name.c" -ForegroundColor DarkCyan
    $args = $common + @('-c',$source,'-o',$obj)
    & $clang @args
    if ($LASTEXITCODE -ne 0) { throw "clang failed on KMD source $name.c (exit $LASTEXITCODE)" }
    if (-not (Test-Path -LiteralPath $obj) -or (Get-Item -LiteralPath $obj).Length -eq 0) { throw "KMD object missing: $obj" }
    $objects += $obj
}
$asm = Join-Path $srcRoot 'smc_arm64.S'
$smcObj = Join-Path $objDir 'smc_arm64.obj'
$asmArgs = @('--target=aarch64-pc-windows-msvc','-c','-x','assembler-with-cpp',$asm,'-o',$smcObj)
& $clang @asmArgs
if ($LASTEXITCODE -ne 0) { throw "clang ARM64 assembler failed: smc_arm64.S (exit $LASTEXITCODE)" }
$objects += $smcObj
$libArgs = @('/nologo','/driver','/subsystem:native,10.00','/entry:DriverEntry','/machine:arm64','/nodefaultlib','/incremental:no','/release','/tsaware:no','/merge:.impcall=.rdata','/merge:.00cfg=.rdata',"/out:$pkg\elishgpu.sys")
$libArgs += "/libpath:$wdkLib"
$libArgs += @('ntoskrnl.lib','hal.lib','displib.lib','libcntpr.lib','bufferoverflowfastfailk.lib')
$libArgs += $objects
Write-Host '[KMD] Link elishgpu.sys (ARM64 / WDDM 2.7 / A650 Topaz)' -ForegroundColor DarkCyan
& $lldLink @libArgs
if ($LASTEXITCODE -ne 0) { throw "ARM64 KMD link failed (exit $LASTEXITCODE)" }
$inf = Join-Path $PSScriptRoot 'elishgpu.inf'
if (-not (Test-Path -LiteralPath $inf)) { throw "Elish KMD INF missing: $inf" }
Copy-Item -LiteralPath $inf -Destination (Join-Path $pkg 'elishgpu.inf') -Force
if ($SignThumbprint) {
    $signtool = Join-Path $WdkRoot "bin\$WdkVersion\x64\signtool.exe"
    if (-not (Test-Path -LiteralPath $signtool)) { throw "signtool missing: $signtool" }
    & $signtool sign /fd SHA256 /sha1 $SignThumbprint (Join-Path $pkg 'elishgpu.sys')
    if ($LASTEXITCODE -ne 0) { throw 'signtool failed to sign elishgpu.sys' }
}
Get-ChildItem -LiteralPath $pkg -File -Recurse | ForEach-Object {
    '{0,-44} {1,10} {2}' -f $_.FullName.Substring($pkg.Length + 1), $_.Length, (Get-FileHash $_.FullName -Algorithm SHA256).Hash.Substring(0,16)
}
Write-Host 'ELISH_A650_TOPAZ_KMD_BUILD_OK' -ForegroundColor Green
