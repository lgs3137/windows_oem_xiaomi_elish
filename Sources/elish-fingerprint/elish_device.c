/* SPDX-License-Identifier: Apache-2.0 */
/* Native WBDI front end. QTEE owns sensor SPI and biometric algorithms. */
#include <ntifs.h>
#include <wdf.h>
#include <bcrypt.h>
#include <ntstrsafe.h>
#include "elish_auth.h"
#include "elish_board.h"
#include "elish_storage_wire.h"
#define POOL 'dFpE'
#define WINDOWS_GROUP 0xe1158250u
#define RECORD_MAGIC 0x50464745u
/* Temporary opt-in ETW timing: no images, IDs, templates or auth material. */
static REGHANDLE g_PowerTrace;
static const GUID PowerTraceProvider={0xe1158250,0x0102,0x454e,{0x89,0x47,0xc6,0x31,0x0b,0x61,0x01,0x17}};
static VOID PowerTrace(PCWSTR stage,NTSTATUS status)
{
    WCHAR message[192];
    if(!g_PowerTrace)return;
    if(NT_SUCCESS(RtlStringCchPrintfW(message,RTL_NUMBER_OF(message),L"t=%llu stage=%s status=%08x",
        KeQueryInterruptTime()/10000,stage,(ULONG)status)))
        (VOID)EtwWriteString(g_PowerTrace,4,1,NULL,message);
}
static VOID DriverCleanup(WDFOBJECT object)
{
    UNREFERENCED_PARAMETER(object);
    if(g_PowerTrace){EtwUnregister(g_PowerTrace);g_PowerTrace=0;}
}
static const GUID Reader={0xe2b5183a,0x99ea,0x4cc3,{0xad,0x6b,0x80,0xca,0x8d,0x71,0x5b,0x80}};
typedef struct {ULONG Magic,Version,Vendor,Group,Finger;} RECORD;
typedef struct {
    WDFDEVICE Device;WDFWORKITEM Work,PowerWork;WDFWAITLOCK Lock;WDFREQUEST Capture;
    ELISH_GOODIX Goodix;ELISH_FPC Fpc;ELISH_FP_BOARD Board;
    volatile LONG Cancel;KEVENT CancelSeen;
    volatile LONG DisplayOff;KEVENT DisplayReady;PVOID DisplayRegistration;
    ULONG Vendor,Remaining,Matched,Finger,Reject;
    BOOLEAN Ready,Enrolling,Complete,Authorized,HasCapture,SessionInitialized,AuthInitialized;
    PUCHAR PendingDatabase;ULONG PendingBytes,PendingFinger;
    PFILE_OBJECT EnrollmentOwner;
    ELISH_FP_CAPTURE_TOKEN Token;
} ELISH_DEVICE_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(ELISH_DEVICE_CONTEXT,Context)
EVT_WDF_DRIVER_DEVICE_ADD Add;
EVT_WDF_DEVICE_D0_ENTRY D0Entry;
EVT_WDF_DEVICE_D0_EXIT D0Exit;
EVT_WDF_OBJECT_CONTEXT_CLEANUP DeviceCleanup;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL Control;
EVT_WDF_IO_QUEUE_IO_STOP Stop;
EVT_WDF_REQUEST_CANCEL Cancel;
EVT_WDF_WORKITEM CaptureWork;
EVT_WDF_WORKITEM DisplayWork;
EVT_WDF_FILE_CLEANUP FileCleanup;
DRIVER_INITIALIZE DriverEntry;
static VOID Delay(ULONG milliseconds) {LARGE_INTEGER t;t.QuadPart=-(LONGLONG)milliseconds*10000;KeDelayExecutionThread(KernelMode,FALSE,&t);}
static PVOID Sensor(ELISH_DEVICE_CONTEXT* c) {return c->Vendor==1?(PVOID)&c->Goodix:(PVOID)&c->Fpc;}
static BOOLEAN SystemCaller(WDFREQUEST request)
{
    PEPROCESS process;PACCESS_TOKEN token;PTOKEN_USER user=NULL;NTSTATUS status;BOOLEAN result=FALSE;
    if(WdfRequestGetRequestorMode(request)==KernelMode)return TRUE;
    process=IoGetRequestorProcess(WdfRequestWdmGetIrp(request));if(!process)return FALSE;
    token=PsReferencePrimaryToken(process);status=SeQueryInformationToken(token,TokenUser,(PVOID*)&user);
    if(NT_SUCCESS(status)){result=RtlEqualSid(user->User.Sid,SeExports->SeLocalSystemSid);ExFreePool(user);}
    PsDereferencePrimaryToken(token);return result;
}
static VOID ClearPending(ELISH_DEVICE_CONTEXT* c)
{
    if(c->PendingDatabase){ElishFpcFreeDatabase(c->PendingDatabase,c->PendingBytes);c->PendingDatabase=NULL;}
    c->PendingBytes=0;c->PendingFinger=0;
}
static NTSTATUS CloseSession(ELISH_DEVICE_CONTEXT* c)
{
    NTSTATUS status=STATUS_SUCCESS;
    if(c->SessionInitialized) {
        status=c->Vendor==1?ElishGoodixClose(&c->Goodix):ElishFpcClose(&c->Fpc);
        if(NT_SUCCESS(status))c->SessionInitialized=FALSE;
    }
    if(NT_SUCCESS(status))status=ElishBoardClose(&c->Board);
    c->Ready=FALSE;return status;
}
static NTSTATUS Abort(ELISH_DEVICE_CONTEXT* c)
{
    NTSTATUS status=STATUS_SUCCESS;
    if(c->Ready && c->Vendor==1 && (c->Enrolling||c->Goodix.Authenticating||c->Goodix.Challenge))status=ElishGoodixCancel(&c->Goodix);
    else if(c->Ready && c->Vendor==2 && (c->Enrolling||c->Fpc.Challenge||c->Fpc.Authorized))status=CloseSession(c);
    if(NT_SUCCESS(status)){
        c->Enrolling=FALSE;c->Complete=FALSE;c->Authorized=FALSE;c->EnrollmentOwner=NULL;c->HasCapture=FALSE;
        ClearPending(c);
    }
    return status;
}
static NTSTATUS StartSensor(ELISH_DEVICE_CONTEXT* c)
{
    UNICODE_STRING directory;NTSTATUS status;PUCHAR information=NULL;
    if(c->Ready)return STATUS_SUCCESS;
    PowerTrace(L"start.enter",STATUS_SUCCESS);
    if(c->Board.File)return STATUS_DEVICE_BUSY;
    /* Keymaster owns boot-scoped authentication state. Finish its native
     * startup once, before loading either fingerprint TA, and keep that
     * agreement across sensor reset/sleep. First-request retries remain
     * possible if TrEE/RPMB is not ready. This path holds the device lock. */
    if(!c->AuthInitialized) {
        status=ElishAuthInitialize();
        PowerTrace(L"start.auth",status);
        if(!NT_SUCCESS(status))return status;
        c->AuthInitialized=TRUE;
    }
    RtlInitUnicodeString(&directory,L"\\SystemRoot\\System32\\drivers\\elish-fingerprint");
    status=ElishBoardOpen(&c->Board,c->Vendor);PowerTrace(L"start.board",status);if(!NT_SUCCESS(status))return status;
    Delay(500);c->SessionInitialized=TRUE;
    if(c->Vendor==1) {
        status=ElishGoodixOpen(&c->Goodix,&directory);
        PowerTrace(L"start.ta.open",status);
        if(NT_SUCCESS(status))status=ElishAuthBindGoodix(&c->Goodix);
        PowerTrace(L"start.ta.bind",status);
        if(NT_SUCCESS(status)) {
            information=ExAllocatePool2(POOL_FLAG_NON_PAGED,ELISH_GOODIX_INFORMATION_BYTES,POOL);
            status=information?ElishGoodixInitialize(&c->Goodix,information):STATUS_INSUFFICIENT_RESOURCES;
            PowerTrace(L"start.ta.init",status);
            if(NT_SUCCESS(status))status=ElishGoodixSetGroup(&c->Goodix,WINDOWS_GROUP);
        }
    } else {
        status=ElishFpcOpen(&c->Fpc,&directory);
        if(NT_SUCCESS(status))status=ElishFpcInitializeSensor(&c->Fpc);
        if(NT_SUCCESS(status))status=ElishFpcInitializeBiometric(&c->Fpc,WINDOWS_GROUP);
        if(NT_SUCCESS(status))status=ElishAuthBindFpc(&c->Fpc);
    }
    if(information){RtlSecureZeroMemory(information,ELISH_GOODIX_INFORMATION_BYTES);ExFreePoolWithTag(information,POOL);}
    if(!NT_SUCCESS(status)) {
        (VOID)CloseSession(c);
    } else {
        c->Ready=TRUE;
    }
    PowerTrace(L"start.exit",status);return status;
}
static NTSTATUS ShutdownSensor(ELISH_DEVICE_CONTEXT* c)
{
    NTSTATUS status=STATUS_SUCCESS;
    BOOLEAN trace=c->Ready||c->SessionInitialized||c->Board.File;
    if(trace)PowerTrace(L"shutdown.enter",status);
    c->HasCapture=FALSE;
    if(c->Ready)status=Abort(c);
    if(NT_SUCCESS(status))status=CloseSession(c);
    ClearPending(c);c->Ready=FALSE;if(trace)PowerTrace(L"shutdown.exit",status);return status;
}
static const GUID DisplaySetting={0x6fe69556,0x704a,0x47a0,{0x8f,0x24,0xc2,0x8d,0x93,0x6f,0xda,0x47}};
VOID DisplayWork(WDFWORKITEM item)
{
    ELISH_DEVICE_CONTEXT* c=Context(WdfWorkItemGetParentObject(item));
    LONGLONG timeout=0;
    /* A capture may already have completed/cancelled before display-off.
     * Close its leftover session even when no new capture is submitted.
     * An active capture closes its own session before parking under Lock. */
    /* Never occupy another worker while a capture is parked with Lock.
     * Active capture handles off itself; other Control paths close at unlock. */
    if(WdfWaitLockAcquire(c->Lock,&timeout)!=STATUS_SUCCESS)return;
    if(c->DisplayOff)(VOID)ShutdownSensor(c);
    WdfWaitLockRelease(c->Lock);
}
static NTSTATUS DisplayChanged(LPCGUID setting,PVOID value,ULONG bytes,PVOID context)
{
    ELISH_DEVICE_CONTEXT* c=context;UNREFERENCED_PARAMETER(setting);
    if(value&&bytes==sizeof(ULONG)){
        PowerTrace(*(ULONG*)value==0?L"display.off":L"display.on",STATUS_SUCCESS);
        if(*(ULONG*)value==0){InterlockedExchange(&c->DisplayOff,1);KeClearEvent(&c->DisplayReady);}
        else {InterlockedExchange(&c->DisplayOff,0);KeSetEvent(&c->DisplayReady,IO_NO_INCREMENT,FALSE);}
        if(c->DisplayOff)WdfWorkItemEnqueue(c->PowerWork);
    }
    return STATUS_SUCCESS;
}
VOID DeviceCleanup(WDFOBJECT object)
{
    ELISH_DEVICE_CONTEXT* c=Context(object);
    if(c->DisplayRegistration){PoUnregisterPowerSettingCallback(c->DisplayRegistration);c->DisplayRegistration=NULL;}
}
NTSTATUS D0Entry(WDFDEVICE device,WDF_POWER_DEVICE_STATE previous)
{
    PowerTrace(L"power.d0.enter",(NTSTATUS)previous);
    ELISH_DEVICE_CONTEXT* c=Context(device);UNREFERENCED_PARAMETER(previous);InterlockedExchange(&c->Cancel,0);
    /* Root enumeration/resume can precede PEP, TrEE and its RPMB dependency.
     * Do not open other device stacks or send synchronous TA requests from
     * this PnP/power callback. Status/reset, gallery, authorization and capture
     * already initialize under the device lock on their first request.
     * D0Exit closes the previous session before the next D0Entry. */
    return STATUS_SUCCESS;
}
NTSTATUS D0Exit(WDFDEVICE device,WDF_POWER_DEVICE_STATE target)
{
    PowerTrace(L"power.d0.exit",(NTSTATUS)target);
    ELISH_DEVICE_CONTEXT* c=Context(device);UNREFERENCED_PARAMETER(target);InterlockedExchange(&c->Cancel,1);
    KeSetEvent(&c->CancelSeen,IO_NO_INCREMENT,FALSE);
    WdfWorkItemFlush(c->Work);WdfWorkItemFlush(c->PowerWork);WdfWaitLockAcquire(c->Lock,NULL);
    NTSTATUS status=ShutdownSensor(c);WdfWaitLockRelease(c->Lock);return status;
}
VOID Stop(WDFQUEUE queue,WDFREQUEST request,ULONG flags)
{
    PowerTrace(L"queue.stop",(NTSTATUS)flags);
    ELISH_DEVICE_CONTEXT* c=Context(WdfIoQueueGetDevice(queue));
    UNREFERENCED_PARAMETER(request);UNREFERENCED_PARAMETER(flags);InterlockedExchange(&c->Cancel,1);KeSetEvent(&c->CancelSeen,IO_NO_INCREMENT,FALSE);
}
VOID Cancel(WDFREQUEST request)
{
    PowerTrace(L"capture.cancel",STATUS_CANCELLED);
    ELISH_DEVICE_CONTEXT* c=Context(WdfIoQueueGetDevice(WdfRequestGetIoQueue(request)));
    InterlockedExchange(&c->Cancel,1);KeSetEvent(&c->CancelSeen,IO_NO_INCREMENT,FALSE);
}
VOID FileCleanup(WDFFILEOBJECT file)
{
    PowerTrace(L"file.cleanup",STATUS_SUCCESS);
    ELISH_DEVICE_CONTEXT* c=Context(WdfFileObjectGetDevice(file));InterlockedExchange(&c->Cancel,1);KeSetEvent(&c->CancelSeen,IO_NO_INCREMENT,FALSE);WdfWorkItemFlush(c->Work);
    WdfWaitLockAcquire(c->Lock,NULL);
    if(c->EnrollmentOwner==WdfFileObjectWdmGetFileObject(file))(VOID)Abort(c);
    WdfWaitLockRelease(c->Lock);
}
static ULONG Reject(ULONG status)
{
    switch(status){case 1094:return WINBIO_FP_TOO_FAST;case 1117:return WINBIO_FP_TOO_SLOW;case 1011:case 1060:return WINBIO_FP_TOO_SHORT;default:return WINBIO_FP_POOR_QUALITY;}
}
static NTSTATUS CaptureSensor(ELISH_DEVICE_CONTEXT* c)
{
    NTSTATUS status;ULONG events=0,drain=0,traceIrq=2,traceEdges=0,traceEvents=0,traceSlow=0;
    ULONGLONG nextProbe=0,callStart;
    c->Matched=0;c->Finger=0;c->Reject=0;c->HasCapture=FALSE;
    if(c->Vendor==1) {
        if(!c->Enrolling){status=ElishGoodixAuthenticate(&c->Goodix);if(!NT_SUCCESS(status))return status;}
    } else {status=ElishFpcArm(&c->Fpc,!c->Fpc.NeedLift);if(!NT_SUCCESS(status))return status;}
    PowerTrace(L"capture.armed",STATUS_SUCCESS);
    /* WBDI capture stays pending until a sample or cancellation, not a
     * wall-clock timeout while the user is away from the lock screen. */
    for(;;) {
        if(InterlockedCompareExchange(&c->Cancel,0,0))return STATUS_CANCELLED;
        if(c->DisplayOff){
            PVOID waits[2]={&c->DisplayReady,&c->CancelSeen};
            BOOLEAN enrolling=c->Enrolling;
            /* Enrollment must be explicitly restarted by WBF; never resume
             * an old enrollment authorization after closing its session. */
            status=ShutdownSensor(c);if(!NT_SUCCESS(status))return status;
            if(enrolling)return STATUS_CANCELLED;
            while(c->DisplayOff&&!InterlockedCompareExchange(&c->Cancel,0,0))
                KeWaitForMultipleObjects(2,waits,WaitAny,Executive,KernelMode,FALSE,NULL,NULL);
            if(InterlockedCompareExchange(&c->Cancel,0,0))return STATUS_CANCELLED;
            PowerTrace(L"capture.resume",STATUS_SUCCESS);
            status=StartSensor(c);if(!NT_SUCCESS(status))return status;
            status=c->Vendor==1?ElishGoodixAuthenticate(&c->Goodix):ElishFpcArm(&c->Fpc,!c->Fpc.NeedLift);
            if(!NT_SUCCESS(status))return status;
            nextProbe=0;events=drain=0;traceIrq=2;traceEdges=traceEvents=traceSlow=0;
            continue;
        }
        callStart=KeQueryInterruptTime();
        status=ElishBoardCall(&c->Board,(ULONG)ELISH_FP_BOARD_IRQ);
        if(KeQueryInterruptTime()-callStart>2000000ull&&traceSlow++<8)
            PowerTrace(L"capture.board.slow.ms",(NTSTATUS)((KeQueryInterruptTime()-callStart)/10000));
        if(!NT_SUCCESS(status))return status;
        if(traceIrq!=c->Board.State.Irq){
            traceIrq=c->Board.State.Irq;
            if(traceEdges++<32)PowerTrace(L"capture.irq.level",(NTSTATUS)traceIrq);
        }
        /* GPIO level polling can miss a pulse between scheduler wakeups.
         * Also probe Goodix's empty queue at most every 100 ms, only while
         * an active capture owns the device. Cancellation stays bounded. */
        if(!c->Board.State.Irq&&!(c->Vendor==1?c->Goodix.QueuePending:drain)&&
           (c->Vendor!=1||KeQueryInterruptTime()<nextProbe)){Delay(10);continue;}
        if(c->Vendor==1) {
            struct goodix_qsee_irq_result event;BOOLEAN matched=FALSE;
            callStart=KeQueryInterruptTime();
            status=ElishGoodixHandleIrq(&c->Goodix,&event,&matched);
            if(KeQueryInterruptTime()-callStart>2000000ull&&traceSlow++<8)
                PowerTrace(L"capture.ta.slow.ms",(NTSTATUS)((KeQueryInterruptTime()-callStart)/10000));
            if(event.mask&&traceEvents++<32)PowerTrace(L"capture.event.mask",(NTSTATUS)event.mask);
            nextProbe=KeQueryInterruptTime()+1000000ull;

            if(status==STATUS_DEVICE_PROTOCOL_ERROR && c->Goodix.LastStatus!=GOODIX_QSEE_TA_DEAD) {
                if((c->Goodix.LastStatus==GOODIX_QSEE_MATCH_FAIL_AND_RETRY||c->Goodix.LastStatus==GOODIX_QSEE_FINGER_NOT_EXIST)&&!c->Enrolling)return STATUS_SUCCESS;
                c->Reject=c->Goodix.LastStatus==GOODIX_QSEE_DUPLICATE_FINGER?GOODIX_QSEE_DUPLICATE_FINGER:Reject(c->Goodix.LastStatus);return STATUS_SUCCESS;
            }
            if(!NT_SUCCESS(status))return status;
            if(matched){c->Matched=1;c->Finger=event.finger_id;return STATUS_SUCCESS;}
            if(event.mask&((1u<<7)|(1u<<10))) {
                if(c->Enrolling){c->Remaining=event.samples_remaining;c->Complete=!c->Remaining;c->Finger=event.finger_id;return STATUS_SUCCESS;}
                if(event.status)c->Reject=Reject(event.status);return STATUS_SUCCESS;
            }
            /* An edge can queue several TA messages. Reading one message
             * deasserts GPIO23; drain the TA queue to mask=0 independently
             * of the physical line before waiting for another edge. */
            if(!event.mask){drain=0;events=0;}
            else if(++drain>=12){Delay(10);drain=0;}
        } else {
            BOOLEAN ready=FALSE;
            status=ElishFpcCheckIrq(&c->Fpc,!c->Fpc.NeedLift,&ready);if(!NT_SUCCESS(status))return status;
            if(!ready)events=0;
            if(ready&&!c->Fpc.NeedLift){
                ULONG detail;status=ElishFpcCapture(&c->Fpc,&detail);if(NT_SUCCESS(status))c->Reject=detail;return status;
            }
            if(ready)c->Fpc.NeedLift=FALSE;
            status=ElishFpcArm(&c->Fpc,!c->Fpc.NeedLift);if(!NT_SUCCESS(status))return status;
            Delay(10);
        }
        if(++events>10000)return STATUS_DEVICE_PROTOCOL_ERROR;
    }
}
VOID CaptureWork(WDFWORKITEM item)
{
    ELISH_DEVICE_CONTEXT* c=Context(WdfWorkItemGetParentObject(item));WDFREQUEST request=c->Capture;
    ELISH_WINBIO_CAPTURE_DATA* output;ELISH_FP_CAPTURE_BIR* bir;SIZE_T required=20+sizeof(*bir);NTSTATUS status,unmark;
    PowerTrace(L"capture.worker",STATUS_SUCCESS);
    WdfWaitLockAcquire(c->Lock,NULL);
    status=STATUS_SUCCESS;
    if(c->DisplayOff){
        BOOLEAN enrolling=c->Enrolling;
        status=ShutdownSensor(c);
        if(NT_SUCCESS(status)&&enrolling)status=STATUS_CANCELLED;
    }
    while(NT_SUCCESS(status)&&c->DisplayOff&&!InterlockedCompareExchange(&c->Cancel,0,0)){
        PVOID waits[2]={&c->DisplayReady,&c->CancelSeen};
        KeWaitForMultipleObjects(2,waits,WaitAny,Executive,KernelMode,FALSE,NULL,NULL);
    }
    if(NT_SUCCESS(status))status=InterlockedCompareExchange(&c->Cancel,0,0)?STATUS_CANCELLED:StartSensor(c);
    PowerTrace(L"capture.started",status);
    if(NT_SUCCESS(status))status=CaptureSensor(c);
    PowerTrace(L"capture.result",status);
    if(NT_SUCCESS(status)) {
        status=WdfRequestRetrieveOutputBuffer(request,required,(PVOID*)&output,NULL);
        if(NT_SUCCESS(status)) {
        RtlZeroMemory(output,required);output->PayloadSize=(ULONG)required;
            output->SensorStatus=c->Reject?WINBIO_SENSOR_REJECT:WINBIO_SENSOR_ACCEPT;
            output->WinBioHresult=c->Reject==GOODIX_QSEE_DUPLICATE_FINGER?ELISH_WINBIO_E_DUPLICATE_ENROLLMENT:
                c->Reject?ELISH_WINBIO_E_BAD_CAPTURE:ELISH_S_OK;
            output->RejectDetail=c->Reject==GOODIX_QSEE_DUPLICATE_FINGER?0:c->Reject;
            /* A rejected acquisition carries no usable capture token. In
             * particular, preserve the TA's duplicate-enrollment HRESULT
             * before WBF decides whether to call the engine at all. */
            if(!c->Reject) {
            output->CaptureDataSize=sizeof(*bir);bir=(PVOID)output->CaptureDataBytes;
            bir->Bir.HeaderBlock.Offset=FIELD_OFFSET(ELISH_FP_CAPTURE_BIR,Header);bir->Bir.HeaderBlock.Size=sizeof(bir->Header);
            bir->Bir.StandardDataBlock.Offset=FIELD_OFFSET(ELISH_FP_CAPTURE_BIR,Token);bir->Bir.StandardDataBlock.Size=sizeof(bir->Token);
            bir->Header.ValidFields=WINBIO_BIR_FIELD_BIOMETRIC_TYPE|WINBIO_BIR_FIELD_BIOMETRIC_PURPOSE|WINBIO_BIR_FIELD_CBEFF_HEADER_VERSION|WINBIO_BIR_FIELD_PATRON_HEADER_VERSION;
            bir->Header.HeaderVersion=0x11;bir->Header.PatronHeaderVersion=0x11;bir->Header.Type=WINBIO_TYPE_FINGERPRINT;
            bir->Header.Purpose=(UCHAR)c->Token.Purpose;bir->Header.DataFlags=WINBIO_DATA_FLAG_PROCESSED;bir->Header.DataQuality=100;
            c->Token.PayloadSize=sizeof(c->Token);
            status=BCryptGenRandom(NULL,(PUCHAR)&c->Token.Nonce,sizeof(c->Token.Nonce),BCRYPT_USE_SYSTEM_PREFERRED_RNG);
            if(NT_SUCCESS(status)){bir->Token=c->Token;c->HasCapture=TRUE;}
            }
        }
    }
    if(c->Vendor==1&&!c->Enrolling&&c->Ready)(VOID)ElishGoodixCancel(&c->Goodix);
    else if(c->Vendor==2&&c->Ready)(VOID)ElishFpcSleep(&c->Fpc);
    if(c->DisplayOff)(VOID)ShutdownSensor(c);
    WdfWaitLockRelease(c->Lock);
    unmark=WdfRequestUnmarkCancelable(request);
    if(unmark==STATUS_CANCELLED)KeWaitForSingleObject(&c->CancelSeen,Executive,KernelMode,FALSE,NULL);
    if(InterlockedCompareExchange(&c->Cancel,0,0)){status=STATUS_CANCELLED;c->HasCapture=FALSE;}
    c->Capture=NULL;WdfRequestCompleteWithInformation(request,status,NT_SUCCESS(status)?required:0);
}
static NTSTATUS Identify(ELISH_DEVICE_CONTEXT* c,PUCHAR data,SIZE_T bytes,ELISH_FP_IDENTIFY_RESULT* result)
{
    ELISH_FP_MATCH_REQUEST* header=(PVOID)data;ULONG offset=sizeof(*header),match=MAXULONG;
    if(bytes<sizeof(*header)||!c->HasCapture||RtlCompareMemory(&header->Token,&c->Token,sizeof(c->Token))!=sizeof(c->Token)||
       !header->CandidateCount||header->CandidateCount>ELISH_FP_MAX_CANDIDATES)return STATUS_INVALID_PARAMETER;
    c->HasCapture=FALSE;
    for(ULONG i=0;i<header->CandidateCount;i++) {
        ELISH_FP_MATCH_CANDIDATE candidate;RECORD record;
        if(offset>bytes||sizeof(candidate)>bytes-offset)return STATUS_INVALID_PARAMETER;
        RtlCopyMemory(&candidate,data+offset,sizeof(candidate));offset+=sizeof(candidate);
        if(candidate.DatabaseBytes>bytes-offset)return STATUS_INVALID_PARAMETER;
        if(c->Vendor==1) {
            if(candidate.DatabaseBytes!=sizeof(record))return STATUS_DATA_ERROR;
            RtlCopyMemory(&record,data+offset,sizeof(record));
            if(record.Magic!=RECORD_MAGIC||record.Version!=1||record.Vendor!=c->Vendor||record.Group!=WINDOWS_GROUP||record.Finger!=candidate.FingerId)return STATUS_DATA_ERROR;
            if(c->Matched&&candidate.FingerId==c->Finger)match=i;
        } else {
            ULONG finger=0;NTSTATUS status=ElishFpcImportDatabase(&c->Fpc,data+offset,candidate.DatabaseBytes);
            if(!NT_SUCCESS(status))return status;
            ULONGLONG challenge=0;
            status=BCryptGenRandom(NULL,(PUCHAR)&challenge,sizeof(challenge),BCRYPT_USE_SYSTEM_PREFERRED_RNG);
            if(!NT_SUCCESS(status)||!challenge)return NT_SUCCESS(status)?STATUS_UNSUCCESSFUL:status;
            status=ElishFpcIdentify(&c->Fpc,challenge,&finger);if(!NT_SUCCESS(status))return status;
            if(finger==candidate.FingerId&&finger){c->Finger=finger;match=i;}
        }
        offset+=candidate.DatabaseBytes;
    }
    if(offset!=bytes)return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(result,sizeof(*result));result->PayloadSize=sizeof(*result);result->Matched=match!=MAXULONG;
    result->FingerId=result->Matched?c->Finger:0;result->TemplateId=WINDOWS_GROUP;result->CandidateIndex=match;result->RejectDetail=c->Reject;
    return STATUS_SUCCESS;
}
VOID Control(WDFQUEUE queue,WDFREQUEST request,SIZE_T outputBytes,SIZE_T inputBytes,ULONG code)
{
    ELISH_DEVICE_CONTEXT* c=Context(WdfIoQueueGetDevice(queue));PVOID input=NULL,output=NULL;SIZE_T info=0;NTSTATUS status=STATUS_INVALID_DEVICE_REQUEST;
    if(inputBytes){status=WdfRequestRetrieveInputBuffer(request,inputBytes,&input,NULL);if(!NT_SUCCESS(status))goto done;}
    if(outputBytes){status=WdfRequestRetrieveOutputBuffer(request,outputBytes,&output,NULL);if(!NT_SUCCESS(status))goto done;}
    if(code!=IOCTL_BIOMETRIC_GET_ATTRIBUTES && code!=IOCTL_BIOMETRIC_GET_SENSOR_STATUS && !SystemCaller(request)) {status=STATUS_ACCESS_DENIED;goto done;}
    if(code==IOCTL_BIOMETRIC_RESET){InterlockedExchange(&c->Cancel,1);KeSetEvent(&c->CancelSeen,IO_NO_INCREMENT,FALSE);WdfWorkItemFlush(c->Work);}
    if(outputBytes>=sizeof(ULONG)) {
        ULONG required=code==IOCTL_BIOMETRIC_GET_ATTRIBUTES?sizeof(ELISH_WINBIO_SENSOR_ATTRIBUTES):
            code==IOCTL_BIOMETRIC_GET_SENSOR_STATUS?sizeof(ELISH_WINBIO_DIAGNOSTICS):
            code==IOCTL_BIOMETRIC_RESET?sizeof(ELISH_WINBIO_BLANK_PAYLOAD):
            code==IOCTL_BIOMETRIC_CAPTURE_DATA?20+sizeof(ELISH_FP_CAPTURE_BIR):0;
        if(required&&outputBytes<required){*(ULONG*)output=required;status=STATUS_SUCCESS;info=sizeof(ULONG);goto done;}
    }
    WdfWaitLockAcquire(c->Lock,NULL);
    if(c->Enrolling && code>=IOCTL_ELISH_FP_BEGIN_ENROLL && code<=IOCTL_ELISH_FP_DISCARD_ENROLL &&
       c->EnrollmentOwner!=WdfFileObjectWdmGetFileObject(WdfRequestGetFileObject(request))) {
        status=STATUS_ACCESS_DENIED;goto unlock;
    }
    switch(code) {
    case IOCTL_ELISH_FP_SYNC_GALLERY: {
        const ELISH_FP_GALLERY* gallery=input;
        struct goodix_qsee_finger fingers[GOODIX_QSEE_ENUMERATE_MAX];ULONG count=0;
        if(inputBytes!=sizeof(*gallery)||outputBytes||gallery->PayloadSize!=sizeof(*gallery)||gallery->Count>ELISH_FP_GALLERY_MAX){status=STATUS_INVALID_PARAMETER;break;}
        if(c->Enrolling||c->Capture){status=STATUS_DEVICE_BUSY;break;}
        /* FPC stores a separate opaque database per WBF record. Finger IDs
         * can repeat across those databases; there is no shared TA gallery
         * to prune. Goodix alone uses the persistent Windows TA group. */
        if(c->Vendor==2){status=STATUS_SUCCESS;break;}
        for(ULONG i=0;i<gallery->Count;i++){
            if(!gallery->Fingers[i]){status=STATUS_INVALID_PARAMETER;goto unlock;}
            for(ULONG j=0;j<i;j++)if(gallery->Fingers[i]==gallery->Fingers[j]){status=STATUS_INVALID_PARAMETER;goto unlock;}
        }
        status=StartSensor(c);if(!NT_SUCCESS(status)||c->Vendor!=1)break;
        status=ElishGoodixEnumerate(&c->Goodix,fingers,&count);
        if(!NT_SUCCESS(status))break;
        for(ULONG i=0;i<count;i++) {
            BOOLEAN keep=FALSE;
            if(fingers[i].group_id!=WINDOWS_GROUP)continue;
            for(ULONG j=0;j<gallery->Count;j++)if(fingers[i].finger_id==gallery->Fingers[j]){keep=TRUE;break;}
            if(!keep){status=ElishGoodixRemove(&c->Goodix,fingers[i].finger_id);if(!NT_SUCCESS(status))break;}
        }
        RtlSecureZeroMemory(fingers,sizeof(fingers));
        break;}
    case IOCTL_BIOMETRIC_GET_ATTRIBUTES: {
        ELISH_WINBIO_SENSOR_ATTRIBUTES* a=output;
        if(inputBytes||outputBytes<sizeof(*a)){status=STATUS_BUFFER_TOO_SMALL;break;}
        RtlZeroMemory(a,sizeof(*a));a->PayloadSize=sizeof(*a);a->WinBioVersion.MajorVersion=1;a->SensorType=WINBIO_TYPE_FINGERPRINT;
        a->SensorSubType=WINBIO_SENSOR_BASIC_MODE;a->Capabilities=WINBIO_CAPABILITY_SENSOR|WINBIO_CAPABILITY_MATCHING|WINBIO_CAPABILITY_DATABASE|WINBIO_CAPABILITY_PROCESSING;
        RtlStringCchCopyW((PWSTR)a->ManufacturerName,WINBIO_MAX_STRING_LEN,L"Xiaomi");
        RtlStringCchCopyW((PWSTR)a->ModelName,WINBIO_MAX_STRING_LEN,c->Vendor==1?L"elish Goodix fingerprint":L"elish FPC fingerprint");
        RtlStringCchCopyW((PWSTR)a->SerialNumber,WINBIO_MAX_STRING_LEN,L"elish-fingerprint-v1");a->FirmwareVersion.MajorVersion=1;a->SupportedFormatEntries=1;
        info=sizeof(*a);status=STATUS_SUCCESS;break;}
    case IOCTL_ELISH_FP_GET_SENSOR_INFO: {
        ELISH_FP_SENSOR_INFO* a=output;if(inputBytes||outputBytes<sizeof(*a)){status=STATUS_BUFFER_TOO_SMALL;break;}
        RtlZeroMemory(a,sizeof(*a));a->PayloadSize=sizeof(*a);a->MaxEnrollments=c->Vendor==1?10:25;info=sizeof(*a);status=STATUS_SUCCESS;break;}
    case IOCTL_BIOMETRIC_GET_SENSOR_STATUS: {
        PowerTrace(L"sensor.status",STATUS_SUCCESS);
        ELISH_WINBIO_DIAGNOSTICS* a=output;if(inputBytes||outputBytes<sizeof(*a)){status=STATUS_BUFFER_TOO_SMALL;break;}
        if(!c->Ready)(VOID)StartSensor(c);
        RtlZeroMemory(a,sizeof(*a));a->PayloadSize=sizeof(*a);a->SensorStatus=c->Ready?WINBIO_SENSOR_READY:WINBIO_SENSOR_FAILURE;
        a->WinBioHresult=c->Ready?ELISH_S_OK:ELISH_WINBIO_E_DEVICE_FAILURE;info=sizeof(*a);status=STATUS_SUCCESS;break;}
    case IOCTL_BIOMETRIC_RESET: {
        ELISH_WINBIO_BLANK_PAYLOAD* a=output;if(inputBytes||outputBytes<sizeof(*a)){status=STATUS_BUFFER_TOO_SMALL;break;}
        status=ShutdownSensor(c);if(NT_SUCCESS(status))status=StartSensor(c);
        if(NT_SUCCESS(status)){a->PayloadSize=sizeof(*a);a->WinBioHresult=ELISH_S_OK;info=sizeof(*a);}break;}
    case IOCTL_BIOMETRIC_CAPTURE_DATA: {
        ELISH_WINBIO_CAPTURE_PARAMETERS params;
        if(inputBytes!=sizeof(params)||outputBytes<20+sizeof(ELISH_FP_CAPTURE_BIR)){status=STATUS_BUFFER_TOO_SMALL;break;}
        RtlCopyMemory(&params,input,sizeof(params));
        if(params.PayloadSize!=sizeof(params)||RtlCompareMemory(&params.VendorFormat,&kElishFpCaptureFormat,sizeof(params.VendorFormat))!=sizeof(params.VendorFormat)||
           (params.Purpose!=WINBIO_PURPOSE_VERIFY&&params.Purpose!=WINBIO_PURPOSE_IDENTIFY&&params.Purpose!=WINBIO_PURPOSE_ENROLL&&
            params.Purpose!=WINBIO_PURPOSE_ENROLL_FOR_VERIFICATION&&params.Purpose!=WINBIO_PURPOSE_ENROLL_FOR_IDENTIFICATION)){status=STATUS_INVALID_PARAMETER;break;}
        if(c->Capture){status=STATUS_DEVICE_BUSY;break;}
        if(c->Enrolling&&c->EnrollmentOwner!=WdfFileObjectWdmGetFileObject(WdfRequestGetFileObject(request))){status=STATUS_ACCESS_DENIED;break;}
        if((params.Purpose&(WINBIO_PURPOSE_ENROLL|WINBIO_PURPOSE_ENROLL_FOR_VERIFICATION|WINBIO_PURPOSE_ENROLL_FOR_IDENTIFICATION))&&!c->Enrolling){status=STATUS_INVALID_DEVICE_STATE;break;}
        if(c->Enrolling&&(params.Purpose==WINBIO_PURPOSE_VERIFY||params.Purpose==WINBIO_PURPOSE_IDENTIFY)){status=STATUS_INVALID_DEVICE_STATE;break;}
        c->Token.Purpose=params.Purpose;c->Capture=request;InterlockedExchange(&c->Cancel,0);KeClearEvent(&c->CancelSeen);
        status=WdfRequestMarkCancelableEx(request,Cancel);
        if(!NT_SUCCESS(status)){c->Capture=NULL;break;}
        PowerTrace(L"capture.queued",STATUS_SUCCESS);WdfWaitLockRelease(c->Lock);WdfWorkItemEnqueue(c->Work);return;}
    case IOCTL_ELISH_FP_PREPARE_CREDENTIAL:
    case IOCTL_ELISH_FP_AUTHORIZE_ENROLL: {
        ELISH_AUTH_CREDENTIAL credential;
        if(inputBytes!=sizeof(credential)||outputBytes<sizeof(credential)){status=STATUS_INFO_LENGTH_MISMATCH;break;}
        if(c->Enrolling){status=STATUS_DEVICE_BUSY;break;}
        RtlCopyMemory(&credential,input,sizeof(credential));status=StartSensor(c);
        if(NT_SUCCESS(status))status=code==IOCTL_ELISH_FP_PREPARE_CREDENTIAL?ElishAuthPrepare(&credential):ElishAuthEnroll(c->Vendor,Sensor(c),&credential);
        if(NT_SUCCESS(status)){RtlCopyMemory(output,&credential,sizeof(credential));info=sizeof(credential);}
        if(NT_SUCCESS(status)&&code==IOCTL_ELISH_FP_AUTHORIZE_ENROLL){c->Authorized=TRUE;c->Enrolling=TRUE;c->Complete=FALSE;c->HasCapture=FALSE;c->Remaining=ELISH_FP_ENROLL_SAMPLES;c->EnrollmentOwner=WdfFileObjectWdmGetFileObject(WdfRequestGetFileObject(request));}
        RtlSecureZeroMemory(&credential,sizeof(credential));break;}
    case IOCTL_ELISH_FP_BEGIN_ENROLL:
        status=inputBytes==sizeof(ELISH_FP_BEGIN_ENROLL)&&!outputBytes&&c->Authorized&&c->Enrolling?STATUS_SUCCESS:STATUS_INVALID_DEVICE_STATE;
        if(NT_SUCCESS(status)&&((ELISH_FP_BEGIN_ENROLL*)input)->PayloadSize!=sizeof(ELISH_FP_BEGIN_ENROLL))status=STATUS_INVALID_PARAMETER;
        if(NT_SUCCESS(status))c->Authorized=FALSE;break;
    case IOCTL_ELISH_FP_UPDATE_ENROLL: {
        ELISH_FP_ENROLL_STATUS* a=output;
        if(inputBytes||outputBytes<sizeof(*a)){status=STATUS_INFO_LENGTH_MISMATCH;break;}
        if(!c->Enrolling||!c->HasCapture){status=STATUS_INVALID_DEVICE_STATE;break;}
        status=STATUS_SUCCESS;
        if(c->Vendor==2){status=ElishFpcUpdateEnroll(&c->Fpc,&c->Remaining);c->Complete=NT_SUCCESS(status)&&!c->Remaining;}
        c->HasCapture=FALSE;if(!NT_SUCCESS(status))break;
        RtlZeroMemory(a,sizeof(*a));a->PayloadSize=sizeof(*a);a->Remaining=c->Remaining;a->TemplateId=WINDOWS_GROUP;a->FingerId=c->Finger;
        a->WinBioHresult=c->Reject==GOODIX_QSEE_DUPLICATE_FINGER?ELISH_WINBIO_E_DUPLICATE_ENROLLMENT:c->Reject?ELISH_WINBIO_E_BAD_CAPTURE:c->Complete?ELISH_S_OK:ELISH_WINBIO_I_MORE_DATA;a->RejectDetail=c->Reject;info=sizeof(*a);break;}
    case IOCTL_ELISH_FP_COMMIT_ENROLL: {
        ELISH_FP_ENROLL_COMMIT* a=output;ULONG finger=0;PUCHAR db=NULL;ULONG bytes=0;
        if(inputBytes||outputBytes<sizeof(*a)+(c->Vendor==1?sizeof(RECORD):ELISH_FPC_MAX_DATABASE)){status=STATUS_BUFFER_TOO_SMALL;break;}
        if(!c->Enrolling||!c->Complete){status=STATUS_INVALID_DEVICE_STATE;break;}
        if(!c->PendingFinger){
            status=c->Vendor==1?ElishGoodixSave(&c->Goodix,&c->PendingFinger):ElishFpcEndEnroll(&c->Fpc,&c->PendingFinger);
            if(!NT_SUCCESS(status))break;
        }
        finger=c->PendingFinger;
        if(c->Vendor==2){
            if(!c->PendingDatabase){status=ElishFpcExportDatabase(&c->Fpc,&c->PendingDatabase,&c->PendingBytes);if(!NT_SUCCESS(status))break;}
            db=c->PendingDatabase;bytes=c->PendingBytes;
        } else bytes=sizeof(RECORD);
        a->PayloadSize=sizeof(*a)+bytes;a->TemplateId=WINDOWS_GROUP;a->FingerId=finger;a->DatabaseBytes=bytes;
        if(db){RtlCopyMemory(a+1,db,bytes);}else {RECORD record={RECORD_MAGIC,1,c->Vendor,WINDOWS_GROUP,finger};RtlCopyMemory(a+1,&record,sizeof(record));}
        c->Enrolling=FALSE;c->Complete=FALSE;c->EnrollmentOwner=NULL;ClearPending(c);info=a->PayloadSize;break;}
    case IOCTL_ELISH_FP_DISCARD_ENROLL:
        status=!inputBytes&&!outputBytes?Abort(c):STATUS_INVALID_PARAMETER;break;
    case IOCTL_ELISH_FP_VALIDATE_CAPTURE:
        status=inputBytes==sizeof(c->Token)&&!outputBytes&&c->HasCapture&&RtlCompareMemory(input,&c->Token,sizeof(c->Token))==sizeof(c->Token)?STATUS_SUCCESS:STATUS_INVALID_DEVICE_STATE;break;
    case IOCTL_ELISH_FP_IDENTIFY: {
        ELISH_FP_IDENTIFY_RESULT result;if(outputBytes<sizeof(result)){status=STATUS_BUFFER_TOO_SMALL;break;}
        status=Identify(c,input,inputBytes,&result);if(NT_SUCCESS(status)){RtlCopyMemory(output,&result,sizeof(result));info=sizeof(result);}break;}
    default:status=STATUS_NOT_SUPPORTED;break;
    }
unlock:
    if(c->DisplayOff&&!c->Capture)(VOID)ShutdownSensor(c);
    WdfWaitLockRelease(c->Lock);
done:
    WdfRequestCompleteWithInformation(request,status,info);
}
NTSTATUS Add(WDFDRIVER driver,PWDFDEVICE_INIT init)
{
    WDFDEVICE device;WDF_OBJECT_ATTRIBUTES attrs;WDF_PNPPOWER_EVENT_CALLBACKS power;WDF_IO_QUEUE_CONFIG queue;
    WDF_FILEOBJECT_CONFIG files;WDF_WORKITEM_CONFIG work;WDFKEY key;ULONG vendor=0;NTSTATUS status;UNICODE_STRING name;
    UNREFERENCED_PARAMETER(driver);
    WdfDeviceInitSetIoType(init,WdfDeviceIoBuffered);WdfDeviceInitSetExclusive(init,TRUE);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&power);power.EvtDeviceD0Entry=D0Entry;power.EvtDeviceD0Exit=D0Exit;WdfDeviceInitSetPnpPowerEventCallbacks(init,&power);
    WDF_FILEOBJECT_CONFIG_INIT(&files,WDF_NO_EVENT_CALLBACK,WDF_NO_EVENT_CALLBACK,FileCleanup);WdfDeviceInitSetFileObjectConfig(init,&files,WDF_NO_OBJECT_ATTRIBUTES);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs,ELISH_DEVICE_CONTEXT);attrs.ExecutionLevel=WdfExecutionLevelPassive;
    attrs.EvtCleanupCallback=DeviceCleanup;
    status=WdfDeviceCreate(&init,&attrs,&device);if(!NT_SUCCESS(status))return status;
    ELISH_DEVICE_CONTEXT* c=Context(device);c->Device=device;KeInitializeEvent(&c->CancelSeen,NotificationEvent,FALSE);
    KeInitializeEvent(&c->DisplayReady,NotificationEvent,TRUE);
    status=WdfDeviceOpenRegistryKey(device,PLUGPLAY_REGKEY_DEVICE,KEY_QUERY_VALUE,WDF_NO_OBJECT_ATTRIBUTES,&key);
    if(!NT_SUCCESS(status))return status;RtlInitUnicodeString(&name,L"FingerprintVendor");status=WdfRegistryQueryULong(key,&name,&vendor);WdfRegistryClose(key);
    if(!NT_SUCCESS(status)||(vendor!=1&&vendor!=2))return STATUS_DEVICE_CONFIGURATION_ERROR;c->Vendor=vendor;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);attrs.ParentObject=device;status=WdfWaitLockCreate(&attrs,&c->Lock);if(!NT_SUCCESS(status))return status;
    WDF_WORKITEM_CONFIG_INIT(&work,CaptureWork);work.AutomaticSerialization=FALSE;status=WdfWorkItemCreate(&work,&attrs,&c->Work);if(!NT_SUCCESS(status))return status;
    WDF_WORKITEM_CONFIG_INIT(&work,DisplayWork);work.AutomaticSerialization=FALSE;status=WdfWorkItemCreate(&work,&attrs,&c->PowerWork);if(!NT_SUCCESS(status))return status;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queue,WdfIoQueueDispatchParallel);queue.EvtIoDeviceControl=Control;queue.EvtIoStop=Stop;
    status=WdfIoQueueCreate(device,&queue,WDF_NO_OBJECT_ATTRIBUTES,WDF_NO_HANDLE);if(!NT_SUCCESS(status))return status;
    status=PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(device),&DisplaySetting,DisplayChanged,c,&c->DisplayRegistration);
    if(!NT_SUCCESS(status))return status;
    return WdfDeviceCreateDeviceInterface(device,&Reader,NULL);
}
NTSTATUS DriverEntry(PDRIVER_OBJECT driver,PUNICODE_STRING registry)
{
    WDF_DRIVER_CONFIG config;WDF_OBJECT_ATTRIBUTES attrs;NTSTATUS status;
    WDF_DRIVER_CONFIG_INIT(&config,Add);WDF_OBJECT_ATTRIBUTES_INIT(&attrs);attrs.EvtCleanupCallback=DriverCleanup;
    status=WdfDriverCreate(driver,registry,&attrs,&config,WDF_NO_HANDLE);
    if(NT_SUCCESS(status))(VOID)EtwRegister(&PowerTraceProvider,NULL,NULL,&g_PowerTrace);
    return status;
}
