param(
    [int]$Frames = 0,
    [switch]$ChipId,
    [switch]$Rear,
    [switch]$Depth,
    [Alias('ModeProbe')][switch]$ElishProbe,
    [switch]$Clocks,
    [switch]$RxProbe,
    [switch]$ClocksIfe1,
    [switch]$CaptureClocksIfe1,
    [switch]$RxIfe1,
    [switch]$Ife1,
    [switch]$MapProbe,
    [switch]$InspectStreams,
    [string]$RawPath = "elish-ov8856.raw10"
)
$ErrorActionPreference = 'Stop'
if ($Frames -lt 0 -or $Frames -gt 1) { throw 'Use -Frames 1 for one controlled capture.' }
if ($Depth -and $Rear) {throw "Select one camera"}
if (($Rear -or $Depth) -and ($Clocks -or $RxProbe -or $MapProbe -or $InspectStreams -or $ClocksIfe1 -or $CaptureClocksIfe1)) {throw 'Unsupported rear camera test.'}
if (($Rear -or $Depth) -and $Frames) {
    $Ife1=$true
    if (!$PSBoundParameters.ContainsKey('RawPath')) { $RawPath=if ($Depth) {'elish-hi556.raw10'} else {'elish-ov13b10.raw10'} }
}
$sensor=if ($Depth) {'Hi556'} elseif ($Rear) {'OV13B10'} else {'OV8856'}
if ($Ife1 -and $Frames -ne 1) { throw 'Use -Ife1 with -Frames 1.' }
$modes = @($ChipId,$ElishProbe,$Clocks,$RxProbe,$ClocksIfe1,$CaptureClocksIfe1,$RxIfe1,$MapProbe,$InspectStreams,($Frames -eq 1)) | Where-Object { $_ }
if (@($modes).Count -gt 1) { throw 'Select one test per request.' }
if (-not ('ElishCameraTest' -as [type])) {
Add-Type @"
using System;
using System.ComponentModel;
using Microsoft.Win32.SafeHandles;
using System.Runtime.InteropServices;
public class ElishCameraTest {
    [DllImport("kernel32", SetLastError=true)] static extern SafeFileHandle CreateFile(string path, uint access, uint share, IntPtr sa, int mode, int flags, IntPtr template);
    [DllImport("kernel32", SetLastError=true)] static extern bool DeviceIoControl(SafeFileHandle h, uint code, byte[] input, int size, byte[] output, int len, out int done, IntPtr ov);
    public static SafeFileHandle Open() {
        var h = CreateFile(@"\\.\ElishCam", 0xc0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero);
        if(h.IsInvalid) throw new Win32Exception();
        return h;
    }
    public static int Call(SafeFileHandle h, uint fn, byte[] input, byte[] output) {
        int done;
        if (!DeviceIoControl(h, 0x8c05e000u + (fn << 2) + (fn == 3 || fn == 13 || fn == 19 || fn == 24 ? 2u : 0u), input, input==null?0:input.Length, output, output==null?0:output.Length, out done, IntPtr.Zero)) throw new Win32Exception();
        return done;
    }
}
"@
}
$h = [ElishCameraTest]::Open()
$probeError = $null
try {
    if ($Frames -eq 1) {
        try {
            if ($Depth) { $width=2592; $height=1944; $stride=3248 } elseif ($Rear) { $width=2104; $height=1560; $stride=2640 } else { $width=1632; $height=1224; $stride=2048 }
            $data = New-Object byte[] (64 + $stride * $height)
            $function = if ($Depth) {24} elseif ($Rear) {19} elseif ($Ife1) { 13 } else { 3 }
            $done = [ElishCameraTest]::Call($h,$function,$null,$data)
            if ($done -ne $data.Length -or [BitConverter]::ToUInt32($data,0) -ne 1 -or
                    [BitConverter]::ToUInt32($data,8) -ne $width -or [BitConverter]::ToUInt32($data,12) -ne $height -or
                    [BitConverter]::ToUInt32($data,16) -ne $stride -or [BitConverter]::ToUInt32($data,20) -ne ($done - 64)) {
                throw "Invalid frame header or transfer size $done"
            }
            $target = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($RawPath)
            [IO.File]::WriteAllBytes($target,$data)
            Write-Output "PASS one $sensor RAW10 frame to $target"
        } catch { $probeError = $_.Exception.GetBaseException(); Write-Warning $probeError.Message }
    } elseif ($modes) {
        try {
            $function = if ($ChipId) { 6 } elseif ($Clocks) { 7 } elseif ($RxProbe) { 8 } elseif ($MapProbe) { 9 } elseif ($InspectStreams) { 10 } elseif ($ClocksIfe1) { 11 } elseif ($RxIfe1) { 12 } elseif ($CaptureClocksIfe1) { 14 } else { 0 }
            if ($Depth) { $function=if ($ChipId) {21} elseif ($RxIfe1) {23} else {22} }
            if ($Rear) { $function=if ($ChipId) {16} elseif ($RxIfe1) {18} else {17} }
            [void][ElishCameraTest]::Call($h,$function,$null,$null)
            if ($Depth -and $ChipId) {Write-Output 'PASS Hi556 chip ID 0x0556 and power release'}
            elseif ($Rear -and $ChipId) {Write-Output 'PASS OV13B10 chip ID 0x560D42 and power release'}
            elseif ($ChipId) { Write-Output 'PASS OV8856 chip ID 0x00885A and power release' }
            elseif ($Clocks) { Write-Output 'PASS CAMSS clocks and release' }
            elseif ($RxProbe) { Write-Output 'PASS CSI-2 receiver, no DMA' }
            elseif ($ClocksIfe1) { Write-Output 'PASS IFE1 power, clocks and release' }
            elseif ($CaptureClocksIfe1) { Write-Output 'PASS IFE1 capture clocks and release, no DMA' }
            elseif ($RxIfe1) { Write-Output 'PASS CSID1 and IFE1 reset and CSI-2 receiver, no DMA' }
            elseif ($MapProbe) { Write-Output 'PASS camera mapping and release' }
            elseif ($InspectStreams) { Write-Output 'PASS camera SMMU stream inspection' }
            else { Write-Output "PASS $sensor chip ID, preview register readback and power release" }
        } catch {
            $probeError = $_.Exception.GetBaseException()
            if ($probeError -is [ComponentModel.Win32Exception]) {
                Write-Warning ("${sensor} probe failed (Win32={0}): {1}" -f $probeError.NativeErrorCode, $probeError.Message)
            } else {
                Write-Warning $probeError.Message
            }
        }
    }
    $log = New-Object byte[] 16384
    $n = [ElishCameraTest]::Call($h,5,$null,$log)
    [Text.Encoding]::ASCII.GetString($log,0,$n)
} finally { $h.Dispose() }
if ($probeError) { throw $probeError }
