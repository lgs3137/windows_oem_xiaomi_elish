/* SPDX-License-Identifier: Apache-2.0 */
#include "elish_auth.h"
#include "elish_boot_metadata.h"
#define AUTH_TAG 'aFpE'
#define AUTH_RESPONSE ELISH_KEYMASTER_ARENA_BYTES
static VOID Put32(PUCHAR p,ULONG v) {RtlCopyMemory(p,&v,4);}
static ULONG Get32(const UCHAR* p) {ULONG v;RtlCopyMemory(&v,p,4);return v;}
/* SM8250 vendor libkeymasterdeviceutils.so negotiates this client ABI before
 * Gatekeeper CBOR calls. These are client protocol versions, not OS versions,
 * boot state, authentication keys, or a request to relax token verification.
 * See others/elish/android-hal/20270101/INTERFACES.md for the native call sites. */
static NTSTATUS Negotiate(ELISH_QSEECOM* km,PUCHAR response)
{
    ULONG query=0x200,client[6]={0x207,4,5,4,5,0};
    NTSTATUS status;LONG result;
    status=ElishQseeComSendKeymaster(km,&query,sizeof(query),response,AUTH_RESPONSE);
    if(!NT_SUCCESS(status))goto done;
    RtlCopyMemory(&result,response,4);
    if(result){status=STATUS_ACCESS_DENIED;goto done;}
    /* isLegacy() in the original HAL selects another ABI for API 4.0.
     * This client implements the CBOR 4.1 path only. */
    if(Get32(response+4)!=4||Get32(response+8)<1||Get32(response+12)!=4){status=STATUS_REVISION_MISMATCH;goto done;}
    RtlSecureZeroMemory(response,AUTH_RESPONSE);
    status=ElishQseeComSendKeymaster(km,client,sizeof(client),response,AUTH_RESPONSE);
    if(NT_SUCCESS(status)){RtlCopyMemory(&result,response,4);if(result)status=STATUS_ACCESS_DENIED;}
done:
    RtlSecureZeroMemory(response,AUTH_RESPONSE);return status;
}
/* Only definite CBOR integers and byte strings are part of the native ABI. */
static ULONG Head(PUCHAR p,UCHAR major,ULONGLONG v)
{
    ULONG n=v<24?0:v<=0xff?1:v<=0xffff?2:v<=MAXULONG?4:8;
    p[0]=(UCHAR)((major<<5)|(n==0?(UCHAR)v:n==1?24:n==2?25:n==4?26:27));
    for(ULONG i=0;i<n;i++) p[i+1]=(UCHAR)(v>>(8*(n-i-1)));
    return n+1;
}
static BOOLEAN Read(const UCHAR* p,ULONG bytes,PULONG pos,PUCHAR major,PULONGLONG value)
{
    UCHAR v;ULONG n;
    if(*pos>=bytes)return FALSE;
    v=p[(*pos)++];*major=v>>5;v&=31;
    if(v<24){*value=v;return TRUE;}
    n=v==24?1:v==25?2:v==26?4:v==27?8:0;
    if(!n || n>bytes-*pos)return FALSE;
    *value=0;for(ULONG i=0;i<n;i++)*value=(*value<<8)|p[(*pos)++];
    return TRUE;
}
static NTSTATUS Send(ELISH_QSEECOM* km,PVOID request,ULONG bytes,PUCHAR response,PULONG payload)
{
    NTSTATUS status;LONG result;
    RtlZeroMemory(response,AUTH_RESPONSE);
    status=ElishQseeComSendKeymaster(km,request,bytes,response,AUTH_RESPONSE);
    if(!NT_SUCCESS(status))return status;
    RtlCopyMemory(&result,response,4);*payload=Get32(response+4);
    if(result)return STATUS_ACCESS_DENIED;
    return *payload && *payload<=AUTH_RESPONSE-ALIGN_UP_BY(bytes,4u)-8?STATUS_SUCCESS:STATUS_DATA_ERROR;
}
/* The original complete Keymaster HAL configures the boot metadata before
 * Gatekeeper clients can use the service. Preserve native verification:
 * use this Mu build's actual boot-container version/patch fields and the
 * verified vendor firmware date. No ROT, lock-state or signature is supplied.
 * libqtikeymaster4.so constructor 0xda24, configure 0x1154c, command 0x2116. */
static NTSTATUS ConfigureBoot(ELISH_QSEECOM* km,PUCHAR response)
{
    UCHAR request[64]={0};ULONG p=4;NTSTATUS status;LONG result;
    Put32(request,0x2116);p+=Head(request+p,5,4);
    p+=Head(request+p,0,22);p+=Head(request+p,0,3);
    p+=Head(request+p,0,0x300002c1u);p+=Head(request+p,0,ELISH_BOOT_OS_VERSION);
    p+=Head(request+p,0,0x300002c2u);p+=Head(request+p,0,ELISH_BOOT_OS_PATCHLEVEL);
    p+=Head(request+p,0,0x300002ceu);p+=Head(request+p,0,ELISH_VENDOR_PATCHLEVEL);
    status=ElishQseeComSendKeymaster(km,request,p,response,AUTH_RESPONSE);
    if(NT_SUCCESS(status)){
        RtlCopyMemory(&result,response,4);
        if(result)status=STATUS_ACCESS_DENIED;
    }
    RtlSecureZeroMemory(request,sizeof(request));RtlSecureZeroMemory(response,AUTH_RESPONSE);return status;
}
/* Native SM8250 Keymaster 4.1 startup agreement. This board uses the TEE
 * Keymaster provider only (the Android vendor disables the SPU provider).
 * Forward only parameters returned by that same provider. The TA retains
 * the authentication key and performs the agreement; this client never
 * derives a key, provisions one, or synthesizes a token/signature.
 * libqtikeymaster4.so: get/compute 0x12b24/0x12bf4, CBOR 0x1c344/0x1c498. */
static NTSTATUS SharingFields(const UCHAR* body,ULONG bytes,UCHAR parameters[64],BOOLEAN checkOnly)
{
    UCHAR major;ULONGLONG count,key,value;ULONG pos=0,seen=0;
    if(!Read(body,bytes,&pos,&major,&count)||major!=5||count>8)return STATUS_DATA_ERROR;
    for(ULONGLONG i=0;i<count;i++){
        ULONG bit;
        if(!Read(body,bytes,&pos,&major,&key)||major!=0||
           !Read(body,bytes,&pos,&major,&value)||major!=2||value>bytes-pos)return STATUS_DATA_ERROR;
        if(checkOnly){
            if(key!=44||value!=32)return STATUS_DATA_ERROR;bit=1;
        }else{
            if(key==41){if(value!=0&&value!=32)return STATUS_DATA_ERROR;bit=1;
                if(value)RtlCopyMemory(parameters,body+pos,32);}
            else if(key==42){if(value!=32)return STATUS_DATA_ERROR;bit=2;RtlCopyMemory(parameters+32,body+pos,32);}
            else return STATUS_DATA_ERROR;
        }
        if(seen&bit)return STATUS_DATA_ERROR;seen|=bit;pos+=(ULONG)value;
    }
    return pos==bytes&&seen==(checkOnly?1u:3u)?STATUS_SUCCESS:STATUS_DATA_ERROR;
}
static NTSTATUS InitializeSharing(ELISH_QSEECOM* km,PUCHAR response)
{
    UCHAR request[80]={0},parameters[64]={0};ULONG bytes=0,p=4;NTSTATUS status;
    Put32(request,0x220e);status=Send(km,request,4,response,&bytes);
    if(!NT_SUCCESS(status))goto done;
    status=SharingFields(response+8,bytes,parameters,FALSE);if(!NT_SUCCESS(status))goto done;
    Put32(request,0x220f);p+=Head(request+p,5,1);p+=Head(request+p,0,43);
    p+=Head(request+p,2,sizeof(parameters));RtlCopyMemory(request+p,parameters,sizeof(parameters));p+=sizeof(parameters);
    status=Send(km,request,p,response,&bytes);if(!NT_SUCCESS(status))goto done;
    status=SharingFields(response+8,bytes,NULL,TRUE);
done:
    RtlSecureZeroMemory(request,sizeof(request));RtlSecureZeroMemory(parameters,sizeof(parameters));
    RtlSecureZeroMemory(response,AUTH_RESPONSE);return status;
}
NTSTATUS ElishAuthInitialize(VOID)
{
    ELISH_QSEECOM km;PUCHAR response=NULL;ULONG app=0;NTSTATUS status,close;
    if(KeGetCurrentIrql()!=PASSIVE_LEVEL)return STATUS_INVALID_PARAMETER;
    status=ElishQseeComOpen(&km);if(!NT_SUCCESS(status))return status;
    status=ElishQseeComLookup(&km,"keymaster64",&app);if(!NT_SUCCESS(status))goto done;
    km.Application=app;km.Owned=FALSE;
    response=ExAllocatePool2(POOL_FLAG_NON_PAGED,AUTH_RESPONSE,AUTH_TAG);
    if(!response){status=STATUS_INSUFFICIENT_RESOURCES;goto done;}
    status=Negotiate(&km,response);if(!NT_SUCCESS(status))goto done;
    status=ConfigureBoot(&km,response);if(!NT_SUCCESS(status))goto done;
    status=InitializeSharing(&km,response);
done:
    if(response){RtlSecureZeroMemory(response,AUTH_RESPONSE);ExFreePoolWithTag(response,AUTH_TAG);}
    close=ElishQseeComClose(&km);if(NT_SUCCESS(status))status=close;
    return status;
}
NTSTATUS ElishAuthBindGoodix(ELISH_GOODIX* sensor)
{
    ELISH_QSEECOM km;PUCHAR response=NULL;ULONG app=0,request[2]={0x205,2};NTSTATUS status,close;LONG result;
    if(!sensor||KeGetCurrentIrql()!=PASSIVE_LEVEL)return STATUS_INVALID_PARAMETER;

    status=ElishQseeComOpen(&km);if(!NT_SUCCESS(status))return status;
    status=ElishQseeComLookup(&km,"keymaster64",&app);if(!NT_SUCCESS(status))goto done;
    km.Application=app;km.Owned=FALSE;
    response=ExAllocatePool2(POOL_FLAG_NON_PAGED,ELISH_GOODIX_AUTHORIZATION_BYTES,AUTH_TAG);
    if(!response){status=STATUS_INSUFFICIENT_RESOURCES;goto done;}
    /* Exact native host interface: libgf_ca.so get_key_from_keymaster
     * 0x28a0-0x28c0, request {0x205,2}, reply capacity 256. The response
     * body is forwarded unchanged to the designated fingerprint TA only.
     * No body decoding, derivation, storage, diagnostics, or user IOCTL. */
    status=ElishQseeComSendKeymasterReply(&km,request,sizeof(request),response,ELISH_GOODIX_AUTHORIZATION_BYTES);
    if(!NT_SUCCESS(status))goto done;
    RtlCopyMemory(&result,response,4);
    if(result){status=STATUS_ACCESS_DENIED;goto done;}
    status=ElishGoodixBindAuthorization(sensor,response);
done:
    if(response){RtlSecureZeroMemory(response,ELISH_GOODIX_AUTHORIZATION_BYTES);ExFreePoolWithTag(response,AUTH_TAG);}
    close=ElishQseeComClose(&km);if(NT_SUCCESS(status))status=close;
    return status;
}
NTSTATUS ElishAuthBindFpc(ELISH_FPC* sensor)
{
    ELISH_QSEECOM km;UCHAR request[64]={0};PUCHAR response=NULL;ULONG app=0,offset,bytes;
    NTSTATUS status,close;LONG result;
    if(!sensor||KeGetCurrentIrql()!=PASSIVE_LEVEL)return STATUS_INVALID_PARAMETER;
    status=ElishQseeComOpen(&km);if(!NT_SUCCESS(status))return status;
    status=ElishQseeComLookup(&km,"keymaster64",&app);if(!NT_SUCCESS(status))goto done;
    km.Application=app;km.Owned=FALSE;
    response=ExAllocatePool2(POOL_FLAG_NON_PAGED,960,AUTH_TAG);
    if(!response){status=STATUS_INSUFFICIENT_RESOURCES;goto done;}
    /* Original elish HAL 0x3b664-0x3b7c8: a 64-byte request and 960-byte
     * reply. Forward only the bounds-checked opaque slice selected by the
     * provider. Never derive, log, persist or substitute its contents. */
    Put32(request,0x205);Put32(request+4,2);
    status=ElishQseeComSendKeymasterReply(&km,request,sizeof(request),response,960);
    if(!NT_SUCCESS(status))goto done;
    RtlCopyMemory(&result,response,4);
    if(result){status=STATUS_ACCESS_DENIED;goto done;}
    offset=Get32(response+4);bytes=Get32(response+8);
    if(offset<12||offset>960||!bytes||bytes>960-offset){status=STATUS_DATA_ERROR;goto done;}
    status=ElishFpcBindAuthorization(sensor,response+offset,bytes);
done:
    RtlSecureZeroMemory(request,sizeof(request));
    if(response){RtlSecureZeroMemory(response,960);ExFreePoolWithTag(response,AUTH_TAG);}
    close=ElishQseeComClose(&km);if(NT_SUCCESS(status))status=close;return status;
}
static NTSTATUS Handle(PUCHAR body,ULONG bytes,ELISH_AUTH_CREDENTIAL* credential)
{
    UCHAR major;ULONGLONG count,key,value;ULONG pos=0;BOOLEAN found=FALSE;
    if(!Read(body,bytes,&pos,&major,&count)||major!=5||count>32)return STATUS_DATA_ERROR;
    for(ULONGLONG i=0;i<count;i++) {
        if(!Read(body,bytes,&pos,&major,&key)||major!=0||!Read(body,bytes,&pos,&major,&value))return STATUS_DATA_ERROR;
        if(major==2) {
            if(value>bytes-pos)return STATUS_DATA_ERROR;
            if(key==6) {
                if(found||!value||value>ELISH_AUTH_HANDLE_BYTES)return STATUS_DATA_ERROR;
                RtlCopyMemory(credential->Handle,body+pos,(SIZE_T)value);credential->HandleBytes=(ULONG)value;found=TRUE;
            }
            pos+=(ULONG)value;
        } else if(major>1)return STATUS_DATA_ERROR;
    }
    return found && pos==bytes?STATUS_SUCCESS:STATUS_DATA_ERROR;
}
static NTSTATUS Hat(const UCHAR* body,ULONG bytes,ULONGLONG challenge,UCHAR hat[69])
{
    UCHAR major;ULONGLONG count,key,value;ULONG pos=0,seen=0;
    RtlZeroMemory(hat,69);
    if(!Read(body,bytes,&pos,&major,&count)||major!=5||count>32)return STATUS_DATA_ERROR;
    for(ULONGLONG i=0;i<count;i++) {
        ULONG bit=0;
        if(!Read(body,bytes,&pos,&major,&key)||major!=0||!Read(body,bytes,&pos,&major,&value))return STATUS_DATA_ERROR;
        if(major==0) {
            switch(key) {
            case 11:if(value)return STATUS_REVISION_MISMATCH;bit=1;break;
            case 4:if(value!=challenge)return STATUS_ACCESS_DENIED;RtlCopyMemory(hat+1,&value,8);bit=2;break;
            case 12:if(!value)return STATUS_ACCESS_DENIED;RtlCopyMemory(hat+9,&value,8);bit=4;break;
            case 13:RtlCopyMemory(hat+17,&value,8);bit=8;break;
            case 14: {ULONG type=(ULONG)value;if(value>MAXULONG||!type)return STATUS_DATA_ERROR;RtlCopyMemory(hat+25,&type,4);bit=16;break;}
            case 15:if(!value)return STATUS_DATA_ERROR;RtlCopyMemory(hat+29,&value,8);bit=32;break;
            default:break;
            }
        } else if(major==2) {
            if(value>bytes-pos)return STATUS_DATA_ERROR;
            if(key==16) {UCHAR nonzero=0;if(value!=32)return STATUS_DATA_ERROR;
                for(ULONG j=0;j<32;j++)nonzero|=body[pos+j];if(!nonzero)return STATUS_DATA_ERROR;
                RtlCopyMemory(hat+37,body+pos,32);bit=64;}
            pos+=(ULONG)value;
        } else if(major>1)return STATUS_DATA_ERROR;
        if(seen&bit)return STATUS_DATA_ERROR;seen|=bit;
    }
    return seen==127 && pos==bytes?STATUS_SUCCESS:STATUS_DATA_ERROR;
}
static NTSTATUS Authenticate(ULONG vendor,PVOID sensor,ELISH_AUTH_CREDENTIAL* credential,BOOLEAN prepareOnly)
{
    ELISH_QSEECOM km;PUCHAR response=NULL;UCHAR request[512]={0},hat[69]={0};
    ULONG app=0,p=4,bytes=0;ULONGLONG challenge=0;NTSTATUS status,close;BOOLEAN opened=FALSE;
    if((!prepareOnly&&!sensor)||!credential||credential->PayloadSize!=sizeof(*credential)||
       (credential->UserId&0xffff0000u)!=0xe1150000u||credential->HandleBytes>ELISH_AUTH_HANDLE_BYTES||
       (!prepareOnly&&(vendor!=1&&vendor!=2))||(!prepareOnly&&!credential->HandleBytes)||KeGetCurrentIrql()!=PASSIVE_LEVEL)return STATUS_INVALID_PARAMETER;
    {UCHAR nonzero=0;for(ULONG i=0;i<32;i++)nonzero|=credential->Secret[i];if(!nonzero)return STATUS_INVALID_PARAMETER;}
    status=ElishQseeComOpen(&km);if(!NT_SUCCESS(status))return status;opened=TRUE;
    status=ElishQseeComLookup(&km,"keymaster64",&app);if(!NT_SUCCESS(status))goto done;
    /* Startup configuration/agreement precedes the sensor TA's load. Only
     * negotiate this client's ABI here: repeating shared authentication
     * setup during enrollment can invalidate an already loaded peer's state.
     * Never unload the preloaded service or provision/reset keys. */
    km.Application=app;km.Owned=FALSE;
    response=ExAllocatePool2(POOL_FLAG_NON_PAGED,AUTH_RESPONSE,AUTH_TAG);
    if(!response){status=STATUS_INSUFFICIENT_RESOURCES;goto done;}
    status=Negotiate(&km,response);if(!NT_SUCCESS(status))goto done;
    if(!credential->HandleBytes) {
        Put32(request,0x21001);p+=Head(request+p,5,2);
        p+=Head(request+p,0,3);p+=Head(request+p,0,credential->UserId);
        p+=Head(request+p,0,8);p+=Head(request+p,2,32);RtlCopyMemory(request+p,credential->Secret,32);p+=32;
        status=Send(&km,request,p,response,&bytes);if(!NT_SUCCESS(status))goto done;
        status=Handle(response+8,bytes,credential);if(!NT_SUCCESS(status))goto done;
    }
    if(prepareOnly)goto done;
    status=vendor==1?ElishGoodixPreEnroll(sensor,&challenge):ElishFpcPreEnroll(sensor,&challenge);
    if(!NT_SUCCESS(status)||!challenge)goto done;
    RtlSecureZeroMemory(request,sizeof(request));Put32(request,0x21002);p=4;
    p+=Head(request+p,5,4);p+=Head(request+p,0,3);p+=Head(request+p,0,credential->UserId);
    p+=Head(request+p,0,4);p+=Head(request+p,0,challenge);
    p+=Head(request+p,0,6);p+=Head(request+p,2,credential->HandleBytes);RtlCopyMemory(request+p,credential->Handle,credential->HandleBytes);p+=credential->HandleBytes;
    p+=Head(request+p,0,9);p+=Head(request+p,2,32);RtlCopyMemory(request+p,credential->Secret,32);p+=32;
    status=Send(&km,request,p,response,&bytes);if(!NT_SUCCESS(status))goto done;
    status=Hat(response+8,bytes,challenge,hat);if(!NT_SUCCESS(status))goto done;
    /* The fingerprint TA must verify the real Gatekeeper signature itself. */
    if(vendor==1)status=ElishGoodixBeginEnroll(sensor,hat);
    else {status=ElishFpcAuthorizeEnroll(sensor,hat);if(NT_SUCCESS(status))status=ElishFpcBeginEnroll(sensor);}
done:
    RtlSecureZeroMemory(hat,sizeof(hat));RtlSecureZeroMemory(request,sizeof(request));
    if(response){RtlSecureZeroMemory(response,AUTH_RESPONSE);ExFreePoolWithTag(response,AUTH_TAG);}
    if(opened){close=ElishQseeComClose(&km);if(NT_SUCCESS(status))status=close;}
    return status;
}

NTSTATUS ElishAuthPrepare(ELISH_AUTH_CREDENTIAL* credential)
{
    return Authenticate(0,NULL,credential,TRUE);
}
NTSTATUS ElishAuthEnroll(ULONG vendor,PVOID sensor,ELISH_AUTH_CREDENTIAL* credential)
{
    return Authenticate(vendor,sensor,credential,FALSE);
}
