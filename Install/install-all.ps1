param(
    [string]$RootPath = (Split-Path -Parent $PSScriptRoot),
    [switch]$StageOnly,
    [switch]$NoRebootPrompt,
    [int]$AutoRebootSeconds = 0,
    [switch]$LiveInstall,
    [switch]$SkipKona,
    [switch]$OnlyD3D11Umd,
    [switch]$DisplayOn
)

try {
    Set-ExecutionPolicy -ExecutionPolicy RemoteSigned -Scope CurrentUser -Force -ErrorAction Stop | Out-Null
} catch {
}

# Always relaunch this installer with a high-integrity token before touching
# DriverStore, System32, BCD, certificates or HKLM. An account named
# "Administrator" is not necessarily running an elevated PowerShell token.
function ConvertTo-PsSingleQuotedLiteral {
    param([Parameter(Mandatory = $true)][string]$Value)
    return "'" + $Value.Replace("'", "''") + "'"
}

function Test-ElishProcessElevated {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

if (-not (Test-ElishProcessElevated)) {
    if ($env:ELISH_INSTALL_ELEVATION_RELAUNCHED -eq '1') {
        throw 'The elevated child process still does not have an Administrator token. Check UAC policy and launch Windows PowerShell as Administrator.'
    }
    $scriptFull = [IO.Path]::GetFullPath($PSCommandPath)
    $rootFull = [IO.Path]::GetFullPath($RootPath)
    $workingFull = [IO.Path]::GetFullPath((Get-Location).Path)

    $invoke = '& ' + (ConvertTo-PsSingleQuotedLiteral $scriptFull) + ' -RootPath ' + (ConvertTo-PsSingleQuotedLiteral $rootFull)
    if ($StageOnly) { $invoke += ' -StageOnly' }
    if ($NoRebootPrompt) { $invoke += ' -NoRebootPrompt' }
    if ($AutoRebootSeconds -ne 0) { $invoke += ' -AutoRebootSeconds ' + $AutoRebootSeconds }
    if ($LiveInstall) { $invoke += ' -LiveInstall' }
    if ($SkipKona) { $invoke += ' -SkipKona' }
    if ($OnlyD3D11Umd) { $invoke += ' -OnlyD3D11Umd' }
    if ($DisplayOn) { $invoke += ' -DisplayOn' }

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

$ErrorActionPreference = "Continue"

# Capture the pre-install GPU state before pnputil can create/update the service.
# Existing installations keep their display ownership configuration untouched.
$gpuServiceRegistryPath = "HKLM:\SYSTEM\CurrentControlSet\Services\elishgpu"
$legacyGpuServiceRegistryPath = "HKLM:\SYSTEM\CurrentControlSet\Services\elishrgpu"
$gpuParamsRegistryPath = Join-Path $gpuServiceRegistryPath 'Parameters'
$legacyGpuParamsRegistryPath = Join-Path $legacyGpuServiceRegistryPath 'Parameters'
$gpuServiceKeyExistedBeforeInstall = Test-Path -LiteralPath $gpuServiceRegistryPath
$legacyGpuServiceKeyExistedBeforeInstall = Test-Path -LiteralPath $legacyGpuServiceRegistryPath
$gpuServiceImagePathBeforeInstall = (Get-ItemProperty -Path $gpuServiceRegistryPath -Name 'ImagePath' -ErrorAction SilentlyContinue).ImagePath
$legacyGpuServiceImagePathBeforeInstall = (Get-ItemProperty -Path $legacyGpuServiceRegistryPath -Name 'ImagePath' -ErrorAction SilentlyContinue).ImagePath
$gpuServiceExistedBeforeInstall = ($gpuServiceKeyExistedBeforeInstall -and -not [string]::IsNullOrWhiteSpace([string]$gpuServiceImagePathBeforeInstall)) -or
    ($legacyGpuServiceKeyExistedBeforeInstall -and -not [string]::IsNullOrWhiteSpace([string]$legacyGpuServiceImagePathBeforeInstall))
$gpuParamsReadPath = if (Test-Path -LiteralPath $gpuParamsRegistryPath) { $gpuParamsRegistryPath } else { $legacyGpuParamsRegistryPath }
$displayEnableBeforeInstall = (Get-ItemProperty -Path $gpuParamsReadPath -Name 'DisplayEnable' -ErrorAction SilentlyContinue).DisplayEnable
# BasicDisplay Start=4 alone is NOT proof that elishgpu was previously installed:
# firmware/OEM images can ship with BasicDisplay disabled. Only an existing service
# with ImagePath or an explicit DisplayEnable=1 marker establishes an existing GPU setup.
$gpuWasPreviouslyInstalled = $gpuServiceExistedBeforeInstall -or ($displayEnableBeforeInstall -eq 1)
$gpuIdentityMigration = $legacyGpuServiceKeyExistedBeforeInstall

function Copy-LegacyElishGpuParameters {
    $oldSub = [Microsoft.Win32.Registry]::LocalMachine.OpenSubKey('SYSTEM\CurrentControlSet\Services\elishrgpu\Parameters', $false)
    if ($null -eq $oldSub) { return }
    $newSub = $null
    try {
        $newSub = [Microsoft.Win32.Registry]::LocalMachine.CreateSubKey('SYSTEM\CurrentControlSet\Services\elishgpu\Parameters')
        foreach ($name in $oldSub.GetValueNames()) {
            # The legacy service is authoritative during identity migration. Overwrite
            # any defaults created by AddService so DisplayEnable and restore markers survive.
            $value = $oldSub.GetValue($name, $null, [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
            $kind = $oldSub.GetValueKind($name)
            $newSub.SetValue($name, $value, $kind)
        }
        $newSub.Flush()
        Write-Host '  -> [身份迁移] 已保留旧 elishrgpu Parameters（包括 DisplayEnable / BasicDisplay 恢复值）到 elishgpu。' -ForegroundColor Cyan
    }
    finally {
        if ($newSub) { $newSub.Dispose() }
        $oldSub.Dispose()
    }
}

$KonaDir = Join-Path $RootPath "Platform\Kona"
$DrvDir  = Join-Path $RootPath "Platform\Drivers"
$FwDir   = Join-Path $RootPath "Platform\Extensions\Firmware\System32_drivers"
$ScrDir  = Join-Path $RootPath "Platform\Extensions\Scripts"
$GpuFirmwareSource = Join-Path $FwDir 'elish-gpu'
$GpuFirmwareTarget = Join-Path $env:SystemRoot 'System32\drivers\elish-gpu'
$GpuFirmwareNames = @('a650_gmu.bin', 'a650_sqe.fw', 'a650_zap.elf')
$missingGpuFirmwareSource = @($GpuFirmwareNames | Where-Object { -not (Test-Path -LiteralPath (Join-Path $GpuFirmwareSource $_) -PathType Leaf) })
if ($missingGpuFirmwareSource.Count -gt 0) {
    throw "Elish A650 firmware source is incomplete under '$GpuFirmwareSource'. Missing: $($missingGpuFirmwareSource -join ', ')"
}

$script:RebootRequired = $false
$script:RebootDrivers  = New-Object System.Collections.Generic.List[string]

# DisplayOn is intentionally limited to two boot-time switches:
#   elishgpu\Parameters\DisplayEnable = 1
#   BasicDisplay\Start = 4 (disable Microsoft BasicDisplay fallback)
# Do not write CCD paths, monitor IDs, mode, DPI, scaling, rotation or refresh settings.

function Install-AtomicGpuUmdFile {
    param(
        [Parameter(Mandatory = $true)][string]$SourcePath,
        [Parameter(Mandatory = $true)][string]$DestinationPath,
        [switch]$RequireImmediate
    )

    $ErrorActionPreference = 'Stop'
    $leaf = [IO.Path]::GetFileName($DestinationPath)
    if (-not (Test-Path -LiteralPath $SourcePath -PathType Leaf)) {
        throw "GPU UMD source is missing: $SourcePath"
    }
    if ((Get-Item -LiteralPath $SourcePath).Length -le 0) {
        throw "GPU UMD source is empty: $SourcePath"
    }
    $sourceHash = (Get-FileHash -LiteralPath $SourcePath -Algorithm SHA256).Hash
    $destinationDirectory = Split-Path -Parent $DestinationPath
    New-Item -ItemType Directory -Path $destinationDirectory -Force | Out-Null

    if (Test-Path -LiteralPath $DestinationPath -PathType Leaf) {
        $currentHash = (Get-FileHash -LiteralPath $DestinationPath -Algorithm SHA256).Hash
        if ($currentHash -eq $sourceHash) {
            Write-Host "  -> [无需替换] $leaf 已是目标版本 (SHA256=$($sourceHash.Substring(0,12)))" -ForegroundColor Green
            return [pscustomobject]@{ RebootRequired = $false; AlreadyCurrent = $true; BackupPath = $null; Hash = $sourceHash }
        }
    }

    if (-not ('ElishAtomicUmdNative' -as [type])) {
        Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class ElishAtomicUmdNative {
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static extern bool MoveFileEx(string existingFileName, string newFileName, uint flags);
}
'@ -ErrorAction Stop
    }

    $token = [Guid]::NewGuid().ToString('N')
    $stagedPath = Join-Path $destinationDirectory ('.' + $leaf + '.stage.' + $token)
    $backupPath = Join-Path $destinationDirectory ('.' + $leaf + '.backup.' + (Get-Date -Format 'yyyyMMdd_HHmmss_fff') + '.' + $token.Substring(0,8))
    $pendingReboot = $false

    try {
        # Stage on the same volume/directory so ReplaceFile/MoveFile is atomic.
        try {
            [IO.File]::Copy($SourcePath, $stagedPath, $false)
        }
        catch {
            throw "Cannot stage $leaf in '$destinationDirectory'. Check installer elevation. $($_.Exception.GetBaseException().Message)"
        }
        $stagedHash = (Get-FileHash -LiteralPath $stagedPath -Algorithm SHA256).Hash
        if ($stagedHash -ne $sourceHash) { throw "Staged UMD hash mismatch: expected $sourceHash, got $stagedHash" }

        if (Test-Path -LiteralPath $DestinationPath -PathType Leaf) {
            try {
                [IO.File]::Replace($stagedPath, $DestinationPath, $backupPath, $true)
                $installedHash = (Get-FileHash -LiteralPath $DestinationPath -Algorithm SHA256).Hash
                if ($installedHash -ne $sourceHash) {
                    throw "Atomic replacement completed but destination hash mismatch: $installedHash"
                }
                $script:RebootRequired = $true
                $script:RebootDrivers.Add($leaf)
                Write-Host "  -> [原子替换成功] 文件已更新；为确保 DWM/驱动宿主重新加载新 UMD，请重启 Windows。旧文件备份：$backupPath" -ForegroundColor Green
                return [pscustomobject]@{ RebootRequired = $true; DeferredReboot = $false; AlreadyCurrent = $false; BackupPath = $backupPath; Hash = $sourceHash }
            }
            catch {
                $replaceError = $_
                $nativeCode = [int]($replaceError.Exception.GetBaseException().HResult -band 0xFFFF)
                if ($nativeCode -notin @(32, 33, 1175, 1176, 1177)) {
                    throw "Atomic replacement failed (Win32=$nativeCode): $($replaceError.Exception.Message)"
                }
                if ($RequireImmediate) {
                    throw "Cannot bind the GPU while $DestinationPath is locked (Win32=$nativeCode). Close applications using the file or reboot, then rerun the installer."
                }
                Write-Warning "$leaf 正被系统/进程占用 (Win32=$nativeCode)，将安排重启时替换。"
                try {
                    [IO.File]::Copy($DestinationPath, $backupPath, $false)
                    $backupHash = (Get-FileHash -LiteralPath $backupPath -Algorithm SHA256).Hash
                    if ($backupHash -ne $currentHash) {
                        Remove-Item -LiteralPath $backupPath -Force -ErrorAction SilentlyContinue
                        Write-Warning '旧版 UMD 备份校验失败；继续安排替换，但未保留可用备份。'
                    }
                }
                catch {
                    Write-Warning "无法复制旧版 UMD 备份：$($_.Exception.Message)"
                }
            }

            # MOVEFILE_REPLACE_EXISTING | MOVEFILE_DELAY_UNTIL_REBOOT.
            # The staged file is adjacent to the destination and remains available until reboot.
            $scheduled = [ElishAtomicUmdNative]::MoveFileEx($stagedPath, $DestinationPath, [uint32]0x5)
            if (-not $scheduled) {
                $code = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
                throw ([ComponentModel.Win32Exception]::new($code, "MoveFileEx failed scheduling UMD replacement"))
            }
            $pendingReboot = $true
            $script:RebootRequired = $true
            $script:RebootDrivers.Add($leaf)
            Write-Warning "已安排重启时原子替换 $leaf。临时文件：$stagedPath"
            return [pscustomobject]@{ RebootRequired = $true; DeferredReboot = $true; AlreadyCurrent = $false; BackupPath = $backupPath; Hash = $sourceHash }
        }
        else {
            [IO.File]::Move($stagedPath, $DestinationPath)
            $installedHash = (Get-FileHash -LiteralPath $DestinationPath -Algorithm SHA256).Hash
            if ($installedHash -ne $sourceHash) { throw "New UMD destination hash mismatch: $installedHash" }
            $script:RebootRequired = $true
            $script:RebootDrivers.Add($leaf)
            Write-Host "  -> [原子安装成功] $leaf 已安装，请重启 Windows 后使用新版本。" -ForegroundColor Green
            return [pscustomobject]@{ RebootRequired = $true; DeferredReboot = $false; AlreadyCurrent = $false; BackupPath = $null; Hash = $sourceHash }
        }
    }
    finally {
        if (-not $pendingReboot -and (Test-Path -LiteralPath $stagedPath -PathType Leaf)) {
            Remove-Item -LiteralPath $stagedPath -Force -ErrorAction SilentlyContinue
        }
    }
}

function Install-ElishGpuUserModeFiles {
    param(
        [Parameter(Mandatory = $true)][string]$PackageRoot,
        [Parameter(Mandatory = $true)][string]$WindowsRoot,
        [Parameter(Mandatory = $true)][string[]]$RelativePaths,
        [switch]$RequireImmediate
    )
    $ErrorActionPreference = 'Stop'
    if (-not [Environment]::Is64BitProcess) {
        throw 'Run the GPU installer in native 64-bit PowerShell to avoid System32 redirection.'
    }
    $deferred = 0
    foreach ($relative in $RelativePaths) {
        $source = Join-Path $PackageRoot $relative
        $target = Join-Path $WindowsRoot $relative
        $result = Install-AtomicGpuUmdFile -SourcePath $source -DestinationPath $target -RequireImmediate:$RequireImmediate
        if ($result.DeferredReboot) {
            if ($RequireImmediate) { throw "GPU file is not ready for immediate binding: $target" }
            $deferred++
        } elseif (-not $result.Hash) {
            throw "GPU file verification failed: $target"
        }
    }
    Write-Host ("  -> [GPU] 已校验 {0} 个用户态文件，等待重启替换 {1} 个。" -f $RelativePaths.Count, $deferred) -ForegroundColor Green
}

if ($OnlyD3D11Umd) {
    $ErrorActionPreference = 'Stop'
    $nativeUmdSource = Join-Path $DrvDir '16_elish-gpu\system32\elish_d3d11umd.dll'
    $nativeUmdDestination = Join-Path $env:SystemRoot 'System32\elish_d3d11umd.dll'
    $installResult = Install-AtomicGpuUmdFile -SourcePath $nativeUmdSource -DestinationPath $nativeUmdDestination
    if ($installResult.RebootRequired -and $installResult.DeferredReboot) {
        Write-Host '本次仅更新 ARM64 D3D11 UMD；目标 DLL 被占用，已安排在下次启动时替换。请重启 Windows 生效。未触碰 KMD、Turnip ICD 或其他 DLL。' -ForegroundColor Yellow
    }
    elseif ($installResult.RebootRequired) {
        Write-Host '本次仅更新 ARM64 D3D11 UMD；文件已原子替换。请重启 Windows，使 DWM/驱动宿主重新加载新 DLL。未触碰 KMD、Turnip ICD 或其他 DLL。' -ForegroundColor Yellow
    }
    else {
        Write-Host '目标 ARM64 D3D11 UMD 已是当前版本；没有文件需要替换，也没有触碰 KMD。' -ForegroundColor Green
    }
    return
}

function Install-InfPackage {
    param(
        [string]$InfPath,
        [switch]$StageOnlyMode,
        [switch]$BindMatchingDevice
    )
    $relName = Split-Path $InfPath -Leaf
    Write-Host "Installing $InfPath"
    if ($StageOnlyMode) {
        # Explicit StageOnly always stages without binding/updating a live device.
        & pnputil.exe /add-driver "$InfPath" | Out-Host
        $code = $LASTEXITCODE
        if ($code -eq 0 -or $code -eq 3010 -or $code -eq 1641) {
            $script:RebootRequired = $true
            $script:RebootDrivers.Add($relName)
        }
    } elseif ($LiveInstall -or $BindMatchingDevice) {
        # First-time ROOT\ELISHGPU installation has no active KMD to stop, so it must
        # bind the staged package to the root-enumerated device immediately. Existing
        # installations stay stage-only unless LiveInstall was explicitly requested.
        & pnputil.exe /add-driver "$InfPath" /install | Out-Host
        $code = $LASTEXITCODE
    } else {
        & pnputil.exe /add-driver "$InfPath" | Out-Host
        $code = $LASTEXITCODE
        if ($code -eq 0 -or $code -eq 3010 -or $code -eq 1641) {
            $script:RebootRequired = $true
            $script:RebootDrivers.Add($relName)
        }
    }
    # Guard against Windows PnP auto-scheduling an unexpected mid-script reboot timer
    & shutdown.exe /a 2>$null | Out-Null

    if ($code -eq 3010 -or $code -eq 1641) {
        $script:RebootRequired = $true
        $script:RebootDrivers.Add($relName)
        Write-Host "  -> [需重启生效] $relName (exit=$code，已推迟至全部安装完成后统一重启)" -ForegroundColor Yellow
    } elseif ($code -eq 0) {
        Write-Host "  -> [OK] $relName" -ForegroundColor Green
    } elseif ($code -eq 259) {
        Write-Host "  -> [无新增更改] $relName" -ForegroundColor DarkGray
    } else {
        Write-Warning "  -> [失败] $relName 安装返回码 $code"
    }
    return $code
}

function Get-ElishGpuPnpDevices {
    $devices = @()
    if (Get-Command Get-PnpDevice -ErrorAction SilentlyContinue) {
        $devices = @(Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object {
            $_.InstanceId -like 'ROOT\ELISHGPU\*'
        })
    }
    if ($devices.Count -gt 1) {
        $devices = @($devices | Sort-Object InstanceId)
        Write-Warning ("Found {0} ROOT\ELISHGPU instances. The installer will bind the INF to matching nodes and register UMD/Vulkan values for each resolvable Display-class instance; inspect duplicates after the first successful install." -f $devices.Count)
    }
    if ($devices.Count -gt 0) { return $devices }

    # Registry fallback for systems where the PnpDevice module does not return the
    # freshly registered software PDO yet. This enumerates only ELISHGPU instance keys,
    # never the protected Display-class Properties subtree.
    $enumRoot = 'HKLM:\SYSTEM\CurrentControlSet\Enum\ROOT\ELISHGPU'
    if (Test-Path -LiteralPath $enumRoot) {
        foreach ($key in @(Get-ChildItem -LiteralPath $enumRoot -ErrorAction SilentlyContinue)) {
            $instanceId = 'ROOT\ELISHGPU\' + $key.PSChildName
            $devices += [pscustomobject]@{ InstanceId = $instanceId; FriendlyName = 'Qualcomm Adreno 650 (elish)'; Status = 'Unknown' }
        }
    }
    return $devices
}

function Ensure-ElishGpuRootDevice {
    $existing = @(Get-ElishGpuPnpDevices)
    if ($existing.Count -gt 0) {
        Write-Host ("  -> [PnP] Found existing GPU node: {0}" -f $existing[0].InstanceId) -ForegroundColor Green
        return $existing[0]
    }

    if (-not ('ElishGpuSetupApi' -as [type])) {
        Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class ElishGpuSetupApi {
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

    $displayClass = [Guid]'{4d36e968-e325-11ce-bfc1-08002be10318}'
    $set = [ElishGpuSetupApi]::SetupDiCreateDeviceInfoList([ref]$displayClass, [IntPtr]::Zero)
    if ($set -eq [IntPtr]::Zero -or $set.ToInt64() -eq -1) {
        $code = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
        throw "SetupDiCreateDeviceInfoList failed for ROOT\\ELISHGPU (Win32=$code)."
    }
    try {
        $data = New-Object ElishGpuSetupApi+SP_DEVINFO_DATA
        $data.cbSize = [Runtime.InteropServices.Marshal]::SizeOf($data)
        if (-not [ElishGpuSetupApi]::SetupDiCreateDeviceInfoW($set, 'ELISHGPU', [ref]$displayClass, 'Qualcomm Adreno 650 (elish)', [IntPtr]::Zero, 1, [ref]$data)) {
            $code = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
            throw "SetupDiCreateDeviceInfoW failed for ROOT\\ELISHGPU (Win32=$code)."
        }
        # SPDRP_HARDWAREID = 1; a MULTI_SZ requires two terminating NULs.
        $hardwareIds = [Text.Encoding]::Unicode.GetBytes("ROOT\ELISHGPU`0`0")
        if (-not [ElishGpuSetupApi]::SetupDiSetDeviceRegistryPropertyW($set, [ref]$data, 1, $hardwareIds, [uint32]$hardwareIds.Length)) {
            $code = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
            throw "SetupDiSetDeviceRegistryPropertyW(SPDRP_HARDWAREID) failed (Win32=$code)."
        }
        # DIF_REGISTERDEVICE = 0x19.
        if (-not [ElishGpuSetupApi]::SetupDiCallClassInstaller(0x19, $set, [ref]$data)) {
            $code = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
            throw "SetupDiCallClassInstaller(DIF_REGISTERDEVICE) failed (Win32=$code)."
        }
    }
    finally {
        [void][ElishGpuSetupApi]::SetupDiDestroyDeviceInfoList($set)
    }

    # Deliberately do not run pnputil /scan-devices here. A scan can start a just-staged
    # display KMD while this installer still has other device packages/registration work
    # to complete. The ROOT devnode is registered now; Plug and Play will match the staged
    # INF during the one final reboot, after every non-GPU driver has completed.
    Write-Host '  -> [PnP] ROOT\ELISHGPU software devnode registered; driver scan/bind deferred until final reboot.' -ForegroundColor Yellow
    $created = @()
    for ($attempt = 0; $attempt -lt 12; $attempt++) {
        $created = @(Get-ElishGpuPnpDevices)
        if ($created.Count -gt 0) { break }
        Start-Sleep -Milliseconds 250
    }
    if ($created.Count -eq 0) {
        throw 'SetupAPI registered the GPU device but ROOT\\ELISHGPU did not appear in the PnP/Enum registry. No PnP scan was issued; inspect SetupAPI.dev.log.'
    }
    Write-Host ("  -> [PnP] Created GPU node: {0}" -f $created[0].InstanceId) -ForegroundColor Green
    return $created[0]
}

function Get-ElishGpuClassRegistryPath([string]$InstanceId) {
    if ([string]::IsNullOrWhiteSpace($InstanceId)) { return $null }
    $enumPath = 'HKLM:\SYSTEM\CurrentControlSet\Enum\' + $InstanceId
    if (-not (Test-Path -LiteralPath $enumPath)) { return $null }
    $device = Get-ItemProperty -LiteralPath $enumPath -ErrorAction SilentlyContinue
    $driverRef = [string]$device.Driver
    if ([string]::IsNullOrWhiteSpace($driverRef) -and (Get-Command Get-PnpDeviceProperty -ErrorAction SilentlyContinue)) {
        $driverProperty = Get-PnpDeviceProperty -InstanceId $InstanceId -KeyName 'DEVPKEY_Device_Driver' -ErrorAction SilentlyContinue
        if ($driverProperty -and $driverProperty.Data) { $driverRef = [string]$driverProperty.Data }
    }
    if ([string]::IsNullOrWhiteSpace($driverRef)) { return $null }
    $prefix = '\Registry\Machine\System\CurrentControlSet\Control\Class\'
    if ($driverRef.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase)) {
        $driverRef = $driverRef.Substring($prefix.Length)
    }
    $driverRef = $driverRef.TrimStart('\')
    $classPath = 'HKLM:\SYSTEM\CurrentControlSet\Control\Class\' + $driverRef
    if (Test-Path -LiteralPath $classPath) { return $classPath }
    return $null
}

function Set-ElishRegistryMultiString([string]$Path, [string]$Name, [string[]]$Values) {
    if (-not (Test-Path -LiteralPath $Path)) { throw "Registry key does not exist: $Path" }
    # UserModeDriverName is positional (D3D9 through D3D12). Keep repeated DLL names.
    $expected = @($Values | ForEach-Object { [string]$_ } | Where-Object { -not [string]::IsNullOrWhiteSpace($_) })
    if ($expected.Count -eq 0) { throw "Refusing to write an empty MultiSZ value: $Path\$Name" }
    # Replace the value in place so an active adapter never sees a missing mapping.
    New-ItemProperty -LiteralPath $Path -Name $Name -Value ([string[]]$expected) -PropertyType MultiString -Force -ErrorAction Stop | Out-Null
    $actualProperty = Get-ItemProperty -LiteralPath $Path -Name $Name -ErrorAction Stop
    $actual = @($actualProperty.$Name | ForEach-Object { [string]$_ })
    if (($actual -join "`n") -cne ($expected -join "`n")) {
        throw "Registry MultiSZ verification failed: $Path\$Name expected=[$($expected -join ';')] actual=[$($actual -join ';')]"
    }
}

Write-Host "=== 0. Ensuring BCD boot settings (via ESP /store) & importing ElishTestDriverCert.cer ===" -ForegroundColor Cyan
$espMountedHere = $false
if (-not (Test-Path "S:\EFI\Microsoft\Boot\BCD")) {
    & mountvol.exe S: /S 2>$null | Out-Null
    if (Test-Path "S:\EFI\Microsoft\Boot\BCD") { $espMountedHere = $true }
}
if (Test-Path "S:\EFI\Microsoft\Boot\BCD") {
    $bcdStore = "S:\EFI\Microsoft\Boot\BCD"
    & bcdedit.exe /store $bcdStore /set "{bootmgr}" displayorder "{default}" 2>$null | Out-Null
    & bcdedit.exe /store $bcdStore /set "{bootmgr}" displaybootmenu no 2>$null | Out-Null
    & bcdedit.exe /store $bcdStore /timeout 0 2>$null | Out-Null
    & bcdedit.exe /store $bcdStore /set "{default}" testsigning on 2>$null | Out-Null
    & bcdedit.exe /store $bcdStore /set "{default}" nointegritychecks on 2>$null | Out-Null
    & bcdedit.exe /store $bcdStore /set "{default}" bootstatuspolicy ignoreallfailures 2>$null | Out-Null
    & bcdedit.exe /store $bcdStore /set "{default}" recoveryenabled no 2>$null | Out-Null
    if ($espMountedHere) { & mountvol.exe S: /D 2>$null | Out-Null }
}
$cerPath = Join-Path $DrvDir "ElishTestDriverCert.cer"
if (Test-Path $cerPath) {
    $cerObj = New-Object System.Security.Cryptography.X509Certificates.X509Certificate2($cerPath)
    $now = Get-Date
    if ($now -lt $cerObj.NotBefore) {
        $targetDate = $cerObj.NotBefore.ToLocalTime().AddDays(1)
        Set-Date -Date $targetDate | Out-Null
        Write-Host "Tablet RTC ($($now.ToString('yyyy-MM-dd'))) < Cert NotBefore ($($cerObj.NotBefore.ToString('yyyy-MM-dd'))), synced clock -> $($targetDate.ToString('yyyy-MM-dd'))" -ForegroundColor Yellow
    }
    certutil -addstore -f Root $cerPath | Out-Null
    certutil -addstore -f TrustedPublisher $cerPath | Out-Null
    Write-Host "Imported certificate -> LocalMachine\Root & TrustedPublisher ($($cerObj.Thumbprint))" -ForegroundColor Green
}

Write-Host "=== 1. Copying firmware tree to C:\Windows\System32\drivers ===" -ForegroundColor Cyan
if (Test-Path $FwDir) {
    Get-ChildItem $FwDir -Directory | Where-Object { $_.Name -ne 'elish-gpu' } | ForEach-Object {
        $dstSub = Join-Path "C:\Windows\System32\drivers" $_.Name
        New-Item -ItemType Directory -Path $dstSub -Force | Out-Null
        Copy-Item (Join-Path $_.FullName "*") $dstSub -Recurse -Force
        Write-Host "Copied directory -> $dstSub"
    }
    Get-ChildItem $FwDir -File | Where-Object { $_.Name -ne "README.md" } | ForEach-Object {
        Copy-Item $_.FullName "C:\Windows\System32\drivers\" -Force
        Write-Host "Copied file -> $($_.Name)"
    }
}

# Adreno 650 firmware is independent of the KMD INF/DriverStore package.
# Install it from the canonical Platform Extensions firmware tree and verify exact bytes.
New-Item -ItemType Directory -Path $GpuFirmwareTarget -Force | Out-Null
foreach ($firmwareName in $GpuFirmwareNames) {
    $sourceFirmware = Join-Path $GpuFirmwareSource $firmwareName
    $targetFirmware = Join-Path $GpuFirmwareTarget $firmwareName
    $sourceHash = (Get-FileHash -LiteralPath $sourceFirmware -Algorithm SHA256).Hash
    $copyRequired = $true
    if (Test-Path -LiteralPath $targetFirmware -PathType Leaf) {
        $targetHash = (Get-FileHash -LiteralPath $targetFirmware -Algorithm SHA256).Hash
        $copyRequired = ($sourceHash -ne $targetHash)
    }
    if ($copyRequired) { Copy-Item -LiteralPath $sourceFirmware -Destination $targetFirmware -Force }
    $installedHash = (Get-FileHash -LiteralPath $targetFirmware -Algorithm SHA256).Hash
    if ($installedHash -ne $sourceHash) { throw "GPU firmware copy verification failed: $targetFirmware" }
    Write-Host ("[GPU FW] {0} -> {1} SHA256={2}" -f $firmwareName, $targetFirmware, $installedHash) -ForegroundColor DarkGray
}

Write-Host "=== 2. Installing Kona platform drivers (01..16 in priority order) ===" -ForegroundColor Cyan
if (-not $SkipKona -and (Test-Path $KonaDir)) {
    Get-ChildItem $KonaDir -Directory | Sort-Object Name | ForEach-Object {
        Get-ChildItem $_.FullName -Filter "*.inf" -Recurse | Sort-Object FullName | ForEach-Object {
            Install-InfPackage -InfPath $_.FullName -StageOnlyMode:$StageOnly
        }
    }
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

Write-Host "=== 3. Installing Xiaomi Pad 5 Pro driver INFs (GPS, Torch and elish-gpu are handled separately) ===" -ForegroundColor Cyan
if (Test-Path $DrvDir) {
    foreach ($driverPackage in (Get-ChildItem $DrvDir -Directory | Sort-Object Name)) {
        if ($driverPackage.Name -match 'elish-gps$|elish-torch$|elish-gpu$') { continue }
        if ($driverPackage.Name -eq '09_elish-sensors') {
            $sensorSource = Join-Path $FwDir 'elish-sensors'
            $sensorTarget = Join-Path $env:SystemRoot 'System32\drivers\elish-sensors'
            $sourceReady = Test-ElishSlpiFirmwareSet $sensorSource
            $targetReady = Test-ElishSlpiFirmwareSet $sensorTarget
            if (-not $sourceReady -and -not $targetReady) {
                Write-Warning 'Skipping 09_elish-sensors: slpi.mdt is missing/invalid or one or more slpi.bXX segments referenced by its ELF program headers are absent. Supply the complete official Elish SLPI firmware set before installing sensor support/automatic rotation.'
                continue
            }
            # FastRPC synthesizes a default Elish sns_reg_config in memory when the
            # vendor file is absent. Prepare persistence directories for runtime writes;
            # do not make sns_reg.conf a firmware/install gate.
            $sensorPersistDirs = @(
                (Join-Path $sensorTarget 'persist_sensors'),
                (Join-Path $sensorTarget 'persist_sensors\registry'),
                (Join-Path $sensorTarget 'persist_sensors\registry\config'),
                (Join-Path $sensorTarget 'persist_sensors\registry\registry')
            )
            foreach ($persistDir in $sensorPersistDirs) {
                New-Item -ItemType Directory -Path $persistDir -Force | Out-Null
            }
            Write-Host 'SLPI firmware is complete; FastRPC default sns_reg_config is available and sensor persistence directories are prepared.' -ForegroundColor DarkGray
        }
        foreach ($inf in (Get-ChildItem $driverPackage.FullName -Filter '*.inf' -Recurse | Sort-Object FullName)) {
            Install-InfPackage -InfPath $inf.FullName -StageOnlyMode:$StageOnly
        }
    }
}

Write-Host "=== 4. Creating ROOT\ELISH_GPS node (if missing) & installing 10_elish-gps ===" -ForegroundColor Cyan
$gpsDev = Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.HardwareID -like "*ELISH_GPS*" }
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
    Install-InfPackage -InfPath $gpsInf -StageOnlyMode:$StageOnly
}

Write-Host "=== 5. Registering 11_elish-otg service (Auto OTG) ===" -ForegroundColor Cyan
$otgSys = Get-ChildItem $DrvDir -Filter "elish-otg.sys" -Recurse | Select-Object -First 1 -ExpandProperty FullName
if ($otgSys) {
    sc.exe stop elish-otg 2>$null | Out-Null
    Start-Sleep -Milliseconds 500
    Copy-Item $otgSys "C:\Windows\System32\drivers\elish-otg.sys" -Force
    sc.exe create elish-otg type= kernel start= auto binPath= "\SystemRoot\System32\drivers\elish-otg.sys" 2>$null | Out-Null
    sc.exe config elish-otg start= auto 2>$null | Out-Null
    sc.exe start elish-otg 2>$null | Out-Null
}

Write-Host "=== 5a. Registering 15_elish-rtc service (PM8150 Time Sync) ===" -ForegroundColor Cyan
$rtcSys = Get-ChildItem $DrvDir -Filter "elish-rtc.sys" -Recurse | Select-Object -First 1 -ExpandProperty FullName
if ($rtcSys) {
    sc.exe stop elish-rtc 2>$null | Out-Null
    Start-Sleep -Milliseconds 500
    Copy-Item $rtcSys "C:\Windows\System32\drivers\elish-rtc.sys" -Force
    sc.exe create elish-rtc type= kernel start= system binPath= "\SystemRoot\System32\drivers\elish-rtc.sys" 2>$null | Out-Null
    sc.exe config elish-rtc start= system 2>$null | Out-Null
    sc.exe start elish-rtc 2>$null | Out-Null
}

Write-Host "=== 5b. Creating ROOT\ELISH_TORCH node (if missing) & installing 12_elish-torch ===" -ForegroundColor Cyan
$torchDev = Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.HardwareID -like "*ELISH_TORCH*" }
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
    Install-InfPackage -InfPath $torchInf -StageOnlyMode:$StageOnly
}


Write-Host "=== 6. FINAL GPU PHASE: stage 16_elish-gpu after all other driver packages/services ===" -ForegroundColor Cyan
Write-Host '  -> All Kona, platform, GPS, OTG, RTC and Torch installation/registration phases have finished.' -ForegroundColor DarkGray
$gpuDir = Join-Path $DrvDir "16_elish-gpu"
if ((Test-Path $gpuDir) -and (Test-Path (Join-Path $gpuDir "elishgpu.inf"))) {
    $system32Src = Join-Path $gpuDir 'system32'
    $syswow64Src = Join-Path $gpuDir 'syswow64'
    # Use one ordered list for validation and deployment. Install dependencies
    # before the entry points that DWM and applications can load.
    $gpuUserModeFiles = @(
        'system32\vulkan_freedreno.dll', 'system32\vulkan_freedreno_x64.dll',
        'syswow64\vulkan_freedreno_x86.dll',
        'system32\freedreno_icd.aarch64.json', 'system32\freedreno_icd.x64.json',
        'syswow64\freedreno_icd.x86.json',
        'system32\elish_a650_ogl_zink.dll', 'syswow64\elish_a650_ogl_zink_x86.dll',
        'system32\elish_a650_ogl.dll', 'syswow64\elish_a650_ogl_x86.dll',
        'system32\elish_d3d11umd.dll', 'system32\elish_d3d11umd_x64.dll',
        'syswow64\elish_d3d11umd_x86.dll',
        'system32\elish_d3d12umd_a64.dll', 'system32\elish_d3d12umd_x64.dll',
        'system32\elish_d3d12umd.dll'
    )
    # Validate the complete signed KMD + UMD/ICD payload before any
    # PnP node is created or a package is staged. GPU firmware is installed separately from Platform Extensions.
    $gpuInf = Join-Path $gpuDir "elishgpu.inf"
    $gpuSys = Join-Path $gpuDir "elishgpu.sys"
    $partialGpuMarker = Join-Path $gpuDir "GPU_PACKAGE_INCOMPLETE.txt"
    if (Test-Path -LiteralPath $partialGpuMarker -PathType Leaf) {
        $partialDetails = Get-Content -LiteralPath $partialGpuMarker -ErrorAction SilentlyContinue
        throw "elish-gpu package is an intentionally partial component build and is not installable yet. Build the missing DXVK, Turnip or D3D12 component(s) first. Details: $($partialDetails -join '; ')"
    }
    $requiredGpuFiles = @($gpuInf, $gpuSys, (Join-Path $gpuDir 'elishgpu.cat'))
    $requiredGpuFiles += @($gpuUserModeFiles | ForEach-Object { Join-Path $gpuDir $_ })
    $missingGpuFiles = @($requiredGpuFiles | Where-Object { -not (Test-Path -LiteralPath $_ -PathType Leaf) -or (Get-Item -LiteralPath $_).Length -le 0 })
    if ($missingGpuFiles.Count -gt 0) {
        throw "elish-gpu package incomplete. Run Install\build-all.ps1 -Only elish-gpu -BuildMesa. Missing: $($missingGpuFiles -join ', ')"
    }
    # Validate that each ICD manifest points to the matching sibling DLL. The paths are
    # intentionally relative to the manifest directory, as defined by the Vulkan loader.
    $icdChecks = @(
        @{ Json = (Join-Path $system32Src 'freedreno_icd.aarch64.json'); Arch = '64'; Library = 'vulkan_freedreno.dll'; Dir = $system32Src },
        @{ Json = (Join-Path $system32Src 'freedreno_icd.x64.json'); Arch = '64'; Library = 'vulkan_freedreno_x64.dll'; Dir = $system32Src },
        @{ Json = (Join-Path $syswow64Src 'freedreno_icd.x86.json'); Arch = '32'; Library = 'vulkan_freedreno_x86.dll'; Dir = $syswow64Src }
    )
    foreach ($check in $icdChecks) {
        try { $manifest = Get-Content -LiteralPath $check.Json -Raw | ConvertFrom-Json -ErrorAction Stop }
        catch { throw "Invalid Vulkan ICD JSON: $($check.Json) : $($_.Exception.Message)" }
        $expectedPath = ".\$($check.Library)"
        if ($manifest.ICD.library_path -ne $expectedPath -or $manifest.ICD.library_arch -ne $check.Arch) {
            throw "Vulkan ICD manifest architecture mismatch: $($check.Json) must map to $expectedPath (arch $($check.Arch)); got '$($manifest.ICD.library_path)' (arch '$($manifest.ICD.library_arch)'). Rebuild the Turnip component."
        }
        if (-not (Test-Path -LiteralPath (Join-Path $check.Dir $check.Library) -PathType Leaf)) {
            throw "Vulkan ICD library missing beside its manifest: $(Join-Path $check.Dir $check.Library)"
        }
    }

    # Even registering the root device can start a previously staged driver.
    # Never let DWM see a new adapter with missing UMD/ICD dependencies.
    $gpuUserModeParams = @{
        PackageRoot = $gpuDir
        WindowsRoot = $env:SystemRoot
        RelativePaths = $gpuUserModeFiles
    }
    $gpuFilesPrepared = $false
    if (-not $StageOnly -and -not $gpuWasPreviouslyInstalled) {
        # Pre-create the service Parameters key before any PnP activity. The first-start
        # default is display-off; this prevents a newly enumerated KMD from taking display
        # ownership while the installation transaction is still running.
        $firstGpuParams = 'HKLM:\SYSTEM\CurrentControlSet\Services\elishgpu\Parameters'
        if (-not (Test-Path -LiteralPath $firstGpuParams)) { New-Item -Path $firstGpuParams -Force | Out-Null }
        New-ItemProperty -LiteralPath $firstGpuParams -Name 'DisplayEnable' -Value 0 -PropertyType DWord -Force -ErrorAction Stop | Out-Null
        Write-Host '  -> [GPU 首次启动保护] 已在创建/枚举 GPU 节点前预置 DisplayEnable=0。' -ForegroundColor Yellow
    }
    if (-not $gpuServiceExistedBeforeInstall -or $gpuIdentityMigration -or @(Get-ElishGpuPnpDevices).Count -eq 0) {
        Write-Host '  -> [GPU] 创建设备前安装并校验 D3D11、D3D12、Turnip 和 OpenGL 文件。' -ForegroundColor Cyan
        Install-ElishGpuUserModeFiles @gpuUserModeParams -RequireImmediate
        $gpuFilesPrepared = $true
    }
    $gpuNode = Ensure-ElishGpuRootDevice
    $gpuPnp = $gpuNode

    # f675: the Venus video decoder driver is a root-enumerated software device as well.
    # pnputil only stages the package - a ROOT\ device has to be created explicitly with
    # SetupAPI, otherwise the driver is never loaded and \\.\QcomIris never appears.
    $venusDev = Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.HardwareID -contains "ROOT\ELISHVENUS" }
    if (-not $venusDev) {
        Add-Type -TypeDefinition 'using System;using System.Runtime.InteropServices;public class ElishVenusDev{[StructLayout(LayoutKind.Sequential)]public struct D{public uint s;public Guid g;public uint i;public IntPtr r;}[DllImport("setupapi.dll",SetLastError=true)]public static extern IntPtr SetupDiCreateDeviceInfoList(ref Guid g,IntPtr h);[DllImport("setupapi.dll",CharSet=CharSet.Unicode,SetLastError=true)]public static extern bool SetupDiCreateDeviceInfoW(IntPtr l,string n,ref Guid g,string d,IntPtr h,uint f,ref D o);[DllImport("setupapi.dll",CharSet=CharSet.Unicode,SetLastError=true)]public static extern bool SetupDiSetDeviceRegistryPropertyW(IntPtr l,ref D o,uint p,byte[] b,uint sz);[DllImport("setupapi.dll",SetLastError=true)]public static extern bool SetupDiCallClassInstaller(uint f,IntPtr l,ref D o);[DllImport("setupapi.dll")]public static extern bool SetupDiDestroyDeviceInfoList(IntPtr l);}' -ErrorAction SilentlyContinue
        $dv = [Guid]"{4d36e97d-e325-11ce-bfc1-08002be10318}"
        $vh = [ElishVenusDev]::SetupDiCreateDeviceInfoList([ref]$dv, [IntPtr]::Zero)
        $vd = New-Object ElishVenusDev+D; $vd.s = [Runtime.InteropServices.Marshal]::SizeOf($vd)
        [void][ElishVenusDev]::SetupDiCreateDeviceInfoW($vh, "ELISHVENUS", [ref]$dv, "Xiaomi Pad 5 Pro Venus Video Decoder", [IntPtr]::Zero, 1, [ref]$vd)
        $vb = [Text.Encoding]::Unicode.GetBytes("ROOT\ELISHVENUS`0`0")
        [void][ElishVenusDev]::SetupDiSetDeviceRegistryPropertyW($vh, [ref]$vd, 1, $vb, $vb.Length)
        [void][ElishVenusDev]::SetupDiCallClassInstaller(0x19, $vh, [ref]$vd)
        [void][ElishVenusDev]::SetupDiDestroyDeviceInfoList($vh)
        Write-Host "  -> [OK] created ROOT\ELISHVENUS" -ForegroundColor Green
    }

    # 1) 打印待安装的驱动版本与哈希
    $newInfVer = "(未知)"
    if (Test-Path $gpuInf) {
        $infRaw = Get-Content $gpuInf -Raw -ErrorAction SilentlyContinue
        if ($infRaw -match '(?im)^\s*DriverVer\s*=\s*([^\r\n]+)') { $newInfVer = $Matches[1].Trim() }
    }
    $newHash = ""
    $newSysTime = ""
    $newFileVer = ""
    if (Test-Path $gpuSys) {
        $newHash = (Get-FileHash $gpuSys -Algorithm SHA256).Hash
        $fi = Get-Item $gpuSys
        $newSysTime = $fi.LastWriteTime.ToString("yyyy-MM-dd HH:mm:ss")
        $newFileVer = $fi.VersionInfo.FileVersion
    }
    Write-Host ("  [待安装版本] DriverVer={0} | FileVer={1} | Time={2} | SHA256={3}" -f $newInfVer, $newFileVer, $newSysTime, ($newHash.Substring(0, [Math]::Min(12, $newHash.Length)))) -ForegroundColor Cyan

    # 2) 查询当前系统中正在运行的 elishgpu 版本与路径
    $activeInf = $null
    $activeVer = "(未安装)"
    $gpuPnpCandidates = @(Get-ElishGpuPnpDevices)
    $gpuPnp = if ($gpuPnpCandidates.Count -gt 0) { $gpuPnpCandidates[0] } else { $null }
    if (Get-Command Get-PnpDeviceProperty -ErrorAction SilentlyContinue) {
        foreach ($candidate in $gpuPnpCandidates) {
            $pInf = Get-PnpDeviceProperty -InstanceId $candidate.InstanceId -KeyName 'DEVPKEY_Device_DriverInfPath' -ErrorAction SilentlyContinue
            if ($pInf -and $pInf.Data) {
                $gpuPnp = $candidate
                $activeInf = $pInf.Data.ToString().Trim()
                $pVer = Get-PnpDeviceProperty -InstanceId $candidate.InstanceId -KeyName 'DEVPKEY_Device_DriverVersion' -ErrorAction SilentlyContinue
                if ($pVer -and $pVer.Data) { $activeVer = $pVer.Data.ToString().Trim() }
                break
            }
        }
    }
    # DriverInfPath may be the published oemNN.inf name rather than the original INF name.
    # Resolve either form against pnputil's DriverStore enumeration before identity decisions.
    $activeOrigInf = $null
    if ($activeInf) {
        $activePkgMatch = @($allOems | Where-Object { $_.Pub -ieq $activeInf -or $_.Orig -ieq $activeInf } | Select-Object -First 1)
        if ($activePkgMatch.Count -gt 0) { $activeOrigInf = [string]$activePkgMatch[0].Orig }
        elseif ($activeInf -match '^(elishgpu|elishrgpu)\.inf$') { $activeOrigInf = $activeInf }
    }
    if (-not $activeOrigInf) {
        $oldHasImage = -not [string]::IsNullOrWhiteSpace([string]$legacyGpuServiceImagePathBeforeInstall)
        $newHasImage = -not [string]::IsNullOrWhiteSpace([string]$gpuServiceImagePathBeforeInstall)
        if ($oldHasImage -and -not $newHasImage) { $activeOrigInf = 'elishrgpu.inf' }
        elseif ($newHasImage -and -not $oldHasImage) { $activeOrigInf = 'elishgpu.inf' }
    }
    # Identity migration must hash the service that is actually selected by PnP.
    # A newly-created elishgpu service key can exist while the old elishrgpu INF is
    # still the active devnode until reboot.
    $gpuIdentityMigration = [bool]$legacyGpuServiceKeyExistedBeforeInstall -or ($activeOrigInf -ieq 'elishrgpu.inf')
    $activeSysPath = $null
    $activeHash = ""
    $activeServicePath = if ($activeOrigInf -ieq 'elishrgpu.inf') { $legacyGpuServiceRegistryPath } else { $gpuServiceRegistryPath }
    $svcImg = (Get-ItemProperty -Path $activeServicePath -Name "ImagePath" -ErrorAction SilentlyContinue).ImagePath
    if ($svcImg) {
        $resolved = $svcImg -replace '^\\SystemRoot\\', 'C:\Windows\'
        if (Test-Path $resolved) {
            $activeSysPath = $resolved
            $activeHash = (Get-FileHash $activeSysPath -Algorithm SHA256).Hash
        }
    }
    Write-Host ("  [当前运行中] InfName={0} | DriverVersion={1} | ImagePath={2} | SHA256={3}" -f $(if ($activeInf) { $activeInf } else { "(无)" }), $activeVer, $(if ($activeSysPath) { $activeSysPath } else { "(无)" }), $(if ($activeHash) { $activeHash.Substring(0, [Math]::Min(12, $activeHash.Length)) } else { "(无)" })) -ForegroundColor Cyan

    # 3) 枚举系统中已安装的所有 elishgpu.inf 版本，先删除所有非当前使用中的旧版本
    $enumOut = & pnputil.exe /enum-drivers 2>$null
    $curPub = $null
    $curOrig = $null
    $curVer = $null
    $allOems = New-Object System.Collections.Generic.List[object]
    foreach ($line in $enumOut) {
        if ($line -match ':\s*(oem\d+\.inf)\s*$') {
            $curPub = $Matches[1]
            $curOrig = $null
            $curVer = $null
        } elseif ($curPub -and $line -match ':\s*(elishgpu|elishrgpu)\.inf\s*$') {
            $curOrig = $Matches[0].Split(':')[-1].Trim()
        } elseif ($curPub -and $curOrig -and $line -match '(\d+/\d+/\d+\s+[0-9.]+)\s*$') {
            $curVer = $Matches[1]
        } elseif ($line -match '^\s*$') {
            if ($curPub -and $curOrig) {
                $allOems.Add([PSCustomObject]@{ Pub = $curPub; Orig = $curOrig; Ver = $curVer })
            }
            $curPub = $null; $curOrig = $null; $curVer = $null
        }
    }
    if ($curPub -and $curOrig) {
        $allOems.Add([PSCustomObject]@{ Pub = $curPub; Orig = $curOrig; Ver = $curVer })
    }

    Write-Host ("  [DriverStore] 检测到 {0} 个 elishgpu/elishrgpu.inf 包" -f $allOems.Count) -ForegroundColor Cyan
    $activeDriverStoreIdentityKnown = -not [string]::IsNullOrWhiteSpace([string]$activeOrigInf)
    foreach ($entry in $allOems) {
        if (-not $activeDriverStoreIdentityKnown) {
            Write-Host ("    - {0} | 版本={1} [活动身份未知，保留]" -f $entry.Pub, $(if ($entry.Ver) { $entry.Ver } else { "未知" })) -ForegroundColor Yellow
            continue
        }
        $isActive = ($entry.Orig -ieq $activeOrigInf) -or ($entry.Pub -ieq $activeInf)
        $tag = if ($isActive) { "当前活动" } else { "待清理" }
        Write-Host ("    - {0} | 版本={1} [{2}]" -f $entry.Pub, $(if ($entry.Ver) { $entry.Ver } else { "未知" }), $tag) -ForegroundColor DarkGray
        if (-not $isActive) {
            $delOut = & pnputil.exe /delete-driver $entry.Pub /force 2>&1
            if ($LASTEXITCODE -eq 0) {
                Write-Host ("      -> [已清理] {0}" -f $entry.Pub) -ForegroundColor Green
            } else {
                Write-Host ("      -> [清理失败 exit={0}] {1}: {2}" -f $LASTEXITCODE, $entry.Pub, ($delOut -join " ")) -ForegroundColor Yellow
            }
        }
    }
    if (-not $activeDriverStoreIdentityKnown -and $allOems.Count -gt 0) {
        Write-Warning 'PnP active DriverInfPath could not be resolved; all Elish DriverStore packages are retained to avoid deleting the active KMD.'
    }

    # 4) GPU is ALWAYS staged, never live-bound from this all-drivers installer.
    #    Even with -LiveInstall, binding/starting a display KMD during this script can
    #    reset the tablet before later drivers (GPS/Torch/services/registry) finish.
    #    The ROOT\ELISHGPU devnode and signed INF are prepared now; PnP binds the staged
    #    package at the single final reboot. -LiveInstall remains enabled for non-GPU INFs.
    $gpuInstallExit = 2
    $gpuLegacyMigrationPending = [bool]$gpuIdentityMigration -and ($activeOrigInf -ine 'elishgpu.inf')
    $gpuStageOnly = $true
    if ($LiveInstall -and -not $StageOnly) {
        Write-Warning '-LiveInstall applies to the other platform/device packages. elish-gpu is intentionally staged without /install so its KMD cannot start/reboot the tablet before the installer completes.'
    }
    if (Test-Path $gpuInf) {
        if (-not $gpuFilesPrepared) {
            Install-ElishGpuUserModeFiles @gpuUserModeParams -RequireImmediate
            $gpuFilesPrepared = $true
        }
        Write-Host '  -> [GPU 延迟绑定] pnputil /add-driver only：先导入 DriverStore，不执行 /install 或 /scan-devices；最终重启时由 PnP 绑定并启动 KMD。' -ForegroundColor Cyan
        $gpuInstallExit = Install-InfPackage -InfPath $gpuInf -StageOnlyMode:$gpuStageOnly
    }

    if ($gpuInstallExit -in @(0, 259, 3010, 1641)) {
        # No /scan-devices or /install here. The package is staged and the software devnode
        # is registered, but PnP binding is deliberately left to the final reboot.
        if ($gpuIdentityMigration -and (Test-Path -LiteralPath $legacyGpuParamsRegistryPath)) {
            Copy-LegacyElishGpuParameters
        }
        # Read the current DriverInfPath without forcing a scan. On first install this is
        # normally empty until boot-time PnP binds the staged INF; never infer a successful
        # bind from DriverStore staging alone.
        $activeInfAfterInstall = $null
        foreach ($candidate in @(Get-ElishGpuPnpDevices)) {
            $pInfAfter = Get-PnpDeviceProperty -InstanceId $candidate.InstanceId -KeyName 'DEVPKEY_Device_DriverInfPath' -ErrorAction SilentlyContinue
            if ($pInfAfter -and $pInfAfter.Data) { $activeInfAfterInstall = [string]$pInfAfter.Data; break }
        }
        if ($activeInfAfterInstall) {
            $activeInf = $activeInfAfterInstall.Trim()
            # PnPUtil enumeration above happened before this install. Re-enumerate now so
            # a newly published oemNN.inf can be resolved to its Original Name.
            $enumAfterInstall = & pnputil.exe /enum-drivers 2>$null
            $refreshedOems = New-Object System.Collections.Generic.List[object]
            $pubNow = $null; $origNow = $null; $verNow = $null
            foreach ($enumLine in $enumAfterInstall) {
                if ($enumLine -match ':\s*(oem\d+\.inf)\s*$') {
                    $pubNow = $Matches[1]; $origNow = $null; $verNow = $null
                } elseif ($pubNow -and $enumLine -match ':\s*(elishgpu|elishrgpu)\.inf\s*$') {
                    $origNow = $Matches[0].Split(':')[-1].Trim()
                } elseif ($pubNow -and $origNow -and $enumLine -match '(\d+/\d+/\d+\s+[0-9.]+)\s*$') {
                    $verNow = $Matches[1]
                } elseif ($enumLine -match '^\s*$') {
                    if ($pubNow -and $origNow) { $refreshedOems.Add([PSCustomObject]@{ Pub=$pubNow; Orig=$origNow; Ver=$verNow }) }
                    $pubNow = $null; $origNow = $null; $verNow = $null
                }
            }
            if ($pubNow -and $origNow) { $refreshedOems.Add([PSCustomObject]@{ Pub=$pubNow; Orig=$origNow; Ver=$verNow }) }
            if ($refreshedOems.Count -gt 0) { $allOems = $refreshedOems }
            $activePkgAfterInstall = @($allOems | Where-Object { $_.Pub -ieq $activeInf -or $_.Orig -ieq $activeInf } | Select-Object -First 1)
            if ($activePkgAfterInstall.Count -gt 0) { $activeOrigInf = [string]$activePkgAfterInstall[0].Orig }
            elseif ($activeInf -match '^(elishgpu|elishrgpu)\.inf$') { $activeOrigInf = $activeInf }
            else { $activeOrigInf = $null }
            Write-Host ("  -> [PnP当前绑定] DriverInfPath={0} OriginalInf={1}" -f $activeInf, $(if ($activeOrigInf) { $activeOrigInf } else { '(未知)' })) -ForegroundColor Cyan
        }
        # Keep the normal upgrade path staged, with deferred replacement for in-use files.
        if (-not $gpuFilesPrepared) {
            Install-ElishGpuUserModeFiles @gpuUserModeParams
        }

        # Resolve the exact Display-class key through ROOT\ELISHGPU's Enum\...\Driver
        # reference when a previous binding exists. On first install this is expected to be
        # unavailable until the final reboot performs PnP binding. Do not enumerate Control\Class:
        # Windows has a protected Properties
        # subkey there, which makes Get-ChildItem fail with AccessDenied on some builds.
        $gpuPnpForRegistry = @(Get-ElishGpuPnpDevices)
        $registeredAdapterKeys = 0
        foreach ($gpuPnpEntry in $gpuPnpForRegistry) {
            $adapterRegPath = Get-ElishGpuClassRegistryPath ([string]$gpuPnpEntry.InstanceId)
            if (-not $adapterRegPath) { continue }
            try {
                $nativeUmd = @('<>', 'elish_d3d11umd.dll', 'elish_d3d11umd.dll', 'elish_d3d12umd.dll')
                $x64Umd = @('<>', 'elish_d3d11umd_x64.dll', 'elish_d3d11umd_x64.dll')
                $x86Umd = @('<>', 'elish_d3d11umd_x86.dll', 'elish_d3d11umd_x86.dll')
                $nativeVk = @(
                    (Join-Path $env:SystemRoot 'System32\freedreno_icd.aarch64.json'),
                    (Join-Path $env:SystemRoot 'System32\freedreno_icd.x64.json')
                )
                $x86Vk = @((Join-Path $env:SystemRoot 'SysWOW64\freedreno_icd.x86.json'))
                foreach ($manifestPath in @($nativeVk) + @($x86Vk)) {
                    if (-not (Test-Path -LiteralPath $manifestPath -PathType Leaf)) { throw "Vulkan ICD manifest is missing: $manifestPath" }
                }
                foreach ($umdPath in @(
                    (Join-Path $env:SystemRoot 'System32\elish_d3d11umd.dll'),
                    (Join-Path $env:SystemRoot 'System32\elish_d3d11umd_x64.dll'),
                    (Join-Path $env:SystemRoot 'SysWOW64\elish_d3d11umd_x86.dll')
                )) {
                    if (-not (Test-Path -LiteralPath $umdPath -PathType Leaf)) { throw "D3D11 UMD is missing: $umdPath" }
                }
                Set-ElishRegistryMultiString $adapterRegPath 'UserModeDriverName' $nativeUmd
                Set-ElishRegistryMultiString $adapterRegPath 'UserModeDriverNameX64' $x64Umd
                Set-ElishRegistryMultiString $adapterRegPath 'UserModeDriverNameWow' $x86Umd
                Set-ElishRegistryMultiString $adapterRegPath 'InstalledDisplayDrivers' @('elish_d3d11umd', 'elish_d3d12umd')
                New-ItemProperty -LiteralPath $adapterRegPath -Name 'UserModeDriverNameD3D12' -Value 'elish_d3d12umd.dll' -PropertyType String -Force -ErrorAction Stop | Out-Null
                $d3d12Readback = Get-ItemProperty -LiteralPath $adapterRegPath -Name 'UserModeDriverNameD3D12' -ErrorAction Stop
                if ($d3d12Readback.UserModeDriverNameD3D12 -ne 'elish_d3d12umd.dll') { throw 'D3D12 UMD registry verification failed.' }
                Set-ElishRegistryMultiString $adapterRegPath 'VulkanDriverName' $nativeVk
                Set-ElishRegistryMultiString $adapterRegPath 'VulkanDriverNameWow' $x86Vk
                # Elish Zink/Turnip OpenGL 4.6 WGL ICD (ARM64 + x86 WOW64). dxgkrnl caches
                # OpenGL adapter info at adapter start, so changes take effect after reboot.
                $oglDll64 = Join-Path $env:SystemRoot 'System32\elish_a650_ogl.dll'
                $oglDll32 = Join-Path $env:SystemRoot 'SysWOW64\elish_a650_ogl_x86.dll'
                foreach ($regTarget in @($adapterRegPath)) {
                    if (Test-Path -LiteralPath $oglDll64 -PathType Leaf) {
                        New-ItemProperty -LiteralPath $regTarget -Name 'OpenGLDriverName' -Value 'elish_a650_ogl.dll' -PropertyType String -Force -ErrorAction Stop | Out-Null
                        New-ItemProperty -LiteralPath $regTarget -Name 'OpenGLFlags' -Value 3 -PropertyType DWord -Force -ErrorAction Stop | Out-Null
                        New-ItemProperty -LiteralPath $regTarget -Name 'OpenGLVersion' -Value 0x00001000 -PropertyType DWord -Force -ErrorAction Stop | Out-Null
                    } else {
                        foreach ($legacyName in @('OpenGLDriverName', 'OpenGLFlags', 'OpenGLVersion')) {
                            Remove-ItemProperty -LiteralPath $regTarget -Name $legacyName -ErrorAction SilentlyContinue
                        }
                    }
                    if (Test-Path -LiteralPath $oglDll32 -PathType Leaf) {
                        New-ItemProperty -LiteralPath $regTarget -Name 'OpenGLDriverNameWoW' -Value 'elish_a650_ogl_x86.dll' -PropertyType String -Force -ErrorAction Stop | Out-Null
                        New-ItemProperty -LiteralPath $regTarget -Name 'OpenGLFlagsWoW' -Value 3 -PropertyType DWord -Force -ErrorAction Stop | Out-Null
                        New-ItemProperty -LiteralPath $regTarget -Name 'OpenGLVersionWoW' -Value 0x00001000 -PropertyType DWord -Force -ErrorAction Stop | Out-Null
                    } else {
                        foreach ($legacyName in @('OpenGLDriverNameWoW', 'OpenGLFlagsWoW', 'OpenGLVersionWoW')) {
                            Remove-ItemProperty -LiteralPath $regTarget -Name $legacyName -ErrorAction SilentlyContinue
                        }
                    }
                }
                $registeredAdapterKeys++
                Write-Host "  -> D3D11 and D3D12 UMDs and Vulkan ICD registered for $($gpuPnpEntry.InstanceId) on $adapterRegPath" -ForegroundColor Green
            }
            catch {
                Write-Warning "Could not write optional adapter PnP values for $($gpuPnpEntry.InstanceId) ($adapterRegPath): $($_.Exception.Message). INF UMD registration and global Vulkan loader entries will remain active."
            }
        }
        # Keep the legacy global OpenGLDrivers registration and the per-adapter Control\Video
        # mirror in sync with the Display class key so the ICD is discoverable at boot.
        if (Test-Path -LiteralPath (Join-Path $env:SystemRoot 'System32\elish_a650_ogl.dll') -PathType Leaf) {
            $oglRegRoot = 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion\OpenGLDrivers'
            if (-not (Test-Path -LiteralPath $oglRegRoot)) { New-Item -Path $oglRegRoot -Force | Out-Null }
            $oglRegKey = Join-Path $oglRegRoot 'elish_a650_ogl'
            if (-not (Test-Path -LiteralPath $oglRegKey)) { New-Item -Path $oglRegKey -Force | Out-Null }
            Set-Item -LiteralPath $oglRegKey -Value 'elish_a650_ogl.dll'
            New-ItemProperty -LiteralPath $oglRegKey -Name 'DLL' -Value 'elish_a650_ogl.dll' -PropertyType String -Force | Out-Null
            New-ItemProperty -LiteralPath $oglRegKey -Name 'DriverVersion' -Value 0x00010000 -PropertyType DWord -Force | Out-Null
            New-ItemProperty -LiteralPath $oglRegKey -Name 'Flags' -Value 3 -PropertyType DWord -Force | Out-Null
            New-ItemProperty -LiteralPath $oglRegKey -Name 'Version' -Value 0x00001000 -PropertyType DWord -Force | Out-Null
            $videoRoot = 'HKLM:\SYSTEM\CurrentControlSet\Control\Video'
            if (Test-Path -LiteralPath $videoRoot) {
                Get-ChildItem -LiteralPath $videoRoot -ErrorAction SilentlyContinue | ForEach-Object {
                    Get-ChildItem -LiteralPath $_.PSPath -ErrorAction SilentlyContinue | ForEach-Object {
                        $vp = Get-ItemProperty -LiteralPath $_.PSPath -ErrorAction SilentlyContinue
                        if ($vp -and ($vp.DriverDesc -match 'Adreno|Elish' -or $vp.ProviderName -match 'Elish|Xiaomi')) {
                            New-ItemProperty -LiteralPath $_.PSPath -Name 'OpenGLDriverName' -Value 'elish_a650_ogl.dll' -PropertyType String -Force | Out-Null
                            New-ItemProperty -LiteralPath $_.PSPath -Name 'OpenGLFlags' -Value 3 -PropertyType DWord -Force | Out-Null
                            New-ItemProperty -LiteralPath $_.PSPath -Name 'OpenGLVersion' -Value 0x00001000 -PropertyType DWord -Force | Out-Null
                            if (Test-Path -LiteralPath (Join-Path $env:SystemRoot 'SysWOW64\elish_a650_ogl_x86.dll') -PathType Leaf) {
                                New-ItemProperty -LiteralPath $_.PSPath -Name 'OpenGLDriverNameWoW' -Value 'elish_a650_ogl_x86.dll' -PropertyType String -Force | Out-Null
                                New-ItemProperty -LiteralPath $_.PSPath -Name 'OpenGLFlagsWoW' -Value 3 -PropertyType DWord -Force | Out-Null
                                New-ItemProperty -LiteralPath $_.PSPath -Name 'OpenGLVersionWoW' -Value 0x00001000 -PropertyType DWord -Force | Out-Null
                            }
                        }
                    }
                }
            }
        }
        if ($registeredAdapterKeys -eq 0) {
            Write-Warning 'No adapter Display-class key was resolved through ROOT\ELISHGPU Enum driver references. INF UMD registration and global Vulkan loader entries will remain active; rerun Install\register-vulkan-icd.ps1 after PnP binding if adapter-specific Vulkan values are needed.'
        }

        # Vulkan loader manifests: native ARM64 + x64 in the 64-bit hive,
        # x86 in WOW6432Node. library_path is relative to each manifest directory.
        $vk64Drivers = "HKLM:\SOFTWARE\Khronos\Vulkan\Drivers"
        $vk32Drivers = "HKLM:\SOFTWARE\WOW6432Node\Khronos\Vulkan\Drivers"
        New-Item -Path $vk64Drivers -Force -ErrorAction Stop | Out-Null
        New-Item -Path $vk32Drivers -Force -ErrorAction Stop | Out-Null

        # Remove only the exact legacy Vulkan manifest value names from the retired D3D10/Zink package.
        # Old files may remain on disk temporarily, but the new loader must not enumerate old ICDs.
        $legacyVulkanManifestPaths = @(
            (Join-Path $env:SystemRoot 'System32\drivers\elish-gpu\vk\elish_icd.json'),
            (Join-Path $env:SystemRoot 'System32\drivers\elish-gpu\vk64\elish_icd_x64.json')
        )
        foreach ($legacyManifest in $legacyVulkanManifestPaths) {
            Remove-ItemProperty -Path $vk64Drivers -Name $legacyManifest -ErrorAction SilentlyContinue
            Remove-ItemProperty -Path $vk32Drivers -Name $legacyManifest -ErrorAction SilentlyContinue
        }
        New-ItemProperty -Path $vk64Drivers -Name (Join-Path $env:SystemRoot 'System32\freedreno_icd.aarch64.json') -Value 0 -PropertyType DWord -Force -ErrorAction Stop | Out-Null
        New-ItemProperty -Path $vk64Drivers -Name (Join-Path $env:SystemRoot 'System32\freedreno_icd.x64.json') -Value 0 -PropertyType DWord -Force -ErrorAction Stop | Out-Null
        New-ItemProperty -Path $vk32Drivers -Name (Join-Path $env:SystemRoot 'SysWOW64\freedreno_icd.x86.json') -Value 0 -PropertyType DWord -Force -ErrorAction Stop | Out-Null

        Write-Host "  -> DXVK D3D11, VKD3D D3D12 and Turnip Vulkan ICD files installed; GPU INF staged in DriverStore; global loader registration complete. Adapter-specific values are applied where available; PnP KMD binding is deferred until the final reboot." -ForegroundColor Green
    } else {
        throw "GPU INF installation failed (exit=$gpuInstallExit). Stopping before service, registry or display changes."
    }

    # 5) 清理误放的 System32\drivers\elishgpu.sys；DriverStore 由 TrustedInstaller 保护，直接把服务 ImagePath 指向新暂存的 DriverStore 目录
    Remove-Item "C:\Windows\System32\drivers\elishgpu.sys" -Force -ErrorAction SilentlyContinue
    if (Test-Path $gpuSys) {
        $stagedSys = $null
        Get-ChildItem "C:\Windows\System32\DriverStore\FileRepository" -Directory -Filter "elishgpu.inf_*" -ErrorAction SilentlyContinue |
            Sort-Object LastWriteTime -Descending | ForEach-Object {
                if (-not $stagedSys) {
                    $cand = Join-Path $_.FullName "elishgpu.sys"
                    if (Test-Path $cand) {
                        $candHash = (Get-FileHash $cand -Algorithm SHA256).Hash
                        if ($candHash -eq $newHash) { $stagedSys = $cand }
                    }
                }
            }
        if ($stagedSys) {
            $newImagePath = $stagedSys -replace '^C:\\Windows\\', '\SystemRoot\'
            $gpuSvcKey = "HKLM:\SYSTEM\CurrentControlSet\Services\elishgpu"
            $gpuServiceImagePathNow = (Get-ItemProperty -LiteralPath $gpuSvcKey -Name 'ImagePath' -ErrorAction SilentlyContinue).ImagePath
            if ([string]::IsNullOrWhiteSpace([string]$gpuServiceImagePathNow)) {
                # A pre-created Parameters key is not proof that AddService has materialized
                # the service. Do not write a partial ImagePath-only service entry; the INF
                # AddService directive will create the complete service on boot-time PnP bind.
                $script:RebootRequired = $true
                $script:RebootDrivers.Add("elishgpu.sys")
                Write-Host "  -> [首次暂存] GPU INF 已在 DriverStore；服务尚未由 PnP AddService 创建，最终重启时绑定并创建完整服务。" -ForegroundColor Yellow
            } elseif ($activeHash -ne $newHash -or $svcImg -ine $newImagePath) {
                Set-ItemProperty -Path $gpuSvcKey -Name "ImagePath" -Value $newImagePath -Type ExpandString -ErrorAction SilentlyContinue
                $script:RebootRequired = $true
                $script:RebootDrivers.Add("elishgpu.sys")
                Write-Host ("  -> [驱动映像已更新，重启后生效] {0} (SHA256={1} -> {2})" -f $newImagePath, $(if ($activeHash) { $activeHash.Substring(0,12) } else { "未知" }), $newHash.Substring(0,12)) -ForegroundColor Yellow
            } else {
                Write-Host ("  -> [无需变更] 活动驱动映像与新包一致 ({0})" -f $newHash.Substring(0,12)) -ForegroundColor Green
            }
        } else {
            Write-Warning ("  -> [WARN] 未在 DriverStore 中找到 SHA256={0} 的新 elishgpu.sys" -f $newHash.Substring(0,12))
        }
    }

    # Retire the old Windows driver identity only after the new elishgpu INF is selected
    # for ROOT\ELISHGPU and the new service ImagePath points at the staged elishgpu.sys.
    if ($gpuIdentityMigration) {
        $newSvcImage = (Get-ItemProperty -LiteralPath 'HKLM:\SYSTEM\CurrentControlSet\Services\elishgpu' -Name 'ImagePath' -ErrorAction SilentlyContinue).ImagePath
        $newInfSelected = ($activeOrigInf -ieq 'elishgpu.inf')
        $newImageResolved = if ($newSvcImage) { $newSvcImage -replace '^\\SystemRoot\\', ($env:SystemRoot + '\') } else { $null }
        $newImageHash = if ($newImageResolved -and (Test-Path -LiteralPath $newImageResolved -PathType Leaf)) { (Get-FileHash -LiteralPath $newImageResolved -Algorithm SHA256).Hash } else { '' }
        $newImageActive = $newInfSelected -and $newHash -and ($newImageHash -eq $newHash)
        if ($newImageActive) {
            $legacyPackages = @($allOems | Where-Object { $_.Orig -ieq 'elishrgpu.inf' })
            foreach ($legacyPackage in $legacyPackages) {
                $legacyDelete = & pnputil.exe /delete-driver $legacyPackage.Pub /uninstall /force 2>&1
                if ($LASTEXITCODE -eq 0) {
                    Write-Host ("  -> [旧身份已清理] {0} ({1})" -f $legacyPackage.Pub, $legacyPackage.Orig) -ForegroundColor Green
                } else {
                    Write-Warning ("旧 elishrgpu 包 {0} 暂时无法删除；新 elishgpu 已绑定，稍后可清理：{1}" -f $legacyPackage.Pub, ($legacyDelete -join ' '))
                }
            }
            sc.exe stop elishrgpu 2>$null | Out-Null
            sc.exe delete elishrgpu 2>$null | Out-Null
            Write-Host '  -> [身份迁移完成] elishgpu.inf / elishgpu.sys / elishgpu 服务已成为活动驱动；ROOT\ELISHGPU 硬件 ID 保持不变。' -ForegroundColor Green
        } else {
            Write-Warning ("新 elishgpu INF 尚未成为活动驱动或活动 SYS 哈希未匹配（DriverInfPath={0}）。保留旧 elishrgpu 服务/包；重启后再次运行安装脚本完成迁移。" -f $activeInf)
        }
    }

    $gpuParams = "HKLM:\SYSTEM\CurrentControlSet\Services\elishgpu\Parameters"
    if (-not (Test-Path $gpuParams)) { New-Item -Path $gpuParams -Force | Out-Null }
    # UmdAllow was the process whitelist of the old elishumd (Mesa) OpenAdapter gate.  The
    # current stack (elish_d3d11umd.dll, DXVK + Turnip) has no such gate: every D3D11 process
    # uses the driver.  Remove the stale value so it cannot confuse diagnostics.
    Remove-ItemProperty -Path $gpuParams -Name "UmdAllow" -ErrorAction SilentlyContinue
    # DisplayOn changes only the GPU ownership switch and BasicDisplay service startup type.
    # The Adreno INF remains staged until the installer reaches this final GPU section; no
    # immediate /install or /scan-devices is issued. Windows applies these boot-time values
    # during the single final reboot requested by the caller.
    if ($StageOnly) {
        Write-Host "  -> [仅暂存] StageOnly 不更改 DisplayEnable / BasicDisplay；不写入任何显示拓扑或模式设置。" -ForegroundColor Cyan
    } elseif ($DisplayOn) {
        $basicDisplayPath = 'HKLM:\SYSTEM\CurrentControlSet\Services\BasicDisplay'
        if (-not (Test-Path -LiteralPath $gpuParams)) {
            New-Item -Path $gpuParams -Force -ErrorAction Stop | Out-Null
        }
        if (-not (Test-Path -LiteralPath $basicDisplayPath)) {
            throw "BasicDisplay service registry key is missing: $basicDisplayPath"
        }

        New-ItemProperty -LiteralPath $gpuParams -Name 'DisplayEnable' -Value 1 -PropertyType DWord -Force -ErrorAction Stop | Out-Null
        New-ItemProperty -LiteralPath $basicDisplayPath -Name 'Start' -Value 4 -PropertyType DWord -Force -ErrorAction Stop | Out-Null

        $displayEnableVerify = (Get-ItemProperty -LiteralPath $gpuParams -Name 'DisplayEnable' -ErrorAction Stop).DisplayEnable
        $basicDisplayStartVerify = (Get-ItemProperty -LiteralPath $basicDisplayPath -Name 'Start' -ErrorAction Stop).Start
        if ([int]$displayEnableVerify -ne 1 -or [int]$basicDisplayStartVerify -ne 4) {
            throw "DisplayOn registry verification failed: DisplayEnable=$displayEnableVerify; BasicDisplay Start=$basicDisplayStartVerify (expected 1 / 4)."
        }
        Write-Host '  -> [DisplayOn] 已设置 DisplayEnable=1、BasicDisplay Start=4。未注册 CCD 登录任务，未写入显示路径、缩放、DPI、分辨率、旋转或刷新率。' -ForegroundColor Green
    } elseif ($gpuWasPreviouslyInstalled) {
        Write-Host "  -> [已有安装] 未指定 -DisplayOn，保持当前 DisplayEnable / BasicDisplay / 显示拓扑 / DPI 配置不变。" -ForegroundColor Cyan
    } else {
        if (-not (Test-Path -LiteralPath $gpuParams)) {
            New-Item -Path $gpuParams -Force -ErrorAction Stop | Out-Null
        }
        New-ItemProperty -LiteralPath $gpuParams -Name 'DisplayEnable' -Value 0 -PropertyType DWord -Force -ErrorAction Stop | Out-Null
        Write-Host "  -> [首次安装默认值] 已预置 DisplayEnable=0，BasicDisplay 保持系统默认；未写入显示拓扑或模式设置。" -ForegroundColor Green
    }

}

Write-Host "`n============================================================" -ForegroundColor Cyan
if ($script:RebootRequired) {
    Write-Host "以下驱动需要重启后生效：" -ForegroundColor Yellow
    $script:RebootDrivers | Select-Object -Unique | ForEach-Object { Write-Host "  - $_" -ForegroundColor Yellow }
} else {
    Write-Host "驱动安装步骤已完成，无需重启。" -ForegroundColor Green
}

if ($AutoRebootSeconds -gt 0) {
    Write-Host "`n全部驱动安装/注册阶段已结束。将在 $AutoRebootSeconds 秒后执行唯一一次计划重启；按任意键或 Ctrl+C 取消..." -ForegroundColor Cyan
    if ($DisplayOn -and -not $StageOnly) {
        Write-Host "显示策略：重启时使用 DisplayEnable=1 / BasicDisplay Start=4；不执行 CCD 路径切换。" -ForegroundColor Green
    }
    $cancelled = $false
    for ($sec = $AutoRebootSeconds; $sec -gt 0; $sec--) {
        Write-Host "`r剩余 $sec 秒...   " -NoNewline -ForegroundColor Yellow
        for ($tick = 0; $tick -lt 10; $tick++) {
            if ([Console]::KeyAvailable) {
                $null = [Console]::ReadKey($true)
                $cancelled = $true
                break
            }
            Start-Sleep -Milliseconds 100
        }
        if ($cancelled) { break }
    }
    Write-Host ""
    if ($cancelled) {
        Write-Host "已取消自动重启。" -ForegroundColor Green
    } else {
        Write-Host "安装脚本所有阶段已完成，正在执行最终计划重启..." -ForegroundColor Yellow
        Restart-Computer -Force
    }
} elseif ($script:RebootRequired -and -not $NoRebootPrompt) {
    $ans = Read-Host "`n驱动需要重启才能生效，是否现在重启？(Y/N)"
    if ($ans -match '^[Yy]$') {
        Restart-Computer -Force
    }
}
