# Keymaster's OS tags describe the actual Android boot container used by Mu.
# Generate from that build's metadata; do not substitute the running Android OS.
param([Parameter(Mandatory)][string]$Repository,[Parameter(Mandatory)][string]$Output)
$ErrorActionPreference='Stop'
$config=[IO.File]::ReadAllText((Join-Path $Repository 'Mu-Silicium/Resources/Configs/elish.toml'))
$boot=[regex]::Match($config,'(?ms)^\[boot_image\]\s*(?<body>.*?)(?=^\[|\z)').Groups['body'].Value
if(-not $boot){throw 'Mu boot image configuration was not found.'}
$version=0
$match=[regex]::Match($boot,'(?m)^os_version\s*=\s*"(?<major>\d+)\.(?<minor>\d+)\.(?<patch>\d+)"\s*(?:#.*)?$')
if($match.Success){
    $major=[int]$match.Groups['major'].Value;$minor=[int]$match.Groups['minor'].Value;$patch=[int]$match.Groups['patch'].Value
    if($major -gt 99 -or $minor -gt 99 -or $patch -gt 99){throw 'Unsupported boot OS version encoding.'}
    $version=$major*10000+$minor*100+$patch
}elseif($boot -match '(?m)^os_version\s*='){throw 'Invalid Mu boot OS version.'}
$patchlevel=0
$match=[regex]::Match($boot,'(?m)^os_patch_level\s*=\s*"(?<year>\d{4})-(?<month>\d{2})(?:-\d{2})?"\s*(?:#.*)?$')
if($match.Success){
    $year=[int]$match.Groups['year'].Value;$month=[int]$match.Groups['month'].Value
    if($year -lt 2000 -or $year -gt 2127 -or $month -lt 1 -or $month -gt 12){throw 'Invalid boot security patch date.'}
    $patchlevel=$year*100+$month
}elseif($boot -match '(?m)^os_patch_level\s*='){throw 'Invalid Mu boot patch level.'}
$firmware=Get-Content (Join-Path $PSScriptRoot 'firmware/vendor-metadata.json') -Raw | ConvertFrom-Json
$vendor=[datetime]::ParseExact($firmware.VendorSecurityPatch,'yyyy-MM-dd',[Globalization.CultureInfo]::InvariantCulture)
$vendorlevel=$vendor.Year*10000+$vendor.Month*100+$vendor.Day
[IO.Directory]::CreateDirectory((Split-Path -Parent $Output)) | Out-Null
$text=@"
/* Generated from Mu's actual boot container and the verified vendor metadata. */
#pragma once
#define ELISH_BOOT_OS_VERSION $($version)u
#define ELISH_BOOT_OS_PATCHLEVEL $($patchlevel)u
#define ELISH_VENDOR_PATCHLEVEL $($vendorlevel)u
"@
[IO.File]::WriteAllText($Output,$text,[Text.Encoding]::ASCII)
Write-Output "Native boot metadata: OS=$version patch=$patchlevel vendor=$vendorlevel"
