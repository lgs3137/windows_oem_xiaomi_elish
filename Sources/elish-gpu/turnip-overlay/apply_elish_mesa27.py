#!/usr/bin/env python3
"""Elish A650 Mesa 27 FD_WDDM setup: A650 Topaz backend plus Windows build fixes."""
from pathlib import Path
import re, subprocess, sys

HERE=Path(__file__).resolve().parent
UPSTREAM=HERE / "apply_turnip_27.py"

def guard_asm(path: Path):
    text=path.read_text(encoding="utf-8")
    begin="#ifndef __ASSEMBLER__ /* FD_WDDM compatibility declarations are C/C++ only. */\n"
    end="#endif /* !__ASSEMBLER__ */\n"
    if text.startswith(begin) and text.endswith(end): return
    if "#ifndef __ASSEMBLER__" in text:
        raise SystemExit(f"partial/unknown assembler guard in {path}")
    path.write_text(begin+text.rstrip()+"\n"+end,encoding="utf-8")

def patch_xml(path: Path):
    text=path.read_text(encoding="utf-8")
    if 'gsub(/\\\\/, "/", relpath)' in text: return
    lines=text.splitlines();
    for i,line in enumerate(lines):
        if line.strip()=="relpath = FILENAME":
            lines.insert(i+1,line[:len(line)-len(line.lstrip())]+'gsub(/\\\\/, "/", relpath)')
            path.write_text("\n".join(lines)+"\n",encoding="utf-8"); return
    raise SystemExit(f"XML path normalization anchor missing: {path}")

def patch_timeout(path: Path):
    text=path.read_text(encoding="utf-8")
    defs=list(re.finditer(r"(?m)^[ \t]*#[ \t]*define[ \t]+(WAIT_TIMEOUT|TU_QUERY_WAIT_TIMEOUT)[ \t]+5(?:[ \t].*)?$",text))
    if len(defs)!=1: raise SystemExit(f"expected one Mesa 5s WAIT_TIMEOUT macro: {path}")
    updated=re.sub(r"\bWAIT_TIMEOUT\b","TU_QUERY_WAIT_TIMEOUT",text)
    if updated!=text:
        path.write_text(updated,encoding="utf-8")


def ensure_wgl_zink_fd_wddm(root: Path):
    """Zink WGL overlay: link the WDDM shim and use Elish D3D11 UMD names.

    The Mesa 27 Zink WGL target is built without Turnip's libfreedreno_drm, so
    compile fd_wddm.c directly into the WGL DLL and keep the Elish UMD names in
    the WSI shell path (the donor used elish_a650_d3d11umd*.dll)."""
    def write_if_changed(path: Path, text: str):
        old = path.read_text(encoding='utf-8')
        if old != text:
            path.write_text(text, encoding='utf-8', newline='\n')

    wsi = root / 'src/vulkan/wsi/wsi_common_win32.cpp'
    if wsi.is_file():
        t = wsi.read_text(encoding='utf-8')
        t = t.replace('elish_a650_d3d11umd', 'elish_d3d11umd')
        write_if_changed(wsi, t)
    for rel in ('src/gallium/targets/wgl/freedreno_dxgi_framebuffer.cpp',
                'src/gallium/targets/wgl/elish_a650_ogl_dispatch.c'):
        f = root / rel
        if f.is_file():
            t = f.read_text(encoding='utf-8').replace('elish_a650_d3d11umd', 'elish_d3d11umd')
            write_if_changed(f, t)
    wgl_meson = root / 'src/gallium/targets/wgl/meson.build'
    if wgl_meson.is_file():
        t = wgl_meson.read_text(encoding='utf-8')
        if 'wddm/fd_wddm.c' not in t:
            anchor = "wgl_sources = ['wgl.c']\n"
            if anchor in t:
                t = t.replace(anchor, anchor + "wgl_sources += files('../../../freedreno/drm/wddm/fd_wddm.c')\n", 1)
        if "freedreno/drm/wddm/include" not in t:
            anchor = "inc_wgl, inc_gallium_winsys, inc_gallium_winsys_sw, inc_gallium_drivers,\n"
            if anchor in t:
                t = t.replace(anchor, anchor + "    include_directories('../../../freedreno/drm/wddm/include', '../../../freedreno/drm/wddm'),\n", 1)
        write_if_changed(wgl_meson, t)


def main():
    if len(sys.argv)!=2: raise SystemExit("Usage: apply_elish_mesa27.py <mesa-root>")
    root=Path(sys.argv[1]).resolve()
    subprocess.run([sys.executable,str(UPSTREAM),str(root),"--zink-name","elish_a650_ogl"],check=True)
    guard_asm(root/"src/freedreno/drm/wddm/fd_wddm_compat.h")
    patch_xml(root/"src/freedreno/tests/check_xml_includes.awk")
    patch_timeout(root/"src/freedreno/vulkan/tu_query_pool.cc")
    ensure_wgl_zink_fd_wddm(root)
    print("[OK] Elish Mesa 27 Topaz FD_WDDM adaptation complete")
if __name__=="__main__": main()
