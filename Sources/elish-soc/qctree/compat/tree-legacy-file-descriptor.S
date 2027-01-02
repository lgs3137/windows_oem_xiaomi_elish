// Keep OBJ_KERNEL_HANDLE in Windows; present nonnegative POSIX descriptors
// on the 32-bit legacy wire. The original image already serializes the low
// DWORD and sign-extends it on receipt. Only that representation changes.
.text
.balign 4
.global ElishLegacyFileDescriptor
ElishLegacyFileDescriptor:             // RVA 0x59cc
    b .Ldecode
    .org 0x59d4 - 0x59cc, 0
    b.hi original_fs_callback_error    // no fallthrough into reused WPP
    .org 0x5a78 - 0x59cc, 0
.Ldecode:
    cmp x22, #8
    b.lo .Ldispatch
    sub w10, w9, #0x207
    cmp w10, #3                       // read, write, close, seek
    b.ls .Ldescriptor
    cmp w9, #0x20e                    // fstat
    b.ne .Ldispatch
.Ldescriptor:
    ldr w10, [x19, #4]
    cbz w10, .Ldispatch               // preserve native invalid-zero check
    orr w10, w10, #0x80000000
    str w10, [x19, #4]
.Ldispatch:
    sub w8, w9, #0x202                // displaced original instruction
    b original_fs_dispatch
    .org 0x5ab0 - 0x59cc, 0

    .org 0x7cf8 - 0x59cc, 0
    b original_fs_open_validate       // skip former entry WPP block
.Lencode:
    and w8, w8, #0x7fffffff
    str w8, [x20, #4]
    b original_fs_open_complete
    .org 0x7d20 - 0x59cc, 0

    .org 0x7ed8 - 0x59cc, 0
    b .Lencode                        // only native successful open
