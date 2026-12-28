#Requires -Version 5.1
<#
.SYNOPSIS
  一次性采集 Elish A650 KMD、ACPI PnP 资源、内存与显示接管诊断。
.DESCRIPTION
  只读采集。特别区分 ROOT\ELISHGPU（WDDM KMD 软件枚举 PDO）与
  ACPI\QCOM253A / ACPI\QCOM2509（ACPI 设备 PDO）的资源，避免将两者的
  DXGK_DEVICE_INFO / WMI 资源列表混为一谈。最终生成目录和 ZIP。
#>
[CmdletBinding()]
param(
    [string]$OutputDirectory = (Join-Path $env:PUBLIC 'ElishGpuDiag')
)

$ErrorActionPreference = 'Continue'
$collectionStart = Get-Date
$stamp = $collectionStart.ToString('yyyyMMdd_HHmmss')
$root = Join-Path $OutputDirectory ("ElishGpuDiag_{0}" -f $stamp)
New-Item -ItemType Directory -Path $root -Force | Out-Null
$summary = Join-Path $root '00_summary.txt'

function Save-Text {
    param([string]$Name, [string]$Content)
    $path = Join-Path $root $Name
    $Content | Out-File -LiteralPath $path -Encoding UTF8 -Width 4096
}

function Add-Section {
    param([string]$Name, [object]$Data)
    $body = @($Data | Out-String -Width 4096) -join ''
    Save-Text -Name $Name -Content $body
}

$lines = New-Object System.Collections.Generic.List[string]
$lines.Add("CollectionStartLocal=$($collectionStart.ToString('o'))")
$lines.Add("Computer: $env:COMPUTERNAME")
$lines.Add("PowerShell: $($PSVersionTable.PSVersion)")
$lines.Add('Read-only collection; no driver, registry, ACPI, or firmware settings were changed.')

# OS and real RAM inventory.
try {
    $cs = Get-CimInstance Win32_ComputerSystem -ErrorAction Stop
    $os = Get-CimInstance Win32_OperatingSystem -ErrorAction Stop
    $ram = [ordered]@{
        Manufacturer = $cs.Manufacturer
        Model = $cs.Model
        TotalPhysicalMemoryBytes = [uint64]$cs.TotalPhysicalMemory
        TotalVisibleMemoryKB = [uint64]$os.TotalVisibleMemorySize
        FreePhysicalMemoryKB = [uint64]$os.FreePhysicalMemory
    }
    Add-Section '01_system_memory.txt' $ram
    $lines.Add(("TotalPhysicalMemoryBytes={0}; TotalVisibleMemoryKB={1}" -f $ram.TotalPhysicalMemoryBytes, $ram.TotalVisibleMemoryKB))
} catch {
    $lines.Add("WARN: system memory query failed: $_")
}

# Gather PnP device details. Keep ROOT KMD PDO and ACPI function devices separate.
$targetPattern = '^(ROOT\\ELISHGPU|ACPI\\QCOM253A|ACPI\\VEN_QCOM&DEV_2509|ACPI\\QCOM2509|ACPI\\QCOM2519|PCI\\VEN_17CB&DEV_010B)'
$targets = @()
try {
    $targets = @(Get-PnpDevice -PresentOnly:$false -ErrorAction Stop |
        Where-Object { $_.InstanceId -match $targetPattern } |
        Sort-Object InstanceId)
} catch {
    $lines.Add("WARN: Get-PnpDevice failed: $_")
}
# Get-PnpDevice and Win32_PnPEntity do not always expose identical instance sets on
# Windows ARM64. Merge a CIM fallback by exact PNPDeviceID, preserving both views.
try {
    $wmiTargets = @(Get-CimInstance -ClassName Win32_PnPEntity -ErrorAction Stop |
        Where-Object { $_.PNPDeviceID -match $targetPattern })
    foreach ($wmi in $wmiTargets) {
        $id = [string]$wmi.PNPDeviceID
        if (-not ($targets | Where-Object { $_.InstanceId -eq $id })) {
            $targets += [pscustomobject]@{
                InstanceId = $id
                Class = $wmi.PNPClass
                FriendlyName = $wmi.Name
                Status = $wmi.Status
                Problem = $wmi.ConfigManagerErrorCode
                Source = 'Win32_PnPEntity fallback'
            }
        }
    }
    $targets = @($targets | Sort-Object InstanceId -Unique)
} catch {
    $lines.Add("WARN: Win32_PnPEntity fallback failed: $_")
}

$deviceSummary = New-Object System.Collections.Generic.List[object]

# Query WMI once, but serialize only GPU-related allocation associations.
# Serializing full CimInstance/CimClass objects recursively generated a
# 400+ MB JSON file for unrelated devices. Keep only the dependent DeviceID
# and the concise Antecedent resource description.
$gpuResourcePatterns = @(
    'ROOT\ELISHGPU',
    'ACPI\QCOM253A',
    'ACPI\VEN_QCOM&DEV_2509',
    'ACPI\QCOM2509',
    'ACPI\QCOM2519',
    'PCI\VEN_17CB&DEV_010B'
)
$allAllocationCount = 0
$gpuAllocationRows = New-Object System.Collections.Generic.List[object]
try {
    foreach ($allocation in (Get-CimInstance -ClassName Win32_PnPAllocatedResource -ErrorAction Stop)) {
        $allAllocationCount++
        $depId = ''
        try {
            if ($null -ne $allocation.Dependent) {
                $depId = [string]$allocation.Dependent.DeviceID
                if ([string]::IsNullOrWhiteSpace($depId)) {
                    $depProperty = @($allocation.Dependent.CimInstanceProperties |
                        Where-Object { $_.Name -eq 'DeviceID' } | Select-Object -First 1)
                    if ($depProperty.Count -gt 0) {
                        $depId = [string]$depProperty[0].Value
                    }
                }
            }
        } catch { }
        if ([string]::IsNullOrWhiteSpace($depId)) {
            $depText = [string]$allocation.Dependent
            if ($depText -match 'DeviceID\s*=\s*"([^"]+)"') {
                $depId = [string]$Matches[1]
            }
        }
        if ([string]::IsNullOrWhiteSpace($depId)) { continue }

        $isGpuRelated = $false
        foreach ($pattern in $gpuResourcePatterns) {
            if ($depId.StartsWith($pattern, [StringComparison]::OrdinalIgnoreCase)) {
                $isGpuRelated = $true
                break
            }
        }
        if (-not $isGpuRelated) { continue }

        $antecedentText = [string]$allocation.Antecedent
        $resourceType = $antecedentText
        $resourceDetail = ''
        if ($antecedentText -match '^([^(]+)\s*\((.*)\)$') {
            $resourceType = $Matches[1].Trim()
            $resourceDetail = $Matches[2].Trim()
        }
        $gpuAllocationRows.Add([pscustomobject]@{
            DeviceId = $depId
            ResourceType = $resourceType
            ResourceDetail = $resourceDetail
        })
    }
} catch {
    $lines.Add("WARN: Win32_PnPAllocatedResource query failed: $_")
}

foreach ($dev in $targets) {
    $id = [string]$dev.InstanceId
    $safe = ($id -replace '[^A-Za-z0-9_.-]', '_')
    $deviceSummary.Add([pscustomobject]@{
        InstanceId = $id
        Class = $dev.Class
        FriendlyName = $dev.FriendlyName
        Status = $dev.Status
        Problem = $dev.Problem
    })

    $detail = New-Object System.Collections.Generic.List[string]
    $detail.Add(($dev | Format-List * | Out-String -Width 4096))
    try {
        $props = @(Get-PnpDeviceProperty -InstanceId $id -ErrorAction Stop |
            Where-Object { $_.KeyName -match 'HardwareIds|ProblemCode|LocationPaths|BusReportedDeviceDesc|Resources|Resource' })
        $detail.Add("`r`n--- PnP device properties ---`r`n")
        $detail.Add(($props | Format-List * | Out-String -Width 4096))
    } catch {
        $detail.Add("PnP property query warning: $_")
    }

    $deviceResources = @($gpuAllocationRows | Where-Object { $_.DeviceId -ieq $id })
    $detail.Add("`r`n--- GPU-related allocated resources ---`r`n")
    if ($deviceResources.Count -gt 0) {
        $detail.Add(($deviceResources | Format-Table -AutoSize | Out-String -Width 4096))
    } else {
        $detail.Add('No GPU-related Win32_PnPAllocatedResource association was found for this exact instance.')
    }
    Save-Text -Name ("PnP_{0}.txt" -f $safe) -Content ($detail -join "`r`n")
}

Add-Section '02_target_pnp_devices.txt' $deviceSummary
ConvertTo-Json -InputObject @($deviceSummary.ToArray()) -Depth 4 | Out-File -LiteralPath (Join-Path $root '02_target_pnp_devices.json') -Encoding UTF8 -Width 4096
ConvertTo-Json -InputObject @($targets | Select-Object InstanceId, Class, FriendlyName, Status, Problem, Source) -Depth 3 | Out-File -LiteralPath (Join-Path $root '02_target_pnp_raw.json') -Encoding UTF8 -Width 4096

Add-Section '03_gpu_pnp_allocated_resources.txt' ($gpuAllocationRows.ToArray())
ConvertTo-Json -InputObject @($gpuAllocationRows.ToArray()) -Depth 4 |
    Out-File -LiteralPath (Join-Path $root '03_gpu_pnp_allocated_resources.json') -Encoding UTF8 -Width 4096

# Driver and display state.
try {
    $services = foreach ($path in @(
        'HKLM:\SYSTEM\CurrentControlSet\Services\elishgpu',
        'HKLM:\SYSTEM\CurrentControlSet\Services\elishgpu\Parameters',
        'HKLM:\SYSTEM\CurrentControlSet\Services\BasicDisplay'
    )) {
        if (Test-Path $path) {
            [pscustomobject]@{ Path = $path; Values = (Get-ItemProperty -LiteralPath $path | Out-String -Width 4096) }
        }
    }
    Add-Section '04_driver_registry_state.txt' $services
} catch {
    $lines.Add("WARN: driver registry query failed: $_")
}

# Exact scalar driver values. Avoid Format-List/Out-String nesting, which truncates
# registry values to "..." and obscures the DisplayEnable/BasicDisplay recovery state.
try {
    $gpuServicePath = 'HKLM:\SYSTEM\CurrentControlSet\Services\elishgpu'
    $gpuParamsPath = Join-Path $gpuServicePath 'Parameters'
    $basicDisplayPath = 'HKLM:\SYSTEM\CurrentControlSet\Services\BasicDisplay'
    function Read-RegistryScalar([string]$Path, [string]$Name) {
        if (-not (Test-Path -LiteralPath $Path)) { return $null }
        $key = Get-Item -LiteralPath $Path -ErrorAction Stop
        if ($key.GetValueNames() -notcontains $Name) { return $null }
        return $key.GetValue($Name, $null, [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
    }
    $driverValues = [ordered]@{
        CapturedAt = (Get-Date).ToString('o')
        ElishServiceExists = (Test-Path -LiteralPath $gpuServicePath)
        ElishImagePath = Read-RegistryScalar $gpuServicePath 'ImagePath'
        ElishStart = Read-RegistryScalar $gpuServicePath 'Start'
        ElishType = Read-RegistryScalar $gpuServicePath 'Type'
        DisplayEnable = Read-RegistryScalar $gpuParamsPath 'DisplayEnable'
        BasicDisplayServiceExists = (Test-Path -LiteralPath $basicDisplayPath)
        BasicDisplayStart = Read-RegistryScalar $basicDisplayPath 'Start'
        BasicDisplayType = Read-RegistryScalar $basicDisplayPath 'Type'
        BasicDisplayStartSaved = Read-RegistryScalar $gpuParamsPath 'BasicDisplayStartSaved'
        BasicDisplayStartOriginal = Read-RegistryScalar $gpuParamsPath 'BasicDisplayStartOriginal'
        BasicDisplayStartRestoreUnknown = Read-RegistryScalar $gpuParamsPath 'BasicDisplayStartRestoreUnknown'
        DebugLog = Read-RegistryScalar $gpuParamsPath 'DebugLog'
        PnpDriverClassRef = Read-RegistryScalar 'HKLM:\SYSTEM\CurrentControlSet\Enum\ROOT\ELISHGPU\0000' 'Driver'
    }
    $imagePathRaw = [string]$driverValues.ElishImagePath
    $imagePathResolved = $imagePathRaw
    if ($imagePathResolved.StartsWith('\SystemRoot\', [StringComparison]::OrdinalIgnoreCase)) {
        $imagePathResolved = Join-Path $env:SystemRoot $imagePathResolved.Substring(12)
    } elseif ($imagePathResolved.StartsWith('\??\', [StringComparison]::OrdinalIgnoreCase)) {
        $imagePathResolved = $imagePathResolved.Substring(4)
    }
    if (-not [string]::IsNullOrWhiteSpace($imagePathResolved) -and (Test-Path -LiteralPath $imagePathResolved -PathType Leaf)) {
        $sysItem = Get-Item -LiteralPath $imagePathResolved
        $sysHash = Get-FileHash -LiteralPath $imagePathResolved -Algorithm SHA256
        $driverValues['ResolvedImagePath'] = $imagePathResolved
        $driverValues['ImageLength'] = [int64]$sysItem.Length
        $driverValues['ImageLastWriteTime'] = $sysItem.LastWriteTime.ToString('o')
        $driverValues['ImageSHA256'] = $sysHash.Hash
        $driverValues['ImageFileVersion'] = [Diagnostics.FileVersionInfo]::GetVersionInfo($imagePathResolved).FileVersion
    } else {
        $driverValues['ResolvedImagePath'] = $imagePathResolved
        $driverValues['ImageExists'] = $false
    }
    $driverValues | ConvertTo-Json -Depth 6 | Out-File -LiteralPath (Join-Path $root '04_driver_registry_values.json') -Encoding UTF8 -Width 4096
    $driverValues.GetEnumerator() | ForEach-Object { '{0}={1}' -f $_.Key, $(if ($null -eq $_.Value) { '<null>' } else { [string]$_.Value }) } |
        Out-File -LiteralPath (Join-Path $root '04_driver_registry_values.txt') -Encoding UTF8 -Width 4096
} catch {
    $lines.Add("WARN: exact driver registry query failed: $_")
}

# Vulkan ICD discovery: collect both PnP adapter values and legacy global loader keys.
try {
    # Resolve only the ROOT\ELISHGPU device's class key through Enum\...\Driver.
    # Do not enumerate the protected Display class root/Properties tree.
    $adapterVulkan = @()
    $gpuEnumRoot = 'HKLM:\SYSTEM\CurrentControlSet\Enum\ROOT\ELISHGPU'
    if (Test-Path -LiteralPath $gpuEnumRoot) {
        foreach ($instanceKey in @(Get-ChildItem -LiteralPath $gpuEnumRoot -ErrorAction SilentlyContinue)) {
            $instanceId = 'ROOT\ELISHGPU\' + $instanceKey.PSChildName
            $enumKey = Get-ItemProperty -LiteralPath $instanceKey.PSPath -ErrorAction SilentlyContinue
            $driverRef = [string]$enumKey.Driver
            if ([string]::IsNullOrWhiteSpace($driverRef)) { continue }
            $prefix = '\Registry\Machine\System\CurrentControlSet\Control\Class\'
            if ($driverRef.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase)) {
                $driverRef = $driverRef.Substring($prefix.Length)
            }
            $driverRef = $driverRef.TrimStart('\')
            $classKey = 'HKLM:\SYSTEM\CurrentControlSet\Control\Class\' + $driverRef
            if (-not (Test-Path -LiteralPath $classKey)) { continue }
            $v = Get-ItemProperty -LiteralPath $classKey -ErrorAction SilentlyContinue
            if ($null -eq $v) { continue }
            $adapterVulkan += [pscustomobject]@{
                InstanceId = $instanceId
                Path = $classKey
                DriverDesc = $v.DriverDesc
                VulkanDriverName = @($v.VulkanDriverName)
                VulkanDriverNameWow = @($v.VulkanDriverNameWow)
                UserModeDriverName = @($v.UserModeDriverName)
                UserModeDriverNameX64 = @($v.UserModeDriverNameX64)
                UserModeDriverNameWow = @($v.UserModeDriverNameWow)
                InstalledDisplayDrivers = @($v.InstalledDisplayDrivers)
            }
        }
    }
    $globalVulkan = foreach ($path in @(
        'HKLM:\SOFTWARE\Khronos\Vulkan\Drivers',
        'HKLM:\SOFTWARE\WOW6432Node\Khronos\Vulkan\Drivers'
    )) {
        if (Test-Path -LiteralPath $path) {
            [pscustomobject]@{ Path = $path; Values = (Get-ItemProperty -LiteralPath $path | Out-String -Width 4096) }
        }
    }
    $vulkanEnvironment = foreach ($path in @(
        'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Environment',
        'HKCU:\Environment'
    )) {
        if (Test-Path -LiteralPath $path) {
            $envValues = Get-ItemProperty -LiteralPath $path -ErrorAction SilentlyContinue
            [pscustomobject]@{
                Path = $path
                VK_DRIVER_FILES = $envValues.VK_DRIVER_FILES
                VK_ICD_FILENAMES = $envValues.VK_ICD_FILENAMES
                VK_ADD_DRIVER_FILES = $envValues.VK_ADD_DRIVER_FILES
                DXVK_FILTER_DEVICE_NAME = $envValues.DXVK_FILTER_DEVICE_NAME
                DXVK_DEVICE_FILTER = $envValues.DXVK_DEVICE_FILTER
            }
        }
    }
    $manifestFiles = foreach ($path in @(
        (Join-Path $env:windir 'System32\freedreno_icd.aarch64.json'),
        (Join-Path $env:windir 'System32\freedreno_icd.x64.json'),
        (Join-Path $env:windir 'SysWOW64\freedreno_icd.x86.json'),
        (Join-Path $env:windir 'System32\vulkan_freedreno.dll'),
        (Join-Path $env:windir 'System32\vulkan_freedreno_x64.dll'),
        (Join-Path $env:windir 'SysWOW64\vulkan_freedreno_x86.dll'),
        (Join-Path $env:windir 'System32\elish_d3d11umd.dll'),
        (Join-Path $env:windir 'System32\elish_d3d11umd_x64.dll'),
        (Join-Path $env:windir 'SysWOW64\elish_d3d11umd_x86.dll')
    )) {
        if (Test-Path -LiteralPath $path) {
            $item = Get-Item -LiteralPath $path
            $hash = Get-FileHash -LiteralPath $path -Algorithm SHA256
            [pscustomobject]@{ Path = $path; Length = $item.Length; SHA256 = $hash.Hash }
        } else {
            [pscustomobject]@{ Path = $path; Exists = $false }
        }
    }
    Add-Section '04_vulkan_icd_registry.txt' ([pscustomobject]@{ AdapterPnP = $adapterVulkan; Global = $globalVulkan; Environment = $vulkanEnvironment; Files = $manifestFiles })
} catch {
    $lines.Add("WARN: Vulkan ICD registry query failed: $_")
}

try {
    $displayAll = @(Get-PnpDevice -PresentOnly:$false -ErrorAction Stop |
        Where-Object { $_.Class -in @('Display', 'Monitor') -or $_.FriendlyName -match 'Basic Display|Adreno|Elish' } |
        Select-Object Class, FriendlyName, InstanceId, Status, Problem)
    $displayPresent = @(Get-PnpDevice -PresentOnly -ErrorAction Stop |
        Where-Object { $_.Class -in @('Display', 'Monitor') -or $_.FriendlyName -match 'Basic Display|Adreno|Elish' } |
        Select-Object Class, FriendlyName, InstanceId, Status, Problem)
    Add-Section '05_display_pnp_state.txt' $displayAll
    $displayAll | ConvertTo-Json -Depth 6 | Out-File -LiteralPath (Join-Path $root '05_display_pnp_all.json') -Encoding UTF8 -Width 4096
    $displayPresent | ConvertTo-Json -Depth 6 | Out-File -LiteralPath (Join-Path $root '05_display_pnp_present.json') -Encoding UTF8 -Width 4096
} catch {
    $lines.Add("WARN: display PnP query failed: $_")
}

# Copy current project logs, recording source timestamps/age so stale cumulative UMD
# logs cannot be mistaken for events from the current boot.
$gpuLogDirectory = Join-Path $env:PUBLIC 'elish-gpu'
$gpuLogPatterns = @(
    'adreno650.log', 'adreno650.prev.log', 'adreno650_crash.log',
    'adreno_d3d11_umd.log', 'adreno_d3d11_umd-*.log', 'adreno_d3d11_log.enable',
    'elish_a650_d3d12-*.log', 'umd-*.log', 'umd.log.enable'
)
$logCandidates = $gpuLogPatterns | ForEach-Object { Join-Path $gpuLogDirectory $_ }
# Archive historical files separately so they cannot replace current evidence.
$legacyLogCandidates = @(
    'adreno650*.log', 'adreno_d3d11_umd*.log', 'elish_d3d11_umd.log',
    'elish_d3d11umd.log', 'elish_a650_d3d12*.log', 'umd-*.log',
    'adreno_d3d11_log.enable', 'umd.log.enable'
) | ForEach-Object { Join-Path $env:PUBLIC $_ }
$legacyTemp = Join-Path $env:SystemRoot 'Temp'
$legacyLogCandidates += @($gpuLogPatterns | ForEach-Object { Join-Path $legacyTemp $_ })
$legacyLogCandidates += Join-Path $env:SystemRoot 'elish-gpu-kmd*.log'
$legacyLogCandidates += Join-Path $env:SystemRoot 'elish-gmu-kmd*.log'
$legacyLogCandidates += Join-Path $env:ProgramData 'topaz\umd-*.log'
$legacyDir = Join-Path $root 'legacy-logs'
$copied = New-Object System.Collections.Generic.List[string]
$logFreshness = New-Object System.Collections.Generic.List[object]
foreach ($pattern in @($logCandidates) + @($legacyLogCandidates)) {
    $legacy = $pattern -in $legacyLogCandidates
    foreach ($file in @(Get-ChildItem -Path $pattern -File -ErrorAction SilentlyContinue)) {
        $copiedOk = $false
        $copyError = $null
        try {
            if ($file.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Refusing to collect a reparse point as a GPU log.' }
            $name = $file.Name
            $destination = $root
            if ($legacy) {
                New-Item -ItemType Directory -Path $legacyDir -Force -ErrorAction Stop | Out-Null
                $destination = $legacyDir
                $name = "$(Split-Path $file.DirectoryName -Leaf)-$name"
            }
            Copy-Item -LiteralPath $file.FullName -Destination (Join-Path $destination $name) -Force -ErrorAction Stop
            $copied.Add($(if ($legacy) { "legacy-logs\$name" } else { $name }))
            $copiedOk = $true
        } catch {
            $copyError = $_.Exception.Message
            $lines.Add("WARN: log copy failed for $($file.FullName): $_")
        }
        $logFreshness.Add([pscustomobject]@{
            Name = $file.Name
            Legacy = $legacy
            SourcePath = $file.FullName
            LastWriteTimeLocal = $file.LastWriteTime.ToString('o')
            LastWriteTimeUtc = $file.LastWriteTimeUtc.ToString('o')
            AgeSecondsAtCopy = [math]::Round(((Get-Date) - $file.LastWriteTime).TotalSeconds, 3)
            LengthBytes = [int64]$file.Length
            Copied = $copiedOk
            CopyError = $copyError
        })
    }
}
$logFreshness | Sort-Object Name | ConvertTo-Json -Depth 6 | Out-File -LiteralPath (Join-Path $root '07_log_freshness.json') -Encoding UTF8 -Width 4096
Add-Section '07_log_freshness.txt' $logFreshness
$lines.Add("CopiedLogs=$($copied -join ', ')")

# Extract SetupAPI entries relevant to the target adapters without copying the entire log.
$setupLog = Join-Path $env:windir 'INF\setupapi.dev.log'
if (Test-Path $setupLog) {
    try {
        $matches = Select-String -Path $setupLog -Pattern 'QCOM253A|VEN_QCOM&DEV_2509|QCOM2509|QCOM2519|VEN_17CB&DEV_010B|ROOT\\ELISHGPU|elishgpu|elishrgpu' -Context 2,4
        Add-Section '06_setupapi_gpu_matches.txt' $matches
    } catch {
        $lines.Add("WARN: SetupAPI search failed: $_")
    }
}

# Basic firmware/device identity hints from the registry and device enumeration.
try {
    $lines.Add("PnpTargetCount=$($targets.Count)")
$lines.Add("ResourceScope=ROOT\ELISHGPU, ACPI\QCOM253A, QCOM2509 SMMU, QCOM2519 PEP, PCI\VEN_17CB&DEV_010B")
    $lines.Add("GpuLogDirectory=$gpuLogDirectory")
    $lines.Add('ActiveD3D12UmdLog=elish_a650_d3d12-<PID>.log')
    $lines.Add('ActiveD3D11UmdLog=adreno_d3d11_umd.log or adreno_d3d11_umd-<PID>.log; Marker=adreno_d3d11_log.enable')
    $lines.Add("WmiAllocatedResourceCount=$allAllocationCount; GpuRelatedResourceCount=$($gpuAllocationRows.Count); FullSystemResourceJson=SKIPPED")
    $lines.Add('Device identity reminder: ROOT\ELISHGPU is the WDDM KMD software-enumerated PDO; ACPI\QCOM253A is the GPU ACPI PDO; ACPI\VEN_QCOM&DEV_2509 entries are the Apps/Adreno SMMU PDOs; ACPI\QCOM2519 is the SM8250 PEP.')
} catch { }
$lines.Add("CollectionEndLocal=$((Get-Date).ToString('o'))")
Save-Text -Name '00_summary.txt' -Content ($lines -join "`r`n")

# Capture exact identity migration and UMD/Vulkan MultiSZ values without enumerating protected class roots.
$identityOut = Join-Path $root '08_gpu_identity_umd_registry.txt'
$identityLines = New-Object System.Collections.Generic.List[string]
foreach ($svcName in @('elishgpu','elishrgpu')) {
    $svcPath = "HKLM:\SYSTEM\CurrentControlSet\Services\$svcName"
    $svc = Get-ItemProperty -LiteralPath $svcPath -ErrorAction SilentlyContinue
    $identityLines.Add("SERVICE $svcName exists=$([bool]$svc) ImagePath=$($svc.ImagePath)")
    if ($svc) {
        $par = Get-ItemProperty -LiteralPath (Join-Path $svcPath 'Parameters') -ErrorAction SilentlyContinue
        $identityLines.Add("  Parameters DisplayEnable=$($par.DisplayEnable) DebugLog=$($par.DebugLog) BasicDisplayStartSaved=$($par.BasicDisplayStartSaved) BasicDisplayStartOriginal=$($par.BasicDisplayStartOriginal)")
    }
}
foreach ($instance in @(Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -like 'ROOT\ELISHGPU\*' })) {
    $identityLines.Add("DEVICE $($instance.InstanceId) Status=$($instance.Status) FriendlyName=$($instance.FriendlyName)")
    $enumPath = 'HKLM:\SYSTEM\CurrentControlSet\Enum\' + $instance.InstanceId
    $enum = Get-ItemProperty -LiteralPath $enumPath -ErrorAction SilentlyContinue
    $identityLines.Add("  Enum Driver=$($enum.Driver)")
    if ($enum.Driver) {
        $driverRef = [string]$enum.Driver
        $prefix = '\Registry\Machine\System\CurrentControlSet\Control\Class\'
        if ($driverRef.StartsWith($prefix,[StringComparison]::OrdinalIgnoreCase)) { $driverRef = $driverRef.Substring($prefix.Length) }
        $classPath = 'HKLM:\SYSTEM\CurrentControlSet\Control\Class\' + $driverRef.TrimStart('\')
        $class = Get-ItemProperty -LiteralPath $classPath -ErrorAction SilentlyContinue
        foreach ($name in @('DriverDesc','DriverVersion','UserModeDriverName','UserModeDriverNameX64','UserModeDriverNameWow','InstalledDisplayDrivers','VulkanDriverName','VulkanDriverNameWow')) {
            $value = $class.$name
            if ($value -is [array]) { $valueText = ($value -join ' | ') } else { $valueText = [string]$value }
            $identityLines.Add("  CLASS $name=$valueText")
        }
    }
}
# Record the exact ARM64 UMD binary used by the system directory. Registry data
# alone cannot prove that the newly built DLL was installed.
$umdBinary = Join-Path $env:windir 'System32\\elish_d3d11umd.dll'
if (Test-Path -LiteralPath $umdBinary -PathType Leaf) {
    try {
        $umdItem = Get-Item -LiteralPath $umdBinary
        $umdVersion = [Diagnostics.FileVersionInfo]::GetVersionInfo($umdBinary)
        $umdHash = (Get-FileHash -LiteralPath $umdBinary -Algorithm SHA256).Hash
        $identityLines.Add("UMD_BINARY Path=$umdBinary Length=$($umdItem.Length) LastWriteTime=$($umdItem.LastWriteTime.ToString('o')) FileVersion=$($umdVersion.FileVersion) ProductVersion=$($umdVersion.ProductVersion) SHA256=$umdHash")
    } catch {
        $identityLines.Add("UMD_BINARY Path=$umdBinary METADATA_WARN=$($_.Exception.Message)")
    }
} else {
    $identityLines.Add("UMD_BINARY Path=$umdBinary MISSING")
}
Set-Content -LiteralPath $identityOut -Value $identityLines -Encoding UTF8

# Determine whether the Elish D3D11 UMD is actually loaded by DWM, rather than
# relying only on class-registry paths. Module enumeration is read-only and
# failures on protected processes are recorded instead of aborting collection.
$moduleLines = New-Object System.Collections.Generic.List[string]
$presentProcessIds = New-Object System.Collections.Generic.List[int]
$presentProcessLines = New-Object System.Collections.Generic.List[string]
$presentKmdLog = Join-Path $gpuLogDirectory 'adreno650.log'
if (Test-Path -LiteralPath $presentKmdLog -PathType Leaf) {
    try {
        $presentKmdText = [IO.File]::ReadAllText($presentKmdLog)
        foreach ($match in [regex]::Matches($presentKmdText, 'ELISH_WDDM_PRESENT\s+#\d+\s+pid=(\d+)')) {
            $presentPid = 0
            if ([int]::TryParse($match.Groups[1].Value, [ref]$presentPid) -and
                -not $presentProcessIds.Contains($presentPid)) {
                $presentProcessIds.Add($presentPid)
            }
        }
    } catch {
        $presentProcessLines.Add("WARN: could not parse Present caller PIDs: $_")
    }
}
$presentProcessLines.Add("KmdLog=$presentKmdLog")
$presentProcessLines.Add("PresentPidCount=$($presentProcessIds.Count)")
foreach ($presentProcessId in $presentProcessIds) {
    try {
        $processInfo = Get-CimInstance -ClassName Win32_Process -Filter "ProcessId = $presentProcessId" -ErrorAction Stop
        if ($null -eq $processInfo) {
            $presentProcessLines.Add("PRESENT_PID=$presentProcessId NOT_RUNNING_AT_CAPTURE")
            continue
        }
        $parentInfo = $null
        if ($processInfo.ParentProcessId -gt 0) {
            $parentInfo = Get-CimInstance -ClassName Win32_Process -Filter "ProcessId = $($processInfo.ParentProcessId)" -ErrorAction SilentlyContinue
        }
        $presentProcessLines.Add("PRESENT_PID=$presentProcessId Name=$($processInfo.Name) ParentPID=$($processInfo.ParentProcessId) ParentName=$($parentInfo.Name) SessionId=$($processInfo.SessionId) CreationDate=$($processInfo.CreationDate) ExecutablePath=$($processInfo.ExecutablePath)")
    } catch {
        $presentProcessLines.Add("PRESENT_PID=$presentProcessId QUERY_WARN=$($_.Exception.Message)")
    }
}
Set-Content -LiteralPath (Join-Path $root '10_wddm_present_processes.txt') -Value $presentProcessLines -Encoding UTF8

$moduleTargets = New-Object System.Collections.Generic.List[object]
foreach ($proc in @(Get-Process -Name 'dwm','winlogon' -ErrorAction SilentlyContinue)) {
    $moduleTargets.Add($proc)
}
foreach ($presentProcessId in $presentProcessIds) {
    $presentProc = Get-Process -Id $presentProcessId -ErrorAction SilentlyContinue
    $alreadyListed = @($moduleTargets | Where-Object { $_.Id -eq $presentProcessId }).Count -gt 0
    if ($presentProc -and -not $alreadyListed) {
        $moduleTargets.Add($presentProc)
    }
}
$seenModulePids = @{}
foreach ($proc in $moduleTargets) {
    if ($seenModulePids.ContainsKey([string]$proc.Id)) { continue }
    $seenModulePids[[string]$proc.Id] = $true
    try {
        $proc.Refresh()
        $moduleLines.Add("PROCESS Name=$($proc.ProcessName) Id=$($proc.Id) StartTime=$($proc.StartTime.ToString('o'))")
        $mods = @($proc.Modules | Where-Object {
            $_.ModuleName -match '(?i)elish|d3d|dxgi|dxg|basicrender|display|gdi32|dwm'
        } | Sort-Object ModuleName)
        foreach ($mod in $mods) {
            $moduleLines.Add("  MODULE $($mod.ModuleName) Path=$($mod.FileName)")
        }
        $moduleLines.Add("  MatchingModuleCount=$($mods.Count)")
    } catch {
        $moduleLines.Add("PROCESS $($proc.ProcessName) Id=$($proc.Id) MODULE_ENUM_WARN=$($_.Exception.Message)")
    }
}
if ($moduleLines.Count -eq 0) { $moduleLines.Add('No dwm.exe or winlogon.exe process module information was available.') }
Set-Content -LiteralPath (Join-Path $root '09_display_process_modules.txt') -Value $moduleLines -Encoding UTF8

# Capture recent desktop/display process failures. A Present PID that differs
# from the currently running dwm.exe PID can indicate a DWM restart; correlate
# it with Application Error/WER and display-driver events before drawing a conclusion.
$displayEventLines = New-Object System.Collections.Generic.List[string]
$displayEventSince = (Get-Date).AddHours(-12)
$displayEventLines.Add("LookbackStart=$($displayEventSince.ToString('o'))")
try {
    $appEvents = @(Get-WinEvent -FilterHashtable @{
        LogName = 'Application'
        StartTime = $displayEventSince
        Id = @(1000,1001,1002)
    } -MaxEvents 120 -ErrorAction Stop)
    foreach ($event in $appEvents) {
        $message = [string]$event.Message
        if ($message -match '(?i)dwm\.exe|explorer\.exe|elish_d3d11umd\.dll|d3d11\.dll|dxgi\.dll') {
            $displayEventLines.Add("APPLICATION Time=$($event.TimeCreated.ToString('o')) Provider=$($event.ProviderName) Id=$($event.Id) RecordId=$($event.RecordId)")
            if ($message.Length -gt 3000) { $message = $message.Substring(0,3000) }
            $displayEventLines.Add(($message -replace "`r?`n", ' '))
        }
    }
} catch {
    $displayEventLines.Add("APPLICATION_QUERY_WARN=$($_.Exception.Message)")
}
try {
    $systemEvents = @(Get-WinEvent -FilterHashtable @{
        LogName = 'System'
        StartTime = $displayEventSince
        Id = @(4101,219)
    } -MaxEvents 80 -ErrorAction Stop)
    foreach ($event in $systemEvents) {
        $message = [string]$event.Message
        if ($message -match '(?i)display|elish|adreno|dxg|basicdisplay|dwm') {
            $displayEventLines.Add("SYSTEM Time=$($event.TimeCreated.ToString('o')) Provider=$($event.ProviderName) Id=$($event.Id) RecordId=$($event.RecordId)")
            if ($message.Length -gt 2000) { $message = $message.Substring(0,2000) }
            $displayEventLines.Add(($message -replace "`r?`n", ' '))
        }
    }
} catch {
    $displayEventLines.Add("SYSTEM_QUERY_WARN=$($_.Exception.Message)")
}
if ($displayEventLines.Count -le 1) {
    $displayEventLines.Add('No matching DWM/Explorer/Elish display-driver failure events were found in the selected lookback window.')
}
Set-Content -LiteralPath (Join-Path $root '11_display_crash_events.txt') -Value $displayEventLines -Encoding UTF8

Write-Host "Elish GPU diagnostic collection completed: $root" -ForegroundColor Green

$zip = "$root.zip"
try {
    Compress-Archive -Path (Join-Path $root '*') -DestinationPath $zip -Force
    Write-Host "Elish GPU diagnostics saved to: $root" -ForegroundColor Green
    Write-Host "ZIP: $zip" -ForegroundColor Green
} catch {
    Write-Warning "Could not create ZIP: $_"
    Write-Host "Diagnostics folder: $root"
}

