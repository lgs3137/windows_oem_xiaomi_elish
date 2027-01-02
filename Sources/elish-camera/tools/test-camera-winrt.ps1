# Windows PowerShell 5.1. Use the user-facing WinRT camera API and the elish device only.
param([ValidateSet("Off","On","Auto")][string]$Flash, [switch]$Rear, [switch]$Depth, [ValidateRange(-1,853)][int]$Focus=-1, [switch]$TestFocus, [switch]$TestExtendedFocus, [switch]$VideoOnly, [string]$Photo, [ValidateRange(0,60)][int]$VideoSeconds=0, [string]$Video)
if($VideoOnly -and (!$VideoSeconds -or $Photo)){throw 'Use -VideoOnly with -VideoSeconds and no -Photo'}
if($TestExtendedFocus -and (!$VideoSeconds -or !$Rear -or $TestFocus -or $PSBoundParameters.ContainsKey('Focus'))){throw 'Use -TestExtendedFocus with -Rear -VideoSeconds 3 and no -TestFocus or -Focus'}
if($Rear -and $Depth){throw 'Choose either -Rear or -Depth'}
if($TestFocus -and !$VideoSeconds){throw 'TestFocus needs -Rear -VideoSeconds 3'}
if($Video -and !$VideoSeconds){throw 'Specify -VideoSeconds when saving a video'}
$ErrorActionPreference='Stop'
Add-Type -AssemblyName System.Runtime.WindowsRuntime
$null=[Windows.Media.Capture.MediaCapture,Windows.Media.Capture,ContentType=WindowsRuntime]
$null=[Windows.Media.Capture.MediaCaptureInitializationSettings,Windows.Media.Capture,ContentType=WindowsRuntime]
$null=[Windows.Devices.Enumeration.DeviceInformation,Windows.Devices.Enumeration,ContentType=WindowsRuntime]
$null=[Windows.Media.MediaProperties.ImageEncodingProperties,Windows.Media.MediaProperties,ContentType=WindowsRuntime]
$null=[Windows.Media.MediaProperties.MediaEncodingProfile,Windows.Media.MediaProperties,ContentType=WindowsRuntime]
$null=[Windows.Storage.Streams.InMemoryRandomAccessStream,Windows.Storage.Streams,ContentType=WindowsRuntime]
function Wait-CameraOperation($op,[type]$resultType) {
    $methods=[System.WindowsRuntimeSystemExtensions].GetMethods() | Where-Object { $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 }
    if($resultType){
        $m=$methods | Where-Object { $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation' + [char]96 + '1' } | Select-Object -First 1
        $task=$m.MakeGenericMethod($resultType).Invoke($null,@($op))
    }else{
        $m=$methods | Where-Object { $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncAction' } | Select-Object -First 1
        $task=$m.Invoke($null,@($op))
    }
    if(!$task.Wait(15000)){throw 'Timed out waiting for camera operation'}
    if($resultType){$task.Result}
}
$devices=Wait-CameraOperation ([Windows.Devices.Enumeration.DeviceInformation]::FindAllAsync([Windows.Devices.Enumeration.DeviceClass]::VideoCapture)) ([Windows.Devices.Enumeration.DeviceInformationCollection,Windows.Devices.Enumeration,ContentType=WindowsRuntime])
if($Rear -and $Depth){throw 'Select one sensor'}
$id=if($Depth){'elish_camera_depth'}elseif($Rear){'elish_camera_rear'}else{'elish_camera_avstream'}
$cam=$devices | Where-Object { $_.Id -match $id } | Select-Object -First 1
if(!$cam){throw 'No elish system camera detected'}
Write-Output ("Device={0} Panel={1}" -f $cam.Name,$cam.EnclosureLocation.Panel)
$expectedPanel=if($Rear -or $Depth){'Back'}else{'Front'}
if([string]$cam.EnclosureLocation.Panel -ne $expectedPanel){throw "Expected $expectedPanel"}
$settings=New-Object Windows.Media.Capture.MediaCaptureInitializationSettings
$settings.VideoDeviceId=$cam.Id
$settings.StreamingCaptureMode=[Windows.Media.Capture.StreamingCaptureMode]::Video
$cap=New-Object Windows.Media.Capture.MediaCapture
$memory=New-Object Windows.Storage.Streams.InMemoryRandomAccessStream
try {
    Wait-CameraOperation ($cap.InitializeAsync($settings))
    if($Rear){
        $focusApi=$cap.VideoDeviceController.Focus
        $limits=$focusApi.Capabilities
        Write-Output ("Focus supported={0} auto={1} range={2}..{3} step={4} FocusControl={5}" -f $limits.Supported,$limits.AutoModeSupported,$limits.Min,$limits.Max,$limits.Step,$cap.VideoDeviceController.FocusControl.Supported)
        if($PSBoundParameters.ContainsKey('Focus') -or $TestFocus){
            if(!$limits.Supported){throw 'No focus control'}
            if($Focus -lt 0){if(!$focusApi.TrySetAuto($true)){throw 'Auto focus failed'}}
            elseif(!$focusApi.TrySetAuto($false) -or !$focusApi.TrySetValue($Focus)){throw 'Manual focus failed'}
        }
    }elseif($PSBoundParameters.ContainsKey('Focus') -or $TestFocus){throw 'Only OV13B10 has focus control'}
    $flashApi=$cap.VideoDeviceController.FlashControl
    Write-Output ("Flash supported={0} value={1} auto={2}" -f $flashApi.Supported,$flashApi.Enabled,$flashApi.Auto)
    if($Flash){
        if(!$Rear -or !$flashApi.Supported){throw 'FlashControl is available only on the rear main camera'}
        $flashApi.Auto=$Flash -eq 'Auto'
        $flashApi.Enabled=$Flash -ne 'Off'
        Write-Output "Flash requested=$Flash enabled=$($flashApi.Enabled) auto=$($flashApi.Auto)"
    }
    $fmt=$cap.VideoDeviceController.GetMediaStreamProperties([Windows.Media.Capture.MediaStreamType]::VideoPreview)
    Write-Output ("Preview={0}x{1} {2} rate={3}/{4}" -f $fmt.Width,$fmt.Height,$fmt.Subtype,$fmt.FrameRate.Numerator,$fmt.FrameRate.Denominator)
    if($VideoSeconds){
        $profile=[Windows.Media.MediaProperties.MediaEncodingProfile]::CreateMp4([Windows.Media.MediaProperties.VideoEncodingQuality]::Vga)
        $profile.Audio=$null
        $profile.Video.Width=$fmt.Width
        $profile.Video.Height=$fmt.Height
        $profile.Video.FrameRate.Numerator=$fmt.FrameRate.Numerator
        $profile.Video.FrameRate.Denominator=$fmt.FrameRate.Denominator
        $profile.Video.Bitrate=3500000
        $recording=New-Object Windows.Storage.Streams.InMemoryRandomAccessStream
        try{
            Wait-CameraOperation ($cap.StartRecordToStreamAsync($profile,$recording))
            try {
                if($TestExtendedFocus){
                    $fc=$cap.VideoDeviceController.FocusControl
                    if(!$fc.Supported){throw 'Extended focus unavailable'}
                    Write-Output ("Extended modes={0} range={1}..{2}" -f ($fc.SupportedFocusModes -join ','),$fc.Min,$fc.Max)
                    Start-Sleep -Seconds 3
                    $null=[Windows.Media.Devices.FocusSettings,Windows.Media.Devices,ContentType=WindowsRuntime]
                    $null=[Windows.Media.Devices.FocusMode,Windows.Media.Devices,ContentType=WindowsRuntime]
                    foreach($mode in 'Auto','Single','Continuous'){
                        $cfg=New-Object Windows.Media.Devices.FocusSettings
                        $cfg.Mode=$mode
                        $fc.Configure($cfg)
                        Wait-CameraOperation ($fc.FocusAsync())
                        Start-Sleep -Milliseconds 1100
                        $actual=$fc.Mode
                        Write-Output "Extended requested=$mode mode=$actual value=$($fc.Value) state=$($fc.FocusState)"
                        if($actual -ne $cfg.Mode){throw "Extended mode mismatch for $mode"}
                        if($mode -eq 'Single'){
                            $held=$fc.Value
                            Start-Sleep -Milliseconds 500
                            if($fc.Value -ne $held){throw 'Focus changed while locked'}
                        }
                    }
                    foreach($dac in 240,680,-1){
                        $cfg=New-Object Windows.Media.Devices.FocusSettings
                        if($dac -lt 0){$cfg.Mode=[Windows.Media.Devices.FocusMode]::Continuous}
                        else{$cfg.Mode=[Windows.Media.Devices.FocusMode]::Manual;$cfg.Value=[uint32]$dac}
                        $fc.Configure($cfg)
                        Wait-CameraOperation ($fc.FocusAsync())
                        Start-Sleep -Milliseconds 1250
                        Write-Output "Extended requested=$dac mode=$($fc.Mode) value=$($fc.Value)"
                        if($fc.Mode -ne $cfg.Mode -or ($dac -ge 0 -and $fc.Value -ne $dac)){throw 'Extended focus readback mismatch'}
                    }
                }
                if($TestFocus){
                    Start-Sleep -Seconds 3
                    foreach($dac in 208,720,304,-1){
                        if($dac -lt 0){$ok=$focusApi.TrySetAuto($true)}
                        else{$ok=$focusApi.TrySetAuto($false) -and $focusApi.TrySetValue($dac)}
                        if(!$ok){throw "Focus write $dac failed"}
                        Start-Sleep -Milliseconds 1250
                        [bool]$auto=$false
                        [double]$value=0
                        if(!$focusApi.TryGetAuto([ref]$auto) -or !$focusApi.TryGetValue([ref]$value)){throw 'Focus readback failed'}
                        Write-Output "Focus requested=$dac auto=$auto value=$value"
                        if(($dac -lt 0) -ne $auto -or (!$auto -and $value -ne $dac)){throw 'Unexpected focus readback'}
                    }
                }
                Start-Sleep -Seconds $VideoSeconds
            } finally {Wait-CameraOperation ($cap.StopRecordAsync())}
            if($recording.Size -lt 4096){throw 'Empty WinRT recording'}
            if($Video){
                $recording.Seek(0)
                $inputStream=[System.IO.WindowsRuntimeStreamExtensions]::AsStreamForRead($recording)
                $out=[IO.File]::Open($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Video),[IO.FileMode]::CreateNew)
                try {$inputStream.CopyTo($out)}finally{$out.Dispose()}
            }
            Write-Output ("WinRT MP4 bytes={0}" -f $recording.Size)
        }finally{$recording.Dispose()}
    }
    if($VideoOnly){return}
    Wait-CameraOperation ($cap.CapturePhotoToStreamAsync([Windows.Media.MediaProperties.ImageEncodingProperties]::CreateJpeg(),$memory))
    if($memory.Size -lt 1024){throw 'Empty WinRT photo'}
    $memory.Seek(0)
    $stream=[System.IO.WindowsRuntimeStreamExtensions]::AsStreamForRead($memory)
    try {
        if($stream.ReadByte() -ne 255 -or $stream.ReadByte() -ne 216){throw 'Missing JPEG signature'}
        if($Photo){
            $stream.Position=0
            $out=[IO.File]::Open($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Photo),[IO.FileMode]::CreateNew)
            try {$stream.CopyTo($out)}finally{$out.Dispose()}
        }
        Write-Output ("PASS WinRT JPEG bytes={0}" -f $memory.Size)
    }finally{$stream.Dispose()}
}finally{$memory.Dispose();$cap.Dispose()}

