param([Parameter(Mandatory)][string]$SignSha1)
$ErrorActionPreference='Stop'
$repo=(Resolve-Path "$PSScriptRoot/../..").Path
. "$repo/Sources/elish-soc/BuildWork.ps1"
Invoke-ElishBuildWork $repo fingerprint {
    param($paths)
    $work=$paths.fingerprint
    $out=(New-Item -ItemType Directory -Path "$work/package").FullName
    & msbuild "$PSScriptRoot/elish-fingerprint-engine.vcxproj" /p:Configuration=Release /p:Platform=ARM64 /verbosity:minimal /p:IgnoreWarnIntDirInTempDetected=true "/p:OutDir=$out/" "/p:IntDir=$work/obj/" "/p:BaseIntermediateOutputPath=$work/msbuild/" /p:LinkIncremental=false
    if ($LASTEXITCODE) {throw 'Fingerprint engine build failed.'}
    $dll=Join-Path $out 'elish-fingerprint-engine.dll'
    & signtool sign /fd SHA256 /sha1 $SignSha1 $dll
    if ($LASTEXITCODE) {throw 'Fingerprint engine signing failed.'}
    & signtool verify /pa $dll
    if ($LASTEXITCODE) {throw 'Fingerprint engine verification failed.'}
    # Import libraries, debug symbols and MSBuild tracking belong to this build only.
    $release=(New-Item -ItemType Directory -Path "$work/release").FullName
    Copy-Item -LiteralPath $dll -Destination $release
    & msbuild "$PSScriptRoot/elish-fingerprint-storage.vcxproj" /p:Configuration=Release /p:Platform=ARM64 /verbosity:minimal "/p:OutDir=$out/" /p:IgnoreWarnIntDirInTempDetected=true "/p:IntDir=$work/storage-obj/" "/p:BaseIntermediateOutputPath=$work/storage-msbuild/" /p:LinkIncremental=false
    if($LASTEXITCODE){throw 'Fingerprint storage build failed.'}
    $storage=Join-Path $out 'elish-fingerprint-storage.dll'
    & signtool sign /fd SHA256 /sha1 $SignSha1 $storage
    if($LASTEXITCODE){throw 'Fingerprint storage signing failed.'}
    & signtool verify /pa $storage
    if($LASTEXITCODE){throw 'Fingerprint storage verification failed.'}
    Copy-Item -LiteralPath $storage -Destination $release
    $target=Join-Path $PSScriptRoot 'tools/bin/engine' 
    [IO.Directory]::CreateDirectory((Split-Path $target)) | Out-Null
    Publish-ElishPackage $release $target $work
    Write-Output "Engine component: $target"
}
