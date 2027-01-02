param(
    [Parameter(Mandatory)][string]$Work,
    [Parameter(Mandatory)][string]$Package,
    [Parameter(Mandatory)][string]$Signer,
    [Parameter(Mandatory)][string]$SignTool
)
$ErrorActionPreference='Stop'
# Invoked only inside the parent build's private soc/out directory.
function Run([string]$Tool,[string[]]$Arguments) {
    & $Tool @Arguments
    if($LASTEXITCODE){throw "$Tool failed ($LASTEXITCODE)"}
}
Run clang @('--target=aarch64-none-elf','-c',"$PSScriptRoot/tree-optional-tpm.S",'-o',"$Work/compat.o")
Run ld.lld @('--image-base=0','-Ttext=0x18ba4','--entry=ElishOptionalTpmResult',
    '--defsym=original_success=0x18bd8','--defsym=original_init_exit=0x18eec',
    '--defsym=original_lookup_return=0x19994','--defsym=original_lookup_status=0x19a18',
    '--defsym=original_tpm_name=0x280f8',"$Work/compat.o",'-o',"$Work/compat.elf")
Run llvm-objcopy @('-O','binary','--only-section=.text',"$Work/compat.elf","$Work/compat.bin")
Run clang @('--target=aarch64-none-elf','-c',"$PSScriptRoot/tree-gp-device-init.S",'-o',"$Work/gp.o")
Run ld.lld @('--image-base=0','-Ttext=0xa678','--entry=ElishGpDeviceInit',
    '--defsym=original_gp_init=0xa948','--defsym=original_gp_ready=0xa708','--defsym=original_gp_exit=0xa920',
    '--defsym=image_globals=0x2b000','--defsym=image_imports=0x29000','--defsym=image_literals=0x27000',
    "$Work/gp.o",'-o',"$Work/gp.elf")
Run llvm-objcopy @('-O','binary','--only-section=.text',"$Work/gp.elf","$Work/gp.bin")
Run clang @('--target=aarch64-none-elf','-c',"$PSScriptRoot/tree-legacy-vendor-path.S",'-o',"$Work/path.o")
Run ld.lld @('--image-base=0','-Ttext=0x5b9c','--entry=ElishLegacyVendorPath',
    '--defsym=original_path_validation=0x5bc4','--defsym=original_path_copy=0x5c8c',
    '--defsym=original_path_slashes=0x5dcc','--defsym=original_path_exit=0x5e60',
    "$Work/path.o",'-o',"$Work/path.elf")
Run llvm-objcopy @('-O','binary','--only-section=.text',"$Work/path.elf","$Work/path.bin")
Run clang @('--target=aarch64-none-elf','-c',"$PSScriptRoot/tree-legacy-file-descriptor.S",'-o',"$Work/fd.o")
Run ld.lld @('--image-base=0','-Ttext=0x59cc','--entry=ElishLegacyFileDescriptor',
    '--defsym=original_fs_callback_error=0x5ab0','--defsym=original_fs_dispatch=0x59d0',
    '--defsym=original_fs_open_validate=0x7d20','--defsym=original_fs_open_complete=0x7f50',
    "$Work/fd.o",'-o',"$Work/fd.elf")
Run llvm-objcopy @('-O','binary','--only-section=.text',"$Work/fd.elf","$Work/fd.bin")
Run python @('-B',"$PSScriptRoot/make-tree-optional-tpm.py",'--original',"$PSScriptRoot/../vendor/QcTrEE8250.sys",
    '--code',"$Work/compat.bin",'--gp-code',"$Work/gp.bin",'--dual-fs',
    '--legacy-path-code',"$Work/path.bin",'--legacy-fd-code',"$Work/fd.bin",
    '--output',"$Package/QcTrEE8250.sys",'--report',"$Package/host-compatibility.json")
# Same full image as 2057.49: original template restored at boot, user verified
# existing enrollment unlocks after reboot and at the subsequent lock screen.
if((Get-FileHash "$Package/QcTrEE8250.sys").Hash -ne 'B419A40835DF236228C1F6F942C95D72E6665E026F24A4379F9B6B7F3F3DDEF9') {
    throw 'Host compatibility image differs from the validated candidate'
}
Run $SignTool @('sign','/fd','SHA256','/sha1',$Signer,"$Package/QcTrEE8250.sys")
Run $SignTool @('verify','/pa',"$Package/QcTrEE8250.sys")
