/* SPDX-License-Identifier: Apache-2.0 */
/*
 * elish-fingerprint-engine.c - Native Windows 11 ARM64 WBF Engine Adapter DLL
 * for elish-fingerprint.sys (Xiaomi Pad 5 Pro / SM8250).
 *
 * Pure C, zero WDK dependency (compiles cleanly with Clang/Zig to ARM64 DLL).
 * Exports WbioQueryEngineInterface for WbioSrvc.
 */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "elish_fingerprint.h"
#include "elish_credentials.h"
#include "elish_storage_wire.h"
#include "elish_record.h"

typedef int32_t  HRESULT;
typedef uint32_t DWORD;
typedef int32_t  BOOL;
typedef uint8_t  BOOLEAN;
typedef void    *HANDLE;
typedef void    *LPVOID;
typedef uint32_t ULONG;
typedef uint64_t SIZE_T;

#define TRUE  1
#define FALSE 0
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#define HEAP_ZERO_MEMORY 0x00000008u
#define HRESULT_FROM_WIN32(x) ((HRESULT)(x) <= 0 ? (HRESULT)(x) : (HRESULT)(((x) & 0x0000FFFFu) | 0x80070000u))

#define ELISH_FP_INITIAL_MATCH_BUF_BYTES  (64u * 1024u)
#define ELISH_FP_COMMIT_BUF_BYTES         (ELISH_FP_MAX_DATABASE_BYTES + sizeof(ELISH_FP_ENROLL_COMMIT))

/* Minimal kernel32.dll imports */
__declspec(dllimport) BOOL   __stdcall DeviceIoControl(HANDLE, DWORD, LPVOID, DWORD, LPVOID, DWORD, DWORD *, LPVOID);
__declspec(dllimport) DWORD  __stdcall GetLastError(void);
__declspec(dllimport) HANDLE __stdcall GetProcessHeap(void);
__declspec(dllimport) LPVOID __stdcall HeapAlloc(HANDLE, DWORD, SIZE_T);
__declspec(dllimport) BOOL   __stdcall HeapFree(HANDLE, DWORD, LPVOID);

typedef struct {
    uintptr_t Internal, InternalHigh;
    DWORD Offset, OffsetHigh;
    HANDLE hEvent;
} ELISH_OVERLAPPED;
_Static_assert(sizeof(ELISH_OVERLAPPED) == 32, "ARM64 OVERLAPPED");
__declspec(dllimport) HANDLE __stdcall CreateEventW(LPVOID, BOOL, BOOL, const uint16_t *);
__declspec(dllimport) BOOL __stdcall GetOverlappedResult(HANDLE, ELISH_OVERLAPPED *, DWORD *, BOOL);
__declspec(dllimport) BOOL __stdcall CloseHandle(HANDLE);
/* CNG implements the WBF template digest; no local cryptographic algorithm. */
__declspec(dllimport) int32_t __stdcall BCryptOpenAlgorithmProvider(void **,const uint16_t *,const uint16_t *,ULONG);
__declspec(dllimport) int32_t __stdcall BCryptHash(void *,uint8_t *,ULONG,uint8_t *,ULONG,uint8_t *,ULONG);
__declspec(dllimport) int32_t __stdcall BCryptCloseAlgorithmProvider(void *,ULONG);
__declspec(dllimport) int32_t __stdcall BCryptGenRandom(void *,uint8_t *,ULONG,ULONG);
static uint8_t HashOids[] = "2.16.840.1.101.3.4.2.1\0"; /* double-NUL ASCII OID list */

/* ---- Minimal WBF Engine / Storage Interface ABI (winbio_adapter.h, Win10/11 ARM64) ---- */
#define WINBIO_ENGINE_INTERFACE_VERSION_1 0x00000001u
#define WINBIO_ID_TYPE_SID                3u

typedef struct _ELISH_WINBIO_IDENTITY {
    uint32_t Type;
    union {
        uint32_t Null;
        uint32_t Wildcard;
        ELISH_GUID  TemplateGuid;
        struct {
            uint32_t Size;
            uint8_t  Data[68];
        } AccountSid;
    } Value;
} ELISH_WINBIO_IDENTITY;

typedef struct _ELISH_WINBIO_STORAGE_RECORD {
    ELISH_WINBIO_IDENTITY *Identity;
    uint8_t             SubFactor;
    uint32_t           *IndexVector;
    SIZE_T              IndexElementCount;
    uint8_t            *TemplateBlob;
    SIZE_T              TemplateBlobSize;
    uint8_t            *PayloadBlob;
    SIZE_T              PayloadBlobSize;
} ELISH_WINBIO_STORAGE_RECORD;

typedef struct _ELISH_WINBIO_PIPELINE ELISH_WINBIO_PIPELINE;

typedef struct _ELISH_WINBIO_ADAPTER_INTERFACE_VERSION {
    uint16_t MajorVersion;
    uint16_t MinorVersion;
} ELISH_WINBIO_ADAPTER_INTERFACE_VERSION;

/* Minimal StorageInterface vtable (matching Windows winbio_adapter.h field order) */
typedef struct _ELISH_WINBIO_STORAGE_INTERFACE {
    ELISH_WINBIO_ADAPTER_INTERFACE_VERSION Version;
    uint32_t Type;
    SIZE_T   Size;
    ELISH_GUID  AdapterId;
    void *Attach;
    void *Detach;
    void *ClearContext;
    void *CreateDatabase;
    void *EraseDatabase;
    void *OpenDatabase;
    void *CloseDatabase;
    void *GetDataFormat;
    void *GetDatabaseSize;
    HRESULT (__stdcall *AddRecord)(ELISH_WINBIO_PIPELINE *, ELISH_WINBIO_STORAGE_RECORD *);
    void *DeleteRecordSet;
    HRESULT (__stdcall *QueryBySubject)(ELISH_WINBIO_PIPELINE *, ELISH_WINBIO_IDENTITY *, uint8_t);
    HRESULT (__stdcall *QueryByContent)(ELISH_WINBIO_PIPELINE *, uint8_t, uint32_t *, SIZE_T);
    HRESULT (__stdcall *GetRecordCount)(ELISH_WINBIO_PIPELINE *, SIZE_T *);
    HRESULT (__stdcall *FirstRecord)(ELISH_WINBIO_PIPELINE *);
    HRESULT (__stdcall *NextRecord)(ELISH_WINBIO_PIPELINE *);
    HRESULT (__stdcall *GetCurrentRecord)(ELISH_WINBIO_PIPELINE *, ELISH_WINBIO_STORAGE_RECORD *);
    void *ControlUnit;
    void *ControlUnitPrivileged;
} ELISH_WINBIO_STORAGE_INTERFACE;

struct _ELISH_WINBIO_PIPELINE {
    HANDLE SensorHandle;
    HANDLE EngineHandle;
    HANDLE StorageHandle;
    void  *SensorInterface;
    void  *EngineInterface;
    ELISH_WINBIO_STORAGE_INTERFACE *StorageInterface;
    void  *SensorContext;
    void  *EngineContext;
    void  *StorageContext;
    void  *FrameworkInterface;
};

typedef struct _ELISH_ENGINE_CTX {
    BOOLEAN           enroll_active;
    BOOLEAN           has_token;
    BOOLEAN           enroll_complete;
    HRESULT           last_enroll_hr;
    uint32_t          last_reject_detail;
    uint8_t          *pending_record; /* wrapped template; retry AddRecord without repeating TA END */
    SIZE_T            pending_bytes;
    uint8_t          *match_payload;
    SIZE_T            match_payload_bytes;
    uint8_t           hash[32];
    uint8_t           enrollment_reference[16];
    ELISH_FP_CAPTURE_TOKEN last_token;
} ELISH_ENGINE_CTX;

static HRESULT send_vendor(ELISH_WINBIO_PIPELINE *p, ULONG code, void *in_buf, DWORD in_sz, void *out_buf, DWORD out_sz, DWORD *ret_sz) {
    DWORD local_ret = 0;
    if (ret_sz) *ret_sz = 0;
    if (!p || !p->SensorHandle || p->SensorHandle == INVALID_HANDLE_VALUE) return ELISH_WINBIO_E_DEVICE_FAILURE;
    ELISH_OVERLAPPED ov = {0};
    ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!ov.hEvent) return ELISH_WINBIO_E_DEVICE_FAILURE;
    /* A synchronous completion already supplies the byte count. Never
     * resubmit a state-changing command after an ambiguous failure. */
    BOOL ok = DeviceIoControl(p->SensorHandle, code, in_buf, in_sz, out_buf, out_sz, &local_ret, &ov);
    DWORD err = ok ? 0 : GetLastError();
    if (err == 997U /* ERROR_IO_PENDING */) {
        ok = GetOverlappedResult(p->SensorHandle, &ov, &local_ret, TRUE);
        err = ok ? 0 : GetLastError();
    }
    CloseHandle(ov.hEvent);
    if (!ok) return err ? HRESULT_FROM_WIN32(err) : ELISH_WINBIO_E_DEVICE_FAILURE;
    if (local_ret > out_sz || (code != IOCTL_ELISH_FP_COMMIT_ENROLL && local_ret != out_sz))
        return ELISH_WINBIO_E_DEVICE_FAILURE;
    if (out_sz) {
        DWORD payload;
        if (!out_buf || local_ret < sizeof(payload)) return ELISH_WINBIO_E_DEVICE_FAILURE;
        memcpy(&payload, out_buf, sizeof(payload));
        if (payload != local_ret) return ELISH_WINBIO_E_DEVICE_FAILURE;
    }
    if (ret_sz) *ret_sz = local_ret;
    return ELISH_S_OK;
}

static int no_records(HRESULT hr) {
    return hr==ELISH_WINBIO_E_DATABASE_NO_RESULTS||hr==ELISH_WINBIO_E_DATABASE_NO_SUCH_RECORD||hr==ELISH_WINBIO_E_DATABASE_NO_MORE_RECORDS;
}
static HRESULT sync_gallery(ELISH_WINBIO_PIPELINE *p) {
    ELISH_FP_GALLERY gallery={sizeof(gallery),0,{0}};uint32_t index=0;SIZE_T count=0;
    if(!p->StorageInterface)return ELISH_E_INVALIDARG;
    HRESULT hr=p->StorageInterface->QueryByContent(p,WINBIO_SUBTYPE_ANY,&index,1);
    if(hr<0&&!no_records(hr))return hr;
    if(hr>=0) {
        hr=p->StorageInterface->GetRecordCount(p,&count);if(hr<0)return hr;
        if(count>ELISH_FP_GALLERY_MAX)return ELISH_WINBIO_E_DEVICE_FAILURE;
        /* An empty successful query has no current record. The standard
         * adapter may accept FirstRecord and reject GetCurrentRecord with
         * NO_SUCH_RECORD; count zero must not enter that cursor path. */
        if(count) {
            hr=p->StorageInterface->FirstRecord(p);
            while(hr>=0) {
                ELISH_WINBIO_STORAGE_RECORD record={0};ELISH_RECORD_HEADER identity;
                hr=p->StorageInterface->GetCurrentRecord(p,&record);if(hr<0)return hr;
                if(gallery.Count>=count||!ElishRecordRead(record.TemplateBlob,record.TemplateBlobSize,&identity))return ELISH_WINBIO_E_DEVICE_FAILURE;
                /* The kernel validates uniqueness for Goodix's shared gallery.
                 * FPC IDs belong to separate per-record databases and may repeat. */
                gallery.Fingers[gallery.Count++]=identity.FingerId;
                hr=p->StorageInterface->NextRecord(p);
            }
            if(!no_records(hr))return hr;
        }
        if(gallery.Count!=count)return ELISH_WINBIO_E_DEVICE_FAILURE;
    }
    return send_vendor(p,IOCTL_ELISH_FP_SYNC_GALLERY,&gallery,sizeof(gallery),NULL,0,NULL);
}

static HRESULT __stdcall EngAttach(ELISH_WINBIO_PIPELINE *p) {
    if (!p) return ELISH_E_INVALIDARG;
    ELISH_ENGINE_CTX *ctx = (ELISH_ENGINE_CTX *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(ELISH_ENGINE_CTX));
    if (!ctx) return ELISH_E_OUTOFMEMORY;
    p->EngineContext = ctx;
    return ELISH_S_OK;
}

static void reset_context(ELISH_ENGINE_CTX *ctx) {
    if (ctx->pending_record) {
        memset(ctx->pending_record, 0, ctx->pending_bytes);
        HeapFree(GetProcessHeap(), 0, ctx->pending_record);
    }
    if(ctx->match_payload){
        volatile uint8_t* data=ctx->match_payload;
        for(SIZE_T i=0;i<ctx->match_payload_bytes;i++)data[i]=0;
        HeapFree(GetProcessHeap(),0,ctx->match_payload);
    }
    memset(ctx, 0, sizeof(*ctx));
}

static HRESULT __stdcall EngDiscardEnrollment(ELISH_WINBIO_PIPELINE *p) {
    if (!p || !p->EngineContext) return ELISH_E_INVALIDARG;
    ELISH_ENGINE_CTX *ctx = p->EngineContext;
    BOOLEAN was_active=ctx->enroll_active;
    if (ctx->enroll_active) {
        HRESULT hr = send_vendor(p, IOCTL_ELISH_FP_DISCARD_ENROLL, NULL, 0, NULL, 0, NULL);
        if (hr < 0) {
            ctx->has_token = ctx->enroll_complete = FALSE;
            ctx->last_reject_detail = 0;
            return ctx->last_enroll_hr = hr;
        }
    }
    reset_context(ctx);
    return was_active?sync_gallery(p):ELISH_S_OK;
}

static HRESULT __stdcall EngClearContext(ELISH_WINBIO_PIPELINE *p) {
    return EngDiscardEnrollment(p);
}

static HRESULT __stdcall EngDetach(ELISH_WINBIO_PIPELINE *p) {
    if (!p) return ELISH_E_INVALIDARG;
    if (!p->EngineContext) return ELISH_S_OK;
    HRESULT hr = EngClearContext(p);
    if (hr < 0) reset_context(p->EngineContext); /* file cleanup is the final backstop */
    HeapFree(GetProcessHeap(), 0, p->EngineContext);
    p->EngineContext = NULL;
    return hr;
}

static HRESULT __stdcall EngQueryPreferredFormat(ELISH_WINBIO_PIPELINE *p, ELISH_WINBIO_REGISTERED_FORMAT *std_fmt, ELISH_GUID *vendor_fmt) {
    (void)p;
    if (!std_fmt || !vendor_fmt) return ELISH_E_INVALIDARG;
    std_fmt->Owner = 0;
    std_fmt->Type = 0;
    *vendor_fmt = kElishFpCaptureFormat;
    return ELISH_S_OK;
}

static HRESULT __stdcall EngQueryIndexVectorSize(ELISH_WINBIO_PIPELINE *p, SIZE_T *cnt) {
    (void)p;
    if (!cnt) return ELISH_E_INVALIDARG;
    *cnt = 1;
    return ELISH_S_OK;
}

static HRESULT __stdcall EngQueryHashAlgorithms(ELISH_WINBIO_PIPELINE *p, SIZE_T *cnt, SIZE_T *buf_sz, uint8_t **alg) {
    if (!cnt || !buf_sz || !alg) return ELISH_E_INVALIDARG;
    *cnt = 0;
    *buf_sz = 0;
    *alg = NULL;
    if(!p||!p->EngineContext)return ELISH_E_INVALIDARG;
    *cnt=1;*buf_sz=sizeof(HashOids);*alg=HashOids;
    return ELISH_S_OK;
}

static HRESULT __stdcall EngSetHashAlgorithm(ELISH_WINBIO_PIPELINE *p, SIZE_T sz, uint8_t *buf) {
    if(!p||!p->EngineContext||!buf||sz!=sizeof(HashOids)-1||memcmp(buf,HashOids,sz))return ELISH_E_INVALIDARG;
    return ELISH_S_OK;
}
static HRESULT digest_template(const uint8_t* data,SIZE_T bytes,uint8_t output[32]) {
    void* algorithm=NULL;
    if(!data||!bytes||bytes>0xffffffffu)return ELISH_E_INVALIDARG;
    int32_t status=BCryptOpenAlgorithmProvider(&algorithm,(const uint16_t*)L"SHA256",NULL,0);
    if(status>=0){status=BCryptHash(algorithm,NULL,0,(uint8_t*)data,(ULONG)bytes,output,32);BCryptCloseAlgorithmProvider(algorithm,0);}
    if(status<0){memset(output,0,32);return (HRESULT)((uint32_t)status|0x10000000u);}
    return ELISH_S_OK;
}

static HRESULT __stdcall EngQuerySampleHint(ELISH_WINBIO_PIPELINE *p, SIZE_T *hint) {
    (void)p;
    if (!hint) return ELISH_E_INVALIDARG;
    *hint = ELISH_FP_ENROLL_SAMPLES; /* fingerprint backend side-mounted sensor TA starts at remaining=26 (0x1A) */
    return ELISH_S_OK;
}

static HRESULT __stdcall EngAcceptSampleData(ELISH_WINBIO_PIPELINE *p, ELISH_WINBIO_BIR *bir, SIZE_T bir_sz, uint8_t purpose, uint32_t *reject_detail) {
    (void)purpose; /* the sensor may refine the framework purpose */
    if (reject_detail) *reject_detail = 0;
    if (!p || !p->EngineContext) return ELISH_E_INVALIDARG;
    ELISH_ENGINE_CTX *ctx = p->EngineContext;
    ctx->has_token = FALSE;
    memset(&ctx->last_token, 0, sizeof(ctx->last_token));
    ELISH_FP_CAPTURE_BIR *cb = (ELISH_FP_CAPTURE_BIR *)bir;
    if (!cb || bir_sz < sizeof(*cb) ||
        cb->Bir.HeaderBlock.Offset != offsetof(ELISH_FP_CAPTURE_BIR, Header) ||
        cb->Bir.HeaderBlock.Size != sizeof(cb->Header) ||
        cb->Bir.StandardDataBlock.Offset != offsetof(ELISH_FP_CAPTURE_BIR, Token) ||
        cb->Bir.StandardDataBlock.Size != sizeof(cb->Token) ||
        cb->Token.PayloadSize != sizeof(cb->Token) ||
        cb->Header.Purpose != cb->Token.Purpose)
        return ELISH_E_INVALIDARG;
    HRESULT hr = send_vendor(p, IOCTL_ELISH_FP_VALIDATE_CAPTURE, &cb->Token, sizeof(cb->Token), NULL, 0, NULL);
    if (hr >= 0) {
        ctx->last_token = cb->Token;
        ctx->has_token = TRUE;
    }
    return hr;
}

static HRESULT __stdcall EngExportEngineData(ELISH_WINBIO_PIPELINE *p, uint8_t flags, ELISH_WINBIO_BIR **bir, SIZE_T *bir_sz) {
    (void)p; (void)flags;
    if (bir) *bir = NULL;
    if (bir_sz) *bir_sz = 0;
    return ELISH_E_NOTIMPL;
}

static HRESULT match_records(ELISH_WINBIO_PIPELINE *p, ELISH_WINBIO_IDENTITY *subject, uint8_t subfactor,
                             ELISH_WINBIO_IDENTITY *out_id, uint8_t *out_sub, BOOLEAN *matched, uint32_t *reject_out) {
    *matched = FALSE;
    if (reject_out) *reject_out = 0;
    memset(out_id, 0, sizeof(*out_id));
    *out_sub = WINBIO_SUBTYPE_NO_INFORMATION;
    if (!p || !p->EngineContext || !p->StorageInterface) return ELISH_E_INVALIDARG;

    ELISH_ENGINE_CTX *ctx = (ELISH_ENGINE_CTX *)p->EngineContext;
    if(ctx->match_payload){
        volatile uint8_t* wipe=ctx->match_payload;
        for(SIZE_T i=0;i<ctx->match_payload_bytes;i++)wipe[i]=0;
        HeapFree(GetProcessHeap(),0,ctx->match_payload);ctx->match_payload=NULL;ctx->match_payload_bytes=0;
    }
    memset(ctx->hash,0,sizeof(ctx->hash));
    if (!ctx->has_token) return ELISH_WINBIO_E_BAD_CAPTURE;

    uint32_t idx_vec[1] = { 0 };
    HRESULT hr = subject
        ? p->StorageInterface->QueryBySubject(p, subject, subfactor)
        : p->StorageInterface->QueryByContent(p, subfactor, idx_vec, 1);
    if (hr == ELISH_WINBIO_E_DATABASE_NO_RESULTS || hr == ELISH_WINBIO_E_DATABASE_NO_SUCH_RECORD) {
        ctx->has_token = FALSE;
        return ELISH_S_OK;
    }
    if (hr < 0) return hr;

    typedef struct { ELISH_WINBIO_IDENTITY id; uint8_t sub; uint8_t reference[16]; uint8_t* payload; SIZE_T payload_bytes; } CAND_ID;
    HANDLE heap = GetProcessHeap();
    DWORD req_cap = ELISH_FP_INITIAL_MATCH_BUF_BYTES;
    uint8_t *req = (uint8_t *)HeapAlloc(heap, HEAP_ZERO_MEMORY, req_cap);
    CAND_ID *cands = (CAND_ID *)HeapAlloc(heap, HEAP_ZERO_MEMORY, sizeof(CAND_ID) * ELISH_FP_MAX_CANDIDATES);
    if (!req || !cands) {
        if (req) HeapFree(heap, 0, req);
        if (cands) HeapFree(heap, 0, cands);
        return ELISH_E_OUTOFMEMORY;
    }

    ELISH_FP_MATCH_REQUEST hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.Token = ctx->last_token;
    /* Only allow ghost-template pruning on full-gallery Identify (never on single-subject Verify!). */
    if (subject == NULL && subfactor == WINBIO_SUBTYPE_ANY) {
        hdr.Flags = ELISH_FP_MATCH_FLAG_ALLOW_PRUNE;
    }
    DWORD bytes = (DWORD)sizeof(hdr);
    hr = p->StorageInterface->FirstRecord(p);
    while (hr >= 0) {
        ELISH_WINBIO_STORAGE_RECORD rec;
        memset(&rec, 0, sizeof(rec));
        hr = p->StorageInterface->GetCurrentRecord(p, &rec);
        if (hr < 0) break;
        if(hdr.CandidateCount>=ELISH_FP_MAX_CANDIDATES){hr=ELISH_WINBIO_E_DEVICE_FAILURE;break;}
        ELISH_RECORD_HEADER record;
        if(!rec.Identity||!ElishRecordRead(rec.TemplateBlob,rec.TemplateBlobSize,&record)||
           (rec.PayloadBlobSize&&!rec.PayloadBlob)||rec.PayloadBlobSize>ELISH_FP_MAX_DATABASE_BYTES){hr=ELISH_WINBIO_E_DEVICE_FAILURE;break;}
        {
            SIZE_T need = (SIZE_T)bytes + sizeof(ELISH_FP_MATCH_CANDIDATE) + record.DatabaseBytes;
            if (need > req_cap && need <= ELISH_FP_MAX_DATABASE_BYTES) {
                uint8_t *grown = (uint8_t *)HeapAlloc(heap, HEAP_ZERO_MEMORY, ELISH_FP_MAX_DATABASE_BYTES);
                if (!grown) {
                    hr = ELISH_E_OUTOFMEMORY;
                    break;
                }
                memcpy(grown, req, bytes);
                HeapFree(heap, 0, req);
                req = grown;
                req_cap = ELISH_FP_MAX_DATABASE_BYTES;
            }
            if(need>req_cap){hr=ELISH_E_OUTOFMEMORY;break;}
            if (need <= req_cap) {
                CAND_ID *ci = &cands[hdr.CandidateCount];
                ci->id = *rec.Identity;
                ci->sub = rec.SubFactor;
                memcpy(ci->reference,record.Reference,sizeof(ci->reference));
                if(rec.PayloadBlobSize){
                    ci->payload=HeapAlloc(heap,0,rec.PayloadBlobSize);
                    if(!ci->payload){hr=ELISH_E_OUTOFMEMORY;break;}
                    memcpy(ci->payload,rec.PayloadBlob,rec.PayloadBlobSize);ci->payload_bytes=rec.PayloadBlobSize;
                }
                ELISH_FP_MATCH_CANDIDATE mc;
                mc.FingerId = record.FingerId;
                mc.DatabaseBytes = record.DatabaseBytes;
                memcpy(req + bytes, &mc, sizeof(mc));
                bytes += (DWORD)sizeof(mc);
                memcpy(req + bytes, rec.TemplateBlob+sizeof(record), mc.DatabaseBytes);
                bytes += mc.DatabaseBytes;
                hdr.CandidateCount++;
            }
        }
        hr = p->StorageInterface->NextRecord(p);
    }
    if (hr == ELISH_WINBIO_E_DATABASE_NO_MORE_RECORDS || hr == ELISH_WINBIO_E_DATABASE_NO_RESULTS ||
        hr == ELISH_WINBIO_E_DATABASE_NO_SUCH_RECORD) hr = ELISH_S_OK;

    if (hr >= 0 && hdr.CandidateCount > 0) {
        memcpy(req, &hdr, sizeof(hdr));
        ELISH_FP_IDENTIFY_RESULT res;
        memset(&res, 0, sizeof(res));
        hr = send_vendor(p, IOCTL_ELISH_FP_IDENTIFY, req, bytes, &res, sizeof(res), NULL);
        if (hr >= 0 && res.Matched == 1 && res.CandidateIndex < hdr.CandidateCount) {
            CAND_ID* found=&cands[res.CandidateIndex];
            hr=digest_template(found->reference,sizeof(found->reference),ctx->hash);
            if(hr>=0){
                ctx->match_payload=found->payload;ctx->match_payload_bytes=found->payload_bytes;found->payload=NULL;
                *out_id = found->id;*out_sub = found->sub;*matched = TRUE;
            }
        } else if (hr >= 0 && res.RejectDetail != 0 && reject_out) {
            *reject_out = res.RejectDetail;
        }
    }
    ctx->has_token = FALSE;
    memset(&ctx->last_token, 0, sizeof(ctx->last_token));
    for(ULONG i=0;i<ELISH_FP_MAX_CANDIDATES;i++)if(cands[i].payload){
        volatile uint8_t* wipe=cands[i].payload;
        for(SIZE_T j=0;j<cands[i].payload_bytes;j++)wipe[j]=0;
        HeapFree(heap,0,cands[i].payload);
    }
    memset(req,0,bytes);
    HeapFree(heap, 0, req);
    HeapFree(heap, 0, cands);
    return hr;
}

static HRESULT __stdcall EngVerifyFeatureSet(ELISH_WINBIO_PIPELINE *p, ELISH_WINBIO_IDENTITY *id, uint8_t sub,
                                             BOOLEAN *match, uint8_t **payload, SIZE_T *payload_sz,
                                             uint8_t **hash, SIZE_T *hash_sz, uint32_t *reject) {
    if (payload) *payload = NULL;
    if (payload_sz) *payload_sz = 0;
    if (hash) *hash = NULL;
    if (hash_sz) *hash_sz = 0;
    if (reject) *reject = 0;
    if (!p || !id || !match) return ELISH_E_INVALIDARG;
    ELISH_WINBIO_IDENTITY found_id;
    uint8_t found_sub = 0;
    uint32_t rej_det = 0;
    HRESULT hr = match_records(p, id, sub, &found_id, &found_sub, match, &rej_det);
    if (hr >= 0 && !(*match)) {
        if (rej_det != 0) {
            if (reject) *reject = rej_det;
            return ELISH_WINBIO_E_BAD_CAPTURE;
        }
        return ELISH_WINBIO_E_NO_MATCH;
    }
    if(hr>=0&&*match){
        ELISH_ENGINE_CTX* ctx=p->EngineContext;
        if(payload)*payload=ctx->match_payload;if(payload_sz)*payload_sz=ctx->match_payload_bytes;
        if(hash)*hash=ctx->hash;if(hash_sz)*hash_sz=sizeof(ctx->hash);
    }
    return hr;
}

static HRESULT __stdcall EngIdentifyFeatureSet(ELISH_WINBIO_PIPELINE *p, ELISH_WINBIO_IDENTITY *id,
                                               uint8_t *out_sub, uint8_t **payload, SIZE_T *payload_sz,
                                               uint8_t **hash, SIZE_T *hash_sz, uint32_t *reject) {
    if (payload) *payload = NULL;
    if (payload_sz) *payload_sz = 0;
    if (hash) *hash = NULL;
    if (hash_sz) *hash_sz = 0;
    if (reject) *reject = 0;
    if (!p || !id || !out_sub || !p->StorageInterface) {
        return ELISH_E_INVALIDARG;
    }
    BOOLEAN matched = FALSE;
    uint32_t rej_det = 0;
    HRESULT hr = match_records(p, NULL, WINBIO_SUBTYPE_ANY, id, out_sub, &matched, &rej_det);
    if (hr < 0) return hr;
    if (matched) {
        ELISH_ENGINE_CTX* ctx=p->EngineContext;
        if(payload)*payload=ctx->match_payload;if(payload_sz)*payload_sz=ctx->match_payload_bytes;
        if(hash)*hash=ctx->hash;if(hash_sz)*hash_sz=sizeof(ctx->hash);
        return ELISH_S_OK;
    }
    if (rej_det != 0) {
        if (reject) *reject = rej_det;
        return ELISH_WINBIO_E_BAD_CAPTURE;
    }
    return ELISH_WINBIO_E_UNKNOWN_ID;
}

static HRESULT __stdcall EngCreateEnrollment(ELISH_WINBIO_PIPELINE *p) {

    if (!p || !p->EngineContext) return ELISH_E_INVALIDARG;
    ELISH_ENGINE_CTX *ctx = (ELISH_ENGINE_CTX *)p->EngineContext;
    if (ctx->enroll_active) {
        HRESULT hr = EngDiscardEnrollment(p);
        if (hr < 0) return hr;
    }
    reset_context(ctx);
    HRESULT gallery=sync_gallery(p);if(gallery<0)return gallery;
    /* WBF authorizes the enrollment; Gatekeeper issues a genuine HAT using
     * a random installation credential held in LSA private data. */
    ELISH_AUTH_CREDENTIAL credential;
    HRESULT auth=ElishCredentialRead(&credential);

    if(auth>=0&&!credential.HandleBytes) {
        auth=send_vendor(p,IOCTL_ELISH_FP_PREPARE_CREDENTIAL,&credential,sizeof(credential),&credential,sizeof(credential),NULL);
        if(auth>=0)auth=ElishCredentialSave(&credential);
    }
    if(auth>=0) auth=send_vendor(p,IOCTL_ELISH_FP_AUTHORIZE_ENROLL,&credential,sizeof(credential),&credential,sizeof(credential),NULL);

    {volatile uint8_t* secret=(volatile uint8_t*)&credential;for(SIZE_T i=0;i<sizeof(credential);i++)secret[i]=0;}
    if(auth<0){(void)send_vendor(p,IOCTL_ELISH_FP_DISCARD_ENROLL,NULL,0,NULL,0,NULL);return auth;}
    ELISH_FP_BEGIN_ENROLL req = { (uint32_t)sizeof(req), WINBIO_SUBTYPE_NO_INFORMATION };
    HRESULT hr = send_vendor(p, IOCTL_ELISH_FP_BEGIN_ENROLL, &req, sizeof(req), NULL, 0, NULL);

    if (hr >= 0) {
        int32_t rng=BCryptGenRandom(NULL,ctx->enrollment_reference,sizeof(ctx->enrollment_reference),2u);
        if(rng<0){(void)send_vendor(p,IOCTL_ELISH_FP_DISCARD_ENROLL,NULL,0,NULL,0,NULL);return (HRESULT)((uint32_t)rng|0x10000000u);}
        ctx->enroll_active = TRUE;
        ctx->last_enroll_hr = ELISH_WINBIO_I_MORE_DATA;
    }
    if(hr<0)(void)send_vendor(p,IOCTL_ELISH_FP_DISCARD_ENROLL,NULL,0,NULL,0,NULL);
    return hr;
}

static HRESULT __stdcall EngUpdateEnrollment(ELISH_WINBIO_PIPELINE *p, uint32_t *reject) {

    if (reject) *reject = 0;
    if (!p || !p->EngineContext) return ELISH_E_INVALIDARG;
    ELISH_ENGINE_CTX *ctx = (ELISH_ENGINE_CTX *)p->EngineContext;
    if (!ctx->enroll_active || ctx->enroll_complete || ctx->pending_record)
        return ELISH_WINBIO_E_INVALID_DEVICE_STATE;
    ctx->last_reject_detail = 0;
    if (!ctx->has_token) return ctx->last_enroll_hr = ELISH_WINBIO_E_INVALID_DEVICE_STATE;
    ctx->has_token = FALSE;
    ELISH_FP_ENROLL_STATUS st = {0};
    HRESULT hr = send_vendor(p, IOCTL_ELISH_FP_UPDATE_ENROLL, NULL, 0, &st, sizeof(st), NULL);

    if (hr < 0) return ctx->last_enroll_hr = hr;
    hr = st.WinBioHresult;

    if ((hr == ELISH_S_OK && (st.Remaining || st.RejectDetail)) ||
        (hr > 0 && (hr != ELISH_WINBIO_I_MORE_DATA || !st.Remaining)))
        hr = ELISH_WINBIO_E_DEVICE_FAILURE;
    if (hr == ELISH_WINBIO_E_BAD_CAPTURE) {
        ctx->last_reject_detail = st.RejectDetail ? st.RejectDetail : WINBIO_FP_POOR_QUALITY;
        if (reject) *reject = ctx->last_reject_detail;
    }
    ctx->enroll_complete = hr == ELISH_S_OK;
    return ctx->last_enroll_hr = hr;
}

static HRESULT __stdcall EngGetEnrollmentStatus(ELISH_WINBIO_PIPELINE *p, uint32_t *reject) {
    if (reject) *reject = 0;
    if (!p) return ELISH_E_INVALIDARG;
    ELISH_ENGINE_CTX *ctx = p->EngineContext;
    if (!ctx || !ctx->enroll_active) return ELISH_WINBIO_E_INVALID_DEVICE_STATE;
    if (reject) *reject = ctx->last_reject_detail;
    if (ctx->enroll_complete) return ELISH_S_OK;
    return ctx->last_enroll_hr ? ctx->last_enroll_hr : ELISH_WINBIO_I_MORE_DATA;
}

static HRESULT __stdcall EngGetEnrollmentHash(ELISH_WINBIO_PIPELINE *p, uint8_t **hash, SIZE_T *hash_sz) {
    if (hash) *hash = NULL;
    if (hash_sz) *hash_sz = 0;
    if(!p||!p->EngineContext||!hash||!hash_sz)return ELISH_E_INVALIDARG;
    ELISH_ENGINE_CTX* ctx=p->EngineContext;
    if(!ctx->enroll_active||!ctx->enroll_complete)return ELISH_WINBIO_E_INVALID_DEVICE_STATE;
    /* Hash the opaque persistent reference, as used by match-on-chip WBF
     * adapters. This is not an image hash, HAT, or authentication signature. */
    HRESULT hr=digest_template(ctx->enrollment_reference,sizeof(ctx->enrollment_reference),ctx->hash);
    if(hr>=0){*hash=ctx->hash;*hash_sz=sizeof(ctx->hash);}
    return hr;
}

static HRESULT __stdcall EngCheckForDuplicate(ELISH_WINBIO_PIPELINE *p, ELISH_WINBIO_IDENTITY *id, uint8_t *sub, BOOLEAN *dup) {
    if (id) memset(id, 0, sizeof(*id));
    if (sub) *sub = WINBIO_SUBTYPE_NO_INFORMATION;
    if (dup) *dup = FALSE;
    if (!p || !p->EngineContext || !id || !sub || !dup) return ELISH_E_INVALIDARG;
    ELISH_ENGINE_CTX *ctx = p->EngineContext;
    if (!ctx->enroll_active || !ctx->enroll_complete || ctx->last_enroll_hr != ELISH_S_OK)
        return ELISH_WINBIO_E_INVALID_DEVICE_STATE;
    /* Goodix rejects a duplicate during acquisition. Do not report a
     * successful duplicate check for an incomplete or failed enrollment. */
    return ELISH_S_OK;
}

static HRESULT __stdcall EngCommitEnrollment(ELISH_WINBIO_PIPELINE *p, ELISH_WINBIO_IDENTITY *id, uint8_t sub, uint8_t *payload, SIZE_T payload_sz) {
    if (!p || !p->EngineContext || !p->StorageInterface || !id) {
        return ELISH_E_INVALIDARG;
    }
    if((payload_sz&&!payload)||payload_sz>ELISH_FP_MAX_DATABASE_BYTES){
        return ELISH_E_INVALIDARG;
    }
    if(id->Type!=WINBIO_ID_TYPE_SID){
        return ELISH_E_INVALIDARG;
    }
    if(id->Value.AccountSid.Size<8||id->Value.AccountSid.Size>sizeof(id->Value.AccountSid.Data)){
        return ELISH_E_INVALIDARG;
    }
    /* WBF can enroll an unspecified finger (ANSI 381 UNKNOWN == 0).
     * Preserve its subtype instead of requiring an anatomical position.
     * ANY is a query wildcard and cannot identify a stored enrollment. */
    if(sub==WINBIO_SUBTYPE_ANY){
        return ELISH_E_INVALIDARG;
    }
    ELISH_ENGINE_CTX *ctx = (ELISH_ENGINE_CTX *)p->EngineContext;
    if (!ctx->enroll_active || !ctx->enroll_complete) return ELISH_WINBIO_E_INVALID_DEVICE_STATE;
    if (!ctx->pending_record) {
        /* Reserve the extra wrapper bytes before committing the TA. */
        uint8_t* allocation=HeapAlloc(GetProcessHeap(),HEAP_ZERO_MEMORY,ELISH_FP_COMMIT_BUF_BYTES+sizeof(ELISH_RECORD_HEADER));
        if (!allocation) return ELISH_E_OUTOFMEMORY;
        ELISH_FP_ENROLL_COMMIT* cm=(void*)allocation;
        DWORD bytes = 0;
        HRESULT hr = send_vendor(p, IOCTL_ELISH_FP_COMMIT_ENROLL, NULL, 0, cm, ELISH_FP_COMMIT_BUF_BYTES, &bytes);

        if (hr < 0 || bytes <= sizeof(*cm) || cm->DatabaseBytes != bytes - sizeof(*cm) ||
            !cm->FingerId || cm->TemplateId != 0xe1158250u) {
            memset(allocation,0,ELISH_FP_COMMIT_BUF_BYTES+sizeof(ELISH_RECORD_HEADER));HeapFree(GetProcessHeap(), 0, allocation);
            return hr < 0 ? hr : ELISH_WINBIO_E_DEVICE_FAILURE;
        }
        ELISH_RECORD_HEADER header={ELISH_RECORD_MAGIC,ELISH_RECORD_VERSION,cm->TemplateId,cm->FingerId,cm->DatabaseBytes,{0}};
        memcpy(header.Reference,ctx->enrollment_reference,sizeof(header.Reference));
        memmove(allocation+sizeof(header),cm+1,cm->DatabaseBytes);
        memcpy(allocation,&header,sizeof(header));
        ctx->pending_record = allocation;ctx->pending_bytes=sizeof(header)+header.DatabaseBytes;
    }
    uint32_t index = 0;
    ELISH_WINBIO_STORAGE_RECORD srec = {
        .Identity = id, .SubFactor = sub, .IndexVector = &index, .IndexElementCount = 1,
        .TemplateBlob = ctx->pending_record, .TemplateBlobSize = ctx->pending_bytes,
        .PayloadBlob = payload, .PayloadBlobSize = payload_sz
    };
    HRESULT hr = p->StorageInterface->AddRecord(p, &srec);

    if (hr >= 0) reset_context(ctx);
    return hr;
}

static HRESULT __stdcall EngControlUnit(ELISH_WINBIO_PIPELINE *p, uint32_t c, uint8_t *i, SIZE_T is, uint8_t *o, SIZE_T os, SIZE_T *rs, uint32_t *od) {
    (void)p; (void)c; (void)i; (void)is; (void)o; (void)os; (void)rs; (void)od;
    return ELISH_E_NOTIMPL;
}

static HRESULT __stdcall EngControlUnitPriv(ELISH_WINBIO_PIPELINE *p, uint32_t c, uint8_t *i, SIZE_T is, uint8_t *o, SIZE_T os, SIZE_T *rs, uint32_t *od) {
    (void)p; (void)c; (void)i; (void)is; (void)o; (void)os; (void)rs; (void)od;
    return ELISH_E_NOTIMPL;
}

typedef struct _ELISH_WINBIO_ENGINE_INTERFACE {
    uint32_t Version;
    uint32_t Type;
    SIZE_T   Size;
    ELISH_GUID  AdapterId;
    void *Attach;
    void *Detach;
    void *ClearContext;
    void *QueryPreferredFormat;
    void *QueryIndexVectorSize;
    void *QueryHashAlgorithms;
    void *SetHashAlgorithm;
    void *QuerySampleHint;
    void *AcceptSampleData;
    void *ExportEngineData;
    void *VerifyFeatureSet;
    void *IdentifyFeatureSet;
    void *CreateEnrollment;
    void *UpdateEnrollment;
    void *GetEnrollmentStatus;
    void *GetEnrollmentHash;
    void *CheckForDuplicate;
    void *CommitEnrollment;
    void *DiscardEnrollment;
    void *ControlUnit;
    void *ControlUnitPrivileged;
} ELISH_WINBIO_ENGINE_INTERFACE;


static ELISH_WINBIO_ENGINE_INTERFACE g_EngineInterface = {
    .Version = WINBIO_ENGINE_INTERFACE_VERSION_1,
    .Type = 2, /* WINBIO_ADAPTER_TYPE_ENGINE */
    .Size = sizeof(ELISH_WINBIO_ENGINE_INTERFACE),
    .AdapterId = { 0xE1158250u, 0x0102u, 0x454Eu, { 0x47, 0x49, 0x4E, 0x45, 0x30, 0x30, 0x30, 0x31 } },
    .Attach = (void *)EngAttach,
    .Detach = (void *)EngDetach,
    .ClearContext = (void *)EngClearContext,
    .QueryPreferredFormat = (void *)EngQueryPreferredFormat,
    .QueryIndexVectorSize = (void *)EngQueryIndexVectorSize,
    .QueryHashAlgorithms = (void *)EngQueryHashAlgorithms,
    .SetHashAlgorithm = (void *)EngSetHashAlgorithm,
    .QuerySampleHint = (void *)EngQuerySampleHint,
    .AcceptSampleData = (void *)EngAcceptSampleData,
    .ExportEngineData = (void *)EngExportEngineData,
    .VerifyFeatureSet = (void *)EngVerifyFeatureSet,
    .IdentifyFeatureSet = (void *)EngIdentifyFeatureSet,
    .CreateEnrollment = (void *)EngCreateEnrollment,
    .UpdateEnrollment = (void *)EngUpdateEnrollment,
    .GetEnrollmentStatus = (void *)EngGetEnrollmentStatus,
    .GetEnrollmentHash = (void *)EngGetEnrollmentHash,
    .CheckForDuplicate = (void *)EngCheckForDuplicate,
    .CommitEnrollment = (void *)EngCommitEnrollment,
    .DiscardEnrollment = (void *)EngDiscardEnrollment,
    .ControlUnit = (void *)EngControlUnit,
    .ControlUnitPrivileged = (void *)EngControlUnitPriv,
};

__declspec(dllexport) HRESULT __stdcall WbioQueryEngineInterface(ELISH_WINBIO_ENGINE_INTERFACE **EngineInterface) {

    if (!EngineInterface) return ELISH_E_INVALIDARG;
    *EngineInterface = &g_EngineInterface;
    return ELISH_S_OK;
}

BOOL __stdcall DllMain(HANDLE mod, DWORD reason, LPVOID reserved) {
    (void)mod; (void)reason; (void)reserved;
    return TRUE;
}
