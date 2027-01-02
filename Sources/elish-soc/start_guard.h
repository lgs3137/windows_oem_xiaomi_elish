#pragma once
NTSYSAPI NTSTATUS NTAPI ZwFlushBuffersFile(HANDLE, PIO_STATUS_BLOCK);
/* Exclusive write-through transition. The caller must provision the file. */
static NTSTATUS ElishChangeDwordFile(PCWSTR file, ULONG expected, ULONG next, PULONG previous)
{
    PAGED_CODE();
    UNICODE_STRING name;
    RtlInitUnicodeString(&name, file);
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa,&name,OBJ_KERNEL_HANDLE|OBJ_CASE_INSENSITIVE,NULL,NULL);
    IO_STATUS_BLOCK io;
    HANDLE h;
    NTSTATUS st=ZwCreateFile(&h,FILE_READ_DATA|FILE_WRITE_DATA|FILE_READ_ATTRIBUTES|SYNCHRONIZE,&oa,&io,NULL,FILE_ATTRIBUTE_NORMAL,
                            0,FILE_OPEN,FILE_OPEN_REPARSE_POINT|FILE_NON_DIRECTORY_FILE|FILE_WRITE_THROUGH|FILE_SYNCHRONOUS_IO_NONALERT,NULL,0);
    if (!NT_SUCCESS(st)) return st;
    ULONG value=0;
    LARGE_INTEGER pos={0};
    FILE_ATTRIBUTE_TAG_INFORMATION attributes;
    st=ZwQueryInformationFile(h,&io,&attributes,sizeof attributes,FileAttributeTagInformation);
    if (!NT_SUCCESS(st) || (attributes.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        ZwClose(h);
        return NT_SUCCESS(st) ? STATUS_INVALID_PARAMETER : st;
    }
    FILE_STANDARD_INFORMATION info;
    st=ZwQueryInformationFile(h,&io,&info,sizeof info,FileStandardInformation);
    if (NT_SUCCESS(st) && info.EndOfFile.QuadPart!=sizeof value) st=STATUS_INVALID_PARAMETER;
    if (NT_SUCCESS(st)) st=ZwReadFile(h,NULL,NULL,NULL,&io,&value,sizeof value,&pos,NULL);
    if (st==STATUS_SUCCESS && io.Information==sizeof value &&
        (value==expected || (expected==MAXULONG && (value==1 || value==2)))) {
        pos.QuadPart=0;
        st=ZwWriteFile(h,NULL,NULL,NULL,&io,&next,sizeof next,&pos,NULL);
        if (st!=STATUS_SUCCESS || io.Information!=sizeof next) st=STATUS_IO_DEVICE_ERROR;
        else st=ZwFlushBuffersFile(h,&io);
        if (st==STATUS_SUCCESS && previous) *previous=value;
    } else if (NT_SUCCESS(st)) st=STATUS_DEVICE_NOT_READY;
    ZwClose(h);
    return st;
}

