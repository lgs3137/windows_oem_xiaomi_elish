#Requires -RunAsAdministrator
# Uses synthetic registry hives and dummy files only. Never loads a driver or
# modifies the running SYSTEM hive, BCD, disks or a real Windows image.
$ErrorActionPreference='Stop'
$repo=(Resolve-Path "$PSScriptRoot/../../..").Path
$helper=Join-Path $repo 'Platform/WinPE/stage-gptguard.cmd'
$mount='HKLM\ELISH_GPT_SYSTEM'
& $env:ComSpec /d /c ('reg query "'+$mount+'" >nul 2>&1')
if($LASTEXITCODE -eq 0){throw 'The offline installer mount is already in use.'}
$work=Join-Path ([IO.Path]::GetTempPath()) ('elish-offline-test-'+[guid]::NewGuid().ToString('N'))
$package=New-Item -ItemType Directory -Path "$work/package"
foreach($name in 'elish-gptguard.sys','elish-gptguard.inf','elish-gptguard.cat') {
    [IO.File]::WriteAllBytes((Join-Path $package $name),[byte[]](1,2,3,4))
}
[IO.File]::WriteAllText((Join-Path $package 'elish-gptguard.inf'),'DriverVer = 01/01/2027,2027.0101.0000.01')
$image='System32/drivers/elish-gptguard-firstboot-2027.0101.0000.01.sys'
function Assert($condition,[string]$message){if(!$condition){throw $message}}
function New-Fixture([string]$name,[switch]$MissingPartmgr,[switch]$DenyWrite) {
    $windows=New-Item -ItemType Directory -Path "$work/$name/Windows/System32/config" -Force
    $windows=(Resolve-Path "$windows/../..").Path
    [IO.File]::WriteAllText("$windows/System32/winload.efi",'dummy fixture')
    New-Item -ItemType Directory -Path "$windows/System32/drivers" | Out-Null
    $seed='Software\ElishOfflineTest_'+[guid]::NewGuid().ToString('N')
    $root=[Microsoft.Win32.Registry]::CurrentUser.CreateSubKey($seed)
    try {
        $select=$root.CreateSubKey('Select')
        try {
            $select.SetValue('Default',2,[Microsoft.Win32.RegistryValueKind]::DWord)
            $select.SetValue('Current',1,[Microsoft.Win32.RegistryValueKind]::DWord)
            $select.SetValue('LastKnownGood',3,[Microsoft.Win32.RegistryValueKind]::DWord)
        } finally {$select.Dispose()}
        for($i=1;$i -le 3;$i++) {
            $cs='ControlSet{0:000}' -f $i
            $class=$root.CreateSubKey("$cs/Control/Class/{4d36e967-e325-11ce-bfc1-08002be10318}".Replace('/','\'))
            try {
                [string[]]$filters=switch($i) {
                    1 {'first';'partmgr';'last'}
                    2 {'partmgr'}
                    3 {'elish-gptguard';'ELISH-GPTGUARD';'Filter With Spaces';'partmgr';'tail'}
                }
                if($MissingPartmgr -and $i -eq 2){$filters=@('unrelated')}
                $class.SetValue('UpperFilters',$filters,[Microsoft.Win32.RegistryValueKind]::MultiString)
            } finally {$class.Dispose()}
            if($i -eq 1) {
                $over=$root.CreateSubKey("$cs\Services\elish-gptguard\StartOverride")
                try {$over.SetValue('0',4,[Microsoft.Win32.RegistryValueKind]::DWord)} finally {$over.Dispose()}
            }
            if($DenyWrite -and $i -eq 2) {
                $svc=$root.CreateSubKey("$cs\Services\elish-gptguard")
                try {
                    $acl=$svc.GetAccessControl()
                    $rule=New-Object Security.AccessControl.RegistryAccessRule([Security.Principal.WindowsIdentity]::GetCurrent().User,[Security.AccessControl.RegistryRights]::SetValue,[Security.AccessControl.AccessControlType]::Deny)
                    $acl.AddAccessRule($rule)
                    $svc.SetAccessControl($acl)
                } finally {$svc.Dispose()}
            }
        }
    } finally {$root.Dispose()}
    try {
        & reg.exe save "HKCU\$seed" "$windows/System32/config/SYSTEM" /y | Out-Null
        if($LASTEXITCODE){throw 'Cannot save synthetic SYSTEM hive.'}
    } finally {
        if($DenyWrite) {
            # .NET Framework's DeleteSubKeyTree opens children for write, so
            # remove the test-only deny ACL after saving it into the fixture.
            $rights=[Security.AccessControl.RegistryRights]::ReadPermissions -bor [Security.AccessControl.RegistryRights]::ChangePermissions
            $svc=[Microsoft.Win32.Registry]::CurrentUser.OpenSubKey("$seed\ControlSet002\Services\elish-gptguard",[Microsoft.Win32.RegistryKeyPermissionCheck]::ReadWriteSubTree,$rights)
            if($svc) {
                try {$acl=$svc.GetAccessControl();$acl.RemoveAccessRuleSpecific($rule);$svc.SetAccessControl($acl)} finally {$svc.Dispose()}
            }
        }
        [Microsoft.Win32.Registry]::CurrentUser.DeleteSubKeyTree($seed)
    }
    return $windows
}
function Run-Installer([string]$windows,[int]$expected) {
    $previous=$ErrorActionPreference
    try {
        $ErrorActionPreference='Continue'
        $output=& $helper $windows $package 2>&1
        $rc=$LASTEXITCODE
    } finally {$ErrorActionPreference=$previous}
    $output | Set-Content "$windows/../installer.log"
    if($rc -ne $expected){$output | Write-Host;throw "Expected installer result $expected, got $rc"}
}
function Read-Fixture([string]$windows) {
    & reg.exe load $mount "$windows/System32/config/SYSTEM" | Out-Null
    if($LASTEXITCODE){throw 'Cannot inspect fixture hive.'}
    $sets=@()
    try {
        for($i=1;$i -le 3;$i++) {
            $cs='ControlSet{0:000}' -f $i
            $key=[Microsoft.Win32.Registry]::LocalMachine.OpenSubKey("ELISH_GPT_SYSTEM\$cs\Control\Class\{4d36e967-e325-11ce-bfc1-08002be10318}")
            try {$filters=$key.GetValue('UpperFilters')} finally {$key.Dispose()}
            $svc=[Microsoft.Win32.Registry]::LocalMachine.OpenSubKey("ELISH_GPT_SYSTEM\$cs\Services\elish-gptguard")
            $item=[ordered]@{ControlSet=$cs;Filters=$filters;Image=$null;Start=$null;Type=$null;Group=$null;StartOverride=$false}
            if($svc) {
                try {
                    $item.Image=$svc.GetValue('ImagePath',$null,[Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
                    $item.Start=$svc.GetValue('Start')
                    $item.Type=$svc.GetValue('Type')
                    $item.Group=$svc.GetValue('Group')
                    $item.StartOverride='StartOverride' -in $svc.GetSubKeyNames()
                } finally {$svc.Dispose()}
            }
            $sets+=[pscustomobject]$item
        }
    } finally {
        & reg.exe unload $mount | Out-Null
        if($LASTEXITCODE){throw 'Cannot unload fixture hive.'}
    }
    return $sets
}
$windows=New-Fixture 'normal path with spaces'
Run-Installer $windows 0
$actual=@(Read-Fixture $windows)
$expected=@('first\0elish-gptguard\0partmgr\0last','elish-gptguard\0partmgr','Filter With Spaces\0elish-gptguard\0partmgr\0tail')
for($i=0;$i -lt 3;$i++) {
    Assert (($actual[$i].Filters -join '\0') -ceq $expected[$i]) "Filter order/preservation failed in $($actual[$i].ControlSet)"
    Assert ($actual[$i].Start -eq 0 -and $actual[$i].Type -eq 1 -and $actual[$i].Group -eq 'Filter') 'Boot service configuration mismatch.'
    Assert ($actual[$i].Image -eq $image.Replace('/','\')) 'Wrong driver image.'
    Assert (!$actual[$i].StartOverride) 'StartOverride survived offline installation.'
}
Assert (Test-Path "$windows/System32/config/SYSTEM.elish-gptguard-before") 'Original hive backup is missing.'
$backupHash=(Get-FileHash "$windows/System32/config/SYSTEM.elish-gptguard-before").Hash
Run-Installer $windows 0
Assert ((Get-FileHash "$windows/System32/config/SYSTEM.elish-gptguard-before").Hash -eq $backupHash) 'Rerun overwrote the original backup.'
Assert ((@(Read-Fixture $windows) | ConvertTo-Json -Depth 4 -Compress) -ceq ($actual | ConvertTo-Json -Depth 4 -Compress)) 'Rerun changed an already configured hive.'
Write-Host 'PASS Default=2, all control sets, filter preservation/order, duplicates, StartOverride, rerun and backup'
$before=@(Read-Fixture $windows) | ConvertTo-Json -Depth 4 -Compress
$imageHash=(Get-FileHash "$windows/$image").Hash
[IO.File]::WriteAllBytes((Join-Path $package 'elish-gptguard.sys'),[byte[]](5,6,7,8))
Run-Installer $windows 1
Assert ((Get-FileHash "$windows/$image").Hash -eq $imageHash) 'A different binary overwrote the same versioned image.'
Assert ((@(Read-Fixture $windows) | ConvertTo-Json -Depth 4 -Compress) -ceq $before) 'Image collision changed the previous service configuration.'
[IO.File]::WriteAllBytes((Join-Path $package 'elish-gptguard.sys'),[byte[]](1,2,3,4))
Write-Host 'PASS a different binary at the same DriverVer cannot overwrite the selected image'
$windows=New-Fixture 'missing-partmgr' -MissingPartmgr
$before=@(Read-Fixture $windows) | ConvertTo-Json -Depth 4 -Compress
Run-Installer $windows 1
Assert ((@(Read-Fixture $windows) | ConvertTo-Json -Depth 4 -Compress) -ceq $before) 'Preflight failure changed SYSTEM.'
Assert (!(Test-Path "$windows/$image")) 'Preflight failure copied the driver.'
Write-Host 'PASS missing partmgr stops without registry/file changes'
$windows=New-Fixture 'write-failure' -DenyWrite
$before=@(Read-Fixture $windows) | ConvertTo-Json -Depth 4 -Compress
Run-Installer $windows 1
Assert ((@(Read-Fixture $windows) | ConvertTo-Json -Depth 4 -Compress) -ceq $before) 'Write failure did not roll back earlier control-set changes.'
Write-Host 'PASS write failure rolls back the entire synthetic SYSTEM hive'
Write-Host "Fixture logs retained in $work"
