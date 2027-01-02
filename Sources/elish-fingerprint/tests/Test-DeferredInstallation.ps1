# Run in a fresh Windows PowerShell process. All PnP, registry, driver-store
# writes and task-scheduler calls are mocked; no real device is installed.
$ErrorActionPreference='Stop'
$repo=(Resolve-Path "$PSScriptRoot/../../..").Path
$installer=Join-Path $repo 'Platform/Scripts/Install-ElishFingerprint.ps1'
$work=Join-Path ([IO.Path]::GetTempPath()) ('elish-fingerprint-test-'+[guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path "$work/old","$work/ProgramData" -Force | Out-Null
$env:ProgramData="$work/ProgramData"
[IO.File]::WriteAllText("$work/old/elish-fingerprint.inf",'old fixture INF')
if('ElishFingerprintNode' -as [type]){throw 'Run this test in a fresh PowerShell process.'}
Add-Type @'
using System.Collections.Generic;
public static class FingerprintTest {
 public static readonly List<string> Trace=new List<string>();
 public static bool Created;
}
public static class ElishFingerprintNode {
 public static void Create(){FingerprintTest.Trace.Add("Create");FingerprintTest.Created=true;}
}
public static class ElishFingerprintDeferred {
 public static void Queue(string p){FingerprintTest.Trace.Add("Queue");}
}
'@
function Assert($condition,[string]$message){if(!$condition){throw $message}}
function Reset-Fixture {
    [FingerprintTest]::Trace.Clear();[FingerprintTest]::Created=$false
    $global:FpTestExisting=$false;$global:FpTestRunning=$false;$global:FpTestOldVendor=$null
    $global:FpTestProblem=28;$global:FpTestBound=$null;$global:FpTestInventory=@()
    $global:FpTestMissingDependency=$null;$global:FpTestTaskExists=$false;$global:FpTestDeferredAction=$null
    $global:FpTestWrittenVendor=$null
}
function Get-PnpDevice {
    if($global:FpTestExisting -or [FingerprintTest]::Created){[pscustomobject]@{InstanceId='ROOT\ELISH_FINGERPRINT\0000';Status='Unknown';Class='Biometric';FriendlyName='fixture'}}
}
function Get-PnpDeviceProperty {
    param([Parameter(ValueFromPipeline)]$InputObject,[string]$KeyName)
    process {
        if($KeyName -eq 'DEVPKEY_Device_DriverInfPath'){[pscustomobject]@{Data=$global:FpTestBound}}
        elseif($KeyName -eq 'DEVPKEY_Device_ProblemCode'){[pscustomobject]@{Data=$global:FpTestProblem}}
        else{throw "Unexpected device property $KeyName"}
    }
}
function Get-CimInstance {
    param([string]$ClassName,[string]$Filter)
    if($ClassName -ne 'Win32_SystemDriver'){throw 'Unexpected CIM query.'}
    $state=if($Filter -eq "Name='elish-fingerprint'"){if($global:FpTestRunning){'Running'}else{'Stopped'}}elseif($Filter -eq "Name='$global:FpTestMissingDependency'"){'Stopped'}else{'Running'}
    [pscustomobject]@{State=$state}
}
function Get-WindowsDriver {param([switch]$Online) $global:FpTestInventory}
function Get-ItemProperty {param([string]$Path,[string]$Name) [pscustomobject]@{FingerprintVendor=$global:FpTestOldVendor}}
function Test-Path {
    param([string]$LiteralPath,[string]$Path,[string]$PathType)
    $value=if($LiteralPath){$LiteralPath}else{$Path}
    if($value -like 'HKLM:*'){return $global:FpTestExisting}
    Microsoft.PowerShell.Management\Test-Path @PSBoundParameters
}
function New-Item {
    param([string]$Path,[string]$ItemType,[switch]$Force)
    if($Path -like 'HKLM:*'){return}
    Microsoft.PowerShell.Management\New-Item @PSBoundParameters
}
function New-ItemProperty {
    param([string]$Path,[string]$Name,[string]$PropertyType,$Value,[switch]$Force)
    Assert ($Path -like 'HKLM:*' -and $Name -eq 'FingerprintVendor') 'Unexpected registry write.'
    [FingerprintTest]::Trace.Add('Vendor')
    $global:FpTestWrittenVendor=$Value
}
function pnputil.exe {
    [FingerprintTest]::Trace.Add(('PnP:' + ($args -join ' ')))
    $global:LASTEXITCODE=0
}
function reg.exe {
    Assert ($args[0] -eq 'export') 'Unexpected registry command.'
    $global:LASTEXITCODE=0
}
function Get-Service {}
function Get-ScheduledTask {param([string]$TaskName) if($global:FpTestTaskExists){[pscustomobject]@{TaskName=$TaskName}}}
function Unregister-ScheduledTask {param([string]$TaskName,[switch]$Confirm) [FingerprintTest]::Trace.Add('UnregisterTask')}
function New-ScheduledTaskAction {param([string]$Execute,[string]$Argument) [pscustomobject]@{Execute=$Execute;Argument=$Argument}}
function New-ScheduledTaskTrigger {param([switch]$AtStartup) [pscustomobject]@{AtStartup=$AtStartup}}
function New-ScheduledTaskPrincipal {param($UserId,$LogonType,$RunLevel) [pscustomobject]@{UserId=$UserId}}
function New-ScheduledTaskSettingsSet {param([switch]$AllowStartIfOnBatteries,[switch]$DontStopIfGoingOnBatteries,$ExecutionTimeLimit) [pscustomobject]@{Limit=$ExecutionTimeLimit}}
function Register-ScheduledTask {
    param($TaskName,$Action,$Trigger,$Principal,$Settings,[switch]$Force)
    $global:FpTestDeferredAction=$Action;[FingerprintTest]::Trace.Add('RegisterTask')
}
function Current-Package([string]$published='oem2.inf') {
    [pscustomobject]@{Driver=$published;OriginalFileName=(Join-Path $repo 'Platform/Drivers/elish-fingerprint/elish-fingerprint.inf')}
}
function Old-Package {[pscustomobject]@{Driver='oem1.inf';OriginalFileName="$work/old/elish-fingerprint.inf"}}
function Assert-NoLiveInstall {
    Assert (!([FingerprintTest]::Trace -match ' /install|/restart-device|/enable-device')) 'A live installation/restart/enable was requested.'
}
Reset-Fixture
$needsReboot=$false
& $installer -Action Stage -RootPath $repo -Vendor Goodix -RebootRequired ([ref]$needsReboot) | Out-Null
Assert (([FingerprintTest]::Trace -join ',') -eq 'Create,Vendor,Queue') 'First binding did not select vendor before queuing.'
Assert $needsReboot 'Queued installation did not report the required reboot.'
Assert-NoLiveInstall
Write-Host 'PASS first binding creates root and selects vendor before deferred installation'
Reset-Fixture
& $installer -Action Stage -RootPath $repo | Out-Null
Assert ($global:FpTestWrittenVendor -eq 1) 'No vendor selection did not use the Goodix default.'
Assert (([FingerprintTest]::Trace -join ',') -eq 'Create,Vendor,Queue') 'Default binding bypassed deferred activation.'
Write-Host 'PASS unattended default uses Goodix without prompting'
Reset-Fixture
$global:FpTestExisting=$true;$global:FpTestOldVendor=2;$global:FpTestBound='oem1.inf'
& $installer -Action Stage -RootPath $repo | Out-Null
Assert ($global:FpTestWrittenVendor -eq 2) 'Default selection overwrote the existing FPC vendor.'
Write-Host 'PASS unattended default preserves a persisted FPC selection'
Reset-Fixture
$global:FpTestInventory=@(Current-Package)
& $installer -Action Stage -RootPath $repo -Vendor Goodix | Out-Null
Assert (([FingerprintTest]::Trace -join ',') -eq 'PnP:/delete-driver oem2.inf,Create,Vendor,Queue') 'Unused pre-staging was not removed before root registration.'
Assert-NoLiveInstall
Write-Host 'PASS pre-staged package is removed without force before first binding'
Reset-Fixture
$needsReboot=$true
& $installer -Action Stage -RootPath $repo -StageOnly -RebootRequired ([ref]$needsReboot) | Out-Null
Assert ([FingerprintTest]::Trace.Count -eq 1 -and [FingerprintTest]::Trace[0] -like 'PnP:/add-driver *') 'StageOnly changed a device or queued activation.'
Assert (!$needsReboot) 'StageOnly incorrectly reported a queued activation.'
Assert-NoLiveInstall
Write-Host 'PASS StageOnly preserves devices and vendor selection'
Reset-Fixture
$global:FpTestMissingDependency='QcTrEE'
$failed=$false;try{& $installer -Action Stage -RootPath $repo -Vendor Goodix | Out-Null}catch{$failed=$_.Exception.Message -like '*dependency is not running*'}
Assert ($failed -and [FingerprintTest]::Trace.Count -eq 0) 'Missing TrEE was not rejected before device/store changes.'
Write-Host 'PASS missing TrEE produces an error before any device changes'
Reset-Fixture
$global:FpTestExisting=$true;$global:FpTestRunning=$true;$global:FpTestOldVendor=1;$global:FpTestProblem=0;$global:FpTestBound='oem1.inf'
$global:FpTestInventory=@((Old-Package),(Current-Package))
& $installer -Action Stage -RootPath $repo -Vendor Goodix | Out-Null
Assert (([FingerprintTest]::Trace -join ',') -eq 'PnP:/delete-driver oem2.inf,Vendor,Queue') 'Running upgrade was not deferred.'
Assert-NoLiveInstall
Write-Host 'PASS running upgrade queues the complete package without a live restart'
Reset-Fixture
$global:FpTestExisting=$true;$global:FpTestRunning=$true;$global:FpTestOldVendor=1;$global:FpTestProblem=0;$global:FpTestBound='oem2.inf'
$global:FpTestInventory=@(Current-Package)
& $installer -Action Stage -RootPath $repo -Vendor Goodix | Out-Null
Assert (([FingerprintTest]::Trace -join ',') -eq 'Vendor') 'Already bound package was removed or queued again.'
Write-Host 'PASS identical bound package is retained'
Reset-Fixture
$global:FpTestExisting=$true;$global:FpTestOldVendor=1;$global:FpTestProblem=22;$global:FpTestBound='oem1.inf';$global:FpTestInventory=@(Old-Package)
& $installer -Action Stage -RootPath $repo -Vendor Fpc | Out-Null
Assert (([FingerprintTest]::Trace -join ',') -eq 'Vendor,Queue,RegisterTask') 'Disabled vendor change was not deferred.'
$encoded=($global:FpTestDeferredAction.Argument -split ' ')[-1]
$activation=[Text.Encoding]::Unicode.GetString([Convert]::FromBase64String($encoded))
Assert ($activation -like '* /enable-device *' -and $activation -like '*Unregister-ScheduledTask*') 'Disabled root lacks one-shot deferred activation.'
Assert-NoLiveInstall
Write-Host 'PASS disabled root/vendor change is enabled only by a one-shot next-boot action'
Reset-Fixture
$global:FpTestExisting=$true;$global:FpTestTaskExists=$true
& $installer -RootPath $repo -Action Rollback | Out-Null
Assert (([FingerprintTest]::Trace -join ',') -eq 'UnregisterTask,PnP:/disable-device ROOT\ELISH_FINGERPRINT\0000') 'Rollback retained pending activation.'
Write-Host 'PASS rollback cancels pending activation'

# Exercise the actual full-installer optional boundary with a failing child.
$tokens=$null;$errors=$null
$ast=[Management.Automation.Language.Parser]::ParseFile((Join-Path $repo 'install-all.ps1'),[ref]$tokens,[ref]$errors)
Assert (!$errors.Count) 'Full installer has parse errors.'
$definition=$ast.Find({param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'Install-ElishOptionalFingerprint'},$true)
Assert ($null -ne $definition) 'Optional fingerprint wrapper is missing.'
. ([scriptblock]::Create($definition.Extent.Text))
$RootPath="$work/failing-root";$StageOnly=$false;$FingerprintVendor='Goodix'
Microsoft.PowerShell.Management\New-Item -ItemType Directory -Path "$RootPath/Platform/Scripts" -Force | Out-Null
[IO.File]::WriteAllText("$RootPath/Platform/Scripts/Install-ElishFingerprint.ps1","throw 'deliberate fingerprint fixture failure'")
$script:RebootRequired=$false;$script:RebootDrivers=New-Object 'System.Collections.Generic.List[string]'
Install-ElishOptionalFingerprint
Assert ($script:FingerprintInstallError -eq 'deliberate fingerprint fixture failure') 'Optional failure was not reported.'
Assert ((Get-Content "$env:ProgramData/Elish-Fingerprint/install-errors.log" -Raw) -like '*deliberate fingerprint fixture failure*') 'Optional failure was not logged.'
Assert (!$script:RebootRequired) 'Failed fingerprint install was reported as successfully queued.'
Write-Host 'PASS full installation continues and logs a fingerprint error'
Write-Host "Fixture logs retained in $work"
