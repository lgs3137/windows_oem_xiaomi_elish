# Read-only runtime validation. Release packages require the current elish UEFI.
[CmdletBinding()]
param([switch]$RequireCore)
$ErrorActionPreference = 'Stop'
if (-not ('Elish.TrEEProbe' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
namespace Elish {
    public static class TrEEProbe {
        [DllImport("cfgmgr32.dll", CharSet=CharSet.Unicode)]
        static extern uint CM_Get_Device_Interface_List_SizeW(out uint n, ref Guid cls, string id, uint flags);
        [DllImport("cfgmgr32.dll", CharSet=CharSet.Unicode)]
        static extern uint CM_Get_Device_Interface_ListW(ref Guid cls, string id, [Out] char[] buffer, uint n, uint flags);
        public static string[] Present(string name) {
            Guid cls = new Guid(name);
            for (int i=0; i<3; ++i) {
                uint n;
                uint cr=CM_Get_Device_Interface_List_SizeW(out n,ref cls,null,0);
                if (cr!=0) throw new InvalidOperationException("CM interface size " + cr);
                if (n<=1) return new string[0];
                char[] b=new char[n];
                cr=CM_Get_Device_Interface_ListW(ref cls,null,b,n,0);
                if (cr==0) return new string(b).Split(new char[]{'\0'},StringSplitOptions.RemoveEmptyEntries);
                if (cr!=26) throw new InvalidOperationException("CM interface list " + cr);
            }
            throw new InvalidOperationException("Device interfaces changed during enumeration");
        }
    }
}
'@
}
$devices = @(Get-PnpDevice -PresentOnly | Where-Object {
    $_.InstanceId -match '^ACPI\\(QCOM(2576|250B|24A5|253A|2519|2535|25A4|25A5|FFEC)|PNP0A08)\\|^PCI\\VEN_17CB&DEV_(010B|1101)|^\{4E815EE1-20F8-41EF-8CFF-3C283F02D722\}\\'
} | ForEach-Object {
    $id = $_.InstanceId
    $p = Get-ItemProperty -LiteralPath ('HKLM:\SYSTEM\CurrentControlSet\Enum\' + $id)
    $problem = Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_ProblemCode
    $deps = Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_DependencyProviders
    [pscustomobject]@{ Id=$id; Service=$p.Service; Problem=$problem.Data; Status=$_.Status; Providers=$deps.Data }
})
$groups = [ordered]@{
    Rpmb='27447C21-BCC3-4D07-A05B-A3395BB4EEE7'
    TzApps='1CFE8948-E8FE-43B4-A5C5-DB9802278947'
    PassThrough='AE865C08-4A07-404D-BE51-D9A0465E23E5'
    MemSharing='EB3C7242-1B1A-4D51-AB55-F268F018F860'
    WinSecApp='16A1AB50-7413-4875-893D-2E5AA0B79888'
    Hdcp1='D08CBE90-96EA-4031-9EBD-DA11FC8A8319'
    Hdcp2p2='F5AEA618-0649-49F4-81EF-F2E0F9EAFFCC'
    PlayReady='F4637010-03C3-42CD-B932-B48ADF3A6A54'
}
$interfaces = [ordered]@{}
foreach ($name in $groups.Keys) {
    $interfaces[$name] = @([Elish.TrEEProbe]::Present($groups[$name]))
}
$drivers = @(Get-CimInstance Win32_SystemDriver | Where-Object {
    $_.Name -in 'WindowsTrustedRT','WindowsTrustedRTProxy','qcscm','storufs','fastfat','QcTrEE_i','QcTrEE'
} | Select-Object Name,State,StartMode)
if ($RequireCore) {
    if ($interfaces.Rpmb.Count -ne 1 -or $interfaces.TzApps.Count -ne 1) {throw 'RPMB or TzApps interface is unavailable'}
    $tree=@($devices | Where-Object Id -eq 'ACPI\QCOM2576\0')
    $key='HKLM:/SYSTEM/CurrentControlSet/Services/QcTrEE'
    $services=@(Get-ChildItem "$key/Parameters/SecureServices")
    if ($tree.Count -ne 1 -or $tree[0].Service -ne 'QcTrEE' -or $tree[0].Problem -ne 0 -or
        (Get-ItemProperty $key).Start -ne 3 -or (Get-Service QcTrEE).Status -ne 'Running' -or
        $services.Count -ne 2 -or $interfaces.MemSharing.Count -ne 1 -or $interfaces.PassThrough.Count -ne 1) {
        throw 'TrEE Core is not ready. Check both child devices and reboot before a video trial.'
    }
    foreach ($name in 'PassThrough','MemSharing') {
        $guid='{'+$groups[$name]+'}'
        $child=@($devices | Where-Object { $_.Id -like ('{4E815EE1-20F8-41EF-8CFF-3C283F02D722}\'+$guid+'\*') })
        if ($child.Count -ne 1 -or $child[0].Problem -ne 0 -or (Get-ItemProperty "$key/Parameters/SecureServices/$guid").Enabled -ne 1) {throw "Missing $name device"}
    }
}
[pscustomobject]@{
    Boot=(Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToString('s')
    Devices=$devices
    Drivers=$drivers
    PresentInterfaces=$interfaces
} | ConvertTo-Json -Depth 5
