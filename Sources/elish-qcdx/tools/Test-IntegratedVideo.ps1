# Run in Windows PowerShell on the tablet. Output stays next to the chosen test results.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Video,
      [string]$Ffmpeg='ffmpeg.exe',[string]$Ffprobe='ffprobe.exe',
      [ValidateRange(1,600)][int]$Frames=48,[switch]$Encode,[switch]$RequireFfmpegMft,
      [string]$Results=(Join-Path (Get-Location) ('video-'+[guid]::NewGuid().ToString('N'))))
$ErrorActionPreference='Stop'
$source=(Get-Item -LiteralPath $Video).FullName
$dir=(New-Item -ItemType Directory -Path $Results).FullName
Write-Host "Results $dir"
$boot=(Get-CimInstance Win32_OperatingSystem).LastBootUpTime
$log=Get-Item "$env:SystemRoot/Temp/elish-qcdx.log"
$text=Get-Content $log.FullName -Raw
if ($log.LastWriteTime -lt $boot -or $text -notmatch 'video translation: on' -or $text -notmatch 'video reply 20001' -or
    $text -notmatch 'Qualcomm StartDevice -> 00000000') {throw 'Integrated QCDX video not running'}
function Invoke-Codec([string]$Tag,[string]$Options) {
    $p=Start-Process -FilePath $Ffmpeg -ArgumentList "-hide_banner -nostdin -loglevel verbose -xerror -y $Options" -WindowStyle Hidden -RedirectStandardError "$dir/$Tag.log" -PassThru
    $null=$p.Handle
    if (!$p.WaitForExit(180000)) { $p.Kill(); throw "FFmpeg timeout. See $dir/$Tag.log" }
    $p.WaitForExit()
    if ($p.ExitCode -ne 0) {throw "FFmpeg failed. See $dir/$Tag.log"}
}
function Test-EncoderSession([string]$Tag,[string]$Code,[long]$Offset) {
    for ($retry=0;$retry -lt 20;$retry++) {
        $file=[IO.File]::Open($log.FullName,'Open','Read','ReadWrite')
        try {
            $file.Position=$offset
            $r=[IO.StreamReader]::new($file)
            try {$delta=$r.ReadToEnd()} finally {$r.Dispose()}
        } finally {$file.Dispose()}
        if ($delta -match "video to firmware 10007 session=[0-9a-f]+ 1 $code 0") {break}
        Start-Sleep -Milliseconds 250
    }
    $delta | Set-Content "$dir/$Tag-hfi.log"
    if ($retry -eq 20) {throw "No new $Tag HFI encoder session"}
}
function Test-Bitstream([string]$Codec,[string]$Out) {
    $meta=(& $Ffprobe -v error -count_frames -select_streams v:0 -show_entries stream=codec_name,width,height,nb_read_frames -of json $out | Out-String | ConvertFrom-Json).streams[0]
    if ($LASTEXITCODE -or $meta.codec_name -ne $codec -or [int]$meta.nb_read_frames -ne $Frames -or $meta.width -ne 640 -or $meta.height -ne 360) {throw "Invalid $codec bitstream"}
}
function Test-Decode([string]$Tag,[string]$Path) {
    $reference=@()
    foreach ($method in 'cpu','gpu') {
        $flags=if ($method -eq 'gpu') {'-hwaccel d3d11va -hwaccel_output_format d3d11'} else {'-hwaccel none'}
        $filter=if ($method -eq 'gpu') {'hwdownload,format=nv12'} else {'format=nv12'}
        $out="$dir/$Tag-$method.md5"
        Invoke-Codec "$Tag-$method" ('{0} -i "{1}" -map 0:v:0 -an -vf {2} -frames:v {3} -vsync 0 -f framemd5 "{4}"' -f $flags,$Path,$filter,$Frames,$out)
        $rows=@(Get-Content $out | Where-Object {$_ -match '^\s*0,.*[a-f0-9]{32}$'})
        if ($rows.Count -ne $Frames) {throw "Wrong frame count $Tag $method $($rows.Count)"}
        if ($method -eq 'cpu') {$reference=$rows;continue}
        for ($i=0;$i -lt $Frames;$i++) {if ($rows[$i] -ne $reference[$i]) {throw "NV12 or timestamp mismatch $Tag frame $i"}}
    }
    Write-Output "PASS $Tag D3D11VA NV12 $Frames frames"
}
Test-Decode 'input' $source
if ($Encode -or $RequireFfmpegMft) {
    # Normalise dimensions and timeline for both the encoder and the PSNR reference.
    $encoder=Join-Path $PSScriptRoot 'bin/encode.exe'
    $raw="$dir/input.nv12"
    Invoke-Codec 'prepare' ('-hwaccel none -i "{0}" -map 0:v:0 -an -vf scale=640:360,format=nv12 -vsync 0 -frames:v {1} -f rawvideo "{2}"' -f $source,$Frames,$raw)
    if ((Get-Item $raw).Length -ne 345600*$Frames) {throw 'Wrong NV12 input length'}
    $discoveryErrors=@()
    foreach ($codec in 'h264','hevc') {
        $out="$dir/result.$codec"
        $offset=(Get-Item $log.FullName).Length
        $proc=Start-Process -FilePath $encoder -ArgumentList ('{0} "{1}" "{2}" {3}' -f $codec,$raw,$out,$Frames) -WindowStyle Hidden -PassThru -RedirectStandardOutput "$dir/$codec.txt" -RedirectStandardError "$dir/$codec.err"
        $null=$proc.Handle # Keep the process handle for ExitCode on Windows PowerShell 5.1.
        if (!$proc.WaitForExit(60000)) { $proc.Kill(); throw "$codec timed out" }
        $proc.WaitForExit()
        if ($proc.ExitCode -ne 0) {throw "Qualcomm $codec MFT failed. See $dir/$codec.err"}
        $activation=Get-Content "$dir/$codec.txt" -Raw
        if ($activation -notmatch 'MFTEnumEx Qualcomm=1') {
            Write-Warning "$codec MFTEnumEx did not list Qualcomm. Tested the vendor CLSID directly."
            if ($RequireFfmpegMft) { $discoveryErrors+="$codec MFTEnumEx missing Qualcomm" }
        } elseif ($activation -notmatch 'IMFActivate::ActivateObject S_OK') {
            throw "Missing $codec IMFActivate::ActivateObject confirmation. Rebuild encode.exe."
        } else {
            Write-Output "PASS $codec MFTEnumEx Qualcomm + IMFActivate::ActivateObject"
        }
        $code=if ($codec -eq 'h264') {'2'} else {'2000'}
        Test-EncoderSession $codec $code $offset
        Test-Bitstream $codec $out
        Invoke-Codec "$codec-quality" ('-f rawvideo -pix_fmt nv12 -video_size 640x360 -framerate 24 -i "{0}" -r 24 -i "{1}" -lavfi "[0:v]format=yuv420p,settb=1/24,setpts=N[ref];[1:v]settb=1/24,setpts=N[v];[v][ref]psnr" -f null -' -f $raw,$out)
        if ((Get-Content "$dir/$codec-quality.log" -Raw) -notmatch 'PSNR .*average:([0-9.]+|inf)') {throw 'Missing PSNR'}
        $avg=$Matches[1]
        Write-Output "PASS $codec Qualcomm MFT + HFI 640x360 $Frames frames, PSNR $avg dB"
        Test-Decode $codec $out
        if ($RequireFfmpegMft) {
            try {
                $offset=(Get-Item $log.FullName).Length
                Invoke-Codec "$codec-ffmpeg" ('-f rawvideo -pix_fmt nv12 -video_size 640x360 -framerate 24 -i "{0}" -c:v {1}_mf -hw_encoding 1 -b:v 4M "{2}.mp4"' -f $raw,$codec,$out)
                Test-EncoderSession "$codec-ffmpeg" $code $offset
                Test-Bitstream $codec "$out.mp4"
                Write-Output "PASS $codec FFmpeg hardware MFT + HFI $Frames frames"
            } catch {
                $discoveryErrors+="$codec FFmpeg MFT failed. $($_.Exception.Message)"
            }
        }
    }
    if ($discoveryErrors.Count) {throw ($discoveryErrors -join [Environment]::NewLine)}
}
