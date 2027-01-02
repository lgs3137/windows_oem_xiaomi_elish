/* Elish SM8250 CAMSS and sensor mode probes. */
#include "elish_camera.h"

typedef struct _ELISH_SENSOR_REG8 { USHORT Register; UCHAR Value; } ELISH_SENSOR_REG8;

#include "elish_ov8856_stock.h"
/* ---------------- CAM_CC PLL0 & Stage 2 Clocks ---------------- */
#define CAMCC_PLL4_OFF              0x4000u
#define PLL_MODE_OFF                0x00u
#define PLL_L_VAL_OFF               0x04u
#define PLL_CAL_L_VAL_OFF           0x08u
#define PLL_USER_CTL_OFF            0x0Cu
#define PLL_USER_CTL_U_OFF          0x10u
#define PLL_USER_CTL_U1_OFF         0x14u
#define PLL_CONFIG_CTL_OFF          0x18u
#define PLL_CONFIG_CTL_U_OFF        0x1Cu
#define PLL_CONFIG_CTL_U1_OFF       0x20u
#define PLL_TEST_CTL_OFF            0x24u
#define PLL_TEST_CTL_U_OFF          0x28u
#define PLL_TEST_CTL_U1_OFF         0x2Cu
#define PLL_STATUS_OFF              0x30u
#define PLL_OPMODE_OFF              0x38u
#define PLL_ALPHA_VAL_OFF           0x40u

#define PLL_OUTCTRL                 (1u << 0)
#define PLL_RESET_N                 (1u << 2)
#define PLL_UPDATE_BYPASS           (1u << 23)
#define PLL_LOCK_DET                (1u << 31)
#define PLL_RUN                     1u
#define PLL_STANDBY                 0u
#define PLL_OUT_MASK                0x7u

#define CAMCC_CSI4PHYTIMER_RCGR     0x6080u
#define CAMCC_CSI4PHYTIMER_CBCR     0x6098u   /* cam_cc_csi4phytimer_clk */
#define CAMCC_CSIPHY4_CBCR          0x609Cu   /* cam_cc_csiphy4_clk */
#define CAMCC_SLOW_AHB_RCGR         0x7058u
#define CAMCC_CPHY_RX_RCGR          0xA068u
#define CAMCC_IFE_LITE_RCGR         0xC000u
#define CAMCC_IFE_LITE_CBCR         0xC018u
#define CAMCC_IFE_LITE_CSID_RCGR    0xC01Cu
#define CAMCC_IFE_LITE_CSID_CBCR    0xC034u
#define CAMCC_IFE_LITE_CPHY_RX_CBCR 0xC03Cu
#define CAMCC_IFE_LITE_AHB_CBCR     0xC040u
#define CAMCC_IFE_LITE_AXI_CBCR     0xC044u
#define CAMCC_CAMNOC_RCGR           0xC0F8u

/* RCG2 CFG_RCGR: src_sel in [10:8], src_div (hid = 2*div - 1) in [4:0]
 * cam_cc_parent_map_0: 0=BI_TCXO, 2=PLL0_OUT_EVEN(600MHz), 3=PLL0_OUT_ODD(400MHz) */
#define RCG_CFG(src, hid)           ((((src) & 7u) << 8) | ((hid) & 0x1Fu))

static BOOLEAN EnableLucidPll(PUCHAR pll, ULONG n, ULONG l, ULONG alpha, ULONG div)
{
    ULONG mode = R32(pll, PLL_MODE_OFF);
    ULONG opm  = R32(pll, PLL_OPMODE_OFF);
    ULONG uctl = R32(pll, PLL_USER_CTL_OFF);
    ULONG post = 0;

    LogLine("pll%u: pre mode=%08X opmode=%08X l=%08X uctl=%08X status=%08X",
            n, mode, opm, R32(pll, PLL_L_VAL_OFF), uctl, R32(pll, PLL_STATUS_OFF));

    if ((opm & PLL_RUN) && (mode & PLL_OUTCTRL) && (mode & PLL_LOCK_DET)) {
        return R32(pll,PLL_L_VAL_OFF)==l && R32(pll,PLL_ALPHA_VAL_OFF)==alpha && (uctl&0xff07)==(div|PLL_OUT_MASK);
    }

    W32(pll,PLL_L_VAL_OFF,l);
    W32(pll,PLL_CAL_L_VAL_OFF,0x44u);
    W32(pll,PLL_ALPHA_VAL_OFF,alpha);
    W32(pll,PLL_CONFIG_CTL_OFF,0x20485699u);
    W32(pll,PLL_CONFIG_CTL_U_OFF,0x00002261u);
    W32(pll,PLL_CONFIG_CTL_U1_OFF,0x329A699Cu);
    W32(pll,PLL_USER_CTL_OFF,div);
    W32(pll,PLL_USER_CTL_U_OFF,0x00000805u);
    W32(pll,PLL_USER_CTL_U1_OFF,0u);

    mode = R32(pll,PLL_MODE_OFF);
    mode |= PLL_UPDATE_BYPASS;
    mode &= ~PLL_OUTCTRL;
    W32(pll,PLL_MODE_OFF,mode);

    W32(pll,PLL_OPMODE_OFF,PLL_STANDBY);
    mode |= PLL_RESET_N;
    W32(pll,PLL_MODE_OFF,mode);
    KeStallExecutionProcessor(10);

    W32(pll,PLL_OPMODE_OFF,PLL_RUN);
    if (!PollSetMask(pll,PLL_MODE_OFF,PLL_LOCK_DET,10000,&post)) {
        LogLine("pll%u: LOCK TIMEOUT mode=%08X status=%08X",n,post,R32(pll,PLL_STATUS_OFF));
        return FALSE;
    }

    uctl=R32(pll,PLL_USER_CTL_OFF)|PLL_OUT_MASK;
    W32(pll,PLL_USER_CTL_OFF,uctl);
    W32(pll,PLL_MODE_OFF,post|PLL_OUTCTRL);
    LogLine("pll%u: LOCKED mode=%08X uctl=%08X status=%08X",n,R32(pll,PLL_MODE_OFF),uctl,R32(pll,PLL_STATUS_OFF));
    return TRUE;
}

/* ---------------- CSIPHY4 (0x0AC72000) ---------------- */
#define CSIPHY4_PA                  0x0AC72000ull   /* CSIPHY4 (sm8250.dtsi camss reg "csiphy4") */
#define CSIPHY_SZ                  0x1000u
#define CSIPHY_CMN_OFF              0x800u
#define CSIPHY_STATUS_OFF           0x0B0u
#define CSIPHY_CTRL(n)              (CSIPHY_CMN_OFF + 4u * (n))
#define CSIPHY_STATUS(n)            (CSIPHY_CMN_OFF + CSIPHY_STATUS_OFF + 4u * (n))

#define P_DEF   0u
#define P_STL   1u
#define P_DNP   2u
#define P_SKEW  3u

typedef struct _CSIPHY_REG_OP {
    USHORT Off;
    UCHAR  Val;
    UCHAR  Type;
} CSIPHY_REG_OP;

/* SM8250 GEN2 1.2.1 2PH table from drivers/media/platform/qcom/camss/camss-csiphy-3ph-1-0.c */
static const CSIPHY_REG_OP g_csiphy_sm8250[] = {
    { 0x0030, 0x00, P_DEF }, { 0x0900, 0x05, P_DEF }, { 0x0908, 0x10, P_DEF }, { 0x0904, 0x00, P_DEF },
    { 0x0904, 0x07, P_DEF }, { 0x0004, 0x0C, P_DEF }, { 0x002C, 0x01, P_DEF }, { 0x0034, 0x07, P_DEF },
    { 0x0010, 0x02, P_DEF }, { 0x001C, 0x08, P_DEF }, { 0x003C, 0xB8, P_DEF }, { 0x0008, 0x10, P_STL },
    { 0x0000, 0x8D, P_DEF }, { 0x000C, 0x00, P_DNP }, { 0x0038, 0xFE, P_DEF }, { 0x0014, 0x60, P_DEF },
    { 0x0028, 0x00, P_DNP }, { 0x0024, 0x00, P_DNP }, { 0x0800, 0x02, P_DEF }, { 0x0884, 0x01, P_DEF },
    { 0x0730, 0x00, P_DEF }, { 0x0C80, 0x05, P_DEF }, { 0x0C88, 0x10, P_DEF }, { 0x0C84, 0x00, P_DEF },
    { 0x0C84, 0x07, P_DEF }, { 0x0704, 0x0C, P_DEF }, { 0x072C, 0x01, P_DEF }, { 0x0734, 0x07, P_DEF },
    { 0x0710, 0x02, P_DEF }, { 0x071C, 0x08, P_DEF }, { 0x073C, 0xB8, P_DEF }, { 0x0708, 0x10, P_STL },
    { 0x0700, 0x80, P_DEF }, { 0x070C, 0xA5, P_DEF }, { 0x0738, 0x1F, P_DEF }, { 0x0714, 0x60, P_DEF },
    { 0x0728, 0x04, P_DEF }, { 0x0724, 0x00, P_DNP }, { 0x0800, 0x02, P_DEF }, { 0x0884, 0x01, P_DEF },
    { 0x0230, 0x00, P_DEF }, { 0x0A00, 0x05, P_DEF }, { 0x0A08, 0x10, P_DEF }, { 0x0A04, 0x00, P_DEF },
    { 0x0A04, 0x07, P_DEF }, { 0x0204, 0x0C, P_DEF }, { 0x022C, 0x01, P_DEF }, { 0x0234, 0x07, P_DEF },
    { 0x0210, 0x02, P_DEF }, { 0x021C, 0x08, P_DEF }, { 0x023C, 0xB8, P_DEF }, { 0x0208, 0x10, P_STL },
    { 0x0200, 0x8D, P_DEF }, { 0x020C, 0x00, P_DNP }, { 0x0238, 0xFE, P_DEF }, { 0x0214, 0x60, P_DEF },
    { 0x0228, 0x00, P_DNP }, { 0x0224, 0x00, P_DNP }, { 0x0800, 0x02, P_DEF }, { 0x0884, 0x01, P_DEF },
    { 0x0430, 0x00, P_DEF }, { 0x0B00, 0x05, P_DEF }, { 0x0B08, 0x10, P_DEF }, { 0x0B04, 0x00, P_DEF },
    { 0x0B04, 0x07, P_DEF }, { 0x0404, 0x0C, P_DEF }, { 0x042C, 0x01, P_DEF }, { 0x0434, 0x07, P_DEF },
    { 0x0410, 0x02, P_DEF }, { 0x041C, 0x08, P_DEF }, { 0x043C, 0xB8, P_DEF }, { 0x0408, 0x10, P_STL },
    { 0x0400, 0x8D, P_DEF }, { 0x040C, 0x00, P_DNP }, { 0x0438, 0xFE, P_DEF }, { 0x0414, 0x60, P_DEF },
    { 0x0428, 0x00, P_DNP }, { 0x0424, 0x00, P_DNP }, { 0x0800, 0x02, P_DEF }, { 0x0884, 0x01, P_DEF },
    { 0x0630, 0x00, P_DEF }, { 0x0C00, 0x05, P_DEF }, { 0x0C08, 0x10, P_DEF }, { 0x0C04, 0x00, P_DEF },
    { 0x0C04, 0x07, P_DEF }, { 0x0604, 0x0C, P_DEF }, { 0x062C, 0x01, P_DEF }, { 0x0634, 0x07, P_DEF },
    { 0x0610, 0x02, P_DEF }, { 0x061C, 0x08, P_DEF }, { 0x063C, 0xB8, P_DEF }, { 0x0608, 0x10, P_STL },
    { 0x0600, 0x8D, P_DEF }, { 0x060C, 0x00, P_DNP }, { 0x0638, 0xFE, P_DEF }, { 0x0614, 0x60, P_DEF },
    { 0x0628, 0x00, P_DNP }, { 0x0624, 0x00, P_DNP }, { 0x0800, 0x02, P_DEF }, { 0x0884, 0x01, P_DEF },
};

#define PHY_LANES (CameraRear ? 0xd5u : 0x85u)
static VOID CsiphyResetAndEnable(PUCHAR phy, ULONG settleCnt)
{
    ULONG i, ver;

    W32(phy, CSIPHY_CTRL(0), 0x1u);
    MsSleep(6);
    W32(phy, CSIPHY_CTRL(0), 0x0u);

    W32(phy, CSIPHY_CTRL(6), 0x2u); /* SHOW_REV_ID */
    ver = (R32(phy, CSIPHY_STATUS(12)) & 0xFFu)
        | ((R32(phy, CSIPHY_STATUS(13)) & 0xFFu) << 8)
        | ((R32(phy, CSIPHY_STATUS(14)) & 0xFFu) << 16)
        | ((R32(phy, CSIPHY_STATUS(15)) & 0xFFu) << 24);
    LogLine("csiphy: hw_version=%08X settle_cnt=0x%02lX", ver, settleCnt);

    /* D-PHY clock on bit 7, data lanes on even bits 0 through 6. */
    W32(phy, CSIPHY_CTRL(5), PHY_LANES);
    W32(phy, CSIPHY_CTRL(6), 0x01u); /* COMMON_PWRDN_B */
    W32(phy, CSIPHY_CTRL(7), 0x02u);
    W32(phy, CSIPHY_CTRL(0), 0x00u);

    for (i = 0; i < RTL_NUMBER_OF(g_csiphy_sm8250); i++) {
        ULONG val;
        if (g_csiphy_sm8250[i].Type == P_DNP || g_csiphy_sm8250[i].Type == P_SKEW) {
            continue;
        }
        val = (g_csiphy_sm8250[i].Type == P_STL) ? (settleCnt & 0xFFu) : (ULONG)g_csiphy_sm8250[i].Val;
        W32(phy, g_csiphy_sm8250[i].Off, val);
    }

    for (i = 11; i < 22; i++) {
        W32(phy, CSIPHY_CTRL(i), 0u);
    }
    LogLine("csiphy: lanes enabled ctrl5=%08X ctrl6=%08X st0=%08X",
            R32(phy, CSIPHY_CTRL(5)), R32(phy, CSIPHY_CTRL(6)), R32(phy, CSIPHY_STATUS(0)));
}

static VOID CsiphyClearStatus(PUCHAR phy)
{
    ULONG i;
    for (i = 0; i < 11u; i++) {
        ULONG v = R32(phy, CSIPHY_STATUS(i)) & 0xFFu;
        W32(phy, CSIPHY_CTRL(22u + i), v);
    }
    W32(phy, CSIPHY_CTRL(10), 1u);
    W32(phy, CSIPHY_CTRL(10), 0u);
    for (i = 22u; i < 33u; i++) {
        W32(phy, CSIPHY_CTRL(i), 0u);
    }
}

static VOID CsiphyLogStatus(PUCHAR phy, PCSTR tag)
{
    LogLine("csiphy %s st[0..10]=%02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X",
            tag,
            R32(phy, CSIPHY_STATUS(0)) & 0xFFu, R32(phy, CSIPHY_STATUS(1)) & 0xFFu,
            R32(phy, CSIPHY_STATUS(2)) & 0xFFu, R32(phy, CSIPHY_STATUS(3)) & 0xFFu,
            R32(phy, CSIPHY_STATUS(4)) & 0xFFu, R32(phy, CSIPHY_STATUS(5)) & 0xFFu,
            R32(phy, CSIPHY_STATUS(6)) & 0xFFu, R32(phy, CSIPHY_STATUS(7)) & 0xFFu,
            R32(phy, CSIPHY_STATUS(8)) & 0xFFu, R32(phy, CSIPHY_STATUS(9)) & 0xFFu,
            R32(phy, CSIPHY_STATUS(10)) & 0xFFu);
}

static VOID CsiphyDisable(PUCHAR phy)
{
    W32(phy, CSIPHY_CTRL(5), 0u);
    W32(phy, CSIPHY_CTRL(6), 0u);
}

/* ---------------- VFE_LITE0 (0x0ACD9000) & CSID2 (0x0ACD9200) ---------------- */
#define VFE_LITE0_PA            0x0ACD9000ull
#define VFE_LITE0_SZ            0x2200u
#define CSID2_OFF               0x0200u
#define VFE1_PA                 0x0ACC3000ull
#define VFE1_SZ                 0xD000u
#define CSID1_OFF               0x1200u
#define IFE1_GDSCR              0xB004u
#define IFE1_GDSC_CFG           0xB008u
#define GDSC_UP                 (1u << 16)
#define GDSC_DOWN               (1u << 15)
#define IFE1_WM_CFG(wm)         (0xAC00u + 0x100u * (wm))
#define IFE1_WM_COUNT           26u

/* VFE Lite registers (vfe_is_lite = true) */
#define VFE_HW_VERSION          0x0000u
#define VFE_GLOBAL_RESET_CMD    0x000Cu
#define VFE_REG_UPDATE_CMD      0x0020u
#define VFE_IRQ_CMD             0x0024u
#define VFE_IRQ_MASK(n)         (0x0028u + 4u * (n))
#define VFE_IRQ_CLEAR(n)        (0x0034u + 4u * (n))
#define VFE_IRQ_STATUS(n)       (0x0040u + 4u * (n))
#define VFE_IRQ_RESET_ACK       (1u << 17)
#define VFE_IRQ_BUS_TOP         (1u << 4)

#define VFE_BUS_BASE            0x1A00u
#define VFE_BUS_WM_CGC_OVERRIDE (VFE_BUS_BASE + 0x008u)
#define VFE_BUS_IRQ_MASK(n)     (VFE_BUS_BASE + 0x018u + 4u * (n))
#define VFE_BUS_IRQ_CLEAR(n)    (VFE_BUS_BASE + 0x020u + 4u * (n))
#define VFE_BUS_IRQ_STATUS(n)   (VFE_BUS_BASE + 0x028u + 4u * (n))
#define VFE_BUS_IRQ_CLR_GLOBAL  (VFE_BUS_BASE + 0x030u)
#define VFE_BUS_WM_TEST_BUS     (VFE_BUS_BASE + 0x0DCu)
#define VFE_BUS_WM_CFG(wm)      (VFE_BUS_BASE + 0x200u + 0x100u * (wm))
#define VFE_BUS_WM_IMAGE_ADDR(wm) (VFE_BUS_BASE + 0x204u + 0x100u * (wm))
#define VFE_BUS_WM_FRAME_INCR(wm) (VFE_BUS_BASE + 0x208u + 0x100u * (wm))
#define VFE_BUS_WM_IMAGE_CFG_0(wm) (VFE_BUS_BASE + 0x20Cu + 0x100u * (wm))
#define VFE_BUS_WM_IMAGE_CFG_2(wm) (VFE_BUS_BASE + 0x214u + 0x100u * (wm))
#define VFE_BUS_WM_PACKER_CFG(wm)  (VFE_BUS_BASE + 0x218u + 0x100u * (wm))
#define VFE_BUS_WM_IRQ_SUB_PER(wm) (VFE_BUS_BASE + 0x230u + 0x100u * (wm))
#define VFE_BUS_WM_IRQ_SUB_PAT(wm) (VFE_BUS_BASE + 0x234u + 0x100u * (wm))
#define VFE_BUS_WM_FDROP_PER(wm)   (VFE_BUS_BASE + 0x238u + 0x100u * (wm))
#define VFE_BUS_WM_FDROP_PAT(wm)   (VFE_BUS_BASE + 0x23Cu + 0x100u * (wm))
#define VFE_BUS_WM_BURST_LIM(wm)   (VFE_BUS_BASE + 0x264u + 0x100u * (wm))

#define VFE_BUS_RDI0_RUP        (1u << 0)
#define VFE_BUS_COMP0_DONE      (1u << 4)

/* CSID Lite registers (csid_is_lite = true, base = vfe_lite0 + 0x200) */
#define CSID_HW_VERSION         0x000u
#define CSID_RST_STROBES        0x010u
#define CSID_RX_IRQ_STATUS      0x020u
#define CSID_RX_IRQ_MASK        0x024u
#define CSID_RX_IRQ_CLEAR       0x028u
#define CSID_RDI0_IRQ_STATUS    0x030u
#define CSID_RDI0_IRQ_MASK      0x034u
#define CSID_RDI0_IRQ_CLEAR     0x038u
#define CSID_TOP_IRQ_STATUS     0x070u
#define CSID_TOP_IRQ_MASK       0x074u
#define CSID_TOP_IRQ_CLEAR      0x078u
#define CSID_IRQ_CMD            0x080u
#define CSID_CSI2_RX_CFG0       0x100u
#define CSID_CSI2_RX_CFG1       0x104u
#define CSID_RDI0_CFG0          0x200u
#define CSID_RDI0_CFG1          0x204u
#define CSID_RDI0_CTRL          0x208u
#define CSID_RDI0_FRM_DROP_PAT  0x20Cu
#define CSID_RDI0_FRM_DROP_PER  0x210u
#define CSID_RDI0_IRQ_SUB_PAT   0x214u
#define CSID_RDI0_IRQ_SUB_PER   0x218u
#define CSID_RDI0_PIX_DROP_PAT  0x224u
#define CSID_RDI0_PIX_DROP_PER  0x228u
#define CSID_RDI0_LINE_DROP_PAT 0x22Cu
#define CSID_RDI0_LINE_DROP_PER 0x230u
#define CSID_TPG_CTRL           0x600u

static BOOLEAN CsidResetAndStart(PUCHAR csid, BOOLEAN full)
{
    ULONG st = 0, cfg0;

    LogLine("%s: pre hw_version=%08X", full ? "csid1" : "csid2", R32(csid, CSID_HW_VERSION));
    W32(csid, CSID_TOP_IRQ_CLEAR, 1u);
    W32(csid, CSID_IRQ_CMD, 1u);
    W32(csid, CSID_TOP_IRQ_MASK, 1u);
    W32(csid, CSID_IRQ_CMD, 1u);
    W32(csid, CSID_RST_STROBES, 0x1Eu);

    if (!PollSetMask(csid, CSID_TOP_IRQ_STATUS, 1u, 50000, &st)) {
        LogLine("%s: reset timeout top_st=%08X", full ? "csid1" : "csid2", st);
        return FALSE;
    }
    W32(csid, CSID_TOP_IRQ_CLEAR, st);
    W32(csid, CSID_RX_IRQ_CLEAR, 0xFFFFFFFFu);
    W32(csid, (CSID_RDI0_IRQ_CLEAR + (full ? 0x10u : 0u)), 0xFFFFFFFFu);
    W32(csid, CSID_IRQ_CMD, 1u);

    /* Poll raw status without routing a persistent interrupt to the GIC. */
    W32(csid, CSID_RX_IRQ_MASK, 0u);
    W32(csid, (CSID_RDI0_IRQ_MASK + (full ? 0x10u : 0u)), 0u);
    W32(csid, CSID_TOP_IRQ_MASK, 0u);

    W32(csid, CSID_TPG_CTRL, 0u);

    /* RDI0: BYTE_CNTR | FMT_MEASURE | TIMESTAMP | DECODE_PAYLOAD_ONLY(0xF) | DT_RAW10(0x2B) | VC=0 | DT_ID=0 */
    cfg0 = (1u << 0) | (1u << 1) | (1u << 2) | (0xFu << 12) | (0x2Bu << 16);
    W32(csid, (CSID_RDI0_CFG0 + (full ? 0x100u : 0u)), cfg0);
    W32(csid, (CSID_RDI0_CFG1 + (full ? 0x100u : 0u)), 2u);
    W32(csid, (CSID_RDI0_FRM_DROP_PER + (full ? 0x100u : 0u)), 1u);
    W32(csid, (CSID_RDI0_FRM_DROP_PAT + (full ? 0x100u : 0u)), 0u);
    W32(csid, (CSID_RDI0_IRQ_SUB_PER + (full ? 0x100u : 0u)), 1u);
    W32(csid, (CSID_RDI0_IRQ_SUB_PAT + (full ? 0x100u : 0u)), 0u);
    W32(csid, (CSID_RDI0_PIX_DROP_PER + (full ? 0x100u : 0u)), 1u);
    W32(csid, (CSID_RDI0_PIX_DROP_PAT + (full ? 0x100u : 0u)), 0u);
    W32(csid, (CSID_RDI0_LINE_DROP_PER + (full ? 0x100u : 0u)), 1u);
    W32(csid, (CSID_RDI0_LINE_DROP_PAT + (full ? 0x100u : 0u)), 0u);
    W32(csid, (CSID_RDI0_CTRL + (full ? 0x100u : 0u)), 0u);
    W32(csid, (CSID_RDI0_CFG0 + (full ? 0x100u : 0u)), cfg0 | (1u << 31)); /* ENABLE */

    /* [22:20] PHY select, [19:4] lane assignment, [1:0] lane count - 1. */
    W32(csid, CSID_CSI2_RX_CFG0, CameraRear ? ((1u<<20)|(0x3210u<<4)|3u) : (((CameraDepth?0u:4u)<<20)|(0x10u<<4)|1u));
    W32(csid, CSID_CSI2_RX_CFG1, (1u << 0) | (1u << 6)); /* ECC_EN | MISR_EN */
    W32(csid, 0x108, 0x2B1u); /* capture VC0 RAW10 long packet header */
    W32(csid, (CSID_RDI0_CTRL + (full ? 0x100u : 0u)), 1u); /* RESUME_AT_FRAME_BOUNDARY */

    LogLine("%s: started (%s) hw_ver=%08X rx_cfg0=%08X rdi0_cfg0=%08X",
            full ? "csid1" : "csid2", SENSOR_NAME, R32(csid, CSID_HW_VERSION),
            R32(csid, CSID_CSI2_RX_CFG0), R32(csid, (CSID_RDI0_CFG0 + (full ? 0x100u : 0u))));
    return TRUE;
}

static VOID CsidStop(PUCHAR csid, BOOLEAN full)
{
    W32(csid, CSID_TPG_CTRL, 0u);
    W32(csid, (CSID_RDI0_CTRL + (full ? 0x100u : 0u)), 0u);
    W32(csid, (CSID_RDI0_CFG0 + (full ? 0x100u : 0u)), R32(csid, (CSID_RDI0_CFG0 + (full ? 0x100u : 0u))) & ~(1u << 31));
}

/*
 * Elish OV8856 sensor register sequence. CAMSS, CSIPHY and GPIO resources
 * follow sm8250-xiaomi-elish-common.dtsi.
 */
static NTSTATUS WriteSensorTable(PUCHAR cci, const ELISH_SENSOR_REG8 *table, ULONG count)
{
    ULONG i, irq = 0;
    NTSTATUS st = STATUS_SUCCESS;
    for (i = 0; i < count; ++i) {
        st = STATUS_UNSUCCESSFUL;
        for (ULONG attempt = 0; attempt < 5; ++attempt) {
            st = CciWriteReg8(cci, SENSOR_MASTER, 0x10, table[i].Register, table[i].Value, &irq);
            if (NT_SUCCESS(st)) break;
            if (attempt + 1 < 5) MsSleep(1);
        }
        if (!NT_SUCCESS(st)) {
            LogLine("sensor: write failed index=%lu reg=%04X value=%02X st=%08X irq=%08X",
                    i, table[i].Register, table[i].Value, st, irq);
            return st;
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS ReadSensorByte(PUCHAR cci, USHORT reg, UCHAR *value)
{
    ULONG irq = 0;
    NTSTATUS st = STATUS_UNSUCCESSFUL;
    for (ULONG attempt = 0; attempt < 5; ++attempt) {
        st = CciReadReg16(cci, SENSOR_MASTER, SENSOR_ADDR, reg, value, &irq);
        if (NT_SUCCESS(st)) return st;
        if (attempt + 1 < 5) MsSleep(1);
    }
    LogLine("sensor: read failed reg=%04X st=%08X irq=%08X", reg, st, irq);
    return st;
}

#include "ov13b10_mode.h"
static NTSTATUS ProgramRear(PUCHAR cci)
{
    /* Four lanes, 560 MHz. Double VTS for 30 fps. Exposure is in whole lines. */
    static const ELISH_SENSOR_REG8 timing[]={
        {0x380e,0x0c},{0x380f,0x7c},{0x3500,0},{0x3501,0x04},{0x3502,0xce},
        {0x3508,0x01},{0x3509,0x00}
    };
    static const ELISH_SENSOR_REG8 check[]={
        {0x0100,0},{0x0305,0xaf},{0x3808,8},{0x3809,0x38},{0x380a,6},{0x380b,0x18},
        {0x380c,4},{0x380d,0x98},{0x3820,0x8b},{0x4837,0x0e}
    };
    NTSTATUS st=WriteSensorTable(cci,Ov13b10Init,1);
    if (!NT_SUCCESS(st)) return st;
    MsSleep(10);
    st=WriteSensorTable(cci,Ov13b10Init+1,RTL_NUMBER_OF(Ov13b10Init)-1);
    if (NT_SUCCESS(st)) st=WriteSensorTable(cci,Ov13b10Preview,RTL_NUMBER_OF(Ov13b10Preview));
    if (NT_SUCCESS(st)) st=WriteSensorTable(cci,timing,RTL_NUMBER_OF(timing));
    if (!NT_SUCCESS(st)) return st;
    for (ULONG i=0;i<RTL_NUMBER_OF(check)+RTL_NUMBER_OF(timing);++i) {
        UCHAR value=0;
        const ELISH_SENSOR_REG8 *reg=i<RTL_NUMBER_OF(check)?check+i:timing+(i-RTL_NUMBER_OF(check));
        st=ReadSensorByte(cci,reg->Register,&value);
        if (!NT_SUCCESS(st)) return st;
        if (value!=reg->Value) {
            LogLine("OV13B10: reg %04X expected %02X got %02X",reg->Register,reg->Value,value);
            return STATUS_DATA_ERROR;
        }
    }
    LogLine("OV13B10: 2104x1560 RAW10 4 lanes HTS=1176 VTS=3196 readback OK");
    return STATUS_SUCCESS;
}
#include "hi556_mode.h"
static NTSTATUS ProgramDepth(PUCHAR cci)
{
    const ELISH_SENSOR_REG8 check[]={
        {0x0a00,0},{0x0a12,(UCHAR)(CAM_W>>8)},{0x0a13,(UCHAR)CAM_W},
        {0x0a14,(UCHAR)(CAM_H>>8)},{0x0a15,(UCHAR)CAM_H},
        {0x0006,0x08},{0x0007,0x14},{0x0074,4},{0x0075,0xce},{0x0077,16},
        {0x005b,CameraDepthBinned ? 4 : 2}
    };
    const HI556_REG *tables[]={Hi556Common,CameraDepthBinned ? Hi556Binned : Hi556Full,Hi556Exposure};
    const ULONG sizes[]={RTL_NUMBER_OF(Hi556Common),CameraDepthBinned ? RTL_NUMBER_OF(Hi556Binned) :
        RTL_NUMBER_OF(Hi556Full),RTL_NUMBER_OF(Hi556Exposure)};
    for (ULONG t=0;t<RTL_NUMBER_OF(tables);++t) {
        for (ULONG i=0;i<sizes[t];++i) {
            const HI556_REG *pair=&tables[t][i];
            NTSTATUS st=Hi556Write(cci,pair->reg,pair->value);
            if (!NT_SUCCESS(st)) { LogLine("Hi556 write %04X failed %08X",pair->reg,st); return st; }
        }
    }
    for (ULONG i=0;i<RTL_NUMBER_OF(check);i++) {
        UCHAR v=0;
        NTSTATUS st=ReadSensorByte(cci,check[i].Register,&v);
        if (!NT_SUCCESS(st)) return st;
        if (v!=check[i].Value) {
            LogLine("Hi556 %04X expected %02X read %02X",check[i].Register,check[i].Value,v);
            return STATUS_DATA_ERROR;
        }
    }
    LogLine("Hi556 %ux%u RAW10 two lanes 437 MHz readback OK",CAM_W,CAM_H);
    return STATUS_SUCCESS;
}
static NTSTATUS ProgramSensor(PUCHAR cci)
{
    if (CameraDepth) return ProgramDepth(cci);
    if (CameraRear) return ProgramRear(cci);
    NTSTATUS st;
    UCHAR hi = 0, lo = 0;
    ULONG width, height;

    st = WriteSensorTable(cci, ElishOv8856Init, 1);
    if (!NT_SUCCESS(st)) return st;
    MsSleep(10);

    st = WriteSensorTable(cci, ElishOv8856Init + 1,
                                   RTL_NUMBER_OF(ElishOv8856Init) - 1);
    if (!NT_SUCCESS(st)) return st;
    st = WriteSensorTable(cci, ElishOv8856Mode1632x1224,
                                   RTL_NUMBER_OF(ElishOv8856Mode1632x1224));
    if (!NT_SUCCESS(st)) return st;
    st = WriteSensorTable(cci, ElishOv8856Preview30Fps,
                                   RTL_NUMBER_OF(ElishOv8856Preview30Fps));
    if (!NT_SUCCESS(st)) return st;

    st = ReadSensorByte(cci, 0x3808, &hi);
    if (!NT_SUCCESS(st)) return st;
    st = ReadSensorByte(cci, 0x3809, &lo);
    if (!NT_SUCCESS(st)) return st;
    width = ((ULONG)hi << 8) | lo;
    st = ReadSensorByte(cci, 0x380A, &hi);
    if (!NT_SUCCESS(st)) return st;
    st = ReadSensorByte(cci, 0x380B, &lo);
    if (!NT_SUCCESS(st)) return st;
    height = ((ULONG)hi << 8) | lo;
    LogLine("elish-ov8856: geometry=%lux%lu expected=1632x1224", width, height);
    if (width != 1632 || height != 1224) return STATUS_DATA_ERROR;


    for (ULONG i=0; i<RTL_NUMBER_OF(ElishOv8856Preview30Fps); ++i) {
        const ELISH_SENSOR_REG8 *r = &ElishOv8856Preview30Fps[i];
        st = ReadSensorByte(cci, r->Register, &lo);
        if (!NT_SUCCESS(st)) return st;
        if (lo != r->Value) {
            LogLine("preview: reg=%04X expected=%02X actual=%02X", r->Register, r->Value, lo);
            return STATUS_DATA_ERROR;
        }
    }
    LogLine("preview: init=%lu mode=%lu timing/exposure/gain readback=7/7",
            (ULONG)RTL_NUMBER_OF(ElishOv8856Init), (ULONG)RTL_NUMBER_OF(ElishOv8856Mode1632x1224));
    return STATUS_SUCCESS;
}

static NTSTATUS Stream(PUCHAR cci, UCHAR value)
{
    UCHAR actual = 0xff;
    NTSTATUS st = CameraDepth ? Hi556Write(cci,0x0a00,(USHORT)(value<<8)) :
        CciWriteReg8(cci,SENSOR_MASTER,0x10,0x0100,value,NULL);
    if (NT_SUCCESS(st)) {
        MsSleep(3);
        st = ReadSensorByte(cci,CameraDepth ? 0x0a00 : 0x0100,&actual);
        if (NT_SUCCESS(st) && actual != value) st=STATUS_DATA_ERROR;
    }
    LogLine("preview: stream=%u read=%02X st=%08X",value,actual,st);
    return st;
}

/* Only while the PEP holds MMCX, TITAN_TOP and the camera bus clocks. */
static const ULONG roots[] = {0xA068,0x6080,0xC000,0xC01C,0xC0F8,0x7058};
static const ULONG rates[] = {0x301,0x203,0x301,0x301,0x301,0x20e};
static const ULONG gates[] = {0x6098,0x609c,0xc040,0xc044,0xc018,0xc03c,0xc034};
/* IFE1 uses XO for receiver-only tests and PLL4 even for capture. */
static const ULONG ife1Roots[] = {0xA068,0x6080,0xB010,0xB040,0xC0F8,0x7058,0x703C};
static const ULONG ife1Rates[] = {0x301,0x203,0x001,0x301,0x301,0x20e,0x217};
static const ULONG ife1Gates[] = {0x6098,0x609c,0xb068,0xb030,0xb064,0xb028,0xb060,0xb058};
static const ULONG depthRoots[] = {0xA068,0x6000,0xB010,0xB040,0xC0F8,0x7058,0x703C};
static const ULONG depthGates[] = {0x6018,0x601c,0xb068,0xb030,0xb064,0xb028,0xb060,0xb058};
C_ASSERT(RTL_NUMBER_OF(depthRoots)==RTL_NUMBER_OF(ife1Roots));
C_ASSERT(RTL_NUMBER_OF(depthGates)==RTL_NUMBER_OF(ife1Gates));
static const ULONG rearRoots[] = {0xA068,0x6020,0xB010,0xB040,0xC0F8,0x7058,0x703C};
static const ULONG rearGates[] = {0x6038,0x603c,0xb068,0xb030,0xb064,0xb028,0xb060,0xb058};
C_ASSERT(RTL_NUMBER_OF(rearRoots)==RTL_NUMBER_OF(ife1Roots));
C_ASSERT(RTL_NUMBER_OF(rearGates)==RTL_NUMBER_OF(ife1Gates));
static const ULONG pllRegs[] = {4,8,0x40,0x18,0x1c,0x20,0xc,0x10,0x14};
typedef struct {
    ULONG mode,saved[RTL_NUMBER_OF(pllRegs)];
    BOOLEAN owned;
} CAM_PLL;
typedef struct {
    PUCHAR cc,gcc,phy,vfe;
    CAM_PLL pll0,pll4;
    ULONG cfg[RTL_NUMBER_OF(ife1Roots)],axi;
    ULONG nr,ng;
    BOOLEAN ownAxi,ownIfe1,full,write,preview,live;
} CAM_RX;
static NTSTATUS RxPllStart(PUCHAR p,CAM_PLL *s,ULONG n,ULONG l,ULONG alpha,ULONG div)
{
    s->mode=R32(p,PLL_MODE_OFF);
    if ((s->mode&PLL_OUTCTRL) || R32(p,PLL_OPMODE_OFF)) {
        if ((s->mode&(PLL_OUTCTRL|PLL_LOCK_DET))!=(PLL_OUTCTRL|PLL_LOCK_DET) ||
            !EnableLucidPll(p,n,l,alpha,div)) return STATUS_DEVICE_BUSY;
    } else {
        for (ULONG i=0;i<RTL_NUMBER_OF(pllRegs);++i) s->saved[i]=R32(p,pllRegs[i]);
        s->owned=TRUE;
        if (!EnableLucidPll(p,n,l,alpha,div)) return STATUS_IO_TIMEOUT;
    }
    return STATUS_SUCCESS;
}
static VOID RxPllRestore(PUCHAR p,const CAM_PLL *s)
{
    if (!s->owned) return;
    W32(p,PLL_MODE_OFF,R32(p,PLL_MODE_OFF)&~PLL_OUTCTRL);
    W32(p,PLL_OPMODE_OFF,PLL_STANDBY);
    W32(p,PLL_MODE_OFF,s->mode&~PLL_RESET_N);
    for (ULONG i=0;i<RTL_NUMBER_OF(pllRegs);++i) W32(p,pllRegs[i],s->saved[i]);
    W32(p,PLL_MODE_OFF,s->mode);
}
static BOOLEAN SetRoot(PUCHAR cc, ULONG off, ULONG cfg)
{
    ULONG cmd=R32(cc,off);
    if (cmd & 1) return FALSE;
    W32(cc,off,cmd|2);
    BOOLEAN ok=PollZeroMask(cc,off,0x80000000u,1000,NULL);
    if (ok) {
        W32(cc,off+4,cfg); W32(cc,off,cmd|3);
        ok=PollZeroMask(cc,off,1,1000,NULL) && R32(cc,off+4)==cfg;
    }
    W32(cc,off,cmd & ~1u);
    if (!ok) LogLine("rx: rcg=%04X cmd=%08X cfg=%08X failed",off,R32(cc,off),R32(cc,off+4));
    return ok;
}
static NTSTATUS Ife1PowerUp(CAM_RX *r)
{
    ULONG ctl=R32(r->cc,IFE1_GDSCR), cfg=R32(r->cc,IFE1_GDSC_CFG);
    LogLine("ife1: gdsc pre ctl=%08X cfg=%08X",ctl,cfg);
    if ((ctl&3u)!=1u || (cfg&(GDSC_UP|GDSC_DOWN))!=GDSC_DOWN) return STATUS_DEVICE_BUSY;
    r->ownIfe1=TRUE;
    W32(r->cc,IFE1_GDSCR,ctl&~1u);
    BOOLEAN up=PollSetMask(r->cc,IFE1_GDSC_CFG,GDSC_UP,2000,&cfg);
    LogLine("ife1: gdsc up=%u cfg=%08X",up,cfg);
    return up ? STATUS_SUCCESS : STATUS_IO_TIMEOUT;
}
static NTSTATUS RxClocks(CAM_RX *r)
{
    const ULONG *rs=CameraDepth?depthRoots:CameraRear?rearRoots:r->full?ife1Roots:roots, *rt=r->full?ife1Rates:rates, *gs=CameraDepth?depthGates:CameraRear?rearGates:r->full?ife1Gates:gates;
    ULONG nrs=r->full?RTL_NUMBER_OF(ife1Roots):RTL_NUMBER_OF(roots);
    ULONG ngs=r->full?RTL_NUMBER_OF(ife1Gates):RTL_NUMBER_OF(gates);
    NTSTATUS st=CameraCheckPhyRails();
    if (!NT_SUCCESS(st)) return st;
    PUCHAR cc=r->cc=MapPhys(CAMCC_PA,CAMCC_SZ);
    r->gcc=MapPhys(GCC_CAM_PA,GCC_CAM_SZ);
    if (!cc || !r->gcc) return STATUS_INSUFFICIENT_RESOURCES;
    if (!(R32(cc,0xc148)&0x10000) || (R32(cc,CameraDepth?0x5034:CameraRear?0x5018:0x506c)&0x80000001)!=1) return STATUS_DEVICE_NOT_READY;
    for (ULONG i=0;i<ngs;++i) if (R32(cc,gs[i])&1) {
        LogLine("rx: gate %04X already enabled",gs[i]);
        return STATUS_DEVICE_BUSY;
    }
    if (r->full) {
        st=Ife1PowerUp(r);
        if (!NT_SUCCESS(st)) return st;
    }
    st=RxPllStart(cc,&r->pll0,0,0x3e,0x8000,0x3100);
    if (!NT_SUCCESS(st)) return st;
    if (r->full && r->write) {
        st=RxPllStart(cc+CAMCC_PLL4_OFF,&r->pll4,4,0x24,0x7555,0x100);
        if (!NT_SUCCESS(st)) return st;
    }
    for (ULONG i=0;i<nrs;++i) {
        ULONG cfg=R32(cc,rs[i]+4);
        if (i>=4 && (cfg&0x10371f)!=1 && !(r->full && i==6 && (cfg&0x10371f)==0)) {
            LogLine("rx: shared root %04X cfg=%08X busy",rs[i],cfg);
            return STATUS_DEVICE_BUSY;
        }
        r->cfg[i]=cfg; r->nr=i+1;
        ULONG target=(r->full && r->write && i==2)?RCG_CFG(6,1):rt[i];
        if (!SetRoot(cc,rs[i],(cfg & ~0x10371fu)|target)) return STATUS_IO_TIMEOUT;
    }
    r->axi=R32(r->gcc,0x2cu);
    r->ownAxi=!(r->axi&1);
    if (!EnableBranch(r->gcc,"camera_hf_axi",0x2cu,2000)) return STATUS_IO_TIMEOUT;
    for (ULONG i=0;i<ngs;++i) {
        r->ng=i+1;
        if (!EnableBranch(cc,CameraDepth?"phy0/ife1":CameraRear?"phy1/ife1":r->full?"phy4/ife1":"phy4/ife_lite",gs[i],2000) || !(R32(cc,gs[i])&1)) return STATUS_IO_TIMEOUT;
    }
    LogLine("rx: PHY%u timer=300MHz CPHY_RX=400MHz %s CSID=400MHz",
            CameraDepth?0u:CameraRear?1u:4u,r->full?(r->write?"IFE1=350MHz":"IFE1=19.2MHz"):"IFE_LITE=400MHz");
    return STATUS_SUCCESS;
}
static NTSTATUS RxClose(CAM_RX *r)
{
    PUCHAR cc=r->cc;
    BOOLEAN ok=TRUE;
    UnmapPhys(r->phy,CSIPHY_SZ); UnmapPhys(r->vfe,r->full?VFE1_SZ:VFE_LITE0_SZ);
    while(r->ng) {
        ULONG off=(CameraDepth?depthGates:CameraRear?rearGates:r->full?ife1Gates:gates)[--r->ng]; W32(cc,off,R32(cc,off)&~1u);
        if (R32(cc,off)&1) ok=FALSE;
    }
    if (r->ownAxi) W32(r->gcc,0x2cu,r->axi);
    while(r->nr) { ULONG i=--r->nr; if (!SetRoot(cc,(CameraDepth?depthRoots:CameraRear?rearRoots:r->full?ife1Roots:roots)[i],r->cfg[i])) ok=FALSE; }
    if (r->ownIfe1 && ok) {
        ULONG cfg=0;
        W32(cc,IFE1_GDSCR,R32(cc,IFE1_GDSCR)|1u);
        ok=PollSetMask(cc,IFE1_GDSC_CFG,GDSC_DOWN,2000,&cfg);
        LogLine("ife1: gdsc down=%u cfg=%08X",ok,cfg);
    }
    if (cc && ok) {
        RxPllRestore(cc+CAMCC_PLL4_OFF,&r->pll4);
        RxPllRestore(cc,&r->pll0);
    }
    UnmapPhys(cc,CAMCC_SZ);UnmapPhys(r->gcc,GCC_CAM_SZ);
    LogLine("rx: clocks restored=%u",ok);
    return ok ? STATUS_SUCCESS : STATUS_IO_DEVICE_ERROR;
}
static BOOLEAN VfeReset(PUCHAR v)
{
    ULONG irq=0;
    W32(v,VFE_IRQ_CLEAR(0),VFE_IRQ_RESET_ACK);W32(v,VFE_IRQ_CMD,1);
    W32(v,VFE_IRQ_MASK(0),VFE_IRQ_RESET_ACK);W32(v,VFE_GLOBAL_RESET_CMD,2);
    BOOLEAN ok=PollSetMask(v,VFE_IRQ_STATUS(0),VFE_IRQ_RESET_ACK,10000,&irq);
    W32(v,VFE_IRQ_MASK(0),0);W32(v,VFE_IRQ_CLEAR(0),irq);W32(v,VFE_IRQ_CMD,1);
    LogLine("vfe_lite0: reset irq=%08X wm0=%08X",irq,R32(v,VFE_BUS_WM_CFG(0)));
    return ok && !(R32(v,VFE_BUS_WM_CFG(0))&1);
}
/* Full VFE v480 reset. */
static BOOLEAN Ife1Reset(PUCHAR v)
{
    ULONG irq=0;
    W32(v,0x48,1); W32(v,0x38,1);
    W32(v,0x3c,1); W32(v,0x1c,1);
    BOOLEAN ok=PollSetMask(v,0x54,1,10000,&irq);
    W32(v,0x3c,0); W32(v,0x48,irq); W32(v,0x38,1);
    ULONG wm=R32(v,IFE1_WM_CFG(23));
    LogLine("vfe1: reset irq=%08X wm23=%08X",irq,wm);
    return ok && !(wm&1u);
}
/* One address in the FIFO, one accepted frame per 32 sensor frames. */
static VOID ArmRaw(PUCHAR v,ULONG iova,BOOLEAN full)
{
    PUCHAR b=v+(full?0x9000:0);
    ULONG wm=full?23u:0u, done=full?(1u<<17):VFE_BUS_COMP0_DONE, rup=full?(1u<<3):VFE_BUS_RDI0_RUP;
    W32(v,full?0x3c:VFE_IRQ_MASK(0),0);
    W32(b,VFE_BUS_IRQ_CLEAR(0),MAXULONG);
    W32(b,VFE_BUS_IRQ_CLEAR(1),MAXULONG);
    W32(b,VFE_BUS_IRQ_CLR_GLOBAL,1);
    W32(b,VFE_BUS_IRQ_MASK(0),done|rup);
    W32(b,VFE_BUS_WM_CGC_OVERRIDE,0x03ffffff);
    W32(b,VFE_BUS_WM_TEST_BUS,0);
    W32(b,VFE_BUS_WM_FRAME_INCR(wm),CAM_FRAME_BYTES);
    W32(b,VFE_BUS_WM_IMAGE_CFG_0(wm),0xffff);
    W32(b,VFE_BUS_WM_IMAGE_CFG_2(wm),CAM_BPL);
    W32(b,VFE_BUS_WM_PACKER_CFG(wm),0);
    W32(b,VFE_BUS_WM_BURST_LIM(wm),0xf);
    W32(b,VFE_BUS_WM_FDROP_PER(wm),31);
    W32(b,VFE_BUS_WM_FDROP_PAT(wm),1);
    W32(b,VFE_BUS_WM_IRQ_SUB_PER(wm),0);
    W32(b,VFE_BUS_WM_IRQ_SUB_PAT(wm),1);
    W32(b,VFE_BUS_WM_IMAGE_ADDR(wm),iova);
    KeMemoryBarrier();
    W32(b,VFE_BUS_WM_CFG(wm),0x10001);
    W32(v,full?0x34:VFE_REG_UPDATE_CMD,full?2u:1u);
}
/* SM8250 CSID480 full RDI0 (cam_ife_csid480.h). Bit zero acknowledges
 * the frame-boundary halt. The sensor can now run without a live DMA master. */
#define IFE1_RDI0_STATUS 0x350u
#define IFE1_RDI0_CTRL   0x308u
static BOOLEAN HaltAtBoundary(PUCHAR c)
{
    W32(c,IFE1_RDI0_CTRL,0);
    for (ULONG retry=0;retry<6;++retry) {
        if (R32(c,IFE1_RDI0_STATUS)&1u) return TRUE;
        MsSleep(8);
    }
    return (R32(c,IFE1_RDI0_STATUS)&1u)!=0;
}
static VOID StopReceiver(CAM_RX *r)
{
    PUCHAR c=r->vfe+(r->full?CSID1_OFF:CSID2_OFF);
    CsidStop(c,r->full);
    W32(c,CSID_TOP_IRQ_MASK,0);W32(c,0x108,0);
    W32(c,CSID_CSI2_RX_CFG0,0);W32(c,CSID_CSI2_RX_CFG1,0);
    CsiphyClearStatus(r->phy);CsiphyDisable(r->phy);
}
static NTSTATUS Receive(CAM_RX *r,PUCHAR cci,CAM_FRAME_MAP *m,ELISHCAM_FRAME_HDR *output,BOOLEAN *keepPower)
{
    BOOLEAN full=r->full;
    ULONG rdiShift=full?0x100u:0u, irqShift=full?0x10u:0u;
    PUCHAR phy=r->phy ? r->phy : (r->phy=MapPhys(CameraDepth ? 0x0AC6A000ull : CameraRear ? 0x0AC6C000ull : CSIPHY4_PA,CSIPHY_SZ));
    PUCHAR v=r->vfe ? r->vfe : (r->vfe=MapPhys(full?VFE1_PA:VFE_LITE0_PA,full?VFE1_SZ:VFE_LITE0_SZ));
    if (!phy || !v) return STATUS_INSUFFICIENT_RESOURCES;
    PUCHAR c=v+(full?CSID1_OFF:CSID2_OFF);
    PUCHAR b=v+(full?0x9000:0);
    ULONG wm=full?23u:0u, comp=full?(1u<<17):VFE_BUS_COMP0_DONE;
    LogLine("rx: %s VFE=%08X CSID=%08X",full?"IFE1/CSID1":"IFE_LITE0/CSID2",R32(v,0),R32(c,0));
    if (!R32(v,0)||!R32(c,0)||R32(v,0)==MAXULONG || R32(c,0)==MAXULONG) return STATUS_DEVICE_NOT_READY;
    for (ULONG i=0;i<(full?IFE1_WM_COUNT:4u);i++) {
        if (R32(v,full?IFE1_WM_CFG(i):VFE_BUS_WM_CFG(i))&1u) return STATUS_DEVICE_BUSY;
    }
    for (ULONG i=r->live?1u:0u;i<(full?3u:4u);i++) {
        if (R32(c,CSID_RDI0_CFG0+rdiShift+0x100*i)&0x80000000u) return STATUS_DEVICE_BUSY;
    }
    NTSTATUS st=STATUS_IO_TIMEOUT;
    if (r->live) {
        if (!full || !m || !(R32(c,IFE1_RDI0_STATUS)&1u) || R32(c,0x300)!=0x802bf007u ||
            R32(phy,CSIPHY_CTRL(5))!=PHY_LANES) return STATUS_DEVICE_NOT_READY;
        // WM23 reset completed before the previous buffer left the driver.
        W32(c,CSID_RX_IRQ_CLEAR,MAXULONG);
        W32(c,CSID_RDI0_IRQ_CLEAR+irqShift,MAXULONG);
        W32(c,CSID_IRQ_CMD,1);
        if (R32(c,CSID_RDI0_IRQ_STATUS+irqShift)&0x1200) return STATUS_DEVICE_BUSY;
    } else {
        if (!(full?Ife1Reset(v):VfeReset(v))) return STATUS_IO_TIMEOUT;
        CsiphyResetAndEnable(phy,22);
        CsiphyClearStatus(phy);
        if (R32(phy,CSIPHY_CTRL(5))!=PHY_LANES || !CsidResetAndStart(c,full)) goto done;
    }
    ULONG start=R32(c,0x160),rx=0,rdi=0,bus=0;
    LONGLONG qpc=0;
    BOOLEAN armed=FALSE;
    if (m) {
        if (!FrameHealthy(m)) { st=STATUS_DEVICE_NOT_READY; goto done; }
        ArmRaw(v,FrameIova(m),full); armed=TRUE;
        LogLine("dma: %s WM%u armed iova=%08X bytes=%lu stride=%lu",full?"IFE1":"IFE_LITE0",wm,FrameIova(m),CAM_FRAME_BYTES,CAM_BPL);
    }
    if (r->live) {
        W32(c,IFE1_RDI0_CTRL,1);
        st=STATUS_SUCCESS;
    } else st=Stream(cci,1);
    if (NT_SUCCESS(st)) {
        for(ULONG i=0;i<18;++i) {
            MsSleep(8);
            rx|=R32(c,CSID_RX_IRQ_STATUS);rdi|=R32(c,CSID_RDI0_IRQ_STATUS+irqShift);
            if (m) {
                bus|=R32(b,VFE_BUS_IRQ_STATUS(0));
                if (!FrameHealthy(m)) {st=STATUS_IO_DEVICE_ERROR;break;}
                if ((bus&comp) && !qpc) qpc=KeQueryPerformanceCounter(NULL).QuadPart;
            }
            if ((rdi&0x1200)==0x1200 && R32(c,0x160)!=start && (!m || qpc)) break;
        }
        ULONG packets=R32(c,0x160),hdr=R32(c,0x130);
        LogLine("rx: pkts=%08X->%08X hdr=%08X/%08X ecc=%08X crc=%08X rx=%08X rdi=%08X",start,packets,hdr,R32(c,0x134),R32(c,0x164),R32(c,0x168),rx,rdi);
        LogLine("rx: measure=%08X/%08X/%08X bytes=%08X/%08X",R32(c,0x278+rdiShift),R32(c,0x27c+rdiShift),R32(c,0x280+rdiShift),R32(c,0x2e0+rdiShift),R32(c,0x2e4+rdiShift));
        CsiphyLogStatus(phy,"stream");
        if (NT_SUCCESS(st) && m && !qpc) st=STATUS_IO_TIMEOUT;
        if (NT_SUCCESS(st) && (packets==start || (rdi&0x1200)!=0x1200 || (rx&0x05fff800) ||
            (rdi&0x6004) || R32(c,0x164) || R32(c,0x168) || hdr!=(0x002b0000u | (CAM_W*5u/4u)) ||
            (R32(c,0x2e0+rdiShift)!=CAM_W*5u/4u*CAM_H && R32(c,0x2e4+rdiShift)!=CAM_W*5u/4u*CAM_H))) st=STATUS_DATA_ERROR;
    }
    if (r->preview && armed && NT_SUCCESS(st)) {
        r->live=HaltAtBoundary(c);
        if (!r->live) LogLine("preview: no RDI halt acknowledgement, using full stop");
    } else r->live=FALSE;
    if (!r->live && !NT_SUCCESS(Stream(cci,0))) st=STATUS_IO_DEVICE_ERROR;
    if (armed) {
        /* Stop accepting new frames while the device still owns the mapped pages. */
        W32(b,VFE_BUS_WM_CFG(wm),0);
        W32(v,full?0x34:VFE_REG_UPDATE_CMD,full?2u:1u);
    }
    if (!r->live) MsSleep(40);
    if (armed) {
        /* VFE480 reports size and CCIF violations in STATUS0[31:30].
         * STATUS1 can include the active client's individual bit. */
        bus|=R32(b,VFE_BUS_IRQ_STATUS(0));
        ULONG clients=R32(b,VFE_BUS_IRQ_STATUS(1));
        ULONG ccif=R32(b,VFE_BUS_BASE+0x64),overflow=R32(b,VFE_BUS_BASE+0x68);
        ULONG sizeViolation=R32(b,VFE_BUS_BASE+0x70);
        LogLine("dma: bus=%08X clients=%08X wm=%08X ccif=%08X overflow=%08X size=%08X",
                bus,clients,R32(b,VFE_BUS_WM_CFG(wm)),ccif,overflow,sizeViolation);
        if ((bus&0xc0000000u) || (clients&~(1u<<wm)) || ccif || overflow || sizeViolation)
            st=STATUS_IO_DEVICE_ERROR;
        W32(b,VFE_BUS_IRQ_MASK(0),0);
        if (!(full?Ife1Reset(v):VfeReset(v))) { *keepPower=TRUE; st=STATUS_IO_DEVICE_ERROR; }
        else if (!FrameGuardIntact(m) || !FrameHealthy(m)) { st=STATUS_IO_DEVICE_ERROR; }
        else if (NT_SUCCESS(st)) {
            RtlCopyMemory(output+1,FrameBytes(m),CAM_FRAME_BYTES);
            if (!FrameHasPixels(output+1)) st=STATUS_DATA_ERROR;
            else {
                static ULONG sequence;
                RtlZeroMemory(output,sizeof(*output));
                output->version=ELISHCAM_IF_VERSION;output->seq=++sequence;
                output->width=CAM_W;output->height=CAM_H;output->bpl=CAM_BPL;
                output->bytes=CAM_FRAME_BYTES;output->qpc_time=qpc;
                LogLine("dma: frame %lu copied, guard intact",sequence);
            }
        }
    }
done:
    if (!r->live) StopReceiver(r);
    return st;
}
NTSTATUS CameraProbe(PUCHAR cci,ULONG code,PVOID output,BOOLEAN *keepPower)
{
    NTSTATUS st=ProgramSensor(cci);
    if (!NT_SUCCESS(st)) return st;
    if (code==IOCTL_ELISHCAM_START) {
        st=Stream(cci,1); MsSleep(40);
        NTSTATUS stop=Stream(cci,0);
        return NT_SUCCESS(st) ? stop : st;
    }
    CAM_RX r={0};
    r.full=code==IOCTL_ELISHCAM_CLOCKS_IFE1 || code==IOCTL_ELISHCAM_RX_IFE1 || code==IOCTL_ELISHCAM_GET_FRAME_IFE1;
    r.write=code==IOCTL_ELISHCAM_CLOCKS_IFE1_CAPTURE || code==IOCTL_ELISHCAM_GET_FRAME || code==IOCTL_ELISHCAM_GET_FRAME_IFE1;
    if (code==IOCTL_ELISHCAM_CLOCKS_IFE1_CAPTURE) r.full=TRUE;
    /* Four-lane RAW10 overflows RDI at XO. Full clocks alone do not arm WM23. */
    if ((CameraRear || CameraDepth) && code==IOCTL_ELISHCAM_RX_IFE1) r.write=TRUE;
    CAM_FRAME_MAP *m=NULL;
    if (code==IOCTL_ELISHCAM_GET_FRAME || code==IOCTL_ELISHCAM_GET_FRAME_IFE1) {
        st=FrameOpen(&m,TRUE,r.full);
        if (!NT_SUCCESS(st)) return st;
    }
    st=RxClocks(&r);
    if (NT_SUCCESS(st) && m && (CameraRear || CameraDepth)) st=Receive(&r,cci,NULL,NULL,keepPower);
    if (NT_SUCCESS(st) && (m || code==IOCTL_ELISHCAM_RX || code==IOCTL_ELISHCAM_RX_IFE1)) st=Receive(&r,cci,m,output,keepPower);
    NTSTATUS end=STATUS_SUCCESS;
    if (*keepPower) {
        /* The master may still own an outstanding transaction. Keep hardware gated on. */
        UnmapPhys(r.phy,CSIPHY_SZ); UnmapPhys(r.vfe,r.full?VFE1_SZ:VFE_LITE0_SZ);
        UnmapPhys(r.cc,CAMCC_SZ); UnmapPhys(r.gcc,GCC_CAM_SZ);
    } else end=RxClose(&r);
    if (m) {
        NTSTATUS mapEnd=FrameClose(m,!*keepPower);
        if (NT_SUCCESS(end)) end=mapEnd;
    }
    return NT_SUCCESS(st) ? end : st;
}

/* Protected by the device preview lock. A halted RDI0 and a reset WM23
 * separate requests. No hardware ever writes to the caller's buffer. */
static struct {
    CAM_RX rx;
    CAM_FRAME_MAP *map;
    PUCHAR cci;
    BOOLEAN powered;
    ULONG frames,lines,gain,adjustments;
    BOOLEAN lens;
    ULONG dac;
    BOOLEAN manual;
    ULONG reference, changes, cooldown, stable, cycles, wideCooldown;
    BOOLEAN falling, forceSearch;
    ULONGLONG traceStart;
    ULONG samples;
    struct { ULONG ms, dac, score, phase; } trace[192];
    ULONG scan[8], count, index, best, peak, origin;
} preview;

/* Elish PM8008 L4, CCI0 0x0c. CN3927V commands as in the elish Linux
 * driver. DAC steps are limited to the Android working range. */
static NTSTATUS LensMove(ULONG dac)
{
    if (dac>ELISH_FOCUS_MAX || !preview.lens) return STATUS_INVALID_PARAMETER;
    NTSTATUS st=CameraLensCommand(preview.cci,(USHORT)((dac<<4)|0x0d));
    if (NT_SUCCESS(st)) preview.dac=dac;
    else LogLine("focus: DAC=%lu failed %08X",dac,st);
    return st;
}
static NTSTATUS LensStart(VOID)
{
    static const USHORT init[]={0xeca3,0xa104,0xf200,0xdc51,0xdf5b};
    NTSTATUS st=CameraLensPower();
    if (!NT_SUCCESS(st)) return st;
    for (ULONG i=0;i<RTL_NUMBER_OF(init);++i) {
        st=CameraLensCommand(preview.cci,init[i]);
        if (!NT_SUCCESS(st)) return st;
    }
    preview.lens=TRUE;
    return LensMove(128);
}
static VOID LensPark(VOID)
{
    while (preview.lens && preview.dac) {
        if (!NT_SUCCESS(LensMove(preview.dac>128?preview.dac-128:0))) break;
        MsSleep(2);
    }
}

NTSTATUS CameraEndPreview(BOOLEAN keepPower)
{
    if (!preview.powered) return STATUS_SUCCESS;
    CAM_RX *r=&preview.rx;
    NTSTATUS st=STATUS_SUCCESS;
    if (r->live) {
        st=Stream(preview.cci,0);
        MsSleep(40);
        StopReceiver(r);
    }
    if (keepPower) {
        UnmapPhys(r->phy,CSIPHY_SZ); UnmapPhys(r->vfe,VFE1_SZ);
        UnmapPhys(r->cc,CAMCC_SZ); UnmapPhys(r->gcc,GCC_CAM_SZ);
        st=STATUS_DEVICE_BUSY;
    } else if (r->full) {
        NTSTATUS end=RxClose(r);
        if (NT_SUCCESS(st)) st=end;
    }
    if (preview.map) {
        NTSTATUS end=FrameClose(preview.map,!keepPower);
        if (NT_SUCCESS(st)) st=end;
    }
    if (!keepPower) {
        if (preview.lens) LogLine("focus: park from DAC=%lu",preview.dac);
        LensPark();
        NTSTATUS sensor=CameraPowerOff();
        NTSTATUS platform=CameraPlatformPower(FALSE);
        if (NT_SUCCESS(st)) st=NT_SUCCESS(sensor)?platform:sensor;
    }
    UnmapPhys(preview.cci,CCI1_SZ);
    /* Keep a bounded trace in RAM. No per-frame registry writes or image data. */
    for (ULONG i=preview.samples>RTL_NUMBER_OF(preview.trace) ? preview.samples-RTL_NUMBER_OF(preview.trace) : 0;
         i<preview.samples;++i) {
        ULONG j=i%RTL_NUMBER_OF(preview.trace);
        LogLine("af: %lu %lu %lu %lu",preview.trace[j].ms,preview.trace[j].dac,
            preview.trace[j].score,preview.trace[j].phase);
    }
    LogLine("ae: adjustments=%lu lines=%lu gain=%lu",preview.adjustments,preview.lines,preview.gain);
    LogLine("preview: closed frames=%lu status=%08X quarantine=%u",preview.frames,st,keepPower);
    RtlZeroMemory(&preview,sizeof(preview));
    return st;
}

/* Elish OV8856 exposure control samples MIPI RAW10 directly.
 * Only the continuous preview changes the stock settings. No arbitrary CCI
 * register interface is exposed. A complete frame and a halted RDI precede
 * every update, with two more delivered frames allowed for sensor latency. */
static NTSTATUS UpdateExposure(const ELISHCAM_FRAME_HDR *frame)
{
    const UCHAR *pixels=(const UCHAR *)(frame+1);
    ULONG bins[256]={0},count=0,sum=0,p999=1023,total=0;
    if ((preview.frames-1)%3 || !preview.rx.live) return STATUS_SUCCESS;
    for (ULONG y=0;y+1<CAM_H;y+=16) {
        for (ULONG x=0;x+1<CAM_W;x+=16) {
            const UCHAR *p=pixels+y*CAM_BPL+x*5/4;
            for (ULONG row=0;row<2;++row,p+=CAM_BPL) {
                bins[p[0]]++; bins[p[1]]++;
                sum+=((ULONG)p[0]+p[1])*4+(p[4]&3)+((p[4]>>2)&3);
                count+=2;
            }
        }
    }
    for (ULONG i=0;i<256;++i) {
        total+=bins[i];
        if (total*1000>=count*999) { p999=4*i+3; break; }
    }
    ULONG mean=sum/count;
    BOOLEAN fast=preview.frames<=24 || mean<96 || mean>136;
    if ((!fast && (preview.frames-1)%6) || (mean>=104 && mean<=120 && p999<=960))
        return STATUS_SUCCESS;
    ULONG ratio=mean<=60 ? 2048 : (52*1024+(mean-60)/2)/(mean-60);
    if (p999>940) ratio=min(ratio,940*1024/p999);
    ratio=fast ? min(2048u,max(512u,ratio)) : min(1152u,max(768u,ratio));
    ULONG product=(ULONG)(((ULONG64)preview.lines*preview.gain*ratio+512)>>10);
    ULONG lines=min(CameraDepth?2066u:CameraRear?3188u:1800u,max((CameraDepth || CameraRear)?4u:300u,(product+128)/256));
    ULONG gain=min(1984u,max(128u,(product+lines/2)/lines));
    if (CameraDepth) gain=(gain+4u)&~7u;
    if (lines+4>preview.lines && lines<preview.lines+4 &&
        gain+2>preview.gain && gain<preview.gain+2) return STATUS_SUCCESS;
    ELISH_SENSOR_REG8 settings[]={
        {0x3500,0},{0x3501,(UCHAR)(lines>>4)},{0x3502,(UCHAR)(lines<<4)},
        {0x3508,(UCHAR)(gain>>8)},{0x3509,(UCHAR)gain}
    };
    if (CameraRear) {
        settings[1].Value=(UCHAR)(lines>>8);
        settings[2].Value=(UCHAR)lines;
    }
    NTSTATUS st;
    if (CameraDepth) {
        st=Hi556Write(preview.cci,0x0074,(USHORT)lines);
        if (NT_SUCCESS(st)) st=Hi556Write(preview.cci,0x0076,(USHORT)(gain/8-16));
    } else st=WriteSensorTable(preview.cci,settings,RTL_NUMBER_OF(settings));
    if (NT_SUCCESS(st)) {
        preview.lines=lines;
        preview.gain=gain;
        ++preview.adjustments;
    }
    LogLine("ae: mean=%lu p999=%lu lines=%lu gain=%lu st=%08X",mean,p999,lines,gain,st);
    return st;
}
/* Sum GRBG green samples in a 4x4 tile before measuring edge contrast.
 * Isolated hot pixels and shot noise must not win the lens scan. */
static __forceinline LONG GreenTile(const UCHAR *p)
{
    const LONG stride=ELISHCAM_REAR_STRIDE;
    return p[0]+p[2]+p[stride+1]+p[stride+3]+p[2*stride]+p[2*stride+2]+
           p[3*stride+1]+p[3*stride+3];
}
static ULONG FocusScore(const ELISHCAM_FRAME_HDR *frame)
{
    const UCHAR *pixels=(const UCHAR *)(frame+1);
    const LONG stride=ELISHCAM_REAR_STRIDE;
    ULONG64 energy=0,light=0;
    for (ULONG y=260;y<1300;y+=4) {
        const UCHAR *p=pixels+y*stride+352*5/4;
        LONG prev=GreenTile(p-5),center=GreenTile(p);
        for (ULONG x=352;x<1752;x+=4,p+=5) {
            LONG next=GreenTile(p+5);
            LONG dx=2*center-prev-next;
            LONG dy=2*center-GreenTile(p-4*stride)-GreenTile(p+4*stride);
            LONG edge=max(0L,max(abs(dx),abs(dy))-48L);
            energy+=edge*edge;
            light+=max(0L,center-128);
            prev=center;
            center=next;
        }
    }
    return (ULONG)((energy*1000)/(light+1000000));
}
static NTSTATUS NextRearFrame(ELISHCAM_FRAME_HDR *frame,BOOLEAN *keepPower)
{
    if (!FramePrepare(preview.map)) return STATUS_DEVICE_CONFIGURATION_ERROR;
    return Receive(&preview.rx,preview.cci,preview.map,frame,keepPower);
}
static NTSTATUS RearStartup(ELISHCAM_FRAME_HDR *frame,BOOLEAN *keepPower)
{
    /* Meter before focusing. Freeze exposure over the short contrast scan.
     * Return the final settled frame to the consumer, never a scan sample. */
    NTSTATUS st;
    for (ULONG i=0;i<4;i++) {
        ULONG before=preview.adjustments;
        preview.frames=1;
        st=UpdateExposure(frame);
        if (!NT_SUCCESS(st)) return st;
        if (before==preview.adjustments) break;
        st=NextRearFrame(frame,keepPower);
        if (!NT_SUCCESS(st)) return st;
    }
    preview.frames=0;
    if (!preview.lens || preview.manual) return STATUS_SUCCESS;
    ULONG best=256,peak=0;
    for (ULONG dac=128;dac<=768;dac+=128) {
        if (dac!=preview.dac && !NT_SUCCESS(LensMove(dac))) break;
        MsSleep(12);
        st=NextRearFrame(frame,keepPower);
        if (!NT_SUCCESS(st)) return st;
        ULONG score=FocusScore(frame);
        LogLine("focus: DAC=%lu score=%lu",dac,score);
        if (score>peak) {peak=score;best=dac;}
    }
    if (peak) {
        ULONG coarse=best;
        for (ULONG pass=0;pass<2;++pass) {
            ULONG dac=pass?coarse-48:coarse+48;
            if (!NT_SUCCESS(LensMove(dac))) break;
            MsSleep(18);
            st=NextRearFrame(frame,keepPower);
            if (!NT_SUCCESS(st)) return st;
            ULONG score=FocusScore(frame);
            LogLine("focus: refine DAC=%lu score=%lu",dac,score);
            if (score>peak) {peak=score;best=dac;}
        }
    }
    st=LensMove(best);
    if (!NT_SUCCESS(st)) return st;
    preview.cooldown=12;
    preview.reference=peak;
    LogLine("focus: selected DAC=%lu peak=%lu status=%08X",best,peak,st);
    MsSleep(20);
    return NextRearFrame(frame,keepPower);
}
/* A scan spans successive normal frames. No extra DMA or long sleeps on
 * the streaming path. Manual commands cancel a pending scan immediately. */
static NTSTATUS FocusBeforeFrame(ULONG focus)
{
    ULONG next=preview.dac;
    if (!preview.lens) return focus==ELISH_FOCUS_AUTO ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY;
    if (focus!=ELISH_FOCUS_AUTO) {
        if (!preview.manual || next!=focus) LogLine("focus: manual DAC=%lu",focus);
        preview.manual=TRUE;
        preview.count=0;
        next=focus;
    } else if (preview.manual) {
        preview.manual=FALSE;
        preview.reference=preview.stable=preview.cooldown=0;
        preview.forceSearch=TRUE;
        preview.changes=0;
        LogLine("focus: continuous resumed");
    } else if (preview.count) next=preview.scan[preview.index];
    if (next==preview.dac) return STATUS_SUCCESS;
    NTSTATUS st=LensMove(next);
    if (NT_SUCCESS(st)) MsSleep(16);
    return st;
}

static NTSTATUS TrackFocus(ELISHCAM_FRAME_HDR *frame)
{
    ULONG score=FocusScore(frame);
    frame->reserved[0]=preview.dac;
    frame->reserved[1]=score;
    frame->reserved[2]=preview.cycles;
    frame->reserved[3]=preview.manual ? 1u : preview.count ? 2u : score<40 ? 3u : 0u;
    if (preview.frames==1) preview.traceStart=KeQueryInterruptTime();
    if ((preview.frames-1)%4==0) {
        ULONG i=preview.samples++%RTL_NUMBER_OF(preview.trace);
        preview.trace[i].ms=(ULONG)((KeQueryInterruptTime()-preview.traceStart)/10000);
        preview.trace[i].dac=preview.dac;
        preview.trace[i].score=score;
        preview.trace[i].phase=frame->reserved[3];
    }
    if (preview.manual) return STATUS_SUCCESS;
    if (preview.wideCooldown) --preview.wideCooldown;
    if (preview.count) {
        if (score>preview.peak) { preview.peak=score; preview.best=preview.dac; }
        if (++preview.index<preview.count) return STATUS_SUCCESS;
        if (preview.count==6) {
            ULONG center=preview.best;
            preview.scan[6]=center>48 ? center-48 : 0;
            preview.scan[7]=min(center+48,ELISH_FOCUS_MAX);
            preview.count=8;
            return STATUS_SUCCESS;
        }
        if (preview.count==8) preview.wideCooldown=72;
        preview.count=0;
        preview.cooldown=9;
        preview.changes=preview.stable=0;
        preview.reference=preview.peak;
        ++preview.cycles;
        LogLine("focus: track=%lu start=%lu best=%lu peak=%lu",preview.cycles,preview.origin,preview.best,preview.peak);
        if (preview.best!=preview.dac) {
            NTSTATUS st=LensMove(preview.best);
            if (!NT_SUCCESS(st)) return st;
            MsSleep(16);
        }
        return STATUS_SUCCESS;
    }
    /* An isolated contrast peak during motion should not become the target
     * for the rest of the session. Re-meter at the winning position. */
    if (preview.cooldown) {
        if (preview.cooldown<=6) preview.reference=(preview.reference*3+score+2)/4;
        --preview.cooldown;
        return STATUS_SUCCESS;
    }
    BOOLEAN drop=preview.reference>40 && score<preview.reference/2;
    BOOLEAN rise=score>preview.reference*2+80;
    if (drop || rise) {
        if (drop!=preview.falling) preview.changes=0;
        preview.falling=drop;
        ++preview.changes;
    } else {
        preview.changes=0;
        preview.reference=(preview.reference*7+score+4)/8;
    }
    /* Light changes and motion often increase contrast. Search near the
     * working point first. Reserve full sweeps for persistent loss of texture
     * or a return from manual focus. Avoid repeated sweeps on a blank wall. */
    BOOLEAN lost=score<40 && preview.changes>=8 && !preview.wideCooldown;
    BOOLEAN changed=score>=40 && preview.changes>=4;
    if (!preview.forceSearch && !lost && !changed && (++preview.stable<60 || score<40)) return STATUS_SUCCESS;
    preview.origin=preview.best=preview.dac;
    preview.peak=score+score/8+2;
    preview.index=0;
    if (preview.forceSearch || lost) {
        preview.forceSearch=FALSE;
        for (ULONG i=0;i<6;++i) preview.scan[i]=128*(i+1);
        preview.count=6;
    } else {
        ULONG step=changed ? 48u : 32u;
        preview.scan[0]=preview.dac>step ? preview.dac-step : 0;
        preview.scan[1]=min(preview.dac+step,ELISH_FOCUS_MAX);
        preview.count=2;
    }
    return STATUS_SUCCESS;
}
NTSTATUS CameraPreview(ELISHCAM_FRAME_HDR *output,BOOLEAN *keepPower,ULONG focus)
{
    NTSTATUS st=STATUS_SUCCESS;
    if (!preview.powered) {
        st=CameraPlatformPower(TRUE);
        if (!NT_SUCCESS(st)) return st;
        preview.powered=TRUE;
        preview.lines=1230; preview.gain=256;
        st=CameraCheckDovdd();
        if (NT_SUCCESS(st)) {
            preview.cci=MapPhys(SENSOR_CCI_PA,CCI1_SZ);
            if (!preview.cci) st=STATUS_INSUFFICIENT_RESOURCES;
        }
        if (NT_SUCCESS(st)) st=CameraPowerOn(preview.cci);
        if (NT_SUCCESS(st)) st=ProgramSensor(preview.cci);
        if (NT_SUCCESS(st) && CameraRear) {
            NTSTATUS lens=LensStart();
            if (!NT_SUCCESS(lens)) {
                LogLine("focus: unavailable %08X, fixed focus",lens);
                preview.lens=FALSE;
            }
        }
        if (NT_SUCCESS(st)) st=FrameOpen(&preview.map,TRUE,TRUE);
        if (NT_SUCCESS(st)) {
            preview.rx.preview=preview.rx.write=preview.rx.full=TRUE;
            st=RxClocks(&preview.rx);
            if (NT_SUCCESS(st) && (CameraRear || CameraDepth)) st=Receive(&preview.rx,preview.cci,NULL,NULL,keepPower);
        }
    } else if (!FramePrepare(preview.map)) st=STATUS_DEVICE_CONFIGURATION_ERROR;
    if (NT_SUCCESS(st) && CameraRear) st=FocusBeforeFrame(focus);
    if (NT_SUCCESS(st)) st=Receive(&preview.rx,preview.cci,preview.map,output,keepPower);
    if (NT_SUCCESS(st) && (CameraRear || CameraDepth) && !preview.frames) st=RearStartup(output,keepPower);
    if (NT_SUCCESS(st)) {
        ++preview.frames;
        if (CameraRear && preview.lens) st=TrackFocus(output);
        if (NT_SUCCESS(st) && !preview.count) {
            ULONG before=preview.adjustments;
            st=UpdateExposure(output);
            if (before!=preview.adjustments && CameraRear && !preview.manual && preview.changes<3 && preview.frames<=24)
                preview.cooldown=max(preview.cooldown,2u);
        }
    }
    if (!NT_SUCCESS(st)) LogLine("preview: failed st=%08X after %lu frames",st,preview.frames);
    return st;
}
