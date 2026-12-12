/** @file
  MT6789 runtime ACPI MADT GICR auto-discovery and GIC-600 Redistributor
  power-on library. Ensures all 8 GIC-600 Redistributors are powered on
  (GICR_PWRR.RDPD = 0) and patches each MADT GICC entry with its exact
  hardware GICR base address matched via GICR_TYPER affinity before OS handoff.
**/

#include <IndustryStandard/Acpi.h>
#include <Library/AcpiTableUpdateLib.h>
#include <Library/AslUpdateLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>

#define MT6789_GICR_BASE         0x0C040000ULL
#define MT6789_GICR_SIZE         0x00200000ULL
#define GICR_FRAME_V3_SIZE       0x00020000ULL
#define GICR_FRAME_V4_SIZE       0x00040000ULL

#define GICR_IIDR_OFFSET         0x0004ULL
#define GICR_TYPER_OFFSET        0x0008ULL
#define GICR_PWRR_OFFSET         0x0024ULL

#define GICR_TYPER_VLPIS         (1ULL << 1)
#define GICR_TYPER_LAST          (1ULL << 4)

#define GICR_PWRR_RDPD           (1U << 0)
#define GICR_PWRR_RDGPD          (1U << 2)
#define GICR_PWRR_RDGPO          (1U << 3)

#define ARM_IMPLEMENTER_MASK     0xFFFU
#define ARM_IMPLEMENTER_ID       0x43BU

#define MAX_GICR_FRAMES          16

typedef struct {
  UINT64 Base;
  UINT32 Affinity;
} GICR_FRAME_INFO;

STATIC
BOOLEAN
IsGic600Or700 (
  IN UINT32 Iidr
  )
{
  UINT32 Implementer = Iidr & ARM_IMPLEMENTER_MASK;
  UINT32 ProductId   = (Iidr >> 24) & 0xFFU;

  // ARM GIC-600 (ProductId 0x02), GIC-600AE (0x03), GIC-700 (0x04)
  return (Implementer == ARM_IMPLEMENTER_ID && ProductId >= 0x02U && ProductId <= 0x04U);
}

STATIC
VOID
PowerOnGic600Redistributor (
  IN UINT64 FrameBase
  )
{
  UINT32 Iidr;
  UINT32 Pwrr;
  UINTN  Timeout;

  Iidr = MmioRead32 ((UINTN)(FrameBase + GICR_IIDR_OFFSET));
  if (!IsGic600Or700 (Iidr)) {
    return;
  }

  // Wait for any in-flight power transition to settle
  for (Timeout = 0; Timeout < 100000; Timeout++) {
    Pwrr = MmioRead32 ((UINTN)(FrameBase + GICR_PWRR_OFFSET));
    if ((((Pwrr & GICR_PWRR_RDGPD) != 0) == ((Pwrr & GICR_PWRR_RDGPO) != 0))) {
      break;
    }
  }

  Pwrr = MmioRead32 ((UINTN)(FrameBase + GICR_PWRR_OFFSET));
  if ((Pwrr & GICR_PWRR_RDPD) != 0) {
    MmioWrite32 ((UINTN)(FrameBase + GICR_PWRR_OFFSET), Pwrr & ~GICR_PWRR_RDPD);
    for (Timeout = 0; Timeout < 100000; Timeout++) {
      if ((MmioRead32 ((UINTN)(FrameBase + GICR_PWRR_OFFSET)) & GICR_PWRR_RDPD) == 0) {
        break;
      }
    }
  }
}

VOID
UpdateAcpiTables (
  VOID
  )
{
  EFI_STATUS                   Status;
  EFI_ACPI_DESCRIPTION_HEADER *MadtTable;
  UINTN                        MadtHandle;
  GICR_FRAME_INFO              Frames[MAX_GICR_FRAMES];
  UINTN                        FrameCount = 0;
  UINT64                       Addr;
  UINT64                       EndAddr;
  UINT8                       *Ptr;
  UINT8                       *EndPtr;
  BOOLEAN                      Modified = FALSE;

  Addr    = MT6789_GICR_BASE;
  EndAddr = MT6789_GICR_BASE + MT6789_GICR_SIZE;

  while (Addr + GICR_FRAME_V3_SIZE <= EndAddr && FrameCount < MAX_GICR_FRAMES) {
    UINT64 Typer;
    UINT64 Step;

    PowerOnGic600Redistributor (Addr);

    Typer = MmioRead64 ((UINTN)(Addr + GICR_TYPER_OFFSET));
    Frames[FrameCount].Base     = Addr;
    Frames[FrameCount].Affinity = (UINT32)(Typer >> 32);
    FrameCount++;

    if ((Typer & GICR_TYPER_LAST) != 0) {
      break;
    }

    Step = ((Typer & GICR_TYPER_VLPIS) != 0) ? GICR_FRAME_V4_SIZE : GICR_FRAME_V3_SIZE;
    Addr += Step;
  }

  if (FrameCount == 0) {
    return;
  }

  Status = LocateTableBySignature (
             EFI_ACPI_6_3_MULTIPLE_APIC_DESCRIPTION_TABLE_SIGNATURE,
             &MadtTable,
             &MadtHandle
             );
  if (EFI_ERROR (Status) || MadtTable == NULL) {
    return;
  }

  Ptr    = (UINT8 *)MadtTable + sizeof (EFI_ACPI_6_3_MULTIPLE_APIC_DESCRIPTION_TABLE_HEADER);
  EndPtr = (UINT8 *)MadtTable + MadtTable->Length;

  while (Ptr + 2 <= EndPtr) {
    UINT8 Type = Ptr[0];
    UINT8 Len  = Ptr[1];

    if (Len < 2 || Ptr + Len > EndPtr) {
      break;
    }

    if (Type == EFI_ACPI_6_3_GIC && Len >= 80) {
      UINT64 Mpidr;
      UINT32 CpuAff;
      UINT64 CurBase;
      UINTN  i;

      CopyMem (&CurBase, Ptr + 60, sizeof (UINT64));
      CopyMem (&Mpidr, Ptr + 68, sizeof (UINT64));
      CpuAff = (UINT32)((((Mpidr >> 32) & 0xFFULL) << 24) | (Mpidr & 0xFFFFFFULL));

      for (i = 0; i < FrameCount; i++) {
        if (Frames[i].Affinity == CpuAff) {
          if (CurBase != Frames[i].Base) {
            CopyMem (Ptr + 60, &Frames[i].Base, sizeof (UINT64));
            Modified = TRUE;
          }
          break;
        }
      }
    }

    Ptr += Len;
  }

  if (Modified) {
    MadtTable->Checksum = 0;
    MadtTable->Checksum = CalculateCheckSum8 ((UINT8 *)MadtTable, MadtTable->Length);
    ReinstallTable (MadtTable, &MadtHandle);
  }

  FreePool (MadtTable);
}
