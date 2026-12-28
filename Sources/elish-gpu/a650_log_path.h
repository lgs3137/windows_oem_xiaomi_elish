#pragma once
#include <windows.h>
#include <wchar.h>

/* The KMD or the elevated debug script provisions the shared directory.
 * Do not create it as an application user or fall back to another directory. */
static __inline BOOL a650_public_log_path(WCHAR *path, UINT count, const WCHAR *name)
{
    DWORD n = GetEnvironmentVariableW(L"PUBLIC", path, count);
    int written;
    if (!n || n >= count)
        return FALSE;
    while (n > 0 && (path[n - 1] == L'\\' || path[n - 1] == L'/'))
        --n;
    written = swprintf(path + n, count - n, L"\\elish-gpu\\%ls", name);
    return written >= 0 && (UINT)written < count - n;
}
