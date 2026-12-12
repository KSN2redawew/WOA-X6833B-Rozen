##
#  Copyright (c) 2011 - 2022, ARM Limited. All rights reserved.
#  Copyright (c) 2014, Linaro Limited. All rights reserved.
#  Copyright (c) 2015 - 2020, Intel Corporation. All rights reserved.
#  Copyright (c) 2018, Bingxing Wang. All rights reserved.
#  Copyright (c) Microsoft Corporation.
#
#  SPDX-License-Identifier: BSD-2-Clause-Patent
##

[Defines]
  #
  # Timer
  #
  USE_PHYSICAL_TIMER                         = 0

!include MediaTekPkg/MediaTekPkg.dsc.inc

[BuildOptions]
  *_*_AARCH64_CC_FLAGS = -march=armv8.2-a+crypto+rcpc

[PcdsFixedAtBuild]
  #
  # Timer Frequency Overwrite (MTK 13 MHz Arch Timer)
  #
  gSiliciumPkgTokenSpaceGuid.PcdTimerFreqOverwrite|13000000

  #
  # ACPI
  #
  gEfiMdeModulePkgTokenSpaceGuid.PcdAcpiDefaultOemTableId|0x202039383736544D
  gEfiMdeModulePkgTokenSpaceGuid.PcdAcpiDefaultOemRevision|0x6789

  #
  # CPU
  #
  gArmPlatformTokenSpaceGuid.PcdCoreCount|8
  gArmPlatformTokenSpaceGuid.PcdClusterCount|2

  #
  # GIC
  #
  gArmTokenSpaceGuid.PcdGicDistributorBase|0x0C000000
  gArmTokenSpaceGuid.PcdGicRedistributorsBase|0x0C040000

  #
  # SMBIOS
  #
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosProcessorModel|"MediaTek (TM) Helio G99 @ 2.20 GHz"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosProcessorPartNumber|"MT6789"

  #
  # UFS
  #
  gMediaTekPkgTokenSpaceGuid.PcdUfsHcBase|0x11270000

[LibraryClasses]
  #
  # Errata Patches (Windows storufs.sys MT6789 live-link handoff)
  #
  ErrataPatchesLib|MediaTekPkg/Library/ErrataPatchesLib/ErrataPatchesLib.inf

  #
  # Runtime ACPI MADT GICR Auto-Discovery & GIC-600 Power-On
  #
  AcpiTableUpdateLib|MT6789Pkg/Library/AcpiTableUpdateLib/AcpiTableUpdateLib.inf

  #
  # SEC Libraries
  #
  PlatformSecLib|MT6789Pkg/Library/PlatformSecLib/PlatformSecLib.inf

  #
  # Custom Libraries
  #
  GpioImplLib|MT6789Pkg/Library/GpioImplLib/GpioImplLib.inf
  ClockImplLib|MT6789Pkg/Library/ClockImplLib/ClockImplLib.inf
  PmicWrapperImplLib|MT6789Pkg/Library/PmicWrapperImplLib/PmicWrapperImplLib.inf
  MsdcImplLib|MT6789Pkg/Library/MsdcImplLib/MsdcImplLib.inf
