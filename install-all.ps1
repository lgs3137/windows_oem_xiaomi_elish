param(
    [ValidateSet('Status','Stage','Rollback')][string]$Fingerprint,
    [ValidateSet('Default','Goodix','Fpc','Skip')][string]$FingerprintVendor,
    [ValidateSet('Status','Stage','Rollback')][string]$GptGuard,
    [ValidateSet('Check','Stage','Prepare','Providers','Power','TrialPower','Bus','Switch','RepairMft','Rollback','Npu','NpuOff','Status','Test','TestNpu','DirectML','Update','TrEE','TestTrEE')]
    [string]$Qcdx,
    [ValidateSet('Gpio','Sensors','RollbackGpio','RollbackSensors','Status')]
    [string]$Lid,
    [string]$RootPath = ($PSScriptRoot),
    [switch]$StageOnly,
    [switch]$NoRebootPrompt,
    [int]$AutoRebootSeconds = 0,
    [switch]$SkipKona,
    [switch]$FirstBoot,
    [switch]$ElevatedChild,
    [switch]$OnlyCamera,
    [switch]$OnlyTouch,
    [switch]$OnlyKeyboard,
    [switch]$CameraBattery,
    [switch]$CameraDsp,
    [ValidateSet('Backend','AvStream','Battery','Torch')][string]$CameraRollback,
    [ValidateSet('Status','Stage','Rollback')][string]$CameraSmmu,
    [ValidateSet('AndroidIfe1','LinuxIfe','LinuxIfePaired','KonaHlos')][string]$CameraProfile
)
if ($args.Count) { throw ('Unexpected installer arguments: '+($args -join ' ')) }
$ErrorActionPreference='Stop'
if (($OnlyTouch -or $OnlyKeyboard) -and ($Fingerprint -or $FingerprintVendor -or $GptGuard -or $Qcdx -or $Lid -or
    $FirstBoot -or $OnlyCamera -or $CameraBattery -or $CameraDsp -or $CameraRollback -or $CameraSmmu -or $CameraProfile -or $SkipKona)) {
    throw 'Use -OnlyTouch or -OnlyKeyboard as a separate maintenance action.'
}
if ($OnlyTouch -and $OnlyKeyboard) { throw 'Choose one maintenance package at a time.' }
if ($FirstBoot -and ($StageOnly -or $Qcdx -or $Lid -or $OnlyCamera -or $CameraDsp -or $CameraRollback -or $CameraSmmu -or $SkipKona)) {
    throw 'Use -FirstBoot only after WinPE has injected the platform packages.'
}
# First boot must never wait for interactive input, even when called directly.
if ($FirstBoot) {
    $NoRebootPrompt=$true
    if (!$PSBoundParameters.ContainsKey('AutoRebootSeconds')) { $AutoRebootSeconds=30 }
}
# Keep any failure visible in the foreground console (pause only when a real
# interactive console owns stdin, so SSH/automated runs never block) and in the
# payload log C:\windows_oem_xiaomi_elish\elish_firstboot.log.
trap {
    $trapMessage = $_.Exception.Message
    Write-Host ''
    Write-Host ('[失败] ' + $trapMessage) -ForegroundColor Red
    if ($_.ScriptStackTrace) { Write-Host $_.ScriptStackTrace -ForegroundColor DarkGray }
    if ($FirstBoot) {
        $trapLog = Join-Path $env:SystemDrive 'windows_oem_xiaomi_elish\elish_firstboot.log'
        try {
            [void][IO.Directory]::CreateDirectory((Split-Path -Parent $trapLog))
            [IO.File]::AppendAllText($trapLog, ((Get-Date -Format s) + ' [FAILED] ' + $trapMessage + [Environment]::NewLine), [Text.Encoding]::Default)
        } catch { }
        try { Stop-Transcript | Out-Null } catch { }
        Write-Host ('首次启动驱动初始化未完成，未安排自动重启。请保留此窗口，并按 ' + $trapLog + ' 排查。') -ForegroundColor Yellow
        try {
            if ($Host.Name -eq 'ConsoleHost' -and -not [Console]::IsInputRedirected) {
                Write-Host '按 Enter 键关闭此窗口。' -ForegroundColor Yellow
                [void](Read-Host)
            }
        } catch { }
    }
    exit 1
}
# The fingerprint vendor cannot be probed in WinPE or before the sensor driver
# is bound. The installer media carries the pre-confirmed choice; 'Default'
# resolves it from that file instead of ever prompting. Unknown media safely
# degrades to stage-only (Skip). Maintenance actions (-Fingerprint) keep their
# explicit-vendor semantics.
if (!$Fingerprint -and (!$FingerprintVendor -or $FingerprintVendor -eq 'Default')) {
    $vendorConfig=Join-Path $RootPath 'Platform/WinPE/fingerprint-vendor.txt'
    $vendorChoice=''
    if (Test-Path -LiteralPath $vendorConfig -PathType Leaf) {
        $vendorChoice=(([IO.File]::ReadAllText($vendorConfig)) -replace '^\uFEFF','').Trim()
    }
    if ($vendorChoice -in 'Goodix','Fpc','Skip') { $FingerprintVendor=$vendorChoice }
    elseif ($FirstBoot) { $FingerprintVendor='Skip' }
    else { $FingerprintVendor='' }
}
# Maintenance actions must never fall through to the full installation.
if ($CameraProfile -and $CameraSmmu -ne 'Stage') { throw 'Use -CameraProfile with -CameraSmmu Stage.' }
if ($CameraRollback -or $CameraSmmu) {
    if (($CameraRollback -and $CameraSmmu) -or $Qcdx -or $Lid -or $CameraBattery -or $CameraDsp -or
        $OnlyCamera -or $StageOnly -or $SkipKona -or $AutoRebootSeconds) {
        throw 'Use -CameraRollback or -CameraSmmu as a separate maintenance action.'
    }
}
if ($CameraBattery -and !$OnlyCamera) { throw 'Use -CameraBattery with -OnlyCamera.' }

# Always relaunch this installer with a high-integrity token before touching
# DriverStore, System32, BCD, certificates or HKLM. An account named
# "Administrator" is not necessarily running an elevated PowerShell token.
function Request-ElishDeferredPackage([string]$Directory) {
        if (!('ElishDeferredInstall' -as [type])) {
            Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
public static class ElishDeferredInstall {
    [DllImport("newdev.dll",CharSet=CharSet.Unicode,SetLastError=true)]
    static extern bool DiInstallDriverW(IntPtr hwnd,string path,uint flags,out bool restart);
    public static bool Queue(string path) {
        bool restart;
        if (!DiInstallDriverW(IntPtr.Zero,path,0x40,out restart)) // DIIRFLAG_INSTALL_AS_SET
            throw new Win32Exception(Marshal.GetLastWin32Error());
        return restart;
    }
}
'@
        }
    [ElishDeferredInstall]::Queue($Directory)
}

function ConvertTo-PsSingleQuotedLiteral {
    param([Parameter(Mandatory = $true)][string]$Value)
    return "'" + $Value.Replace("'", "''") + "'"
}

function Test-ElishProcessElevated {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Repair-ElishSystemClock {
    # Fresh installs can boot with a 2024 clock while the packaged driver
    # certificate only becomes valid in 2026. WinVerifyTrust then treats every
    # catalog as invalid (Get-AuthenticodeSignature reports UnknownError) and
    # blocks all driver verification. Move a clearly stale clock into the
    # packaged certificate's validity window; network time and elish-rtc
    # correct it afterwards.
    $certPath = Join-Path $RootPath 'Platform/Drivers/ElishTestDriverCert.cer'
    if (!(Test-Path -LiteralPath $certPath -PathType Leaf)) { return }
    try {
        $cert = Get-PfxCertificate -FilePath $certPath
        $now = Get-Date
        if ($now -lt $cert.NotBefore -or $now -gt $cert.NotAfter) {
            $target = $cert.NotBefore.AddDays(1)
            Set-Date -Date $target -ErrorAction Stop | Out-Null
            Write-Host ('Adjusted stale system clock ' + $now.ToString('yyyy-MM-dd HH:mm') + ' -> ' + $target.ToString('yyyy-MM-dd HH:mm') + ' to match the packaged signing certificate validity window.') -ForegroundColor Yellow
        }
    } catch {
        Write-Warning ('Cannot adjust the stale system clock before signature checks: ' + $_.Exception.Message)
    }
}

if (-not (Test-ElishProcessElevated)) {
    if ($env:ELISH_INSTALL_ELEVATION_RELAUNCHED -eq '1' -or $ElevatedChild) {
        throw 'The elevated child process still does not have an Administrator token. Check UAC policy and launch Windows PowerShell as Administrator.'
    }
    $scriptFull = [IO.Path]::GetFullPath($PSCommandPath)
    $rootFull = [IO.Path]::GetFullPath($RootPath)
    $workingFull = [IO.Path]::GetFullPath((Get-Location).Path)

    if ($FirstBoot) {
        # Single-shot first-logon runtime binding. Relaunch elevated in a
        # visible console window (no hidden window, no output redirection):
        # the elevated child writes
        # C:\windows_oem_xiaomi_elish\elish_firstboot.log with its own
        # transcript. This parent waits for the child and never schedules a
        # retry reboot, so one failing pass can never create a boot loop.
        $windowsPowerShell = Join-Path $env:WINDIR 'System32\WindowsPowerShell\v1.0\powershell.exe'
        if (-not (Test-Path -LiteralPath $windowsPowerShell -PathType Leaf)) {
            throw "Windows PowerShell 5.1 executable was not found: $windowsPowerShell"
        }
        $bootLog = Join-Path $env:SystemDrive 'windows_oem_xiaomi_elish\elish_firstboot.log'
        Write-Host '首次启动驱动安装需要管理员权限：正在打开提升权限的安装窗口，请在 UAC 对话框中选择“是”。' -ForegroundColor Yellow
        $childArguments = '-NoProfile -ExecutionPolicy Bypass -File "' + $scriptFull + '" -RootPath "' + $rootFull + '" -FirstBoot -NoRebootPrompt -FingerprintVendor ' + $FingerprintVendor + ' -AutoRebootSeconds ' + $AutoRebootSeconds + ' -ElevatedChild'
        $elevatedProcess = $null
        try {
            $elevatedProcess = Start-Process -FilePath $windowsPowerShell -ArgumentList $childArguments -Verb RunAs -WindowStyle Maximized -WorkingDirectory $workingFull -Wait -PassThru -ErrorAction Stop
        } catch {
            $message = 'ELISH FIRSTBOOT: cannot elevate the provisioning process: ' + $_.Exception.Message
            try { [IO.File]::AppendAllText($bootLog, $message + [Environment]::NewLine, [Text.Encoding]::Default) } catch {}
            throw $message
        }
        if ($elevatedProcess.ExitCode -eq 0) { return }
        $message = 'ELISH FIRSTBOOT: elevated pass failed with exit code ' + $elevatedProcess.ExitCode + '. See ' + $bootLog
        try { [IO.File]::AppendAllText($bootLog, $message + [Environment]::NewLine, [Text.Encoding]::Default) } catch {}
        throw $message
    }

    $invoke = '& ' + (ConvertTo-PsSingleQuotedLiteral $scriptFull) + ' -RootPath ' + (ConvertTo-PsSingleQuotedLiteral $rootFull)
    if ($Qcdx) { $invoke += ' -Qcdx ' + $Qcdx }
    if ($Lid) { $invoke += ' -Lid ' + $Lid }
    if ($StageOnly) { $invoke += ' -StageOnly' }
    if ($NoRebootPrompt) { $invoke += ' -NoRebootPrompt' }
    if ($AutoRebootSeconds -ne 0) { $invoke += ' -AutoRebootSeconds ' + $AutoRebootSeconds }
    if ($SkipKona) { $invoke += ' -SkipKona' }
    if ($FirstBoot) { $invoke += ' -FirstBoot' }
    if ($Fingerprint) { $invoke += ' -Fingerprint ' + $Fingerprint }
    if ($FingerprintVendor) { $invoke += ' -FingerprintVendor ' + $FingerprintVendor }
    if ($GptGuard) { $invoke += ' -GptGuard ' + $GptGuard }
    if ($OnlyCamera) { $invoke += ' -OnlyCamera' }
    if ($OnlyTouch) { $invoke += ' -OnlyTouch' }
    if ($OnlyKeyboard) { $invoke += ' -OnlyKeyboard' }
    if ($CameraBattery) { $invoke += ' -CameraBattery' }
    if ($CameraDsp) { $invoke += ' -CameraDsp' }
    if ($CameraRollback) { $invoke += ' -CameraRollback ' + $CameraRollback }
    if ($CameraSmmu) { $invoke += ' -CameraSmmu ' + $CameraSmmu }
    if ($CameraProfile) { $invoke += ' -CameraProfile ' + $CameraProfile }

    $childScript = @"
`$ErrorActionPreference = 'Stop'
`$env:ELISH_INSTALL_ELEVATION_RELAUNCHED = '1'
Set-Location -LiteralPath $(ConvertTo-PsSingleQuotedLiteral $workingFull)
try {
    $invoke
    exit 0
}
catch {
    Write-Host ('ELISH INSTALL FAILED: ' + `$_.Exception.Message) -ForegroundColor Red
    if (`$_.ScriptStackTrace) { Write-Host `$_.ScriptStackTrace }
    exit 1
}
"@
    $encoded = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($childScript))
    $windowsPowerShell = Join-Path $env:WINDIR 'System32\WindowsPowerShell\v1.0\powershell.exe'
    if (-not (Test-Path -LiteralPath $windowsPowerShell -PathType Leaf)) {
        throw "Windows PowerShell 5.1 executable was not found: $windowsPowerShell"
    }

    Write-Host '当前 PowerShell 不是提升权限的管理员进程，正在请求 UAC 提权。' -ForegroundColor Yellow
    Write-Host '请在 UAC 对话框中选择“是”；安装操作将在提升权限的新窗口中继续。' -ForegroundColor Yellow
    try {
        $elevatedProcess = Start-Process -FilePath $windowsPowerShell `
            -ArgumentList "-NoProfile -ExecutionPolicy Bypass -EncodedCommand $encoded" `
            -Verb RunAs -WorkingDirectory $workingFull -Wait -PassThru -ErrorAction Stop
    }
    catch {
        throw "无法获得管理员提升权限（可能取消了 UAC）：$($_.Exception.Message)"
    }
    if ($elevatedProcess.ExitCode -ne 0) {
        throw "提升权限的安装进程返回失败代码 $($elevatedProcess.ExitCode)。请查看新窗口中的具体错误。"
    }
    return
}

if ($FirstBoot) {
    # Single-shot runtime binding triggered by the WinPE RunOnce entry. Remove
    # any stale registration first so a failure can never cause another boot
    # pass, repair a stale clock for signature verification, and make sure the
    # online BCD store keeps accepting test-signed drivers after the reboot.
    foreach ($key in 'HKLM:/SOFTWARE/Microsoft/Windows/CurrentVersion/Run','HKLM:/SOFTWARE/Microsoft/Windows/CurrentVersion/RunOnce') {
        Remove-ItemProperty -LiteralPath $key -Name 'ElishAutoInstallDrivers' -ErrorAction SilentlyContinue
    }
    $stateDir = Join-Path $env:ProgramData 'Elish-Install'
    New-Item -ItemType Directory -Path $stateDir -Force | Out-Null
    # Foreground progress window: the WinPE RunOnce entry launches this script
    # visibly and keeps the window open, and every line is also appended to
    # windows_oem_xiaomi_elish\elish_firstboot.log for later inspection.
    $bootLog = Join-Path $env:SystemDrive 'windows_oem_xiaomi_elish\elish_firstboot.log'
    [void][IO.Directory]::CreateDirectory((Split-Path -Parent $bootLog))
    try { $Host.UI.RawUI.WindowTitle = 'Elish 首次启动驱动与固件安装（请勿关闭或操作设备）' } catch { }
    try { Start-Transcript -Path $bootLog -Append -Force | Out-Null } catch { Write-Warning ('Cannot start the first-boot log: ' + $_.Exception.Message) }
    Write-Host '============================================================' -ForegroundColor Cyan
    Write-Host ' Xiaomi Pad 5 Pro (elish) 首次启动驱动与固件安装' -ForegroundColor Cyan
    Write-Host ' 正在配置驱动与固件（约 1-2 分钟），请保持此窗口在最前面。' -ForegroundColor Yellow
    Write-Host ' 期间请不要关闭窗口、不要重启或关机；完成后会自动重启一次。' -ForegroundColor Yellow
    Write-Host (' 完整日志: ' + $bootLog)
    Write-Host '============================================================' -ForegroundColor Cyan
    Write-Host ('=== Elish first-boot single-pass runtime binding (' + (Get-Date -Format s) + ') ===')
    & bcdedit.exe /set '{default}' testsigning on | Out-Null
    & bcdedit.exe /set '{default}' nointegritychecks on | Out-Null
}

Repair-ElishSystemClock

if ($Fingerprint) {
    if ($GptGuard -or $Qcdx -or $Lid -or $OnlyCamera -or $CameraDsp -or $CameraBattery -or $CameraRollback -or $CameraSmmu -or $FirstBoot -or $SkipKona) {
        throw 'Use -Fingerprint as a separate maintenance action.'
    }
    $options=@{Action=$Fingerprint;RootPath=$RootPath;StageOnly=$StageOnly}
    if($FingerprintVendor -eq 'Skip'){$options.StageOnly=$true}
    elseif($FingerprintVendor -in 'Goodix','Fpc'){$options.Vendor=$FingerprintVendor}
    & (Join-Path $RootPath 'Platform/Scripts/Install-ElishFingerprint.ps1') @options
    if($Fingerprint -ne 'Status' -and !$options.StageOnly -and $AutoRebootSeconds -gt 0){& shutdown.exe /r /t $AutoRebootSeconds}
    return
}

if ($GptGuard) {
    if ($Qcdx -or $Lid -or $OnlyCamera -or $CameraDsp -or $CameraBattery -or $CameraRollback -or $CameraSmmu -or $FirstBoot -or $SkipKona) {
        throw 'Use -GptGuard as a separate maintenance action.'
    }
    & (Join-Path $RootPath 'Platform/Scripts/Install-ElishGptGuard.ps1') -Action $GptGuard -RootPath $RootPath -StageOnly:$StageOnly
    if ($GptGuard -ne 'Status' -and !$StageOnly -and $AutoRebootSeconds -gt 0) { & shutdown.exe /r /t $AutoRebootSeconds }
    return
}

#region 磁吸键盘盖、传感器和 GPIO 维护
function Invoke-ElishLid {
    param([Parameter(Mandatory)][string]$RootPath,
          [ValidateSet('Gpio','Sensors','RollbackGpio','RollbackSensors','Status')]
          [Parameter(Mandatory)][string]$Action, [switch]$StageOnly)
    $ErrorActionPreference='Stop'
    $svc='HKLM:/SYSTEM/CurrentControlSet/Services'
    $repo=Join-Path $env:SystemRoot 'System32/DriverStore/FileRepository'
    $state=Join-Path $env:ProgramData 'Elish-Lid'
    function Test-ElishGpioOrder($file) {
        # TLMM south, west, north must precede the inaccessible +0xd00000 tile.
        $hex=[BitConverter]::ToString([IO.File]::ReadAllBytes($file))
        return $hex.Contains('00-00-50-00-00-00-10-00-00-00-90-00-00-00-D0-00-00-E0-D1-00')
    }
    function Resolve-ElishImage($relative) {
        Join-Path $env:SystemRoot ($relative -replace '^\\SystemRoot\\','')
    }
    if ($Action -eq 'Status') {
        $boot=(Get-CimInstance Win32_OperatingSystem).LastBootUpTime
        Write-Host "Boot $boot"
        Get-ChildItem HKLM:/HARDWARE/ACPI -Recurse | Where-Object { $_.Name -match '\\(ELISHLID|ELISHHID|ELISHSNS)\\[0-9A-F]{8}$' } | ForEach-Object { Write-Host $_.Name }
        foreach ($name in 'qcgpio','ElishSensors','elish-keyboard') {
            if (!(Test-Path -LiteralPath "$svc/$name")) { Write-Host "$name 尚未绑定"; continue }
            $d=Get-CimInstance Win32_SystemDriver -Filter "Name='$name'"
            $selected=(Get-ItemProperty "$svc/$name").ImagePath
            $file=Resolve-ElishImage $selected
            Write-Host "$name $($d.State) selected=$selected SHA256=$((Get-FileHash -LiteralPath $file).Hash)"
            if ($name -eq 'qcgpio') { Write-Host "NorthFirst=$(Test-ElishGpioOrder $file)" }
        }
        Get-PnpDevice -PresentOnly | Where-Object { $_.InstanceId -match 'PNP0C0D|ELIS0009|QCOM250D|^USB\\VID_3206&PID_3FFC&MI_' -or $_.Status -eq 'Error' } | Format-Table Status,InstanceId,Service
        Get-Content "$env:SystemRoot/Temp/elish-sensors.log" -ErrorAction SilentlyContinue | Where-Object { $_ -match 'lid:|first submit|PrepareHardware' } | Select-Object -Last 20
        Get-WinEvent -FilterHashtable @{LogName='System';ProviderName='Microsoft-Windows-Kernel-Power';Id=506,507;StartTime=$boot} -MaxEvents 8 -ErrorAction SilentlyContinue | Format-List TimeCreated,Id,Message
        return
    }
    $rollback=$Action.StartsWith('Rollback',[StringComparison]::OrdinalIgnoreCase)
    $gpio=$Action -like '*Gpio'
    if ($gpio) {
        $name='qcgpio'; $inf='qcgpio8250'; $sys='qcgpio'; $folder='Platform/QCDX/qcgpio'
        $pattern='^(?:\\SystemRoot\\)?System32\\DriverStore\\FileRepository\\qcgpio8250\.inf_arm64_[a-f0-9]{16}\\qcgpio\.sys$'
    } else {
        $name='ElishSensors'; $inf=$sys='elish-sensors'; $folder='Platform/Drivers/elish-sensors'
        $pattern='^(?:\\SystemRoot\\)?System32\\drivers\\elish-sensors(?:-[a-f0-9]{64})?\.sys$'
    }
    $key="$svc/$name"
    $bound=Test-Path -LiteralPath $key
    if ($rollback -and !$bound) { throw "找不到可回退的服务 $name" }
    if ($bound -and !$StageOnly) {
        $old=(Get-ItemProperty -LiteralPath $key).ImagePath
        if ($old -notmatch $pattern) { throw "Unrecognized $name image $old" }
        $oldHash=(Get-FileHash -LiteralPath (Resolve-ElishImage $old)).Hash
    }
    $snapshot=Join-Path $state "$name.json"
    if ($rollback) {
        if ($StageOnly) {throw 'Use rollback separately'}
        $previous=Get-Content -Raw -LiteralPath $snapshot | ConvertFrom-Json
        $next=$previous.Old
        if ($next -notmatch $pattern -or $old -ine $previous.New -or
            (Get-FileHash -LiteralPath (Resolve-ElishImage $next)).Hash -ne $previous.Hash) { throw 'Rollback baseline mismatch' }
        if ($gpio -and (Get-ChildItem HKLM:/HARDWARE/ACPI -Recurse | Where-Object PSChildName -eq 'ELISHLID') -and
            !(Test-ElishGpioOrder (Resolve-ElishImage $next))) { throw 'Restore original UEFI before reverting GPIO' }
    } else {
        $package=Join-Path $RootPath $folder
        $files=@("$inf.inf","$sys.sys","$sys.cat")
        $hash=@{}
        foreach ($f in $files) { $hash[$f]=(Get-FileHash -LiteralPath "$package/$f").Hash }
        if ($gpio -and !(Test-ElishGpioOrder "$package/$sys.sys")) {throw 'Unsafe GPIO tile order'}
        foreach ($f in "$sys.sys","$sys.cat") {
            $sig=Get-AuthenticodeSignature -LiteralPath "$package/$f"
            if ($sig.Status -ne 'Valid' -or !(Test-Path "Cert:/LocalMachine/TrustedPublisher/$($sig.SignerCertificate.Thumbprint)")) {throw "Untrusted $f"}
        }
        & pnputil.exe /add-driver "$package/$inf.inf"
        if ($LASTEXITCODE -notin 0,259,3010) { throw "Staging $name failed ($LASTEXITCODE)" }
        $found=@(Get-ChildItem -LiteralPath $repo -Directory -Filter "$inf.inf_arm64_*" | Where-Object {
            $dir=$_.FullName
            if ($_.Attributes -band [IO.FileAttributes]::ReparsePoint) { return $false }
            foreach ($f in $files) {
                if (!(Test-Path -LiteralPath "$dir/$f" -PathType Leaf) -or
                    (Get-FileHash -LiteralPath "$dir/$f").Hash -ne $hash[$f]) { return $false }
            }
            return $true
        })
        if ($found.Count -ne 1) {throw "No unique verified $name package"}
        $source=Join-Path $found[0].FullName "$sys.sys"
        $digest=$hash["$sys.sys"]
        Write-Host "Verified $source SHA256=$digest"
        if ($StageOnly) {return}
        if (!$bound) {Write-Host "$name 已暂存，等待重启后由 PnP 绑定。"; return}
        if ($oldHash -eq $digest) {Write-Host "$name 已选用相同版本，保留现有回退记录。"; return}
        if ($gpio) {
            $next=$source.Substring($env:SystemRoot.Length+1)
        } else {
            $next="\SystemRoot\System32\drivers\elish-sensors-$digest.sys"
            $to=Resolve-ElishImage $next
            if (!(Test-Path -LiteralPath $to)) { [IO.File]::Copy($source,$to,$false) }
            if ((Get-FileHash -LiteralPath $to).Hash -ne $digest) {throw 'Sensor copy mismatch'}
        }
        if ($next -notmatch $pattern) { throw "Invalid target $next" }
        New-Item -ItemType Directory -Force -Path $state | Out-Null
        $record=[ordered]@{Old=$old;Hash=$oldHash;New=$next}
        $record | ConvertTo-Json | Set-Content -LiteralPath "$snapshot.tmp" -Encoding UTF8
        if (Test-Path -LiteralPath $snapshot) {
            [IO.File]::Replace("$snapshot.tmp",$snapshot,"$snapshot.$([guid]::NewGuid()).bak")
        } else { [IO.File]::Move("$snapshot.tmp",$snapshot) }
    }
    if ((Get-ItemProperty -LiteralPath $key).ImagePath -ine $old) {throw 'Service changed during staging'}
    try {
        Set-ItemProperty -LiteralPath $key -Name ImagePath -Type ExpandString -Value $next
        (Get-Item $key).Flush()
        if ((Get-ItemProperty -LiteralPath $key).ImagePath -ine $next) {throw 'Image selection failed'}
    } catch {
        Set-ItemProperty -LiteralPath $key -Name ImagePath -Type ExpandString -Value $old
        (Get-Item $key).Flush()
        throw
    }
    Write-Host "Next boot $name $next. Snapshot $snapshot"
}

#endregion

#region QCDX, Venus and CDSP
function Invoke-ElishQcdx {
    param([Parameter(Mandatory)][string]$RootPath,[Parameter(Mandatory)][string]$Phase,[int]$RebootSeconds=0)
    $ErrorActionPreference='Stop'
    $ProgressPreference='SilentlyContinue'
    $pkg = (Join-Path $RootPath 'Platform/QCDX')
    $svc = 'HKLM:/SYSTEM/CurrentControlSet/Services'
    $save = Join-Path $env:ProgramData 'Elish-QCDX'
    $baseline = Join-Path $save 'display-before.json'
    $devices = @(Get-CimInstance Win32_PnPEntity | Where-Object DeviceID -match '2509|2519|251B|253A|2576|258C|2560|HVX698|ELISH_NPU|ELISHGPU|BASICDISPLAY|250D|2511|258D')
    $providers = @('qcsyscache','qcpil','qcsmmu-main','qcsmmu-gpu')
    $providerServices=@{'qcsyscache'='qcsyscache';'qcpil'='qcPILC';'qcsmmu-main'='qcsmmu0';'qcsmmu-gpu'='qcsmmu';'qcpep'='qcpep_8480';'qcgpio'='qcgpio';'qci2c'='qci2c'}
    function Get-ElishDiagnostic($source,$name) {
        $path=Join-Path $RootPath "Sources/$source/tools/bin/$name"
        if (!(Test-Path -LiteralPath $path -PathType Leaf)) { throw "Missing diagnostic $path. Build QCDX and use the source checkout." }
        return $path
    }
    function Get-ElishStart($name) { (Get-ItemProperty "$svc/$name" -ErrorAction SilentlyContinue).Start }
    function Set-ElishStart($name,$value) {
        if ($null -ne $value -and (Test-Path "$svc/$name")) { Set-ItemProperty "$svc/$name" -Name Start -Value ([int]$value) -Type DWord }
    }
    function Add-ElishPackage($name) {
        $inf=@(Get-ChildItem -LiteralPath (Join-Path $pkg $name) -Filter *.inf)
        if ($inf.Count -ne 1) { throw "Invalid package $name" }
        $infHash=(Get-FileHash -LiteralPath $inf[0].FullName).Hash
        $repo=Join-Path $env:SystemRoot 'System32/DriverStore/FileRepository'
        $present=@(Get-ChildItem -LiteralPath $repo -Directory -Filter "$($inf[0].Name)_arm64_*" -ErrorAction SilentlyContinue | Where-Object {
            !($_.Attributes -band [IO.FileAttributes]::ReparsePoint) -and
            (Test-Path -LiteralPath (Join-Path $_.FullName $inf[0].Name) -PathType Leaf) -and
            (Get-FileHash -LiteralPath (Join-Path $_.FullName $inf[0].Name)).Hash -eq $infHash
        })
        if ($present.Count) { Write-Host "Already staged $name"; return }
        $options=@('/add-driver',$inf[0].FullName)
        & pnputil.exe @options
        if ($LASTEXITCODE -notin 0,259,3010) { throw "PnPUtil $name failed ($LASTEXITCODE)" }
        Write-Host "Staged only $name ($LASTEXITCODE)"
    }
    function Set-ElishNextImage($service,$file) {
        $key="$svc/$service"
        $before=Get-ItemProperty -LiteralPath $key
        if (!$before.ImagePath) { throw "No existing service image for $service. Staged only." }
        $next='\SystemRoot\'+$file.Substring($env:SystemRoot.TrimEnd('\').Length+1)
        # Preserve the relative BOOT_START paths used by PEP and GPIO on Elish.
        if ($service -in 'qcpep_8480','qcgpio' -and $before.Start -eq 0) {
            $next=$next.Substring('\SystemRoot\'.Length)
        }
        $before | Select-Object ImagePath,Start,ElishAutoStart | ConvertTo-Json | Set-Content "$snap/$service.json" -Encoding UTF8
        Set-ItemProperty -LiteralPath $key -Name ImagePath -Type ExpandString -Value $next
        if ((Get-ItemProperty $key).ImagePath -ine $next) { throw "Failed to select $service image" }
        Write-Host "Next boot $service $next. Previous settings saved under $snap"
    }
    function Request-ElishBootBinding($name) {
        $restart=Request-ElishDeferredPackage (Join-Path $pkg $name)
        $packageRoot=Join-Path $pkg $name
        $files=@(Get-ChildItem $packageRoot -File -Recurse | ForEach-Object { $_.FullName.Substring($packageRoot.Length+1) })
        $null=Get-ElishStagedFolder $name $files
        Write-Host "Queued complete $name package for next-boot PnP selection. NeedReboot=$restart. Verify Status and Test."
    }
    function Get-ElishGpuVersion {
        $v=[Diagnostics.FileVersionInfo]::GetVersionInfo("$pkg/GPU/qcdxkm8280.sys")
        $actual=[Version]::new($v.FileMajorPart,$v.FileMinorPart,$v.FileBuildPart,$v.FilePrivatePart)
        $line=Select-String -LiteralPath "$pkg/GPU/qcdx8280.inf" -Pattern '^DriverVer *=[^,]+, *([0-9.]+)'
        if (!$line -or [version]$line.Matches[0].Groups[1].Value -ne $actual) {throw 'GPU INF and KMD version mismatch'}
        return $actual
    }
    function Repair-ElishMftBootMode {
        # MFPlat omits registered hardware encoders on Windows To Go. This OS
        # setting cannot safely be changed unconditionally by an INF AddReg.
        $key='HKLM:/SYSTEM/CurrentControlSet/Control'
        $name='PortableOperatingSystem'
        $control=Get-Item -LiteralPath $key
        if ($control.GetValue($name,0) -eq 0) { return }
        if ($control.GetValueKind($name) -ne 'DWord' -or $control.GetValue($name) -ne 1) {
            throw 'Unexpected PortableOperatingSystem value. No boot setting changed.'
        }
        try {
            $product=Get-CimInstance Win32_ComputerSystemProduct
            $disk=@(Get-Partition -DriveLetter $env:SystemDrive.Substring(0,1) | Get-Disk)
        } catch {
            Write-Warning "Portable mode preserved. Could not verify UFS boot. $_"
            return
        }
        if ($product.Vendor -ne 'Xiaomi' -or $product.Version -ne 'elish' -or
            $disk.Count -ne 1 -or $disk[0].BusType -ne 'UFS' -or !$disk[0].IsBoot -or !$disk[0].IsSystem -or
            !($devices | Where-Object DeviceID -like 'ACPI\QCOM253A\*' )) {
            Write-Warning 'Portable mode preserved. Cannot confirm elish with internal UFS boot and system partitions. Hardware MFTs may be hidden.'
            return
        }
        $backup=Join-Path $snap 'mft-boot-mode.json'
        @{Key=$key;Name=$name;Previous=1;Type='DWord';Disk=$disk[0].Number} | ConvertTo-Json | Set-Content -LiteralPath $backup -Encoding UTF8
        Set-ItemProperty -LiteralPath $key -Name $name -Type DWord -Value 0
        if ((Get-ItemProperty -LiteralPath $key).PortableOperatingSystem -ne 0) {throw 'Failed to verify internal boot mode'}
        Write-Host "Corrected PortableOperatingSystem from 1 to 0 for internal elish UFS. Restart media apps. Backup $backup"
    }
    function Set-ElishNextGpu {
        # Avoid mixing a new KMD with stale user-mode modules.
        $dev=@($devices | Where-Object { $_.Service -eq 'QCDX' -and $_.DeviceID -match 'QCOM253A|DEV_253A' })
        if ($dev.Count -ne 1) { throw 'GPU staged only. Reboot for initial PnP binding before updating the KMD.' }
        $class=(Get-ItemProperty "HKLM:/SYSTEM/CurrentControlSet/Enum/$($dev[0].DeviceID)").Driver
        $bound=(Get-ItemProperty "HKLM:/SYSTEM/CurrentControlSet/Control/Class/$class").InfPath
        $repo=Join-Path $env:SystemRoot 'System32/DriverStore/FileRepository'
        $dirs=@(Get-ChildItem $repo -Directory -Filter 'qcdx8280.inf_arm64_*' | Where-Object { !($_.Attributes -band [IO.FileAttributes]::ReparsePoint) })
        $sys='qcdxkm8280.sys'
        $hash=(Get-FileHash "$pkg/GPU/$sys").Hash
        $infHash=(Get-FileHash "$env:SystemRoot/INF/$bound").Hash
        $original=$null
        foreach ($dir in $dirs) {
            if ((Get-FileHash "$($dir.FullName)/qcdx8280.inf").Hash -eq $infHash) { $original=$dir.FullName }

        }
        $rebind=$infHash -ne (Get-FileHash "$pkg/GPU/qcdx8280.inf").Hash
        if (!$original) { throw 'Unable to verify staged and bound GPU packages' }
        foreach ($file in Get-ChildItem "$pkg/GPU" -File | Where-Object Extension -notin '.inf','.cat','.sys') {
            if ($file.Name -match '^qcdxkmbase8280(_54|_75)?\.bin$') {continue}
            if (!(Test-Path "$original/$($file.Name)") -or (Get-FileHash "$original/$($file.Name)").Hash -ne (Get-FileHash $file.FullName).Hash) { $rebind=$true }
        }
        if ($rebind) {
            if ((Get-ElishStart BasicDisplay) -ne 1 -or (Get-ElishStart QCDX) -ne 3) {throw 'Check BasicDisplay and wait for the QCDX startup guard'}
            Get-ItemProperty "$svc/QCDX" | Select-Object ImagePath,Start,ElishAutoStart | ConvertTo-Json | Set-Content "$snap/QCDX.json" -Encoding UTF8
            Request-ElishBootBinding GPU
            return
        }
        Add-ElishPackage GPU
        $selected=Get-ElishStagedFolder GPU @($sys,'qcdxkmbase8280.bin','qcdxkmbase8280_54.bin','qcdxkmbase8280_75.bin')
        Set-ElishNextImage QCDX (Join-Path $selected $sys)
        Set-ItemProperty "$svc/QCDX" ElishFailedStarts 0 -Type DWord
        Set-ItemProperty "$svc/QCDX" ElishAutoStart 1 -Type DWord
        Set-ElishStart QCDX 3
        Write-Host "Verified next boot KMD SHA256=$hash"
    }
    function Get-ElishStagedFolder($name,$files) {
        $inf=Get-ChildItem "$pkg/$name/*.inf"
        $repo=Join-Path $env:SystemRoot 'System32/DriverStore/FileRepository'
        $match=@(Get-ChildItem $repo -Directory -Filter "$($inf.Name)_arm64_*" | Where-Object {
            !($_.Attributes -band [IO.FileAttributes]::ReparsePoint) -and (Get-FileHash "$($_.FullName)/$($inf.Name)").Hash -eq (Get-FileHash $inf.FullName).Hash
        })
        if ($match.Count -ne 1) {throw "Cannot locate staged INF for $name"}
        foreach ($file in $files) {
            if ((Get-FileHash "$($match[0].FullName)/$file").Hash -ne (Get-FileHash "$pkg/$name/$file").Hash) {throw "Staged file mismatch $file"}
        }
        return $match[0].FullName
    }
    function Test-ElishGraphics {
        if (!($devices | Where-Object { $_.Service -eq 'QCDX' -and $_.ConfigManagerErrorCode -eq 0 })) {throw 'QCDX PnP failure'}
        $gpu=$devices | Where-Object Service -eq QCDX
        $class=(Get-ItemProperty "HKLM:/SYSTEM/CurrentControlSet/Enum/$($gpu.DeviceID)").Driver
        $binding=Get-ItemProperty "HKLM:/SYSTEM/CurrentControlSet/Control/Class/$class"
        if ([version]$binding.DriverVersion -ne (Get-ElishGpuVersion) -or $binding.UserModeDriverNameWow[1] -notlike '*\qcdx11chpeum8280.dll') {throw 'Pending GPU PnP upgrade. Check Status.'}
        $selected=(Get-ItemProperty "$svc/QCDX").ImagePath -replace '^\\SystemRoot',$env:SystemRoot
        if ((Get-FileHash $selected).Hash -ne (Get-FileHash "$pkg/GPU/qcdxkm8280.sys").Hash) {throw 'Wrong QCDX kernel image'}
        foreach ($umd in @($binding.UserModeDriverName[1],$binding.UserModeDriverName[3],$binding.UserModeDriverNameWow[1],$binding.UserModeDriverNameWow[3],$binding.UserModeDriverNameWow2[1],$binding.UserModeDriverNameWow2[3])) {
            if (!$umd -or !(Test-Path -LiteralPath $umd)) {throw "Missing GPU UMD $umd"}
            if ((Get-FileHash $umd).Hash -ne (Get-FileHash (Join-Path "$pkg/GPU" (Split-Path $umd -Leaf))).Hash) {throw "Wrong UMD $umd"}
        }
        $path="$env:SystemRoot/Temp/elish-qcdx.log"
        $boot=(Get-CimInstance Win32_OperatingSystem).LastBootUpTime
        $log=Get-Content $path -Raw
        if ((Get-Item $path).LastWriteTime -lt $boot.AddMinutes(-1) -or $log -notmatch 'video translation: on' -or $log -notmatch 'video reply 20001' -or $log -notmatch 'Qualcomm StartDevice -> 00000000') {throw 'No successful QCDX start this boot'}
        for ($i=0;$i -lt 32;$i++) {
            $r=& (Get-ElishDiagnostic elish-qcdx readback.exe)
            if ($LASTEXITCODE -or !($r -match 'PASS .*mismatches=0') -or !($r -match 'Adreno.*650')) { throw "Readback $i failed $r" }
        }
        $wow=& (Get-ElishDiagnostic elish-qcdx readback-x86.exe)
        if ($LASTEXITCODE -or !($wow -match 'PASS .*mismatches=0') -or !($wow -match 'Adreno.*650')) {throw "WOW D3D11 failed $wow"}
        $scene=& (Get-ElishDiagnostic elish-qcdx d12-x86.exe) run8
        if ($LASTEXITCODE -or !($scene -match '^RUN DONE: 0 bad frames of 8, removed reason 00000000')) {throw "WOW D3D12 failed $scene"}
        Write-Host 'PASS x86 D3D11 readback and 8 D3D12 frames'
        $log=Get-Content $path -Raw
        if ($log -match 'DDI=c[0-9a-f]{7}|\bfail(ed)?=[1-9]|FATAL:|Qualcomm StartDevice -> [c8]') {throw "QCDX reported errors. See $path"}
        $reset=Get-WinEvent -FilterHashtable @{LogName='System'; Id=4101; StartTime=$boot} -ErrorAction SilentlyContinue | Where-Object ProviderName -eq 'Display'
        if ($reset) {throw 'Display reset in this boot'}
        $r; Write-Host 'PASS QCDX 32 readbacks, no display resets detected'
    }
    function Test-ElishMl {
        if ($devices | Where-Object DeviceID -like 'ROOT\ELISH_NPU\*') {throw 'Legacy root CDSP still present'}
        $n=@($devices | Where-Object { $_.DeviceID -like 'ACPI\*' -and $_.HardwareID -contains 'ACPI\QCOM2560' })
        if ($n.Count -ne 1 -or $n[0].Service -ne 'elish-npu' -or $n[0].ConfigManagerErrorCode -ne 0) {
            throw 'The elish-npu PnP node has not started. Run Npu and reboot.'
        }
        $expected=(Get-FileHash "$pkg/NPU/elish-npu.sys").Hash
        $path=(Get-ItemProperty "$svc/elish-npu").ImagePath -replace '^\\SystemRoot',$env:SystemRoot
        if (!(Test-Path -LiteralPath $path) -or (Get-FileHash -LiteralPath $path).Hash -ne $expected) {
            throw 'The selected elish-npu image does not match this package'
        }
        $log="$env:SystemRoot/Temp/elish-cdsp.log"
        $boot=(Get-CimInstance Win32_OperatingSystem).LastBootUpTime
        if (Test-Path 'HKLM:/SYSTEM/CurrentControlSet/Control/ElishNpuInstallSession') {throw 'Reboot before TestNpu'}
        for ($i=0; $i -lt 72 -and (Get-Date) -lt $boot.AddSeconds(36); $i++) {Start-Sleep -Milliseconds 500}
        $rpc=& (Get-ElishDiagnostic elish-npu npu.exe)
        $rpc
        if ($LASTEXITCODE -or @($rpc -match ' 0 of 8192 results wrong').Count -ne 3 -or !($rpc -match '^GOOD$')) {throw "FastRPC failed. Check $log"}
        if (!(Test-Path $log) -or (Get-Item $log).LastWriteTime -lt $boot.AddSeconds(-2) -or
            !(Select-String -Path $log -Pattern 'npu: running after' -Quiet)) {throw "CDSP startup not verified in $log"}
        $nn=& (Get-ElishDiagnostic elish-npu nn-check.exe)
        $nn
        if ($LASTEXITCODE -or !($nn -match '^add of 1024 numbers: 0 wrong, 4096 bytes back$') -or !($nn -match '^GOOD$')) {
            throw "Hexagon NN verification failed. Check $log"
        }
        $exe=Get-ElishDiagnostic elish-npu winml_test.exe
        $model=Get-ElishDiagnostic elish-npu hvx.onnx
        # WinML emits informational diagnostics on stderr. Capture them with the exit code in PowerShell 5.1.
        $winml=& {
            $ErrorActionPreference='Continue'
            $lines=@(& $exe $model 2>&1 | ForEach-Object { $_.ToString() })
            [pscustomobject]@{ Output=$lines; ExitCode=$LASTEXITCODE }
        }
        $winml.Output
        if ($winml.ExitCode -or @($winml.Output -match '^PASS Windows ML').Count -ne 3 -or !($winml.Output -match 'CDSP HVX hardware completed=\d+ failed=0')) {throw 'WinML hardware verification failed'}
        & (Get-ElishDiagnostic elish-npu directml_probe.exe) --operators
        if ($LASTEXITCODE) {throw 'DirectML operator or NPU dispatch verification failed'}
        & (Get-ElishDiagnostic elish-npu directml_probe.exe) --load
        if ($LASTEXITCODE) {throw 'DirectML HVX compute or telemetry verification failed'}
    }
    function Start-ElishPowerTrial {
        $key="$svc/qcpep_8480"
        $prior=Get-ItemProperty -LiteralPath $key
        $old=$prior.ImagePath -replace '^\\SystemRoot\\',''
        if ($prior.Start -ne 0 -or $prior.ElishPowerTrialPrevious -or
            $old -notmatch '^System32\\DriverStore\\FileRepository\\qcpep\.inf_arm64_[a-f0-9]{16}\\qcpep\.sys$' -or
            (Get-Service qcpep_8480).Status -ne 'Running') { throw 'Invalid PEP trial baseline' }
        $oldFile=Join-Path $env:SystemRoot $old
        $candidate=Join-Path $pkg 'qcpep/qcpep.sys'
        if ((Get-FileHash $oldFile).Hash -eq (Get-FileHash $candidate).Hash) { throw 'PEP already selected' }
        $bytes=[IO.File]::ReadAllBytes($candidate)
        if (![Text.Encoding]::Unicode.GetString($bytes).Contains('ElishPowerTrialPrevious')) { throw 'PEP does not support trial restore' }
        Add-ElishPackage qcpep
        $dir=Get-ElishStagedFolder qcpep @('qcpep.sys','qcpep.cat')
        if ((Get-ItemProperty $key).ImagePath -ine $prior.ImagePath) { throw 'PEP baseline changed' }
        $prior | Select-Object ImagePath,Start | ConvertTo-Json | Set-Content "$snap/qcpep_8480.json" -Encoding UTF8
        try {
            Set-ItemProperty $key ElishPowerTrialPrevious $old -Type String
            (Get-Item $key).Flush()
            if ((Get-ItemProperty $key).ElishPowerTrialPrevious -ine $old) { throw 'Cannot arm PEP restore' }
            Set-ElishNextImage qcpep_8480 (Join-Path $dir 'qcpep.sys')
            (Get-Item $key).Flush()
        } catch {
            Set-ItemProperty $key ImagePath $prior.ImagePath -Type ExpandString
            Remove-ItemProperty $key ElishPowerTrialPrevious -ErrorAction SilentlyContinue
            (Get-Item $key).Flush()
            throw
        }
        Write-Host "Trial PEP. Before probing verify that DriverEntry restored $old and removed ElishPowerTrialPrevious."
    }
    function Set-ElishProvider($name) {
        $service=$providerServices[$name]
        Add-ElishPackage $name
        if (!(Test-Path "$svc/$service")) {Write-Host "Pending PnP binding $service";return}
        $image=(Get-ItemProperty "$svc/$service").ImagePath
        $leaf=Split-Path $image -Leaf
        if (!$leaf -or !(Test-Path "$pkg/$name/$leaf")) {throw "Unrecognized $service image $image"}
        $dir=Get-ElishStagedFolder $name @($leaf)
        Set-ElishNextImage $service (Join-Path $dir $leaf)
    }

    # CDSP is enumerated by ACPI. Never synthesize another node.
    function Set-ElishNpuState([uint32]$mode) {
        Set-ElishNpuToken $mode 'compute.state'
        Set-ElishNpuToken $mode 'startup.state'
    }
    function Set-ElishNpuToken([uint32]$mode,[ValidateSet('startup.state','compute.state')][string]$file) {
        $dest=Join-Path $env:SystemRoot 'System32/drivers/elish-npu'
        if (!(Test-Path -LiteralPath $dest)) {
            if ($mode -eq 0) {return}
            throw 'Missing CDSP firmware directory'
        }
        $token=Join-Path $dest $file
        foreach ($p in $dest,$token) {
            if ((Test-Path -LiteralPath $p) -and ((Get-Item -LiteralPath $p -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)) {
                throw "Unexpected NPU reparse point $p"
            }
        }
        $fs=[IO.FileStream]::new($token,[IO.FileMode]::OpenOrCreate,[IO.FileAccess]::Write,[IO.FileShare]::None,4096,[IO.FileOptions]::WriteThrough)
        try {
            $bytes=[BitConverter]::GetBytes($mode)
            $fs.Write($bytes,0,$bytes.Length)
            $fs.SetLength($bytes.Length)
            $fs.Flush($true)
        } finally { $fs.Dispose() }
    }
    function Install-ElishMl {
        $system=@(Get-CimInstance Win32_PnPEntity)
        foreach ($provider in 'qcGLINK','qcsmmu0','qcpep_8480','qcPILC') {
            if (!($system | Where-Object { $_.Service -eq $provider -and $_.ConfigManagerErrorCode -eq 0 })) {
                throw "Start platform dependency $provider before enabling CDSP"
            }
        }
        $nodes=@($system | Where-Object { $_.DeviceID -like 'ACPI\*' -and $_.HardwareID -contains 'ACPI\QCOM2560' })
        if ($nodes.Count -ne 1 -or ($nodes[0].Service -and $nodes[0].Service -ne 'elish-npu')) {
            throw 'Expected one ACPI\QCOM2560 with no other driver. Check firmware and Status.'
        }
        $legacy=@($system | Where-Object DeviceID -like 'ROOT\ELISH_NPU\*')
        if ($legacy.Count -gt 1 -or ($legacy.Count -eq 1 -and ($legacy[0].DeviceID -ne 'ROOT\ELISH_NPU\0000' -or
            $legacy[0].HardwareID -notcontains 'ROOT\ELISH_NPU' -or ($legacy[0].Service -and $legacy[0].Service -ne 'elish-npu')))) {
            throw 'Unexpected legacy CDSP binding. No changes made.'
        }
        if ($legacy.Count -and $nodes[0].Service) {throw 'Both CDSP devices are bound. Check Status before migration.'}
        if (Get-ScheduledTask -TaskName 'Elish-CDSP-FirstBinding' -ErrorAction SilentlyContinue) {throw 'Complete the pending old first binding first.'}
        # A later first-boot pass must not recreate the volatile install-session
        # key or re-arm an already running CDSP: that would block hardware access
        # until another reboot. Skip only when every packaged artifact is already
        # bound, running and unchanged.
        $currentNpu=Get-ItemProperty "$svc/elish-npu" -ErrorAction SilentlyContinue
        $npuInf=Join-Path $pkg 'NPU/elish-npu.inf'
        $npReady=$false
        if ($nodes[0].Service -eq 'elish-npu' -and $nodes[0].ConfigManagerErrorCode -eq 0 -and
            $currentNpu -and $currentNpu.Start -eq 3 -and
            (Get-CimInstance Win32_SystemDriver -Filter "Name='elish-npu'" -ErrorAction SilentlyContinue).State -eq 'Running' -and
            !(Test-Path 'HKLM:/SYSTEM/CurrentControlSet/Control/ElishNpuInstallSession') -and
            !(Test-Path "$svc/elish-npu/StartOverride")) {
            try {
                $class=(Get-ItemProperty -LiteralPath "HKLM:/SYSTEM/CurrentControlSet/Enum/$($nodes[0].DeviceID)").Driver
                $bound=(Get-ItemProperty -LiteralPath "HKLM:/SYSTEM/CurrentControlSet/Control/Class/$class").InfPath
                $image=$currentNpu.ImagePath -replace '^\\SystemRoot',$env:SystemRoot
                $npReady=(Test-Path -LiteralPath "$env:SystemRoot/INF/$bound" -PathType Leaf) -and
                    ((Get-FileHash -LiteralPath "$env:SystemRoot/INF/$bound").Hash -eq (Get-FileHash -LiteralPath $npuInf).Hash) -and
                    (Test-Path -LiteralPath $image -PathType Leaf) -and
                    ((Get-FileHash -LiteralPath $image).Hash -eq (Get-FileHash -LiteralPath "$pkg/NPU/elish-npu.sys").Hash)
                if ($npReady) {
                    $firmwareDir=Join-Path $env:SystemRoot 'System32/drivers/elish-npu/rpc6'
                    foreach ($file in Get-ChildItem "$pkg/NPU/firmware" -File) {
                        $to=Join-Path $firmwareDir $file.Name
                        if (!(Test-Path -LiteralPath $to -PathType Leaf) -or
                            (Get-FileHash -LiteralPath $to).Hash -ne (Get-FileHash -LiteralPath $file.FullName).Hash) { $npReady=$false; break }
                    }
                }
                if ($npReady) {
                    $hvx=@(Get-ChildItem -LiteralPath (Join-Path $env:SystemRoot 'System32/DriverStore/FileRepository') -Directory -Filter 'elish-hvx.inf_arm64_*' -ErrorAction SilentlyContinue |
                        Where-Object { (Test-Path -LiteralPath (Join-Path $_.FullName 'elish-hvx.sys')) -and
                            (Get-FileHash -LiteralPath (Join-Path $_.FullName 'elish-hvx.sys')).Hash -eq (Get-FileHash -LiteralPath "$pkg/HVX/elish-hvx.sys").Hash })
                    if (!$hvx.Count) { $npReady=$false }
                }
            } catch { $npReady=$false }
        }
        if ($npReady) {
            # Keep the persistent armed tokens on disk (4-byte DWORD 2). A
            # fresh image ships them under Platform\WinPE\state; recreate any
            # missing token here so the HVX compute child is enumerated after
            # the final reboot.
            foreach ($token in 'startup.state','compute.state') {
                $tokenPath=Join-Path $env:SystemRoot ('System32/drivers/elish-npu/' + $token)
                $tokenOk=$false
                if (Test-Path -LiteralPath $tokenPath -PathType Leaf) {
                    try {
                        $bytes=[IO.File]::ReadAllBytes($tokenPath)
                        $tokenOk=($bytes.Length -eq 4 -and [BitConverter]::ToUInt32($bytes,0) -eq 2)
                    } catch { $tokenOk=$false }
                }
                if (!$tokenOk) { Set-ElishNpuToken 2 $token }
            }
            Write-Host 'ACPI\QCOM2560 CDSP already bound, armed and running.'
            return
        }
        if (Test-Path "$svc/elish-npu") {
            Get-ItemProperty "$svc/elish-npu" | Select-Object ImagePath,Start | ConvertTo-Json | Set-Content "$snap/elish-npu.json" -Encoding UTF8
        }
        if (!$nodes[0].Service -and (Get-Service elish-npu -ErrorAction SilentlyContinue).Status -eq 'Running') {
            Set-ElishNpuState 0
            Set-ElishStart elish-npu 4
            Write-Warning 'Legacy CDSP disarmed. Reboot and repeat -Qcdx Npu to migrate to ACPI\QCOM2560.'
            return
        }
        # First binding can happen online. This volatile key blocks hardware access until reboot.
        $key=[Microsoft.Win32.Registry]::LocalMachine.CreateSubKey('SYSTEM\CurrentControlSet\Control\ElishNpuInstallSession',[Microsoft.Win32.RegistryKeyPermissionCheck]::ReadWriteSubTree,[Microsoft.Win32.RegistryOptions]::Volatile)
        $key.Dispose()
        $dest=Join-Path $env:SystemRoot 'System32/drivers/elish-npu'
        Set-ElishNpuState 0
        if (!(Test-Path -LiteralPath $dest)) {New-Item -ItemType Directory -Path $dest | Out-Null}
        $firmware=Join-Path $dest 'rpc6'
        if ((Test-Path -LiteralPath $firmware) -and ((Get-Item -LiteralPath $firmware -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)) {throw 'Unexpected NPU data directory'}
        if ($legacy.Count) {
            & pnputil.exe /remove-device $legacy[0].DeviceID
            if ($LASTEXITCODE -ne 0 -or (Get-CimInstance Win32_PnPEntity | Where-Object DeviceID -like 'ROOT\ELISH_NPU\*')) {
                throw 'Root CDSP is still present. Reboot before retrying Npu.'
            }
        }
        Request-ElishBootBinding HVX
        $npuInf=Join-Path $pkg 'NPU/elish-npu.inf'
        $changed=$true
        if ($nodes[0].Service -eq 'elish-npu') {
            $current=(Get-ItemProperty "$svc/elish-npu").ImagePath -replace '^\\SystemRoot',$env:SystemRoot
            $class=(Get-ItemProperty -LiteralPath "HKLM:/SYSTEM/CurrentControlSet/Enum/$($nodes[0].DeviceID)").Driver
            $bound=(Get-ItemProperty -LiteralPath "HKLM:/SYSTEM/CurrentControlSet/Control/Class/$class").InfPath
            $changed=(Get-FileHash -LiteralPath "$env:SystemRoot/INF/$bound").Hash -ne (Get-FileHash -LiteralPath $npuInf).Hash -or
                (Get-FileHash -LiteralPath $current).Hash -ne (Get-FileHash -LiteralPath "$pkg/NPU/elish-npu.sys").Hash
            foreach ($file in Get-ChildItem "$pkg/NPU/firmware" -File) {
                $to=Join-Path $firmware $file.Name
                if (!(Test-Path -LiteralPath $to -PathType Leaf) -or (Get-FileHash -LiteralPath $to).Hash -ne (Get-FileHash -LiteralPath $file.FullName).Hash) { $changed=$true }
            }
        }
        if ($changed) {
            # Explicitly update packages that may already be present in DriverStore.
            # The install-session key blocks MMIO until a fresh boot.
            & pnputil.exe /add-driver $npuInf /install
            if ($LASTEXITCODE -notin 0,259,3010) {throw "ACPI CDSP binding failed ($LASTEXITCODE)"}
            $null=Get-ElishStagedFolder NPU @('elish-npu.sys','elish-npu.cat')
        }
        if (!$nodes[0].Service) {
            $after=@(Get-CimInstance Win32_PnPEntity | Where-Object DeviceID -eq $nodes[0].DeviceID)
            if ($after.Count -ne 1 -or $after[0].Service -ne 'elish-npu') {throw 'ACPI CDSP did not select elish-npu'}
        }
        Set-ElishStart elish-npu 3
        Set-ElishNpuState 2
        Write-Host 'ACPI\QCOM2560 armed. Reboot before TestNpu. Use NpuOff to disarm.'
    }

    function Initialize-ElishDisplay {
        if (!(Test-Path $baseline)) {
            $values=[ordered]@{}
            foreach ($key in 'elishgpu','BasicDisplay') { $values[$key]=Get-ElishStart $key }
            $values | ConvertTo-Json | Set-Content -Encoding UTF8 -Path $baseline
        }
        Set-ElishStart BasicDisplay 1
        Set-ElishStart elishgpu 4
    }
    if ($Phase -in 'TrEE','TestTrEE') {
        $tree=(Resolve-Path -LiteralPath "$RootPath/Platform/QCDX/TrEE").Path
        $test="$RootPath/Platform/Scripts/Test-ElishTrEE.ps1"
        $inf="$tree/ElishTree8250.inf"
        $sys="$tree/QcTrEE8250.sys"
        $cat="$tree/ElishTree8250.cat"
        $publisher=(Get-PfxCertificate -FilePath (Join-Path $RootPath 'Platform/Drivers/ElishTestDriverCert.cer')).Thumbprint
        $signature=Get-AuthenticodeSignature -LiteralPath $cat
        $files=@(Get-ChildItem -LiteralPath $tree -Force)
        if ($files.Count -ne 4 -or @($files | Where-Object Name -notin @('ElishTree8250.inf','QcTrEE8250.sys','ElishTree8250.cat','host-compatibility.json')).Count -or ($files | Where-Object { $_.Attributes -band [IO.FileAttributes]::ReparsePoint }) -or
            $signature.Status -ne 'Valid' -or $signature.SignerCertificate.Thumbprint -ne $publisher -or
            !(Test-Path "Cert:/LocalMachine/TrustedPublisher/$publisher") -or
            (Get-AuthenticodeSignature -LiteralPath $sys).Status -ne 'Valid' -or
            (Get-FileHash $sys).Hash -ne 'D61B0C63BA0434E6558D082CA3F47ADEB4F47A9BEFEB6575CEBCC9F29BF93979') {throw 'Unexpected TrEE package or signature'}
        # Only DriverVer may change. Pin the rest including service dependencies and the model.
        $body=[IO.File]::ReadAllText($inf) -replace '(?m)^DriverVer = [0-9/.,]+','DriverVer'
        $sha=[Security.Cryptography.SHA256]::Create()
        try {$hash=[BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::ASCII.GetBytes($body))).Replace('-','')}
        finally {$sha.Dispose()}
        if ($hash -ne 'C5CEBA996E6DD7E32AED70D02BC38543BBB9855CBDF8C2C2B7AF1527B0DA00CF') {throw 'Unexpected TrEE INF policy'}
        $node=Get-ItemProperty 'HKLM:/SYSTEM/CurrentControlSet/Enum/ACPI/QCOM2576/0'
        if ($node.HardwareID -notcontains 'ACPI\VEN_QCOM&DEV_2576&SUBSYS_MTP08250' -or ($node.ConfigFlags -band 1)) {throw 'Unexpected or disabled QCOM2576'}
        $installed=Get-ItemProperty "$svc/QcTrEE" -ErrorAction SilentlyContinue
        if ($Phase -eq 'TestTrEE') {
            & $test -RequireCore | Out-Null
            $bound=(Get-ItemProperty "HKLM:/SYSTEM/CurrentControlSet/Control/Class/$($node.Driver)").InfPath
            $image=$installed.ImagePath -replace '^\\SystemRoot',$env:SystemRoot
            if ($image -notmatch '\\elishtree8250\.inf_arm64_[a-f0-9]{16}\\QcTrEE8250\.sys$' -or
                (Get-FileHash $image).Hash -ne (Get-FileHash $sys).Hash -or
                (Get-FileHash "$env:SystemRoot/INF/$bound").Hash -ne (Get-FileHash $inf).Hash) {throw 'Wrong TrEE release binding'}
            Write-Host "PASS Elish TrEE $bound, RPMB, TzApps, PassThrough, MemSharing"
            return
        }
        if ($installed) { & $test -RequireCore | Out-Null }
        if ((Get-ItemProperty "$svc/QCDX" -EA SilentlyContinue).ElishTrialPrevious -or
            (Get-ItemProperty "$svc/qcPILC" -EA SilentlyContinue).ElishTrialPrevious -or
            !(bcdedit.exe /enum '{current}' | Select-String 'testsigning\s+(Yes|On|1)')) {throw 'Resolve trial, legacy video or test signing before TrEE'}
        $restart=Request-ElishDeferredPackage $tree
        Write-Host "Queued TrEE. NeedReboot=$restart. Reboot and run -Qcdx TestTrEE before enabling video."
        if ($RebootSeconds -gt 0) { & shutdown.exe /r /t $RebootSeconds }
        return
    }
    if ($Phase -eq 'Status') {
        Write-Host ('PortableOperatingSystem=' + (Get-Item 'HKLM:/SYSTEM/CurrentControlSet/Control').GetValue('PortableOperatingSystem',0))
        $devices | Format-Table DeviceID,Service,ConfigManagerErrorCode -AutoSize
        Get-CimInstance Win32_VideoController | Format-List Name,DriverVersion,Status,CurrentHorizontalResolution,CurrentVerticalResolution,CurrentRefreshRate
        Get-CimInstance Win32_SystemDriver | Where-Object Name -match '^QCDX$|^elishgpu$|^QcTrEE$|^qcPILC$|^BasicDisplay$|^elish-npu$|^elish-hvx$|^qcpep_8480$' | Format-Table Name,State,StartMode
        return
    }
    if ($Phase -eq 'NpuOff') {
        Set-ElishNpuState 0
        Write-Host 'CDSP disarmed for next boot. The PnP node stays present.'
    } elseif ($Phase -eq 'Rollback') {
        $old=Get-Content -LiteralPath $baseline -Raw | ConvertFrom-Json
        if (Test-Path "$svc/QCDX") { Set-ItemProperty "$svc/QCDX" ElishAutoStart 0 -Type DWord; Set-ElishStart QCDX 4 }
        foreach ($p in $old.PSObject.Properties) { Set-ElishStart $p.Name $p.Value }
        Write-Host 'Restored display service settings for next boot. Provider packages are preserved.'
    } else {
        $pkg=(Resolve-Path $pkg).Path
        if (Test-Path -LiteralPath (Join-Path $pkg 'qctree')) {
            throw 'Unsafe legacy QcTrEE package (boot bugcheck 0xCA). Rebuild QCDX. Use the TrEE phase.'
        }
        $publisher=(Get-PfxCertificate -FilePath (Join-Path $RootPath 'Platform/Drivers/ElishTestDriverCert.cer')).Thumbprint
        if (!(Test-Path "Cert:/LocalMachine/TrustedPublisher/$publisher")) { throw 'Publisher not trusted' }
        if (!(bcdedit.exe /enum '{current}' | Select-String 'testsigning\s+(Yes|On|1)')) { throw 'Test signing must be enabled before installation' }
        if (!($devices | Where-Object DeviceID -match 'VEN_ELIS&DEV_2509|ELIS2509')) { throw 'Missing elish GPU SMMU SSDT' }
        foreach ($path in Get-ChildItem -LiteralPath $pkg -Recurse -File | Where-Object { $_.Extension -in '.sys','.cat' -or $_.Name -eq 'elish-hvx12.dll' }) {
            $sig=Get-AuthenticodeSignature -LiteralPath $path.FullName
            if ($sig.Status -ne 'Valid' -or !$sig.SignerCertificate -or $sig.SignerCertificate.Thumbprint -ne $publisher) { throw "Wrong signer or invalid signature $path (status=$($sig.Status), message=$($sig.StatusMessage), clock=$(Get-Date -Format s))" }
        }
        $null=Get-ElishGpuVersion
        Write-Host 'QCDX driver signatures and GPU version checked.'
        if ($Phase -eq 'Check') { return }
        if ($Phase -in 'Update','Switch','Test') {
            if ($Phase -eq 'Update' -and !($devices | Where-Object { $_.Service -eq 'QcTrEE' -and $_.ConfigManagerErrorCode -eq 0 })) {
                Invoke-ElishQcdx -RootPath $RootPath -Phase TrEE -RebootSeconds $RebootSeconds
                Write-Warning 'Reboot and repeat -Qcdx Update after TrEE starts.'
                return
            }
            & "$RootPath/Platform/Scripts/Test-ElishTrEE.ps1" -RequireCore | Out-Null
        }
        if ($Phase -eq 'Test') { Test-ElishGraphics; return }
        if ($Phase -eq 'TestNpu') { Test-ElishMl; return }
        if ($Phase -eq 'DirectML') {
            & (Get-ElishDiagnostic elish-npu directml_probe.exe)
            if ($LASTEXITCODE -eq 10) {Write-Warning 'DirectML available on GPU only. No NPU was enumerated.'}
            elseif ($LASTEXITCODE -eq 12) {throw "DXCore found NPU hardware but DirectML device creation failed"}
            elseif ($LASTEXITCODE) {throw "DirectML unavailable ($LASTEXITCODE)"}
            return
        }
        if ($Phase -in 'Update','Switch','Providers','Power','TrialPower','Bus') {
            if ((Get-ItemProperty "$svc/qcpep_8480" -EA SilentlyContinue).ElishPowerTrialPrevious -or
                (Get-ItemProperty "$svc/QCDX" -EA SilentlyContinue).ElishTrialPrevious -or
                (Get-ItemProperty "$svc/qcPILC" -EA SilentlyContinue).ElishTrialPrevious) {throw 'Resolve active trial before switching drivers'}
        }
        New-Item -ItemType Directory -Force -Path $save | Out-Null
        $snap=Join-Path $save (Get-Date -Format 'yyyyMMdd-HHmmss-fff')
        New-Item -ItemType Directory -Path $snap | Out-Null
        Get-CimInstance Win32_PnPSignedDriver | Where-Object DeviceID -in $devices.DeviceID | Select-Object DeviceID,InfName,DriverVersion,DeviceName | Export-Csv -NoTypeInformation -Encoding UTF8 -Path "$snap/devices.csv"
        if ($Phase -in 'Providers','Power','Bus','Switch','Update','Npu') {
            $prior=Import-Csv "$snap/devices.csv" | Select-Object -ExpandProperty InfName -Unique | Where-Object { $_ -match '^oem\d+\.inf$' }
            foreach ($oem in $prior) {
                & pnputil.exe /export-driver $oem $snap | Out-Null
                if ($LASTEXITCODE) { throw "Cannot back up $oem" }
            }
        }
        switch ($Phase) {
            RepairMft {
                if (!($devices | Where-Object { $_.Service -eq 'QCDX' -and $_.ConfigManagerErrorCode -eq 0 })) {throw 'No running QCDX device'}
                Repair-ElishMftBootMode
            }
            Prepare { Initialize-ElishDisplay; Write-Host 'Reboot before Providers or Switch.' }
            Stage {
                foreach ($name in @('qcpep')+$providers+@('GPU')) { Add-ElishPackage $name }
                if ($devices | Where-Object DeviceID -like 'ROOT\ELISH_NPU\*') {Write-Warning 'Migrate legacy CDSP using Npu before staging ACPI NPU'}
                else {Add-ElishPackage NPU}
            }
            Providers { foreach ($name in $providers) { Set-ElishProvider $name } }
            Power { Set-ElishProvider qcpep }
            TrialPower { Start-ElishPowerTrial }
            Bus { foreach ($name in 'qcgpio','qci2c') { Set-ElishProvider $name } }
            Npu { Install-ElishMl }
            Update {
                if (!(Test-Path $baseline) -or (Get-ElishStart elishgpu) -notin $null,4) {
                    $legacy=Get-CimInstance Win32_SystemDriver | Where-Object { $_.Name -eq 'elishgpu' -and $_.State -eq 'Running' }
                    Initialize-ElishDisplay
                    if ($legacy) { Write-Warning 'Reboot then repeat -Qcdx Update'; break }
                }
                $pending=$false
                foreach ($name in @('qcpep')+$providers) {
                    $service=$providerServices[$name]
                    if (!($devices | Where-Object { $_.Service -eq $service -and $_.ConfigManagerErrorCode -eq 0 })) {
                        Add-ElishPackage $name
                        $pending=$true
                    }
                }
                if ($pending) { Write-Warning 'Reboot for provider binding, check Status, then repeat -Qcdx Update'; break }
                if ($devices | Where-Object { $_.Service -eq 'QCDX' }) {Set-ElishNextGpu}
                else {
                    if (Get-CimInstance Win32_SystemDriver | Where-Object { $_.Name -eq 'elishgpu' -and $_.State -eq 'Running' }) { throw 'Boot into BasicDisplay before binding QCDX' }
                    $gpuInf=Join-Path $pkg 'GPU/qcdx8280.inf'
                    # Offline WinPE staging can store the test-signed package as
                    # Unsigned (0x80000000), which ranks below the inbox Basic
                    # Display Adapter and makes pnputil report 259/no update.
                    # Re-import online so the catalog is validated and gets the
                    # Authenticode score that lets QCDX win the display bind.
                    Repair-ElishStagedTrust -InfPath $gpuInf -Install
                    $boundGpu=@(Get-CimInstance Win32_PnPEntity | Where-Object { $_.DeviceID -eq 'ACPI\QCOM253A\0' -and $_.Service -eq 'QCDX' -and $_.ConfigManagerErrorCode -eq 0 })
                    if (!$boundGpu.Count) { throw 'Initial QCDX binding failed: ACPI\QCOM253A did not select qcdx8280.inf. See C:\Windows\INF\setupapi.dev.log.' }
                    $null=Get-ElishStagedFolder GPU @('qcdxkm8280.sys','qcdx8280.cat')
                }
                Repair-ElishMftBootMode
                Install-ElishMl
            }
            Switch {
                if (!(Test-Path $baseline) -or (Get-ElishStart elishgpu) -notin $null,4) { throw 'Run Prepare and reboot first' }
                if (!($devices | Where-Object DeviceID -match 'QCOM253A|DEV_253A')) { throw 'ACPI GPU0 not enumerated' }
                foreach ($required in 'qcsmmu0','qcsmmu','qcsyscache','qcPILC','qcpep_8480') {
                    if (!($devices | Where-Object { $_.Service -eq $required -and $_.ConfigManagerErrorCode -eq 0 })) { throw "Missing provider $required" }
                }
                if (Get-CimInstance Win32_SystemDriver | Where-Object { $_.Name -eq 'elishgpu' -and $_.State -eq 'Running' }) { throw 'Concurrent hardware owner detected. Boot into BasicDisplay first.' }
                Set-ElishNextGpu
                Repair-ElishMftBootMode
            }
            default { throw "Unknown phase $Phase" }
        }
    }
    if ($RebootSeconds -gt 0) { & shutdown.exe /r /t $RebootSeconds }
}

#endregion

#region 相机 SMMU 路由、驱动暂存与下次启动映像
function Invoke-ElishCameraSmmu {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][ValidateSet('Stage','Rollback','Status')][string]$Action,
        [ValidateSet('LinuxIfe','LinuxIfePaired','AndroidIfe1','KonaHlos')][string]$Profile = 'AndroidIfe1'
    )
    $ErrorActionPreference = 'Stop'
    $device = 'HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI\VEN_QCOM&DEV_2509&SUBSYS_MTP08250&REV_0002\0'
    $binding = Get-ItemProperty -LiteralPath $device
    if ($binding.Service -ne 'qcsmmu0' -or $binding.Driver -notmatch '^\{4d36e97d-e325-11ce-bfc1-08002be10318\}\\[0-9]{4}$') {
        throw 'QCOM2509 is not bound to the expected elish qcsmmu0 provider.'
    }
    $deviceConfig = "HKLM:\SYSTEM\CurrentControlSet\Control\Class\$($binding.Driver)\0"
    $ctx = "$deviceConfig\CTXI"
    $camera = "$deviceConfig\S2CB\0x01\0x04\0x15"
    [byte[]]$video = 4,10,4,4,11,16,4,12,8,4,13,64
    [byte[]]$both = $video + @(1,21,4)
    # Keep Venus unchanged. Use exact SID matching for the eight Linux CAMSS IDs.
    [byte[]]$linuxStream = @(0xff,8,0,0,0, 0xff,8,1,0,0, 0xff,8,0x40,0,0, 0xff,8,0x41,0,0,
                       0xff,0xc,0,0,0, 0xff,0xc,1,0,0, 0xff,0xc,0x40,0,0, 0xff,0xc,0x41,0,0)
    # Nonsecure SMRs read twice during successful Android WM23 RAW10 capture.
    [byte[]]$androidStream = @(0xff,8,0,4,0, 0xff,8,0x40,4,0)
    # Four rules, each matching two consecutive IDs. No other master is included.
    [byte[]]$pairedStream = @(0xff,8,0,0,1, 0xff,8,0x40,0,1, 0xff,0xc,0,0,1, 0xff,0xc,0x40,0,1)
    # Qualcomm Kona Windows reference qcsmmu8250.inf, S1_CAMERA_HLOS. Probe only.
    [byte[]]$konaStream = 0xff,0x0a,0x40,0x06,0x20
    [byte[]]$stream = switch ($Profile) {
        'AndroidIfe1' { $androidStream }
        'KonaHlos' { $konaStream }
        'LinuxIfePaired' { $pairedStream }
        default { $linuxStream }
    }
    $priorContext = [BitConverter]::ToString([byte[]](@(1,21,4) + $video))
    $priorStream = 'FF-08-00-04-41'
    $splitStream = @('FF-08-00-04-00-FF-08-01-04-00-FF-08-40-04-00-FF-08-41-04-00',
                     'FF-08-00-04-01-FF-08-40-04-01',
                     'FF-08-01-04-00-FF-08-00-04-00-FF-08-41-04-00-FF-08-40-04-00')
    function Read-BinaryMap($key) {
        if (Test-Path -LiteralPath $key) {
            $value = (Get-Item -LiteralPath $key).GetValue('MAP')
            if ($null -ne $value) {
                if ($value -isnot [byte[]]) { throw "Unexpected MAP type at $key" }
                [BitConverter]::ToString($value)
            }
        }
    }
    $currentContext = Read-BinaryMap $ctx
    $currentStream = Read-BinaryMap $camera
    $oldContext = [BitConverter]::ToString($video)
    $newContext = [BitConverter]::ToString($both)
    $newStream = [BitConverter]::ToString($stream)
    $linuxMap = [BitConverter]::ToString($linuxStream)
    $pairedMap = [BitConverter]::ToString($pairedStream)
    $androidMap = [BitConverter]::ToString($androidStream)
    $konaMap = [BitConverter]::ToString($konaStream)
    if ($Action -eq 'Status') {
        $staged = if (!$currentStream) { 'None' } elseif ($currentStream -eq $androidMap) { 'AndroidIfe1' } elseif ($currentStream -eq $konaMap) { 'KonaHlos' } elseif ($currentStream -eq $linuxMap) { 'LinuxIfe' } elseif ($currentStream -eq $pairedMap) { 'LinuxIfePaired' } else { 'Other' }
        [pscustomobject]@{ DeviceClassKey=$deviceConfig; Context=$currentContext; CameraStream=$currentStream; StagedProfile=$staged }
        return
    }
    $valid = ($currentContext -eq $oldContext -and !$currentStream) -or
             ($currentContext -eq $priorContext -and $currentStream -eq $priorStream) -or
             ($currentContext -eq $newContext -and ($currentStream -eq $androidMap -or $currentStream -eq $linuxMap -or $currentStream -eq $pairedMap -or $currentStream -eq $konaMap -or $splitStream -contains $currentStream -or $currentStream -eq $priorStream))
    if (!$valid) { throw 'Unexpected SMMU configuration. No values were changed.' }
    if ($Action -eq 'Rollback') {
        Set-ItemProperty -LiteralPath $ctx -Name MAP -Type Binary -Value $video
        (Get-Item -LiteralPath $ctx).Flush()
        if ($currentStream) { Remove-ItemProperty -LiteralPath $camera -Name MAP }
        if (Test-Path -LiteralPath $camera) { (Get-Item -LiteralPath $camera).Flush() }
        Write-Output 'Camera context withdrawn. Reboot to restore video-only SMMU configuration.'
        return
    }
    if ($currentContext -eq $newContext -and $currentStream -eq $newStream) { Write-Output 'Camera SMMU configuration already staged.'; return }
    $expected = @{
        '0x04\0x04\0x0A'='FF-21-00-04-00'; '0x04\0x10\0x0B'='FF-21-03-04-00'
        '0x04\0x08\0x0C'='FF-21-01-04-04'; '0x04\0x40\0x0D'='FF-21-04-04-00'
    }
    $prefix = (Get-Item -LiteralPath "$deviceConfig\S2CB").Name + '\'
    $existing = @(Get-ChildItem -LiteralPath "$deviceConfig\S2CB" -Recurse | Where-Object { $null -ne $_.GetValue('MAP') })
    foreach ($entry in $existing) {
        $name = $entry.Name.Substring($prefix.Length)
        if ($name -eq '0x01\0x04\0x15' -and $currentStream) { continue }
        if (!$expected.ContainsKey($name) -or [BitConverter]::ToString($entry.GetValue('MAP')) -ne $expected[$name]) {
            throw "Unexpected route $name. No values were changed."
        }
    }
    if (($existing.Count - [int][bool]$currentStream) -ne $expected.Count) { throw 'The existing Venus routes did not match.' }
    $backup = Join-Path $env:ProgramData ('Elish-Camera\qcsmmu-' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff') + '.reg')
    New-Item -ItemType Directory -Force (Split-Path -Parent $backup) | Out-Null
    $registryPath = (Get-Item -LiteralPath $deviceConfig).Name
    & reg.exe export $registryPath $backup
    if ($LASTEXITCODE) { throw 'SMMU backup failed.' }
    try {
        New-Item -Path $camera -Force | Out-Null
        Set-ItemProperty -LiteralPath $camera -Name MAP -Type Binary -Value $stream
        (Get-Item -LiteralPath $camera).Flush()
        if ((Read-BinaryMap $camera) -ne $newStream) { throw 'Camera route readback failed.' }
        Set-ItemProperty -LiteralPath $ctx -Name MAP -Type Binary -Value $both
        (Get-Item -LiteralPath $ctx).Flush()
        if ((Read-BinaryMap $ctx) -ne $newContext) { throw 'Camera context readback failed.' }
    } catch {
        & reg.exe import $backup | Out-Null
        if ($LASTEXITCODE) { throw "SMMU backup restoration failed. Backup $backup" }
        if (!$currentStream -and (Read-BinaryMap $camera)) { Remove-ItemProperty -LiteralPath $camera -Name MAP }
        (Get-Item -LiteralPath $ctx).Flush()
        if (Test-Path -LiteralPath $camera) { (Get-Item -LiteralPath $camera).Flush() }
        throw
    }
    Write-Output "Camera context staged for the next reboot ($Profile). Backup $backup"
}

function Invoke-ElishCameraPackage {
    param([string]$Package, [switch]$StageOnly, [switch]$Rollback, [switch]$AvStream, [switch]$Battery, [switch]$Torch, [switch]$AlreadyStaged)
    $ErrorActionPreference = 'Stop'
    if ($Battery -and $AvStream) { throw 'Select one package.' }
    $service = if ($Torch) { 'elish-torch' } elseif ($Battery) { 'elishbatt' } elseif ($AvStream) { 'elish-camera-avstream' } else { 'elish-camera' }
    $nodeName = if ($Torch) { 'ELISH_TORCH' } elseif ($AvStream) { 'ELISH_CAMERA_AVSTREAM' } else { 'ELISH_CAMERA' }
    $description = if ($Torch) { 'Xiaomi Pad 5 Pro PM8150L Torch LED' } elseif ($AvStream) { 'Xiaomi Pad 5 Pro Front Camera' } else { 'Xiaomi Pad 5 Pro Camera Bridge' }
    $serviceKey = "HKLM:\SYSTEM\CurrentControlSet\Services\$service"
    $stateDir = Join-Path $env:ProgramData 'Elish-Camera'
    $stateFile = if ($Torch) { Join-Path $stateDir 'previous-torch.json' } elseif ($Battery) { Join-Path $stateDir 'previous-battery.json' } elseif ($AvStream) { Join-Path $stateDir 'previous-avstream.json' } else { Join-Path $stateDir 'previous-image.json' }
    $imagePattern = '^\\SystemRoot\\System32\\DriverStore\\FileRepository\\{0}\.inf_arm64_[0-9a-f]+\\{0}\.sys$' -f [regex]::Escape($service)
    if ($Torch) { $imagePattern='^(?:\\SystemRoot\\)?System32\\(?:drivers\\elish-torch\.sys|DriverStore\\FileRepository\\elish-torch\.inf_arm64_[0-9a-f]+\\elish-torch\.sys)$' }
    function Set-NextCameraImage([string]$ImagePath) {
        Set-ItemProperty -LiteralPath $serviceKey -Name ImagePath -Type ExpandString -Value $ImagePath
        if ((Get-ItemProperty -LiteralPath $serviceKey).ImagePath -ine $ImagePath) {
            throw 'Failed to verify camera service image selection.'
        }
        (Get-Item -LiteralPath $serviceKey).Flush()
        Write-Host "Next boot $service image $ImagePath"
    }
    if ($Rollback) {
        if ($Package -or $StageOnly) { throw 'Use -Rollback by itself.' }
        $previous = (Get-Content -LiteralPath $stateFile -Raw | ConvertFrom-Json).ImagePath
        if ($previous -notmatch $imagePattern) { throw 'Saved camera image path is invalid.' }
        $relativePrevious = $previous
        if ($relativePrevious.StartsWith('\SystemRoot\',[StringComparison]::OrdinalIgnoreCase)) {
            $relativePrevious=$relativePrevious.Substring('\SystemRoot\'.Length)
        }
        $previousFile = Join-Path $env:SystemRoot $relativePrevious
        if (-not (Test-Path -LiteralPath $previousFile -PathType Leaf)) { throw 'Saved camera image is missing.' }
        Set-NextCameraImage $previous
        return
    }
    if (-not $Package) { throw 'Specify -Package or -Rollback.' }
    $inf = Join-Path $Package "$service.inf"
    if (-not (Test-Path -LiteralPath $inf)) { throw "Missing $inf" }
    function Add-CameraNode {
        if (-not ('ElishCameraSetupApi' -as [type])) {
            Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class ElishCameraSetupApi {
  [StructLayout(LayoutKind.Sequential)] public struct SP_DEVINFO_DATA {
    public uint cbSize; public Guid ClassGuid; public uint DevInst; public IntPtr Reserved;
  }
  [DllImport("setupapi.dll", SetLastError=true)]
  public static extern IntPtr SetupDiCreateDeviceInfoList(ref Guid ClassGuid, IntPtr hwndParent);
  [DllImport("setupapi.dll", CharSet=CharSet.Unicode, SetLastError=true)]
  public static extern bool SetupDiCreateDeviceInfoW(IntPtr DeviceInfoSet, string DeviceName, ref Guid ClassGuid, string DeviceDescription, IntPtr hwndParent, uint CreationFlags, ref SP_DEVINFO_DATA DeviceInfoData);
  [DllImport("setupapi.dll", CharSet=CharSet.Unicode, SetLastError=true)]
  public static extern bool SetupDiSetDeviceRegistryPropertyW(IntPtr DeviceInfoSet, ref SP_DEVINFO_DATA DeviceInfoData, uint Property, byte[] PropertyBuffer, uint PropertyBufferSize);
  [DllImport("setupapi.dll", SetLastError=true)]
  public static extern bool SetupDiCallClassInstaller(uint InstallFunction, IntPtr DeviceInfoSet, ref SP_DEVINFO_DATA DeviceInfoData);
  [DllImport("setupapi.dll", SetLastError=true)]
  public static extern bool SetupDiDestroyDeviceInfoList(IntPtr DeviceInfoSet);
}
'@ -ErrorAction Stop
        }

        $systemClass = if ($AvStream) { [Guid]'{ca3e7ab9-b4c3-4ae6-8251-579ef933890f}' } else { [Guid]'{4d36e97d-e325-11ce-bfc1-08002be10318}' }
        $set = [ElishCameraSetupApi]::SetupDiCreateDeviceInfoList([ref]$systemClass, [IntPtr]::Zero)
        if ($set -eq [IntPtr]::Zero -or $set.ToInt64() -eq -1) {
            $code = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
            throw "SetupDiCreateDeviceInfoList failed for ROOT\$nodeName (Win32=$code)."
        }
        try {
            $data = New-Object ElishCameraSetupApi+SP_DEVINFO_DATA
            $data.cbSize = [Runtime.InteropServices.Marshal]::SizeOf($data)
            if (-not [ElishCameraSetupApi]::SetupDiCreateDeviceInfoW($set, $nodeName, [ref]$systemClass, $description, [IntPtr]::Zero, 1, [ref]$data)) {
                $code = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
                throw "SetupDiCreateDeviceInfoW failed for ROOT\$nodeName (Win32=$code)."
            }
            # SPDRP_HARDWAREID = 1; a MULTI_SZ requires two terminating NULs.
            $hardwareIds = [Text.Encoding]::Unicode.GetBytes("ROOT\$nodeName`0`0")
            if (-not [ElishCameraSetupApi]::SetupDiSetDeviceRegistryPropertyW($set, [ref]$data, 1, $hardwareIds, [uint32]$hardwareIds.Length)) {
                $code = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
                throw "SetupDiSetDeviceRegistryPropertyW(SPDRP_HARDWAREID) failed (Win32=$code)."
            }
            # DIF_REGISTERDEVICE = 0x19.
            if (-not [ElishCameraSetupApi]::SetupDiCallClassInstaller(0x19, $set, [ref]$data)) {
                $code = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
                throw "SetupDiCallClassInstaller(DIF_REGISTERDEVICE) failed (Win32=$code)."
            }
        }
        finally {
            [void][ElishCameraSetupApi]::SetupDiDestroyDeviceInfoList($set)
        }

    }
    if (!$AlreadyStaged) {
        $alreadyInjected=$false
        if ($FirstBoot -and $script:StagedInventory) {
            try { $alreadyInjected=Test-ElishStagedInf $inf } catch { $alreadyInjected=$false }
        }
        if ($alreadyInjected) {
            Write-Host "Camera package already injected offline: $service.inf"
        } else {
            & pnputil.exe /add-driver $inf
            if ($LASTEXITCODE -notin 0,259,3010,1641) { throw "Camera package staging failed ($LASTEXITCODE)" }
        }
    }
    $repo = Join-Path $env:SystemRoot 'System32\DriverStore\FileRepository'
    $hashes = @{}
    foreach ($file in "$service.sys","$service.inf","$service.cat") {
        $hashes[$file] = (Get-FileHash -LiteralPath (Join-Path $Package $file) -Algorithm SHA256).Hash
        if ($hashes[$file] -notmatch '^[0-9A-F]{64}$') { throw "Unable to hash $file" }
    }
    $selected = @(Get-ChildItem -LiteralPath $repo -Directory -Filter "$service.inf_arm64_*" |
        Where-Object {
            $folder = $_
            if ($folder.Attributes -band [IO.FileAttributes]::ReparsePoint) { return $false }
            foreach ($file in $hashes.Keys) {
                $candidate = Join-Path $folder.FullName $file
                if (!(Test-Path -LiteralPath $candidate -PathType Leaf) -or
                    (Get-FileHash -LiteralPath $candidate -Algorithm SHA256).Hash -ne $hashes[$file]) { return $false }
            }
            return $true
        })
    if ($selected.Count -ne 1) { throw 'Unable to uniquely verify the camera package in DriverStore.' }
    if ($StageOnly) { return }
    if (!$Battery) {
        $inventory = @(Get-PnpDevice)
        $names = @($nodeName)
        if ($AvStream) { $names += 'ELISH_CAMERA_REAR','ELISH_CAMERA_DEPTH' }
        foreach ($nodeName in $names) {
            if ($nodeName -eq 'ELISH_CAMERA_REAR') { $description = 'Xiaomi Pad 5 Pro Rear Camera' }
            if ($nodeName -eq 'ELISH_CAMERA_DEPTH') { $description = 'Xiaomi Pad 5 Pro Hi556 Auxiliary Camera' }
            $nodes = @($inventory | Where-Object { $_.InstanceId -like "ROOT\$nodeName\*" -or $_.HardwareID -contains "ROOT\$nodeName" })
            if ($nodes.Count -gt 1) { throw "Multiple $nodeName nodes found." }
            if (!$nodes.Count) { Add-CameraNode }
        }
    } elseif (!(Test-Path $serviceKey)) { throw 'Bind ELISH\PM8150B_BATT first.' }
    if (-not (Test-Path -LiteralPath $serviceKey)) {
        Write-Host 'Camera package staged. Reboot for initial camera PnP binding.'
        return
    }
    $current = (Get-ItemProperty -LiteralPath $serviceKey).ImagePath
    if ($current -notmatch $imagePattern) {
        throw 'Existing camera service image has an unexpected path. Package staged only.'
    }
    $image = '\SystemRoot\System32\DriverStore\FileRepository\' + $selected[0].Name + "\$service.sys"
    if ($image -ieq $current) {
        Write-Host 'Camera service already selects the verified package.'
        return
    }
    [void](New-Item -ItemType Directory -Path $stateDir -Force)
    [pscustomobject]@{ ImagePath = $current } | ConvertTo-Json | Set-Content -LiteralPath $stateFile -Encoding UTF8
    Set-NextCameraImage $image
    Write-Host "Reboot to activate. Previous image recorded in $stateFile"
}

#endregion

#region 单项维护与相机安装
if ($CameraSmmu) {
    if ($CameraProfile) { Invoke-ElishCameraSmmu -Action $CameraSmmu -Profile $CameraProfile }
    else { Invoke-ElishCameraSmmu -Action $CameraSmmu }
    return
}
if ($CameraRollback) {
    Invoke-ElishCameraPackage -Rollback -Battery:($CameraRollback -eq 'Battery') -AvStream:($CameraRollback -eq 'AvStream') -Torch:($CameraRollback -eq 'Torch')
    return
}
if ($Lid) {
    if ($CameraDsp -or $Qcdx -or $OnlyCamera -or $SkipKona -or $AutoRebootSeconds) { throw 'Use -Lid separately and reboot after verification.' }
    Invoke-ElishLid -RootPath $RootPath -Action $Lid -StageOnly:$StageOnly
    return
}
if ($CameraDsp -and ($Qcdx -or $OnlyCamera -or $SkipKona)) { throw 'Use -CameraDsp as a separate phase.' }
if ($Qcdx) {
    if ($StageOnly -or $OnlyCamera -or $SkipKona) { throw 'Use -Qcdx as a separate phase.' }
    Invoke-ElishQcdx -RootPath $RootPath -Phase $Qcdx -RebootSeconds $AutoRebootSeconds
    return
}
$KonaDir = Join-Path $RootPath "Platform\Kona"
$DrvDir  = Join-Path $RootPath "Platform\Drivers"
function Import-ElishTestDriverCertificate {
    $cerPath = Join-Path $DrvDir 'ElishTestDriverCert.cer'
    if (Test-Path -LiteralPath $cerPath -PathType Leaf) {
        $cerObj = New-Object System.Security.Cryptography.X509Certificates.X509Certificate2($cerPath)
        foreach ($store in 'Root', 'TrustedPublisher') {
            certutil.exe -addstore -f $store $cerPath | Out-Null
            if ($LASTEXITCODE -ne 0) { throw "Failed to import test driver certificate into LocalMachine$store ($LASTEXITCODE)." }
        }
        Write-Host "Imported test driver certificate $($cerObj.Thumbprint)" -ForegroundColor Green
    }
}
function Repair-ElishStagedTrust {
    # WinPE DISM stages packages offline and records each package's signer
    # score from the running WinPE trust stores. When WinPE does not trust the
    # test certificate the package is stored as Unsigned (0x80000000). Such a
    # package still binds when no other driver exists for the device, but it
    # loses to any inbox driver (display.inf for QCDX, input.inf for the
    # magnetic keyboard). Remove only the unused pre-staged copy so the online
    # import validates the catalog and records its Authenticode score instead.
    param([Parameter(Mandatory)][string]$InfPath,[switch]$Install)
    $leaf = Split-Path $InfPath -Leaf
    # Enumerate the published DriverStore package through the official API.
    # The qcdx8280.inf package has no usable HKLM\SYSTEM\DriverDatabase key
    # (it is absent from DriverPackages on real systems), so the registry
    # cannot be used to discover its oemXX.inf name.
    $entries = @()
    try {
        $entries = @(Get-WindowsDriver -Online -ErrorAction Stop | Where-Object { [IO.Path]::GetFileName([string]$_.OriginalFileName) -eq $leaf })
    } catch {
        Write-Warning ("Cannot enumerate DriverStore packages for $leaf : " + $_.Exception.Message)
    }
    foreach ($entry in $entries) {
        $oem = [string]$entry.Driver
        if ($oem -notmatch '^oem[0-9]+\.inf$') { continue }
        # No /force and no /uninstall: Windows refuses removal while a device
        # still uses the package, and keeping an in-use package is the safe
        # outcome here.
        & pnputil.exe /delete-driver $oem | Out-Null
        if ($LASTEXITCODE -ne 0) {
            # Already active / in use: nothing to repair, keep it silently.
            Write-Host ("  Keeping active driver package $oem ($leaf).")
            continue
        }
        Write-Host ("  Removed pre-staged package $oem ($leaf) for online re-import.")
    }
    if ($Install) {
        & pnputil.exe /add-driver $InfPath /install
        if ($LASTEXITCODE -notin 0,259,3010) { throw "Online import of $leaf failed ($LASTEXITCODE)" }
    } else {
        & pnputil.exe /add-driver $InfPath
        if ($LASTEXITCODE -notin 0,259,3010) { throw "Online import of $leaf failed ($LASTEXITCODE)" }
    }
}
if ($OnlyTouch -or $OnlyKeyboard) {
    Import-ElishTestDriverCertificate
    $name = if ($OnlyKeyboard) { 'elish-keyboard' } else { 'elish-touch' }
    $folder = if ($OnlyKeyboard) { 'elish-keyboard' } else { 'elish-touch' }
    $package = Join-Path $DrvDir $folder
    $files = @("$name.inf","$name.sys","$name.cat")
    if ($OnlyTouch) { $files += 'firmware/novatek_nt36523_fw01.bin','firmware/novatek_nt36523_fw02.bin' }
    foreach ($file in $files) {
        if (!(Test-Path -LiteralPath (Join-Path $package $file) -PathType Leaf)) {
            throw "Missing $name package file: $file"
        }
    }
    if ($StageOnly) {
        & pnputil.exe /add-driver (Join-Path $package "$name.inf")
        if ($LASTEXITCODE -notin 0,3010,259) { throw "$name staging failed ($LASTEXITCODE)" }
    } else {
        $restart = Request-ElishDeferredPackage $package
        Write-Host "Queued complete $name package for next boot. NeedReboot=$restart."
        if ($AutoRebootSeconds -gt 0) {
            & shutdown.exe /r /t $AutoRebootSeconds
            if ($LASTEXITCODE -ne 0) { throw "Failed to schedule $name activation reboot ($LASTEXITCODE)" }
        }
    }
    return
}
function Install-ElishCamera {
    $package = Join-Path $DrvDir 'elish-camera'
    foreach ($name in 'elish-camera','elish-camera-avstream') {
        foreach ($ext in 'sys','inf','cat') {
            if (!(Test-Path -LiteralPath (Join-Path $package "$name.$ext") -PathType Leaf)) { throw "Missing $name.$ext" }
        }
    }
    # Photo FlashControl requires the bounded pulse IOCTL from elish-torch.
    $torch = Join-Path $DrvDir 'elish-torch'
    foreach ($ext in 'sys','inf','cat') {
        if (!(Test-Path -LiteralPath (Join-Path $torch "elish-torch.$ext") -PathType Leaf)) { throw "Missing camera flash dependency elish-torch.$ext" }
    }
    Invoke-ElishCameraPackage -Package $torch -Torch -StageOnly
    # Verify both packages in DriverStore before switching either image.
    Invoke-ElishCameraPackage -Package $package -StageOnly
    Invoke-ElishCameraPackage -Package $package -AvStream -StageOnly
    if ($CameraBattery) { Invoke-ElishCameraPackage -Package "$DrvDir/elish-batt" -Battery -StageOnly }
    if ($StageOnly) { return }
    Invoke-ElishCameraPackage -Package $torch -Torch -AlreadyStaged
    if ($OnlyCamera -or (Test-Path 'HKLM:/SYSTEM/CurrentControlSet/Services/qcsmmu0')) {
        Invoke-ElishCameraSmmu -Action Stage
    } else {
        Write-Host 'After qcsmmu0 is bound, use -OnlyCamera to configure the AndroidIfe1 route.'
    }
    if ($CameraBattery) { Invoke-ElishCameraPackage -Package "$DrvDir/elish-batt" -Battery -AlreadyStaged }
    Invoke-ElishCameraPackage -Package $package -AlreadyStaged
    Invoke-ElishCameraPackage -Package $package -AvStream -AlreadyStaged
}
if ($OnlyCamera) {
    Import-ElishTestDriverCertificate
    Install-ElishCamera
    if (!$StageOnly -and $AutoRebootSeconds -gt 0) {
        & shutdown.exe /r /t $AutoRebootSeconds
        if ($LASTEXITCODE -ne 0) { throw "Failed to schedule the camera activation reboot ($LASTEXITCODE)." }
    }
    return
}
#endregion

$ScrDir  = Join-Path $RootPath "Platform\Scripts"

$script:RebootRequired = $false
$script:RebootDrivers = New-Object 'System.Collections.Generic.List[string]'

function Install-InfPackage([string]$InfPath,[switch]$StageOnlyMode) {
    $arguments=@('/add-driver',$InfPath)
    if (!$StageOnlyMode) { $arguments+='/install' }
    & pnputil.exe @arguments
    if ($LASTEXITCODE -notin 0,3010,259) { throw "PnPUtil failed $InfPath ($LASTEXITCODE)" }
    $script:RebootRequired=$true
    $script:RebootDrivers.Add((Split-Path $InfPath -Leaf))
}
if ($CameraDsp) {
    # Both legacy DSP clients leave WAIT=3 on AMC0. Update the existing
    # bindings together without restarting any devices or changing firmware.
    Import-ElishTestDriverCertificate
    $plan = @()
    $repo = Join-Path $env:SystemRoot 'System32/DriverStore/FileRepository'
    foreach ($folder in 'elish-audio','elish-sensors') {
        $name = $folder
        $package = Join-Path $DrvDir $folder
        Install-InfPackage -InfPath "$package/$name.inf" -StageOnlyMode
        if ($StageOnly) { continue }
        $service = $name.Replace('-','')
        $key = "HKLM:/SYSTEM/CurrentControlSet/Services/$service"
        $old = (Get-ItemProperty -LiteralPath $key).ImagePath
        if ($old -notmatch ('^(?:\\SystemRoot\\)?System32\\drivers\\'+$name+'(?:-[a-f0-9]{64})?\.sys$') -or
            !(Test-Path -LiteralPath (Join-Path $env:SystemRoot ($old -replace '^\\SystemRoot\\','')) -PathType Leaf)) {
            throw "Unrecognized $service baseline. Staged only."
        }
        $hash = (Get-FileHash -LiteralPath "$package/$name.sys").Hash
        $staged = @(Get-ChildItem -LiteralPath $repo -Directory -Filter "$name.inf_arm64_*" | Where-Object {
            !($_.Attributes -band [IO.FileAttributes]::ReparsePoint) -and
            (Test-Path -LiteralPath "$($_.FullName)/$name.sys") -and
            (Get-FileHash -LiteralPath "$($_.FullName)/$name.sys").Hash -eq $hash
        })
        if (!$staged.Count) { throw "Cannot verify staged $name" }
        $relative = "System32\drivers\$name-$hash.sys"
        $dst = Join-Path $env:SystemRoot $relative
        if (!(Test-Path -LiteralPath $dst)) { Copy-Item -LiteralPath "$($staged[0].FullName)/$name.sys" -Destination $dst }
        if ((Get-FileHash -LiteralPath $dst).Hash -ne $hash) { throw "Hash mismatch $dst" }
        $next = "\SystemRoot\$relative"
        if ($old -ine $next) { $plan += [pscustomobject]@{ Key=$key; Old=$old; New=$next } }
    }
    if (!$plan.Count) { Write-Host 'No DSP image changes required.'; return }
    $stateDir = Join-Path $env:ProgramData 'Elish-Camera'
    New-Item -ItemType Directory -Path $stateDir -Force | Out-Null
    $snapshot = Join-Path $stateDir ('dsp-'+(Get-Date -Format 'yyyyMMdd-HHmmss-fff')+'.json')
    ConvertTo-Json -InputObject $plan | Set-Content -LiteralPath $snapshot -Encoding UTF8
    $changed = @()
    try {
        foreach ($item in $plan) {
            if ((Get-ItemProperty $item.Key).ImagePath -ine $item.Old) { throw 'DSP baseline changed' }
            Set-ItemProperty $item.Key ImagePath $item.New -Type ExpandString
            $changed += $item
            (Get-Item $item.Key).Flush()
            if ((Get-ItemProperty $item.Key).ImagePath -ine $item.New) { throw 'DSP image selection failed' }
        }
    } catch {
        foreach ($item in $changed) {
            Set-ItemProperty $item.Key ImagePath $item.Old -Type ExpandString
            (Get-Item $item.Key).Flush()
        }
        throw
    }
    Write-Host "Reboot to activate DSP updates. Previous images recorded in $snapshot"
    if ($AutoRebootSeconds -gt 0) { & shutdown.exe /r /t $AutoRebootSeconds }
    return
}
function Set-ElishAuxService($name,$startup) {
    $file=Get-ChildItem $DrvDir -Recurse -Filter "$name.sys"|Select-Object -First 1
    if (!$file) { throw "Missing $name.sys" }
    $hash=(Get-FileHash $file.FullName).Hash
    $path="System32\drivers\$name-$hash.sys"
    $to=Join-Path $env:SystemRoot $path
    if (!(Test-Path $to)) { Copy-Item -LiteralPath $file.FullName -Destination $to }
    if ((Get-FileHash $to).Hash -ne $hash) { throw "Hash mismatch $to" }
    $action=if(Test-Path "HKLM:/SYSTEM/CurrentControlSet/Services/$name"){'config'}else{'create'}
    & sc.exe $action $name type= kernel start= $startup binPath= "\SystemRoot\$path"
    if ($LASTEXITCODE) { throw "Failed to configure $name" }
}
function Test-ElishStagedInf([string]$InfPath) {
    # True when an INF with identical content is already imported into the
    # online DriverStore (WinPE injected every manifest package offline before
    # the first Windows boot). Uses the cached Get-WindowsDriver inventory.
    $name=Split-Path $InfPath -Leaf
    $hash=(Get-FileHash -LiteralPath $InfPath -Algorithm SHA256).Hash
    foreach ($entry in $script:StagedInventory) {
        if ([IO.Path]::GetFileName($entry.OriginalFileName) -ne $name) { continue }
        try {
            if ((Test-Path -LiteralPath $entry.OriginalFileName -PathType Leaf) -and
                (Get-FileHash -LiteralPath $entry.OriginalFileName -Algorithm SHA256).Hash -eq $hash) { return $true }
        } catch { }
    }
    return $false
}
function Test-ElishGptGuardPrepared {
    # WinPE stage-gptguard.cmd prepares the boot-start disk filter offline:
    # service Start=0/Type=1 with an existing image and UpperFilters placing
    # elish-gptguard directly before partmgr.
    try {
        $svc=Get-ItemProperty -LiteralPath 'HKLM:/SYSTEM/CurrentControlSet/Services/elish-gptguard' -ErrorAction Stop
        $filters=@((Get-ItemProperty -LiteralPath 'HKLM:/SYSTEM/CurrentControlSet/Control/Class/{4d36e967-e325-11ce-bfc1-08002be10318}' -ErrorAction Stop).UpperFilters)
        if ($svc.Start -ne 0 -or $svc.Type -ne 1) { return $false }
        $image=[string]$svc.ImagePath
        if (!$image) { return $false }
        $imagePath=$image -replace '^\\SystemRoot\\',''
        if (![IO.Path]::IsPathRooted($imagePath)) { $imagePath=Join-Path $env:SystemRoot $imagePath }
        if (!(Test-Path -LiteralPath $imagePath -PathType Leaf)) { return $false }
        $guard=[array]::IndexOf($filters,'elish-gptguard')
        $partmgr=[array]::IndexOf($filters,'partmgr')
        return ($guard -ge 0 -and $partmgr -gt 0 -and $guard -eq ($partmgr-1))
    } catch { return $false }
}
function Write-ElishFirstBootError([string]$Message) {
    Write-Host ('[ERROR] ' + $Message) -ForegroundColor Red
    try {
        $dir=Join-Path $env:ProgramData 'Elish-Install'
        New-Item -ItemType Directory -Path $dir -Force | Out-Null
        ((Get-Date -Format s)+' '+$Message) | Add-Content -LiteralPath (Join-Path $dir 'errors.log') -Encoding UTF8
    } catch { }
}
function Install-ElishOptionalFingerprint {
    $fingerprintNeedsReboot=$false
    $options=@{Action='Stage';RootPath=$RootPath;StageOnly=[bool]$StageOnly;RebootRequired=[ref]$fingerprintNeedsReboot}
    if($FingerprintVendor -eq 'Skip'){$options.StageOnly=$true}
    elseif($FingerprintVendor -in 'Goodix','Fpc'){$options.Vendor=$FingerprintVendor}
    try {
        & (Join-Path $RootPath 'Platform/Scripts/Install-ElishFingerprint.ps1') @options
    } catch {
        $script:FingerprintInstallError=$_.Exception.Message
        Write-Host ('[ERROR] Fingerprint installation failed: '+$script:FingerprintInstallError) -ForegroundColor Red
        Write-Warning 'Other driver results are retained. Reboot as requested, then retry -Fingerprint Stage with the confirmed hardware vendor.'
        try {
            $dir=Join-Path $env:ProgramData 'Elish-Fingerprint'
            New-Item -ItemType Directory -Path $dir -Force | Out-Null
            ((Get-Date -Format s)+' '+$script:FingerprintInstallError) | Add-Content -LiteralPath (Join-Path $dir 'install-errors.log') -Encoding UTF8
        } catch {
            Write-Warning ('Cannot write fingerprint error log: '+$_.Exception.Message)
        }
    } finally {
        # A package may already be queued even if a later optional action
        # failed. Pure staging and a no-op must not claim activation queued.
        if($fingerprintNeedsReboot){$script:RebootRequired=$true;$script:RebootDrivers.Add('elish-fingerprint')}
    }
}
Import-ElishTestDriverCertificate
Invoke-ElishQcdx -RootPath $RootPath -Phase Check
$platformRoot=Join-Path $RootPath 'Platform'
# Unused reference ACPI nodes are hidden by the matching UEFI's ELISHHID
# SSDT. The archived elish-null INF is no longer an installation component.
$order=@(Get-Content (Join-Path $platformRoot 'driver-order.txt') | Where-Object {$_ -and !($_.StartsWith('#'))} | ConvertFrom-Csv -Header Phase,Package)
if (!$order.Count) { throw 'Empty platform driver order' }
Write-Host '=== 1. Storage, platform providers and early input ===' -ForegroundColor Cyan
foreach ($entry in ($order | Where-Object Phase -in 'Storage','Platform','Early')) {
    if ($FirstBoot -or ($SkipKona -and $entry.Package -like 'Kona\*')) { continue }
    $infs=@(Get-ChildItem -LiteralPath (Join-Path $platformRoot $entry.Package) -Filter '*.inf' -Recurse -File)
    if (!$infs.Count) { throw "No INF in $($entry.Package)" }
    foreach ($inf in $infs) { Install-InfPackage $inf.FullName -StageOnlyMode }
}
if ($FirstBoot) {
    # TrEE is checked by QCDX and the final fingerprint phase. Its startup
    # must not prevent independent board devices from being installed first.
    $required='qcscm','qcpep_8480','qcgpio','qci2c','qcGLINK','qcsyscache','qcPILC','qcsmmu0','qcsmmu'
    for ($retry=0; $retry -lt 24; $retry++) {
        $ready=@(Get-CimInstance Win32_PnPEntity | Where-Object { $_.ConfigManagerErrorCode -eq 0 } | Select-Object -ExpandProperty Service)
        $absent=@($required | Where-Object { $_ -notin $ready })
        if (!$absent.Count) { break }
        if ($retry % 6 -eq 5) { Write-Host ('Waiting for WinPE platform drivers: ' + ($absent -join ', ')) }
        Start-Sleep -Seconds 5
    }
    if ($absent.Count) { Write-ElishFirstBootError ('WinPE platform drivers did not start: ' + ($absent -join ', ')) }
}

function Test-ElishSlpiFirmwareSet([string]$Directory) {
    # Match Sources\elish-sensors\elish_slpi.c exactly:
    # ELF32 header; e_phnum at byte 44; program headers start at byte 52;
    # for each PT_LOAD entry i with mem_size != 0 and the same vendor-flag
    # exclusion, the driver opens slpi.bXX when file_size != 0.
    $mdtPath = Join-Path $Directory 'slpi.mdt'
    if (-not (Test-Path -LiteralPath $mdtPath -PathType Leaf)) { return $false }
    try {
        $bytes = [IO.File]::ReadAllBytes($mdtPath)
        if ($bytes.Length -lt 64 -or $bytes.Length -gt (8 * 1024 * 1024)) { return $false }
        if ($bytes[0] -ne 0x7F -or $bytes[1] -ne 0x45 -or $bytes[2] -ne 0x4C -or $bytes[3] -ne 0x46) { return $false }
        # Current loader expects ELF32, little-endian and a fixed ELF32 header layout.
        if ($bytes[4] -ne 1 -or $bytes[5] -ne 1) { return $false }
        $phnum = [BitConverter]::ToUInt16($bytes, 44)
        if ($phnum -eq 0 -or (52 + (32 * [int]$phnum)) -gt $bytes.Length) { return $false }
        $segmentCount = 0
        for ($i = 0; $i -lt $phnum; $i++) {
            $p = 52 + (32 * [int]$i)
            $type = [BitConverter]::ToUInt32($bytes, $p)
            $flags = [BitConverter]::ToUInt32($bytes, $p + 24)
            $fileSize = [BitConverter]::ToUInt32($bytes, $p + 16)
            $memSize = [BitConverter]::ToUInt32($bytes, $p + 20)
            if ($type -ne 1 -or (($flags -band (7 -shl 24)) -eq (2 -shl 24)) -or $memSize -eq 0) { continue }
            if ($fileSize -eq 0) { continue }
            # elish_slpi.c formats the segment index as exactly two decimal digits.
            if ($i -gt 99) { return $false }
            $segmentCount++
            $segmentName = 'slpi.b{0:D2}' -f $i
            $segmentPath = Join-Path $Directory $segmentName
            if (-not (Test-Path -LiteralPath $segmentPath -PathType Leaf)) { return $false }
            $segment = Get-Item -LiteralPath $segmentPath
            if ([UInt64]$segment.Length -ne [UInt64]$fileSize -or $segment.Length -gt (8 * 1024 * 1024)) { return $false }
        }
        return ($segmentCount -gt 0)
    } catch {
        Write-Warning "Unable to validate SLPI firmware in '$Directory': $($_.Exception.Message)"
        return $false
    }
}

Write-Host '=== 2. Native Elish packages ===' -ForegroundColor Cyan
if ($FirstBoot) {
    # WinPE injected every manifest package offline and PnP bound the matching
    # devices during boot. Verify each package is in the DriverStore and only
    # fall back to pnputil for anything that is missing.
    try {
        $script:StagedInventory=@(Get-WindowsDriver -Online -ErrorAction Stop | Select-Object Driver,OriginalFileName)
    } catch {
        $script:StagedInventory=@()
        Write-ElishFirstBootError ('DriverStore inventory failed: ' + $_.Exception.Message)
    }
}
foreach ($entry in ($order | Where-Object Phase -eq 'Native')) {
    $folder=Join-Path $platformRoot $entry.Package
    $infs=@(Get-ChildItem -LiteralPath $folder -Filter '*.inf' -Recurse -File)
    if (!$infs.Count) { throw "No INF in $folder" }
    if ($entry.Package -like '*elish-sensors' -and !(Test-ElishSlpiFirmwareSet (Join-Path $folder 'firmware'))) {
        throw 'SLPI firmware is incomplete. Check slpi.mdt and its segments.'
    }
    foreach ($inf in $infs) {
        if ($FirstBoot -and $entry.Package -eq 'Drivers\elish-keyboard') {
            # The magnetic keyboard filter shares its hardware IDs with the
            # inbox input.inf. Re-import online when the offline copy carries
            # no verified signer score so it can win the PnP ranking. When the
            # filter service is already running the bound package is verified
            # and must stay untouched.
            $keyboardDriver = Get-CimInstance Win32_SystemDriver -Filter "Name='elish-keyboard'" -ErrorAction SilentlyContinue
            if ($keyboardDriver -and $keyboardDriver.State -eq 'Running') {
                Write-Host '  [OK] elish-keyboard filter is running.'
                continue
            }
            try {
                Repair-ElishStagedTrust -InfPath $inf.FullName -Install
                Write-Host ('  [OK] online-verified keyboard filter: ' + $inf.Name)
            } catch { Write-ElishFirstBootError ('elish-keyboard trust repair failed: ' + $_.Exception.Message) }
            continue
        }
        if ($FirstBoot) {
            try {
                if (Test-ElishStagedInf $inf.FullName) { Write-Host ('  [OK] already injected offline: ' + $inf.Name); continue }
            } catch { Write-ElishFirstBootError ('DriverStore inventory failed: ' + $_.Exception.Message) }
        }
        Install-InfPackage $inf.FullName -StageOnlyMode:$StageOnly
    }
}

if ($FirstBoot) {
    # Optional subsystems must not block the remaining first-boot drivers: the
    # GPT guard is already armed offline by WinPE, and camera routing can be
    # completed later with -OnlyCamera. Record failures and continue.
    if (Test-ElishGptGuardPrepared) {
        Write-Host '  [OK] GPT guard filter already prepared offline by WinPE.'
        $script:RebootRequired=$true; $script:RebootDrivers.Add('elish-gptguard')
    } else {
        try {
            & (Join-Path $RootPath 'Platform/Scripts/Install-ElishGptGuard.ps1') -Action Stage -RootPath $RootPath -StageOnly:$StageOnly
            $script:RebootRequired=$true; $script:RebootDrivers.Add('elish-gptguard')
        } catch {
            Write-ElishFirstBootError ('elish-gptguard online stage failed: ' + $_.Exception.Message)
        }
    }
    try {
        Install-ElishCamera
    } catch {
        Write-ElishFirstBootError ('elish-camera installation failed: ' + $_.Exception.Message)
    }
} else {
    & (Join-Path $RootPath 'Platform/Scripts/Install-ElishGptGuard.ps1') -Action Stage -RootPath $RootPath -StageOnly:$StageOnly
    if (!$StageOnly) { $script:RebootRequired=$true; $script:RebootDrivers.Add('elish-gptguard') }
    Install-ElishCamera
}
if ($StageOnly) {
    foreach ($pattern in 'elish-gps.inf','elish-torch.inf') {
        Get-ChildItem $DrvDir -Filter $pattern -Recurse | ForEach-Object { Install-InfPackage $_.FullName -StageOnlyMode }
    }
    Invoke-ElishQcdx -RootPath $RootPath -Phase Stage
    Install-ElishOptionalFingerprint
    return
}
Write-Host "=== 4. Creating ROOT\ELISH_GPS node (if missing) & installing elish-gps ===" -ForegroundColor Cyan
$gpsDev = Get-CimInstance Win32_PnPEntity | Where-Object { $_.HardwareID -contains 'ROOT\ELISH_GPS' }
if (-not $gpsDev) {
    Add-Type -TypeDefinition 'using System;using System.Runtime.InteropServices;public class GpsDev{[StructLayout(LayoutKind.Sequential)]public struct D{public uint s;public Guid g;public uint i;public IntPtr r;}[DllImport("setupapi.dll",SetLastError=true)]public static extern IntPtr SetupDiCreateDeviceInfoList(ref Guid g,IntPtr h);[DllImport("setupapi.dll",CharSet=CharSet.Unicode,SetLastError=true)]public static extern bool SetupDiCreateDeviceInfoW(IntPtr l,string n,ref Guid g,string d,IntPtr h,uint f,ref D o);[DllImport("setupapi.dll",CharSet=CharSet.Unicode,SetLastError=true)]public static extern bool SetupDiSetDeviceRegistryPropertyW(IntPtr l,ref D o,uint p,byte[] b,uint sz);[DllImport("setupapi.dll",SetLastError=true)]public static extern bool SetupDiCallClassInstaller(uint f,IntPtr l,ref D o);[DllImport("setupapi.dll")]public static extern bool SetupDiDestroyDeviceInfoList(IntPtr l);}'
    $g = [Guid]"{4d36e978-e325-11ce-bfc1-08002be10318}"
    $h = [GpsDev]::SetupDiCreateDeviceInfoList([ref]$g, [IntPtr]::Zero)
    $d = New-Object GpsDev+D; $d.s = [Runtime.InteropServices.Marshal]::SizeOf($d)
    [void][GpsDev]::SetupDiCreateDeviceInfoW($h, "ELISH_GPS", [ref]$g, "Xiaomi Pad 5 Pro Airoha AG3335 GNSS (COM)", [IntPtr]::Zero, 1, [ref]$d)
    $b = [Text.Encoding]::Unicode.GetBytes("ROOT\ELISH_GPS`0`0")
    [void][GpsDev]::SetupDiSetDeviceRegistryPropertyW($h, [ref]$d, 1, $b, $b.Length)
    [void][GpsDev]::SetupDiCallClassInstaller(0x19, $h, [ref]$d)
    [void][GpsDev]::SetupDiDestroyDeviceInfoList($h)
}
$gpsInf = Get-ChildItem $DrvDir -Filter "elish-gps.inf" -Recurse | Select-Object -First 1 -ExpandProperty FullName
if ($gpsInf) {
    try { Install-InfPackage -InfPath $gpsInf -StageOnlyMode:([bool]$gpsDev -and !$FirstBoot) }
    catch { if (!$FirstBoot) { throw } else { Write-ElishFirstBootError ('elish-gps bind failed: ' + $_.Exception.Message) } }
}
try {
    Set-ElishAuxService elish-otg auto
    Set-ElishAuxService elish-rtc system
} catch {
    if (!$FirstBoot) { throw }
    Write-ElishFirstBootError ('aux service setup failed: ' + $_.Exception.Message)
}
Write-Host "=== 5. Creating ROOT\ELISH_TORCH node (if missing) & installing elish-torch ===" -ForegroundColor Cyan
$torchDev = Get-CimInstance Win32_PnPEntity | Where-Object { $_.HardwareID -contains 'ROOT\ELISH_TORCH' }
if (-not $torchDev) {
    Add-Type -TypeDefinition 'using System;using System.Runtime.InteropServices;public class TorchDev{[StructLayout(LayoutKind.Sequential)]public struct D{public uint s;public Guid g;public uint i;public IntPtr r;}[DllImport("setupapi.dll",SetLastError=true)]public static extern IntPtr SetupDiCreateDeviceInfoList(ref Guid g,IntPtr h);[DllImport("setupapi.dll",CharSet=CharSet.Unicode,SetLastError=true)]public static extern bool SetupDiCreateDeviceInfoW(IntPtr l,string n,ref Guid g,string d,IntPtr h,uint f,ref D o);[DllImport("setupapi.dll",CharSet=CharSet.Unicode,SetLastError=true)]public static extern bool SetupDiSetDeviceRegistryPropertyW(IntPtr l,ref D o,uint p,byte[] b,uint sz);[DllImport("setupapi.dll",SetLastError=true)]public static extern bool SetupDiCallClassInstaller(uint f,IntPtr l,ref D o);[DllImport("setupapi.dll")]public static extern bool SetupDiDestroyDeviceInfoList(IntPtr l);}'
    $tg = [Guid]"{4d36e97d-e325-11ce-bfc1-08002be10318}"
    $th = [TorchDev]::SetupDiCreateDeviceInfoList([ref]$tg, [IntPtr]::Zero)
    $td = New-Object TorchDev+D; $td.s = [Runtime.InteropServices.Marshal]::SizeOf($td)
    [void][TorchDev]::SetupDiCreateDeviceInfoW($th, "ELISH_TORCH", [ref]$tg, "Xiaomi Pad 5 Pro PM8150L Torch LED", [IntPtr]::Zero, 1, [ref]$td)
    $tb = [Text.Encoding]::Unicode.GetBytes("ROOT\ELISH_TORCH`0`0")
    [void][TorchDev]::SetupDiSetDeviceRegistryPropertyW($th, [ref]$td, 1, $tb, $tb.Length)
    [void][TorchDev]::SetupDiCallClassInstaller(0x19, $th, [ref]$td)
    [void][TorchDev]::SetupDiDestroyDeviceInfoList($th)
}
$torchInf = Get-ChildItem $DrvDir -Filter "elish-torch.inf" -Recurse | Select-Object -First 1 -ExpandProperty FullName
if ($torchInf) {
    try { Install-InfPackage -InfPath $torchInf -StageOnlyMode:([bool]$torchDev -and !$FirstBoot) }
    catch { if (!$FirstBoot) { throw } else { Write-ElishFirstBootError ('elish-torch bind failed: ' + $_.Exception.Message) } }
}
if ($FirstBoot) {
    try { Invoke-ElishQcdx -RootPath $RootPath -Phase Update }
    catch { Write-ElishFirstBootError ('QCDX runtime setup failed: ' + $_.Exception.Message) }
} else {
    Invoke-ElishQcdx -RootPath $RootPath -Phase Update
}
$script:RebootRequired=$true
$script:RebootDrivers.Add('QCDX')
Write-Host '=== 6. Queuing optional fingerprint package for reboot ===' -ForegroundColor Cyan
Install-ElishOptionalFingerprint
if ($FirstBoot) {
    # Single pass: everything that the final reboot settles (fingerprint queue,
    # camera/torch/GPS root nodes, HVX child) completes without running this
    # script again. Schedule exactly one reboot and return.
    Write-Host '=== First-boot runtime binding finished; no automatic retry loop ===' -ForegroundColor Green
    try {
        $stateDir=Join-Path $env:ProgramData 'Elish-Install'
        Set-Content -LiteralPath (Join-Path $stateDir 'last-pass.txt') -Value ((Get-Date -Format s)+' completed') -Encoding Ascii
    } catch { }
    if ($AutoRebootSeconds -gt 0) {
        Write-Host ''
        Write-Host ('全部驱动与固件已配置完成。系统将在 ' + $AutoRebootSeconds + ' 秒后自动重启一次以激活剩余设备，请勿操作。') -ForegroundColor Green
        & shutdown.exe /r /t $AutoRebootSeconds /f | Out-Null
        # Keep the window alive during the countdown so the user sees why the
        # machine is about to restart; the forced reboot closes it.
        try { Stop-Transcript | Out-Null } catch { }
        for ($remaining = $AutoRebootSeconds; $remaining -gt 0; $remaining--) {
            if ($remaining -eq $AutoRebootSeconds -or ($remaining % 5 -eq 0)) {
                Write-Host ('  ' + $remaining + ' 秒后自动重启（可按 Ctrl+C 保留窗口；取消重启: shutdown /a）')
            }
            Start-Sleep -Seconds 1
        }
        return
    } else {
        Write-Host '全部驱动与固件已配置完成。' -ForegroundColor Green
    }
    try { Stop-Transcript | Out-Null } catch { }
    return
}
Write-Host "`n============================================================" -ForegroundColor Cyan
if ($script:RebootRequired) {
    Write-Host "以下驱动需要重启后生效：" -ForegroundColor Yellow
    $script:RebootDrivers | Select-Object -Unique | ForEach-Object { Write-Host "  - $_" -ForegroundColor Yellow }
} else {
    Write-Host "驱动安装步骤已完成，无需重启。" -ForegroundColor Green
}

if ($AutoRebootSeconds -gt 0) {
    & shutdown.exe /r /t $AutoRebootSeconds
} elseif ($script:RebootRequired -and !$NoRebootPrompt) {
    if ((Read-Host 'Reboot now? (Y/N)') -match '^[Yy]$') { & shutdown.exe /r /t 5 }
}
