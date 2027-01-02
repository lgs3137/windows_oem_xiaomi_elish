/* Host availability compatibility for the exact elish QcTrEE image.
 * TPM remains absent (application ID zero). No TPM service or authentication
 * result is fabricated. Only a missing, fixed TPM dependency is optional.
 * Both fragments stay inside their original function/unwind ranges. */
.text
.balign 4
.global ElishOptionalTpmResult
.extern original_success
.extern original_init_exit
.extern original_lookup_return
.extern original_lookup_status
.extern original_tpm_name
ElishOptionalTpmResult:
    tbz w21, #31, original_success
    mov w8, #0x225
    movk w8, #0xc000, lsl #16
    cmp w21, w8
    b.ne original_init_exit
    ldr w8, [x22, #0x10c]
    cbnz w8, original_init_exit
    b original_success
    .fill 5, 4, 0xd503201f

.org 0x19928 - 0x18ba4
.global ElishLookupSuccess
ElishLookupSuccess:
    b original_lookup_return
.global ElishClassifyMissingTpm
ElishClassifyMissingTpm:
    ldr w19, original_lookup_status
    ldr x8, [x21, #8]
    adrp x9, original_tpm_name
    add x9, x9, :lo12:original_tpm_name
    cmp x8, x9
    b.ne original_lookup_return
    ldr x8, [sp, #0x20]
    mov w9, #-1
    cmp x8, x9
    b.ne original_lookup_return
    b ElishMissingTpmTail
.org 0x19958 - 0x18ba4
.global ElishLookupFailure
ElishLookupFailure:
    b ElishClassifyMissingTpm
.global ElishMissingTpmTail
ElishMissingTpmTail:
    ldr x8, [sp, #0x28]
    ldr x9, [sp, #0x30]
    orr x8, x8, x9
    cbnz x8, original_lookup_return
    mov w19, #0x225
    movk w19, #0xc000, lsl #16
    b original_lookup_return
    .fill 7, 4, 0xd503201f
