/* Non-blocking asynchronous ring-buffer kernel logger to %PUBLIC%\elish-gpu\adreno650.log.
 * Caller threads (submit/alloc/DPC/process teardown) NEVER perform synchronous disk I/O:
 * LogPrint() copies into a 256 KiB non-paged circular buffer under a microsecond spinlock
 * (safe at PASSIVE_LEVEL and DISPATCH_LEVEL) and wakes a low-priority background flusher. */
#include "adreno650.h"
#include <stdarg.h>

#define A650_LOG_MAX_BYTES   (4u * 1024u * 1024u)
#define A650_LOG_RING_BYTES  (256u * 1024u)
#define A650_LOG_RING_MASK   (A650_LOG_RING_BYTES - 1u)
#define A650_LOG_CHUNK_BYTES (16u * 1024u)

static HANDLE         g_File = NULL;
static ULONGLONG      g_LogBytes = 0;
static KSPIN_LOCK     g_RingLock;
static BOOLEAN        g_LogInit = FALSE;
static PUCHAR         g_RingBuf = NULL;
static ULONG          g_RingHead = 0; /* consumer index */
static ULONG          g_RingTail = 0; /* producer index */
static volatile LONG  g_LogDropped = 0;
static KEVENT         g_LogWakeEvent;
static KEVENT         g_LogFlushEvent;
static KEVENT         g_LogStopEvent;
static volatile LONG  g_LogFlushRequested = 0;
static PETHREAD       g_LogThread = NULL;

static ULONG LogRingDrainChunk(PUCHAR Dst, ULONG Cap)
{
    KIRQL oldIrql;
    ULONG avail, take, first;

    KeAcquireSpinLock(&g_RingLock, &oldIrql);
    if (g_RingBuf == NULL) {
        KeReleaseSpinLock(&g_RingLock, oldIrql);
        return 0u;
    }
    avail = (g_RingTail - g_RingHead) & A650_LOG_RING_MASK;
    take = (avail < Cap) ? avail : Cap;
    if (take > 0u) {
        first = A650_LOG_RING_BYTES - (g_RingHead & A650_LOG_RING_MASK);
        if (first > take) {
            first = take;
        }
        RtlCopyMemory(Dst, g_RingBuf + (g_RingHead & A650_LOG_RING_MASK), first);
        if (take > first) {
            RtlCopyMemory(Dst + first, g_RingBuf, take - first);
        }
        g_RingHead = (g_RingHead + take) & A650_LOG_RING_MASK;
    }
    KeReleaseSpinLock(&g_RingLock, oldIrql);
    return take;
}

static VOID LogWriteFileBytes(const UCHAR *Buf, ULONG Len)
{
    IO_STATUS_BLOCK iosb;
    LARGE_INTEGER off;

    if (g_File == NULL || Len == 0u || g_LogBytes >= A650_LOG_MAX_BYTES) {
        return;
    }
    if (g_LogBytes + Len > A650_LOG_MAX_BYTES) {
        Len = (ULONG)(A650_LOG_MAX_BYTES - g_LogBytes);
        if (Len == 0u) {
            return;
        }
    }
    off.QuadPart = (LONGLONG)g_LogBytes;
    if (NT_SUCCESS(ZwWriteFile(g_File, NULL, NULL, NULL, &iosb, (PVOID)Buf, Len, &off, NULL))) {
        g_LogBytes += iosb.Information;
    }
}

static BOOLEAN LogIsAutoChkComplete(VOID)
{
    /* SM8250 bringup: allow immediate logging to %PUBLIC%\elish-gpu\adreno650.log during StartDevice */
    return TRUE;
}

/* Kernel threads have no user environment. Public is a machine profile path,
 * stored as a drive-qualified path or with the standard %SystemDrive% prefix. */
static NTSTATUS LogGetPublicPath(PWCHAR Path, SIZE_T Count)
{
    UNICODE_STRING keyName = RTL_CONSTANT_STRING(
        L"\\Registry\\Machine\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList");
    UNICODE_STRING value = RTL_CONSTANT_STRING(L"Public");
    UNICODE_STRING systemDrive = RTL_CONSTANT_STRING(L"%SystemDrive%");
    UNICODE_STRING publicPath;
    union {
        KEY_VALUE_PARTIAL_INFORMATION Info;
        UCHAR Bytes[FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) + 260 * sizeof(WCHAR)];
    } buf;
    OBJECT_ATTRIBUTES oa;
    HANDLE key;
    ULONG size;
    NTSTATUS st;

    InitializeObjectAttributes(&oa, &keyName, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    st = ZwOpenKey(&key, KEY_QUERY_VALUE, &oa);
    if (!NT_SUCCESS(st)) return st;
    st = ZwQueryValueKey(key, &value, KeyValuePartialInformation, &buf, sizeof(buf), &size);
    ZwClose(key);
    if (!NT_SUCCESS(st)) return st;
    if ((buf.Info.Type != REG_SZ && buf.Info.Type != REG_EXPAND_SZ) ||
        buf.Info.DataLength < sizeof(WCHAR) || buf.Info.DataLength % sizeof(WCHAR) != 0)
        return STATUS_OBJECT_PATH_SYNTAX_BAD;
    publicPath.Buffer = (PWCHAR)buf.Info.Data;
    publicPath.MaximumLength = publicPath.Length = (USHORT)buf.Info.DataLength;
    if (publicPath.Buffer[publicPath.Length / sizeof(WCHAR) - 1] == L'\0')
        publicPath.Length -= sizeof(WCHAR);
    if (RtlPrefixUnicodeString(&systemDrive, &publicPath, TRUE)) {
        PCWSTR root = RtlGetNtSystemRoot();
        SIZE_T prefixChars = systemDrive.Length / sizeof(WCHAR);
        if (root == NULL || root[0] == L'\0' || root[1] != L':' ||
            publicPath.Length <= systemDrive.Length || publicPath.Buffer[prefixChars] != L'\\')
            return STATUS_OBJECT_PATH_SYNTAX_BAD;
        if (Count < 3) return STATUS_BUFFER_TOO_SMALL;
        Path[0] = root[0];
        Path[1] = L':';
        return RtlStringCchCopyNW(Path + 2, Count - 2, publicPath.Buffer + prefixChars,
                                 publicPath.Length / sizeof(WCHAR) - prefixChars);
    }
    return RtlStringCchCopyNW(Path, Count, publicPath.Buffer, publicPath.Length / sizeof(WCHAR));
}

/* The directory permits UMD file creation without granting users control of
 * the directory, other users' files, or KMD logs. */
NTSTATUS LogOpenDirectory(PHANDLE Directory)
{
    WCHAR path[272] = {0};
    WCHAR volume[] = L"\\GLOBAL??\\X:\\";
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE root, dir;
    SECURITY_DESCRIPTOR sd;
    union { ACL Acl; UCHAR Bytes[256]; } acl;
    NTSTATUS st;
    SIZE_T length;

    *Directory = NULL;
    st = LogGetPublicPath(path, RTL_NUMBER_OF(path));
    if (!NT_SUCCESS(st)) return st;
    if (!((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')) ||
        path[1] != L':' || path[2] != L'\\' || path[3] == L'\0')
        return STATUS_OBJECT_PATH_SYNTAX_BAD;
    length = wcslen(path);
    while (length > 3 && path[length - 1] == L'\\')
        path[--length] = L'\0';
    st = RtlStringCchCatW(path, RTL_NUMBER_OF(path), L"\\elish-gpu");
    if (!NT_SUCCESS(st)) return st;

    st = RtlCreateSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION);
    if (!NT_SUCCESS(st)) return st;
    st = RtlCreateAcl(&acl.Acl, sizeof(acl), ACL_REVISION);
    if (!NT_SUCCESS(st)) return st;
    st = RtlAddAccessAllowedAceEx(&acl.Acl, ACL_REVISION, OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE,
                                  FILE_ALL_ACCESS, SeExports->SeLocalSystemSid);
    if (!NT_SUCCESS(st)) return st;
    st = RtlAddAccessAllowedAceEx(&acl.Acl, ACL_REVISION, OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE,
                                  FILE_ALL_ACCESS, SeExports->SeAliasAdminsSid);
    if (!NT_SUCCESS(st)) return st;
    st = RtlAddAccessAllowedAce(&acl.Acl, ACL_REVISION,
                                FILE_GENERIC_READ | FILE_GENERIC_EXECUTE | FILE_ADD_FILE,
                                SeExports->SeAuthenticatedUsersSid);
    if (!NT_SUCCESS(st)) return st;
    st = RtlAddAccessAllowedAceEx(&acl.Acl, ACL_REVISION, OBJECT_INHERIT_ACE | INHERIT_ONLY_ACE,
                                  FILE_GENERIC_READ, SeExports->SeAuthenticatedUsersSid);
    if (!NT_SUCCESS(st)) return st;
    st = RtlAddAccessAllowedAceEx(&acl.Acl, ACL_REVISION, OBJECT_INHERIT_ACE | INHERIT_ONLY_ACE,
                                  FILE_ALL_ACCESS, SeExports->SeCreatorOwnerSid);
    if (!NT_SUCCESS(st)) return st;
    st = RtlSetDaclSecurityDescriptor(&sd, TRUE, &acl.Acl, FALSE);
    if (!NT_SUCCESS(st)) return st;
    sd.Control |= SE_DACL_PROTECTED;

    /* Resolve the system-wide DOS drive first. All subsequent filesystem opens
     * are relative to kernel handles and reject reparse points. */
    volume[RTL_NUMBER_OF(volume) - 4] = path[0];
    RtlInitUnicodeString(&name, volume);
    InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    st = ZwOpenFile(&root, FILE_TRAVERSE | SYNCHRONIZE, &oa, &iosb,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    FILE_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT);
    if (!NT_SUCCESS(st)) return st;
    RtlInitUnicodeString(&name, path + 3);
    InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE | OBJ_DONT_REPARSE,
                               root, &sd);
    st = ZwCreateFile(&dir, FILE_TRAVERSE | FILE_ADD_FILE | READ_CONTROL | SYNCHRONIZE, &oa, &iosb,
                      NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                      FILE_OPEN_IF, FILE_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    ZwClose(root);
    if (!NT_SUCCESS(st)) return st;
    if (iosb.Information == FILE_OPENED) {
        union { SECURITY_DESCRIPTOR_RELATIVE Header; UCHAR Bytes[512]; } info;
        PSID owner;
        BOOLEAN defaulted;
        ULONG size;
        st = ZwQuerySecurityObject(dir, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                                   info.Bytes, sizeof(info), &size);
        if (NT_SUCCESS(st)) st = RtlGetOwnerSecurityDescriptor(info.Bytes, &owner, &defaulted);
        if (NT_SUCCESS(st) && (!owner || !(info.Header.Control & SE_DACL_PROTECTED) ||
            (!RtlEqualSid(owner, SeExports->SeLocalSystemSid) && !RtlEqualSid(owner, SeExports->SeAliasAdminsSid))))
            st = STATUS_ACCESS_DENIED;
        if (!NT_SUCCESS(st)) {
            ZwClose(dir);
            return st;
        }
    }
    *Directory = dir;
    return STATUS_SUCCESS;
}

/* UMDs can create files in the same directory. Check an existing KMD file
 * before using it, and hold it without FILE_SHARE_DELETE while writing. */
BOOLEAN LogIsKernelFile(HANDLE File)
{
    union { SECURITY_DESCRIPTOR_RELATIVE Header; UCHAR Bytes[128]; } info;
    FILE_STANDARD_INFORMATION standard;
    IO_STATUS_BLOCK iosb;
    PSID owner;
    BOOLEAN defaulted;
    ULONG size;
    return NT_SUCCESS(ZwQuerySecurityObject(File, OWNER_SECURITY_INFORMATION, info.Bytes, sizeof(info), &size)) &&
           NT_SUCCESS(RtlGetOwnerSecurityDescriptor(info.Bytes, &owner, &defaulted)) && owner &&
           (RtlEqualSid(owner, SeExports->SeLocalSystemSid) || RtlEqualSid(owner, SeExports->SeAliasAdminsSid)) &&
           NT_SUCCESS(ZwQueryInformationFile(File, &iosb, &standard, sizeof(standard), FileStandardInformation)) &&
           standard.NumberOfLinks == 1;
}

static VOID LogRotatePrevious(HANDLE Dir, POBJECT_ATTRIBUTES Cur)
{
    IO_STATUS_BLOCK iosb;
    HANDLE hOld;
    static const WCHAR kPrevName[] = L"adreno650.prev.log";
    union {
        FILE_RENAME_INFORMATION Align;
        UCHAR Bytes[sizeof(FILE_RENAME_INFORMATION) + sizeof(kPrevName)];
    } buf;
    PFILE_RENAME_INFORMATION ri = &buf.Align;

    if (!NT_SUCCESS(ZwOpenFile(&hOld, DELETE | READ_CONTROL | FILE_READ_ATTRIBUTES | SYNCHRONIZE, Cur, &iosb,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE)))
        return;
    if (!LogIsKernelFile(hOld)) {
        ZwClose(hOld);
        return;
    }
    RtlZeroMemory(&buf, sizeof(buf));
    ri->ReplaceIfExists = TRUE;
    ri->RootDirectory = Dir;
    ri->FileNameLength = (ULONG)(sizeof(kPrevName) - sizeof(WCHAR));
    RtlCopyMemory(ri->FileName, kPrevName, ri->FileNameLength);
    (void)ZwSetInformationFile(hOld, &iosb, ri,
                               (ULONG)(FIELD_OFFSET(FILE_RENAME_INFORMATION, FileName) + ri->FileNameLength),
                               FileRenameInformation);
    ZwClose(hOld);
}

static BOOLEAN LogOpenFileDeferred(VOID)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"adreno650.log");
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE dir;
    NTSTATUS st;

    if (g_File != NULL)
        return TRUE;
    if (!NT_SUCCESS(LogOpenDirectory(&dir)))
        return FALSE;
    InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE | OBJ_DONT_REPARSE, dir, NULL);
    /* Keep the previous boot's trace and begin a clean current-boot log. */
    LogRotatePrevious(dir, &oa);
    st = ZwCreateFile(&g_File, FILE_GENERIC_WRITE | SYNCHRONIZE, &oa, &iosb, NULL,
                      FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE,
                      FILE_CREATE,
                      FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_WRITE_THROUGH,
                      NULL, 0);
    ZwClose(dir);
    if (!NT_SUCCESS(st)) {
        g_File = NULL;
        return FALSE;
    }
    g_LogBytes = 0;
    return TRUE;
}

static KSTART_ROUTINE LogWriterThread;
static VOID LogWriterThread(PVOID Ctx)
{
    PUCHAR chunk;
    PVOID waits[2];
    LARGE_INTEGER timeout;
    LARGE_INTEGER startTime, lastFlush, lastOpenAttempt, freq;
    BOOLEAN dirty = FALSE;
    ULONG openAttempts = 0;

    UNREFERENCED_PARAMETER(Ctx);
    chunk = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, A650_LOG_CHUNK_BYTES, A650_POOL_TAG);
    if (chunk == NULL) {
        PsTerminateSystemThread(STATUS_NO_MEMORY);
        return;
    }

    waits[0] = &g_LogStopEvent;
    waits[1] = &g_LogWakeEvent;
    freq.QuadPart = 0;
    startTime = KeQueryPerformanceCounter(&freq);
    lastFlush = startTime;
    lastOpenAttempt.QuadPart = 0;

    for (;;) {
        LARGE_INTEGER now = KeQueryPerformanceCounter(NULL);
        BOOLEAN explicitFlush;

        if (g_File == NULL && openAttempts < 10u) {
            BOOLEAN bootReady = LogIsAutoChkComplete();
            BOOLEAN failsafe = (freq.QuadPart > 0 &&
                                (now.QuadPart - startTime.QuadPart) >= freq.QuadPart * 180LL);
            BOOLEAN retryDue = (openAttempts == 0u) ||
                               (freq.QuadPart > 0 &&
                                (now.QuadPart - lastOpenAttempt.QuadPart) >= freq.QuadPart * 2LL);
            if ((bootReady || failsafe) && retryDue) {
                lastOpenAttempt = now;
                openAttempts++;
                if (LogOpenFileDeferred()) {
                    lastFlush = now;
                }
            }
        }

        if (g_File != NULL) {
            ULONG got;
            while ((got = LogRingDrainChunk(chunk, A650_LOG_CHUNK_BYTES)) > 0u) {
                LogWriteFileBytes(chunk, got);
                dirty = TRUE;
            }
        }

        explicitFlush = (InterlockedExchange(&g_LogFlushRequested, 0) != 0);
        if (g_File != NULL) {
            BOOLEAN periodicFlush = (dirty && freq.QuadPart > 0 &&
                                     (now.QuadPart - lastFlush.QuadPart) >= freq.QuadPart * 2LL);
            if (explicitFlush || periodicFlush) {
                IO_STATUS_BLOCK iosb;
                (void)ZwFlushBuffersFile(g_File, &iosb);
                lastFlush = now;
                dirty = FALSE;
            }
        }
        if (explicitFlush) {
            KeSetEvent(&g_LogFlushEvent, 0, FALSE);
        }

        if (KeReadStateEvent(&g_LogStopEvent) != 0) {
            break;
        }

        if (g_File == NULL && openAttempts < 10u) {
            /* Poll lightly while waiting for smss/autochk to finish and services.exe
             * to create SC_AutoStartComplete, keeping early logs buffered in g_RingBuf. */
            timeout.QuadPart = -2500000LL; /* 250 ms */
            (void)KeWaitForSingleObject(&g_LogStopEvent, Executive, KernelMode, FALSE, &timeout);
        } else {
            /* True 0 Hz idle wait when no buffered log writes need periodic flush */
            timeout.QuadPart = -20000000LL; /* 2000 ms flush deadline only while dirty */
            (void)KeWaitForMultipleObjects(2u, waits, WaitAny, Executive, KernelMode, FALSE,
                                           dirty ? &timeout : NULL, NULL);
        }
    }

    /* Final drain on driver unload (only if the file was already opened; never touch C:
     * if unloading during early boot before autochk completed). */
    if (g_File != NULL) {
        for (;;) {
            ULONG got = LogRingDrainChunk(chunk, A650_LOG_CHUNK_BYTES);
            if (got == 0u) {
                break;
            }
            LogWriteFileBytes(chunk, got);
            dirty = TRUE;
        }
        if (dirty) {
            IO_STATUS_BLOCK iosb;
            (void)ZwFlushBuffersFile(g_File, &iosb);
        }
    }
    ExFreePoolWithTag(chunk, A650_POOL_TAG);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

VOID LogOpen(VOID)
{
    HANDLE th = NULL;

    KeInitializeSpinLock(&g_RingLock);
    KeInitializeEvent(&g_LogWakeEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&g_LogFlushEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&g_LogStopEvent, NotificationEvent, FALSE);
    g_File = NULL;
    g_LogBytes = 0;
    g_RingHead = 0;
    g_RingTail = 0;
    g_LogDropped = 0;
    g_LogFlushRequested = 0;

    /* Allocate the 256 KiB ring buffer now, but defer opening %PUBLIC%\elish-gpu\adreno650.log
     * to LogWriterThread after autochk.exe completes so we never block FSCTL_LOCK_VOLUME. */
    g_RingBuf = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, A650_LOG_RING_BYTES, A650_POOL_TAG);
    g_LogInit = TRUE;
    if (g_RingBuf != NULL) {
        if (NT_SUCCESS(PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, LogWriterThread, NULL))) {
            (void)ObReferenceObjectByHandle(th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&g_LogThread, NULL);
            ZwClose(th);
        }
    }
}

VOID LogFlush(VOID)
{
    LARGE_INTEGER timeout;
    if (!g_LogInit || g_LogThread == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }
    KeClearEvent(&g_LogFlushEvent);
    InterlockedExchange(&g_LogFlushRequested, 1);
    KeSetEvent(&g_LogWakeEvent, 0, FALSE);
    timeout.QuadPart = -5000000LL; /* 500 ms max */
    (void)KeWaitForSingleObject(&g_LogFlushEvent, Executive, KernelMode, FALSE, &timeout);
}

VOID LogClose(VOID)
{
    if (!g_LogInit) {
        return;
    }
    if (g_LogThread != NULL) {
        KeSetEvent(&g_LogStopEvent, 0, FALSE);
        KeSetEvent(&g_LogWakeEvent, 0, FALSE);
        (void)KeWaitForSingleObject(g_LogThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(g_LogThread);
        g_LogThread = NULL;
    }
    {
        KIRQL oldIrql;
        PUCHAR ring;
        KeAcquireSpinLock(&g_RingLock, &oldIrql);
        ring = g_RingBuf;
        g_RingBuf = NULL;
        g_LogInit = FALSE;
        KeReleaseSpinLock(&g_RingLock, oldIrql);
        if (ring != NULL) {
            ExFreePoolWithTag(ring, A650_POOL_TAG);
        }
    }
    if (g_File != NULL) {
        ZwClose(g_File);
        g_File = NULL;
    }
}

VOID LogPrint(_In_z_ _Printf_format_string_ PCSTR Fmt, ...)
{
    va_list args;
    CHAR text[512];
    SIZE_T length = 0;
    NTSTATUS st;
    KIRQL oldIrql;

    if (!g_LogInit || KeGetCurrentIrql() > DISPATCH_LEVEL) {
        return;
    }
    va_start(args, Fmt);
    st = RtlStringCbVPrintfA(text, sizeof(text), Fmt, args);
    va_end(args);
    if (!NT_SUCCESS(st) && st != STATUS_BUFFER_OVERFLOW) {
        return;
    }
    if (!NT_SUCCESS(RtlStringCbLengthA(text, sizeof(text), &length)) || length == 0) {
        return;
    }

    KeAcquireSpinLock(&g_RingLock, &oldIrql);
    if (g_RingBuf != NULL) {
        ULONG used = (g_RingTail - g_RingHead) & A650_LOG_RING_MASK;
        ULONG freeSpace = (A650_LOG_RING_BYTES - 1u) - used;
        if (length <= freeSpace) {
            ULONG first = A650_LOG_RING_BYTES - (g_RingTail & A650_LOG_RING_MASK);
            if (first > (ULONG)length) {
                first = (ULONG)length;
            }
            RtlCopyMemory(g_RingBuf + (g_RingTail & A650_LOG_RING_MASK), text, first);
            if ((ULONG)length > first) {
                RtlCopyMemory(g_RingBuf, text + first, (ULONG)length - first);
            }
            g_RingTail = (g_RingTail + (ULONG)length) & A650_LOG_RING_MASK;
        } else {
            InterlockedIncrement(&g_LogDropped);
        }
    }
    KeReleaseSpinLock(&g_RingLock, oldIrql);

    if (g_LogThread != NULL) {
        KeSetEvent(&g_LogWakeEvent, 0, FALSE);
    }
}
