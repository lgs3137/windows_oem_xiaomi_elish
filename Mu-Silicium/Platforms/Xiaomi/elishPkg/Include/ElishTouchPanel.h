// Shared UEFI / Windows wire contract. All fields are 32-bit little endian.
#ifndef ELISH_TOUCH_PANEL_H
#define ELISH_TOUCH_PANEL_H
#define ELISH_TOUCH_PANEL_GUID {0x3ec7cf9e,0x23a0,0x45b4,{0xa2,0xab,0xcb,0x9f,0x35,0xaa,0x68,0x11}}
#define ELISH_PANEL_AUTO 0u
#define ELISH_PANEL_CSOT 1u
#define ELISH_PANEL_BOE  2u
typedef struct {
  unsigned int Version, Size, Vendor, Gpio, PullUp, PullDown;
} ELISH_TOUCH_PANEL;

static __inline unsigned int ElishPanelFromSamples(unsigned int up, unsigned int down)
{
  // Native elish DisplayDxe: GPIO38 low = BOE; high/floating = CSOT.
  // Reject inverted/impossible input, including uninitialized read results.
  if (up > 1 || down > 1 || (up == 0 && down == 1)) return ELISH_PANEL_AUTO;
  return up == 0 ? ELISH_PANEL_BOE : ELISH_PANEL_CSOT;
}
static __inline unsigned int ElishPanelFromHandoff(const ELISH_TOUCH_PANEL *p, unsigned int bytes)
{
  unsigned int vendor;
  if (bytes != sizeof(*p) || p->Version != 1 || p->Size != sizeof(*p) || p->Gpio != 38)
    return ELISH_PANEL_AUTO;
  vendor = ElishPanelFromSamples(p->PullUp, p->PullDown);
  return vendor != ELISH_PANEL_AUTO && vendor == p->Vendor ? vendor : ELISH_PANEL_AUTO;
}
static __inline unsigned int ElishPanelFirmwareVendor(const ELISH_TOUCH_PANEL *p, unsigned int bytes)
{
  unsigned int vendor = ElishPanelFromHandoff(p, bytes);
  // Project policy: missing/invalid identity defaults to the CSOT firmware.
  return vendor == ELISH_PANEL_BOE ? ELISH_PANEL_BOE : ELISH_PANEL_CSOT;
}
#endif
