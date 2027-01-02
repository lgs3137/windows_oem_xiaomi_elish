/* SPDX-License-Identifier: GPL-2.0-only */
/* SM8250 camera client of the shared QCOM2509 provider.
 * Never install SMRs or edit context banks. The provider owns translation. */
#include "elish_camera.h"
#define CAMERA_CB 21u
/* FSR[10:9] is the translation format, not a fault status. */
#define CB_FAULT_BITS 0xc00001feu
#define WINDOW 0x30000000ull
#define SPAN 0x04000000ull
#define ARENA ((CAM_FRAME_BYTES + 0x10000u + PAGE_SIZE - 1u) & ~(PAGE_SIZE - 1u))
#define SMMU_BASE 0x15000000ull
C_ASSERT(ELISHCAM_BYTES == 0x264000u);
C_ASSERT(ELISHCAM_DEPTH_BIN_STRIDE >= ELISHCAM_DEPTH_BIN_WIDTH*5/4 && (ELISHCAM_DEPTH_BIN_STRIDE&15)==0);
C_ASSERT(ELISHCAM_DEPTH_STRIDE >= ELISHCAM_DEPTH_WIDTH*5/4 && (ELISHCAM_DEPTH_STRIDE&15)==0);
C_ASSERT(ELISHCAM_REAR_STRIDE >= ELISHCAM_REAR_WIDTH*5/4);
C_ASSERT((ELISHCAM_REAR_STRIDE & 15)==0);
C_ASSERT(sizeof(ELISHCAM_FRAME_HDR)==64);
typedef union {INTERFACE Header; ULONG_PTR Slots[0x190/sizeof(ULONG_PTR)];} CAM_IF;
struct CAM_FRAME_MAP {
    CAM_IF api;
    PFILE_OBJECT file;
    BOOLEAN queried,powered,active,backed;
    PVOID window,assoc,res;
    PMDL mdl;
    PUCHAR va,cb;
    ULONG iova;
    ULONG64 ttbr;
};
static CAM_FRAME_MAP *held;
static const GUID AppsSmmu = {0x36079ae4, 0x78e8, 0x452d, {0xaf, 0x50, 0x0c, 0xff, 0x78, 0xb2, 0xf1, 0xca}};
static const GUID VideoV0 = {0xb7ddb2a6, 0x7c10, 0x4129, {0x81, 0xcc, 0x4b, 0xc5, 0x2b, 0x48, 0xed, 0x95}};
#define SLOT(r, off) ((r)->Slots[(off) / sizeof(ULONG_PTR)])

typedef NTSTATUS(NTAPI *SET_POWER)(PVOID, BOOLEAN);

typedef NTSTATUS(NTAPI *GET_CONTEXTS)(PVOID, ULONG, PVOID);

typedef PVOID(NTAPI *VCM_CREATE)(ULONG_PTR, ULONG_PTR, ULONG_PTR);

typedef PVOID(NTAPI *VCM_RESERVE)(PVOID, ULONG_PTR, ULONG_PTR, ULONG_PTR);

typedef PVOID(NTAPI *VCM_ASSOC)(PVOID, ULONG_PTR, ULONG_PTR);

typedef NTSTATUS(NTAPI *VCM_BACK)(PVOID, PMDL);

typedef NTSTATUS(NTAPI *VCM_ONE)(PVOID);

typedef ULONG_PTR(NTAPI *VCM_DEVADDR)(PVOID);

static ULONG64 ReadPhys64Ok(ULONG64 pa, BOOLEAN *ok)
{
    MM_COPY_ADDRESS src;
    SIZE_T copied = 0;
    ULONG64 out = 0;
    src.PhysicalAddress.QuadPart = (LONGLONG)pa;
    *ok = NT_SUCCESS(MmCopyMemory(&out, src, sizeof(out), MM_COPY_MEMORY_PHYSICAL, &copied)) && copied == sizeof(out);
    return out;
}

static ULONG64 WalkPageTable(ULONG64 ttbr0, ULONG tcr, BOOLEAN va64, ULONG64 va)
{
    ULONG vaBits;
    if (va64) {
        ULONG t0sz = tcr & 0x3f, tg0 = (tcr >> 14) & 3;
        if (tg0 != 0 || t0sz < 16 || t0sz > 39)
            return 0;
        vaBits = 64 - t0sz;
    } else {
        if (!(tcr & 0x80000000))
            return 0;
        vaBits = 32 - (tcr & 7);
    }
    if (vaBits < 25)
        return 0;
    ULONG level = vaBits > 39 ? 0 : vaBits > 30 ? 1 : 2;
    ULONG firstBits = vaBits - (12 + 9 * (3 - level));
    ULONG64 table = (ttbr0 & 0x0000FFFFFFFFFFFEULL) & ~((8ULL << firstBits) - 1);
    for (; level <= 3; ++level) {
        ULONG shift = 12 + 9 * (3 - level);
        BOOLEAN ok;
        ULONG64 desc = ReadPhys64Ok(table + ((va >> shift) & 0x1ff) * 8, &ok);
        if (!ok || !(desc & 1))
            return 0;
        ULONG64 out = desc & 0x0000FFFFFFFFF000ULL;
        if (level == 3)
            return (desc & 2) ? out | (va & 0xfff) : 0;
        if (!(desc & 2))
            return (out & ~((1ULL << shift) - 1)) | (va & ((1ULL << shift) - 1));
        table = out;
    }
    return 0;
}

static IO_COMPLETION_ROUTINE QueryComplete;

static NTSTATUS QueryComplete(PDEVICE_OBJECT device, PIRP irp, PVOID context)
{
    UNREFERENCED_PARAMETER(device);
    UNREFERENCED_PARAMETER(irp);
    KeSetEvent((PKEVENT)context, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static BOOLEAN InProvider(PDEVICE_OBJECT top, ULONG_PTR routine)
{
    ULONG_PTR base = (ULONG_PTR)top->DriverObject->DriverStart;
    return base && routine >= base && routine - base < top->DriverObject->DriverSize;
}


#define FN(m,t,o) ((t)SLOT(&(m)->api,o))
static NTSTATUS OpenProvider(CAM_FRAME_MAP *m)
{
    PWSTR links=NULL;
    PDEVICE_OBJECT top=NULL;
    UNICODE_STRING link;
    DECLARE_CONST_UNICODE_STRING(provider,L"\\Driver\\qcsmmu0");
    NTSTATUS st=IoGetDeviceInterfaces(&AppsSmmu,NULL,0,&links);
    if (!NT_SUCCESS(st)) return st;
    RtlInitUnicodeString(&link,links);
    if (!link.Length || links[link.Length/sizeof(WCHAR)+1]) st=STATUS_NO_SUCH_DEVICE;
    else st=IoGetDeviceObjectPointer(&link,FILE_READ_ATTRIBUTES,&m->file,&top);
    ExFreePool(links);
    if (!NT_SUCCESS(st)) return st;
    if (!RtlEqualUnicodeString(&provider,&top->DriverObject->DriverName,TRUE)) return STATUS_NO_SUCH_DEVICE;
    KEVENT done;
    KeInitializeEvent(&done,NotificationEvent,FALSE);
    PIRP irp=IoAllocateIrp(top->StackSize,FALSE);
    if (!irp) return STATUS_INSUFFICIENT_RESOURCES;
    irp->RequestorMode=KernelMode; irp->IoStatus.Status=STATUS_NOT_SUPPORTED;
    PIO_STACK_LOCATION sp=IoGetNextIrpStackLocation(irp);
    sp->MajorFunction=IRP_MJ_PNP;sp->MinorFunction=IRP_MN_QUERY_INTERFACE;
    sp->Parameters.QueryInterface.InterfaceType=&VideoV0;
    sp->Parameters.QueryInterface.Size=sizeof(m->api);
    sp->Parameters.QueryInterface.Version=0;
    sp->Parameters.QueryInterface.Interface=&m->api.Header;
    sp->Parameters.QueryInterface.InterfaceSpecificData=NULL;
    IoSetCompletionRoutine(irp,QueryComplete,&done,TRUE,TRUE,TRUE);
    IoCallDriver(top,irp); KeWaitForSingleObject(&done,Executive,KernelMode,FALSE,NULL);
    st=irp->IoStatus.Status; IoFreeIrp(irp);
    if (!NT_SUCCESS(st)) return st;
    m->queried=TRUE;
    if (m->api.Header.Size!=sizeof(m->api)||m->api.Header.Version || !m->api.Header.Context ||
        (ULONG)m->api.Slots[4]!=0x49554d4d) return STATUS_REVISION_MISMATCH;
    static const ULONG used[]={0x28,0x30,0x50,0x58,0x68,0x78,0x90,0x98,0xA0,0xA8,0xB0,0xB8,0xC0};
    for(ULONG i=0;i<RTL_NUMBER_OF(used);i++) if (!InProvider(top,SLOT(&m->api,used[i]))) return STATUS_REVISION_MISMATCH;
    return STATUS_SUCCESS;
}
static NTSTATUS Attach(CAM_FRAME_MAP *m)
{
    PUCHAR cfg=ExAllocatePool2(POOL_FLAG_NON_PAGED,PAGE_SIZE,'gcLE');
    if (!cfg) return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS st=FN(m,GET_CONTEXTS,0x30)(m->api.Header.Context,1,cfg);
    ULONG_PTR handle=0;
    ULONG64 count=*(ULONG64*)cfg;
    LogLine("vcm: config=%08X contexts=%llu",st,count);
    if (NT_SUCCESS(st) && count<=12) for(ULONG i=0;i<count;i++) {
        PUCHAR e=cfg+8+i*24;
        ULONG usage=*(ULONG*)(e+16);
        LogLine("vcm: client=1 cb=%u usage=%u",e[0],usage);
        if (e[0]==CAMERA_CB && usage==4) {
            if (handle) { st=STATUS_OBJECT_NAME_COLLISION;break; }
            handle=*(ULONG_PTR*)(e+8);
        }
    }
    ExFreePool(cfg);
    if (!NT_SUCCESS(st)) return st;
    if (!handle) return STATUS_NOT_FOUND;
    st=FN(m,SET_POWER,0x28)(m->api.Header.Context,TRUE);
    if (!NT_SUCCESS(st)) return st;
    m->powered=TRUE;
    PUCHAR g=MapPhys(SMMU_BASE,PAGE_SIZE);
    if (!g) return STATUS_INSUFFICIENT_RESOURCES;
    ULONG idr=R32(g,0x24);
    UnmapPhys(g,PAGE_SIZE);
    if (idr&0x80000000 || (idr&255)<=CAMERA_CB) return STATUS_DEVICE_CONFIGURATION_ERROR;
    m->cb=MapPhys(SMMU_BASE+((ULONG64)PAGE_SIZE<<(((idr>>28)&7)+1))+CAMERA_CB*PAGE_SIZE,PAGE_SIZE);
    if (!m->cb) return STATUS_INSUFFICIENT_RESOURCES;
    LogLine("vcm: CB21 pre sctlr=%08X fsr=%08X",R32(m->cb,0),R32(m->cb,0x58));
    if ((R32(m->cb,0)&1)||(R32(m->cb,0x58)&CB_FAULT_BITS)) return STATUS_DEVICE_BUSY;
    m->window=FN(m,VCM_CREATE,0x50)(WINDOW,SPAN,4);
    if (!m->window) return STATUS_INSUFFICIENT_RESOURCES;
    m->assoc=FN(m,VCM_ASSOC,0xa0)(m->window,handle,0);
    if (!m->assoc) return STATUS_DEVICE_CONFIGURATION_ERROR;
    st=FN(m,VCM_ONE,0xb0)(m->assoc);
    if (!NT_SUCCESS(st)) return st;
    m->active=TRUE;
    m->ttbr=READ_REGISTER_ULONG64((PULONG64)(m->cb+0x20));
    LogLine("vcm: CB21 active sctlr=%08X tcr=%08X fsr=%08X",R32(m->cb,0),R32(m->cb,0x30),R32(m->cb,0x58));
    return STATUS_SUCCESS;
}
static BOOLEAN InspectStreams(BOOLEAN active,BOOLEAN ife1)
{
    static const ULONG ids[]={0x800,0x801,0x840,0x841,0xc00,0xc01,0xc40,0xc41};
    ULONG counts[RTL_NUMBER_OF(ids)]={0};
    PUCHAR g=MapPhys(SMMU_BASE,PAGE_SIZE);
    if (!g) return FALSE;
    ULONG cr0=R32(g,0), id0=R32(g,0x20), gfsr=R32(g,0x48);
    ULONG n=id0&255;
    BOOLEAN exid=(cr0&8)!=0;
    BOOLEAN ok=n>0 && !(cr0&1) && (!exid || (id0&0x100));
    /* Two actual Android OV8856 captures matched exactly 84000800/84000840.
     * Limit this profile to full IFE1. Require unmatched streams to fault. */
    if (active && (gfsr || !(cr0&0x400u))) ok=FALSE;
    if (ife1 && (id0!=0x4c017e57u || exid)) ok=FALSE;
    LogLine("vcm: globals cr0=%08X id0=%08X gfsr=%08X exid=%u groups=%u",cr0,id0,gfsr,exid,n);
    for (ULONG i=0;i<n;i++) {
        ULONG smr=R32(g,0x800+4*i),s2cr=R32(g,0xc00+4*i);
        BOOLEAN valid=exid?(s2cr&0x400)!=0:(smr&0x80000000u)!=0;
        ULONG sidMask=exid?0xffffu:0x7fffu;
        ULONG mask=(smr>>16)&sidMask, id=smr&sidMask;
        if ((!active && (valid || smr || (s2cr&0x304ff)!=0x20000)) ||
            (active && (s2cr&255)==CAMERA_CB)) {
            LogLine("vcm: smr%u id=%04X mask=%04X cb=%lu type=%lu valid=%u raw=%08X/%08X",
                    i,id,mask,s2cr&255,(s2cr>>16)&3,valid,smr,s2cr);
        }
        if (!valid) continue;
        if (ife1 && (s2cr&255)==CAMERA_CB && smr!=0x84000800u && smr!=0x84000840u) ok=FALSE;
        for (ULONG j=0;j<RTL_NUMBER_OF(ids);j++) {
            if (((id^ids[j])&~mask)!=0) continue;
            counts[j]++;
            if ((s2cr&0x300ff)!=CAMERA_CB) ok=FALSE;
        }
    }
    UnmapPhys(g,PAGE_SIZE);
    for (ULONG j=0;j<RTL_NUMBER_OF(ids);j++) {
        LogLine("vcm: camera sid=%04X matches=%lu",ids[j],counts[j]);
        if (active && counts[j]!=((ife1 && (ids[j]&1u))?0u:1u)) ok=FALSE;
    }
    return ok;
}
NTSTATUS FrameInspect(VOID)
{
    if (held) return STATUS_INVALID_DEVICE_STATE;
    CAM_FRAME_MAP *m=ExAllocatePool2(POOL_FLAG_NON_PAGED,sizeof(*m),'mcLE');
    if (!m) return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS st=OpenProvider(m);
    if (NT_SUCCESS(st)) {
        st=FN(m,SET_POWER,0x28)(m->api.Header.Context,TRUE);
        if (NT_SUCCESS(st)) {
            m->powered=TRUE;
            if (!InspectStreams(FALSE,FALSE)) st=STATUS_DEVICE_CONFIGURATION_ERROR;
        }
    }
    NTSTATUS cleanup=FrameClose(m,TRUE);
    return NT_SUCCESS(st)?cleanup:st;
}
PUCHAR FrameBytes(CAM_FRAME_MAP *m) { return m->va; }
ULONG FrameIova(CAM_FRAME_MAP *m) { return m->iova; }
BOOLEAN FrameHealthy(CAM_FRAME_MAP *m)
{
    return m && m->active && (R32(m->cb,0)&1) && !(R32(m->cb,0x58)&CB_FAULT_BITS) && m->ttbr &&
           READ_REGISTER_ULONG64((PULONG64)(m->cb+0x20))==m->ttbr;
}
static BOOLEAN IsSentinel(const ULONG *p,ULONG len)
{
    for (ULONG i=0;i<len/sizeof(*p);i++) if (p[i]!=0xabababab) return FALSE;
    return TRUE;
}
BOOLEAN FrameGuardIntact(CAM_FRAME_MAP *m)
{
    KeMemoryBarrier();
    return IsSentinel((const ULONG*)(m->va+CAM_FRAME_BYTES),ARENA-CAM_FRAME_BYTES);
}
static ULONG64 FrameSentinel(ULONG beat)
{
    return 0xd46fe329a6057b81ull ^ ((ULONG64)beat * 0x9e3779b97f4a7c15ull);
}
C_ASSERT((ELISHCAM_WIDTH*10u/8u)%sizeof(ULONG64)==0);
C_ASSERT(ELISHCAM_STRIDE%sizeof(ULONG64)==0);
BOOLEAN FrameHasPixels(const VOID *data)
{
    const ULONG rowBytes=CAM_W*5/4, rowBeats=rowBytes/sizeof(ULONG64);
    const ULONG strideBeats=CAM_BPL/sizeof(ULONG64);
    const ULONG64 *bytes=(const ULONG64*)data;
    for (ULONG row=0;row<CAM_H;row++) {
        for (ULONG col=0;col<rowBeats;col++) {
            ULONG i=row*strideBeats+col;
            if (bytes[i]==FrameSentinel(i)) {
                LogLine("dma: unchanged buffer at row=%lu byte=%lu",row,col*(ULONG)sizeof(ULONG64));
                return FALSE;
            }
        }
        /* 2630 bytes in an OV13B10 row. Check the remaining six bytes too. */
        if (rowBytes & 7) {
            ULONG i=row*strideBeats+rowBeats;
            ULONG64 sentinel=FrameSentinel(i);
            if (RtlCompareMemory(&bytes[i],&sentinel,rowBytes&7)==(rowBytes&7)) return FALSE;
        }
    }
    return TRUE;
}
static VOID PrimeArena(CAM_FRAME_MAP *m)
{
    ULONG64 *bytes=(ULONG64*)m->va;
    for (ULONG i=0;i<CAM_FRAME_BYTES/sizeof(*bytes);i++) bytes[i]=FrameSentinel(i);
    RtlFillMemory(m->va+CAM_FRAME_BYTES,ARENA-CAM_FRAME_BYTES,0xab);
    KeMemoryBarrier();
}
BOOLEAN FramePrepare(CAM_FRAME_MAP *m)
{
    if (!FrameHealthy(m) || !FrameGuardIntact(m) || !InspectStreams(TRUE,TRUE)) return FALSE;
    PrimeArena(m);
    return FrameHealthy(m);
}
static NTSTATUS Back(CAM_FRAME_MAP *m)
{
    if (!FrameHealthy(m)) return STATUS_DEVICE_CONFIGURATION_ERROR;
    m->res=FN(m,VCM_RESERVE,0x68)(m->window,ARENA,2,0x1e1);
    if (!m->res) return STATUS_INSUFFICIENT_RESOURCES;
    PHYSICAL_ADDRESS low={0},high={0};high.QuadPart=-1;
    m->mdl=MmAllocatePagesForMdlEx(low,high,low,ARENA,MmNonCached,MM_ALLOCATE_FULLY_REQUIRED);
    if (!m->mdl || MmGetMdlByteCount(m->mdl)!=ARENA) return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS st=FN(m,VCM_BACK,0x90)(m->res,m->mdl);
    if (!NT_SUCCESS(st)) return st;
    m->backed=TRUE;
    ULONG_PTR addr=FN(m,VCM_DEVADDR,0xc0)(m->res);
    if (addr<WINDOW || addr>WINDOW+SPAN-ARENA || (addr&4095)) return STATUS_INVALID_ADDRESS;
    m->iova=(ULONG)addr;
    PUCHAR gr1=MapPhys(SMMU_BASE+PAGE_SIZE,PAGE_SIZE);
    if (!gr1) return STATUS_INSUFFICIENT_RESOURCES;
    BOOLEAN va64=(BOOLEAN)(R32(gr1,0x800+4*CAMERA_CB)&1);
    UnmapPhys(gr1,PAGE_SIZE);
    ULONG tcr=R32(m->cb,0x30);
    PPFN_NUMBER pfns=MmGetMdlPfnArray(m->mdl);
    for (ULONG i=0;i<ARENA/PAGE_SIZE;i++) {
        ULONG64 pa=WalkPageTable(m->ttbr,tcr,va64,addr+i*PAGE_SIZE);
        if (!pa || pa!=((ULONG64)pfns[i]<<PAGE_SHIFT)) {
            LogLine("vcm: translation mismatch page=%lu va64=%u tcr=%08X readable=%u",i,va64,tcr,pa!=0);
            return STATUS_INVALID_ADDRESS;
        }
    }
    m->va=MmMapLockedPagesSpecifyCache(m->mdl,KernelMode,MmNonCached,NULL,FALSE,NormalPagePriority|MdlMappingNoExecute);
    if (!m->va) return STATUS_INSUFFICIENT_RESOURCES;
    PrimeArena(m);
    LogLine("vcm: CB21 IOVA=%08X pages=%lu verified, guard=64KiB",m->iova,(ULONG)(ARENA/PAGE_SIZE));
    return FrameHealthy(m)?STATUS_SUCCESS:STATUS_DEVICE_NOT_READY;
}
NTSTATUS FrameClose(CAM_FRAME_MAP *m,BOOLEAN idle)
{
    NTSTATUS st=STATUS_DEVICE_BUSY;
    if (!idle) goto quarantine;
    if (m->va) MmUnmapLockedPages(m->va,m->mdl);
#define CLEAN(condition,call) if(condition) {st=(call); if(!NT_SUCCESS(st)) goto quarantine;}
    CLEAN(m->backed,FN(m,VCM_ONE,0x98)(m->res));
    if (m->mdl) {MmFreePagesFromMdl(m->mdl); ExFreePool(m->mdl);}
    CLEAN(m->res,FN(m,VCM_ONE,0x78)(m->res));
    CLEAN(m->active,FN(m,VCM_ONE,0xb8)(m->assoc));
    CLEAN(m->assoc,FN(m,VCM_ONE,0xa8)(m->assoc));
    CLEAN(m->window,FN(m,VCM_ONE,0x58)(m->window));
    UnmapPhys(m->cb,PAGE_SIZE);
    CLEAN(m->powered,FN(m,SET_POWER,0x28)(m->api.Header.Context,FALSE));
#undef CLEAN
    if (m->queried && m->api.Header.InterfaceDereference) m->api.Header.InterfaceDereference(m->api.Header.Context);
    if (m->file) ObDereferenceObject(m->file);
    ExFreePool(m);return STATUS_SUCCESS;
quarantine:
    held=m; LogLine("vcm: unsafe release, resources held until reboot st=%08X",st); return st;
}
NTSTATUS FrameOpen(CAM_FRAME_MAP **out, BOOLEAN requireRoute, BOOLEAN ife1)
{
    if (held) return STATUS_INVALID_DEVICE_STATE;
    CAM_FRAME_MAP *m=ExAllocatePool2(POOL_FLAG_NON_PAGED,sizeof(*m),'mcLE');
    if (!m) return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS st=OpenProvider(m);
    if (NT_SUCCESS(st)) st=Attach(m);
    if (NT_SUCCESS(st) && requireRoute && !InspectStreams(TRUE,ife1)) st=STATUS_DEVICE_CONFIGURATION_ERROR;
    if (NT_SUCCESS(st)) st=Back(m);
    if (NT_SUCCESS(st) && !requireRoute) {
        BOOLEAN routed=InspectStreams(TRUE,FALSE);
        LogLine("vcm: AndroidIfe1 route verified=%u (mapping diagnostic only)",InspectStreams(TRUE,TRUE));
        LogLine("vcm: LinuxIfe route verified=%u (mapping diagnostic only)",routed);
    }
    if (!NT_SUCCESS(st)) { FrameClose(m,TRUE); return st; }
    if (requireRoute) LogLine("vcm: verified %s for capture",ife1?"AndroidIfe1":"LinuxIfe");
    *out=m; return STATUS_SUCCESS;
}
