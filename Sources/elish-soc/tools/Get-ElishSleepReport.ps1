#requires -Version 5.1
<#
Read-only standby diagnostics. Does not change power policy, drivers or firmware.
Run after waking; leave this script stopped during the measured sleep interval.
EventXmlPath can replay the one-event-per-line XML exported by this script.
#>
[CmdletBinding()]
param(
    [ValidateRange(1, 30)][int]$Days = 3,
    [string]$OutputDirectory = (Join-Path $env:TEMP ('ElishSleep-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))),
    [string]$EventXmlPath
)
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
$OutputDirectory = (Resolve-Path -LiteralPath $OutputDirectory).Path

if ($EventXmlPath) {
    $eventXml = @(Get-Content -LiteralPath $EventXmlPath -Encoding UTF8 | Where-Object { $_.Trim() })
} else {
    $eventXml = @(Get-WinEvent -FilterHashtable @{
        LogName = 'System'
        ProviderName = 'Microsoft-Windows-Kernel-Power'
        StartTime = (Get-Date).AddDays(-$Days)
    } -ErrorAction SilentlyContinue | ForEach-Object { $_.ToXml() })
}
$eventXml | Set-Content (Join-Path $OutputDirectory 'kernel-power.xml') -Encoding UTF8

$sessions = @(foreach ($line in $eventXml) {
    [xml]$xml = $line
    if ([int]$xml.Event.System.EventID -ne 507) { continue }
    $data = @{}
    foreach ($item in $xml.Event.EventData.Data) { $data[$item.Name] = $item.InnerText }
    $duration = [decimal]$data['DurationInUs']
    $sleep = [decimal]$data['SleepDurationInUs']
    $sw = [decimal]$data['SleepSwDripsResidencyInUs']
    $hw = [decimal]$data['SleepHwDripsResidencyInUs']
    $start = [decimal]$data['SleepEnergyCapacityAtStart']
    $end = [decimal]$data['SleepEnergyCapacityAtEnd']
    $full = [decimal]$data['SleepFullEnergyCapacityAtStart']
    $warnings = @()
    $hwValid = $sleep -gt 0 -and $hw -ge 0 -and $hw -le $sleep
    if (!$hwValid) { $warnings += 'Hardware residency unavailable or invalid' }
    foreach ($key in @('ActiveResidencyInUs', 'NonResiliencyTimeInUs')) {
        if ($data.ContainsKey($key) -and [decimal]$data[$key] -gt $duration) {
            $warnings += ($key + ' exceeds session duration; do not interpret it')
        }
    }
    $energyValid = $sleep -gt 0 -and $full -gt 0 -and $start -ge 0 -and $start -le $full -and $end -ge 0 -and $end -le $full
    $energyChange = $energyValid -and $start -ne $end
    if ($energyValid -and !$energyChange) {
        $warnings += 'No capacity change reported; this sample does not resolve average power'
    }
    $swValid = $sleep -gt 0 -and $sw -ge 0 -and $sw -le $sleep
    # A software-idle percentage is not a measurement of hardware power collapse.
    [pscustomobject][ordered]@{
        ExitLocal = ([datetimeoffset]::Parse($xml.Event.System.TimeCreated.SystemTime)).ToLocalTime().ToString('o')
        BootId = $data['BootId']
        Reason = $data['Reason']
        SleepEntered = $data['SleepEntered']
        PowerStateAc = $data['PowerStateAc']
        DisconnectedStandby = $data['DisconnectedStandby']
        AudioPlayingAtExit = $data['AudioPlaying']
        SessionSeconds = [math]::Round([double]($duration / 1000000), 3)
        SleepSeconds = [math]::Round([double]($sleep / 1000000), 3)
        BatteryStartMWh = $start
        BatteryEndMWh = $end
        FullChargeMWh = $full
        DrainMWh = $(if ($energyValid) { $start - $end } else { $null })
        CapacityChangeObserved = $energyChange
        AverageW = $(if ($energyChange) { [math]::Round([double](($start - $end) * 3600000 / $sleep), 4) } else { $null })
        DrainPercent = $(if ($energyValid) { [math]::Round([double](100 * ($start - $end) / $full), 3) } else { $null })
        SoftwareDripsPercent = $(if ($swValid) { [math]::Round([double](100 * $sw / $sleep), 3) } else { $null })
        HardwareResidencyValid = $hwValid
        HardwareDripsPercent = $(if ($hwValid) { [math]::Round([double](100 * $hw / $sleep), 3) } else { $null })
        DripsTransitions = $data['DripsTransitions']
        AccountingWarnings = $warnings -join '; '
    }
})
$sessions | Export-Csv (Join-Path $OutputDirectory 'sessions.csv') -NoTypeInformation -Encoding UTF8
$sessions | ConvertTo-Json -Depth 5 | Set-Content (Join-Path $OutputDirectory 'sessions.json') -Encoding UTF8

if (!$EventXmlPath) {
    & {
        Get-Date -Format o
        Get-CimInstance Win32_OperatingSystem | Select-Object Caption, Version, LastBootUpTime | Format-List
        Get-CimInstance Win32_Battery | Format-List Name, EstimatedChargeRemaining, BatteryStatus, DesignVoltage
        foreach ($path in @('HKLM:/SYSTEM/CurrentControlSet/Control/Power',
                            'HKLM:/SYSTEM/CurrentControlSet/Services/qcpep_8480/Parameters')) {
            Get-ItemProperty -LiteralPath $path -ErrorAction Continue | Format-List *
        }
        Get-Service -ErrorAction Continue | Where-Object { $_.Name -match '^(DPS|diagsvc|WdiServiceHost|WdiSystemHost|DsSvc|Power|EventLog)$' } | Format-Table Name, Status, StartType
        'energy.dll exists: ' + (Test-Path -LiteralPath (Join-Path $env:windir 'System32/energy.dll'))
        powercfg /a
        powercfg /requests
        powercfg /lastwake
        powercfg /waketimers
        powercfg /getactivescheme
        powercfg /query SCHEME_CURRENT SUB_SLEEP
    } *>&1 | Out-File (Join-Path $OutputDirectory 'runtime.txt') -Encoding UTF8 -Width 240
    $drivers = @(Get-CimInstance Win32_SystemDriver | Where-Object { $_.Name -in @('QCDX', 'qcpep_8480', 'elish-touch', 'ElishSensors', 'elishbatt') })
    $drivers | ForEach-Object {
        $hash = $null
        if (Test-Path -LiteralPath $_.PathName) { $hash = (Get-FileHash -LiteralPath $_.PathName -Algorithm SHA256).Hash }
        [pscustomobject]@{ Name = $_.Name; State = $_.State; Path = $_.PathName; SHA256 = $hash }
    } | ConvertTo-Json | Set-Content (Join-Path $OutputDirectory 'drivers.json') -Encoding UTF8
}
$sessions | Format-Table ExitLocal, SleepSeconds, DrainMWh, AverageW, SoftwareDripsPercent, HardwareResidencyValid -AutoSize
Write-Output ('Saved: ' + $OutputDirectory)
