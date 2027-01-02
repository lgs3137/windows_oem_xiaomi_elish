param(
    [switch]$Qcdx,
    [switch]$DisplayOnly,
    [switch]$TrEEOnly,
    [switch]$NpuOnly,
    [switch]$PowerOnly,
    [string]$CertName = "WDKTestCert Administrator",
    [ValidateSet(587,670)][int]$GpuMHz=670,
    [string[]]$Only = @(),
    [switch]$HvxOnly,
    [string]$HvxOutput,
    [switch]$Pack
)
$ErrorActionPreference='Stop'
$RepoRoot = $PSScriptRoot

# Package the current workspace payload into windows_oem_xiaomi_elish.zip:
#   Mu-elish.img
#   Mu-elish.img.sha256
#   windows_oem_xiaomi_elish\   (install-all.ps1 + Platform\*; this folder is the
#                                exact content of X:\windows_oem_xiaomi_elish)
function New-ElishReleasePackage {
    $ErrorActionPreference = 'Stop'
    $root = [IO.Path]::GetFullPath($RepoRoot).TrimEnd('\')
    $zipPath = Join-Path $root 'windows_oem_xiaomi_elish.zip'
    $image = Join-Path $root 'Mu-elish.img'
    $imageHash = Join-Path $root 'Mu-elish.img.sha256'
    $payloadName = 'windows_oem_xiaomi_elish'
    $payload = @('README.md','install-all.ps1','Platform\driver-order.txt','Platform\Drivers','Platform\Kona','Platform\QCDX','Platform\Scripts','Platform\WinPE')
    $required = @(
        'README.md',
        'Mu-elish.img',
        'install-all.ps1',
        'Platform\WinPE\auto_elish.cmd','Platform\WinPE\startnet.cmd','Platform\WinPE\fingerprint-vendor.txt',
        'Platform\WinPE\elish_ca.reg','Platform\WinPE\elish_ca_pe.reg','Platform\WinPE\stage-gptguard.cmd','Platform\WinPE\unattend.xml',
        'Platform\WinPE\state\startup.state','Platform\WinPE\state\compute.state',
        'Platform\Drivers\ElishTestDriverCert.cer'
    )
    foreach ($rel in $required) {
        if (!(Test-Path -LiteralPath (Join-Path $root $rel) -PathType Leaf)) { throw "Missing release payload file: $rel" }
    }
    foreach ($rel in $payload) {
        if (!(Test-Path -LiteralPath (Join-Path $root $rel))) { throw "Missing release payload path: $rel" }
    }
    if (Test-Path -LiteralPath $imageHash -PathType Leaf) {
        $expected = (([IO.File]::ReadAllText($imageHash)) -split '\s+')[0].Trim().ToLowerInvariant()
        $actual = (Get-FileHash -LiteralPath $image -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($expected -match '^[0-9a-f]{64}$' -and $expected -ne $actual) {
            throw "Mu-elish.img SHA-256 mismatch: sidecar $expected, actual $actual"
        }
    }
    $files = New-Object 'System.Collections.Generic.List[string]'
    $files.Add('Mu-elish.img')
    if (Test-Path -LiteralPath $imageHash -PathType Leaf) { $files.Add('Mu-elish.img.sha256') }
    foreach ($rel in $payload) {
        $full = Join-Path $root $rel
        if (Test-Path -LiteralPath $full -PathType Leaf) {
            $files.Add($rel)
        } else {
            $items = @(Get-ChildItem -LiteralPath $full -Recurse -File -Force | Where-Object { !($_.Attributes -band [IO.FileAttributes]::ReparsePoint) } | Sort-Object FullName)
            foreach ($item in $items) { $files.Add($item.FullName.Substring($root.Length + 1)) }
        }
    }
    Add-Type -AssemblyName System.IO.Compression
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $tmp = $zipPath + '.new'
    if (Test-Path -LiteralPath $tmp) { Remove-Item -LiteralPath $tmp -Force }
    $stream = [IO.File]::Open($tmp, [IO.FileMode]::Create, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
    try {
        $archive = New-Object System.IO.Compression.ZipArchive($stream, [System.IO.Compression.ZipArchiveMode]::Create, $false)
        try {
            foreach ($rel in $files) {
                $entryName = if ($rel -eq 'Mu-elish.img' -or $rel -eq 'Mu-elish.img.sha256') { $rel } else { $payloadName + '/' + ($rel -replace '\\','/') }
                [void][System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, (Join-Path $root $rel), $entryName, [System.IO.Compression.CompressionLevel]::Optimal)
            }
        } finally { $archive.Dispose() }
    } finally { $stream.Dispose() }
    Move-Item -LiteralPath $tmp -Destination $zipPath -Force
    $check = [System.IO.Compression.ZipFile]::OpenRead($zipPath)
    try {
        $names = @($check.Entries | ForEach-Object { $_.FullName })
        if ($names.Count -ne $files.Count) { throw "Release zip entry count mismatch: $($names.Count) vs $($files.Count)" }
        $dupes = @($names | Group-Object | Where-Object { $_.Count -gt 1 })
        if ($dupes.Count) { throw ('Duplicate entries in release zip: ' + (($dupes | ForEach-Object { $_.Name }) -join ', ')) }
    } finally { $check.Dispose() }
    Write-Host ("Packed {0} files -> {1} ({2:N0} bytes)" -f $names.Count, $zipPath, (Get-Item -LiteralPath $zipPath).Length) -ForegroundColor Green
}

if ($Pack) {
    if ($Qcdx -or $DisplayOnly -or $TrEEOnly -or $NpuOnly -or $PowerOnly -or $Only.Count -or $HvxOnly -or $HvxOutput) {
        throw 'Use -Pack as a separate packaging action.'
    }
    New-ElishReleasePackage
    return
}

if ($DisplayOnly -and (!$Qcdx -or $NpuOnly -or $PowerOnly -or $TrEEOnly -or $HvxOnly -or $HvxOutput -or $Only.Count)) {
    throw 'Use -DisplayOnly together with -Qcdx as a separate build action.'
}

# Reserve a single Beijing second per invocation, including parallel/partial builds.
# A four-digit year outranks older 30.x GPU packages released on the same date.
. "$RepoRoot/Sources/elish-soc/BuildWork.ps1"
$culture=[Globalization.CultureInfo]::InvariantCulture
$zone=[TimeZoneInfo]::FindSystemTimeZoneById('China Standard Time')
$clock=[Threading.Mutex]::new($false,'Global\ElishDriverVersion')
try {
    try { $null=$clock.WaitOne() } catch [Threading.AbandonedMutexException] {}
    try {
        $now=[TimeZoneInfo]::ConvertTimeFromUtc([DateTime]::UtcNow,$zone)
        # Do not let another invocation reuse this second. No clock file is required.
        Start-Sleep -Milliseconds (1001-$now.Millisecond)
    } finally { $clock.ReleaseMutex() }
} finally { $clock.Dispose() }
$BuildVersion=$now.ToString('yyyy.MMdd.HHmm.ss',$culture)
$BuildDriverVer=$now.ToString('MM/dd/yyyy',$culture)+','+$BuildVersion
Write-Host "Build DriverVer (Beijing time): $BuildDriverVer" -ForegroundColor Cyan

# Standalone HVX uses the existing QCDX signer and never replaces the display package.
function Build-ElishHvx {
    param([string]$Output,[string]$work)
    $ErrorActionPreference='Stop'
    $repo=$RepoRoot
    $src=Join-Path $repo 'Sources/elish-npu/mcdm'
    if (!$Output) { $Output=Join-Path $repo 'Sources/elish-npu/tools' }
    [IO.Directory]::CreateDirectory($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)) | Out-Null
    $dest=Join-Path (Resolve-Path -LiteralPath $Output).Path 'HVX'
    if ($HvxOutput -and (Test-Path -LiteralPath $dest)) {throw "HVX output already exists at $dest"}
    $pkg=(New-Item -ItemType Directory -Path "$work/HVX").FullName
    $cert=(Get-PfxCertificate -FilePath "$repo/Platform/Drivers/ElishTestDriverCert.cer").Thumbprint
    $cat=(Get-ChildItem 'C:/Program Files (x86)/Windows Kits/10/bin/*/x86/Inf2Cat.exe' | Sort-Object FullName -Descending | Select-Object -First 1).FullName
    $sign=Join-Path (Split-Path $cat) 'signtool.exe'
    function Invoke-HvxTool($tool,[string[]]$arguments) {
        & $tool @arguments
        if ($LASTEXITCODE) { throw "$tool failed ($LASTEXITCODE)" }
    }
    $parts=$BuildVersion.Split('.') | ForEach-Object { [int]$_ }
    @("#define HVX_VERSION $($parts -join ',')",('#define HVX_VERSION_TEXT "'+($parts -join '.')+'"')) | Set-Content "$work/version.h" -Encoding ASCII
    Invoke-HvxTool "$src/build.cmd" @($work)
    Copy-Item -LiteralPath "$work/elish-hvx.sys" -Destination $pkg
    Invoke-HvxTool $sign @('sign','/fd','SHA256','/sha1',$cert,"$pkg/elish-hvx.sys")
    Copy-Item -LiteralPath "$work/elish-hvx12.dll" -Destination $pkg
    Invoke-HvxTool $sign @('sign','/fd','SHA256','/sha1',$cert,"$pkg/elish-hvx12.dll")
    $inf=(Get-Content "$src/elish-hvx.inf" -Raw) -replace '(?m)^DriverVer=.*$',"DriverVer=$BuildDriverVer"
    $inf=$inf.TrimEnd()+[Environment]::NewLine+'; KMD SHA256 '+(Get-FileHash "$pkg/elish-hvx.sys").Hash
    $inf -replace '\r?\n',[Environment]::NewLine | Set-Content "$pkg/elish-hvx.inf" -Encoding Ascii
    Invoke-HvxTool $cat @("/driver:$pkg",'/os:Server10_arm64','/uselocaltime')
    Invoke-HvxTool $sign @('sign','/fd','SHA256','/sha1',$cert,"$pkg/elish-hvx.cat")
    Invoke-HvxTool $sign @('verify','/pa','/c',"$pkg/elish-hvx.cat","$pkg/elish-hvx.sys")
    Invoke-HvxTool $sign @('verify','/pa','/c',"$pkg/elish-hvx.cat","$pkg/elish-hvx12.dll")
    Publish-ElishPackage $pkg $dest $work
    Write-Host "Built $dest $BuildDriverVer"
}

if ($TrEEOnly) {
    if ($Qcdx -or $NpuOnly -or $PowerOnly -or $Only.Count -or $HvxOnly -or $HvxOutput) {throw 'Use -TrEEOnly separately.'}
    & "$RepoRoot/Sources/elish-soc/qctree/Build-TrEEProbe.ps1" -Profile Core -Release -DriverVer $BuildDriverVer
    return
}
if ($HvxOnly) {
    if ($Qcdx -or $NpuOnly -or $PowerOnly -or $Only.Count) { throw 'Use -HvxOnly separately.' }
    Invoke-ElishBuildWork $RepoRoot npu {param($paths) Build-ElishHvx -Output $HvxOutput -work $paths.npu}
    return
}
if ($HvxOutput) { throw 'Use -HvxOutput with -HvxOnly.' }

function Set-InfDriverVer {
    param([Parameter(Mandatory = $true)][string]$Path)
    $bytes = [IO.File]::ReadAllBytes($Path)
    $encoding = [Text.Encoding]::Default
    if ($bytes.Length -ge 3 -and $bytes[0] -eq 0xEF -and $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF) {
        $encoding = [Text.UTF8Encoding]::new($true)
    } elseif ($bytes.Length -ge 2 -and $bytes[0] -eq 0xFF -and $bytes[1] -eq 0xFE) {
        $encoding = [Text.UnicodeEncoding]::new($false, $true)
    } elseif ($bytes.Length -ge 2 -and $bytes[0] -eq 0xFE -and $bytes[1] -eq 0xFF) {
        $encoding = [Text.UnicodeEncoding]::new($true, $true)
    }
    $text = [IO.File]::ReadAllText($Path, $encoding)
    if ($text -notmatch '(?im)^\s*DriverVer\s*=') { throw "DriverVer entry not found in $Path" }
    $text = [regex]::Replace($text, '(?im)^[ \t]*DriverVer[ \t]*=.*$', 'DriverVer = '+$BuildDriverVer)
    [IO.File]::WriteAllText($Path, $text, $encoding)
}
$SourcesDir = Join-Path $RepoRoot "Sources"
$OutBase = Join-Path $RepoRoot "Platform\Drivers"

$Inf2Cat = Get-ChildItem "C:\Program Files (x86)\Windows Kits\10\bin\*\x86\inf2cat.exe" -ErrorAction SilentlyContinue |
    Sort-Object FullName -Descending | Select-Object -First 1 -ExpandProperty FullName
if (-not $Inf2Cat) { throw "inf2cat.exe not found under Windows Kits\10\bin" }

$InfVerif = Get-ChildItem "C:\Program Files (x86)\Windows Kits\10\Tools\*\x64\infverif.exe" -ErrorAction SilentlyContinue |
    Sort-Object FullName -Descending | Select-Object -First 1 -ExpandProperty FullName
if (-not $InfVerif) { throw "infverif.exe not found under Windows Kits\10\Tools" }

$MakeCat = Get-ChildItem "C:\Program Files (x86)\Windows Kits\10\bin\*\x86\makecat.exe" -ErrorAction SilentlyContinue |
    Sort-Object FullName -Descending | Select-Object -First 1 -ExpandProperty FullName
if (-not $MakeCat) {
    $MakeCat = Get-ChildItem "C:\Program Files (x86)\Windows Kits\10\bin\*\x64\makecat.exe" -ErrorAction SilentlyContinue |
        Sort-Object FullName -Descending | Select-Object -First 1 -ExpandProperty FullName
}
if (-not $MakeCat) { throw "makecat.exe not found under Windows Kits\10\bin" }

# Export signing certificate (or its root CA) to Platform\Drivers\ElishTestDriverCert.cer
New-Item -ItemType Directory -Path $OutBase -Force | Out-Null
$cert = Get-ChildItem Cert:\CurrentUser\My, Cert:\LocalMachine\My -ErrorAction SilentlyContinue |
    Where-Object { $_.Subject -like "*$CertName*" -or $_.FriendlyName -like "*$CertName*" } |
    Sort-Object NotAfter -Descending | Select-Object -First 1
if ($cert) {
    $chain = New-Object System.Security.Cryptography.X509Certificates.X509Chain
    $null = $chain.Build($cert)
    $exportCert = $cert
    if ($chain.ChainElements.Count -gt 1) {
        $exportCert = $chain.ChainElements[$chain.ChainElements.Count - 1].Certificate
    }
    $cerPath = Join-Path $OutBase "ElishTestDriverCert.cer"
    Export-Certificate -Cert $exportCert -FilePath $cerPath -Type CERT -Force | Out-Null
    Write-Host "Exported CA/Signing Cert -> $cerPath ($($exportCert.Subject))" -ForegroundColor Green
} else {
    throw "未在 CurrentUser\My 或 LocalMachine\My 中找到匹配 '$CertName' 的证书！"
}
$SignSha1 = $cert.Thumbprint
$fingerprintFullBuild=(!$Only.Count -and !$Qcdx -and !$NpuOnly -and !$PowerOnly)
$fingerprintTargets=@('elish-fingerprint','elish-fingerprint-engine','elish-fingerprint-backend')
if ($fingerprintFullBuild -or @($Only | Where-Object {$_ -in $fingerprintTargets}).Count) {
    if ($Qcdx -or $NpuOnly -or $PowerOnly) {throw 'Build fingerprint components separately from QCDX.'}
    if ($fingerprintFullBuild -or $Only -contains 'elish-fingerprint' -or $Only -contains 'elish-fingerprint-backend') {
        & "$RepoRoot/Sources/elish-fingerprint/Build-Backend.ps1"
    }
    if ($fingerprintFullBuild -or $Only -contains 'elish-fingerprint' -or $Only -contains 'elish-fingerprint-engine') {
        & "$RepoRoot/Sources/elish-fingerprint/Build-Engine.ps1" -SignSha1 $SignSha1
    }
    if ($fingerprintFullBuild -or $Only -contains 'elish-fingerprint') {
        & "$RepoRoot/Sources/elish-fingerprint/Build-Device.ps1" -SignSha1 $SignSha1 -DriverVer $BuildDriverVer
    }
    $Only=@($Only | Where-Object {$_ -notin $fingerprintTargets})
    if (!$Only.Count -and !$fingerprintFullBuild) {return}
}
function Build-ElishQcdx {
    param($paths)
    $work=$paths.qcdx
    $socWork=$paths.soc
    $npuWork=$paths.npu
    $packages = Join-Path $work 'packages'
    $target = Join-Path $RepoRoot 'Platform/QCDX'
    $tool = Join-Path (Split-Path $Inf2Cat) 'signtool.exe'
    function Sign-ElishFile($file) {
        & $tool sign /fd SHA256 /sha1 $SignSha1 $file.FullName
        if ($LASTEXITCODE -ne 0) { throw "Sign failed for $file" }
        if ((Get-AuthenticodeSignature -LiteralPath $file.FullName).SignerCertificate.Thumbprint -ne $SignSha1) { throw "Wrong signer on $file" }
    }
    $oldVersion=$env:ELISH_DRIVER_VERSION; $oldMHz=$env:ELISH_GPU_MHZ
    try {
        $env:ELISH_DRIVER_VERSION=$BuildVersion
        $env:ELISH_GPU_MHZ=$GpuMHz
        if ($NpuOnly -or $PowerOnly -or $DisplayOnly) {
            [IO.Directory]::CreateDirectory($packages) | Out-Null
            foreach ($part in Get-ChildItem -LiteralPath $target -Directory) {
                if ($PowerOnly -and $part.Name -eq 'qcpep') {continue}
                if ($NpuOnly -and $part.Name -in 'NPU','HVX') {continue}
                Copy-Item -LiteralPath $part.FullName -Destination $packages -Recurse
            }
            $mode=if ($DisplayOnly) {'--display-only'} elseif ($PowerOnly) {'--power-only'} else {'--npu-only'}
            & python -X utf8 (Join-Path $RepoRoot 'Sources/elish-soc/package.py') $work $socWork $npuWork $mode
        } else {
            & python -X utf8 (Join-Path $RepoRoot 'Sources/elish-soc/package.py') $work $socWork $npuWork
        }
        if ($LASTEXITCODE -ne 0) { throw "Build failed in $work" }
    } finally { $env:ELISH_DRIVER_VERSION=$oldVersion; $env:ELISH_GPU_MHZ=$oldMHz }
    $ver = $BuildDriverVer
    if (!$PowerOnly -and !$DisplayOnly) {
        $hvx=Join-Path $RepoRoot 'Sources/elish-npu/mcdm'
        $obj=(New-Item -ItemType Directory -Path "$npuWork/hvx").FullName
        $out=(New-Item -ItemType Directory -Path "$packages/HVX").FullName
        $parts=$ver.Split(',')[1].Split('.') | ForEach-Object { [int]$_ }
        @("#define HVX_VERSION $($parts -join ',')",('#define HVX_VERSION_TEXT "'+($parts -join '.')+'"')) | Set-Content "$obj/version.h" -Encoding ASCII
        try {
            $env:TEMP=$env:TMP=$env:TMPDIR=$npuWork
            & "$hvx/build.cmd" $obj
        } finally { $env:TEMP=$env:TMP=$env:TMPDIR=$work }
        if ($LASTEXITCODE) { throw "HVX build failed in $obj" }
        Copy-Item -LiteralPath "$obj/elish-hvx.sys","$obj/elish-hvx12.dll","$hvx/elish-hvx.inf" -Destination $out
        Sign-ElishFile (Get-Item "$out/elish-hvx12.dll")
    }
    foreach ($dir in Get-ChildItem $packages -Directory) {
        if ($DisplayOnly -and $dir.Name -ne 'GPU') {continue}
        if ($PowerOnly -and $dir.Name -ne 'qcpep') {continue}
        if ($NpuOnly -and $dir.Name -notin 'NPU','HVX') {continue}
        Write-Host "Signing $($dir.Name)"
        $drivers = @(Get-ChildItem $dir.FullName -Filter *.sys)
        if (!$drivers.Count) { throw "Missing SYS in $dir" }
        foreach ($sys in $drivers) { Sign-ElishFile $sys }
        $inf = @(Get-ChildItem $dir.FullName -Filter *.inf)
        if ($inf.Count -ne 1) { throw "Expected one INF in $dir" }
        Set-InfDriverVer $inf[0].FullName
        # PnP deduplicates identical INFs even if the catalog and SYS changed.
        if ($dir.Name -in 'GPU','NPU','HVX') {
            $digest=(Get-FileHash -LiteralPath $drivers[0].FullName).Hash
            $raw=[IO.File]::ReadAllBytes($inf[0].FullName)
            $enc=if ($raw[0] -eq 255 -and $raw[1] -eq 254) { [Text.Encoding]::Unicode } else { [Text.Encoding]::ASCII }
            [IO.File]::AppendAllText($inf[0].FullName, [Environment]::NewLine + "; elish KMD SHA256 $digest" + [Environment]::NewLine, $enc)
        }
        # Inf2Cat makes a temporary copy of the large ARM64X package.
        $oldTemp=$env:TEMP; $oldTmp=$env:TMP
        try {
            $env:TEMP=$env:TMP=(New-Item -ItemType Directory -Force "$work/temp").FullName
            & $Inf2Cat "/driver:$($dir.FullName)" /os:Server10_arm64 /uselocaltime
        } finally { $env:TEMP=$oldTemp; $env:TMP=$oldTmp }
        if ($LASTEXITCODE -ne 0) { throw "Inf2Cat failed in $dir" }
        $cat = @(Get-ChildItem $dir.FullName -Filter *.cat)
        if ($cat.Count -ne 1) { throw "Missing catalog in $dir" }
        Sign-ElishFile $cat[0]
        if ($dir.Name -eq 'HVX') { $drivers+=Get-Item "$out/elish-hvx12.dll" }
        foreach ($sys in $drivers) {
            & $tool verify /pa /c $cat[0].FullName $sys.FullName
            if ($LASTEXITCODE -ne 0) { throw "Catalog verification failed for $sys" }
        }
    }
    if (!$PowerOnly -and !$NpuOnly -and !$DisplayOnly) {
        & "$RepoRoot/Sources/elish-soc/qctree/Build-TrEEProbe.ps1" -Profile Core -Release -DriverVer $BuildDriverVer -OutputDirectory "$packages/TrEE"
    }
    foreach ($group in Get-ChildItem "$work/diagnostics" -Directory) {
        foreach ($exe in Get-ChildItem $group.FullName -Filter *.exe) { Sign-ElishFile $exe }
        $toolsOut = (New-Item -ItemType Directory -Force (Join-Path $RepoRoot "Sources/$($group.Name)/tools/bin")).FullName
        Get-ChildItem $group.FullName -File | Copy-Item -Destination $toolsOut -Force
    }
    Publish-ElishPackage $packages $target $work
    Write-Host "Published QCDX packages to $target"
}

if ($DisplayOnly -and (!$Qcdx -or $PowerOnly -or $NpuOnly)) {throw 'Use -Qcdx -DisplayOnly separately'}
if ($PowerOnly -and (!$Qcdx -or $NpuOnly)) {throw 'Use -Qcdx -PowerOnly with a production QCDX tree'}
if ($NpuOnly -and (!$Qcdx)) {throw 'Use -Qcdx -NpuOnly with a production QCDX tree'}
if ($Qcdx -and $Only.Count) { throw 'Use -Only or -Qcdx separately.' }
if ($Qcdx -or !$Only.Count -or $Only -contains 'QCDX') {
    Invoke-ElishBuildWork $RepoRoot qcdx,soc,npu {param($paths) Build-ElishQcdx $paths}
    if ($Qcdx) { return }
}
function Resign-KonaPackages {
    $konaRoot = Join-Path $RepoRoot 'Platform\Kona'
    $infFiles = @(Get-ChildItem -LiteralPath $konaRoot -Filter '*.inf' -File -Recurse -ErrorAction Stop)
    if ($infFiles.Count -eq 0) { throw "No Kona driver INF packages found under $konaRoot" }
    $packageDirs = $infFiles | Select-Object -ExpandProperty DirectoryName -Unique
    Write-Host ("=== Re-signing all Kona driver packages ({0}) ===" -f $packageDirs.Count) -ForegroundColor Cyan
    foreach ($packageDir in $packageDirs) {
        foreach ($inf in @(Get-ChildItem -LiteralPath $packageDir -Filter '*.inf' -File -Recurse)) {
            Set-InfDriverVer -Path $inf.FullName
        }
        $sysFiles = @(Get-ChildItem -LiteralPath $packageDir -Filter '*.sys' -File)
        if ($sysFiles.Count -eq 0) { throw "No SYS driver found beside Kona INF: $packageDir" }
        Write-Host "Re-signing Kona package: $packageDir" -ForegroundColor Yellow
        foreach ($sys in $sysFiles) {
            signtool sign /fd SHA256 /sha1 $SignSha1 $sys.FullName
            if ($LASTEXITCODE -ne 0) { throw "Failed to re-sign Kona driver: $($sys.FullName)" }
        }
        Get-ChildItem -LiteralPath $packageDir -Filter '*.cat' -File | Remove-Item -Force
        & $Inf2Cat /uselocaltime /os:Server10_arm64 /driver:$packageDir
        if ($LASTEXITCODE -ne 0) { throw "Inf2Cat failed for Kona package: $packageDir" }
        $catalogs = @(Get-ChildItem -LiteralPath $packageDir -Filter '*.cat' -File)
        if ($catalogs.Count -eq 0) { throw "Inf2Cat produced no catalog for Kona package: $packageDir" }
        foreach ($catalog in $catalogs) {
            signtool sign /fd SHA256 /sha1 $SignSha1 $catalog.FullName
            if ($LASTEXITCODE -ne 0) { throw "Failed to sign Kona catalog: $($catalog.FullName)" }
        }
    }
    Write-Host ("Re-signed {0} Kona driver packages." -f $packageDirs.Count) -ForegroundColor Green
}

$Drivers = @(
    @{ OutName = "elish-usb-inbox"; Name = "elish-usb-inbox"; Proj = $null;                    Sys = $null;                Infs = @("elishusb.inf", "elishhid.inf", "elishnet.inf"); UseMakeCat = $true },
    @{ OutName = "elish-pwr";       Name = "elish-pwr";       Proj = "elishpwr.vcxproj";       Sys = "elishpwr.sys";       Infs = @("elishpwr.inf"); UseMakeCat = $false },
    @{ OutName = "elish-batt";      Name = "elish-batt";      Proj = "elishbatt.vcxproj";      Sys = "elishbatt.sys";      Infs = @("elishbatt.inf"); UseMakeCat = $false },
    @{ OutName = "elish-backlight"; Name = "elish-backlight"; Proj = "elishbl.vcxproj";        Sys = "elishbl.sys";        Infs = @("elishbl.inf"); UseMakeCat = $false },
    @{ OutName = "elish-touch";     Name = "elish-touch";     Proj = "elish-touch.vcxproj";    Sys = "elish-touch.sys";    Infs = @("elish-touch.inf"); UseMakeCat = $false },
    @{ OutName = "elish-keyboard";  Name = "elish-keyboard";  Proj = "elish-keyboard.vcxproj"; Sys = "elish-keyboard.sys"; Infs = @("elish-keyboard.inf"); UseMakeCat = $false },
    @{ OutName = "elish-audio";     Name = "elish-audio";     Proj = "elish-audio.vcxproj";    Sys = "elish-audio.sys";    Infs = @("elish-audio.inf"); UseMakeCat = $false },
    @{ OutName = "elish-sensors";   Name = "elish-sensors";   Proj = "elish-sensors.vcxproj";  Sys = "elish-sensors.sys";  Infs = @("elish-sensors.inf"); UseMakeCat = $false },
    @{ OutName = "elish-gps";       Name = "elish-gps";       Proj = "elish-gps.vcxproj";      Sys = "elish-gps.sys";      Infs = @("elish-gps.inf"); UseMakeCat = $false },
    @{ OutName = "elish-otg";       Name = "elish-otg";       Proj = "elish-otg.vcxproj";      Sys = "elish-otg.sys";      Infs = @(); UseMakeCat = $false },
    @{ OutName = "elish-torch";     Name = "elish-torch";     Proj = "elish-torch.vcxproj";    Sys = "elish-torch.sys";    Infs = @("elish-torch.inf"); UseMakeCat = $false },
    @{ OutName = "elish-rtc";       Name = "elish-rtc";       Proj = "elish-rtc.vcxproj";      Sys = "elish-rtc.sys";      Infs = @(); UseMakeCat = $false },
    @{ OutName = "elish-camera"; Name = "elish-camera"; Proj = "elish-camera.vcxproj"; Sys = "elish-camera.sys";
       Frontend = 'avstream/elish-camera-avstream.vcxproj'; Infs = @("elish-camera.inf", "elish-camera-avstream.inf"); UseMakeCat = $false }
    @{ OutName = "elish-gptguard"; Name = "elish-gptguard"; Proj = "elish-gptguard.vcxproj"; Sys = "elish-gptguard.sys"; Infs = @("elish-gptguard.inf"); UseMakeCat = $false }
)

if ($Only -contains 'elish-camera-avstream') { $Only += 'elish-camera' }
if ($Only -contains 'elish-camera') { $Only += 'elish-torch' }
$DriversToBuild = $Drivers
if ($Only -and $Only.Count -gt 0) {
    $DriversToBuild = @($Drivers | Where-Object {
        $cand = $_
        $Only | Where-Object { $cand.OutName -like $_ -or $cand.Name -like $_ }
    })
    Write-Host ("Filtering build (-Only): {0}" -f (($DriversToBuild | ForEach-Object { $_.OutName }) -join ", ")) -ForegroundColor Yellow
}
foreach ($d in $DriversToBuild) {
    $src = Join-Path $SourcesDir $d.Name
    $dst = Join-Path $OutBase $d.OutName
    Write-Host "
=== Building $($d.OutName) ($($d.Name)) ===" -ForegroundColor Cyan

    # 合盖模块随传感器包发布，避免工程漏项时生成缺少合盖功能的驱动。
    if ($d.Name -eq 'elish-sensors') {
        [xml]$project = Get-Content -LiteralPath (Join-Path $src $d.Proj) -Raw
        if ('lid\elish_lid.c' -notin $project.Project.ItemGroup.ClCompile.Include -or
            !(Test-Path -LiteralPath "$src/lid/elish_lid.c" -PathType Leaf) -or
            !(Test-Path -LiteralPath "$src/lid/elish_lid.h" -PathType Leaf)) {
            throw '传感器工程缺少合盖模块。请检查 Sources/elish-sensors/lid。'
        }
    }
    Invoke-ElishBuildWork $RepoRoot $d.Name.Substring(6) {
    param($paths)
    $work=$paths[$d.Name.Substring(6)]
    $dst=(New-Item -ItemType Directory -Path "$work/package").FullName
    $bin="$work/bin/"
    $obj="$work/obj/"
    $frontendBin="$work/frontend-bin/"
    if ($d.Name -in 'elish-pwr','elish-touch','elish-audio','elish-sensors') {
        $firmware=Join-Path $src 'firmware'
        if (!(Test-Path -LiteralPath $firmware -PathType Container) -or
            (Get-Item -LiteralPath $firmware -Force).Attributes -band [IO.FileAttributes]::ReparsePoint -or
            (Get-ChildItem -LiteralPath $firmware -Recurse -Force | Where-Object { $_.Attributes -band [IO.FileAttributes]::ReparsePoint })) {
            throw "Missing or linked firmware input: $firmware"
        }
        Copy-Item -LiteralPath $firmware -Destination "$dst/firmware" -Recurse
    }
    Push-Location $src
    try {
        if ($d.Proj) {
            msbuild $d.Proj /p:Configuration=Release /p:Platform=ARM64 /p:EnableInf2cat=false "/p:OutDir=$bin" "/p:IntDir=$obj" "/p:BaseIntermediateOutputPath=$work/msbuild/"
            if ($LASTEXITCODE -ne 0) { throw "MSBuild failed for $($d.Name)" }
        }

        if ($d.Frontend) {
            msbuild $d.Frontend /p:Configuration=Release /p:Platform=ARM64 /p:EnableInf2cat=false "/p:OutDir=$frontendBin" "/p:IntDir=$work/frontend-obj/" "/p:BaseIntermediateOutputPath=$work/frontend-msbuild/"
            if ($LASTEXITCODE -ne 0) { throw 'AVStream build failed' }
            $avSys = Join-Path $dst 'elish-camera-avstream.sys'
            Copy-Item -LiteralPath "$frontendBin/elish-camera-avstream.sys" -Destination $avSys
            signtool sign /fd SHA256 /sha1 $SignSha1 $avSys
            if ($LASTEXITCODE -ne 0) { throw 'AVStream SYS signing failed' }
        }
        if ($d.Sys) {
            $sysPath = Join-Path $bin $d.Sys
            Copy-Item $sysPath $dst -Force
            # Embedded signature is required for boot-start drivers checked by winload
            $dstSys = Join-Path $dst $d.Sys
            signtool sign /fd SHA256 /sha1 $SignSha1 $dstSys
            if ($LASTEXITCODE -ne 0) { throw "signtool (.sys) failed for $($d.Name)" }
        }

        if ($d.Infs -and $d.Infs.Count -gt 0) {
            if ($d.UseMakeCat) {
                # Generate individual .cat per INF via makecat.exe (avoids Inf2Cat B2.6.4.9 error on USB\Class_* compatible IDs)
                foreach ($inf in $d.Infs) {
                    $base = [System.IO.Path]::GetFileNameWithoutExtension($inf)
                    $subDst = Join-Path $dst $base
                    New-Item -ItemType Directory -Path $subDst -Force | Out-Null
                    $dstInf = Join-Path $subDst $inf
                    Copy-Item (Join-Path $src $inf) $dstInf -Force
                    $infText = [System.IO.File]::ReadAllText($dstInf)
                    $infText = $infText.Replace('$ARCH$', 'arm64')
                    [System.IO.File]::WriteAllText($dstInf, $infText, [System.Text.UTF8Encoding]::new($false))
                    Set-InfDriverVer -Path $dstInf

                    $catName = "$base.cat"
                    $cdfPath = Join-Path $subDst "$base.cdf"
                    $cdfContent = @"
[CatalogHeader]
Name=$catName
ResultDir=$subDst
CatalogVersion=2
HashAlgorithms=SHA256

[CatalogFiles]
<HASH>$inf=$subDst\$inf
"@
                    Set-Content -Path $cdfPath -Value $cdfContent -Encoding ASCII
                    & $MakeCat $cdfPath
                    if ($LASTEXITCODE -ne 0) { throw "makecat failed for $inf" }
                    Remove-Item $cdfPath -Force -ErrorAction SilentlyContinue

                    $catPath = Join-Path $subDst $catName
                    signtool sign /fd SHA256 /sha1 $SignSha1 $catPath
                    if ($LASTEXITCODE -ne 0) { throw "signtool (.cat) failed for $inf" }
                }
            } else {
                foreach ($inf in $d.Infs) {
                    $projSub     = if ($d.Proj) { Split-Path -Parent $d.Proj } else { "" }
                    $targetBase  = if ($d.Sys) { [System.IO.Path]::GetFileNameWithoutExtension($d.Sys) } else { $d.Name }
                    $stampedInf1 = Join-Path $bin "$($d.Name)/$inf"
                    $stampedInf2 = Join-Path $bin $inf
                    $stampedInf3 = if ($projSub) { Join-Path $bin "$targetBase/$inf" } else { "" }
                    $stampedInf4 = if ($projSub) { Join-Path $bin $inf } else { "" }
                    $rawInf      = Join-Path $src $inf
                    if ($d.Frontend -and $inf -eq 'elish-camera-avstream.inf') {
                        $stampedInf1 = "$frontendBin/elish-camera-avstream/$inf"
                        $stampedInf2 = "$frontendBin/$inf"
                        $rawInf = "$src/avstream/$inf"
                    }
                    if (Test-Path $stampedInf1) {
                        Copy-Item $stampedInf1 $dst -Force
                    } elseif (Test-Path $stampedInf2) {
                        Copy-Item $stampedInf2 $dst -Force
                    } elseif ($stampedInf3 -and (Test-Path $stampedInf3)) {
                        Copy-Item $stampedInf3 $dst -Force
                    } elseif ($stampedInf4 -and (Test-Path $stampedInf4)) {
                        Copy-Item $stampedInf4 $dst -Force
                    } else {
                        Copy-Item $rawInf $dst -Force
                    }
                }

                foreach ($inf in $d.Infs) {
                    $dstInf = Join-Path $dst $inf
                    if (Test-Path $dstInf) {
                        Set-InfDriverVer -Path $dstInf
                    }
                }

                & $Inf2Cat /uselocaltime /os:Server10_arm64 /driver:$dst
                if ($LASTEXITCODE -ne 0) { throw "Inf2Cat failed for $($d.Name)" }

                Get-ChildItem $dst -Filter "*.cat" | ForEach-Object {
                    signtool sign /fd SHA256 /sha1 $SignSha1 $_.FullName
                    if ($LASTEXITCODE -ne 0) { throw "signtool (.cat) failed for $($d.Name)" }
                }
            }
        }

        if ($d.Frontend -or $d.Name -in 'elish-sensors','elish-keyboard') {
            $verifyNames = if ($d.Frontend) { 'elish-camera','elish-camera-avstream' } else { $d.Name }
            foreach ($name in $verifyNames) {
                foreach ($ext in 'sys','inf') {
                    signtool verify /pa /c "$dst/$name.cat" "$dst/$name.$ext"
                    if ($LASTEXITCODE -ne 0) { throw "Invalid driver catalog for $name.$ext" }
                }
            }
        }
        $target=Join-Path $OutBase $d.OutName
        Publish-ElishPackage $dst $target $work
        Write-Host "Output -> $target" -ForegroundColor Green
    } finally { Pop-Location }
    }
}

# Re-generate & sign catalog for WLAN_QCA6390 (e.g. after replacing elish bdwlan.* BDF files)
$buildWlan = (-not $Only -or $Only.Count -eq 0 -or ($Only | Where-Object { "WLAN_QCA6390" -like $_ -or "*QCA6390*" -like $_ }))
$wlanDir = Join-Path $OutBase "WLAN_QCA6390"
if ($buildWlan -and (Test-Path $wlanDir)) {
    Invoke-ElishBuildWork $RepoRoot soc {
    param($paths)
    $work=$paths.soc
    $wlanTarget=$wlanDir
    $wlanDir=Join-Path $work 'package'
    Copy-Item -LiteralPath $wlanTarget -Destination $wlanDir -Recurse
    Write-Host "
=== Re-signing WLAN_QCA6390 ===" -ForegroundColor Cyan
    $wlanSys = Join-Path $wlanDir "qcwlan6800sc81.sys"
    if (Test-Path $wlanSys) {
        signtool sign /fd SHA256 /sha1 $SignSha1 $wlanSys
        if ($LASTEXITCODE -ne 0) { throw "signtool (.sys) failed for WLAN_QCA6390" }
    }
    Get-ChildItem $wlanDir -Filter "*.inf" | ForEach-Object {
        Set-InfDriverVer -Path $_.FullName
    }
    $wlanCat = Join-Path $wlanDir "qcwlan6800sc81.cat"
    Remove-Item $wlanCat -Force -ErrorAction SilentlyContinue
    & $Inf2Cat /uselocaltime /os:Server10_arm64 /driver:$wlanDir
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path $wlanCat)) {
        Write-Warning "Inf2Cat 未能生成 qcwlan6800sc81.cat，改用 makecat.exe 重新打包哈希..."
        $wlanCdf = Join-Path $wlanDir "qcwlan6800sc81.cdf"
        $fileLines = Get-ChildItem $wlanDir -File | Where-Object { $_.Extension -notin @(".cat", ".cdf") } | ForEach-Object {
            "<HASH>$($_.Name)=$($_.FullName)"
        }
        $wlanCdfContent = @"
[CatalogHeader]
Name=qcwlan6800sc81.cat
ResultDir=$wlanDir
CatalogVersion=2
HashAlgorithms=SHA256

[CatalogFiles]
$($fileLines -join "
")
"@
        Set-Content -Path $wlanCdf -Value $wlanCdfContent -Encoding ASCII
        & $MakeCat $wlanCdf
        if ($LASTEXITCODE -ne 0) { throw "makecat failed for WLAN_QCA6390" }
        Remove-Item $wlanCdf -Force -ErrorAction SilentlyContinue
    }
    signtool sign /fd SHA256 /sha1 $SignSha1 $wlanCat
    if ($LASTEXITCODE -ne 0) { throw "signtool (.cat) failed for WLAN_QCA6390" }
    Publish-ElishPackage $wlanDir $wlanTarget $work
    Write-Host "Output -> $wlanTarget" -ForegroundColor Green
    }
}

# Resign-KonaPackages

# Generate Platform\WinPE\elish_ca.reg (offline target hive) and
# Platform\WinPE\elish_ca_pe.reg (running WinPE HKLM\SOFTWARE) directly from
# ElishTestDriverCert.cer (pure in-memory CERT_CONTEXT Blob)
$cerOutPath = Join-Path $OutBase "ElishTestDriverCert.cer"
$outRegPath = Join-Path $RepoRoot "Platform\WinPE\elish_ca.reg"
$outPeRegPath = Join-Path $RepoRoot "Platform\WinPE\elish_ca_pe.reg"
if (Test-Path $cerOutPath) {
    $regCert = New-Object System.Security.Cryptography.X509Certificates.X509Certificate2($cerOutPath)
    $tp      = $regCert.Thumbprint.ToUpper()
    $ms = New-Object System.IO.MemoryStream
    $bw = New-Object System.IO.BinaryWriter($ms)
    try {
        $sha1 = $regCert.GetCertHash()
        $bw.Write([uint32]3)
        $bw.Write([uint32]1)
        $bw.Write([uint32]$sha1.Length)
        $bw.Write($sha1)

        $raw = $regCert.RawData
        $bw.Write([uint32]32)
        $bw.Write([uint32]1)
        $bw.Write([uint32]$raw.Length)
        $bw.Write($raw)
        $bw.Flush()
        $blobBytes = $ms.ToArray()
    } finally {
        $bw.Dispose()
        $ms.Dispose()
    }

    $hexList = $blobBytes | ForEach-Object { $_.ToString("x2") }
    $sb = New-Object System.Text.StringBuilder
    [void]$sb.Append('"Blob"=hex:')
    for ($i = 0; $i -lt $hexList.Count; $i++) {
        [void]$sb.Append($hexList[$i])
        if ($i -lt $hexList.Count - 1) {
            [void]$sb.Append(",")
            if ((($i + 1) % 25) -eq 0) {
                [void]$sb.Append("
  ")
            }
        }
    }
    $blobBlock = $sb.ToString()

    $outRegDir = Split-Path -Parent $outRegPath
    if (-not (Test-Path $outRegDir)) {
        New-Item -ItemType Directory -Path $outRegDir -Force | Out-Null
    }

    $regContent = @"
Windows Registry Editor Version 5.00

[HKEY_LOCAL_MACHINE\OFFSW\Microsoft\SystemCertificates\ROOT\Certificates\$tp]
$blobBlock

[HKEY_LOCAL_MACHINE\OFFSW\Microsoft\SystemCertificates\TrustedPublisher\Certificates\$tp]
$blobBlock

"@
    [System.IO.File]::WriteAllText($outRegPath, $regContent, [System.Text.Encoding]::Unicode)
    Write-Host "Exported Offline CA Reg -> $outRegPath (Thumbprint: $tp)" -ForegroundColor Green
    $peRegContent = $regContent.Replace('HKEY_LOCAL_MACHINE\OFFSW\Microsoft\SystemCertificates', 'HKEY_LOCAL_MACHINE\SOFTWARE\Microsoft\SystemCertificates')
    [System.IO.File]::WriteAllText($outPeRegPath, $peRegContent, [System.Text.Encoding]::Unicode)
    Write-Host "Exported WinPE CA Reg -> $outPeRegPath (Thumbprint: $tp)" -ForegroundColor Green
}

Write-Host 'Build finished. See Platform/Drivers and Platform/QCDX.'
