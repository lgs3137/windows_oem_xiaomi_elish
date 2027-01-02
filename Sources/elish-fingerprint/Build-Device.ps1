param([Parameter(Mandatory)][string]$SignSha1,[Parameter(Mandatory)][string]$DriverVer)
$ErrorActionPreference='Stop'
$repo=(Resolve-Path "$PSScriptRoot/../..").Path
. "$repo/Sources/elish-soc/BuildWork.ps1"
Invoke-ElishBuildWork $repo fingerprint {
    param($paths)
    $work=$paths.fingerprint
    & msbuild "$PSScriptRoot/elish-fingerprint.vcxproj" /p:Configuration=Release /p:Platform=ARM64 /verbosity:minimal /p:IgnoreWarnIntDirInTempDetected=true "/p:OutDir=$work/bin/" "/p:IntDir=$work/obj/" "/p:BaseIntermediateOutputPath=$work/msbuild/"
    if($LASTEXITCODE){throw 'Fingerprint device build failed.'}
    $package=(New-Item -ItemType Directory -Path "$work/package").FullName
    Copy-Item -LiteralPath "$work/bin/elish-fingerprint.sys" -Destination $package
    Copy-Item -LiteralPath "$PSScriptRoot/tools/bin/engine/elish-fingerprint-engine.dll" -Destination $package
    Copy-Item -LiteralPath "$PSScriptRoot/tools/bin/engine/elish-fingerprint-storage.dll" -Destination $package
    Copy-Item -LiteralPath "$PSScriptRoot/elish-fingerprint.inf" -Destination $package
    Get-ChildItem "$PSScriptRoot/firmware/*.qsee" | Copy-Item -Destination $package
    $inf=Join-Path $package 'elish-fingerprint.inf'
    $text=[IO.File]::ReadAllText($inf)
    $text=[regex]::Replace($text,'(?m)^DriverVer\s*=.*$',('DriverVer = '+$DriverVer))
    [IO.File]::WriteAllText($inf,$text,[Text.Encoding]::ASCII)
    & signtool sign /fd SHA256 /sha1 $SignSha1 "$package/elish-fingerprint.sys"
    if($LASTEXITCODE){throw 'Fingerprint SYS signing failed.'}
    $inf2cat=Get-ChildItem 'C:/Program Files (x86)/Windows Kits/10/bin/*/x86/Inf2Cat.exe' | Sort-Object FullName -Descending | Select-Object -First 1 -ExpandProperty FullName
    & $inf2cat "/driver:$package" /os:Server10_ARM64 /uselocaltime
    if($LASTEXITCODE){throw 'Fingerprint catalog generation failed.'}
    & signtool sign /fd SHA256 /sha1 $SignSha1 "$package/elish-fingerprint.cat"
    if($LASTEXITCODE){throw 'Fingerprint catalog signing failed.'}
    foreach($name in 'elish-fingerprint.inf','elish-fingerprint.sys','elish-fingerprint-engine.dll','elish-fingerprint-storage.dll','gfenu.qsee','fpcenu.qsee','cmnlib.qsee','cmnlib64.qsee') {
        & signtool verify /pa /c "$package/elish-fingerprint.cat" "$package/$name"
        if($LASTEXITCODE){throw "Fingerprint catalog verification failed: $name"}
    }
    $target=Join-Path $repo 'Platform/Drivers/elish-fingerprint' 
    Publish-ElishPackage $package $target $work
    Write-Output "Built fingerprint device package: $target"
}
