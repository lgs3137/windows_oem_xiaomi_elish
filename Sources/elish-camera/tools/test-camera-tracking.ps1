# Windows PowerShell 5.1. Sample the rear AF trace without storing any pictures.
[CmdletBinding()]
param(
    [ValidateRange(30,740)][int]$Frames=690,
    [string]$Reader=(Join-Path $PSScriptRoot 'test-avstream.exe'),
    [string]$Csv
)
$ErrorActionPreference='Stop'
if(!(Test-Path -LiteralPath $Reader -PathType Leaf)){throw 'Build test-avstream.exe or supply -Reader with its full path.'}
if($Csv -and (Test-Path -LiteralPath $Csv)){throw 'Choose a new CSV file name.'}
$device='HKLM:\SYSTEM\CurrentControlSet\Enum\ROOT\ELISH_CAMERA_REAR\0000\Device Parameters'
$before=Get-ItemProperty -LiteralPath $device
$summary=& $Reader $Frames - rgb32 rear | Select-Object -Last 1
if($LASTEXITCODE -or $summary -notmatch "^got=$Frames changed=$($Frames-1) fps="){throw "MF capture failed. $summary"}
Start-Sleep -Milliseconds 1100
$after=Get-ItemProperty -LiteralPath $device
$log=(& (Join-Path $PSScriptRoot 'test-camera.ps1')) -join [Environment]::NewLine
$start=$log.LastIndexOf('af: 0 ')
if($start -lt 0){throw 'No complete AF trace. Close other camera clients and retry.'}
$trace=$log.Substring($start)
if($trace -notmatch 'preview: closed frames=(\d+) status=00000000 quarantine=0'){throw 'Missing successful session close.'}
$count=[int]$Matches[1]
$rows=@(foreach($m in [regex]::Matches($trace,'af: (\d+) (\d+) (\d+) (\d+)')){
    [pscustomobject]@{Ms=[int]$m.Groups[1].Value;Dac=[int]$m.Groups[2].Value;Contrast=[int]$m.Groups[3].Value;Phase=[int]$m.Groups[4].Value}
})
if($rows.Count -ne [math]::Ceiling($count/4.0) -or $count -lt $Frames -or $after.ElishAv_SensorAccepted -eq $before.ElishAv_SensorAccepted){throw 'Incomplete or stale trace.'}
foreach($field in 'ElishAv_SensorFailures','ElishAv_RawDroppedCount','ElishAv_PublishTimeouts'){
    if($after.$field -ne $before.$field){throw "$field changed during capture"}
}
if($Csv){$rows | Export-Csv -LiteralPath $Csv -NoTypeInformation -NoClobber -Encoding UTF8}
Write-Output $summary
[pscustomobject]@{
    Samples=$rows.Count
    SearchSamples=@($rows | Where-Object Phase -eq 2).Count
    LowContrastSamples=@($rows | Where-Object Phase -eq 3).Count
    FocusCycles=$after.ElishAv_FocusCycles
    TrackingDac=(($rows | Where-Object Phase -eq 0 | Select-Object -ExpandProperty Dac | Sort-Object -Unique) -join ',')
}
