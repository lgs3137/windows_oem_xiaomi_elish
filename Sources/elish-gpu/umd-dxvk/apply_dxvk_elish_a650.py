#!/usr/bin/env python3
"""A650 DXVK capability adjustments for Topaz/WDDM presentation."""
import pathlib,sys
root=pathlib.Path(sys.argv[1])
p=root/"src/dxvk/dxvk_device_info.cpp"
t=p.read_text(encoding="utf-8")
patches=[("ENABLE_FEATURE(vk12, storageBuffer8BitAccess, true),","ENABLE_FEATURE(vk12, storageBuffer8BitAccess, false), /* A650 has no storageBuffer8BitAccess */"),("ENABLE_EXT(khrSwapchain, true),","ENABLE_EXT(khrSwapchain, false), /* WDDM DXGI owns Present; KMD Topaz escape has no Vulkan WSI swapchain */")]
for old,new in patches:
    if new in t: continue
    if old not in t: raise SystemExit(f"missing A650 DXVK feature anchor: {old}")
    t=t.replace(old,new,1)
p.write_text(t,encoding="utf-8")
print("A650 DXVK capability overrides applied")
