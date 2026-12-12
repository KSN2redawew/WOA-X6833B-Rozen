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
  PLATFORM_NAME                  = x6833b
  PLATFORM_GUID                  = 7D1BE1D5-9300-41EC-B964-68EDBE042606
  PLATFORM_VERSION               = 0.1
  DSC_SPECIFICATION              = 0x00010005
  OUTPUT_DIRECTORY               = Build/x6833bPkg
  SUPPORTED_ARCHITECTURES        = AARCH64
  BUILD_TARGETS                  = RELEASE|DEBUG
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = x6833bPkg/x6833b.fdf
  USE_CUSTOM_DISPLAY_DRIVER      = 0

!include MT6789Pkg/MT6789Pkg.dsc.inc

[PcdsFixedAtBuild]
  #
  # DDR Memory
  #
  gArmTokenSpaceGuid.PcdSystemMemoryBase|0x40000000

  #
  # UEFI Stack
  #
  gArmPlatformTokenSpaceGuid.PcdCPUCoresStackBase|0x40200000
  gArmPlatformTokenSpaceGuid.PcdCPUCorePrimaryStackSize|0x40000

  #
  # SMBIOS
  #
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemManufacturer|"Infinix"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemModel|"Infinix Note 30"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailModel|"x6833b"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailSku|"Infinix_Note_30_x6833b"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemBoardModel|"Infinix Note 30"

  #
  # Simple Frame Buffer
  #
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferWidth|1088
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferHeight|2460
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferColorDepth|32
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferDelay|0

  # Custom GUI Boot Menu (MtkBootMenu)
  gEfiMdeModulePkgTokenSpaceGuid.PcdBootManagerMenuFile|{ 0x42, 0x4B, 0x54, 0x4D, 0x4F, 0x4F, 0x4D, 0x54, 0x45, 0x4E, 0x55, 0x00, 0x00, 0x00, 0x00, 0x01 }

[LibraryClasses]
  #
  # Memory Libraries
  #
  MemoryMapLib|x6833bPkg/Library/MemoryMapLib/MemoryMapLib.inf

  #
  # Storage Libraries
  UefiScsiLib|MdePkg/Library/UefiScsiLib/UefiScsiLib.inf

  # Input Libraries
  #
  KeypadDeviceLib|x6833bPkg/Library/KeypadDeviceLib/KeypadDeviceLib.inf

  #
  # Shell Libraries
  #
  ShellLib|ShellPkg/Library/UefiShellLib/UefiShellLib.inf
  ShellCommandLib|ShellPkg/Library/UefiShellCommandLib/UefiShellCommandLib.inf
  ShellCEntryLib|ShellPkg/Library/UefiShellCEntryLib/UefiShellCEntryLib.inf
  HandleParsingLib|ShellPkg/Library/UefiHandleParsingLib/UefiHandleParsingLib.inf
  BcfgCommandLib|ShellPkg/Library/UefiShellBcfgCommandLib/UefiShellBcfgCommandLib.inf

[Components]
  #
  # ACPI Tables
  #
  x6833b/AcpiTables.inf

  #
  # UFS Storage
  MediaTekPkg/Drivers/MtkUfsHcDxe/MtkUfsHcDxe.inf {
    <LibraryClasses>
      DmaLib|EmbeddedPkg/Library/NonCoherentDmaLib/NonCoherentDmaLib.inf
      IoMmuLib|MdeModulePkg/Library/IoMmuLibNull/IoMmuLibNull.inf
  }
  MdeModulePkg/Bus/Ufs/UfsPassThruDxe/UfsPassThruDxe.inf
  MdeModulePkg/Bus/Scsi/ScsiBusDxe/ScsiBusDxe.inf
  MdeModulePkg/Bus/Scsi/ScsiDiskDxe/ScsiDiskDxe.inf

  # Input
  #
  SiliciumPkg/Drivers/KeypadDxe/KeypadDxe.inf
  SiliciumPkg/Drivers/KeypadDeviceDxe/KeypadDeviceDxe.inf

  #
  # USB Mass Storage
  MediaTekPkg/Applications/MtkUsbMsd/MtkUsbMsd.inf
  MediaTekPkg/Applications/MtkBootMenu/MtkBootMenu.inf

  # UEFI Shell
  #
  ShellPkg/Application/Shell/Shell.inf {
    <PcdsFixedAtBuild>
      gEfiShellPkgTokenSpaceGuid.PcdShellLibAutoInitialize|FALSE
    <LibraryClasses>
      NULL|ShellPkg/Library/UefiShellLevel2CommandsLib/UefiShellLevel2CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellLevel1CommandsLib/UefiShellLevel1CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellLevel3CommandsLib/UefiShellLevel3CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellDriver1CommandsLib/UefiShellDriver1CommandsLib.inf
  }
