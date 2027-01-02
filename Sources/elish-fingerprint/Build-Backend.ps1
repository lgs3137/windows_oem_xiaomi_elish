param()
$ErrorActionPreference='Stop'
$repo=(Resolve-Path "$PSScriptRoot/../..").Path
. "$repo/Sources/elish-soc/BuildWork.ps1"
Invoke-ElishBuildWork $repo fingerprint {
    param($paths)
    $work=$paths.fingerprint
    & "$PSScriptRoot/Build-BootMetadata.ps1" -Repository $repo -Output "$work/include/elish_boot_metadata.h"
    $out=(New-Item -ItemType Directory -Path "$work/package").FullName
    & msbuild "$PSScriptRoot/elish-fingerprint-backend.vcxproj" /p:Configuration=Release /p:Platform=ARM64 /verbosity:minimal /p:IgnoreWarnIntDirInTempDetected=true "/p:ElishBootMetadataDirectory=$work/include" "/p:OutDir=$out/" "/p:IntDir=$work/obj/" "/p:BaseIntermediateOutputPath=$work/msbuild/"
    if ($LASTEXITCODE) {throw 'Fingerprint kernel backend build failed.'}
    $release=(New-Item -ItemType Directory -Path "$work/release").FullName
    Copy-Item -LiteralPath "$out/elish-fingerprint-backend.lib" -Destination $release
    $target=Join-Path $PSScriptRoot 'tools/bin/backend'
    [IO.Directory]::CreateDirectory((Split-Path $target)) | Out-Null
    Publish-ElishPackage $release $target $work
    Write-Output "Kernel backend component: $target"
}
