/* Still-image trigger and Windows FlashControl, adapted from umi 98c32fb5.
 * The lamp stays under elish-torch ownership. Its bounded pulse watchdog
 * also turns it off if capture or an application stalls. */
#pragma once
#define AV_PIN_STILL 1u
#define AV_PHOTO_CAPS (KS_VideoControlFlag_ExternalTriggerEnable | KS_VideoControlFlag_Trigger)
#define AV_FLASH_CAPS (KSCAMERA_EXTENDEDPROP_FLASH_ON | KSCAMERA_EXTENDEDPROP_FLASH_AUTO)
#define AV_TORCH_PULSE CTL_CODE(FILE_DEVICE_UNKNOWN,0x805,METHOD_BUFFERED,FILE_ANY_ACCESS)
static VOID AvPhotoPublish(PAV_DEVICE_CONTEXT d)
{
    if (d->RawPhoto && d->RawSession==d->Session && d->PhotoRgb &&
        InterlockedCompareExchange(&d->PhotoState,3,3)==3) {
        RtlCopyMemory(d->PhotoRgb,d->CaptureBuffer,AV_RGB_FRAME_BYTES);
        AvPackNv12(d->PhotoRgb,d->PhotoNv12,AV_OUTPUT_WIDTH,AV_OUTPUT_HEIGHT);
        KeMemoryBarrier(); InterlockedCompareExchange(&d->PhotoState,4,3);
        InterlockedIncrement(&d->PhotoCompleted);
    }
}
static NTSTATUS AvPhotoLamp(ULONG milliseconds)
{
    UNICODE_STRING name=RTL_CONSTANT_STRING(L"\\Device\\ElishTorch");
    OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; ULONG pulse[2]={102,milliseconds};
    InitializeObjectAttributes(&oa,&name,OBJ_CASE_INSENSITIVE|OBJ_KERNEL_HANDLE,NULL,NULL);
    NTSTATUS st=ZwCreateFile(&h,GENERIC_READ|GENERIC_WRITE|SYNCHRONIZE,&oa,&io,NULL,0,
        FILE_SHARE_READ|FILE_SHARE_WRITE,FILE_OPEN,FILE_SYNCHRONOUS_IO_NONALERT,NULL,0);
    if (!NT_SUCCESS(st)) return st;
    st=ZwDeviceIoControlFile(h,NULL,NULL,NULL,&io,AV_TORCH_PULSE,pulse,sizeof pulse,NULL,0);
    ZwClose(h); return st;
}
static PAV_DEVICE_CONTEXT AvPhotoDevice(PIRP irp)
{
    PKSFILTER f=KsGetFilterFromIrp(irp); PKSDEVICE k=f ? KsFilterGetDevice(f) : NULL;
    return k ? k->Context : NULL;
}
static NTSTATUS AvFlashProperty(PIRP irp,PKSIDENTIFIER p,PVOID data)
{
    PAV_DEVICE_CONTEXT d=AvPhotoDevice(irp);
    struct { KSCAMERA_EXTENDEDPROP_HEADER h; KSCAMERA_EXTENDEDPROP_VALUE v; } *e=data;
    ULONG n=IoGetCurrentIrpStackLocation(irp)->Parameters.DeviceIoControl.OutputBufferLength;
    BOOLEAN set=(p->Flags&KSPROPERTY_TYPE_SET)!=0;
    if (!d || d->Rear!=1) return STATUS_NOT_SUPPORTED;
    irp->IoStatus.Information=sizeof(*e);
    if (!n) return set ? STATUS_BUFFER_TOO_SMALL : STATUS_BUFFER_OVERFLOW;
    if (!e || n<sizeof(*e)) return STATUS_BUFFER_TOO_SMALL;
    if (set) {
        if (e->h.Version!=1 || e->h.Size!=sizeof(*e) || e->h.PinId!=KSCAMERA_EXTENDEDPROP_FILTERSCOPE ||
            (e->h.Flags!=0 && e->h.Flags!=KSCAMERA_EXTENDEDPROP_FLASH_ON && e->h.Flags!=KSCAMERA_EXTENDEDPROP_FLASH_AUTO))
            return STATUS_INVALID_PARAMETER;
        InterlockedExchange(&d->FlashMode,(LONG)e->h.Flags);
    } else {
        RtlZeroMemory(e,sizeof(*e)); e->h.Version=1; e->h.Size=sizeof(*e);
        e->h.PinId=KSCAMERA_EXTENDEDPROP_FILTERSCOPE; e->h.Flags=d->FlashMode; e->h.Capability=AV_FLASH_CAPS;
    }
    return STATUS_SUCCESS;
}
static NTSTATUS AvPhotoCaps(PIRP irp,PKSIDENTIFIER p,PVOID data)
{
    const KSPROPERTY_VIDEOCONTROL_CAPS_S *in=(const void *)p;
    KSPROPERTY_VIDEOCONTROL_CAPS_S *out=data;
    if (in->StreamIndex>AV_PIN_STILL) return STATUS_INVALID_PARAMETER;
    out->StreamIndex=in->StreamIndex; out->VideoControlCaps=in->StreamIndex==AV_PIN_STILL ? AV_PHOTO_CAPS : 0;
    irp->IoStatus.Information=sizeof(*out); return STATUS_SUCCESS;
}
static NTSTATUS AvPhotoMode(PIRP irp,PKSIDENTIFIER p,PVOID data)
{
    const KSPROPERTY_VIDEOCONTROL_MODE_S *in=(const void *)p;
    KSPROPERTY_VIDEOCONTROL_MODE_S *out=data; PAV_DEVICE_CONTEXT d=AvPhotoDevice(irp);
    if (!d || in->StreamIndex>AV_PIN_STILL) return STATUS_INVALID_PARAMETER;
    if (p->Flags&KSPROPERTY_TYPE_SET) {
        if (in->StreamIndex!=AV_PIN_STILL || (in->Mode&~AV_PHOTO_CAPS)) return STATUS_INVALID_PARAMETER;
        if (in->Mode&KS_VideoControlFlag_Trigger) {
            if (!d->StillRunning || !d->PhotoRgb) return STATUS_INVALID_DEVICE_STATE;
            if (InterlockedCompareExchange(&d->PhotoState,1,0)) return STATUS_DEVICE_BUSY;
            InterlockedIncrement(&d->PhotoTriggers);
        }
    } else {
        out->StreamIndex=in->StreamIndex; out->Mode=0; irp->IoStatus.Information=sizeof(*out);
    }
    return STATUS_SUCCESS;
}
static const GUID AvVideoControl={STATIC_PROPSETID_VIDCAP_VIDEOCONTROL};
static const KSPROPERTY_ITEM AvPhotoItems[]={
    {KSPROPERTY_VIDEOCONTROL_CAPS,AvPhotoCaps,sizeof(KSPROPERTY_VIDEOCONTROL_CAPS_S),sizeof(KSPROPERTY_VIDEOCONTROL_CAPS_S)},
    {KSPROPERTY_VIDEOCONTROL_MODE,AvPhotoMode,sizeof(KSPROPERTY_VIDEOCONTROL_MODE_S),sizeof(KSPROPERTY_VIDEOCONTROL_MODE_S),AvPhotoMode}
};
