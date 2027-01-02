/* Elish SM8250 camera clocks and polled CCI. */
#include "elish_camera.h"
#include <stdarg.h>
#define LOG_BUF_CAP 16384
static CHAR g_logBuf[LOG_BUF_CAP];
static ULONG g_logLen;
static FAST_MUTEX g_logLock;

static ULONG ReadLog(PVOID out, size_t len)
{
    ULONG bytes;
    ExAcquireFastMutex(&g_logLock);
    bytes = (ULONG)min(len, g_logLen);
    RtlCopyMemory(out, g_logBuf, bytes);
    ExReleaseFastMutex(&g_logLock);
    return bytes;
}

VOID LogLine(PCSTR fmt, ...)
{
    CHAR line[512];
    LARGE_INTEGER sysTime, locTime;
    TIME_FIELDS tf;
    SIZE_T hdrLen = 0, bodyLen = 0;
    va_list ap;

    KeQuerySystemTimePrecise(&sysTime);
    ExSystemTimeToLocalTime(&sysTime, &locTime);
    RtlTimeToTimeFields(&locTime, &tf);

    RtlStringCbPrintfA(line, sizeof(line), "[%02d:%02d:%02d.%03d] ",
                       tf.Hour, tf.Minute, tf.Second, tf.Milliseconds);
    RtlStringCbLengthA(line, sizeof(line), &hdrLen);

    va_start(ap, fmt);
    RtlStringCbVPrintfA(line + hdrLen, sizeof(line) - hdrLen - 2, fmt, ap);
    va_end(ap);

    RtlStringCbLengthA(line, sizeof(line) - 2, &bodyLen);
    line[bodyLen++] = '\r';
    line[bodyLen++] = '\n';
    line[bodyLen] = '\0';

    // Keep high-frequency preview diagnostics in RAM. No per-line file I/O.
    if (KeGetCurrentIrql() <= APC_LEVEL) {
        ExAcquireFastMutex(&g_logLock);
        if (g_logLen + bodyLen >= LOG_BUF_CAP) {
            ULONG skip=LOG_BUF_CAP/4;
            while (skip<g_logLen && g_logBuf[skip-1]!='\n') ++skip;
            RtlMoveMemory(g_logBuf,g_logBuf+skip,g_logLen-skip);
            g_logLen-=skip;
        }
        {
            RtlCopyMemory(g_logBuf + g_logLen, line, bodyLen);
            g_logLen += (ULONG)bodyLen;
        }
        ExReleaseFastMutex(&g_logLock);
    }
}

/* ---------------- MMIO & Sleep Helpers ---------------- */
PUCHAR MapPhys(ULONGLONG pa, SIZE_T len)
{
    PHYSICAL_ADDRESS a;
    a.QuadPart = (LONGLONG)pa;
    return (PUCHAR)MmMapIoSpaceEx(a, len, PAGE_READWRITE | PAGE_NOCACHE);
}

VOID UnmapPhys(PUCHAR p, SIZE_T len)
{
    if (p) {
        MmUnmapIoSpace(p, len);
    }
}

ULONG R32(PUCHAR base, ULONG off)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(base + off));
}

VOID W32(PUCHAR base, ULONG off, ULONG val)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(base + off), val);
    KeMemoryBarrier();
}

VOID MsSleep(ULONG ms)
{
    LARGE_INTEGER dt;
    dt.QuadPart = -10000LL * (LONGLONG)ms;
    KeDelayExecutionThread(KernelMode, FALSE, &dt);
}

/* ---------------- TLMM (SM8250 3-tile map) ---------------- */
#define TLMM_BASE     0x0F100000ull
#define TLMM_TILE_MAP "SSSSNNNNNNNNNNNNNNNNNNNNSSSSNNNNSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSNNNSSSSSSSSNNNNNNNNSSSSSSSNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNSSSSSSSSWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW"
#define TLMM_MAX_PIN  180u

static ULONGLONG TlmmPinPa(ULONG pin)
{
    CHAR t;
    ULONGLONG tileOff = 0;
    if (pin >= TLMM_MAX_PIN) return 0;
    t = TLMM_TILE_MAP[pin];
    if (t == 'S') tileOff = 0x400000ull;
    else if (t == 'N') tileOff = 0x800000ull;
    else tileOff = 0ull;
    return TLMM_BASE + tileOff + 0x1000ull * pin;
}

BOOLEAN TlmmSave(ULONG pin, ULONG *ctl, ULONG *io)
{
    ULONGLONG pa = TlmmPinPa(pin);
    PUCHAR p = pa ? MapPhys(pa, 0x1000) : NULL;
    if (p) {
        *ctl = R32(p, 0);
        *io  = R32(p, 4);
        UnmapPhys(p, 0x1000);
        return TRUE;
    }
    return FALSE;
}

VOID TlmmRestore(ULONG pin, ULONG ctl, ULONG io)
{
    ULONGLONG pa = TlmmPinPa(pin);
    PUCHAR p = pa ? MapPhys(pa, 0x1000) : NULL;
    if (p) {
        W32(p, 4, io);
        W32(p, 0, ctl);
        UnmapPhys(p, 0x1000);
    }
}

VOID TlmmSetFunc(ULONG pin, ULONG func, ULONG pull, ULONG drv)
{
    ULONGLONG pa = TlmmPinPa(pin);
    PUCHAR p = pa ? MapPhys(pa, 0x1000) : NULL;
    if (p) {
        W32(p, 0, (pull & 3u) | ((func & 0xFu) << 2) | ((drv & 7u) << 6));
        UnmapPhys(p, 0x1000);
    }
}

VOID TlmmSetGpioOut(ULONG pin, ULONG val, ULONG pull, ULONG drv)
{
    ULONGLONG pa = TlmmPinPa(pin);
    PUCHAR p = pa ? MapPhys(pa, 0x1000) : NULL;
    if (p) {
        W32(p, 4, val ? 2u : 0u);
        W32(p, 0, (pull & 3u) | (0u << 2) | ((drv & 7u) << 6) | (1u << 9));
        UnmapPhys(p, 0x1000);
    }
}

/* ---------------- SPMI Observer Read-Only Probe ---------------- */
#define SPMI_CORE_PA  0x0C440000ull
#define SPMI_CORE_SZ  0x1100
#define SPMI_CNFG_PA  0x0C40A000ull
#define SPMI_CNFG_SZ  0x2000
#define SPMI_OBS_PA   0x0E600000ull
#define SPMI_OBS_SZ   0x10000

static NTSTATUS SpmiObsRead(PUCHAR core, PUCHAR obs, UCHAR sid, USHORT addr, UCHAR *buf, ULONG len, LONG *outApid)
{
    USHORT ppid = (USHORT)(((USHORT)sid << 8) | (addr >> 8));
    LONG apid = -1;
    ULONG n, off, st = 0, d, i, t;

    if (outApid) *outApid = -1;
    if (len < 1 || len > 4) return STATUS_INVALID_PARAMETER;
    for (n = 0; 0x900 + 4 * n < SPMI_CORE_SZ; n++) {
        ULONG v = R32(core, 0x900 + 4 * n);
        if (v && ((v >> 8) & 0xFFFu) == ppid) {
            apid = (LONG)n;
            break;
        }
    }
    if (apid < 0) return STATUS_NOT_FOUND;
    if (outApid) *outApid = apid;

    off = 0x80u * (ULONG)apid;
    W32(obs, off + 0x00, (15u << 27) | ((addr & 0xFFu) << 4) | (len - 1u));
    for (t = 0; t < 1000; t++) {
        st = R32(obs, off + 0x08);
        if (st) break;
        KeStallExecutionProcessor(1);
    }
    if (!(st & 1u) || (st & 0xEu)) return STATUS_IO_DEVICE_ERROR;
    d = R32(obs, off + 0x18);
    for (i = 0; i < len; i++) {
        buf[i] = (UCHAR)(d >> (8 * i));
    }
    return STATUS_SUCCESS;
}

BOOLEAN PollZeroMask(PUCHAR base, ULONG off, ULONG mask, ULONG maxUs, ULONG *lastVal)
{
    ULONG i, v = 0;
    for (i = 0; i <= maxUs; i += 10) {
        v = R32(base, off);
        if ((v & mask) == 0) {
            if (lastVal) *lastVal = v;
            return TRUE;
        }
        KeStallExecutionProcessor(10);
    }
    if (lastVal) *lastVal = v;
    return FALSE;
}

BOOLEAN PollSetMask(PUCHAR base, ULONG off, ULONG mask, ULONG maxUs, ULONG *lastVal)
{
    ULONG i, v = 0;
    for (i = 0; i <= maxUs; i += 10) {
        v = R32(base, off);
        if ((v & mask) == mask) {
            if (lastVal) *lastVal = v;
            return TRUE;
        }
        KeStallExecutionProcessor(10);
    }
    if (lastVal) *lastVal = v;
    return FALSE;
}

BOOLEAN EnableBranch(PUCHAR base, PCSTR name, ULONG off, ULONG timeoutUs)
{
    ULONG before = R32(base, off), after = 0;
    BOOLEAN ok;
    W32(base, off, before | 1u);
    ok = PollZeroMask(base, off, 0x80000000u, timeoutUs, &after);
    LogLine("clk: %-22s @+%04X %08X -> %08X (%s)", name, off, before, after, ok ? "ON" : "TIMEOUT");
    return ok;
}

/* ---------------- Qualcomm CCI0/CCI1 Polled I2C ---------------- */
#define CCI_HW_VERSION              0x000
#define CCI_RESET_CMD               0x004
#define CCI_RESET_CMD_MASK          0x0F73F3F7u
#define CCI_QUEUE_START             0x008
#define CCI_HALT_REQ                0x034
#define CCI_I2C_Mm_SCL_CTL(m)       (0x100 + 0x100 * (m))
#define CCI_I2C_Mm_SDA_CTL_0(m)     (0x104 + 0x100 * (m))
#define CCI_I2C_Mm_SDA_CTL_1(m)     (0x108 + 0x100 * (m))
#define CCI_I2C_Mm_SDA_CTL_2(m)     (0x10C + 0x100 * (m))
#define CCI_I2C_Mm_MISC_CTL(m)      (0x110 + 0x100 * (m))
#define CCI_I2C_Mm_READ_DATA(m)     (0x118 + 0x100 * (m))
#define CCI_I2C_Mm_READ_BUF_LVL(m)  (0x11C + 0x100 * (m))
#define CCI_I2C_Mm_Qn_EXEC_CNT(m,q) (0x300 + 0x200 * (m) + 0x100 * (q))
#define CCI_I2C_Mm_Qn_CUR_CNT(m,q)  (0x304 + 0x200 * (m) + 0x100 * (q))
#define CCI_I2C_Mm_Qn_REPORT(m,q)   (0x30C + 0x200 * (m) + 0x100 * (q))
#define CCI_I2C_Mm_Qn_LOAD(m,q)     (0x310 + 0x200 * (m) + 0x100 * (q))
#define CCI_IRQ_GLOBAL_CLEAR_CMD    0xC00
#define CCI_IRQ_MASK_0              0xC04
#define CCI_IRQ_CLEAR_0             0xC08
#define CCI_IRQ_STATUS_0            0xC0C

#define CCI_IRQ_RST_DONE_ACK        (1u << 24)
#define CCI_IRQ_M1_RD_DONE          (1u << 12)
#define CCI_IRQ_M1_Q0_REPORT        (1u << 16)
#define CCI_IRQ_M1_Q1_REPORT        (1u << 20)
#define CCI_IRQ_M1_NACK             ((1u << 29) | (1u << 30))
#define CCI_IRQ_M1_ERR              0x60EE6000u

#define CCI_SET_PARAM               1u
#define CCI_REPORT                  8u
#define CCI_WRITE                   9u
#define CCI_READ                    10u
#define CCI_REPORT_IRQ_EN           (1u << 8)

static VOID CciClearIrq(PUCHAR cci, ULONG mask)
{
    W32(cci, CCI_IRQ_CLEAR_0, mask);
    W32(cci, CCI_IRQ_GLOBAL_CLEAR_CMD, 1u);
}

BOOLEAN CciResetAndInit(PUCHAR cci, ULONG master, BOOLEAN fastMode)
{
    ULONG ver = R32(cci, CCI_HW_VERSION);
    ULONG st = 0, t;

    LogLine("cci: hw_version=%08X pre_irq_st=%08X pre_mask=%08X",
            ver, R32(cci, CCI_IRQ_STATUS_0), R32(cci, CCI_IRQ_MASK_0));

    /* Enable CCI internal status bits; SPI line is unconnected in GIC so CPU is not interrupted */
    W32(cci, CCI_IRQ_MASK_0, 0x7FFF7FF7u);
    CciClearIrq(cci, 0xFFFFFFFFu);

    W32(cci, CCI_RESET_CMD, CCI_RESET_CMD_MASK);
    for (t = 0; t < 50000; t += 10) {
        st = R32(cci, CCI_IRQ_STATUS_0);
        if (st & CCI_IRQ_RST_DONE_ACK) break;
        KeStallExecutionProcessor(10);
    }
    CciClearIrq(cci, st);
    if (!(st & CCI_IRQ_RST_DONE_ACK)) {
        LogLine("cci: reset timeout (irq_st=%08X)", st);
        return FALSE;
    }

    W32(cci, CCI_IRQ_MASK_0, 0x7FFF7FF7u);

    /* Timings from Linux drivers/i2c/busses/i2c-qcom-cci.c @ 19.2 MHz */
    if (!fastMode) {
        /* 100 kHz standard mode */
        W32(cci, CCI_I2C_Mm_SCL_CTL(master),   (78u << 16) | 114u);
        W32(cci, CCI_I2C_Mm_SDA_CTL_0(master), (28u << 16) | 28u);
        W32(cci, CCI_I2C_Mm_SDA_CTL_1(master), (10u << 16) | 77u);
        W32(cci, CCI_I2C_Mm_SDA_CTL_2(master), 118u);
        W32(cci, CCI_I2C_Mm_MISC_CTL(master),  (1u << 8) | (6u << 4) | 1u);
    } else {
        /* 400 kHz fast mode */
        W32(cci, CCI_I2C_Mm_SCL_CTL(master),   (20u << 16) | 28u);
        W32(cci, CCI_I2C_Mm_SDA_CTL_0(master), (21u << 16) | 21u);
        W32(cci, CCI_I2C_Mm_SDA_CTL_1(master), (13u << 16) | 18u);
        W32(cci, CCI_I2C_Mm_SDA_CTL_2(master), 32u);
        W32(cci, CCI_I2C_Mm_MISC_CTL(master),  (1u << 8) | (6u << 4) | 3u);
    }
    LogLine("cci: m%lu init OK (%s), scl=%08X", master, fastMode ? "400k" : "100k", R32(cci, CCI_I2C_Mm_SCL_CTL(master)));
    return TRUE;
}

static NTSTATUS CciWaitQueue(PUCHAR cci, ULONG master, ULONG queue, ULONG doneBits, ULONG *outIrq)
{
    ULONG cnt = R32(cci, CCI_I2C_Mm_Qn_CUR_CNT(master, queue));
    ULONG t, st = 0;

    /* M0 report and read-done bits precede M1 by 12 positions. */
    if (!master) doneBits >>= 12;
    W32(cci, CCI_I2C_Mm_Qn_EXEC_CNT(master, queue), cnt);
    W32(cci, CCI_QUEUE_START, 1u << (master * 2u + queue));

    for (t = 0; t < 50000; t += 10) {
        st = R32(cci, CCI_IRQ_STATUS_0);
        if (st & (doneBits | (master ? CCI_IRQ_M1_ERR : 0x18000ee6u))) break;
        KeStallExecutionProcessor(10);
    }
    if (outIrq) *outIrq = st;
    if (st) CciClearIrq(cci, st);

    if (st & (master ? CCI_IRQ_M1_ERR : 0x18000ee6u)) {
        W32(cci, CCI_HALT_REQ, (master == 1) ? 2u : 1u);
        MsSleep(2);
        CciClearIrq(cci, 0xFFFFFFFFu);
        return (st & (master ? CCI_IRQ_M1_NACK : (3u<<27))) ? STATUS_NO_SUCH_DEVICE : STATUS_IO_DEVICE_ERROR;
    }
    if (!(st & doneBits)) {
        return STATUS_IO_TIMEOUT;
    }
    return STATUS_SUCCESS;
}

NTSTATUS CciReadReg16(PUCHAR cci, ULONG master, UCHAR addr7, USHORT reg16, UCHAR *valOut, ULONG *irqLog)
{
    NTSTATUS st;
    ULONG w, lvl, data, irq = 0;

    CciClearIrq(cci, 0xFFFFFFFFu);

    /* Phase 1: Write 2-byte big-endian register address on Queue 0 */
    if (R32(cci, CCI_I2C_Mm_Qn_CUR_CNT(master, 0)) != 0) {
        W32(cci, CCI_I2C_Mm_Qn_LOAD(master, 0), CCI_REPORT | CCI_REPORT_IRQ_EN);
        (void)CciWaitQueue(cci, master, 0, CCI_IRQ_M1_Q0_REPORT, &irq);
    }
    W32(cci, CCI_I2C_Mm_Qn_LOAD(master, 0), CCI_SET_PARAM | ((ULONG)(addr7 & 0x7Fu) << 4));
    w = (CCI_WRITE | (2u << 4)) | (((ULONG)(reg16 >> 8) & 0xFFu) << 8) | (((ULONG)(reg16 & 0xFFu)) << 16);
    W32(cci, CCI_I2C_Mm_Qn_LOAD(master, 0), w);
    W32(cci, CCI_I2C_Mm_Qn_LOAD(master, 0), CCI_REPORT | CCI_REPORT_IRQ_EN);

    st = CciWaitQueue(cci, master, 0, CCI_IRQ_M1_Q0_REPORT, &irq);
    if (irqLog) *irqLog = irq;
    if (!NT_SUCCESS(st)) return st;

    /* Phase 2: Read 1 byte on Queue 1 */
    if (R32(cci, CCI_I2C_Mm_Qn_CUR_CNT(master, 1)) != 0) {
        W32(cci, CCI_I2C_Mm_Qn_LOAD(master, 1), CCI_REPORT | CCI_REPORT_IRQ_EN);
        (void)CciWaitQueue(cci, master, 1, CCI_IRQ_M1_Q1_REPORT, &irq);
    }
    W32(cci, CCI_I2C_Mm_Qn_LOAD(master, 1), CCI_SET_PARAM | ((ULONG)(addr7 & 0x7Fu) << 4));
    W32(cci, CCI_I2C_Mm_Qn_LOAD(master, 1), CCI_READ | (1u << 4));

    st = CciWaitQueue(cci, master, 1, CCI_IRQ_M1_RD_DONE | CCI_IRQ_M1_Q1_REPORT, &irq);
    if (irqLog) *irqLog = irq;
    if (!NT_SUCCESS(st)) return st;

    lvl = R32(cci, CCI_I2C_Mm_READ_BUF_LVL(master));
    if (lvl == 0) return STATUS_DATA_ERROR;
    data = R32(cci, CCI_I2C_Mm_READ_DATA(master));
    while (lvl > 1) { (void)R32(cci, CCI_I2C_Mm_READ_DATA(master)); lvl--; }

    /* Byte 0 [7:0] is dummy first byte in Qualcomm CCI READ_DATA FIFO; actual byte is [15:8] */
    *valOut = (UCHAR)((data >> 8) & 0xFFu);
    return STATUS_SUCCESS;
}

NTSTATUS CciWriteReg8(PUCHAR cci, ULONG master, UCHAR addr7, USHORT reg16, UCHAR val8, ULONG *irqLog)
{
    ULONG w, irq = 0;
    NTSTATUS st;

    CciClearIrq(cci, 0xFFFFFFFFu);
    if (R32(cci, CCI_I2C_Mm_Qn_CUR_CNT(master, 0)) != 0) {
        W32(cci, CCI_I2C_Mm_Qn_LOAD(master, 0), CCI_REPORT | CCI_REPORT_IRQ_EN);
        (void)CciWaitQueue(cci, master, 0, CCI_IRQ_M1_Q0_REPORT, &irq);
    }
    W32(cci, CCI_I2C_Mm_Qn_LOAD(master, 0), CCI_SET_PARAM | ((ULONG)(addr7 & 0x7Fu) << 4));
    w = (CCI_WRITE | (3u << 4))
      | (((ULONG)(reg16 >> 8) & 0xFFu) << 8)
      | (((ULONG)(reg16 & 0xFFu)) << 16)
      | ((ULONG)val8 << 24);
    W32(cci, CCI_I2C_Mm_Qn_LOAD(master, 0), w);
    W32(cci, CCI_I2C_Mm_Qn_LOAD(master, 0), CCI_REPORT | CCI_REPORT_IRQ_EN);

    st = CciWaitQueue(cci, master, 0, CCI_IRQ_M1_Q0_REPORT, &irq);
    if (irqLog) *irqLog = irq;
    return st;
}


/* CCI packets carry the command and first three bytes in one FIFO word. */
NTSTATUS Hi556Write(PUCHAR cci, USHORT reg, USHORT value)
{
    ULONG irq=0;
    if (!CameraDepth || R32(cci,CCI_I2C_Mm_Qn_CUR_CNT(1,0))) return STATUS_DEVICE_BUSY;
    CciClearIrq(cci,MAXULONG);
    W32(cci,CCI_I2C_Mm_Qn_LOAD(1,0),CCI_SET_PARAM | (0x20u<<4));
    W32(cci,CCI_I2C_Mm_Qn_LOAD(1,0),CCI_WRITE | (4u<<4) | (reg&0xff00u) |
        ((ULONG)(reg&255u)<<16) | ((ULONG)(value>>8)<<24));
    W32(cci,CCI_I2C_Mm_Qn_LOAD(1,0),value&255u);
    W32(cci,CCI_I2C_Mm_Qn_LOAD(1,0),CCI_REPORT | CCI_REPORT_IRQ_EN);
    return CciWaitQueue(cci,1,0,CCI_IRQ_M1_Q0_REPORT,&irq);
}

/* CN3927V uses an unaddressed two-byte write on CCI0 master 0. */
NTSTATUS CameraLensCommand(PUCHAR cci, USHORT word)
{
    if (!CameraRear || !cci || R32(cci,CCI_I2C_Mm_Qn_CUR_CNT(0,0))) return STATUS_DEVICE_BUSY;
    CciClearIrq(cci,MAXULONG);
    W32(cci,CCI_I2C_Mm_Qn_LOAD(0,0),CCI_SET_PARAM | (0x0cu<<4));
    W32(cci,CCI_I2C_Mm_Qn_LOAD(0,0),CCI_WRITE | (2u<<4) | (word&0xff00u) | ((word&0xffu)<<16));
    W32(cci,CCI_I2C_Mm_Qn_LOAD(0,0),CCI_REPORT | CCI_REPORT_IRQ_EN);
    NTSTATUS st=CciWaitQueue(cci,0,0,CCI_IRQ_M1_Q0_REPORT,NULL);
    KeStallExecutionProcessor(80);
    return st;
}

// Single exclusive root bridge. File cleanup, timeout and D0 exit serialize
// with capture so the IOVA cannot disappear under a running write master.
static WDFWAITLOCK previewLock;
static WDFTIMER previewIdle;
static ULONGLONG previewDeadline;
static BOOLEAN quarantined;
static VOID EndSession(BOOLEAN keepPower)
{
    previewDeadline=0;
    if (!NT_SUCCESS(CameraEndPreview(keepPower)) || keepPower) quarantined=TRUE;
}
static EVT_WDF_TIMER CamIdle;
static VOID CamIdle(WDFTIMER timer)
{
    WdfWaitLockAcquire(previewLock,NULL);
    if (previewDeadline) {
        LONGLONG left=(LONGLONG)(previewDeadline-KeQueryInterruptTime());
        if (left>0) WdfTimerStart(timer,-left);
        else EndSession(FALSE);
    }
    WdfWaitLockRelease(previewLock);
}
static VOID ClosePreview(VOID)
{
    WdfWaitLockAcquire(previewLock,NULL);
    EndSession(FALSE);
    WdfWaitLockRelease(previewLock);
}
static EVT_WDF_FILE_CLEANUP CamCleanup;
static VOID CamCleanup(WDFFILEOBJECT file)
{
    UNREFERENCED_PARAMETER(file);
    ClosePreview();
}
static EVT_WDF_DEVICE_D0_EXIT CamExit;
static NTSTATUS CamExit(WDFDEVICE device,WDF_POWER_DEVICE_STATE state)
{
    UNREFERENCED_PARAMETER(device);
    UNREFERENCED_PARAMETER(state);
    ClosePreview();
    return STATUS_SUCCESS;
}
BOOLEAN CameraRear, CameraDepth, CameraDepthBinned;
static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL CamEvtIoctl;
static VOID CamEvtIoctl(WDFQUEUE q, WDFREQUEST req, size_t outLen, size_t inLen, ULONG code)
{
    NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST;
    PVOID out=NULL;
    BOOLEAN keepPower=FALSE;
    BOOLEAN depth=TRUE, rear=FALSE;
    switch (code) {
    case IOCTL_ELISHCAM_DEPTH_ID: code=IOCTL_ELISHCAM_PROBE_ID; break;
    case IOCTL_ELISHCAM_DEPTH_MODE: code=IOCTL_ELISHCAM_START; break;
    case IOCTL_ELISHCAM_DEPTH_RX: code=IOCTL_ELISHCAM_RX_IFE1; break;
    case IOCTL_ELISHCAM_DEPTH_FRAME: code=IOCTL_ELISHCAM_GET_FRAME_IFE1; break;
    case IOCTL_ELISHCAM_DEPTH_BIN_PREVIEW: code=IOCTL_ELISHCAM_PREVIEW_IFE1; break;
    default: depth=FALSE; break;
    }
    rear=TRUE;
    switch (code) {
    case IOCTL_ELISHCAM_REAR_ID: code=IOCTL_ELISHCAM_PROBE_ID; break;
    case IOCTL_ELISHCAM_REAR_MODE: code=IOCTL_ELISHCAM_START; break;
    case IOCTL_ELISHCAM_REAR_RX: code=IOCTL_ELISHCAM_RX_IFE1; break;
    case IOCTL_ELISHCAM_REAR_FRAME: code=IOCTL_ELISHCAM_GET_FRAME_IFE1; break;
    case IOCTL_ELISHCAM_REAR_PREVIEW: code=IOCTL_ELISHCAM_PREVIEW_IFE1; break;
    default: rear=FALSE; break;
    }
    const ULONG packetBytes=sizeof(ELISHCAM_FRAME_HDR)+(depth ? (code==IOCTL_ELISHCAM_PREVIEW_IFE1 ? ELISHCAM_DEPTH_BIN_BYTES : ELISHCAM_DEPTH_BYTES) : rear ? ELISHCAM_REAR_BYTES : ELISHCAM_BYTES);
    BOOLEAN frame=code==IOCTL_ELISHCAM_GET_FRAME || code==IOCTL_ELISHCAM_GET_FRAME_IFE1;
    BOOLEAN streaming=code==IOCTL_ELISHCAM_PREVIEW_IFE1;
    ULONG info = 0;
    UNREFERENCED_PARAMETER(q);
    ULONG focus=ELISH_FOCUS_AUTO;
    if (streaming && WdfRequestGetRequestorMode(req)!=KernelMode) {
        WdfRequestComplete(req,STATUS_ACCESS_DENIED);return;
    }
    if (streaming && rear && inLen) {
        PULONG command=NULL;
        st=WdfRequestRetrieveInputBuffer(req,sizeof(ULONG),(PVOID*)&command,NULL);
        if (!NT_SUCCESS(st)) {WdfRequestComplete(req,st);return;}
        focus=*command;
        if (inLen!=sizeof(ULONG) || (focus!=ELISH_FOCUS_AUTO && focus>ELISH_FOCUS_MAX)) {
            WdfRequestComplete(req,STATUS_INVALID_PARAMETER);return;
        }
    }
    if (frame || streaming) {
        st=WdfRequestRetrieveOutputBuffer(req,packetBytes,&out,NULL);
        if (!NT_SUCCESS(st)) {WdfRequestComplete(req,st);return;}
    }
    WdfWaitLockAcquire(previewLock,NULL);
    if (quarantined && code!=IOCTL_ELISHCAM_DIAG) { st=STATUS_DEVICE_BUSY;goto complete; }
    if (code!=IOCTL_ELISHCAM_DIAG) {
        if (previewDeadline && (!streaming || CameraRear!=rear || CameraDepth!=depth)) {st=STATUS_DEVICE_BUSY;goto complete;}
        CameraRear=rear; CameraDepth=depth; CameraDepthBinned=depth && streaming;
    }
    if (streaming) {
        st=CameraPreview(out,&keepPower,focus);
        if (NT_SUCCESS(st)) {
            info=packetBytes;
            previewDeadline=KeQueryInterruptTime()+15000000ULL;
            WdfTimerStart(previewIdle,WDF_REL_TIMEOUT_IN_MS(1500));
        } else EndSession(keepPower);
        goto complete;
    }
    if (frame || code == IOCTL_ELISHCAM_START || code == IOCTL_ELISHCAM_PROBE_ID ||
        code == IOCTL_ELISHCAM_CLOCKS || code == IOCTL_ELISHCAM_RX ||
        code == IOCTL_ELISHCAM_CLOCKS_IFE1 || code == IOCTL_ELISHCAM_RX_IFE1 || code == IOCTL_ELISHCAM_CLOCKS_IFE1_CAPTURE) {
        st = CameraPlatformPower(TRUE);
        if (NT_SUCCESS(st)) {
            PUCHAR cci = NULL;
            NTSTATUS sensorCleanup, platformCleanup;
            st = CameraCheckDovdd();
            if (NT_SUCCESS(st)) {
                cci = MapPhys(SENSOR_CCI_PA, CCI1_SZ);
                if (!cci) st = STATUS_INSUFFICIENT_RESOURCES;
            }
            if (NT_SUCCESS(st)) {
                st = CameraPowerOn(cci);
                LogLine("%s chip ID probe: %08X", SENSOR_NAME, st);
                if (NT_SUCCESS(st) && code != IOCTL_ELISHCAM_PROBE_ID) {
                    st = CameraProbe(cci, code, out, &keepPower);
                    LogLine("%s sensor sequence: %08X", SENSOR_NAME, st);
                }
            }
            if (!keepPower) {
                sensorCleanup = CameraPowerOff();
                platformCleanup = CameraPlatformPower(FALSE);
            } else {
                quarantined=TRUE;
                sensorCleanup=platformCleanup=STATUS_DEVICE_BUSY;
                LogLine("dma: VFE reset unconfirmed, power and mapping held until reboot");
            }
            UnmapPhys(cci, CCI1_SZ);
            if (NT_SUCCESS(st) && !NT_SUCCESS(sensorCleanup)) st = sensorCleanup;
            if (NT_SUCCESS(st) && !NT_SUCCESS(platformCleanup)) st = platformCleanup;
        }
    }
    if (code == IOCTL_ELISHCAM_MAP) {
        CAM_FRAME_MAP *m=NULL;
        st=FrameOpen(&m,FALSE,FALSE);
        if (NT_SUCCESS(st)) st=FrameClose(m,TRUE);
        LogLine("vcm: map probe=%08X",st);
    }
    if (code == IOCTL_ELISHCAM_MAP_INSPECT) st=FrameInspect();
    if (frame && NT_SUCCESS(st)) info=packetBytes;
    if (code == IOCTL_ELISHCAM_DIAG) {
        st = WdfRequestRetrieveOutputBuffer(req, 1, &out, NULL);
        if (NT_SUCCESS(st)) {
            info = ReadLog(out, outLen);
        }
    }
complete:
    WdfWaitLockRelease(previewLock);
    WdfRequestCompleteWithInformation(req, st, info);
}

static EVT_WDF_DRIVER_DEVICE_ADD CamAdd;
static NTSTATUS CamAdd(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    DECLARE_CONST_UNICODE_STRING(name, L"\\Device\\ElishCam");
    DECLARE_CONST_UNICODE_STRING(link, L"\\DosDevices\\ElishCam");
    DECLARE_CONST_UNICODE_STRING(acl, L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;LS)");
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_IO_QUEUE_CONFIG queue;
    WDFDEVICE device;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(driver);
    WdfDeviceInitSetDeviceType(init, ELISHCAM_DEVICE_TYPE);
    WDF_FILEOBJECT_CONFIG files;
    WDF_FILEOBJECT_CONFIG_INIT(&files,WDF_NO_EVENT_CALLBACK,WDF_NO_EVENT_CALLBACK,CamCleanup);
    WdfDeviceInitSetFileObjectConfig(init,&files,WDF_NO_OBJECT_ATTRIBUTES);
    WDF_PNPPOWER_EVENT_CALLBACKS power;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&power);
    power.EvtDeviceD0Exit=CamExit;
    WdfDeviceInitSetPnpPowerEventCallbacks(init,&power);
    WdfDeviceInitSetExclusive(init, TRUE);
    st = WdfDeviceInitAssignName(init, &name);
    if (!NT_SUCCESS(st)) return st;
    st = WdfDeviceInitAssignSDDLString(init, &acl);
    if (!NT_SUCCESS(st)) return st;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ExecutionLevel = WdfExecutionLevelPassive;
    st = WdfDeviceCreate(&init, &attrs, &device);
    if (!NT_SUCCESS(st)) return st;
    st = WdfDeviceCreateSymbolicLink(device, &link);
    if (!NT_SUCCESS(st)) return st;
    g_camera = device;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject=device;
    st=WdfWaitLockCreate(&attrs,&previewLock);
    if (!NT_SUCCESS(st)) return st;
    WDF_TIMER_CONFIG timer;
    WDF_TIMER_CONFIG_INIT(&timer,CamIdle);
    timer.AutomaticSerialization=FALSE;
    attrs.ExecutionLevel=WdfExecutionLevelPassive;
    st=WdfTimerCreate(&timer,&attrs,&previewIdle);
    if (!NT_SUCCESS(st)) return st;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queue, WdfIoQueueDispatchSequential);
    queue.EvtIoDeviceControl = CamEvtIoctl;
    return WdfIoQueueCreate(device, &queue, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
}

DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG cfg;
    ExInitializeFastMutex(&g_logLock);
    WDF_DRIVER_CONFIG_INIT(&cfg, CamAdd);
    return WdfDriverCreate(driver, path, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}

/* L1C is shared with the rear cameras. Only the platform owner may vote on it. */
NTSTATUS CameraCheckDovdd(VOID)
{
    PUCHAR core = MapPhys(SPMI_CORE_PA, SPMI_CORE_SZ), obs = MapPhys(SPMI_OBS_PA, SPMI_OBS_SZ);
    NTSTATUS st = STATUS_DEVICE_NOT_READY;
    UCHAR en = 0, mv[2] = {0};
    ULONG millivolts;
    if (!core || !obs) goto done;
    st = SpmiObsRead(core, obs, 5, 0x4046, &en, 1, NULL);
    if (!NT_SUCCESS(st)) goto done;
    st = SpmiObsRead(core, obs, 5, 0x4040, mv, 2, NULL);
    if (!NT_SUCCESS(st)) goto done;
    millivolts = mv[0] | ((ULONG)mv[1] << 8);
    if (!(en & 0x80) || millivolts != 1800) st = STATUS_DEVICE_NOT_READY;
    LogLine("PM8150L L1C prerequisite: en=%02X vset=%lumV st=%08X", en, millivolts, st);
done:
    UnmapPhys(obs,SPMI_OBS_SZ); UnmapPhys(core,SPMI_CORE_SZ);
    return st;
}

NTSTATUS CameraCheckPhyRails(VOID)
{
    PUCHAR core = MapPhys(SPMI_CORE_PA, SPMI_CORE_SZ), obs = MapPhys(SPMI_OBS_PA, SPMI_OBS_SZ);
    NTSTATUS st = STATUS_INSUFFICIENT_RESOURCES;
    if (core && obs) for (ULONG i = 0; i < 2; i++) {
        USHORT off = i ? 0x4800 : 0x4400;
        UCHAR en, ready, v[2];
        st = SpmiObsRead(core, obs, 1, off+0x46, &en, 1, NULL);
        if (!NT_SUCCESS(st)) break;
        st = SpmiObsRead(core, obs, 1, off+8, &ready, 1, NULL);
        if (!NT_SUCCESS(st)) break;
        st = SpmiObsRead(core, obs, 1, off+0x40, v, 2, NULL);
        if (!NT_SUCCESS(st)) break;
        ULONG mv = v[0] + 256u*v[1];
        LogLine("phy: rail=%04X mv=%lu enable=%02X status=%02X",off,mv,en,ready);
        if (!(en & ready & 0x80) || mv != (i ? 1200u : 880u)) { st = STATUS_DEVICE_POWER_FAILURE; break; }
    }
    UnmapPhys(obs,SPMI_OBS_SZ); UnmapPhys(core,SPMI_CORE_SZ);
    return st;
}
