param(
    [string]$OutputDirectory = '',
    [string]$WorkDirectory = '',
    [string]$LlvmBin = '',
    [string]$WdkInclude = 'C:\Program Files (x86)\Windows Kits\10\Include\10.0.28000.0'
)

$ErrorActionPreference = 'Stop'
$gpuRoot = Split-Path -Parent $PSScriptRoot
if (-not $OutputDirectory) { $OutputDirectory = Join-Path (Split-Path -Parent (Split-Path -Parent $gpuRoot)) 'Platform\Drivers\16_elish-gpu' }
if (-not $WorkDirectory) { $WorkDirectory = Join-Path $gpuRoot 'out\d3d12' }
if (-not $LlvmBin) {
    if ($env:ELISH_LLVM_MINGW_BIN) { $LlvmBin = $env:ELISH_LLVM_MINGW_BIN }
    elseif ($env:ELISH_LLVM_BIN) { $LlvmBin = $env:ELISH_LLVM_BIN }
    elseif (Test-Path -LiteralPath 'C:\tools\llvm-mingw\bin') { $LlvmBin = 'C:\tools\llvm-mingw\bin' }
    else { $LlvmBin = 'D:\Tools\llvm-mingw\bin' }
}
$LlvmBin = [IO.Path]::GetFullPath($LlvmBin)
$WorkDirectory = [IO.Path]::GetFullPath($WorkDirectory)
$OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory)
$git = (Get-Command git.exe -CommandType Application | Select-Object -First 1).Source
$meson = (Get-Command meson.exe -CommandType Application | Select-Object -First 1).Source
$ninja = (Get-Command ninja.exe -CommandType Application | Select-Object -First 1).Source
$lld = Join-Path $LlvmBin 'lld-link.exe'
$linkFlavor = @()
if (-not (Test-Path -LiteralPath $lld -PathType Leaf)) {
    $lld = Join-Path $LlvmBin 'ld.lld.exe'
    $linkFlavor = @('-flavor', 'link')
}
$readobj = Join-Path $LlvmBin 'llvm-readobj.exe'
foreach ($file in @($lld, $readobj, (Join-Path $WdkInclude 'um\d3d12umddi.h'))) {
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { throw "Required D3D12 build file missing: $file" }
}

function Invoke-D3D12BuildTool([string]$Program, [string[]]$Arguments) {
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) { throw "D3D12 command failed ($LASTEXITCODE): $Program $($Arguments -join ' ')" }
}

function Test-D3D12PatchApplied([string]$SourceDirectory, [string]$Patch) {
    # git apply --check writes the expected context mismatch to stderr.
    $ErrorActionPreference = 'Continue'
    & $git -C $SourceDirectory apply --reverse --check $Patch 2>$null | Out-Null
    return ($LASTEXITCODE -eq 0)
}

function Install-D3D12SourcePatch([string]$SourceDirectory, [string]$Patch) {
    if (-not (Test-D3D12PatchApplied $SourceDirectory $Patch)) {
        Invoke-D3D12BuildTool $git @('-C', $SourceDirectory, 'apply', '--check', $Patch)
        Invoke-D3D12BuildTool $git @('-C', $SourceDirectory, 'apply', $Patch)
    }
}

function Set-D3D12BuildText([string]$Path, [string]$Text) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf) -or [IO.File]::ReadAllText($Path) -cne $Text) {
        [IO.File]::WriteAllText($Path, $Text, [Text.UTF8Encoding]::new($false))
    }
}

New-Item -ItemType Directory -Path $WorkDirectory -Force | Out-Null
$vkd3d = Join-Path $WorkDirectory 'vkd3d'
$vkd3dRevision = 'f5210c14b390d2d8000f5d234a3e4d97b3e6d415'
if (-not (Test-Path -LiteralPath (Join-Path $vkd3d '.git'))) {
    Invoke-D3D12BuildTool $git @('-c', 'core.longpaths=true', 'clone', 'https://github.com/HansKristian-Work/vkd3d-proton', $vkd3d)
    Invoke-D3D12BuildTool $git @('-C', $vkd3d, '-c', 'core.longpaths=true', 'checkout', '--detach', $vkd3dRevision)
}
$revision = Invoke-D3D12BuildTool $git @('-C', $vkd3d, 'rev-parse', 'HEAD')
if ($revision -cne $vkd3dRevision) { throw "D3D12 source at $vkd3d is $revision. Expected $vkd3dRevision. Use a separate -WorkDirectory for a fresh checkout." }
$submoduleStatus = Invoke-D3D12BuildTool $git @('-C', $vkd3d, 'submodule', 'status', '--recursive')
if (@($submoduleStatus | Where-Object { $_ -match '^-' }).Count) {
    Invoke-D3D12BuildTool $git @('-C', $vkd3d, '-c', 'core.longpaths=true', 'submodule', 'update', '--init', '--recursive')
}
$mainPatch = Join-Path $PSScriptRoot 'vkd3d-elish.patch'
if (-not (Test-D3D12PatchApplied $vkd3d $mainPatch)) {
    Install-D3D12SourcePatch $vkd3d $mainPatch
}
$dxil = Join-Path $vkd3d 'subprojects\dxil-spirv'
Install-D3D12SourcePatch $dxil (Join-Path $PSScriptRoot 'dxil-spirv-stream-output.patch')
$logHeader = Join-Path $gpuRoot 'a650_log_path.h'
Set-D3D12BuildText (Join-Path $vkd3d 'libs\vkd3d\a650_log_path.h') ([IO.File]::ReadAllText($logHeader))

$bridge = Join-Path $PSScriptRoot 'bridge'
$stage = Join-Path $WorkDirectory 'native-umd'
New-Item -ItemType Directory -Path $stage -Force | Out-Null
$compileIncludes = @('-I', $gpuRoot, '-I', $dxil, '-I', (Join-Path $vkd3d 'khronos\Vulkan-Headers\include'))
foreach ($name in @('um', 'shared', 'km')) { $compileIncludes += @('-idirafter', (Join-Path $WdkInclude $name)) }
$forwarderLibs = @()

foreach ($arch in @(@{ Prefix = 'aarch64'; Tag = 'a64'; Suffix = 'a64' }, @{ Prefix = 'arm64ec'; Tag = 'ec'; Suffix = 'x64' })) {
    $prefix = $arch.Prefix + '-w64-mingw32'
    $clang = Join-Path $LlvmBin "$prefix-clang.exe"
    $cpp = Join-Path $LlvmBin "$prefix-clang++.exe"
    $build = Join-Path $WorkDirectory ('native-build-' + $arch.Tag)
    $cross = Join-Path $WorkDirectory ('native-' + $arch.Tag + '.ini')
    $binaries = [ordered]@{
        widl = (Join-Path $LlvmBin "$prefix-widl.exe")
        c = $clang
        cpp = $cpp
        ar = (Join-Path $LlvmBin 'llvm-ar.exe')
        strip = (Join-Path $LlvmBin 'llvm-strip.exe')
        windres = (Join-Path $LlvmBin "$prefix-windres.exe")
    }
    $ini = @('[binaries]')
    foreach ($entry in $binaries.GetEnumerator()) {
        if (-not (Test-Path -LiteralPath $entry.Value -PathType Leaf)) { throw "Missing LLVM-MinGW tool: $($entry.Value)" }
        $toolPath = $entry.Value.Replace('\', '/')
        if ($toolPath.Contains("'")) { throw "Meson cross file tool path cannot contain an apostrophe: $toolPath" }
        $ini += "$($entry.Key) = '$toolPath'"
    }
    $ini += @('[host_machine]', "system = 'windows'", "cpu_family = 'aarch64'", "cpu = 'aarch64'", "endian = 'little'", '[properties]', 'needs_exe_wrapper = true', '')
    $crossText = $ini -join [Environment]::NewLine
    $configured = Test-Path -LiteralPath (Join-Path $build 'build.ninja') -PathType Leaf
    $crossChanged = (-not (Test-Path -LiteralPath $cross -PathType Leaf) -or [IO.File]::ReadAllText($cross) -cne $crossText)
    Set-D3D12BuildText $cross $crossText
    if (-not $configured -or $crossChanged) {
        $setup = @('setup', $build, $vkd3d, '--cross-file', $cross, '-Dbuildtype=release', '-Db_ndebug=true', '-Ddefault_library=static')
        if ($configured) { $setup += '--wipe' }
        Invoke-D3D12BuildTool $meson $setup
    }
    Invoke-D3D12BuildTool $ninja @('-C', $build)

    $objects = @()
    foreach ($name in @('a650_d12_vk', 'elish_d3d12umd')) {
        $obj = Join-Path $stage ($arch.Tag + '-' + $name + '.o')
        Invoke-D3D12BuildTool $cpp (@('-std=gnu++17', '-O2', '-DNDEBUG', '-w') + $compileIncludes + @('-c', (Join-Path $bridge "$name.cpp"), '-o', $obj))
        $objects += $obj
    }
    $libs = @(
        'libs/vkd3d-shader/libvkd3d-shader.a', 'libs/vkd3d-common/libvkd3d_common.a',
        'subprojects/dxil-spirv/libdxil-spirv.a', 'subprojects/dxil-spirv/libdxbc_spv_module.a',
        'subprojects/dxil-spirv/subprojects/dxbc-spirv/libdxbc_spv.a'
    ) | ForEach-Object { Join-Path $build $_ }
    $dll = Join-Path $stage ('elish_d3d12umd_' + $arch.Suffix + '.dll')
    Invoke-D3D12BuildTool $cpp (@('-shared', '-static', '-s', '-o', $dll) + $objects + @(
        (Join-Path $bridge 'elish_d3d12umd.def'), '-Wl,--whole-archive', (Join-Path $build 'libs/vkd3d/libvkd3d-proton.a'),
        '-Wl,--no-whole-archive', '-Wl,--start-group') + $libs + @('-Wl,--end-group', '-lgdi32', '-lversion', '-lpathcch', '-lole32', '-luuid', '-ldxguid'))

    $empty = Join-Path $stage 'empty.c'
    Set-D3D12BuildText $empty ([Environment]::NewLine)
    Invoke-D3D12BuildTool $clang @('-c', $empty, '-o', (Join-Path $stage ('forwarder-' + $arch.Tag + '.o')))
    $defText = @('LIBRARY elish_d3d12umd.dll', 'EXPORTS', (' OpenAdapter12=elish_d3d12umd_' + $arch.Suffix + '.OpenAdapter12'), '') -join [Environment]::NewLine
    Set-D3D12BuildText (Join-Path $stage ('forwarder-' + $arch.Tag + '.def')) $defText
    $runtimeLib = Invoke-D3D12BuildTool $clang @('-print-file-name=libmingwex.a')
    if (-not (Test-Path -LiteralPath $runtimeLib -PathType Leaf)) { throw "Missing $prefix runtime library: $runtimeLib" }
    if ($runtimeLib -notin $forwarderLibs) { $forwarderLibs += $runtimeLib }
}

$forwarder = Join-Path $stage 'elish_d3d12umd.dll'
Invoke-D3D12BuildTool $lld ($linkFlavor + @('/dll', '/noentry', '/machine:arm64x', '/include:_load_config_used',
    (Join-Path $stage 'forwarder-a64.o'), (Join-Path $stage 'forwarder-ec.o')) + $forwarderLibs + @(
    ('/def:' + (Join-Path $stage 'forwarder-ec.def')), ('/defarm64native:' + (Join-Path $stage 'forwarder-a64.def')),
    ('/out:' + $forwarder), ('/implib:' + (Join-Path $stage 'forwarder.lib'))))

$files = [ordered]@{
    'elish_d3d12umd.dll' = 'ARM64X'
    'elish_d3d12umd_a64.dll' = 'ARM64'
    'elish_d3d12umd_x64.dll' = 'ARM64EC'
}
foreach ($file in $files.Keys) {
    $info = (Invoke-D3D12BuildTool $readobj @('--file-headers', '--coff-exports', (Join-Path $stage $file))) -join [Environment]::NewLine
    if ($info -notmatch ('Machine: IMAGE_FILE_MACHINE_' + $files[$file] + '\b') -or $info -notmatch 'Name: OpenAdapter12\b') {
        throw "Unexpected D3D12 machine or export in $file"
    }
    if ($files[$file] -eq 'ARM64X' -and ($info -notmatch 'ForwardedTo: elish_d3d12umd_a64\.OpenAdapter12' -or $info -notmatch 'ForwardedTo: elish_d3d12umd_x64\.OpenAdapter12')) {
        throw 'D3D12 ARM64X forwarder is missing an architecture-specific target.'
    }
}
$system32 = Join-Path $OutputDirectory 'system32'
New-Item -ItemType Directory -Path $system32 -Force | Out-Null
foreach ($file in $files.Keys) {
    Copy-Item -LiteralPath (Join-Path $stage $file) -Destination (Join-Path $system32 $file) -Force
    Write-Host "[D3D12] $file ($($files[$file])) -> $system32" -ForegroundColor Green
}

