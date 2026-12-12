#include <ntddk.h>
#include <wdf.h>
#include <ntstrsafe.h>
#include <stdarg.h>

#define WIFI_POOL_TAG       'fiWM'
#define WIFI_LOG_PATH       L"\\SystemRoot\\mtk_wifi.log"
#define MCU_FW_PATH         L"\\SystemRoot\\System32\\drivers\\soc2_2_ram_mcu_1e_1_hdr.bin"
#define WIFI_FW_PATH        L"\\SystemRoot\\System32\\drivers\\WIFI_RAM_CODE_soc2_2_1e_1.bin"

// Shared MT6789 SoC syscon physical addresses (mapped directly, avoiding ACPI _CRS conflict with TPL0)
#define PA_SPM              0x10006000ULL
#define PA_INFRA_AO         0x10001000ULL
#define PA_TOPRGU           0x10007000ULL
#define PA_PWRAP            0x10026000ULL
#define PA_GPIO             0x10005000ULL
#define PA_IOCFG_RM         0x11EA0000ULL

// SPM registers (verified from wmt_drv.ko consys_hw_power_ctrl_mt6789_gen)
#define SPM_POWERON_CFG_EN  0x000
#define SPM_PWR_STATUS      0x16C
#define SPM_PWR_STATUS_2ND  0x170
#define SPM_CONN_PWR_CON    0x304
#define SPM_CONN_STA_BIT    (1U << 1)

// TopRGU registers (consys_hw_reset_bit_set_mt6789_gen)
#define RGU_WDT_SWSYSRST    0x018
#define RGU_KEY             0x88000000U
#define RGU_CONN_RST_BIT    (1U << 12)

// InfraCfgAO bus protect registers (consys_hw_power_ctrl_mt6789_gen)
#define INFRA_PROT_STA1     0x228
#define INFRA_PROT1_STA1    0x258
#define INFRA_PROT_CLR      0x2A4
#define INFRA_PROT1_CLR     0x2AC

// ConnSys offsets inside 0x18000000 (1MB window) — verified against extracted.dts consys@18002000 reg[0..11]
#define CONNSYS_MCU_CFG     0x002000  // conn_reg+0x00 = 0x18002000 (HW_VER=+0x00, FW_VER=+0x04, BUS_TO=+0x440, EMI_ENT=+0x504/+0x508, IDLE=+0x600)
#define CONNSYS_TOP_MISC_ON 0x004000  // conn_reg+0x48 = 0x18004000 (ADIE=+0x130, EMI_HW_MODE=+0x168, XO_OSC=+0x200/+0x204/+0x240)
#define CONNSYS_TOP_MISC    0x007000  // conn_reg+0x20 = 0x18007000 (RST_RELEASE=+0x01C |= 0x80)
#define CONNSYS_CFG_ON      0x0B1000  // conn_reg+0x28 = 0x180B1000 (CHIP_ID=+0x10 == 0x100C0000, STA=+0x1C)
#define CONNSYS_MCU_PDN     0x0C0000  // 0x180C0000 (MEM_PDN_DELAY=+0x284)
#define CONNSYS_WPDMA_BASE  0x024000  // 0x18024000

typedef struct _WIFI_CONTEXT {
    WDFDEVICE        Device;
    PUCHAR           ConnBase;     // 0x18000000 (1MB)
    ULONG            ConnSize;
    PUCHAR           BtifBase;     // 0x1100C000 (4KB)
    ULONG            BtifSize;
    PUCHAR           SpmBase;      // 0x10006000 (4KB)
    PUCHAR           InfraBase;    // 0x10001000 (4KB)
    PUCHAR           RguBase;      // 0x10007000 (4KB)
    PUCHAR           PwrapBase;    // 0x10026000 (4KB)
    PUCHAR           GpioBase;     // 0x10005000 (4KB)
    PUCHAR           IocfgRmBase;  // 0x11EA0000 (4KB)
    PVOID            EmiVa;
    PHYSICAL_ADDRESS EmiPa;
    ULONG            EmiSize;
    ULONG            IrqCount;
} WIFI_CONTEXT, *PWIFI_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(WIFI_CONTEXT, GetWifiContext)

static VOID WifiLog(const CHAR* msg)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    UNICODE_STRING path;
    RtlInitUnicodeString(&path, WIFI_LOG_PATH);
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    HANDLE hFile = NULL;
    IO_STATUS_BLOCK iosb;
    NTSTATUS st = ZwCreateFile(&hFile, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &iosb, NULL,
        FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN_IF,
        FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (NT_SUCCESS(st) && hFile) {
        SIZE_T len = 0;
        while (msg[len] && len < 1024) len++;
        if (len > 0) ZwWriteFile(hFile, NULL, NULL, NULL, &iosb, (PVOID)msg, (ULONG)len, NULL, NULL);
        ZwClose(hFile);
    }
}

static VOID WifiPrintf(const CHAR* fmt, ...)
{
    CHAR buf[320];
    va_list ap;
    va_start(ap, fmt);
    if (NT_SUCCESS(RtlStringCbVPrintfA(buf, sizeof(buf), fmt, ap))) {
        WifiLog(buf);
    }
    va_end(ap);
}

static __forceinline ULONG Rd32(PUCHAR base, ULONG off)
{
    return READ_REGISTER_ULONG((volatile ULONG*)(base + off));
}

static __forceinline VOID Wr32(PUCHAR base, ULONG off, ULONG val)
{
    WRITE_REGISTER_ULONG((volatile ULONG*)(base + off), val);
}

static BOOLEAN PollBits(PUCHAR base, ULONG off, ULONG mask, ULONG expect, ULONG maxLoops)
{
    for (ULONG i = 0; i < maxLoops; i++) {
        if ((Rd32(base, off) & mask) == expect) return TRUE;
        KeStallExecutionProcessor(50);
    }
    return FALSE;
}

static ULONG CheckFileSize(const WCHAR* pathStr)
{
    UNICODE_STRING path;
    RtlInitUnicodeString(&path, pathStr);
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    HANDLE hFile = NULL;
    IO_STATUS_BLOCK iosb;
    NTSTATUS st = ZwCreateFile(&hFile, FILE_GENERIC_READ, &oa, &iosb, NULL,
        FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN,
        FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(st)) return 0;
    FILE_STANDARD_INFORMATION fsi;
    ULONG sz = 0;
    if (NT_SUCCESS(ZwQueryInformationFile(hFile, &iosb, &fsi, sizeof(fsi), FileStandardInformation))) {
        sz = (ULONG)fsi.EndOfFile.QuadPart;
    }
    ZwClose(hFile);
    return sz;
}

static VOID ProbeConnSys(PWIFI_CONTEXT ctx)
{
    WifiPrintf("[WIFI] MtkWifiBringup v0.1.4 (MT6789 ConnSys soc2_2 fixed 0x18004000 XO/OSC + ADIE + pinmux) IRQs=%u\r\n", ctx->IrqCount);

    ULONG mcuFwSz  = CheckFileSize(MCU_FW_PATH);
    ULONG wifiFwSz = CheckFileSize(WIFI_FW_PATH);
    WifiPrintf("[WIFI] Firmware check: mcu_fw=%u bytes, wifi_fw=%u bytes\r\n", mcuFwSz, wifiFwSz);

    if (!ctx->SpmBase || !ctx->InfraBase || !ctx->RguBase || !ctx->ConnBase) {
        WifiLog("[WIFI] Missing required MMIO mappings\r\n");
        return;
    }

    ULONG pwr1Before = Rd32(ctx->SpmBase, SPM_PWR_STATUS);
    ULONG pwr2Before = Rd32(ctx->SpmBase, SPM_PWR_STATUS_2ND);
    ULONG connCon0   = Rd32(ctx->SpmBase, SPM_CONN_PWR_CON);
    ULONG rgu0       = Rd32(ctx->RguBase, RGU_WDT_SWSYSRST);
    ULONG prot0      = Rd32(ctx->InfraBase, INFRA_PROT_STA1);
    ULONG prot1      = Rd32(ctx->InfraBase, INFRA_PROT1_STA1);
    WifiPrintf("[WIFI] Pre-init: PWR1=0x%08X PWR2=0x%08X CONN_CON=0x%08X RGU=0x%08X PROT=0x%08X/0x%08X\r\n",
        pwr1Before, pwr2Before, connCon0, rgu0, prot0, prot1);

    // 1. Hold ConnSys in reset (consys_hw_reset_bit_set_mt6789_gen)
    Wr32(ctx->RguBase, RGU_WDT_SWSYSRST, (rgu0 & 0x00FFFFFFU) | RGU_KEY | RGU_CONN_RST_BIT);
    KeMemoryBarrier();
    KeStallExecutionProcessor(100);

    // 2. Enable SPM register write key + BCLK (consys_hw_spm_clk_gating_enable_mt6789_gen)
    ULONG cfgEn = Rd32(ctx->SpmBase, SPM_POWERON_CFG_EN);
    Wr32(ctx->SpmBase, SPM_POWERON_CFG_EN, (cfgEn & 0xFFFFU) | 0x0B160001U);
    KeMemoryBarrier();

    // 3. Power ON MT6789 CONN MTCMOS domain (consys_hw_power_ctrl_mt6789_gen)
    ULONG con = Rd32(ctx->SpmBase, SPM_CONN_PWR_CON);
    con |= (1U << 2); // PWR_ON
    Wr32(ctx->SpmBase, SPM_CONN_PWR_CON, con);
    BOOLEAN okP1 = PollBits(ctx->SpmBase, SPM_PWR_STATUS, SPM_CONN_STA_BIT, SPM_CONN_STA_BIT, 200);

    con = Rd32(ctx->SpmBase, SPM_CONN_PWR_CON);
    con |= (1U << 3); // PWR_ON_2ND
    Wr32(ctx->SpmBase, SPM_CONN_PWR_CON, con);
    BOOLEAN okP2 = PollBits(ctx->SpmBase, SPM_PWR_STATUS_2ND, SPM_CONN_STA_BIT, SPM_CONN_STA_BIT, 200);

    con = Rd32(ctx->SpmBase, SPM_CONN_PWR_CON);
    con &= ~(1U << 4); // clear PWR_CLK_DIS
    Wr32(ctx->SpmBase, SPM_CONN_PWR_CON, con);
    KeStallExecutionProcessor(20);

    con = Rd32(ctx->SpmBase, SPM_CONN_PWR_CON);
    con &= ~(1U << 1); // clear PWR_ISO
    Wr32(ctx->SpmBase, SPM_CONN_PWR_CON, con);

    con = Rd32(ctx->SpmBase, SPM_CONN_PWR_CON);
    con |= (1U << 0); // set PWR_RST_B
    Wr32(ctx->SpmBase, SPM_CONN_PWR_CON, con);
    KeStallExecutionProcessor(500);

    // 4. Release InfraCfgAO bus protect (exact sequence from wmt_drv.ko 0x180e0..0x1814c)
    Wr32(ctx->InfraBase, INFRA_PROT1_CLR, Rd32(ctx->InfraBase, INFRA_PROT1_CLR) | (1U << 10));
    BOOLEAN okB0 = PollBits(ctx->InfraBase, INFRA_PROT1_STA1, (1U << 10), 0, 200);

    Wr32(ctx->InfraBase, INFRA_PROT_CLR, Rd32(ctx->InfraBase, INFRA_PROT_CLR) | (1U << 14));
    BOOLEAN okB1 = PollBits(ctx->InfraBase, INFRA_PROT_STA1, (1U << 14), 0, 200);

    Wr32(ctx->InfraBase, INFRA_PROT_CLR, Rd32(ctx->InfraBase, INFRA_PROT_CLR) | (1U << 18));
    BOOLEAN okB2 = PollBits(ctx->InfraBase, INFRA_PROT_STA1, (1U << 18), 0, 200);

    Wr32(ctx->InfraBase, INFRA_PROT_CLR, Rd32(ctx->InfraBase, INFRA_PROT_CLR) | (1U << 13));
    BOOLEAN okB3 = PollBits(ctx->InfraBase, INFRA_PROT_STA1, (1U << 13), 0, 200);

    WifiPrintf("[WIFI] MTCMOS: okP1=%u okP2=%u busProt=%u/%u/%u/%u PWR1=0x%08X PWR2=0x%08X\r\n",
        okP1, okP2, okB0, okB1, okB2, okB3,
        Rd32(ctx->SpmBase, SPM_PWR_STATUS), Rd32(ctx->SpmBase, SPM_PWR_STATUS_2ND));

    if (!okP1 || !okP2 || !okB0 || !okB1 || !okB2 || !okB3) {
        WifiLog("[WIFI] Bus protect or MTCMOS not ready (skipping ConnSys CSR read to avoid bus hang)\r\n");
        return;
    }

    // 5. While ConnSys MCU is STILL held in reset (exact wmt_drv.ko mtk_wcn_consys_hw_reg_ctrl order!):
    //    Poll ConnSys Chip ID at 0x180B1010 (expect 0x100C0000)
    ULONG chipId = 0, connSta = 0;
    for (ULONG t = 0; t < 10; t++) {
        chipId = Rd32(ctx->ConnBase, CONNSYS_CFG_ON + 0x10);
        if (chipId == 0x100C0000U) break;
        LARGE_INTEGER dly;
        dly.QuadPart = -200000LL; // 20 ms
        KeDelayExecutionThread(KernelMode, FALSE, &dly);
    }
    connSta = Rd32(ctx->ConnBase, CONNSYS_CFG_ON + 0x1C);
    ULONG hwVer  = Rd32(ctx->ConnBase, CONNSYS_MCU_CFG + 0x000);
    ULONG fwVer  = Rd32(ctx->ConnBase, CONNSYS_MCU_CFG + 0x004);
    WifiPrintf("[WIFI] ConnSys LIVE (pre-release): CHIP_ID=0x%08X STA=0x%08X HW_VER=0x%08X FW_VER=0x%08X\r\n",
        chipId, connSta, hwVer, fwVer);

    // 6. Allocate 5MB contiguous EMI below 2GB (16MB aligned) & configure EMI/XO/BusTimeout/PDN BEFORE releasing MCU reset!
    PHYSICAL_ADDRESS lowAddr, highAddr, boundary;
    lowAddr.QuadPart  = 0x40000000ULL;
    highAddr.QuadPart = 0x7FFFFFFFULL;
    boundary.QuadPart = 0x01000000ULL; // 16MB alignment boundary
    ctx->EmiSize = 0x500000; // 5MB
    ctx->EmiVa = MmAllocateContiguousMemorySpecifyCache(ctx->EmiSize, lowAddr, highAddr, boundary, MmNonCached);
    if (ctx->EmiVa) {
        ctx->EmiPa = MmGetPhysicalAddress(ctx->EmiVa);
        RtlZeroMemory(ctx->EmiVa, 4096);

        // 6a. InfraCfgAO EMI remap (consys_emi_set_remapping_reg)
        ULONG r0 = (Rd32(ctx->InfraBase, 0x380) & 0xFFF00000U) | ((ULONG)(ctx->EmiPa.QuadPart >> 16) & 0xFFFFFU);
        ULONG r1 = (Rd32(ctx->InfraBase, 0x388) & 0xFFF00000U) | 0x1000U;
        Wr32(ctx->InfraBase, 0x380, r0);
        Wr32(ctx->InfraBase, 0x388, r1);
        KeMemoryBarrier();

        // 6b. ConnSys EMI HW access mode (consys_set_access_emi_hw_mode_mt6789_gen: conn_reg+0x48 = 0x18004000 + 0x168)
        Wr32(ctx->ConnBase, CONNSYS_TOP_MISC_ON + 0x168, Rd32(ctx->ConnBase, CONNSYS_TOP_MISC_ON + 0x168) | 1U);

        // 6c. EMI entry address (consys_emi_entry_address_mt6789_gen: conn_reg+0x00 = 0x18002000 + 0x504/+0x508)
        Wr32(ctx->ConnBase, CONNSYS_MCU_CFG + 0x504, 0xF0170000U);
        Wr32(ctx->ConnBase, CONNSYS_MCU_CFG + 0x508, 0xF02A0000U);

        // 6d. XO/OSC clock control (consys_set_xo_osc_ctrl_mt6789_gen: conn_reg+0x48 = 0x18004000 + 0x240/+0x204/+0x200!)
        Wr32(ctx->ConnBase, CONNSYS_TOP_MISC_ON + 0x240, Rd32(ctx->ConnBase, CONNSYS_TOP_MISC_ON + 0x240) & ~0x80U);
        Wr32(ctx->ConnBase, CONNSYS_TOP_MISC_ON + 0x204, (Rd32(ctx->ConnBase, CONNSYS_TOP_MISC_ON + 0x204) & ~0xFF00U) | 0x0600U);
        Wr32(ctx->ConnBase, CONNSYS_TOP_MISC_ON + 0x200, (Rd32(ctx->ConnBase, CONNSYS_TOP_MISC_ON + 0x200) & ~0xFFFFU) | 0x0708U);
        Wr32(ctx->ConnBase, CONNSYS_TOP_MISC_ON + 0x204, Rd32(ctx->ConnBase, CONNSYS_TOP_MISC_ON + 0x204) & ~1U);

        // 6d2. Identify A-die = MT6635 (consys_identify_adie_mt6789_gen: 0x18004000 + 0x130 &= ~0x100)
        Wr32(ctx->ConnBase, CONNSYS_TOP_MISC_ON + 0x130, Rd32(ctx->ConnBase, CONNSYS_TOP_MISC_ON + 0x130) & ~0x100U);

        // 6d3. ConnSys IF pinmux (consys_set_if_pinmux_mt6789_gen(1) + consys_wifi_ctrl_setting_mt6789_gen)
        if (ctx->GpioBase && ctx->IocfgRmBase) {
            Wr32(ctx->GpioBase, 0x460, (Rd32(ctx->GpioBase, 0x460) & 0x8888888FU) | 0x11111110U);
            Wr32(ctx->GpioBase, 0x470, (Rd32(ctx->GpioBase, 0x470) & 0xFFFFFF88U) | 0x00000011U);
            Wr32(ctx->IocfgRmBase, 0x010, (Rd32(ctx->IocfgRmBase, 0x010) & 0xC000000FU) | 0x00009048U);
            Wr32(ctx->GpioBase, 0x054, Rd32(ctx->GpioBase, 0x054) | 0x02000000U);
            Wr32(ctx->GpioBase, 0x154, Rd32(ctx->GpioBase, 0x154) | 0x02000000U);
            Wr32(ctx->GpioBase, 0x470, Rd32(ctx->GpioBase, 0x470) & 0xFFFFFF8FU);
        }

        // 6e. Bus timeout config (consys_bus_timeout_config_mt6789_gen)
        Wr32(ctx->ConnBase, CONNSYS_MCU_CFG + 0x440, 0x90000002U);

        // 6f. MCU memory PDN delay (consys_set_mcu_mem_pdn_delay_mt6789_gen: 0x180C0284)
        ULONG pdn = Rd32(ctx->ConnBase, CONNSYS_MCU_PDN + 0x284);
        Wr32(ctx->ConnBase, CONNSYS_MCU_PDN + 0x284, (pdn & ~0xF0000U) | 0x40000U);
        KeMemoryBarrier();

        // 7. NOW release TopRGU ConnSys MCU reset + CONN_TOP_MISC(0x18007000)+0x1C |= 0x80!
        ULONG rguCur = Rd32(ctx->RguBase, RGU_WDT_SWSYSRST);
        Wr32(ctx->RguBase, RGU_WDT_SWSYSRST, ((rguCur & 0x00FFFFFFU) & ~RGU_CONN_RST_BIT) | RGU_KEY);
        KeMemoryBarrier();
        Wr32(ctx->ConnBase, CONNSYS_TOP_MISC + 0x1C, Rd32(ctx->ConnBase, CONNSYS_TOP_MISC + 0x1C) | 0x80U);
        KeMemoryBarrier();

        // 8. Poll ConnSys N9 MCU IDLE (0x18002600 == 0x1D1E, consys_polling_goto_idle_mt6789_gen: 40 x 5ms)
        ULONG idleVal = 0;
        ULONG polls = 0;
        for (polls = 0; polls < 40; polls++) {
            idleVal = Rd32(ctx->ConnBase, CONNSYS_MCU_CFG + 0x600);
            if (idleVal == 0x1D1EU) break;
            LARGE_INTEGER dly;
            dly.QuadPart = -50000LL; // 5 ms
            KeDelayExecutionThread(KernelMode, FALSE, &dly);
        }
        WifiPrintf("[WIFI] EMI PA=0x%016llX REMAP=0x%08X/0x%08X MCU_IDLE=0x%08X (polls=%u, expect 0x1D1E) XO=0x%08X/0x%08X\r\n",
            (unsigned long long)ctx->EmiPa.QuadPart,
            Rd32(ctx->InfraBase, 0x380), Rd32(ctx->InfraBase, 0x388), idleVal, polls,
            Rd32(ctx->ConnBase, CONNSYS_TOP_MISC_ON + 0x200),
            Rd32(ctx->ConnBase, CONNSYS_TOP_MISC_ON + 0x204));
    } else {
        WifiLog("[WIFI] EMI contiguous alloc failed\r\n");
    }
}

static NTSTATUS WifiPrepareHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST ResourcesRaw, _In_ WDFCMRESLIST ResourcesTranslated)
{
    UNREFERENCED_PARAMETER(ResourcesRaw);
    PWIFI_CONTEXT ctx = GetWifiContext(Device);
    ctx->Device = Device;

    ULONG count = WdfCmResourceListGetCount(ResourcesTranslated);
    ULONG memIdx = 0;
    for (ULONG i = 0; i < count; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (desc->Type == CmResourceTypeMemory) {
            PUCHAR va = (PUCHAR)MmMapIoSpaceEx(desc->u.Memory.Start, desc->u.Memory.Length, PAGE_READWRITE | PAGE_NOCACHE);
            if (memIdx == 0) { ctx->ConnBase = va; ctx->ConnSize = desc->u.Memory.Length; }
            else if (memIdx == 1) { ctx->BtifBase = va; ctx->BtifSize = desc->u.Memory.Length; }
            memIdx++;
        } else if (desc->Type == CmResourceTypeInterrupt) {
            ctx->IrqCount++;
        }
    }

    PHYSICAL_ADDRESS pa;
    pa.QuadPart = PA_SPM;      ctx->SpmBase   = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = PA_INFRA_AO; ctx->InfraBase = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = PA_TOPRGU;   ctx->RguBase     = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = PA_PWRAP;    ctx->PwrapBase   = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = PA_GPIO;     ctx->GpioBase    = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = PA_IOCFG_RM; ctx->IocfgRmBase = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);

    ProbeConnSys(ctx);
    return STATUS_SUCCESS;
}

static NTSTATUS WifiReleaseHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST ResourcesTranslated)
{
    UNREFERENCED_PARAMETER(ResourcesTranslated);
    PWIFI_CONTEXT ctx = GetWifiContext(Device);
    if (ctx->EmiVa)     { MmFreeContiguousMemory(ctx->EmiVa); ctx->EmiVa = NULL; }
    if (ctx->ConnBase)  { MmUnmapIoSpace(ctx->ConnBase, ctx->ConnSize); ctx->ConnBase = NULL; }
    if (ctx->BtifBase)  { MmUnmapIoSpace(ctx->BtifBase, ctx->BtifSize); ctx->BtifBase = NULL; }
    if (ctx->SpmBase)   { MmUnmapIoSpace(ctx->SpmBase, 0x1000); ctx->SpmBase = NULL; }
    if (ctx->InfraBase) { MmUnmapIoSpace(ctx->InfraBase, 0x1000); ctx->InfraBase = NULL; }
    if (ctx->RguBase)     { MmUnmapIoSpace(ctx->RguBase, 0x1000); ctx->RguBase = NULL; }
    if (ctx->PwrapBase)   { MmUnmapIoSpace(ctx->PwrapBase, 0x1000); ctx->PwrapBase = NULL; }
    if (ctx->GpioBase)    { MmUnmapIoSpace(ctx->GpioBase, 0x1000); ctx->GpioBase = NULL; }
    if (ctx->IocfgRmBase) { MmUnmapIoSpace(ctx->IocfgRmBase, 0x1000); ctx->IocfgRmBase = NULL; }
    return STATUS_SUCCESS;
}

static NTSTATUS WifiDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    UNREFERENCED_PARAMETER(Driver);
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = WifiPrepareHardware;
    pnp.EvtDeviceReleaseHardware = WifiReleaseHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, WIFI_CONTEXT);
    WDFDEVICE device;
    return WdfDeviceCreate(&DeviceInit, &attrs, &device);
}

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, WifiDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
