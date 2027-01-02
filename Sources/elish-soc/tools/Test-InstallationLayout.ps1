# Read-only developer check. Never included in the runtime installation package.
param([string]$RootPath=(Split-Path (Split-Path (Split-Path $PSScriptRoot))))
$ErrorActionPreference='Stop'
$root=(Resolve-Path -LiteralPath $RootPath).Path
$scripts=@((Join-Path $root 'build-all.ps1'),(Join-Path $root 'install-all.ps1'),
    (Join-Path $root 'Sources/elish-soc/BuildWork.ps1'),
    (Join-Path $root 'Sources/elish-soc/qctree/Build-TrEEProbe.ps1'),
    (Join-Path $root 'Sources/elish-fingerprint/Build-Backend.ps1'),
    (Join-Path $root 'Sources/elish-fingerprint/Build-BootMetadata.ps1'),
    (Join-Path $root 'Sources/elish-fingerprint/Build-Device.ps1'),
    (Join-Path $root 'Sources/elish-qcdx/tools/Set-ElishDisplayOptions.ps1'))
$scripts+=@(Get-ChildItem (Join-Path $root 'Platform/Scripts') -Filter *.ps1 -File | Select-Object -ExpandProperty FullName)
foreach($path in $scripts){
    $tokens=$null;$errors=$null
    $null=[Management.Automation.Language.Parser]::ParseFile($path,[ref]$tokens,[ref]$errors)
    if($errors.Count){throw "PowerShell parse failure $path : $errors"}
}
$pkg=Join-Path $root 'Platform/QCDX'
$files=@(Get-ChildItem $pkg -Recurse -File -Force)
if($files | Where-Object Extension -in '.exe','.onnx','.tflite'){throw 'Developer test material in installation package'}
foreach($parent in 'Platform/Drivers','Platform/Kona'){
    if(Get-ChildItem (Join-Path $root $parent) -Directory | Where-Object Name -match '^\d+_'){throw "Numbered package directories remain in $parent"}
}
$order=@(Get-Content (Join-Path $root 'Platform/driver-order.txt') | Where-Object {$_ -and !$_.StartsWith('#')} | ConvertFrom-Csv -Header Phase,Package)
foreach($entry in $order){
    $path=Join-Path (Join-Path $root 'Platform') $entry.Package
    if(!@(Get-ChildItem -LiteralPath $path -Recurse -File -Filter *.inf).Count){throw "Missing ordered package $path"}
}
foreach($path in @('install-all.ps1','Platform/WinPE/auto_elish.cmd','Platform/WinPE/startnet.cmd',
    'Platform/WinPE/stage-gptguard.cmd','Platform/WinPE/unattend.xml','Platform/WinPE/elish_ca.reg',
    'Platform/Scripts/Install-ElishFingerprint.ps1','Platform/Scripts/Install-ElishGptGuard.ps1',
    'Platform/Scripts/Test-ElishTrEE.ps1','Platform/Drivers/ElishTestDriverCert.cer',
    'Platform/Drivers/elish-camera/elish-camera.inf',
    'Platform/Drivers/elish-torch/elish-torch.inf',
    'Platform/QCDX/NPU/firmware/libhexagon_nn_skel.so')){
    if(!(Test-Path -LiteralPath (Join-Path $root $path) -PathType Leaf)){throw "Missing installation input $path"}
}
$inf=Get-Content (Join-Path $pkg 'GPU/qcdx8280.inf') -Raw
if($inf -notmatch 'ElishHdr,\s*0x00010003,\s*1' -or $inf -notmatch 'ElishGpuIdle,\s*0x00010003,\s*3'){throw 'Missing non-clobbering display defaults'}
$version=[Diagnostics.FileVersionInfo]::GetVersionInfo((Join-Path $pkg 'GPU/qcdxkm8280.sys'))
$number='{0}.{1}.{2}.{3}' -f $version.FileMajorPart,$version.FileMinorPart,$version.FileBuildPart,$version.FilePrivatePart
$match=[regex]::Match($inf,'(?m)^DriverVer\s*=[^,]+,\s*([0-9.]+)')
if(!$match.Success -or [version]$match.Groups[1].Value -ne [version]$number){throw 'GPU INF/KMD version mismatch'}
$null=[xml](Get-Content (Join-Path $root 'Platform/WinPE/unattend.xml') -Raw -Encoding UTF8)
Write-Output "PASS PowerShell $($PSVersionTable.PSVersion) parse=$($scripts.Count); packages=$($files.Count); order=$($order.Count); unnumbered directories; GPU version/defaults; runtime package has no test executables/models."
