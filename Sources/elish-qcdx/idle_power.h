/* umi 98c32fb5: restore Qualcomm's GMU inter-frame collapse and GX release.
 * Exact 5646 instruction sites are checked before any write. New installs
 * default to ElishGpuIdle=3; explicit choices are preserved. ElishGpuIdleOnce
 * also supports a flushed one-boot trial. */
#pragma once
static ULONG IdleSetting(PUNICODE_STRING path,PCWSTR value,BOOLEAN once)
{
    OBJECT_ATTRIBUTES oa; UNICODE_STRING v; HANDLE key; ULONG buf[8],got,n=0,z=0;
    InitializeObjectAttributes(&oa,path,OBJ_CASE_INSENSITIVE|OBJ_KERNEL_HANDLE,NULL,NULL);
    if (!NT_SUCCESS(ZwOpenKey(&key,KEY_QUERY_VALUE|(once ? KEY_SET_VALUE : 0),&oa))) return 0;
    RtlInitUnicodeString(&v,value); PKEY_VALUE_PARTIAL_INFORMATION i=(PVOID)buf;
    if (NT_SUCCESS(ZwQueryValueKey(key,&v,KeyValuePartialInformation,i,sizeof buf,&got)) &&
        i->Type==REG_DWORD && i->DataLength==4) n=*(ULONG *)i->Data;
    if (once && n && (!NT_SUCCESS(ZwSetValueKey(key,&v,0,REG_DWORD,&z,4)) || !NT_SUCCESS(ZwFlushKey(key)))) n=0;
    ZwClose(key); return n&3;
}
static VOID IdlePatch(PUCHAR img,PUNICODE_STRING path)
{
    static const ULONG sites[3][4]={
        {1,0x357c08,0xd503201f,0x1a890149},
        {1,0x357c14,0x2a0803eb,0x1a88012b},
        {2,0x34fcc0,0xd503201f,0x97f35dc6}
    };
    ULONG mode=IdleSetting(path,L"ElishGpuIdleOnce",TRUE)|IdleSetting(path,L"ElishGpuIdle",FALSE);
    L("idle: requested mode %u",mode); if (!mode) return;
    for (ULONG i=0;i<3;++i) if ((mode&sites[i][0]) && *(ULONG *)(img+sites[i][1])!=sites[i][2]) {
        L("idle: opcode mismatch at %x; keeping baseline",sites[i][1]); return;
    }
    /* A single mapping makes a partial application on allocation failure impossible. */
    PUCHAR start=img+0x34f000; ULONG length=0x9000;
    PMDL mdl=IoAllocateMdl(start,length,FALSE,FALSE,NULL); if (!mdl) return;
    MmProbeAndLockPages(mdl,KernelMode,IoReadAccess);
    PUCHAR map=MmMapLockedPagesSpecifyCache(mdl,KernelMode,MmCached,NULL,FALSE,NormalPagePriority|MdlMappingNoExecute);
    if (!map || !NT_SUCCESS(MmProtectMdlSystemAddress(mdl,PAGE_READWRITE))) {
        if (map) MmUnmapLockedPages(map,mdl); MmUnlockPages(mdl); IoFreeMdl(mdl); return;
    }
    for (ULONG i=0;i<3;++i) if (mode&sites[i][0]) {
        PUCHAR w=map+sites[i][1]-0x34f000, at=img+sites[i][1];
        *(volatile ULONG *)w=sites[i][3];
        __asm__ volatile("dc cvau, %0\n dsb ish\n ic ivau, %1\n dsb ish\n isb" ::"r"(w),"r"(at):"memory");
    }
    MmUnmapLockedPages(map,mdl);
    /* Keep pages locked: paging them back in would restore the old instructions. */
    L("idle: applied mode %u (locked code pages)",mode);
}
