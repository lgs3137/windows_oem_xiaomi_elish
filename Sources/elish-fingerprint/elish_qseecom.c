/* SPDX-License-Identifier: Apache-2.0 */
/* SM8250 QSEECOM client. Wire contract checked against the native Android
 * qseecom ABI and Linux qcom_scm; Windows QcTrEE owns listener dispatch. */
#include "elish_qseecom.h"
#include "elish_ta_images.h"
#include <bcrypt.h>
#include <ntstrsafe.h>
#include "elish_memory.h"

#define TAG 'qFpE'
#define QSEE_APP_ID 0xee01u
#define MESSAGE_LIMIT 8192u

static const ELISH_TA_IMAGE *ImageByName(const CHAR *name)
{
    if (!name) return NULL;
    for (ULONG i=0;i<RTL_NUMBER_OF(ElishTaImages);i++)
        if (strcmp(name,ElishTaImages[i].Name)==0) return &ElishTaImages[i];
    return NULL;
}

static VOID Sync(ELISH_QSEE_BUFFER *buffer, BOOLEAN read)
{
    KeFlushIoBuffers(buffer->Mdl,read,TRUE);
    KeMemoryBarrier();
}

static NTSTATUS MemoryCall(ELISH_QSEECOM *c, ULONG function,
                           const ULONGLONG *arguments, ULONG count, ELISH_QSEE_RESULT *result)
{
    ELISH_QSEE_CALL call={0};
    NTSTATUS status;
    call.Command=function;
    call.ArgumentInfo=count;
    RtlCopyMemory(call.Arguments,arguments,count*sizeof(*arguments));
    status=ElishQseeKernelCall(&c->Provider,&call,result);
    if (!NT_SUCCESS(status)) return status;
    if (result->Status!=1) return STATUS_IO_DEVICE_ERROR;
    return STATUS_SUCCESS;
}

static NTSTATUS ReleaseBuffer(ELISH_QSEECOM *c, ELISH_QSEE_BUFFER *buffer)
{
    ELISH_QSEE_RESULT result={0};
    NTSTATUS status;
    if (!buffer->Allocation) return STATUS_SUCCESS;
    if (buffer->RegistrationUnknown) return STATUS_DEVICE_BUSY;
    if (buffer->Registered) {
        ULONGLONG argument=buffer->Bridge;
        status=MemoryCall(c,0x02000c1d,&argument,1,&result);
        if (!NT_SUCCESS(status)) return status;
        if (result.Results[0]) return STATUS_DEVICE_BUSY;
    }
    ElishClearSharedMemory(buffer->Allocation,buffer->AllocationBytes);
    Sync(buffer,FALSE);
    IoFreeMdl(buffer->Mdl);
    MmFreeContiguousMemorySpecifyCache(buffer->Allocation,buffer->AllocationBytes,MmNonCached);
    RtlZeroMemory(buffer,sizeof *buffer);
    return STATUS_SUCCESS;
}

static NTSTATUS AllocateBuffer(ELISH_QSEECOM *c, ELISH_QSEE_BUFFER *buffer, SIZE_T bytes, SIZE_T alignment)
{
    PHYSICAL_ADDRESS low={0},high,boundary={0};
    ELISH_QSEE_RESULT result={0};
    ULONGLONG arguments[4],allocationPhysical,alignedPhysical;
    NTSTATUS status;
    if (!bytes || bytes>ELISH_QSEECOM_MAX_BUFFER || alignment<PAGE_SIZE ||
        alignment>ELISH_QSEECOM_IMAGE_ALIGN || (alignment&(alignment-1))) return STATUS_INVALID_PARAMETER;
    if (buffer->Allocation) return STATUS_INVALID_DEVICE_STATE;
    bytes=ALIGN_UP_BY(bytes,PAGE_SIZE);
    buffer->AllocationBytes=bytes+alignment-PAGE_SIZE;
    high.QuadPart=MAXULONG; /* 32-bit addresses are embedded in native Goodix requests. */
    buffer->Allocation=MmAllocateContiguousMemorySpecifyCache(buffer->AllocationBytes,low,high,boundary,MmNonCached);
    if (!buffer->Allocation) {RtlZeroMemory(buffer,sizeof *buffer);return STATUS_INSUFFICIENT_RESOURCES;}
    allocationPhysical=MmGetPhysicalAddress(buffer->Allocation).QuadPart;
    alignedPhysical=ALIGN_UP_BY(allocationPhysical,alignment);
    buffer->Address=(PUCHAR)buffer->Allocation+(SIZE_T)(alignedPhysical-allocationPhysical);
    buffer->Physical=alignedPhysical;
    buffer->Bytes=bytes;
    buffer->Mdl=IoAllocateMdl(buffer->Allocation,(ULONG)buffer->AllocationBytes,FALSE,FALSE,NULL);
    if (!buffer->Mdl) {
        MmFreeContiguousMemorySpecifyCache(buffer->Allocation,buffer->AllocationBytes,MmNonCached);
        RtlZeroMemory(buffer,sizeof *buffer);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    MmBuildMdlForNonPagedPool(buffer->Mdl);
    RtlZeroMemory(buffer->Allocation,buffer->AllocationBytes);
    Sync(buffer,FALSE);
    arguments[0]=allocationPhysical|6;
    arguments[1]=allocationPhysical|6;
    arguments[2]=buffer->AllocationBytes|(1ull<<9);
    arguments[3]=3; /* one HLOS RW mapping; no global SHM enable or ownership change */
    status=MemoryCall(c,0x02000c1e,arguments,4,&result);
    if (!NT_SUCCESS(status)) {
        /* An ambiguous bridge registration must not expose freed pages to TZ. */
        buffer->RegistrationUnknown=TRUE;
        c->Poisoned=TRUE;
        return status;
    }
    if (result.Results[0]) {
        (VOID)ReleaseBuffer(c,buffer);
        return STATUS_ACCESS_DENIED;
    }
    buffer->Bridge=result.Results[1];
    buffer->Registered=TRUE;
    return STATUS_SUCCESS;
}

static NTSTATUS EnsureBuffer(ELISH_QSEECOM *c, ELISH_QSEE_BUFFER *buffer, SIZE_T bytes)
{
    NTSTATUS status;
    if (buffer->Allocation && buffer->Bytes>=bytes) return STATUS_SUCCESS;
    status=ReleaseBuffer(c,buffer);
    if (!NT_SUCCESS(status)) return status;
    return AllocateBuffer(c,buffer,bytes,PAGE_SIZE);
}

static NTSTATUS Call(ELISH_QSEECOM *c, ULONG function, ULONG info, const ULONGLONG *arguments, ULONG count)
{
    ELISH_QSEE_CALL call={0};
    NTSTATUS status;
    call.Command=function;call.ArgumentInfo=info;
    RtlCopyMemory(call.Arguments,arguments,count*sizeof(*arguments));
    status=ElishQseeApplicationCall(&c->Provider,&call,c->LastResult);
    /* A failing transport does not establish that a TA stopped using its buffers. */
    if (!NT_SUCCESS(status)) {c->Poisoned=TRUE;return status;}
    if (c->LastResult[0]==1 || c->LastResult[0]==2) {
        c->Poisoned=TRUE;
        return STATUS_DEVICE_BUSY; /* provider should have drained listener work */
    }
    return STATUS_SUCCESS;
}

static NTSTATUS LookupLocked(ELISH_QSEECOM *c, const CHAR *name, PULONG application)
{
    ULONGLONG arguments[2];
    SIZE_T length;
    NTSTATUS status;
    if (!name || !application) return STATUS_INVALID_PARAMETER;
    status=RtlStringCbLengthA(name,64,&length);
    if (!NT_SUCCESS(status) || !length) return STATUS_INVALID_PARAMETER;
    status=EnsureBuffer(c,&c->Message,PAGE_SIZE);
    if (!NT_SUCCESS(status)) return status;
    RtlZeroMemory(c->Message.Address,c->Message.Bytes);
    RtlCopyMemory(c->Message.Address,name,length);
    Sync(&c->Message,FALSE);
    arguments[0]=c->Message.Physical;arguments[1]=length;
    *application=0;
    status=Call(c,0x32000103,0x22,arguments,2);
    if (!NT_SUCCESS(status)) return status;
    if ((ULONG)c->LastResult[0]==MAXULONG) return STATUS_NOT_FOUND;
    if (c->LastResult[0] || c->LastResult[1]!=QSEE_APP_ID ||
        !c->LastResult[2] || c->LastResult[2]>MAXULONG) return STATUS_DATA_ERROR;
    *application=(ULONG)c->LastResult[2];
    return STATUS_SUCCESS;
}

static NTSTATUS ReadImage(const ELISH_TA_IMAGE *image, PCUNICODE_STRING directory, PVOID buffer)
{
    WCHAR nameBuffer[512];
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES attributes;
    IO_STATUS_BLOCK io={0};
    FILE_STANDARD_INFORMATION standard={0};
    FILE_ATTRIBUTE_TAG_INFORMATION tag={0};
    BCRYPT_ALG_HANDLE algorithm=NULL;
    HANDLE file=NULL;
    UCHAR digest[32];
    NTSTATUS status;
    if (!directory || !directory->Length || (directory->Length&1) || !directory->Buffer ||
        directory->Length>directory->MaximumLength) return STATUS_INVALID_PARAMETER;
    status=RtlStringCbPrintfW(nameBuffer,sizeof nameBuffer,L"%wZ\\%ws",directory,image->File);
    if (!NT_SUCCESS(status)) return status;
    RtlInitUnicodeString(&name,nameBuffer);
    InitializeObjectAttributes(&attributes,&name,OBJ_CASE_INSENSITIVE|OBJ_KERNEL_HANDLE,NULL,NULL);
    status=ZwCreateFile(&file,FILE_READ_DATA|FILE_READ_ATTRIBUTES|SYNCHRONIZE,&attributes,&io,NULL,
                        FILE_ATTRIBUTE_NORMAL,FILE_SHARE_READ,FILE_OPEN,
                        FILE_NON_DIRECTORY_FILE|FILE_SYNCHRONOUS_IO_NONALERT|FILE_OPEN_REPARSE_POINT,NULL,0);
    if (!NT_SUCCESS(status)) return status;
    status=ZwQueryInformationFile(file,&io,&tag,sizeof tag,FileAttributeTagInformation);
    if (NT_SUCCESS(status) && (tag.FileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)) status=STATUS_REPARSE_POINT_ENCOUNTERED;
    if (NT_SUCCESS(status)) status=ZwQueryInformationFile(file,&io,&standard,sizeof standard,FileStandardInformation);
    if (NT_SUCCESS(status) && standard.EndOfFile.QuadPart!=image->PackedBytes) status=STATUS_FILE_CORRUPT_ERROR;
    if (NT_SUCCESS(status)) status=ZwReadFile(file,NULL,NULL,NULL,&io,buffer,image->PackedBytes,NULL,NULL);
    if (NT_SUCCESS(status) && io.Information!=image->PackedBytes) status=STATUS_END_OF_FILE;
    ZwClose(file);
    if (NT_SUCCESS(status)) status=BCryptOpenAlgorithmProvider(&algorithm,BCRYPT_SHA256_ALGORITHM,NULL,0);
    if (NT_SUCCESS(status)) status=BCryptHash(algorithm,NULL,0,buffer,image->PackedBytes,digest,sizeof digest);
    if (NT_SUCCESS(status) && RtlCompareMemory(digest,image->Sha256,sizeof digest)!=sizeof digest) status=STATUS_INVALID_IMAGE_HASH;
    if (algorithm) BCryptCloseAlgorithmProvider(algorithm,0);
    RtlSecureZeroMemory(digest,sizeof digest);
    return status;
}

static NTSTATUS LoadImageLocked(ELISH_QSEECOM *c, const ELISH_TA_IMAGE *image,
                                 PCUNICODE_STRING directory, BOOLEAN library)
{
    ULONGLONG arguments[3];
    NTSTATUS status,cleanup;
    status=AllocateBuffer(c,&c->Image,image->PackedBytes,ELISH_QSEECOM_IMAGE_ALIGN);
    if (!NT_SUCCESS(status)) return status;
    status=ReadImage(image,directory,c->Image.Address);
    if (NT_SUCCESS(status)) {
        Sync(&c->Image,FALSE);
        arguments[0]=image->MetadataBytes;arguments[1]=image->PackedBytes;arguments[2]=c->Image.Physical;
        status=Call(c,library?0x32000107:0x32000101,3,arguments,3);
        if (NT_SUCCESS(status) && c->LastResult[0]) status=STATUS_INVALID_IMAGE_FORMAT;
        if (NT_SUCCESS(status) && !library) {
            if (c->LastResult[1]!=QSEE_APP_ID || !c->LastResult[2] || c->LastResult[2]>MAXULONG) {
                c->Poisoned=TRUE;status=STATUS_DATA_ERROR;
            } else {c->Application=(ULONG)c->LastResult[2];c->Owned=TRUE;}
        }
    }
    if (c->Poisoned) return status;
    cleanup=ReleaseBuffer(c,&c->Image);
    return NT_SUCCESS(cleanup)?status:cleanup;
}

NTSTATUS ElishQseeComOpen(ELISH_QSEECOM *c)
{
    NTSTATUS status;
    if (!c || KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(c,sizeof *c);
    KeInitializeMutex(&c->Lock,0);
    status=ElishQseeOpen(&c->Provider);
    c->Opened=NT_SUCCESS(status);
    return status;
}

NTSTATUS ElishQseeComLookup(ELISH_QSEECOM *c, const CHAR *name, PULONG application)
{
    NTSTATUS status;
    if (!c || !c->Opened || KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    if (!ImageByName(name) && (!name || strcmp(name,"keymaster64"))) return STATUS_INVALID_PARAMETER;
    KeWaitForSingleObject(&c->Lock,Executive,KernelMode,FALSE,NULL);
    status=c->Poisoned?STATUS_DEVICE_BUSY:LookupLocked(c,name,application);
    KeReleaseMutex(&c->Lock,FALSE);
    return status;
}

NTSTATUS ElishQseeComLoad(ELISH_QSEECOM *c, const CHAR *name, PCUNICODE_STRING directory)
{
    const ELISH_TA_IMAGE *image=ImageByName(name);
    NTSTATUS status;
    ULONG application=0;
    if (!c || !c->Opened || KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    if (!image || (strcmp(name,"gfenu") && strcmp(name,"fpcenu"))) return STATUS_INVALID_PARAMETER;
    KeWaitForSingleObject(&c->Lock,Executive,KernelMode,FALSE,NULL);
    if (c->Poisoned || c->Application) {status=STATUS_INVALID_DEVICE_STATE;goto done;}
    status=LookupLocked(c,name,&application);
    /* Lookup does not acquire a secure-world reference or an exclusive session.
     * Do not attach to another owner's stateful biometric application. */
    if (NT_SUCCESS(status)) {status=STATUS_DEVICE_BUSY;goto done;}
    if (status!=STATUS_NOT_FOUND) goto done;
    status=LoadImageLocked(c,image,directory,FALSE);
    /* A completed secure rejection can mean the native common library is absent.
     * No retry follows transport failure or an incomplete listener exchange. */
    if (status==STATUS_INVALID_IMAGE_FORMAT && !c->Poisoned) {
        const ELISH_TA_IMAGE *library=ImageByName(image->Bits==32?"cmnlib":"cmnlib64");
        status=LoadImageLocked(c,library,directory,TRUE);
        if (NT_SUCCESS(status)) status=LoadImageLocked(c,image,directory,FALSE);
    }
done:
    KeReleaseMutex(&c->Lock,FALSE);
    return status;
}

static NTSTATUS SendMessage(ELISH_QSEECOM *c, PVOID request, ULONG requestBytes,
                          PVOID response, ULONG responseBytes, PVOID payload, ULONG payloadBytes,
                          ULONG patchOffset, ULONG patchWidth,BOOLEAN keymaster)
{
    ULONGLONG arguments[7]={0};
    ULONG responseOffset;
    NTSTATUS status;
    if (!c || !c->Opened || KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    if (!request || !response || !requestBytes || !responseBytes || requestBytes>4096 || responseBytes>(keymaster?ELISH_KEYMASTER_ARENA_BYTES:4096u) ||
        payloadBytes>ELISH_QSEECOM_MAX_BUFFER || (payloadBytes && !payload) ||
        (payloadBytes && ((patchWidth!=4 && patchWidth!=8) || patchOffset>requestBytes || patchWidth>requestBytes-patchOffset)) ||
        (!payloadBytes && patchWidth)) return STATUS_INVALID_PARAMETER;
    KeWaitForSingleObject(&c->Lock,Executive,KernelMode,FALSE,NULL);
    if (c->Poisoned || !c->Application) {status=STATUS_DEVICE_NOT_READY;goto done;}
    responseOffset=ALIGN_UP_BY(requestBytes,keymaster?4u:64u);
    if(keymaster && (payloadBytes||responseBytes>ELISH_KEYMASTER_ARENA_BYTES-responseOffset)){status=STATUS_INVALID_PARAMETER;goto done;}
    status=EnsureBuffer(c,&c->Message,keymaster?ELISH_KEYMASTER_ARENA_BYTES:MESSAGE_LIMIT);
    if (!NT_SUCCESS(status)) goto done;
    if(keymaster){
        /* Native qseecom SEND_DATA_WITH_WHITELIST: four sglist_info entries
         * (indexAndFlags,sizeOrCount), all zero for this inline-only client.
         * The request/response arena itself is already a registered bridge.
         * Do not add arbitrary DMA ranges or expose a user-selected table. */
        status=EnsureBuffer(c,&c->Whitelist,32u);if(!NT_SUCCESS(status))goto done;
        RtlZeroMemory(c->Whitelist.Address,c->Whitelist.Bytes);Sync(&c->Whitelist,FALSE);
    }
    if (payloadBytes) {
        status=EnsureBuffer(c,&c->Payload,(SIZE_T)payloadBytes+32u);
        if (!NT_SUCCESS(status)) goto done;
    }
    RtlZeroMemory(c->Message.Address,c->Message.Bytes);
    RtlCopyMemory(c->Message.Address,request,requestBytes);
    /* A TA that never writes a reply must not look like status zero. */
    RtlFillMemory((PUCHAR)c->Message.Address+responseOffset,min(responseBytes,sizeof(ULONG)),0xff);
    if (payloadBytes) {
        RtlZeroMemory(c->Payload.Address,c->Payload.Bytes);
        RtlCopyMemory(c->Payload.Address,payload,payloadBytes);
        RtlCopyMemory((PUCHAR)c->Message.Address+patchOffset,&c->Payload.Physical,patchWidth);
        Sync(&c->Payload,FALSE);
    }
    Sync(&c->Message,FALSE);
    arguments[0]=c->Application;
    arguments[1]=c->Message.Physical;arguments[2]=requestBytes;
    arguments[3]=c->Message.Physical+responseOffset;arguments[4]=responseBytes;
    if(keymaster){
        arguments[5]=c->Whitelist.Physical;arguments[6]=32u;
    }
    status=keymaster?Call(c,0x30000006,0x8887,arguments,7):Call(c,0x30000001,0x885,arguments,5);
    if (NT_SUCCESS(status) && c->LastResult[0]) status=STATUS_IO_DEVICE_ERROR;
    if (NT_SUCCESS(status)) {
        Sync(&c->Message,TRUE);
        RtlCopyMemory(response,(PUCHAR)c->Message.Address+responseOffset,responseBytes);
        if (payloadBytes) {Sync(&c->Payload,TRUE);RtlCopyMemory(payload,c->Payload.Address,payloadBytes);}
    }
done:
    if (!c->Poisoned) {
        if (c->Message.Address) {ElishClearSharedMemory(c->Message.Address,c->Message.Bytes);Sync(&c->Message,FALSE);}
        if (c->Payload.Address) {ElishClearSharedMemory(c->Payload.Address,c->Payload.Bytes);Sync(&c->Payload,FALSE);}
        if (c->Whitelist.Address) {ElishClearSharedMemory(c->Whitelist.Address,c->Whitelist.Bytes);Sync(&c->Whitelist,FALSE);}
    }
    KeReleaseMutex(&c->Lock,FALSE);
    return status;
}
NTSTATUS ElishQseeComSend(ELISH_QSEECOM *c,PVOID request,ULONG requestBytes,
                         PVOID response,ULONG responseBytes,PVOID payload,ULONG payloadBytes,
                         ULONG patchOffset,ULONG patchWidth)
{
    return SendMessage(c,request,requestBytes,response,responseBytes,payload,payloadBytes,patchOffset,patchWidth,FALSE);
}
NTSTATUS ElishQseeComSendKeymaster(ELISH_QSEECOM *c,PVOID request,ULONG requestBytes,
                                  PVOID response,ULONG capacity)
{
    if(!response||!requestBytes||requestBytes>4096||capacity!=ELISH_KEYMASTER_ARENA_BYTES)return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(response,capacity);
    return SendMessage(c,request,requestBytes,response,ELISH_KEYMASTER_ARENA_BYTES-ALIGN_UP_BY(requestBytes,4u),NULL,0,0,0,TRUE);
}
NTSTATUS ElishQseeComSendKeymasterReply(ELISH_QSEECOM *c,PVOID request,ULONG requestBytes,
                                       PVOID response,ULONG responseBytes)
{
    if(!response||!requestBytes||requestBytes>4096||!responseBytes||
       responseBytes>ELISH_KEYMASTER_ARENA_BYTES-ALIGN_UP_BY(requestBytes,4u))return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(response,responseBytes);
    return SendMessage(c,request,requestBytes,response,responseBytes,NULL,0,0,0,TRUE);
}

NTSTATUS ElishQseeComClose(ELISH_QSEECOM *c)
{
    NTSTATUS status=STATUS_SUCCESS;
    if (!c || KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_PARAMETER;
    if (!c->Opened) return STATUS_SUCCESS;
    KeWaitForSingleObject(&c->Lock,Executive,KernelMode,FALSE,NULL);
    if (c->Poisoned) {status=STATUS_DEVICE_BUSY;goto done;}
    if (c->Application && c->Owned) {
        ULONGLONG argument=c->Application;
        status=Call(c,0x32000102,1,&argument,1);
        if (NT_SUCCESS(status) && c->LastResult[0]) status=STATUS_DEVICE_BUSY;
        if (!NT_SUCCESS(status)) goto done;
    }
    c->Application=0;c->Owned=FALSE;
    status=ReleaseBuffer(c,&c->Image);
    if (!NT_SUCCESS(status)) goto done;
    status=ReleaseBuffer(c,&c->Payload);
    if (!NT_SUCCESS(status)) goto done;
    status=ReleaseBuffer(c,&c->Whitelist);
    if (!NT_SUCCESS(status)) goto done;
    status=ReleaseBuffer(c,&c->Message);
    if (!NT_SUCCESS(status)) goto done;
    ElishQseeClose(&c->Provider);c->Opened=FALSE;
done:
    KeReleaseMutex(&c->Lock,FALSE);
    return status;
}
