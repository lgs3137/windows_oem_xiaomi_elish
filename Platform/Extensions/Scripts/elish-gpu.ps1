param(
    [ValidateSet("status", "display-on", "display-off", "autorotate", "debug-on", "debug-off",
                 "gpu-clock-default", "gpu-clock-670", "gpu-clock-845", "gpu-clock-940")]
    [string]$Action = "status"
)

$ErrorActionPreference = "Stop"
$gpuParams = "HKLM:\SYSTEM\CurrentControlSet\Services\elishgpu\Parameters"
$gpuService = "HKLM:\SYSTEM\CurrentControlSet\Services\elishgpu"
$basicDisplayService = "HKLM:\SYSTEM\CurrentControlSet\Services\BasicDisplay"

function Get-RegistryValue([string]$Path, [string]$Name) {
    $item = Get-ItemProperty -Path $Path -Name $Name -ErrorAction SilentlyContinue
    if ($null -eq $item) { return $null }
    return $item.$Name
}

function Set-DwordRegistryValue([string]$Path, [string]$Name, [int]$Value) {
    if (-not (Test-Path $Path)) { New-Item -Path $Path -Force | Out-Null }
    $key = Get-Item -Path $Path
    if ($key.GetValueNames() -contains $Name) {
        Set-ItemProperty -Path $Path -Name $Name -Value $Value
    } else {
        New-ItemProperty -Path $Path -Name $Name -Value $Value -PropertyType DWord -Force | Out-Null
    }
}

function Assert-Administrator {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = [Security.Principal.WindowsPrincipal]::new($identity)
    if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        throw "Run elish-gpu.ps1 from an elevated PowerShell session."
    }
}

function Set-ElishDisplayMode([bool]$Enable) {
    Assert-Administrator
    if (-not (Test-Path $gpuService) -and $Enable) {
        throw "elishgpu service is not installed/bound. First run Install\install-all.ps1 without -StageOnly so ROOT\ELISHGPU is bound to elishgpu.inf; then reboot or retry display-on. BasicDisplay was not changed."
    }
    if (-not (Test-Path $gpuService) -and -not $Enable) {
        Write-Warning "elishgpu service is not installed yet. Applying the safe DisplayEnable=0 setting under the service Parameters path; BasicDisplay remains unchanged unless a previously saved restore value exists."
    }
    if (-not (Test-Path $gpuParams)) { New-Item -Path $gpuParams -Force | Out-Null }

    if ($Enable) {
        $img = Get-RegistryValue $gpuService "ImagePath"
        if (-not $img) {
            throw "elishgpu ImagePath is missing; refusing to disable BasicDisplay."
        }
        if (-not (Test-Path $basicDisplayService)) {
            throw "BasicDisplay service key is missing; refusing to enable KMD display without recording the fallback state."
        }
        $basic = Get-RegistryValue $basicDisplayService "Start"
        if ($null -eq $basic) {
            throw "BasicDisplay Start value is missing; refusing to change display services."
        }

        $savedFlag = Get-RegistryValue $gpuParams "BasicDisplayStartSaved"
        $savedStart = Get-RegistryValue $gpuParams "BasicDisplayStartOriginal"
        $restoreUnknown = Get-RegistryValue $gpuParams "BasicDisplayStartRestoreUnknown"
        if ([int]$savedFlag -eq 1) {
            if ($null -eq $savedStart) {
                throw "Saved BasicDisplay Start marker exists but its original value is missing; refusing an unsafe restore/disable cycle."
            }
            Remove-ItemProperty -Path $gpuParams -Name "BasicDisplayStartRestoreUnknown" -ErrorAction SilentlyContinue
        } elseif ([int]$basic -eq 4) {
            # It was already disabled before this script could observe the original value.
            # Do not claim 4 is the original state or later restore it blindly.
            Set-DwordRegistryValue $gpuParams "BasicDisplayStartRestoreUnknown" 1
        } else {
            # If an earlier run observed Start=4, but an administrator later restored a
            # known non-4 value, record that now instead of preserving an obsolete unknown marker.
            Set-DwordRegistryValue $gpuParams "BasicDisplayStartOriginal" ([int]$basic)
            Set-DwordRegistryValue $gpuParams "BasicDisplayStartSaved" 1
            Remove-ItemProperty -Path $gpuParams -Name "BasicDisplayStartRestoreUnknown" -ErrorAction SilentlyContinue
        }

        # Store both values persistently.  Start=4 is applied on the next boot, not live-unloaded.
        Set-DwordRegistryValue $basicDisplayService "Start" 4
        Set-DwordRegistryValue $gpuParams "DisplayEnable" 1
        # GPU display mode also enables gravity-sensor auto-rotation (safe: values only take effect at boot).
        Enable-ElishAutoRotate
        $verifyStart = Get-RegistryValue $basicDisplayService "Start"
        $verifyDisplay = Get-RegistryValue $gpuParams "DisplayEnable"
        if ([int]$verifyStart -ne 4 -or [int]$verifyDisplay -ne 1) {
            throw "Display mode registry verification failed (BasicDisplay Start=$verifyStart, DisplayEnable=$verifyDisplay)."
        }
        Write-Host "elishgpu DisplayEnable=1; BasicDisplay Start=4. Restart Windows to apply." -ForegroundColor Cyan
        return
    }

    Set-DwordRegistryValue $gpuParams "DisplayEnable" 0
    $savedFlag = Get-RegistryValue $gpuParams "BasicDisplayStartSaved"
    $restoreUnknown = Get-RegistryValue $gpuParams "BasicDisplayStartRestoreUnknown"
    if ([int]$savedFlag -eq 1) {
        if (Test-Path $basicDisplayService) {
            $original = Get-RegistryValue $gpuParams "BasicDisplayStartOriginal"
            if ($null -ne $original) {
                Set-DwordRegistryValue $basicDisplayService "Start" ([int]$original)
                Remove-ItemProperty -Path $gpuParams -Name "BasicDisplayStartOriginal" -ErrorAction SilentlyContinue
                Remove-ItemProperty -Path $gpuParams -Name "BasicDisplayStartSaved" -ErrorAction SilentlyContinue
                Remove-ItemProperty -Path $gpuParams -Name "BasicDisplayStartRestoreUnknown" -ErrorAction SilentlyContinue
            } else {
                Write-Warning "Original BasicDisplay Start was not saved; DisplayEnable was disabled but BasicDisplay was left unchanged."
            }
        } else {
            Write-Warning "BasicDisplay service key is missing; DisplayEnable was disabled, saved restore values were retained."
        }
    } elseif ([int]$restoreUnknown -eq 1) {
        Write-Warning "BasicDisplay was already Start=4 before this script could record its prior value. It was left unchanged; restore the previous Start value manually if you know it."
    }
    Write-Host "elishgpu DisplayEnable=0; BasicDisplay restore attempted. Restart Windows to apply." -ForegroundColor Cyan
}

function Enable-ElishAutoRotate {
    # Gravity-sensor auto-rotation: the sensor stack (elish-sensors) already exposes the 3D
    # accelerometer and Simple Device Orientation Sensor, but Windows only drives screen rotation
    # when AutoRotation is unlocked, the device is in slate mode (ConvertibleSlateMode=0) and its
    # form factor is Tablet (DeviceForm=2).  Read at boot only, so a restart is required.
    $autoRot = "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\AutoRotation"
    $prio    = "HKLM:\SYSTEM\CurrentControlSet\Control\PriorityControl"
    $oem     = "HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion\OEM"
    Set-DwordRegistryValue $autoRot "Enable" 1
    Set-DwordRegistryValue $autoRot "SensorPresent" 1
    Set-DwordRegistryValue $autoRot "SlateEnable" 1
    Set-DwordRegistryValue $prio "ConvertibleSlateMode" 0
    Set-DwordRegistryValue $oem "DeviceForm" 2
}

# GPU clock ceiling.  The KMD reads Parameters\GpuMaxClockMHz at driver start
# (see HwInitGpuMaxClockLocked in Sources\elish-gpu\kmd\src\hw.c).  The stock
# A650 OPP ceiling is 670 MHz; 845/940 MHz are higher GMU OPPs that the SM8250
# perf table also advertises.  Elish was verified not to wedge at 845/940 MHz,
# but the higher steps raise both power and heat, so the default stays at 670.
function Set-ElishGpuClockMHz([int]$Mhz) {
    Assert-Administrator
    if (-not (Test-Path $gpuParams)) { New-Item -Path $gpuParams -Force | Out-Null }
    Set-DwordRegistryValue $gpuParams "GpuMaxClockMHz" $Mhz
    $verify = Get-RegistryValue $gpuParams "GpuMaxClockMHz"
    if ([int]$verify -ne $Mhz) {
        throw "GpuMaxClockMHz registry verification failed (expected $Mhz, got $verify)."
    }
    Write-Host ("elishgpu GPU clock ceiling set to {0} MHz (Parameters\GpuMaxClockMHz). Restart Windows to apply." -f $Mhz) -ForegroundColor Cyan
}

function Get-ElishGpuClockMHz {
    $val = Get-RegistryValue $gpuParams "GpuMaxClockMHz"
    if ($null -eq $val) { return 670 }
    return [int]$val
}

function Show-DisplayInventory {
    Write-Host "`nDisplay-class PnP devices:" -ForegroundColor Cyan
    $items = @(Get-PnpDevice -Class Display -ErrorAction SilentlyContinue)
    if ($items.Count -eq 0) { Write-Host "  (none returned by Get-PnpDevice)" }
    foreach ($item in $items) {
        Write-Host ("  {0} | Status={1} | InstanceId={2}" -f $item.FriendlyName, $item.Status, $item.InstanceId)
    }
    Write-Host "Monitor-class PnP devices:" -ForegroundColor Cyan
    $monitors = @(Get-PnpDevice -Class Monitor -ErrorAction SilentlyContinue)
    if ($monitors.Count -eq 0) { Write-Host "  (none returned by Get-PnpDevice)" }
    foreach ($item in $monitors) {
        Write-Host ("  {0} | Status={1} | InstanceId={2}" -f $item.FriendlyName, $item.Status, $item.InstanceId)
    }
}

if ($Action -eq "display-on" -or $Action -eq "display-off") {
    Set-ElishDisplayMode ($Action -eq "display-on")
    return
}

if ($Action -eq "autorotate") {
    Assert-Administrator
    Enable-ElishAutoRotate
    Write-Host ("AutoRotation: Enable={0} SlateEnable={1} SensorPresent={2} ConvertibleSlateMode={3} DeviceForm={4}. Restart Windows to apply." -f `
        (Get-RegistryValue "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\AutoRotation" "Enable"), `
        (Get-RegistryValue "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\AutoRotation" "SlateEnable"), `
        (Get-RegistryValue "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\AutoRotation" "SensorPresent"), `
        (Get-RegistryValue "HKLM:\SYSTEM\CurrentControlSet\Control\PriorityControl" "ConvertibleSlateMode"), `
        (Get-RegistryValue "HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion\OEM" "DeviceForm")) -ForegroundColor Cyan
    return
}

if ($Action -eq "debug-on" -or $Action -eq "debug-off") {
    Assert-Administrator
    $gpuLogDirectory = Join-Path $env:PUBLIC 'elish-gpu'
    $markers = [ordered]@{'adreno_d3d11_log.enable' = ''; 'umd.log.enable' = '1'}
    if ($Action -eq 'debug-on' -and -not (Test-Path -LiteralPath $gpuLogDirectory)) {
        # Match the protected directory ACL used by the KMD.
        $security = [Security.AccessControl.DirectorySecurity]::new()
        $security.SetSecurityDescriptorSddlForm('O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;;0x1200ab;;;AU)(A;OIIO;FR;;;AU)(A;OIIO;FA;;;CO)')
        [IO.Directory]::CreateDirectory($gpuLogDirectory, $security) | Out-Null
    }
    $directoryItem = Get-Item -LiteralPath $gpuLogDirectory -Force -ErrorAction SilentlyContinue
    if ($directoryItem) {
        if (-not $directoryItem.PSIsContainer -or ($directoryItem.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "GPU log path is not a regular directory: $gpuLogDirectory"
        }
        $security = Get-Acl -LiteralPath $gpuLogDirectory -ErrorAction Stop
        $owner = $security.GetOwner([Security.Principal.SecurityIdentifier]).Value
        if (-not $security.AreAccessRulesProtected -or $owner -notin @('S-1-5-18', 'S-1-5-32-544')) {
            throw "GPU log directory must have protected permissions and be owned by SYSTEM or Administrators: $gpuLogDirectory"
        }
        foreach ($marker in $markers.Keys) {
            $path = Join-Path $gpuLogDirectory $marker
            $item = Get-Item -LiteralPath $path -Force -ErrorAction SilentlyContinue
            if ($Action -eq 'debug-on') {
                if ($item) {
                    if ($item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
                        throw "GPU log marker is not a regular file: $path"
                    }
                    if ($markers[$marker] -and ([string](Get-Content -LiteralPath $path -Raw -ErrorAction Stop)).Trim() -ne $markers[$marker]) {
                        throw "GPU log marker has unexpected content. Run debug-off before enabling it again: $path"
                    }
                } else {
                    $bytes = [Text.Encoding]::ASCII.GetBytes($markers[$marker])
                    $file = [IO.File]::Open($path, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::Read)
                    try { $file.Write($bytes, 0, $bytes.Length) } finally { $file.Dispose() }
                }
            } elseif ($item) {
                if ($item.PSIsContainer) { throw "GPU log marker is a directory: $path" }
                Remove-Item -LiteralPath $path -Force -ErrorAction Stop
            }
        }
    }
    $val = if ($Action -eq 'debug-on') { 1 } else { 0 }
    Set-DwordRegistryValue $gpuParams 'DebugLog' $val
    Write-Host "elishgpu KMD DebugLog=$val. D3D11 UMD log markers updated in $gpuLogDirectory. Restart the application or reboot for DWM." -ForegroundColor Cyan
    return
}

if ($Action -like "gpu-clock-*") {
    switch ($Action) {
        "gpu-clock-default" { Set-ElishGpuClockMHz 670 }
        "gpu-clock-670"      { Set-ElishGpuClockMHz 670 }
        "gpu-clock-845"      { Set-ElishGpuClockMHz 845 }
        "gpu-clock-940"      { Set-ElishGpuClockMHz 940 }
    }
    return
}

$gpuDev = Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -like "ROOT\ELISHGPU*" } | Select-Object -First 1
$dispVal = Get-RegistryValue $gpuParams "DisplayEnable"
$umdVal = Get-RegistryValue $gpuParams "UmdAllow"
$umdArm64 = Test-Path "C:\Windows\System32\elish_d3d11umd.dll"
$umdX64 = Test-Path "C:\Windows\System32\elish_d3d11umd_x64.dll"
$umdX86 = Test-Path "C:\Windows\SysWOW64\elish_d3d11umd_x86.dll"
$vkArm64 = Test-Path "C:\Windows\System32\vulkan_freedreno.dll"
$vkX64 = Test-Path "C:\Windows\System32\vulkan_freedreno_x64.dll"
$vkX86 = Test-Path "C:\Windows\SysWOW64\vulkan_freedreno_x86.dll"
$service = Get-Service -Name "elishgpu" -ErrorAction SilentlyContinue
$basicStart = Get-RegistryValue $basicDisplayService "Start"
$basicService = Get-Service -Name "BasicDisplay" -ErrorAction SilentlyContinue
$svcImg = Get-RegistryValue $gpuService "ImagePath"
$imgSha = ""
if ($svcImg) {
    $resolved = $svcImg -replace '^\\SystemRoot\\', "$env:SystemRoot\"
    if (Test-Path $resolved) { $imgSha = (Get-FileHash $resolved -Algorithm SHA256).Hash.Substring(0, 12) }
}

if ($gpuDev) {
    Write-Host ("WDDM: {0} | PnP={1} | Service={2} | DisplayEnable={3}" -f `
        $gpuDev.FriendlyName, $gpuDev.Status, $(if ($service) { $service.Status } else { "missing" }), `
        $(if ($null -ne $dispVal) { [int]$dispVal } else { "unset" })) -ForegroundColor Green
    Write-Host ("GPU clock ceiling: {0} MHz (Parameters\GpuMaxClockMHz; 670/845/940)" -f (Get-ElishGpuClockMHz)) -ForegroundColor Cyan
    Write-Host ("D3D11 UMD present: ARM64={0} x64={1} x86={2}" -f $umdArm64, $umdX64, $umdX86)
    Write-Host ("Turnip ICD present: ARM64={0} x64={1} x86={2}" -f $vkArm64, $vkX64, $vkX86)
    if ($umdVal) { Write-Host "UmdAllow: $umdVal" }
    $buOk = Get-RegistryValue $gpuParams "BringUpOk"
    $buStage = Get-RegistryValue $gpuParams "BringUpStage"
    $buCode = Get-RegistryValue $gpuParams "BringUpCode"
    if ($null -ne $buOk) {
        Write-Host ("BringUp: Ok={0} Stage={1} Code=0x{2:X8}" -f $buOk, $buStage, ($buCode -as [uint32])) -ForegroundColor Cyan
    }
    Write-Host ("BasicDisplay: Start={0} | Service={1} | elishgpu.sys SHA256={2}" -f `
        $(if ($null -ne $basicStart) { $basicStart } else { "N/A" }), `
        $(if ($basicService) { $basicService.Status } else { "missing" }), `
        $(if ($imgSha) { $imgSha } else { "N/A" }))
    $restoreKnown = Get-RegistryValue $gpuParams "BasicDisplayStartSaved"
    $restoreUnknown = Get-RegistryValue $gpuParams "BasicDisplayStartRestoreUnknown"
    Write-Host ("BasicDisplay restore state: saved={0} | unknown={1}" -f $restoreKnown, $restoreUnknown)
    if ([int]$dispVal -eq 1 -and [int]$basicStart -ne 4) {
        Write-Warning "DisplayEnable=1 but BasicDisplay Start is not 4; both display paths may remain enabled. Run display-on as Administrator, then reboot."
    }
} else {
    Write-Host "WDDM device ROOT\ELISHGPU is not present. Run install-all.ps1 and reboot first." -ForegroundColor Yellow
    Write-Host ("DisplayEnable={0} | BasicDisplay Start={1}" -f $dispVal, $basicStart)
}

Show-DisplayInventory
