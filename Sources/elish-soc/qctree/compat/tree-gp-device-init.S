/* Exact vendor callback body, preserving the actual WDFDEVICE obtained by its
 * existing driver-context lookup. Callback argument x23 is NOT a device.
 * The original frame has eight unused bytes at sp+0x48. */
.text
.balign 4
.global ElishGpDeviceInit
.extern original_gp_init
.extern original_gp_ready
.extern original_gp_exit
.extern image_globals
.extern image_imports
.extern image_literals
ElishGpDeviceInit:
    ldr x1, [x19, #0x118]
    str x1, [sp, #0x48]
    ldr x0, [x25, #0x968]
    blr x20
    mov x19, x0
    adrp x20, image_globals
    adrp x24, image_imports
    adrp x25, image_literals
    ldrb w8, [x19, #0x5c]
    cbnz w8, original_gp_ready
    ldr x0, [sp, #0x48]
    bl original_gp_init
    tbnz w0, #31, original_gp_exit
    mov w8, #1
    strb w8, [x19, #0x5c]
    b original_gp_ready
    .fill 20, 4, 0xd503201f
