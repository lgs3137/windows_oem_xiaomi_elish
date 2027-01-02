# Elevated Windows PowerShell 5.1. The factory categories are selected at boot.
param([ValidateSet('On','Off','Status')][string]$LegacyFrontOnly='Status')
$ErrorActionPreference='Stop'
$key='HKLM:/SYSTEM/CurrentControlSet/Services/elish-camera-avstream'
if($LegacyFrontOnly -ne 'Status'){
    $identity=[Security.Principal.WindowsIdentity]::GetCurrent()
    if(!([Security.Principal.WindowsPrincipal]::new($identity)).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)){
        throw 'Run in an elevated administrator PowerShell.'
    }
    Set-ItemProperty -LiteralPath $key -Name LegacyFrontOnly -Type DWord -Value ([int]($LegacyFrontOnly -eq 'On'))
    (Get-Item -LiteralPath $key).Flush()
    Write-Output 'Saved for next boot. Restart Windows, then fully exit and reopen the calling application.'
}
$value=(Get-ItemProperty -LiteralPath $key).LegacyFrontOnly
if($null -eq $value){$value=1}
[pscustomobject]@{LegacyFrontOnly=[bool]$value;ModernCameraSensors=3;AppliesAt='Next driver start'}
