/*
 * Adreno 650 Pure-DXVK WDDM D3D11 UMD — Adapter Entrypoint & Opt-In Logging
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Adapted from Droid-VM/virtio-d3d11 adapter.c.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "a650_d11_common.h"
#include "a650_vk_bootstrap.h"
#include "a650_log_path.h"

/* The sentinel and environment switches are sampled once per UMD process. */
static INIT_ONCE a650_log_once = INIT_ONCE_STATIC_INIT;
static FILE *a650_log_out;
static CRITICAL_SECTION a650_log_cs;

static BOOL CALLBACK a650_init_log(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    WCHAR path[MAX_PATH], flag[2];
    DWORD len = GetEnvironmentVariableW(L"ADRENO_D3D11_LOG_FILE", flag, 2);
    if (!len)
        len = GetEnvironmentVariableW(L"VIRTIO_WDDM_LOG_FILE", flag, 2);
    if (len == 1 && flag[0] == L'0')
        return TRUE;
    if (!len && (!a650_public_log_path(path, MAX_PATH, L"adreno_d3d11_log.enable") ||
                 GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES))
        return TRUE;
    if (a650_public_log_path(path, MAX_PATH, L"adreno_d3d11_umd.log"))
        a650_log_out = _wfopen(path, L"a");
    if (!a650_log_out) {
        /* Use a per-process file if a different user owns the shared log. */
        WCHAR name[64];
        swprintf(name, 64, L"adreno_d3d11_umd-%lu.log", (unsigned long)GetCurrentProcessId());
        if (a650_public_log_path(path, MAX_PATH, name))
            a650_log_out = _wfopen(path, L"a");
    }
    if (a650_log_out)
        InitializeCriticalSection(&a650_log_cs);
    return TRUE;
}

void a650_d11_log_raw(const char *line) {
    if (!line)
        return;
    InitOnceExecuteOnce(&a650_log_once, a650_init_log, NULL, NULL);
    BOOL verbose = tritonVerboseLogEnabled();
    if (!a650_log_out && !verbose)
        return;

    char tagged[1024];
    int n = snprintf(tagged, sizeof(tagged), "[a650-d11 pid=%lu tid=%lu] %s",
                     (unsigned long)GetCurrentProcessId(),
                     (unsigned long)GetCurrentThreadId(), line);
    if (n <= 0)
        return;
    tagged[sizeof(tagged) - 1] = '\0';

    if (verbose)
        OutputDebugStringA(tagged);

    if (a650_log_out) {
        EnterCriticalSection(&a650_log_cs);
        fwrite(tagged, strlen(tagged), 1, a650_log_out);
        fflush(a650_log_out);
        LeaveCriticalSection(&a650_log_cs);
    }
}

void a650_d11_log(const char *level, const char *fmt, ...) {
    char buf[768];
    int prefix = snprintf(buf, sizeof(buf), "[%s] ", level ? level : "LOG");
    if (prefix < 0)
        prefix = 0;
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(buf + prefix, sizeof(buf) - (size_t)prefix, fmt, args);
    va_end(args);
    size_t len = (n > 0) ? (size_t)prefix + (size_t)n : (size_t)prefix;
    if (len >= sizeof(buf) - 1u) {
        buf[sizeof(buf) - 2u] = '\n';
        buf[sizeof(buf) - 1u] = '\0';
    } else if (len == 0u || buf[len - 1u] != '\n') {
        buf[len] = '\n';
        buf[len + 1u] = '\0';
    }
    a650_d11_log_raw(buf);
}

/* Hooks expected by DXVK (DXVK_BUILD_UMD) and triton (TRITON_BUILD_COMMON_TRANSLATION_LAYER). */
int __cdecl DXVK_umd_log_output(const char *line) {
    a650_d11_log_raw(line);
    return 0;
}

void triton_log_raw(const char *line) {
    a650_d11_log_raw(line);
}

static volatile LONG g_wsi_shell_tls_state = 0; /* 0=uninit, 1=initing, 2=ready */
static DWORD         g_wsi_shell_tls_slot  = TLS_OUT_OF_INDEXES;

static DWORD a650_ensure_wsi_shell_tls(void) {
    LONG st = InterlockedCompareExchange(&g_wsi_shell_tls_state, 0, 0);
    if (st == 2)
        return g_wsi_shell_tls_slot;
    if (InterlockedCompareExchange(&g_wsi_shell_tls_state, 1, 0) == 0) {
        g_wsi_shell_tls_slot = TlsAlloc();
        InterlockedExchange(&g_wsi_shell_tls_state, 2);
    } else {
        while (InterlockedCompareExchange(&g_wsi_shell_tls_state, 2, 2) != 2)
            SwitchToThread();
    }
    return g_wsi_shell_tls_slot;
}

__attribute__((visibility("default"))) void __cdecl
A650D11SetWsiShell(A650WsiShellHook *hook) {
    DWORD slot = a650_ensure_wsi_shell_tls();
    if (slot != TLS_OUT_OF_INDEXES)
        TlsSetValue(slot, hook);
}

A650WsiShellHook *a650_get_tls_wsi_shell(void) {
    if (InterlockedCompareExchange(&g_wsi_shell_tls_state, 0, 0) != 2)
        return NULL;
    DWORD slot = g_wsi_shell_tls_slot;
    if (slot == TLS_OUT_OF_INDEXES)
        return NULL;
    return (A650WsiShellHook *)TlsGetValue(slot);
}

static HRESULT APIENTRY a650_close_adapter(D3D10DDI_HADAPTER hAdapter) {
    free(hAdapter.pDrvPrivate);
    return S_OK;
}

__attribute__((visibility("default"))) HRESULT APIENTRY
OpenAdapter10_2(D3D10DDIARG_OPENADAPTER *pArgs) {
    if (!pArgs || !pArgs->pAdapterCallbacks || !pArgs->pAdapterFuncs_2)
        return E_INVALIDARG;

    /* Pin this UMD DLL for process lifetime (matching vulkan_freedreno.dll):
     * elish_d3d11umd statically links DXVK + libstdc++ + libwinpthread and
     * allocates process-scoped TLS/CS state. Letting d3d11.dll unload and reload
     * the module across display mode changes or DEVICE_REMOVED cycles tears down
     * static C++/winpthreads state while WinUI/DWM threads are still alive
     * (causing 0xc0000374 / 0xc0000005 in ntdll/ucrtbase) and adds reload latency. */
    static volatile LONG s_self_pinned = 0;
    if (InterlockedCompareExchange(&s_self_pinned, 1, 0) == 0) {
        HMODULE self_mod = NULL;
        (void)GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                 GET_MODULE_HANDLE_EX_FLAG_PIN,
                                 (LPCSTR)OpenAdapter10_2, &self_mod);
    }

    /* Initialize DXVK shader cache environment eagerly before any device creation. */
    a650_ensure_shader_cache_env();

    /*
     * Unconditional opt-in startup trace. A650_INFO is gated by the DXVK
     * verbose flag and therefore may never create the UMD log even when the
     * sentinel file is present. This marker proves whether the runtime actually
     * entered OpenAdapter10_2; the logger's file path is selected by the sentinel.
     */
    {
        char hostPath[MAX_PATH] = {0};
        DWORD hostLen = GetModuleFileNameA(NULL, hostPath, (DWORD)sizeof(hostPath));
        if (hostLen == 0 || hostLen >= sizeof(hostPath))
            strcpy(hostPath, "<unknown-host>");
        hostPath[sizeof(hostPath) - 1u] = '\0';
        a650_d11_log("INFO",
                     "ELISH_UMD_OPEN_ADAPTER build=V24_2_1_UMD_OPEN_DIAG if=0x%x ver=0x%x host=%s",
                     pArgs->Interface, pArgs->Version, hostPath);
    }

    A650D11Adapter *adapter = (A650D11Adapter *)calloc(1, sizeof(*adapter));
    if (!adapter) {
        a650_d11_log("ERROR", "ELISH_UMD_OPEN_ADAPTER_FAIL reason=OUT_OF_MEMORY");
        return E_OUTOFMEMORY;
    }

    adapter->base.hRTAdapter  = pArgs->hRTAdapter;
    adapter->base.uIfVersion  = pArgs->Interface;
    adapter->base.uRtVersion  = pArgs->Version;
    adapter->base.KTCallbacks = *pArgs->pAdapterCallbacks;

    pArgs->hAdapter.pDrvPrivate                      = adapter;
    pArgs->pAdapterFuncs_2->pfnCalcPrivateDeviceSize = a650_calc_device_size;
    pArgs->pAdapterFuncs_2->pfnCreateDevice          = a650_create_device;
    pArgs->pAdapterFuncs_2->pfnCloseAdapter          = a650_close_adapter;
    pArgs->pAdapterFuncs_2->pfnGetSupportedVersions  = tritonGetSupportedVersions;
    pArgs->pAdapterFuncs_2->pfnGetCaps               = tritonGetCaps;

    A650_INFO("OpenAdapter10_2: Adreno 650 Pure-DXVK D3D11 UMD ready (if=0x%x ver=0x%x)",
              pArgs->Interface, pArgs->Version);
    return S_OK;
}
