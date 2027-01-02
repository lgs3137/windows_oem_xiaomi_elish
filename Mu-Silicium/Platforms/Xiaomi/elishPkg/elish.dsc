##
#  Copyright (c) 2011 - 2022, ARM Limited. All rights reserved.
#  Copyright (c) 2014, Linaro Limited. All rights reserved.
#  Copyright (c) 2015 - 2020, Intel Corporation. All rights reserved.
#  Copyright (c) 2018, Bingxing Wang. All rights reserved.
#  Copyright (c) Microsoft Corporation.
#
#  SPDX-License-Identifier: BSD-2-Clause-Patent
##

################################################################################
#
# Defines Section - statements that will be processed to create a Makefile.
#
################################################################################
[Defines]
  PLATFORM_NAME                  = elish
  PLATFORM_GUID                  = 28f1a3bf-193a-47e3-a7b9-5a435eaab2ee
  PLATFORM_VERSION               = 0.1
  DSC_SPECIFICATION              = 0x00010005
  OUTPUT_DIRECTORY               = Build/elishPkg
  SUPPORTED_ARCHITECTURES        = AARCH64
  BUILD_TARGETS                  = RELEASE|DEBUG
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = elishPkg/elish.fdf
  USE_CUSTOM_DISPLAY_DRIVER      = 0

  #
  # 0 = SM8250
  # 1 = SM8250-AB
  # 2 = SM8250-AC
  #
  SOC_TYPE                       = 2

!include KonaPkg/KonaPkg.dsc.inc

[PcdsFixedAtBuild]
  #
  # DDR Memory
  #
  gArmTokenSpaceGuid.PcdSystemMemoryBase|0x80000000

  #
  # UEFI Stack
  #
  gArmPlatformTokenSpaceGuid.PcdCPUCoresStackBase|0x9FF90000
  gArmPlatformTokenSpaceGuid.PcdCPUCorePrimaryStackSize|0x40000

  #
  # SMBIOS
  #
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemManufacturer|"Xiaomi"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemModel|"Pad 5 Pro"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailModel|"elish"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailSku|"M2105K81AC"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemBoardModel|"K81A"

  #
  # Simple Frame Buffer
  #
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferWidth|1600
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferHeight|2560
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferColorDepth|32

  # Board-local on-demand application for the existing Mass Storage Mode menu entry.
  gSiliciumPkgTokenSpaceGuid.PcdMassStorageFile|{ 0x9A, 0x1D, 0x4C, 0x6E, 0x2F, 0x3B, 0x8A, 0x4E, 0x9C, 0x71, 0x5A, 0x0D, 0x2B, 0x7F, 0x1C, 0x33 }

  #
  # Platform PEI
  #
  gQcomPkgTokenSpaceGuid.PcdPlatformType|"LA"

[LibraryClasses]
  DeviceBootManagerLib|elishPkg/Library/ElishBootManagerLib/ElishBootManagerLib.inf
  #
  # Memory Libraries
  #
  MemoryMapLib|elishPkg/Library/MemoryMapLib/MemoryMapLib.inf

  #
  # QCOM Libraries
  #
  ConfigurationMapLib|elishPkg/Library/ConfigurationMapLib/ConfigurationMapLib.inf

[Components]
  elishPkg/Drivers/ElishBootGuardDxe/ElishBootGuardDxe.inf
  #
  # ACPI Tables
  #
  elishPkg/Acpi/AcpiTables.inf

  #
  # PCIe0 (QCA6390 Wi-Fi)
  #
  elishPkg/Drivers/PcieInitDxe/PcieInitDxe.inf
  elishPkg/Drivers/AutoMassStorageDxe/AutoMassStorageDxe.inf


