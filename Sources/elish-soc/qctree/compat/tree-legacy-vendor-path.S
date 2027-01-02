// Match the native GP listener's /data/vendor/ mapping for legacy opens.
// The original caller, frame, input-length checks and native copy/append
// routines remain intact. No secure file contents or validation are changed.
.text
.balign 4
.global ElishLegacyVendorPath
ElishLegacyVendorPath:                 // RVA 0x5b9c: former entry WPP block
    b original_path_validation
.Lvendor_prefix:
    .asciz "/data/vendor/"
    .balign 4
    .org 0x5bc4 - 0x5b9c, 0

    .org 0x5c88 - 0x5b9c, 0
    b .Lnormalize                     // only after original length checks

    .org 0x5d98 - 0x5b9c, 0
    tbnz w19, #31, original_path_exit // propagate native append failure
    b original_path_slashes           // success skips former failure WPP
.Lnormalize:
    mov x8, x22
    adr x9, .Lvendor_prefix
.Lcompare:
    ldrb w10, [x9], #1
    cbz w10, .Lmatched
    ldrh w11, [x8], #2
    cmp w11, w10
    b.eq .Lcompare
    b .Lcopy_root
.Lmatched:
    mov x22, x8
.Lcopy_root:
    add x2, x20, #0xc8                // displaced native instruction
    b original_path_copy
    .org 0x5dcc - 0x5b9c, 0
