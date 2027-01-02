# Execute the real maintenance branch with mocked mutation boundaries.
$ErrorActionPreference='Stop'
$root=(Resolve-Path "$PSScriptRoot/../../..").Path
$tokens=$null;$errors=$null
$ast=[Management.Automation.Language.Parser]::ParseFile("$root/install-all.ps1",[ref]$tokens,[ref]$errors)
if($errors){throw $errors[0]}
$branch=$ast.Find({param($node)
    $node -is [Management.Automation.Language.IfStatementAst] -and
    $node.Extent.Text.StartsWith('if ($OnlyTouch -or $OnlyKeyboard)')
},$false)
if(!$branch){throw 'Maintenance branch missing'}
$action=[scriptblock]::Create($branch.Extent.Text+'; $script:fellThrough=$true')
function Import-ElishTestDriverCertificate {$script:certCalls++}
function Request-ElishDeferredPackage([string]$Directory) {$script:queued+=,$Directory;return $true}
function pnputil.exe { $script:staged+=,$args; $global:LASTEXITCODE=0 }
function shutdown.exe {throw 'Unexpected reboot'}
$DrvDir="$root/Platform/Drivers"
$AutoRebootSeconds=0
foreach($kind in 'keyboard','touch'){
    foreach($stage in $false,$true){
        $OnlyKeyboard=$kind -eq 'keyboard';$OnlyTouch=!$OnlyKeyboard;$StageOnly=$stage
        $script:certCalls=0;$script:queued=@();$script:staged=@();$script:fellThrough=$false
        & $action
        $folder=if($OnlyKeyboard){'elish-keyboard'}else{'elish-touch'}
        $expected=Join-Path $DrvDir $folder
        if($script:fellThrough -or $script:certCalls -ne 1){throw 'Maintenance fell through or skipped signer setup'}
        if($stage){
            if($script:queued.Count -or $script:staged.Count -ne 1 -or
               $script:staged[0][0] -ne '/add-driver' -or $script:staged[0].Count -ne 2 -or
               (Split-Path $script:staged[0][1]) -ne $expected){throw 'Stage-only changed a binding or wrong package'}
        }elseif($script:staged.Count -or $script:queued.Count -ne 1 -or $script:queued[0] -ne $expected){
            throw 'Activation bypassed deferred package boundary or wrong package'
        }
        Write-Host "PASS package=$kind stageOnly=$stage deferred/no-live-install"
    }
}
