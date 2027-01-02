# Windows PowerShell 5.1, elevated. Driver flags take effect at the next boot.
param(
    [ValidateSet('On','Off','Status')][string]$Hdr='Status',
    [ValidateSet('Trial','On','Off','Status')][string]$GpuIdle='Status',
    [ValidateSet('Allow','SavePower','Status')][string]$HdrOnBattery='Status'
)
$ErrorActionPreference='Stop'
$key='HKLM:/SYSTEM/CurrentControlSet/Services/QCDX'
$current=Get-ItemProperty -LiteralPath $key
if($Hdr -ne 'Status' -or $GpuIdle -ne 'Status' -or $HdrOnBattery -ne 'Status'){
    $identity=[Security.Principal.WindowsIdentity]::GetCurrent()
    if(!([Security.Principal.WindowsPrincipal]::new($identity)).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)){
        throw 'Run in an elevated administrator PowerShell.'
    }
    $image=[string]$current.ImagePath
    if($image.StartsWith('\SystemRoot\')){$image=Join-Path $env:SystemRoot $image.Substring(12)}
    if(!(Test-Path -LiteralPath $image -PathType Leaf)){throw "Cannot inspect selected driver $image"}
    $text=[Text.Encoding]::Unicode.GetString([IO.File]::ReadAllBytes($image))
    if(!$text.Contains('ElishHdr') -or !$text.Contains('ElishGpuIdleOnce')){
        throw 'The selected QCDX image does not implement these options. Install the matching package first.'
    }
    if($Hdr -ne 'Status'){
        Set-ItemProperty -LiteralPath $key -Name ElishHdr -Type DWord -Value ([int]($Hdr -eq 'On'))
    }
    if($GpuIdle -ne 'Status'){
        # Clear any persistent request before arming a one-boot trial.
        Set-ItemProperty -LiteralPath $key -Name ElishGpuIdle -Type DWord -Value ([int]($GpuIdle -eq 'On')*3)
        Set-ItemProperty -LiteralPath $key -Name ElishGpuIdleOnce -Type DWord -Value ([int]($GpuIdle -eq 'Trial')*3)
    }
    (Get-Item -LiteralPath $key).Flush()
    if($Hdr -ne 'Status' -or $GpuIdle -ne 'Status'){
        Write-Output 'Driver flags saved for next boot. Use Windows Display settings to turn HDR on after restarting.'
    }
    if($HdrOnBattery -ne 'Status'){
        # Windows forces advanced color off on DC when this standard power setting is zero.
        & powercfg.exe /setdcvalueindex SCHEME_CURRENT SUB_VIDEO ADVANCEDCOLORQUALITYBIAS ([int]($HdrOnBattery -eq 'Allow'))
        if($LASTEXITCODE){throw 'Unable to change HDR battery policy.'}
        & powercfg.exe /setactive SCHEME_CURRENT
        if($LASTEXITCODE){throw 'Unable to apply HDR battery policy.'}
        Write-Output 'HDR battery policy applied to the current power scheme. Allow can increase battery use.'
    }
}
Get-ItemProperty -LiteralPath $key | Select-Object ImagePath,ElishHdr,ElishGpuIdle,ElishGpuIdleOnce
& powercfg.exe /query SCHEME_CURRENT SUB_VIDEO ADVANCEDCOLORQUALITYBIAS
