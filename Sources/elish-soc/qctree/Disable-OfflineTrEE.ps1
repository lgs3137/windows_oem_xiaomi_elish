#Requires -RunAsAdministrator
# Offline rescue for this device. A backup and the transaction logs stay on the project drive.
[CmdletBinding()]
param([Parameter(Mandatory)][ValidatePattern('^[A-Za-z]$')][string]$DriveLetter,
      [switch]$Disable)
$ErrorActionPreference='Stop'
if (($DriveLetter+':') -eq $env:SystemDrive) { throw 'Refusing the running Windows volume' }
$cfg=$DriveLetter+':/Windows/System32/config'
$hive=(Resolve-Path -LiteralPath "$cfg/SYSTEM").Path
if ($hive -eq "$env:SystemRoot\System32\config\SYSTEM") {throw 'Live registry'}
$root=(Resolve-Path "$PSScriptRoot/../../..").Path
$token=[guid]::NewGuid().ToString('N')
$save=(New-Item -ItemType Directory -Path "$root/.port/tree-recovery-$token").FullName
foreach($name in 'SYSTEM','SYSTEM.LOG1','SYSTEM.LOG2') {
    if(Test-Path -LiteralPath "$cfg/$name") {Copy-Item -LiteralPath "$cfg/$name" -Destination $save}
}
if((Get-FileHash $hive).Hash -ne (Get-FileHash "$save/SYSTEM").Hash) {throw 'Backup mismatch'}
Write-Output "Backup $save"
$mount='ELISH_TREE_'+$token
if (!$Disable) { $hive="$save/SYSTEM" }
& reg.exe load "HKLM\$mount" $hive
if ($LASTEXITCODE) {throw 'Offline hive unavailable'}
function Read-OfflineTreeValue([string]$Path,[string]$Name) {
    [Microsoft.Win32.Registry]::GetValue("HKEY_LOCAL_MACHINE\$mount\$Path",$Name,$null)
}
try {
    $sets=@('Default','Current' | ForEach-Object {Read-OfflineTreeValue 'Select' $_} | Sort-Object -Unique)
    $plan=foreach($n in $sets) {
        $cs='ControlSet{0:D3}' -f [int]$n
        $svc="$cs\Services\QcTrEE"
        $dev="$cs\Enum\ACPI\QCOM2576\0"
        $image=Read-OfflineTreeValue $svc 'ImagePath'
        if (!$image) {continue}
        if ((Read-OfflineTreeValue "$cs\Control\ComputerName\ComputerName" 'ComputerName') -ne 'ELISH' -or
            (Read-OfflineTreeValue $dev 'Service') -ne 'QcTrEE' -or
            (Read-OfflineTreeValue $dev 'HardwareID') -notcontains 'ACPI\QCOM2576' -or
            $image -notmatch '\\(elishtreeprobe|elishtree8250|qctree8250)\.inf_arm64_[a-f0-9]+\\QcTrEE8250\.sys$') {
            throw 'Unexpected machine, binding or driver. No changes made.'
        }
        [pscustomobject]@{ Key=$svc; Name='Start'; Value=4 }
        [pscustomobject]@{ Key=$dev; Name='ConfigFlags'; Value=([int](Read-OfflineTreeValue $dev 'ConfigFlags') -bor 1) }
    }
    if (!$plan) {throw 'No matching TrEE service'}
    foreach($item in $plan) {
        $path=$item.Key
        Write-Output "$path $($item.Name) -> $($item.Value)"
        if ($Disable) {
            [Microsoft.Win32.Registry]::SetValue("HKEY_LOCAL_MACHINE\$mount\$path",$item.Name,$item.Value,[Microsoft.Win32.RegistryValueKind]::DWord)
            if ((Read-OfflineTreeValue $path $item.Name) -ne $item.Value) {throw 'Offline write failed'}
        }
    }
} finally {
    & reg.exe unload "HKLM\$mount"
    if ($LASTEXITCODE) {throw 'Failed to release hive. Do not disconnect the disk.'}
}
