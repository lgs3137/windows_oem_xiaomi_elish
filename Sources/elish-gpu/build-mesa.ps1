[CmdletBinding()]
param(
    [switch]$Force,
    [switch]$ForceMesaSource,
    [switch]$CleanBuildDirectories,
    [string]$OutputDirectory = '',
    [string]$MesaArchiveUrl = 'https://gitlab.freedesktop.org/mesa/mesa/-/archive/3b45ed48e81f5237e66199add1d4aaa25150e270/mesa-3b45ed48e81f5237e66199add1d4aaa25150e270.tar.gz',
    [string]$LlvmBin = $(if ($env:ELISH_LLVM_MINGW_BIN) { $env:ELISH_LLVM_MINGW_BIN } else { 'D:\Tools\llvm-mingw\bin' }),
    [string]$WdkIncludeRoot = 'C:\Program Files (x86)\Windows Kits\10\Include',
    [string]$GlslangExe = $(if ($env:ELISH_GLSLANG_EXE) { $env:ELISH_GLSLANG_EXE } elseif ($env:VULKAN_SDK -and (Test-Path (Join-Path $env:VULKAN_SDK 'Bin\glslangValidator.exe'))) { Join-Path $env:VULKAN_SDK 'Bin\glslangValidator.exe' } else { 'D:\Tools\glslang\bin\glslang.exe' }),
    [string]$Msys2Root = 'C:\msys64',
    [string]$PythonExe = 'python.exe',
    [int]$Jobs = 0,
    [ValidateSet('All', 'Turnip', 'DXVK')]
    [string[]]$Components = @('All'),
    [ValidateSet('All', 'elish_d3d11umd.dll', 'elish_d3d11umd_x64.dll', 'elish_d3d11umd_x86.dll')]
    [string]$OnlyDxvkDll = 'All'
)

# This is a Windows-native build. No WSL, Ubuntu, Linux VM, or Linux filesystem is used.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0

$componentSelection = @($Components | Select-Object -Unique)
if ($componentSelection -contains 'All') {
    $BuildTurnip = $true
    $BuildDxvk = $true
    $componentSelection = @('Turnip', 'DXVK')
}
else {
    $BuildTurnip = $componentSelection -contains 'Turnip'
    $BuildDxvk = $componentSelection -contains 'DXVK'
}
if (-not $BuildTurnip -and -not $BuildDxvk) {
    throw 'Select at least one component: -Components All, Turnip, or DXVK.'
}

$allDxvkBuilds = @(
    @{ Arch = 'arm64'; Prefix = 'aarch64-w64-mingw32'; Name = 'elish_d3d11umd'; Def = 'elish_d3d11umd.def'; ExtraLd = '' },
    @{ Arch = 'x64'; Prefix = 'x86_64-w64-mingw32'; Name = 'elish_d3d11umd_x64'; Def = 'elish_d3d11umd_x64.def'; ExtraLd = '' },
    @{ Arch = 'x86'; Prefix = 'i686-w64-mingw32'; Name = 'elish_d3d11umd_x86'; Def = 'elish_d3d11umd_x86.def'; ExtraLd = '-Wl,--kill-at' }
)
if ($OnlyDxvkDll -ne 'All') {
    if (-not $BuildDxvk -or $BuildTurnip) {
        throw '-OnlyDxvkDll requires -Components DXVK (it cannot be combined with Turnip/All).'
    }
    if ($Force) {
        throw '-OnlyDxvkDll cannot be combined with -Force; this mode preserves every unselected DXVK cache and package file.'
    }
    $selectedDxvkBuilds = @($allDxvkBuilds | Where-Object { ($_.Name + '.dll') -ieq $OnlyDxvkDll })
    if ($selectedDxvkBuilds.Count -ne 1) { throw "Unsupported DXVK DLL target: $OnlyDxvkDll" }
}
else {
    $selectedDxvkBuilds = @($allDxvkBuilds)
}
if ($ForceMesaSource -and -not $BuildTurnip) {
    throw '-ForceMesaSource requires -Components Turnip or All.'
}

function Assert-DxvkDefinitionFile {
    param(
        [Parameter(Mandatory = $true)][string]$Path,
        [Parameter(Mandatory = $true)][string]$ExpectedLibrary
    )

    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        throw "DXVK export definition file is missing: $Path"
    }

    $content = [IO.File]::ReadAllText($Path)
    if ($content -match '\\[nr]') {
        throw "DXVK export definition contains literal backslash escape text instead of real line breaks: $Path. Re-extract the source package; expected LIBRARY/EXPORTS entries on separate lines."
    }

    $lines = @($content -split "`r`n|`n|`r" | ForEach-Object { $_.Trim() } | Where-Object { $_ })
    if ($lines.Count -lt 4 -or $lines[0] -ine "LIBRARY $ExpectedLibrary") {
        throw "DXVK export definition has an invalid LIBRARY header: $Path (expected '$ExpectedLibrary')."
    }

    $exportsIndex = [Array]::IndexOf([string[]]$lines, 'EXPORTS')
    if ($exportsIndex -lt 0) {
        throw "DXVK export definition has no EXPORTS section: $Path"
    }
    $exportLines = @()
    for ($lineIndex = $exportsIndex + 1; $lineIndex -lt $lines.Count; $lineIndex++) {
        $exportLines += $lines[$lineIndex]
    }
    foreach ($requiredExport in @('OpenAdapter10_2', 'A650D11SetWsiShell')) {
        if (-not ($exportLines -icontains $requiredExport)) {
            throw "DXVK export definition '$Path' is missing required export '$requiredExport'."
        }
    }
}

# Validate every architecture up front, even for a selective DXVK build. This prevents
# a malformed x64/x86 .def file from failing only after a long compile/link sequence.
if ($BuildDxvk) {
    $dxvkDefRoot = Join-Path $PSScriptRoot 'umd-dxvk'
    foreach ($item in $allDxvkBuilds) {
        $defPath = Join-Path $dxvkDefRoot $item.Def
        Assert-DxvkDefinitionFile -Path $defPath -ExpectedLibrary ($item.Name + '.dll')
        Write-Host ("[DEF] {0} exports validated" -f $item.Arch) -ForegroundColor DarkGreen
    }
}

function Resolve-CommandPath([string]$Name) {
    $cmd = Get-Command -Name $Name -ErrorAction Stop | Select-Object -First 1
    if ($cmd.Source) { return $cmd.Source }
    if ($cmd.Path) { return $cmd.Path }
    throw "Cannot resolve executable path for '$Name'."
}

function Invoke-External {
    param(
        [Parameter(Mandatory = $true)][string]$FilePath,
        [Parameter(Mandatory = $true)][string[]]$ArgumentList,
        [Parameter(Mandatory = $true)][string]$Label,
        [string]$WorkingDirectory = ''
    )
    $oldLocation = Get-Location
    # elish (2026-12-23): native build tools (git, make, meson) report progress
    # and warnings on stderr.  With $ErrorActionPreference = 'Stop' that turns a
    # successful run into a NativeCommandError, so relax it for the call and
    # decide success purely from the exit code.
    $oldErrorAction = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        if ($WorkingDirectory) { Set-Location -LiteralPath $WorkingDirectory }
        Write-Host ("[RUN] {0}" -f $Label) -ForegroundColor DarkCyan
        & $FilePath @ArgumentList 2>&1 | ForEach-Object { Write-Host $_ }
        $exitCode = $LASTEXITCODE
    }
    finally {
        Set-Location -LiteralPath $oldLocation.Path
        $ErrorActionPreference = $oldErrorAction
    }
    if ($null -eq $exitCode -or $exitCode -ne 0) {
        throw "$Label failed (exit code $exitCode)."
    }
}

function ConvertTo-MesonLiteral([string]$Value) {
    $s = $Value.Replace('\', '/').Replace("'", "\'")
    return "'$s'"
}

function Copy-OverlayTree([string]$Source, [string]$Destination, [string]$ManifestPath) {
    if (-not (Test-Path -LiteralPath $Source -PathType Container)) {
        throw "Elish Mesa overlay not found: $Source"
    }

    $sourceRoot = [IO.Path]::GetFullPath($Source).TrimEnd('\')
    $destinationRoot = [IO.Path]::GetFullPath($Destination)
    $currentFiles = @(Get-ChildItem -LiteralPath $sourceRoot -File -Recurse | ForEach-Object {
        $_.FullName.Substring($sourceRoot.Length).TrimStart([char[]]@('\', '/')).Replace('\', '/')
    } | Sort-Object -Unique)

    # Remove only files that belonged to the previous overlay but no longer exist
    # in the current overlay. Never clean or recreate the upstream Mesa source tree.
    if (Test-Path -LiteralPath $ManifestPath -PathType Leaf) {
        foreach ($oldRelative in @(Get-Content -LiteralPath $ManifestPath -ErrorAction Stop)) {
            $oldRelative = $oldRelative.Trim()
            if (-not $oldRelative -or $oldRelative -in $currentFiles) { continue }
            $oldPath = [IO.Path]::GetFullPath((Join-Path $destinationRoot ($oldRelative.Replace('/', [string][IO.Path]::DirectorySeparatorChar))))
            $destinationPrefix = $destinationRoot.TrimEnd('\') + [IO.Path]::DirectorySeparatorChar
            if (-not $oldPath.StartsWith($destinationPrefix, [StringComparison]::OrdinalIgnoreCase)) {
                throw "Invalid path in Elish overlay manifest: $oldRelative"
            }
            if (Test-Path -LiteralPath $oldPath -PathType Leaf) {
                Remove-Item -LiteralPath $oldPath -Force
            }
        }
    }

    foreach ($relative in $currentFiles) {
        $sourceFile = Join-Path $sourceRoot ($relative.Replace('/', [string][IO.Path]::DirectorySeparatorChar))
        $target = Join-Path $destinationRoot ($relative.Replace('/', [string][IO.Path]::DirectorySeparatorChar))
        New-Item -ItemType Directory -Path (Split-Path -Parent $target) -Force | Out-Null
        # Keep unchanged overlay files' mtimes intact so incremental Turnip/WGL
        # builds do not recompile the whole library on every -BuildMesa run.
        if (Test-Path -LiteralPath $target -PathType Leaf) {
            $srcBytes = [IO.File]::ReadAllBytes($sourceFile)
            $dstBytes = [IO.File]::ReadAllBytes($target)
            if ($srcBytes.Length -eq $dstBytes.Length) {
                $identical = $true
                for ($bi = 0; $bi -lt $srcBytes.Length; $bi++) {
                    if ($srcBytes[$bi] -ne $dstBytes[$bi]) { $identical = $false; break }
                }
                if ($identical) { continue }
            }
        }
        Copy-Item -LiteralPath $sourceFile -Destination $target -Force
    }
    [IO.File]::WriteAllLines($ManifestPath, $currentFiles, [Text.UTF8Encoding]::new($false))
}

function Find-WdkHeader([string]$Root, [string]$Name) {
    $preferred = @(
        (Join-Path $Root "um\$Name"),
        (Join-Path $Root "shared\$Name"),
        (Join-Path $Root "km\$Name")
    )
    foreach ($path in $preferred) {
        if (Test-Path -LiteralPath $path -PathType Leaf) { return (Get-Item -LiteralPath $path).FullName }
    }
    $found = Get-ChildItem -LiteralPath $Root -Recurse -File -Filter $Name -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($found) { return $found.FullName }
    throw "Required WDK header '$Name' was not found under '$Root'. Install the Windows Driver Kit user-mode headers."
}

function Write-MesonCrossFile {
    param(
        [string]$Path,
        [string]$LlvmDirectory,
        [string]$WdkDirectory,
        [string]$WdkHeaderStage,
        [string]$CpuFamily,
        [string]$Cpu,
        [string]$Prefix
    )
    $wdkStageArg = ConvertTo-MesonLiteral ('-I' + $WdkHeaderStage.Replace('\', '/'))
    $wdkUm = ConvertTo-MesonLiteral (Join-Path $WdkDirectory 'um')
    $wdkShared = ConvertTo-MesonLiteral (Join-Path $WdkDirectory 'shared')
    $wdkKm = ConvertTo-MesonLiteral (Join-Path $WdkDirectory 'km')
    $c = ConvertTo-MesonLiteral (Join-Path $LlvmDirectory ($Prefix + '-clang.exe'))
    $cpp = ConvertTo-MesonLiteral (Join-Path $LlvmDirectory ($Prefix + '-clang++.exe'))
    $windres = ConvertTo-MesonLiteral (Join-Path $LlvmDirectory ($Prefix + '-windres.exe'))
    $ar = ConvertTo-MesonLiteral (Join-Path $LlvmDirectory 'llvm-ar.exe')
    $strip = ConvertTo-MesonLiteral (Join-Path $LlvmDirectory 'llvm-strip.exe')
    $lines = @(
        '[binaries]',
        "c = $c",
        "cpp = $cpp",
        "ar = $ar",
        "strip = $strip",
        "windres = $windres",
        '',
        '[built-in options]',
        "c_link_args = ['-static']",
        "cpp_link_args = ['-static']",
        "c_args = [$wdkStageArg, '-idirafter', $wdkUm, '-idirafter', $wdkShared, '-idirafter', $wdkKm]",
        "cpp_args = [$wdkStageArg, '-idirafter', $wdkUm, '-idirafter', $wdkShared, '-idirafter', $wdkKm]",
        '',
        '[host_machine]',
        "system = 'windows'",
        "cpu_family = '$CpuFamily'",
        "cpu = '$Cpu'",
        "endian = 'little'",
        '',
        '[properties]',
        'needs_exe_wrapper = true',
        ''
    )
    [IO.File]::WriteAllLines($Path, $lines, [Text.Encoding]::ASCII)
}

function Build-TurnipArchitecture {
    param([string]$Architecture, [string]$CrossFileName, [string]$Target)
    $buildDirectory = Join-Path $outDirectory ("turnip27-" + $Architecture)
    $crossFile = Join-Path $crossDirectory $CrossFileName
    $mesonCoreData = Join-Path $buildDirectory 'meson-private\coredata.dat'
    $mesonBuildNinja = Join-Path $buildDirectory 'build.ninja'
    $hasValidMesonState = (Test-Path -LiteralPath $mesonCoreData -PathType Leaf) -and
                          (Test-Path -LiteralPath $mesonBuildNinja -PathType Leaf)
    $setupArgs = @('setup')
    if (Test-Path -LiteralPath $buildDirectory) {
        if ($hasValidMesonState) {
            # Meson 1.12+ requires the source dir even with --reconfigure.
            $setupArgs += @('--reconfigure', $buildDirectory, $mesaSource)
        }
        else {
            Write-Warning "Existing Turnip build directory is not a valid Meson build tree; replacing it: $buildDirectory"
            Remove-Item -LiteralPath $buildDirectory -Recurse -Force
            $setupArgs += @($buildDirectory, $mesaSource)
        }
    }
    else {
        $setupArgs += @($buildDirectory, $mesaSource)
    }
    $setupArgs += @(
        '--cross-file', $crossFile,
        '--buildtype=release', '--strip',
        '-Dplatforms=windows', '-Dshader-cache=enabled',
        '-Dgallium-drivers=', '-Dvulkan-drivers=freedreno',
        '-Dopengl=false', '-Dgles1=disabled', '-Dgles2=disabled',
        '-Degl=disabled', '-Dglx=disabled', '-Dllvm=disabled',
        '-Dzstd=disabled', '-Dzlib=enabled', '-Dfreedreno-kmds=msm',
        '-Dbuild-tests=false', '-Dzlib:default_library=static'
    )
    Invoke-External -FilePath $mesonExe -ArgumentList $setupArgs -Label "Meson configure Turnip $Architecture"
    Invoke-External -FilePath $ninjaExe -ArgumentList @('-C', $buildDirectory, "-j$Jobs", $Target) -Label "Build Turnip ICD $Architecture"
    $output = Join-Path $buildDirectory ($Target -replace '/', '\')
    if (-not (Test-Path -LiteralPath $output -PathType Leaf) -or (Get-Item -LiteralPath $output).Length -eq 0) {
        throw "Turnip output missing or empty: $output"
    }
}

function Build-ZinkWglArchitecture {
    param([string]$Architecture, [string]$CrossFileName, [string]$DllName)
    $buildDirectory = Join-Path $outDirectory ("wgl27-" + $Architecture)
    $crossFile = Join-Path $crossDirectory $CrossFileName
    $mesonCoreData = Join-Path $buildDirectory 'meson-private\coredata.dat'
    $mesonBuildNinja = Join-Path $buildDirectory 'build.ninja'
    $hasValidMesonState = (Test-Path -LiteralPath $mesonCoreData -PathType Leaf) -and
                          (Test-Path -LiteralPath $mesonBuildNinja -PathType Leaf)
    $setupArgs = @('setup')
    if (Test-Path -LiteralPath $buildDirectory) {
        if ($hasValidMesonState) {
            $setupArgs += @('--reconfigure', $buildDirectory, $mesaSource)
        }
        else {
            Write-Warning "Existing Zink WGL build directory is not a valid Meson build tree; replacing it: $buildDirectory"
            Remove-Item -LiteralPath $buildDirectory -Recurse -Force
            $setupArgs += @($buildDirectory, $mesaSource)
        }
    }
    else {
        $setupArgs += @($buildDirectory, $mesaSource)
    }
    $setupArgs += @(
        '--cross-file', $crossFile,
        '--buildtype=release', '--strip',
        '-Dplatforms=windows', '-Dshader-cache=enabled',
        '-Dgallium-drivers=zink', '-Dvulkan-drivers=freedreno',
        '-Dopengl=true', '-Dgles1=disabled', '-Dgles2=disabled',
        '-Degl=disabled', '-Dglx=disabled', '-Dllvm=disabled',
        '-Dzstd=disabled', '-Dzlib=enabled', '-Dfreedreno-kmds=msm',
        '-Dbuild-tests=false', '-Dzlib:default_library=static',
        ('-Dgallium-wgl-dll-name=' + $DllName), '-Dshared-glapi=enabled'
    )
    Invoke-External -FilePath $mesonExe -ArgumentList $setupArgs -Label "Meson configure Zink WGL $Architecture"
    $target = "src/gallium/targets/wgl/$DllName.dll"
    Invoke-External -FilePath $ninjaExe -ArgumentList @('-C', $buildDirectory, "-j$Jobs", $target) -Label "Build Zink WGL OpenGL ICD $Architecture"
    $output = Join-Path $buildDirectory ($target -replace '/', '\')
    if (-not (Test-Path -LiteralPath $output -PathType Leaf) -or (Get-Item -LiteralPath $output).Length -eq 0) {
        throw "Zink WGL output missing or empty: $output"
    }
}

function Build-OpenGlDispatcher {
    $dispatchDirectory = Join-Path $outDirectory 'wgl-dispatch'
    New-Item -ItemType Directory -Path $dispatchDirectory -Force | Out-Null
    $dispatchSource = Join-Path $mesaOverlay 'src\gallium\targets\wgl'
    $cFile = Join-Path $dispatchSource 'elish_a650_ogl_dispatch.c'
    $defFile = Join-Path $dispatchSource 'elish_a650_ogl_dispatch.def'
    $rcTemplate = [IO.File]::ReadAllText((Join-Path $dispatchSource 'elish_a650_ogl_dispatch.rc.in'))
    $a64Clang = Join-Path $llvmBin 'aarch64-w64-mingw32-clang.exe'
    $a64Windres = Join-Path $llvmBin 'aarch64-w64-mingw32-windres.exe'
    $x86Clang = Join-Path $llvmBin 'i686-w64-mingw32-clang.exe'
    $x86Windres = Join-Path $llvmBin 'i686-w64-mingw32-windres.exe'
    foreach ($entry in @(
        @{ Arch = 'arm64x'; Dll = 'elish_a650_ogl.dll'; Clang = $a64Clang; Windres = $a64Windres },
        @{ Arch = 'x86'; Dll = 'elish_a650_ogl_x86.dll'; Clang = $x86Clang; Windres = $x86Windres }
    )) {
        $rcPath = Join-Path $dispatchDirectory ($entry.Dll + '.rc')
        $resPath = Join-Path $dispatchDirectory ($entry.Dll + '.res')
        $outPath = Join-Path $dispatchDirectory $entry.Dll
        [IO.File]::WriteAllText($rcPath, $rcTemplate.Replace('@ICD_FILENAME@', $entry.Dll), [Text.UTF8Encoding]::new($false))
        Invoke-External -FilePath $entry.Windres -ArgumentList @('-O', 'res', '-i', $rcPath, '-o', $resPath) -Label "Resource Zink OpenGL dispatcher $($entry.Arch)"
        $common = @('-std=c11', '-Oz', '-Wall', '-Wextra', '-Wpedantic', '-Werror', '-Wframe-larger-than=2047',
                    '-shared', '-nostdlib', '-s', '-Wl,--gc-sections')
        if ($entry.Arch -eq 'arm64x') {
            $linkArgs = $common + @('-marm64x', '-Wl,--entry,DispatchEntry', $cFile, $defFile, $resPath,
                                    '-ladvapi32', '-lkernel32', '-lmingw32', '-lmingwex', '-o', $outPath)
        }
        else {
            $linkArgs = $common + @('-Wl,--kill-at,--enable-stdcall-fixup,--entry,_DispatchEntry@12', $cFile, $defFile, $resPath,
                                    '-ladvapi32', '-lkernel32', '-lmingw32', '-lmingwex', '-o', $outPath)
        }
        Invoke-External -FilePath $entry.Clang -ArgumentList $linkArgs -Label "Build Zink OpenGL dispatcher $($entry.Arch)"
        if (-not (Test-Path -LiteralPath $outPath -PathType Leaf) -or (Get-Item -LiteralPath $outPath).Length -eq 0) {
            throw "OpenGL dispatcher output missing or empty: $outPath"
        }
    }
}

# Require a Windows PowerShell host. This script intentionally does not have a WSL/Linux path.
if ([Environment]::OSVersion.Platform -ne [PlatformID]::Win32NT) {
    throw 'build-mesa.ps1 must run in Windows PowerShell 5.1+ or PowerShell 7+ on Windows. WSL/Linux is not supported.'
}
if ($PSVersionTable.PSVersion -lt [version]'5.1') {
    throw 'PowerShell 5.1 or newer is required.'
}
if (-not [Environment]::Is64BitOperatingSystem -or -not [Environment]::Is64BitProcess) {
    throw 'Run this build from a 64-bit PowerShell process on 64-bit Windows.'
}

# Resolve the project and output paths.
$gpuRoot = (Resolve-Path -LiteralPath $PSScriptRoot).Path
$repoRoot = Split-Path -Parent (Split-Path -Parent $gpuRoot)
$outDirectory = Join-Path $gpuRoot 'out'
$mesaSourceRoot = Join-Path $outDirectory 'mesa-source'
$downloadsDirectory = Join-Path $outDirectory 'downloads'
$manifestsDirectory = Join-Path $outDirectory 'manifests'
$MesaCommit = '3b45ed48e81f5237e66199add1d4aaa25150e270'
$MesaArchiveSha256 = '9d6fd39841a610c7687d94acca8e252d86438051f10530e8608f3d2487a3dc58'
$mesaSource = Join-Path $mesaSourceRoot ('mesa-' + $MesaCommit)
$mesaOverlay = Join-Path $gpuRoot 'mesa-overlay'
$dxvkUmd = Join-Path $gpuRoot 'umd-dxvk'
$dxvkSource = Join-Path $outDirectory 'dxvk-source'
$crossDirectory = Join-Path $outDirectory 'crossfiles'
$hostTools = Join-Path $outDirectory 'host-tools'
$wdkHeaderStage = Join-Path $outDirectory 'wdk-headers'

if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $OutputDirectory = Join-Path $repoRoot 'Platform\Drivers\16_elish-gpu'
}
New-Item -ItemType Directory -Path $OutputDirectory, $mesaSourceRoot, $outDirectory, $dxvkSource, $downloadsDirectory, $manifestsDirectory, $crossDirectory, $hostTools, $wdkHeaderStage -Force | Out-Null
$OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory)

if ($BuildDxvk) {
    $dxvkBuildInputs = @(
        (Join-Path $gpuRoot 'dxvk-overlay\include\winddk\winddk_compat.h'),
        (Join-Path $gpuRoot 'dxvk-overlay\thirdparty\gen_dxvk_version.py'),
        (Join-Path $gpuRoot 'dxvk-overlay\thirdparty\triton\triton.h'),
        (Join-Path $gpuRoot 'dxvk-overlay\thirdparty\triton\tritonDDI.c'),
        (Join-Path $gpuRoot 'dxvk-overlay\thirdparty\triton\tritonBlitShaders.h')
    )
    $missingDxvkInputs = @($dxvkBuildInputs | Where-Object { -not (Test-Path -LiteralPath $_ -PathType Leaf) })
    if ($missingDxvkInputs.Count -gt 0) {
        throw "DXVK Elish build inputs are incomplete. Missing: $($missingDxvkInputs -join ', ')"
    }
}

# Discover native Windows toolchain executables. Add both the base Python directory and
# sysconfig's Scripts directory before resolving meson.exe/ninja.exe (pip --user installs
# place these launchers under the per-user Scripts directory, which is often not on PATH).
try {
    $pythonPath = Resolve-CommandPath $PythonExe
    $pythonProbe = (& $pythonPath -c "import sys; print(sys.executable)").Trim()
    if ($LASTEXITCODE -ne 0 -or -not $pythonProbe) { throw "'$pythonPath' is not a working Python interpreter." }
    $pythonPath = $pythonProbe
}
catch {
    if ($PythonExe -ne 'python.exe') { throw }
    $pyLauncher = Resolve-CommandPath 'py.exe'
    $pythonPath = (& $pyLauncher -3 -c "import sys; print(sys.executable)").Trim()
    if ($LASTEXITCODE -ne 0 -or -not $pythonPath -or -not (Test-Path -LiteralPath $pythonPath -PathType Leaf)) {
        throw 'Python 3 was not found. Install Python 3.11+ x64 or pass -PythonExe with the full python.exe path.'
    }
}
$pythonDirectory = Split-Path -Parent $pythonPath
$pythonScriptsOutput = @(& $pythonPath -c "import os, site, sysconfig; p=[sysconfig.get_path('scripts'), os.path.join(site.getuserbase(), 'Scripts')]; p += [sysconfig.get_path('scripts', scheme='nt_user')] if 'nt_user' in sysconfig.get_scheme_names() else []; print('\n'.join(dict.fromkeys(os.path.abspath(x) for x in p if x)))")
if ($LASTEXITCODE -ne 0 -or $pythonScriptsOutput.Count -eq 0) {
    throw "Unable to determine the Python Scripts directories using '$pythonPath'."
}
$pythonScriptsDirs = @($pythonScriptsOutput | ForEach-Object { $_.Trim() } | Where-Object { $_ } | Select-Object -Unique)
$env:PATH = "$pythonDirectory;$($pythonScriptsDirs -join ';');$env:PATH"
$mesonExe = $null
$ninjaExe = $null
$gitExe = $null
if ($BuildTurnip) {
    $mesonExe = Resolve-CommandPath 'meson.exe'
    $ninjaExe = Resolve-CommandPath 'ninja.exe'
}
if ($BuildDxvk) {
    $gitExe = Resolve-CommandPath 'git.exe'
}

# IMPORTANT: Prefer the Windows inbox bsdtar (C:\Windows\System32\tar.exe).
# MSYS2 ships GNU tar at usr\bin\tar.exe which treats "D:" in "-C D:\..." as a
# remote host and fails with "Cannot connect to D: resolve failed". Resolve-
# CommandPath is unsafe here because MSYS2 or user PATH entries may shadow it.
$windowsTarExe = Join-Path $env:SystemRoot 'System32\tar.exe'
# The tar path is resolved once, but existence is required only when the Mesa
# source tree is absent and an actual extraction is necessary.
$tarExe = $windowsTarExe

$pythonVersionText = (& $pythonPath -c "import sys; print('%d.%d' % sys.version_info[:2])").Trim()
if ($LASTEXITCODE -ne 0) { throw "Unable to query Python version from '$pythonPath'." }
try { $pythonVersion = [version]$pythonVersionText } catch { throw "Unexpected Python version response: '$pythonVersionText'." }
if ($pythonVersion -lt [version]'3.11') {
    throw "Python 3.11 or newer is required; found '$pythonVersionText' at '$pythonPath'."
}
if ($BuildTurnip) {
    & $pythonPath -c "import mako, yaml, packaging, ply, mesonbuild"
    if ($LASTEXITCODE -ne 0) {
        throw 'Required Turnip Python packages are missing. Run: py -3 -m pip install --upgrade meson ninja mako pyyaml packaging ply'
    }
}

$llvmBinSource = if ($PSBoundParameters.ContainsKey('LlvmBin')) {
    '-LlvmBin command-line parameter'
} elseif (-not [string]::IsNullOrWhiteSpace($env:ELISH_LLVM_MINGW_BIN)) {
    'ELISH_LLVM_MINGW_BIN environment variable'
} else {
    'default D:\Tools\llvm-mingw\bin'
}
if ([string]::IsNullOrWhiteSpace($LlvmBin) -or (Split-Path -Path $LlvmBin -Leaf) -match '^-') {
    throw "Invalid llvm-mingw path '$LlvmBin' (source: $llvmBinSource). A command-line switch appears to have been passed as a directory. Check PowerShell parameter forwarding; do not change PATH to work around this error."
}
$llvmBin = [IO.Path]::GetFullPath($LlvmBin)
$glslangSource = [IO.Path]::GetFullPath($GlslangExe)
$glslangDirectory = Split-Path -Parent $glslangSource
$msysRoot = [IO.Path]::GetFullPath($Msys2Root)
$msysUsrBin = Join-Path $msysRoot 'usr\bin'
$makeExe = Join-Path $msysUsrBin 'make.exe'
$cygpathExe = Join-Path $msysUsrBin 'cygpath.exe'

if (-not (Test-Path -LiteralPath $llvmBin -PathType Container)) { throw "llvm-mingw bin directory not found: $llvmBin. Install the Windows x86_64 host release and pass -LlvmBin." }
if (-not (Test-Path -LiteralPath $glslangSource -PathType Leaf)) { throw "glslangValidator.exe not found: $glslangSource. Install the Windows glslang binary and pass -GlslangExe." }
$requiredLlvmTools = @('llvm-ar.exe', 'llvm-strip.exe')
$requiredCompilerPrefixes = @()
if ($BuildTurnip) {
    $requiredCompilerPrefixes += @('aarch64-w64-mingw32', 'x86_64-w64-mingw32', 'i686-w64-mingw32')
}
if ($BuildDxvk) {
    $requiredCompilerPrefixes += @($selectedDxvkBuilds | ForEach-Object { $_.Prefix })
}
foreach ($prefix in @($requiredCompilerPrefixes | Select-Object -Unique)) {
    $requiredLlvmTools += @("$prefix-clang.exe", "$prefix-clang++.exe", "$prefix-windres.exe")
}
foreach ($required in @($requiredLlvmTools | Select-Object -Unique)) {
    if (-not (Test-Path -LiteralPath (Join-Path $llvmBin $required) -PathType Leaf)) { throw "Required llvm-mingw tool missing: $(Join-Path $llvmBin $required)" }
}
$requiredMsysTools = @()
if ($BuildTurnip) { $requiredMsysTools += @('awk.exe', 'sed.exe', 'head.exe', 'cp.exe', 'mkdir.exe', 'rm.exe') }
if ($BuildDxvk) { $requiredMsysTools += @('make.exe', 'sh.exe', 'cygpath.exe', 'head.exe', 'cp.exe', 'mkdir.exe', 'rm.exe') }
foreach ($required in @($requiredMsysTools | Select-Object -Unique)) {
    if (-not (Test-Path -LiteralPath (Join-Path $msysUsrBin $required) -PathType Leaf)) {
        throw "MSYS2 native Windows tool missing: $(Join-Path $msysUsrBin $required). For Turnip install gawk/sed/coreutils; for DXVK install make/bash/coreutils."
    }
}

$wdkVersion = Get-ChildItem -LiteralPath $WdkIncludeRoot -Directory -ErrorAction Stop |
    Where-Object { $_.Name -match '^10\.0\.' } |
    Sort-Object { [version]$_.Name } -Descending |
    Where-Object {
        (Test-Path -LiteralPath (Join-Path $_.FullName 'um')) -and
        (Test-Path -LiteralPath (Join-Path $_.FullName 'shared')) -and
        (Test-Path -LiteralPath (Join-Path $_.FullName 'km'))
    } | Select-Object -First 1
if (-not $wdkVersion) { throw "WDK Include version with um/shared/km was not found under '$WdkIncludeRoot'. Install Windows 11 WDK." }
$wdkInclude = $wdkVersion.FullName
foreach ($header in @('d3dkmthk.h', 'd3dkmdt.h', 'd3dukmdt.h')) { [void](Find-WdkHeader $wdkInclude $header) }

# Make all Windows-native tools available to Meson/Ninja and the MSYS2 make process.
$env:PATH = "$llvmBin;$msysUsrBin;$hostTools;$glslangDirectory;$pythonDirectory;$($pythonScriptsDirs -join ';');$env:PATH"
$env:PYTHONUTF8 = '1'
$env:PYTHONIOENCODING = 'utf-8'
$env:GIT_CONFIG_COUNT = '0'
$env:MSYSTEM = 'MSYS'
$env:MSYS2_PATH_TYPE = 'inherit'
if ($BuildDxvk) { $env:SHELL = '/usr/bin/sh.exe' }
$env:CCACHE_DISABLE = '1'
if ($Jobs -le 0) {
    $Jobs = [Math]::Max(1, [Environment]::ProcessorCount)
}

Write-Host ("=== Elish GPU: Windows-native build components: {0} ===" -f ($componentSelection -join ', ')) -ForegroundColor Cyan
Write-Host "Windows host       : $([Environment]::OSVersion.VersionString)"
Write-Host "Python             : $pythonPath"
if ($BuildTurnip) { Write-Host "Meson              : $mesonExe"; Write-Host "Ninja              : $ninjaExe" }
Write-Host "llvm-mingw         : $llvmBin (source: $llvmBinSource)"
Write-Host "glslangValidator   : $glslangSource"
Write-Host "Windows tar (first extraction only): $tarExe"
if ($BuildDxvk) { Write-Host "MSYS2 GNU Make     : $makeExe (native Windows executable; no WSL)" }
Write-Host "WDK headers        : $($wdkVersion.Name)"
Write-Host "Parallel jobs      : $Jobs"
Write-Host "Output             : $OutputDirectory"

# Copy/rename glslang to a predictable native Windows path used by Meson and GNU Make.
$glslangStaged = Join-Path $hostTools 'glslangValidator.exe'
if (-not ([IO.Path]::GetFullPath($glslangSource).Equals([IO.Path]::GetFullPath($glslangStaged), [StringComparison]::OrdinalIgnoreCase))) {
    Copy-Item -LiteralPath $glslangSource -Destination $glslangStaged -Force
}

# In component mode, invalidate only artifacts that are about to be rebuilt.
# A failed DXVK-only build must not erase the already-built Turnip ICDs, and vice versa.
$turnipPayload = @(
    'system32\vulkan_freedreno.dll', 'system32\vulkan_freedreno_x64.dll', 'syswow64\vulkan_freedreno_x86.dll',
    'system32\freedreno_icd.aarch64.json', 'system32\freedreno_icd.x64.json', 'syswow64\freedreno_icd.x86.json',
    'system32\elish_a650_ogl.dll', 'system32\elish_a650_ogl_zink.dll',
    'syswow64\elish_a650_ogl_x86.dll', 'syswow64\elish_a650_ogl_zink_x86.dll'
)
$dxvkPayload = @(
    'system32\elish_d3d11umd.dll', 'system32\elish_d3d11umd_x64.dll', 'syswow64\elish_d3d11umd_x86.dll'
)
if ($BuildTurnip) {
    foreach ($relative in $turnipPayload) { Remove-Item -LiteralPath (Join-Path $OutputDirectory $relative) -Force -ErrorAction SilentlyContinue }
}
if ($BuildDxvk -and $OnlyDxvkDll -eq 'All') {
    foreach ($relative in $dxvkPayload) { Remove-Item -LiteralPath (Join-Path $OutputDirectory $relative) -Force -ErrorAction SilentlyContinue }
}
# A single-DLL update deliberately leaves the previous package copy in place until
# the new DLL has compiled and passed the non-empty output check. This is rollback-safe.

# Build caches are preserved by default for incremental -BuildMesa runs.
# They are removed only when the caller explicitly passes -CleanBuildDirectories
# (exposed as -CleanMesaBuild by Install\build-all.ps1). Source trees are never removed here.
if ($CleanBuildDirectories) {
    $cleanBuildPaths = @()
    if ($BuildTurnip) {
        $cleanBuildPaths += @(
            (Join-Path $outDirectory 'turnip27-arm64'),
            (Join-Path $outDirectory 'turnip27-x64'),
            (Join-Path $outDirectory 'turnip27-x86'),
            (Join-Path $outDirectory 'wgl27-arm64'),
            (Join-Path $outDirectory 'wgl27-x86')
        )
    }
    if ($BuildDxvk) {
        $cleanBuildPaths += @($selectedDxvkBuilds | ForEach-Object {
            Join-Path $outDirectory ("dxvk-" + $_.Arch)
        })
    }
    foreach ($cleanPath in $cleanBuildPaths) {
        if (Test-Path -LiteralPath $cleanPath) {
            Write-Host "[CLEAN] Remove selected build cache: $cleanPath" -ForegroundColor DarkYellow
            Remove-Item -LiteralPath $cleanPath -Recurse -Force
        }
    }
}

if ($Force -or $ForceMesaSource) {
    $forcePaths = @()
    $forceTurnip = $BuildTurnip -and ($Force -or $ForceMesaSource)
    $forceDxvk = $BuildDxvk -and $Force
    if ($forceTurnip) {
        $forcePaths += @(
            $mesaSource,
            (Join-Path $outDirectory 'turnip27-arm64'),
            (Join-Path $outDirectory 'turnip27-x64'),
            (Join-Path $outDirectory 'turnip27-x86'),
            (Join-Path $outDirectory 'wgl27-arm64'),
            (Join-Path $outDirectory 'wgl27-x86'),
            (Join-Path $outDirectory 'wgl-dispatch'),
            (Join-Path $manifestsDirectory 'mesa27-topaz-a650-overlay.manifest')
        )
    }
    if ($forceDxvk) {
        $forcePaths += @(
            $dxvkSource,
            (Join-Path $outDirectory 'dxvk-arm64'),
            (Join-Path $outDirectory 'dxvk-x64'),
            (Join-Path $outDirectory 'dxvk-x86'),
            (Join-Path $outDirectory 'dxvk')
        )
    }
    foreach ($path in $forcePaths) {
        if (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path -Recurse -Force }
    }
}

if ($BuildTurnip) {
    # Reuse the Mesa source tree. Only download/extract when the source directory is absent.
    # The upstream source patch marker is checked before applying any one-time Windows fixes.
    $mesaBuildFile = Join-Path $mesaSource 'meson.build'
    if (Test-Path -LiteralPath $mesaBuildFile -PathType Leaf) {
        Write-Host "Mesa source already exists: $mesaSource (no extraction)" -ForegroundColor DarkGray
    }
    else {
        # A missing source tree is a fresh upstream checkout; discard only the old
        # overlay ownership list so it cannot remove unrelated upstream files.
        Remove-Item -LiteralPath (Join-Path $manifestsDirectory 'mesa27-topaz-a650-overlay.manifest') -Force -ErrorAction SilentlyContinue
        if (-not (Test-Path -LiteralPath $windowsTarExe -PathType Leaf)) {
            throw "Windows inbox tar.exe was not found at '$windowsTarExe'. This build intentionally refuses PATH fallback so MSYS2 GNU tar cannot be selected accidentally. Repair/enable the Windows tar.exe component before the first Mesa extraction."
        }
        $archive = Join-Path $downloadsDirectory ("mesa-$MesaCommit.tar.gz")
        if (-not (Test-Path -LiteralPath $archive -PathType Leaf) -or (Get-Item -LiteralPath $archive).Length -eq 0) {
            Write-Host "Downloading Mesa 27 commit ${MesaCommit}: $MesaArchiveUrl" -ForegroundColor Cyan
            $partial = "$archive.part"
            Remove-Item -LiteralPath $partial -Force -ErrorAction SilentlyContinue
            Invoke-WebRequest -Uri $MesaArchiveUrl -OutFile $partial -UseBasicParsing
            if (-not (Test-Path -LiteralPath $partial) -or (Get-Item -LiteralPath $partial).Length -lt 1MB) { throw 'Mesa 27 source download appears incomplete.' }
            Move-Item -LiteralPath $partial -Destination $archive -Force
        }
        $actualHash = (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($actualHash -ne $MesaArchiveSha256) {
            throw "Mesa 27 archive SHA256 mismatch. Expected $MesaArchiveSha256, got $actualHash. Remove '$archive' and download again."
        }
        $extractDirectory = Join-Path $outDirectory ('.extract-mesa-' + [Guid]::NewGuid().ToString('N'))
        New-Item -ItemType Directory -Path $extractDirectory -Force | Out-Null
        try {
            Invoke-External -FilePath $tarExe -ArgumentList @('-xzf', $archive, '-C', $extractDirectory) -Label 'Extract pinned Mesa 27 source'
            $extractedRoot = Join-Path $extractDirectory ("mesa-$MesaCommit")
            if (-not (Test-Path -LiteralPath (Join-Path $extractedRoot 'meson.build'))) { throw "Mesa archive does not contain mesa-$MesaCommit/meson.build: $archive" }
            if (Test-Path -LiteralPath $mesaSource) { Remove-Item -LiteralPath $mesaSource -Recurse -Force }
            Move-Item -LiteralPath $extractedRoot -Destination $mesaSource
        }
        finally {
            Remove-Item -LiteralPath $extractDirectory -Recurse -Force -ErrorAction SilentlyContinue
        }
    }

    # This patcher is the Elish-adapted MatePad Mesa 27 FD_WDDM patchset. It installs
    # fd_wddm.c + POSIX shims, Win32 WSI/ICD hooks, Windows cache/sync source selection,
    # A650 names, Elish WSI shell ABI checks, and the 3-gap correctness fixes.
    $mesaPatchMarker = Join-Path $manifestsDirectory 'mesa27-topaz-a650-patched.marker'
    $mesaPatchMarkerValue = "ELISH_MESA27_FD_WDDM=$MesaCommit;A650;3arch;wsi108;submit3;bo-syncobj-pin;mingw-uapi-ntstatus;timeout-regex-idempotent;asm-header-guard;dwm-pnp-icd;present-fence;fullscreen-bind-present;zink-wgl-fd-wddm"
    if (-not (Test-Path -LiteralPath $mesaPatchMarker -PathType Leaf) -or
        (Get-Content -LiteralPath $mesaPatchMarker -Raw).Trim() -ne $mesaPatchMarkerValue) {
        Remove-Item -LiteralPath $mesaPatchMarker -Force -ErrorAction SilentlyContinue
    }

    # Overlay contains the UMI/Pipa Topaz FD_WDDM transport headers and private
    # compatibility headers. It replaces the old direct tu_knl_wddm backend.
    Copy-OverlayTree -Source $mesaOverlay -Destination $mesaSource -ManifestPath (Join-Path $manifestsDirectory 'mesa27-topaz-a650-overlay.manifest')
    Copy-Item -LiteralPath (Join-Path $gpuRoot 'a650_log_path.h') -Destination (Join-Path $mesaSource 'src\gallium\frontends\d3d10umd\a650_log_path.h') -Force
    Invoke-External -FilePath $pythonPath -ArgumentList @((Join-Path $gpuRoot 'turnip-overlay\apply_elish_mesa27.py'), $mesaSource) -Label 'Apply Elish Mesa 27 Topaz FD_WDDM overlay'
    Invoke-External -FilePath $pythonPath -ArgumentList @((Join-Path $gpuRoot 'turnip-overlay\patch_elish_wddm_3gap.py'), $mesaSource) -Label 'Apply Elish WDDM 3-gap patchset'
    [IO.File]::WriteAllText($mesaPatchMarker, $mesaPatchMarkerValue + "`r`n", [Text.UTF8Encoding]::new($false))

    # Stage only the required public WDK headers under out; never write generated
    # or machine-specific headers into the Mesa source checkout.
    New-Item -ItemType Directory -Path $wdkHeaderStage -Force | Out-Null
    foreach ($header in @('d3dkmthk.h', 'd3dkmdt.h', 'd3dukmdt.h')) {
        Copy-Item -LiteralPath (Find-WdkHeader $wdkInclude $header) -Destination (Join-Path $wdkHeaderStage $header) -Force
    }
    Remove-Item -LiteralPath (Join-Path $wdkHeaderStage 'winapifamily.h') -Force -ErrorAction SilentlyContinue

    # Generate architecture-specific native Windows Meson cross files.
    Write-MesonCrossFile -Path (Join-Path $crossDirectory 'elish-arm64.ini') -LlvmDirectory $llvmBin -WdkDirectory $wdkInclude -WdkHeaderStage $wdkHeaderStage -CpuFamily 'aarch64' -Cpu 'armv8' -Prefix 'aarch64-w64-mingw32'
    Write-MesonCrossFile -Path (Join-Path $crossDirectory 'elish-x64.ini') -LlvmDirectory $llvmBin -WdkDirectory $wdkInclude -WdkHeaderStage $wdkHeaderStage -CpuFamily 'x86_64' -Cpu 'x86_64' -Prefix 'x86_64-w64-mingw32'
    Write-MesonCrossFile -Path (Join-Path $crossDirectory 'elish-x86.ini') -LlvmDirectory $llvmBin -WdkDirectory $wdkInclude -WdkHeaderStage $wdkHeaderStage -CpuFamily 'x86' -Cpu 'i686' -Prefix 'i686-w64-mingw32'

    # Build Mesa Turnip ICD for all supported process architectures.
    Build-TurnipArchitecture -Architecture 'arm64' -CrossFileName 'elish-arm64.ini' -Target 'src/freedreno/vulkan/vulkan_freedreno.dll'
    Build-TurnipArchitecture -Architecture 'x64' -CrossFileName 'elish-x64.ini' -Target 'src/freedreno/vulkan/vulkan_freedreno.dll'
    Build-TurnipArchitecture -Architecture 'x86' -CrossFileName 'elish-x86.ini' -Target 'src/freedreno/vulkan/vulkan_freedreno.dll'

    # Zink OpenGL 4.6 WGL over the same Turnip/WDDM stack: ARM64 (elish_a650_ogl_zink.dll)
    # and WOW64 x86 (elish_a650_ogl_zink_x86.dll), plus the ARM64X/x86 ICD dispatchers.
    Build-ZinkWglArchitecture -Architecture 'arm64' -CrossFileName 'elish-arm64.ini' -DllName 'elish_a650_ogl_zink'
    Build-ZinkWglArchitecture -Architecture 'x86' -CrossFileName 'elish-x86.ini' -DllName 'elish_a650_ogl_zink_x86'
    Build-OpenGlDispatcher
}

if ($BuildDxvk) {
    # The upstream UMD branch stores dxbc-spirv, Vulkan/DirectX headers and
    # libdisplay-info as Git submodules. A shallow clone without --recurse-submodules
    # leaves those folders empty and makes the A650 patcher fail on dxbc_signature.h.
    if (-not (Test-Path -LiteralPath (Join-Path $dxvkSource '.git') -PathType Container)) {
        if (Test-Path -LiteralPath $dxvkSource) { Remove-Item -LiteralPath $dxvkSource -Recurse -Force }
        Invoke-External -FilePath $gitExe -ArgumentList @(
            'clone', '--depth', '1', '--recurse-submodules', '--shallow-submodules',
            '--branch', 'umd', 'https://github.com/anonymix007/dxvk.git', $dxvkSource
        ) -Label 'Clone DXVK UMD branch with recursive submodules'
    }
    else {
        # elish (2026-12-23): the network to github.com is not always reachable.
        # A failed fetch must not abort the build: the working tree already
        # carries the applied elish A650 patches, and resetting it to
        # FETCH_HEAD would throw those away.  Fetch best-effort and keep the
        # patched tree when the fetch fails.
        $fetchOk = $true
        try {
            Invoke-External -FilePath $gitExe -ArgumentList @('-C', $dxvkSource, 'fetch', '--depth', '1', 'origin', 'umd') -Label 'Fetch DXVK UMD branch'
        }
        catch {
            Write-Host ("DXVK fetch failed ({0}); keeping the already patched local tree." -f $_.Exception.Message) -ForegroundColor Yellow
            $fetchOk = $false
        }
        if ($fetchOk) {
            Invoke-External -FilePath $gitExe -ArgumentList @('-C', $dxvkSource, 'checkout', '--detach', '--force', 'FETCH_HEAD') -Label 'Reset DXVK UMD source to fetched branch'
            Invoke-External -FilePath $gitExe -ArgumentList @('-C', $dxvkSource, 'submodule', 'sync', '--recursive') -Label 'Synchronize DXVK submodule URLs'
            Invoke-External -FilePath $gitExe -ArgumentList @('-C', $dxvkSource, 'submodule', 'update', '--init', '--recursive', '--force', '--depth', '1') -Label 'Initialize/update DXVK recursive submodules'
        }
    }

    # Check all submodules needed by the DXVK Makefile before applying any source patch.
    $requiredDxvkSubmodules = @(
        'include/native/directx', 'include/vulkan', 'include/spirv',
        'subprojects/libdisplay-info', 'subprojects/dxbc-spirv'
    )
    foreach ($relative in $requiredDxvkSubmodules) {
        $path = Join-Path $dxvkSource ($relative.Replace('/', [IO.Path]::DirectorySeparatorChar))
        if (-not (Test-Path -LiteralPath $path -PathType Container)) {
            throw "DXVK submodule '$relative' is not initialized at '$path'. Re-run build with Git for Windows network access; the script uses --recurse-submodules."
        }
    }
    $requiredDxvkPatchFiles = @(
        'src/d3d11/d3d11_video.cpp', 'src/d3d11/d3d11_texture.cpp',
        'subprojects/dxbc-spirv/dxbc/dxbc_signature.h',
        'subprojects/dxbc-spirv/ir/ir_utils.cpp',
        'subprojects/dxbc-spirv/ir/ir_utils.h'
    )
    foreach ($relative in $requiredDxvkPatchFiles) {
        $path = Join-Path $dxvkSource ($relative.Replace('/', [IO.Path]::DirectorySeparatorChar))
        if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
            throw "Required DXVK source file missing after recursive submodule update: $relative. Check Git submodule status and network access."
        }
    }
    $submoduleStatus = @(& $gitExe -C $dxvkSource submodule status --recursive)
    if ($LASTEXITCODE -ne 0) { throw 'Unable to query DXVK recursive submodule status.' }
    $uninitialized = @($submoduleStatus | Where-Object { $_ -match '^[+U-]' })
    if ($uninitialized.Count -gt 0) {
        throw "DXVK recursive submodule state does not match the pinned branch commits:`n$($uninitialized -join "`n")"
    }

    Invoke-External -FilePath $pythonPath -ArgumentList @((Join-Path $dxvkUmd 'apply_dxvk_a650_base.py'), $dxvkSource) -Label 'Apply Elish A650 DXVK base patch'
    Invoke-External -FilePath $pythonPath -ArgumentList @((Join-Path $dxvkUmd 'apply_dxvk_elish_a650.py'), $dxvkSource) -Label 'Apply Elish A650 compatibility patch'

    # GNU Make is used only for the upstream DXVK Makefile; MSYS2's tools are native Windows EXEs.
    $env:PATH = "$llvmBin;$msysUsrBin;$hostTools;$glslangDirectory;$pythonDirectory;$($pythonScriptsDirs -join ';');$env:PATH"
    $env:SHELL = '/usr/bin/sh.exe'
    $wdkIncludeMsys = (& $cygpathExe -u $wdkInclude).Trim()
    if ($LASTEXITCODE -ne 0 -or [string]::IsNullOrWhiteSpace($wdkIncludeMsys)) { throw 'MSYS2 cygpath could not convert the WDK include directory.' }
    $makeUmd = Join-Path $dxvkUmd 'Makefile'
    if (-not (Test-Path -LiteralPath $makeUmd)) { throw "DXVK UMD Makefile missing: $makeUmd" }

    # f674 (2026-12-21): guard against a stale-object mix that silently changes a struct
    # layout.  The UMD Makefile must generate per-object .d files (-MMD -MP) so that a
    # header edit rebuilds exactly the objects that include it.  Without that, editing e.g.
    # dxvk-overlay/thirdparty/triton/triton.h (TRITON_DEVICE is the first member of A650D11Device)
    # left the untouched objects on the old layout: the linked driver then had the
    # A650D11Device.retired_head list pointer at two different offsets and the driver
    # crashed in a650_reap_retired_vk with an access violation.  Two checks:
    #   1) the Makefile has to ask the compiler for dependency files;
    #   2) any object file that has no .d next to it comes from a build without
    #      dependency tracking and is removed, so it can never be linked in.
    $makeText = Get-Content -LiteralPath $makeUmd -Raw
    if ($makeText -notmatch '-MMD' -or $makeText -notmatch '-MP') {
        throw ("DXVK UMD Makefile has no header dependency tracking (-MMD -MP). " +
               "Refusing to build: a header change would silently mix object files with " +
               "different struct layouts.  See Sources/elish-gpu/README.md (构建注意事项).")
    }
    foreach ($item in $selectedDxvkBuilds) {
        $objRoot = Join-Path $outDirectory ("dxvk-$($item.Arch)")
        if (Test-Path -LiteralPath $objRoot) {
            Get-ChildItem -LiteralPath $objRoot -Recurse -Filter '*.o' -File -ErrorAction SilentlyContinue |
                Where-Object { -not (Test-Path -LiteralPath ($_.FullName -replace '\.o$', '.d')) } |
                ForEach-Object {
                    Write-Host ("Removing object without dependency file (stale layout risk): " + $_.FullName)
                    Remove-Item -LiteralPath $_.FullName -Force
                }
        }
    }

    foreach ($item in $selectedDxvkBuilds) {
        $buildDirRelative = "../out/dxvk-$($item.Arch)"
        $makeArgs = @(
            "-j$Jobs",
            'SHELL=/usr/bin/sh.exe',
            "PREFIX=$($item.Prefix)",
            "BUILD_DIR=$buildDirRelative",
            'DXVK_PATH=../out/dxvk-source',
            "WDK_INC=$wdkIncludeMsys",
            "WDK_VERSION=$($wdkVersion.Name)",
            'GLSLANG=../out/host-tools/glslangValidator.exe',
            "PYTHON=$([IO.Path]::GetFileName($pythonPath))",
            "UMD_NAME=$($item.Name)",
            "DEF_FILE=$($item.Def)",
            "EXTRA_LDFLAGS=$($item.ExtraLd)"
        )
        Invoke-External -FilePath $makeExe -ArgumentList $makeArgs -Label "Build DXVK D3D11 UMD $($item.Arch)" -WorkingDirectory $dxvkUmd
        $dll = Join-Path (Join-Path $outDirectory ("dxvk-$($item.Arch)\dist")) ($item.Name + '.dll')
        if (-not (Test-Path -LiteralPath $dll -PathType Leaf) -or (Get-Item -LiteralPath $dll).Length -eq 0) { throw "DXVK UMD output missing or empty: $dll" }
        $archOut = Join-Path (Join-Path $outDirectory 'dxvk') $item.Arch
        New-Item -ItemType Directory -Path $archOut -Force | Out-Null
        Copy-Item -LiteralPath $dll -Destination (Join-Path $archOut ($item.Name + '.dll')) -Force
    }
}

# Stage only the selected component. Artifacts belonging to the other component stay intact.
$system32 = Join-Path $OutputDirectory 'system32'
$syswow64 = Join-Path $OutputDirectory 'syswow64'
New-Item -ItemType Directory -Path $system32, $syswow64 -Force | Out-Null

if ($BuildTurnip) {
    $turnipArtifacts = @(
        @{ Source = (Join-Path $outDirectory 'turnip27-arm64\src\freedreno\vulkan\vulkan_freedreno.dll'); Destination = (Join-Path $system32 'vulkan_freedreno.dll') },
        @{ Source = (Join-Path $outDirectory 'turnip27-x64\src\freedreno\vulkan\vulkan_freedreno.dll'); Destination = (Join-Path $system32 'vulkan_freedreno_x64.dll') },
        @{ Source = (Join-Path $outDirectory 'turnip27-x86\src\freedreno\vulkan\vulkan_freedreno.dll'); Destination = (Join-Path $syswow64 'vulkan_freedreno_x86.dll') },
        @{ Source = (Join-Path $outDirectory 'wgl27-arm64\src\gallium\targets\wgl\elish_a650_ogl_zink.dll'); Destination = (Join-Path $system32 'elish_a650_ogl_zink.dll') },
        @{ Source = (Join-Path $outDirectory 'wgl27-x86\src\gallium\targets\wgl\elish_a650_ogl_zink_x86.dll'); Destination = (Join-Path $syswow64 'elish_a650_ogl_zink_x86.dll') },
        @{ Source = (Join-Path $outDirectory 'wgl-dispatch\elish_a650_ogl.dll'); Destination = (Join-Path $system32 'elish_a650_ogl.dll') },
        @{ Source = (Join-Path $outDirectory 'wgl-dispatch\elish_a650_ogl_x86.dll'); Destination = (Join-Path $syswow64 'elish_a650_ogl_x86.dll') }
    )
    foreach ($artifact in $turnipArtifacts) {
        if (-not (Test-Path -LiteralPath $artifact.Source -PathType Leaf) -or (Get-Item -LiteralPath $artifact.Source).Length -eq 0) { throw "Required Turnip build output missing: $($artifact.Source)" }
        Copy-Item -LiteralPath $artifact.Source -Destination $artifact.Destination -Force
    }
    $icdArm64 = '{"file_format_version":"1.0.0","ICD":{"library_arch":"64","library_path":".\\vulkan_freedreno.dll","api_version":"1.3.0"}}'
    $icdX64 = '{"file_format_version":"1.0.0","ICD":{"library_arch":"64","library_path":".\\vulkan_freedreno_x64.dll","api_version":"1.3.0"}}'
    $icdX86 = '{"file_format_version":"1.0.0","ICD":{"library_arch":"32","library_path":".\\vulkan_freedreno_x86.dll","api_version":"1.3.0"}}'
    [IO.File]::WriteAllText((Join-Path $system32 'freedreno_icd.aarch64.json'), $icdArm64, [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText((Join-Path $system32 'freedreno_icd.x64.json'), $icdX64, [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText((Join-Path $syswow64 'freedreno_icd.x86.json'), $icdX86, [Text.UTF8Encoding]::new($false))
}

if ($BuildDxvk) {
    $allDxvkArtifacts = @(
        @{ Arch = 'arm64'; Name = 'elish_d3d11umd.dll'; Source = (Join-Path $outDirectory 'dxvk\arm64\elish_d3d11umd.dll'); Destination = (Join-Path $system32 'elish_d3d11umd.dll') },
        @{ Arch = 'x64'; Name = 'elish_d3d11umd_x64.dll'; Source = (Join-Path $outDirectory 'dxvk\x64\elish_d3d11umd_x64.dll'); Destination = (Join-Path $system32 'elish_d3d11umd_x64.dll') },
        @{ Arch = 'x86'; Name = 'elish_d3d11umd_x86.dll'; Source = (Join-Path $outDirectory 'dxvk\x86\elish_d3d11umd_x86.dll'); Destination = (Join-Path $syswow64 'elish_d3d11umd_x86.dll') }
    )
    $dxvkArtifactsToStage = if ($OnlyDxvkDll -eq 'All') { @($allDxvkArtifacts) } else { @($allDxvkArtifacts | Where-Object { $_.Name -ieq $OnlyDxvkDll }) }
    foreach ($artifact in $dxvkArtifactsToStage) {
        if (-not (Test-Path -LiteralPath $artifact.Source -PathType Leaf) -or (Get-Item -LiteralPath $artifact.Source).Length -eq 0) { throw "Required DXVK build output missing: $($artifact.Source)" }
        Copy-Item -LiteralPath $artifact.Source -Destination $artifact.Destination -Force
        Write-Host ("[STAGE] {0} -> {1}" -f $artifact.Name, $artifact.Destination) -ForegroundColor DarkGray
    }
}

# When only one component is rebuilt, reuse a complete cached build of the other
# component if its package copy is absent. This avoids unnecessary recompilation
# and only falls back to a partial package when no complete cache exists.
if (-not $BuildTurnip -and $OnlyDxvkDll -eq 'All') {
    $cachedTurnipArtifacts = @(
        @{ Source = (Join-Path $outDirectory 'turnip27-arm64\src\freedreno\vulkan\vulkan_freedreno.dll'); Destination = (Join-Path $system32 'vulkan_freedreno.dll') },
        @{ Source = (Join-Path $outDirectory 'turnip27-x64\src\freedreno\vulkan\vulkan_freedreno.dll'); Destination = (Join-Path $system32 'vulkan_freedreno_x64.dll') },
        @{ Source = (Join-Path $outDirectory 'turnip27-x86\src\freedreno\vulkan\vulkan_freedreno.dll'); Destination = (Join-Path $syswow64 'vulkan_freedreno_x86.dll') },
        @{ Source = (Join-Path $outDirectory 'wgl27-arm64\src\gallium\targets\wgl\elish_a650_ogl_zink.dll'); Destination = (Join-Path $system32 'elish_a650_ogl_zink.dll') },
        @{ Source = (Join-Path $outDirectory 'wgl27-x86\src\gallium\targets\wgl\elish_a650_ogl_zink_x86.dll'); Destination = (Join-Path $syswow64 'elish_a650_ogl_zink_x86.dll') },
        @{ Source = (Join-Path $outDirectory 'wgl-dispatch\elish_a650_ogl.dll'); Destination = (Join-Path $system32 'elish_a650_ogl.dll') },
        @{ Source = (Join-Path $outDirectory 'wgl-dispatch\elish_a650_ogl_x86.dll'); Destination = (Join-Path $syswow64 'elish_a650_ogl_x86.dll') }
    )
    $turnipCacheComplete = @($cachedTurnipArtifacts | Where-Object { -not (Test-Path -LiteralPath $_.Source -PathType Leaf) -or (Get-Item -LiteralPath $_.Source).Length -eq 0 }).Count -eq 0
    if ($turnipCacheComplete) {
        foreach ($artifact in $cachedTurnipArtifacts) {
            $destinationExists = Test-Path -LiteralPath $artifact.Destination -PathType Leaf
            if (-not $destinationExists) { Copy-Item -LiteralPath $artifact.Source -Destination $artifact.Destination -Force }
        }
        $icdArm64 = '{"file_format_version":"1.0.0","ICD":{"library_arch":"64","library_path":".\\vulkan_freedreno.dll","api_version":"1.3.0"}}'
        $icdX64 = '{"file_format_version":"1.0.0","ICD":{"library_arch":"64","library_path":".\\vulkan_freedreno_x64.dll","api_version":"1.3.0"}}'
        $icdX86 = '{"file_format_version":"1.0.0","ICD":{"library_arch":"32","library_path":".\\vulkan_freedreno_x86.dll","api_version":"1.3.0"}}'
        foreach ($entry in @(
            @{ Path = (Join-Path $system32 'freedreno_icd.aarch64.json'); Content = $icdArm64 },
            @{ Path = (Join-Path $system32 'freedreno_icd.x64.json'); Content = $icdX64 },
            @{ Path = (Join-Path $syswow64 'freedreno_icd.x86.json'); Content = $icdX86 }
        )) {
            if (-not (Test-Path -LiteralPath $entry.Path -PathType Leaf)) { [IO.File]::WriteAllText($entry.Path, $entry.Content, [Text.UTF8Encoding]::new($false)) }
        }
        Write-Host '[REUSE] Staged the existing three-architecture Turnip build cache; Turnip was not rebuilt.' -ForegroundColor DarkGray
    }
}

if (-not $BuildDxvk) {
    $cachedDxvkArtifacts = @(
        @{ Source = (Join-Path $outDirectory 'dxvk\arm64\elish_d3d11umd.dll'); Destination = (Join-Path $system32 'elish_d3d11umd.dll') },
        @{ Source = (Join-Path $outDirectory 'dxvk\x64\elish_d3d11umd_x64.dll'); Destination = (Join-Path $system32 'elish_d3d11umd_x64.dll') },
        @{ Source = (Join-Path $outDirectory 'dxvk\x86\elish_d3d11umd_x86.dll'); Destination = (Join-Path $syswow64 'elish_d3d11umd_x86.dll') }
    )
    $dxvkCacheComplete = @($cachedDxvkArtifacts | Where-Object { -not (Test-Path -LiteralPath $_.Source -PathType Leaf) -or (Get-Item -LiteralPath $_.Source).Length -eq 0 }).Count -eq 0
    if ($dxvkCacheComplete) {
        foreach ($artifact in $cachedDxvkArtifacts) {
            if (-not (Test-Path -LiteralPath $artifact.Destination -PathType Leaf)) { Copy-Item -LiteralPath $artifact.Source -Destination $artifact.Destination -Force }
        }
        Write-Host '[REUSE] Staged the existing three-architecture DXVK build cache; DXVK was not rebuilt.' -ForegroundColor DarkGray
    }
}

# Normalize all packaged ICD manifests every invocation. This prevents stale x86 paths in
# an x64 manifest from surviving a selective build or a package copied from an older tree.
if ($OnlyDxvkDll -eq 'All') {
    $icdManifestSpecs = @(
        @{ Json = (Join-Path $system32 'freedreno_icd.aarch64.json'); DllDir = $system32; Dll = 'vulkan_freedreno.dll'; Arch = '64' },
        @{ Json = (Join-Path $system32 'freedreno_icd.x64.json'); DllDir = $system32; Dll = 'vulkan_freedreno_x64.dll'; Arch = '64' },
        @{ Json = (Join-Path $syswow64 'freedreno_icd.x86.json'); DllDir = $syswow64; Dll = 'vulkan_freedreno_x86.dll'; Arch = '32' }
    )
    foreach ($spec in $icdManifestSpecs) {
        $dllPath = Join-Path $spec.DllDir $spec.Dll
        if (Test-Path -LiteralPath $dllPath -PathType Leaf) {
            $manifest = [ordered]@{
                file_format_version = '1.0.0'
                ICD = [ordered]@{
                    library_arch = $spec.Arch
                    library_path = ".\$($spec.Dll)"
                    api_version = '1.3.0'
                }
            }
            $jsonText = $manifest | ConvertTo-Json -Depth 4 -Compress
            [IO.File]::WriteAllText($spec.Json, $jsonText, [Text.UTF8Encoding]::new($false))
            $parsed = Get-Content -LiteralPath $spec.Json -Raw | ConvertFrom-Json
            if ($parsed.ICD.library_path -ne ".\$($spec.Dll)" -or $parsed.ICD.library_arch -ne $spec.Arch) {
                throw "Generated Vulkan ICD manifest has an invalid architecture/library mapping: $($spec.Json)"
            }
        }
    }
}


# Preserve metadata for a component that was not rebuilt during a selective build.
$buildInfoDirectory = Join-Path $PSScriptRoot 'out\build-info'
New-Item -ItemType Directory -Path $buildInfoDirectory -Force | Out-Null
$buildInfoPath = Join-Path $buildInfoDirectory 'GPU_BUILD_INFO.txt'
$legacyBuildInfoPath = Join-Path $OutputDirectory 'GPU_BUILD_INFO.txt'
# One-time migration: keep continuity from prior builds but stop shipping metadata in DriverStore.
if (-not (Test-Path -LiteralPath $buildInfoPath -PathType Leaf) -and (Test-Path -LiteralPath $legacyBuildInfoPath -PathType Leaf)) {
    Copy-Item -LiteralPath $legacyBuildInfoPath -Destination $buildInfoPath -Force
}
$previousInfo = @{}
if (Test-Path -LiteralPath $buildInfoPath -PathType Leaf) {
    foreach ($line in Get-Content -LiteralPath $buildInfoPath) {
        $separator = $line.IndexOf(':')
        if ($separator -gt 0) { $previousInfo[$line.Substring(0, $separator).Trim()] = $line.Substring($separator + 1).Trim() }
    }
}
$dxvkCommit = $previousInfo['DXVK commit']
if ($BuildDxvk) {
    $dxvkCommit = (& $gitExe -C $dxvkSource rev-parse HEAD).Trim()
    if ($LASTEXITCODE -ne 0 -or -not $dxvkCommit) { throw 'Unable to determine the DXVK UMD commit.' }
}
$now = [DateTime]::Now.ToString('yyyy-MM-ddTHH:mm:ssK')
$turnipBuildTime = $previousInfo['Turnip last built']
$dxvkBuildTime = $previousInfo['DXVK last built']
if ($BuildTurnip) { $turnipBuildTime = $now }
if ($BuildDxvk) { $dxvkBuildTime = $now }
$buildInfo = @(
    'GPU stack: Elish Adreno 650 DXVK D3D11 + Mesa Turnip',
    'Host build: Windows native PowerShell / Meson / Ninja / MSYS2 GNU Make',
    "glslang directory: $glslangDirectory",
    'WSL dependency: none',
    ('Mesa 27 commit: ' + $MesaCommit),
    ('Mesa 27 archive SHA256: ' + $MesaArchiveSha256),
    'Mesa source patchset: MatePad FD_WDDM + Elish A650 adaptation + WDDM 3-gap',
    'DXVK repository: https://github.com/anonymix007/dxvk.git',
    'DXVK branch: umd',
    "DXVK commit: $dxvkCommit",
    "Turnip last built: $turnipBuildTime",
    "DXVK last built: $dxvkBuildTime",
    "Last invocation components: $($componentSelection -join ', ')",
    "Last DXVK DLL selection: $OnlyDxvkDll",
    'KMD protocol: 2.0.2 (Elish A650; GMEM/UBWC opt-in)',
    'Target architectures: ARM64, x64, x86',
    "llvm-mingw bin: $llvmBin",
    "WDK headers: $($wdkVersion.Name)",
    "Build time local: $now"
)
[IO.File]::WriteAllLines($buildInfoPath, $buildInfo, [Text.UTF8Encoding]::new($false))
Remove-Item -LiteralPath $legacyBuildInfoPath -Force -ErrorAction SilentlyContinue

# Remove obsolete D3D10/Zink package layout only during a full/component package build.
# A single-DLL refresh must not clean or rewrite unrelated package files.
if ($OnlyDxvkDll -eq 'All') {
    # Remove obsolete D3D10/Zink package layout so installation cannot pick stale DLLs.
    foreach ($legacy in @('runtime', 'umd', 'vk', 'vk64')) {
        $legacyPath = Join-Path $OutputDirectory $legacy
        if (Test-Path -LiteralPath $legacyPath) { Remove-Item -LiteralPath $legacyPath -Recurse -Force }
    }
    foreach ($legacy in @('elishumd.dll', 'elishumd_x64.dll', 'elish_icd.json', 'elish_icd_x64.json')) {
        Remove-Item -LiteralPath (Join-Path $OutputDirectory $legacy) -Force -ErrorAction SilentlyContinue
    }
}

$requiredOutputs = @()
if ($BuildDxvk) {
    if ($OnlyDxvkDll -eq 'All') { $requiredOutputs += $dxvkPayload }
    else {
        $targetRelative = switch -CaseSensitive ($OnlyDxvkDll) {
            'elish_d3d11umd.dll' { 'system32\elish_d3d11umd.dll' }
            'elish_d3d11umd_x64.dll' { 'system32\elish_d3d11umd_x64.dll' }
            'elish_d3d11umd_x86.dll' { 'syswow64\elish_d3d11umd_x86.dll' }
        }
        $requiredOutputs += $targetRelative
    }
}
if ($BuildTurnip) { $requiredOutputs += $turnipPayload }
foreach ($relative in $requiredOutputs) {
    $full = Join-Path $OutputDirectory $relative
    if (-not (Test-Path -LiteralPath $full -PathType Leaf) -or (Get-Item -LiteralPath $full).Length -eq 0) { throw "GPU package output missing/empty: $full" }
}

if ($OnlyDxvkDll -ne 'All') {
    Write-Host ("Single-DLL build completed: {0}. Other DXVK DLLs, Turnip ICDs and KMD package files were reused unchanged." -f $OnlyDxvkDll) -ForegroundColor Green
}
else {
    Write-Host ("GPU component build completed: {0} (Windows native; WSL not used)." -f ($componentSelection -join ', ')) -ForegroundColor Green
}
Get-ChildItem -Path $system32, $syswow64 -File | Sort-Object FullName | ForEach-Object {
    '{0,-36} {1,12} bytes  SHA256={2}' -f $_.Name, $_.Length, (Get-FileHash $_.FullName -Algorithm SHA256).Hash
}
