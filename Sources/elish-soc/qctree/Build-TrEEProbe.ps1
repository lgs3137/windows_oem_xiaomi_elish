# Only the verified Core release is published to Platform.
[CmdletBinding()]
param([ValidateSet('MemSharing','Core')][string]$Profile='MemSharing',[switch]$Release,[string]$DriverVer,[string]$OutputDirectory)
$ErrorActionPreference='Stop'
if ($Release -and $Profile -ne 'Core') {throw 'Release requires Core'}
if ($OutputDirectory -and !$Release) {throw 'OutputDirectory requires Release'}
$stem=if ($Release) {'ElishTree8250'} else {'ElishTreeProbe'}
$repo=(Resolve-Path "$PSScriptRoot/../../..").Path
. "$PSScriptRoot/../BuildWork.ps1"
$stamp=[TimeZoneInfo]::ConvertTimeBySystemTimeZoneId([DateTime]::UtcNow,'China Standard Time')
$version=$stamp.ToString('MM/dd/yyyy,yyyy.MMdd.HHmm.ss',[Globalization.CultureInfo]::InvariantCulture)
if ($Release) {
    if ($DriverVer -notmatch '^\d{2}/\d{2}/\d{4},\d{4}\.\d{4}\.\d{4}\.\d{2}$') {throw 'Use build-all.ps1 -TrEEOnly'}
    $version=$DriverVer
}
Invoke-ElishBuildWork $repo soc {
    param($paths)
    $work=$paths.soc
    $pkg=(New-Item -ItemType Directory -Path "$work/probe").FullName
    & python -B "$PSScriptRoot/verify.py"
    if ($LASTEXITCODE) {throw 'Invalid reference or unexpected QCOM2576 package'}
    $signer=(Get-PfxCertificate -FilePath "$repo/Platform/Drivers/ElishTestDriverCert.cer").Thumbprint
    $cat=(Get-ChildItem 'C:/Program Files (x86)/Windows Kits/10/bin/*/x86/Inf2Cat.exe' | Sort-Object FullName -Descending | Select-Object -First 1).FullName
    $sign=Join-Path (Split-Path $cat) 'signtool.exe'
    $services=@('MemSharing')
    if ($Profile -eq 'Core') { $services+='PassThrough' }
    $inf=foreach($line in Get-Content "$PSScriptRoot/vendor/QcTrEE8250.inf.in") {
        if ($line.StartsWith('[')) { $section=$line.Trim() }
        # No global autologger changes or secure app files.
        if ($section -eq '[WppReg]' -or $line -match '^AddReg\s*=\s*WppReg|^\w+\.mbn\b|^LoadOrderGroup\s*=') {continue}
        if ($section -eq '[QcTrEE_SecureServiceReg_common]' -and $line -match '^HKR,\s*%(\w+)Service\.RegKey%,') {
            if ($matches[1] -notin $services) {continue}
        }
        if ($line -match '^DriverVer\s*=') { 'DriverVer = '+$version;continue }
        if ($line -match '^StartType\s*=') { 'StartType = 3';continue }
        if ($line -match '^CatalogFile\s*=') { "CatalogFile = $stem.cat";continue }
        if ($Release -and $line -match '^%QcTrEE.DeviceDesc%\s*=') {
            '%QcTrEE.DeviceDesc% = QcTrEE, ACPI\VEN_QCOM&DEV_2576&SUBSYS_MTP08250';continue
        }
        if ($Release -and $line -match '^QcTrEE.DeviceDesc\s*=') { 'QcTrEE.DeviceDesc = "Qualcomm TrEE 8250 (Elish)"';continue }
        if ($line -match '^QcTrEE.DeviceDesc\s*=') { 'QcTrEE.DeviceDesc = "Elish TrEE diagnostic ('+$Profile+')"';continue }
        $line
    }
    $enabled=@($inf | Where-Object { $_ -match '^HKR,.+Enabled,\s*%REG_DWORD%,\s*1\s*$' })
    if ($enabled.Count -ne $services.Count -or @($inf -match '^StartType = 3$').Count -ne 1 -or
        ($inf -match '^HKLM|\.mbn|^LoadOrderGroup|LoadApp,|^StartType\s*=\s*0')) {throw 'Unexpected probe INF'}
    if ($Release -and (@($inf -match '^HKR, %\w+Service[.]RegKey%').Count -ne 7 -or
        @($inf -match '^HKR, %PassThroughService.RegKey%, OSDependencies,.+%RpmbOsService%').Count -ne 1 -or
        @($inf -match '^%QcTrEE.DeviceDesc% = QcTrEE, ACPI\\VEN_QCOM&DEV_2576&SUBSYS_MTP08250$').Count -ne 1)) {throw 'Unexpected release service or model'}
    [IO.File]::WriteAllText("$pkg/$stem.inf",($inf -join "`r`n")+"`r`n",[Text.Encoding]::ASCII)
    if($Release) {
        # Core exposes exactly PassThrough/MemSharing, with no TPM service.
        # Keep the original immutable; derive and sign the validated host
        # availability correction in out before creating the catalog.
        & "$PSScriptRoot/compat/Build-HostCompatibility.ps1" -Work $work -Package $pkg -Signer $signer -SignTool $sign
    } else {
        Copy-Item -LiteralPath "$PSScriptRoot/vendor/QcTrEE8250.sys" -Destination $pkg
    }
    & $cat "/driver:$pkg" /os:Server10_arm64 /uselocaltime
    if ($LASTEXITCODE) {throw 'Inf2Cat failed'}
    & $sign sign /fd SHA256 /sha1 $signer "$pkg/$stem.cat"
    if ($LASTEXITCODE) {throw 'Signing failed'}
    foreach ($file in 'QcTrEE8250.sys',"$stem.inf") {
        & $sign verify /pa /c "$pkg/$stem.cat" "$pkg/$file"
        if ($LASTEXITCODE) {throw "Catalog mismatch $file"}
    }
    if (!$Release -and (Get-FileHash "$pkg/QcTrEE8250.sys").Hash -ne (Get-FileHash "$PSScriptRoot/vendor/QcTrEE8250.sys").Hash) {throw 'Probe SYS changed'}
    if ($Release) {
        $base=Join-Path $repo 'Platform'
        if ($OutputDirectory) {
            $target=[IO.Path]::GetFullPath($OutputDirectory)
            if (Test-Path -LiteralPath $target) {throw "Output already exists: $target"}
            [IO.Directory]::CreateDirectory((Split-Path $target)) | Out-Null
            Move-Item -LiteralPath $pkg -Destination $target
        } else {
            # Publish the replacement TrEE with the other QCDX packages.
            $target=Join-Path $base 'QCDX'
            $release=(New-Item -ItemType Directory -Path "$work/release").FullName
            foreach ($part in Get-ChildItem -LiteralPath $target -Directory) {
                if ($part.Name -eq 'TrEE') {continue}
                Copy-Item -LiteralPath $part.FullName -Destination $release -Recurse
            }
            Move-Item -LiteralPath $pkg -Destination "$release/TrEE"
            Publish-ElishPackage $release $target $work
        }
        New-Item -ItemType Directory -Force "$base/Scripts" | Out-Null
        Copy-Item -LiteralPath "$PSScriptRoot/Test-ElishTrEE.ps1" -Destination "$base/Scripts" -Force
        Write-Output "Built $target $version"
    } else {
        $dest=Join-Path $PSScriptRoot ("probes/"+$Profile+'-'+(Split-Path $work -Leaf))
        [IO.Directory]::CreateDirectory((Split-Path $dest)) | Out-Null
        Move-Item -LiteralPath $pkg -Destination $dest
        Write-Output $dest
    }
}
