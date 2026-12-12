#include <ntddk.h>
#include <wdf.h>
#include <vhf.h>
#include <ntstrsafe.h>
#include <stdarg.h>

#define NVT_POOL_TAG            'TvnN'
#define LOG_PATH                L"\\SystemRoot\\nvt_touch.log"
#define NVT_FW_PATH             L"\\SystemRoot\\System32\\drivers\\novatek_ts_fw.bin"
#define ILI_FW_PATH             L"\\SystemRoot\\System32\\drivers\\ilitek_iram.bin"

// MT6789 TopCkGen (0x10000000) - TOP_SPI_SEL
#define TOPCK_UPDATE_0          0x004
#define TOPCK_CLK_CFG_7         0x070
#define TOPCK_CLK_CFG_7_CLR     0x078
#define TOPCK_SPI_MUX_MASK      (0x7U << 16)
#define TOPCK_SPI_GATE_BIT      (1U << 23)
#define TOPCK_SPI_UPDATE_BIT    (1U << 26)

// MT6789 InfraCfgAO (0x10001000) - IFRAO_SPI1
#define INFRA_CG_2_CLR          0x0A8
#define INFRA_CG_2_STA          0x0AC
#define INFRA_SPI1_BIT          (1U << 6)

// MT6789 GPIO (0x10005000) & EINT (0x1000B000)
#define GPIO_MODE4              0x340   // GPIO 32..39
#define GPIO_TS_INT_PIN         9
#define GPIO_TS_RST_PIN         152     // 0x98 from dtbo.img fragment@24

#define PA_MTK_EINT             0x1000B000ULL
#define EINT_STA                0x000
#define EINT_ACK                0x040
#define EINT_MASK               0x080
#define EINT_MASK_SET           0x0C0
#define EINT_MASK_CLR           0x100
#define EINT_SENS               0x140
#define EINT_SENS_CLR           0x1C0
#define EINT_POL                0x300
#define EINT_POL_CLR            0x380
#define EINT_TS_BIT             (1U << GPIO_TS_INT_PIN)

// MT6789 SPI1 (0x11010000) - spi-mt65xx
#define SPI_CFG0                0x00
#define SPI_CFG1                0x04
#define SPI_TX_DATA             0x10
#define SPI_RX_DATA             0x14
#define SPI_CMD                 0x18
#define SPI_STATUS0             0x1C
#define SPI_STATUS1             0x20
#define SPI_PAD_SEL             0x24
#define SPI_CFG2                0x28

#define SPI_CMD_ACT             (1U << 0)
#define SPI_CMD_RESUME          (1U << 1)
#define SPI_CMD_RST             (1U << 2)
#define SPI_CMD_PAUSE_EN        (1U << 4)
#define SPI_CMD_TXMSBF          (1U << 12)
#define SPI_CMD_RXMSBF          (1U << 13)
#define SPI_CMD_FINISH_IE       (1U << 16)
#define SPI_CMD_PAUSE_IE        (1U << 17)

#define SPI_STATUS0_FINISH      (1U << 0)
#define SPI_STATUS0_PAUSE       (1U << 1)
#define SPI_FIFO_BYTES          32
#define SPI_HALF_TICKS          4       // 26 MHz / (2 * 4) = 3.25 MHz

// Ilitek ILI7807S constants (verified from transsion_touch.ko ili_ic_init)
#define ILI_SPI_WRITE           0x82
#define ILI_SPI_READ            0x83
#define ILI_PID_ADDR            0x04009CU
#define ILI_OTP_ADDR            0x0400A0U
#define ILI_ANA_ADDR            0x0400A4U
#define ILI_RST_REG_ADDR        0x040040U   // code reset (write 0xAE)
#define ILI_WHOLE_RST_ADDR      0x040050U   // whole reset (write 0xA0009878 then 0xA0019878)
#define ILI_PC_ADDR             0x044008U   // MCU PC counter
#define ILI_PC_LATCH_ADDR       0x051010U   // MCU PC latch
#define ILI_BOOT_CFG_ADDR       0x062084U
#define ILI_SPI_ACK             0xA3
#define ILI_DEMO_PKT_ID         0x5A
#define ILI_DEMO_HR_PKT_ID      0x5B
#define ILI_DEMO_PKT_LEN        43
#define ILI_DEMO_HR_PKT_LEN     72

// Novatek NT36672E constants (fallback)
#define NVT_EVENT_BUF_ADDR      0x00021C00U
#define NVT_SWRST_N8_ADDR       0x0003F0FEU
#define NVT_ILM_CHECKSUM_ADDR   0x0003F100U
#define NVT_DLM_CHECKSUM_ADDR   0x0003F104U
#define NVT_BOOT_RDY_ADDR       0x0003F10DU
#define NVT_ILM_LEN_ADDR        0x0003F118U
#define NVT_ILM_DES_ADDR        0x0003F128U
#define NVT_DLM_DES_ADDR        0x0003F12CU
#define NVT_DLM_LEN_ADDR        0x0003F130U
#define NVT_BLD_CRC_EN_ADDR     0x0003F30EU
#define NVT_SPI_RD_FAST_ADDR    0x0003F310U
#define NVT_TRIM_ID_ADDR        0x0003F004U
#define NVT_TRIM_ID_OLD_ADDR    0x0001F64EU
#define NVT_ENG_RST_ADDR        0x007FFF80U

#define MAX_CONTACTS            10
#define HID_LOGICAL_MAX_X       1080    // 0x0438
#define HID_LOGICAL_MAX_Y       2460    // 0x099C

#pragma pack(push, 1)
typedef struct _TOUCH_CONTACT {
    UCHAR  Flags;       // bit 0: TipSwitch, bit 1: InRange, bit 2: Confidence
    UCHAR  ContactId;
    USHORT X;
    USHORT Y;
} TOUCH_CONTACT;

typedef struct _HID_TOUCH_REPORT {
    UCHAR         ReportId;
    TOUCH_CONTACT Contacts[MAX_CONTACTS];
    USHORT        ScanTime;
    UCHAR         ContactCount;
} HID_TOUCH_REPORT;
#pragma pack(pop)

#define FINGER_COLLECTION \
    0x05, 0x0D, 0x09, 0x22, 0xA1, 0x02, \
    0x55, 0x00, 0x65, 0x00, 0x35, 0x00, 0x45, 0x00, \
    0x09, 0x42, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x01, 0x81, 0x02, \
    0x09, 0x47, 0x81, 0x02, \
    0x95, 0x06, 0x81, 0x03, \
    0x75, 0x08, 0x95, 0x01, 0x09, 0x51, 0x15, 0x00, 0x25, 0x7F, 0x81, 0x02, \
    0x05, 0x01, 0x26, 0x38, 0x04, 0x75, 0x10, 0x95, 0x01, \
    0x55, 0x0E, 0x65, 0x13, 0x09, 0x30, 0x35, 0x00, 0x46, 0x14, 0x01, 0x81, 0x02, \
    0x46, 0x75, 0x02, 0x09, 0x31, 0x26, 0x9C, 0x09, 0x81, 0x02, \
    0xC0

static const UCHAR g_TouchReportDescriptor[] = {
    0x05, 0x0D, 0x09, 0x04, 0xA1, 0x01, 0x85, 0x01,
    FINGER_COLLECTION, FINGER_COLLECTION, FINGER_COLLECTION, FINGER_COLLECTION, FINGER_COLLECTION,
    FINGER_COLLECTION, FINGER_COLLECTION, FINGER_COLLECTION, FINGER_COLLECTION, FINGER_COLLECTION,
    0x55, 0x0C, 0x66, 0x01, 0x10, 0x47, 0xFF, 0xFF, 0x00, 0x00, 0x27, 0xFF, 0xFF, 0x00, 0x00,
    0x75, 0x10, 0x95, 0x01, 0x05, 0x0D, 0x09, 0x56, 0x81, 0x02,
    0x55, 0x00, 0x65, 0x00, 0x35, 0x00, 0x45, 0x00, 0x09, 0x54, 0x15, 0x00, 0x25, 0x0A,
    0x75, 0x08, 0x95, 0x01, 0x81, 0x02,
    0x85, 0x02, 0x09, 0x55, 0x15, 0x00, 0x25, 0x0A, 0x75, 0x08, 0x95, 0x01, 0xB1, 0x02,
    0x85, 0x03, 0x06, 0x00, 0xFF, 0x09, 0xC5, 0x15, 0x00, 0x26, 0xFF, 0x00,
    0x75, 0x08, 0x96, 0x00, 0x01, 0xB1, 0x02,
    0xC0
};

typedef struct _NVT_CONTEXT {
    WDFDEVICE          Device;
    PUCHAR             SpiBase;
    ULONG              SpiSize;
    PUCHAR             GpioBase;
    ULONG              GpioSize;
    PUCHAR             InfraBase;
    ULONG              InfraSize;
    PUCHAR             TopCkBase;
    ULONG              TopCkSize;
    PUCHAR             EintBase;
    VHFHANDLE          VhfHandle;
    PKTHREAD           PollThread;
    KEVENT             StopEvent;
    KEVENT             TickEvent;
    PEX_TIMER          HighResTimer;
    BOOLEAN            Stopping;
    UCHAR              TxBuf[264];
    UCHAR              RxBuf[264];
    BOOLEAN            PrevHadTouch;
    USHORT             ScanTime;
    BOOLEAN            IliHighRes;
    ULONG              IliPktLen;
    ULONG              IliMaxX;
    ULONG              IliMaxY;
    volatile LONG      ReinitRequested;
} NVT_CONTEXT, *PNVT_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(NVT_CONTEXT, GetNvtContext)

// =========================================================================
// Helpers & Logging
// =========================================================================
static VOID PassiveSleepMs(ULONG ms)
{
    LARGE_INTEGER interval;
    interval.QuadPart = -(LONGLONG)ms * 10000LL;
    KeDelayExecutionThread(KernelMode, FALSE, &interval);
}

static VOID DiagLog(const CHAR* msg)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    UNICODE_STRING path;
    RtlInitUnicodeString(&path, LOG_PATH);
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
        if (len > 0) {
            ZwWriteFile(hFile, NULL, NULL, NULL, &iosb, (PVOID)msg, (ULONG)len, NULL, NULL);
        }
        ZwClose(hFile);
    }
}

static VOID DiagPrintf(const CHAR* fmt, ...)
{
    CHAR buf[320];
    va_list ap;
    va_start(ap, fmt);
    if (NT_SUCCESS(RtlStringCbVPrintfA(buf, sizeof(buf), fmt, ap))) {
        DiagLog(buf);
    }
    va_end(ap);
}

static __forceinline ULONG RegRead32(PUCHAR base, ULONG off)
{
    return READ_REGISTER_ULONG((volatile ULONG*)(base + off));
}

static __forceinline VOID RegWrite32(PUCHAR base, ULONG off, ULONG val)
{
    WRITE_REGISTER_ULONG((volatile ULONG*)(base + off), val);
}

static __forceinline ULONG PinBank(UCHAR pin) { return (ULONG)(pin / 32) * 0x10; }

static VOID PinSetMode(PNVT_CONTEXT ctx, UCHAR pin, ULONG mode)
{
    ULONG off = 0x300 + (ULONG)(pin / 8) * 0x10;
    ULONG sh  = (ULONG)(pin % 8) * 4;
    ULONG v = RegRead32(ctx->GpioBase, off);
    v &= ~(0xFU << sh);
    v |= (mode & 0xFU) << sh;
    RegWrite32(ctx->GpioBase, off, v);
}

static __forceinline VOID PinDir(PNVT_CONTEXT ctx, UCHAR pin, BOOLEAN out)
{
    RegWrite32(ctx->GpioBase, (out ? 0x004 : 0x008) + PinBank(pin), 1U << (pin % 32));
}

static __forceinline VOID PinOut(PNVT_CONTEXT ctx, UCHAR pin, ULONG high)
{
    RegWrite32(ctx->GpioBase, (high ? 0x104 : 0x108) + PinBank(pin), 1U << (pin % 32));
}

static __forceinline ULONG PinIn(PNVT_CONTEXT ctx, UCHAR pin)
{
    return (RegRead32(ctx->GpioBase, 0x200 + PinBank(pin)) >> (pin % 32)) & 1U;
}

// =========================================================================
// MT6789 Clocks, GPIO & Hardware SPI1 (reset ONCE at init -> zero timeouts!)
// =========================================================================
static VOID MtkSpiResetOnce(PNVT_CONTEXT ctx)
{
    RegWrite32(ctx->SpiBase, SPI_CMD, SPI_CMD_RST);
    KeMemoryBarrier();
    KeStallExecutionProcessor(10);
    RegWrite32(ctx->SpiBase, SPI_CMD, 0);
    KeMemoryBarrier();
    KeStallExecutionProcessor(10);

    ULONG ticks = SPI_HALF_TICKS - 1;
    RegWrite32(ctx->SpiBase, SPI_CFG2, (ticks << 0) | (ticks << 16));
    RegWrite32(ctx->SpiBase, SPI_CFG0, (ticks << 0) | (ticks << 16));
    RegWrite32(ctx->SpiBase, SPI_PAD_SEL, 0);
    (void)RegRead32(ctx->SpiBase, SPI_STATUS0);
    KeMemoryBarrier();
}

static VOID MtkInitClocksAndPins(PNVT_CONTEXT ctx)
{
    if (ctx->TopCkBase) {
        RegWrite32(ctx->TopCkBase, TOPCK_CLK_CFG_7_CLR, TOPCK_SPI_MUX_MASK | TOPCK_SPI_GATE_BIT);
        RegWrite32(ctx->TopCkBase, TOPCK_UPDATE_0, TOPCK_SPI_UPDATE_BIT);
    }
    if (ctx->InfraBase) {
        RegWrite32(ctx->InfraBase, INFRA_CG_2_CLR, INFRA_SPI1_BIT);
    }

    for (UCHAR pin = 34; pin <= 37; pin++) {
        PinSetMode(ctx, pin, 1);
    }

    PinSetMode(ctx, GPIO_TS_INT_PIN, 0);
    PinDir(ctx, GPIO_TS_INT_PIN, FALSE);

    // Hardware reset via GPIO 152 (0x98)
    ULONG rstBefore = PinIn(ctx, GPIO_TS_RST_PIN);
    PinSetMode(ctx, GPIO_TS_RST_PIN, 0);
    PinDir(ctx, GPIO_TS_RST_PIN, TRUE);
    PinOut(ctx, GPIO_TS_RST_PIN, 0);
    KeMemoryBarrier();
    PassiveSleepMs(10);
    PinOut(ctx, GPIO_TS_RST_PIN, 1);
    KeMemoryBarrier();
    PassiveSleepMs(30);

    MtkSpiResetOnce(ctx);

    // Arm MT6789 hardware EINT 9 falling-edge latch (masked from GIC, captures 50us INT9 pulses!)
    if (ctx->EintBase) {
        RegWrite32(ctx->EintBase, EINT_MASK_SET, EINT_TS_BIT);
        RegWrite32(ctx->EintBase, EINT_SENS_CLR, EINT_TS_BIT); // 0 = edge-sensitive
        RegWrite32(ctx->EintBase, EINT_POL_CLR,  EINT_TS_BIT); // 0 = falling edge
        KeMemoryBarrier();
        RegWrite32(ctx->EintBase, EINT_ACK,      EINT_TS_BIT); // clear stale latch
        KeMemoryBarrier();
    }

    DiagPrintf("[TP] HW init: TOPCK7=0x%08X INFRA=0x%08X MODE4=0x%08X RST152:%u->%u INT9=%u EINT_STA=0x%08X\r\n",
        ctx->TopCkBase ? RegRead32(ctx->TopCkBase, TOPCK_CLK_CFG_7) : 0,
        ctx->InfraBase ? RegRead32(ctx->InfraBase, INFRA_CG_2_STA) : 0,
        RegRead32(ctx->GpioBase, GPIO_MODE4),
        rstBefore, PinIn(ctx, GPIO_TS_RST_PIN),
        PinIn(ctx, GPIO_TS_INT_PIN),
        ctx->EintBase ? RegRead32(ctx->EintBase, EINT_STA) : 0);
}

static ULONG g_SpiTimeouts = 0;

static BOOLEAN MtkSpiTransferOnce(PNVT_CONTEXT ctx, const UCHAR* tx, UCHAR* rx, ULONG len)
{
    if (!ctx->SpiBase || len == 0 || len > 256) return FALSE;

    // Wait for controller idle (SPI_STATUS1 bit 0 == 1) + 2us settle
    for (ULONG w = 0; w < 5000; w++) {
        if (RegRead32(ctx->SpiBase, SPI_STATUS1) & 1U) break;
    }
    KeStallExecutionProcessor(2);

    ULONG ticks = SPI_HALF_TICKS - 1;
    ULONG baseCmd = SPI_CMD_TXMSBF | SPI_CMD_RXMSBF | SPI_CMD_FINISH_IE | SPI_CMD_PAUSE_IE;
    ULONG offset = 0;

    // Program baseCmd (including FINISH_IE/PAUSE_IE) BEFORE TX_DATA & clear stale STATUS0
    RegWrite32(ctx->SpiBase, SPI_CMD, baseCmd);
    KeMemoryBarrier();
    (void)RegRead32(ctx->SpiBase, SPI_STATUS0);

    while (offset < len) {
        ULONG chunk = len - offset;
        if (chunk > SPI_FIFO_BYTES) chunk = SPI_FIFO_BYTES;
        BOOLEAN isFirst = (offset == 0);
        BOOLEAN isLast  = (offset + chunk >= len);

        ULONG cmd = baseCmd;
        if (!isLast) cmd |= SPI_CMD_PAUSE_EN;

        RegWrite32(ctx->SpiBase, SPI_CFG1, ((chunk - 1) << 16) | (ticks << 0));

        ULONG words = (chunk + 3) / 4;
        for (ULONG w = 0; w < words; w++) {
            ULONG val = 0;
            for (ULONG b = 0; b < 4; b++) {
                ULONG idx = offset + w * 4 + b;
                UCHAR ch = (tx && idx < len) ? tx[idx] : 0x00;
                val |= ((ULONG)ch << (8 * b));
            }
            RegWrite32(ctx->SpiBase, SPI_TX_DATA, val);
        }

        KeMemoryBarrier();
        if (isFirst) {
            RegWrite32(ctx->SpiBase, SPI_CMD, cmd | SPI_CMD_ACT);
        } else {
            RegWrite32(ctx->SpiBase, SPI_CMD, cmd | SPI_CMD_RESUME);
        }
        KeMemoryBarrier();

        // Expected wire time at 3.25 MHz is ~2.5 us/byte; stall 3us so ACT latches into 26MHz domain
        KeStallExecutionProcessor(3);

        ULONG wantMask = isLast ? SPI_STATUS0_FINISH : (SPI_STATUS0_PAUSE | SPI_STATUS0_FINISH);
        ULONG st0 = 0;
        BOOLEAN done = FALSE;
        for (ULONG spin = 0; spin < 4000; spin++) {
            st0 = RegRead32(ctx->SpiBase, SPI_STATUS0);
            if (st0 & wantMask) {
                done = TRUE;
                break;
            }
            // MT6789 FIFO quirk: STATUS0 occasionally fails to latch even though ACT/RESUME cleared & ST1==1
            if (spin > 40) {
                ULONG curCmd = RegRead32(ctx->SpiBase, SPI_CMD);
                ULONG curSt1 = RegRead32(ctx->SpiBase, SPI_STATUS1);
                if ((curCmd & (SPI_CMD_ACT | SPI_CMD_RESUME)) == 0 && (curSt1 & 1U) != 0) {
                    KeStallExecutionProcessor(chunk * 3 + 5);
                    done = TRUE;
                    break;
                }
            }
            KeStallExecutionProcessor(1);
        }
        if (!done) {
            g_SpiTimeouts++;
            if (g_SpiTimeouts <= 5) {
                DiagPrintf("[TP] SPI timeout #%u len=%u off=%u ST0=0x%X ST1=0x%X CMD=0x%X\r\n",
                    g_SpiTimeouts, len, offset, st0,
                    RegRead32(ctx->SpiBase, SPI_STATUS1), RegRead32(ctx->SpiBase, SPI_CMD));
            }
            MtkSpiResetOnce(ctx);
            return FALSE;
        }

        for (ULONG w = 0; w < words; w++) {
            ULONG val = RegRead32(ctx->SpiBase, SPI_RX_DATA);
            for (ULONG b = 0; b < 4; b++) {
                ULONG idx = offset + w * 4 + b;
                if (rx && idx < len) {
                    rx[idx] = (UCHAR)(val >> (8 * b));
                }
            }
        }

        offset += chunk;
    }

    return TRUE;
}

static BOOLEAN MtkSpiTransfer(PNVT_CONTEXT ctx, const UCHAR* tx, UCHAR* rx, ULONG len)
{
    for (ULONG retry = 0; retry < 4; retry++) {
        if (MtkSpiTransferOnce(ctx, tx, rx, len)) return TRUE;
        KeStallExecutionProcessor(50);
    }
    return FALSE;
}

static NTSTATUS LoadFileToBuffer(const WCHAR* filePath, PUCHAR* outBuf, ULONG* outSize)
{
    *outBuf = NULL;
    *outSize = 0;

    UNICODE_STRING path;
    RtlInitUnicodeString(&path, filePath);
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);

    HANDLE hFile = NULL;
    IO_STATUS_BLOCK iosb;
    NTSTATUS st = ZwCreateFile(&hFile, FILE_GENERIC_READ, &oa, &iosb, NULL,
        FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN,
        FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(st)) {
        DiagPrintf("[TP] Open file failed: 0x%08X\r\n", (ULONG)st);
        return st;
    }

    FILE_STANDARD_INFORMATION fsi;
    st = ZwQueryInformationFile(hFile, &iosb, &fsi, sizeof(fsi), FileStandardInformation);
    if (!NT_SUCCESS(st) || fsi.EndOfFile.QuadPart < 0x10000 || fsi.EndOfFile.QuadPart > 0x200000) {
        ZwClose(hFile);
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    ULONG sz = (ULONG)fsi.EndOfFile.QuadPart;
    PUCHAR buf = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, sz, NVT_POOL_TAG);
    if (!buf) {
        ZwClose(hFile);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    LARGE_INTEGER byteOff;
    byteOff.QuadPart = 0;
    st = ZwReadFile(hFile, NULL, NULL, NULL, &iosb, buf, sz, &byteOff, NULL);
    ZwClose(hFile);

    if (!NT_SUCCESS(st) || iosb.Information < 0x10000) {
        ExFreePoolWithTag(buf, NVT_POOL_TAG);
        return STATUS_UNSUCCESSFUL;
    }

    *outBuf = buf;
    *outSize = (ULONG)iosb.Information;
    return STATUS_SUCCESS;
}

// =========================================================================
// Ilitek ILI7807S SPI Protocol (ICE mode + IRAM upload + AP-mode touch)
// =========================================================================
static BOOLEAN IliIceModeCtrl(PNVT_CONTEXT ctx, BOOLEAN enable)
{
    UCHAR cmd[5] = { ILI_SPI_WRITE, (UCHAR)(enable ? 0x25 : 0x1B), 0x62, 0x10, 0x18 };
    BOOLEAN ok = MtkSpiTransfer(ctx, cmd, NULL, sizeof(cmd));
    PassiveSleepMs(2);
    return ok;
}

static BOOLEAN IliIceRead32(PNVT_CONTEXT ctx, ULONG addr, ULONG* outVal)
{
    UCHAR wr[5] = {
        ILI_SPI_WRITE, 0x25,
        (UCHAR)(addr & 0xFF),
        (UCHAR)((addr >> 8) & 0xFF),
        (UCHAR)((addr >> 16) & 0xFF)
    };
    UCHAR rdTx[5] = { ILI_SPI_READ, 0, 0, 0, 0 };
    UCHAR rdRx[5] = { 0 };

    if (!MtkSpiTransfer(ctx, wr, NULL, sizeof(wr))) return FALSE;
    if (!MtkSpiTransfer(ctx, rdTx, rdRx, sizeof(rdTx))) return FALSE;

    if (outVal) {
        *outVal = ((ULONG)rdRx[1]) |
                  ((ULONG)rdRx[2] << 8) |
                  ((ULONG)rdRx[3] << 16) |
                  ((ULONG)rdRx[4] << 24);
    }
    return TRUE;
}

static BOOLEAN IliIceWrite(PNVT_CONTEXT ctx, ULONG addr, ULONG val, ULONG bytes)
{
    UCHAR wr[9];
    wr[0] = ILI_SPI_WRITE;
    wr[1] = 0x25;
    wr[2] = (UCHAR)(addr & 0xFF);
    wr[3] = (UCHAR)((addr >> 8) & 0xFF);
    wr[4] = (UCHAR)((addr >> 16) & 0xFF);
    for (ULONG i = 0; i < bytes && i < 4; i++) {
        wr[5 + i] = (UCHAR)((val >> (8 * i)) & 0xFF);
    }
    return MtkSpiTransfer(ctx, wr, NULL, 5 + bytes);
}

static BOOLEAN IliWriteIramBlock(PNVT_CONTEXT ctx, const UCHAR* data, ULONG dstAddr, ULONG len)
{
    ULONG off = 0;
    while (off < len) {
        ULONG chunk = len - off;
        if (chunk > 24) chunk = 24; // 5 + 24 = 29 bytes <= 32-byte FIFO (zero PAUSE needed!)
        ULONG cur = dstAddr + off;
        ctx->TxBuf[0] = ILI_SPI_WRITE;
        ctx->TxBuf[1] = 0x25;
        ctx->TxBuf[2] = (UCHAR)(cur & 0xFF);
        ctx->TxBuf[3] = (UCHAR)((cur >> 8) & 0xFF);
        ctx->TxBuf[4] = (UCHAR)((cur >> 16) & 0xFF);
        RtlCopyMemory(&ctx->TxBuf[5], data + off, chunk);
        if (!MtkSpiTransfer(ctx, ctx->TxBuf, NULL, 5 + chunk)) {
            return FALSE;
        }
        off += chunk;
    }
    return TRUE;
}

static BOOLEAN IliFuncCtrl(PNVT_CONTEXT ctx, UCHAR subCmd, UCHAR ctrl)
{
    // Exact ili_spi_wrapper frame for func_ctrl: [0x82, len_hi=0, len_lo=3, 0x01, subCmd, ctrl]
    UCHAR cmd[6] = { ILI_SPI_WRITE, 0x00, 0x03, 0x01, subCmd, ctrl };
    BOOLEAN ok = MtkSpiTransfer(ctx, cmd, NULL, sizeof(cmd));
    PassiveSleepMs(3);
    return ok;
}

static BOOLEAN IliApQuery(PNVT_CONTEXT ctx, UCHAR cmdByte, UCHAR* outPayload, ULONG payloadLen, ULONG* outIntBefore, ULONG* outIntAfter)
{
    UCHAR preCmd[5] = { ILI_SPI_WRITE, 0x00, 0x02, 0xF6, cmdByte };
    UCHAR reqCmd[4] = { ILI_SPI_WRITE, 0x00, 0x01, cmdByte };
    UCHAR rdTx[36]  = { ILI_SPI_READ, 0 };
    UCHAR rdRx[36]  = { 0 };
    if (payloadLen + 3 > sizeof(rdTx)) return FALSE;

    MtkSpiTransfer(ctx, preCmd, NULL, sizeof(preCmd));
    PassiveSleepMs(2);
    MtkSpiTransfer(ctx, reqCmd, NULL, sizeof(reqCmd));
    PassiveSleepMs(5);
    if (outIntBefore) *outIntBefore = PinIn(ctx, GPIO_TS_INT_PIN);
    if (!MtkSpiTransfer(ctx, rdTx, rdRx, payloadLen + 3)) return FALSE;
    KeStallExecutionProcessor(50);
    if (outIntAfter) *outIntAfter = PinIn(ctx, GPIO_TS_INT_PIN);
    if (rdRx[1] != ILI_SPI_ACK) return FALSE;
    RtlCopyMemory(outPayload, &rdRx[3], payloadLen);
    return TRUE;
}

static BOOLEAN IliProbeAndBoot(PNVT_CONTEXT ctx)
{
    ULONG pid = 0, otp = 0, ana = 0;
    IliIceModeCtrl(ctx, TRUE);
    IliIceRead32(ctx, ILI_PID_ADDR, &pid);
    IliIceRead32(ctx, ILI_OTP_ADDR, &otp);
    IliIceRead32(ctx, ILI_ANA_ADDR, &ana);
    DiagPrintf("[ILI] ICE probe: PID=0x%08X OTP=0x%08X ANA=0x%08X\r\n", pid, otp, ana);

    if (pid == 0x00000000U || pid == 0xFFFFFFFFU) {
        IliIceModeCtrl(ctx, FALSE);
        return FALSE;
    }

    PUCHAR fw = NULL;
    ULONG fwSize = 0;
    if (!NT_SUCCESS(LoadFileToBuffer(ILI_FW_PATH, &fw, &fwSize)) || fwSize < 0x1F200) {
        DiagPrintf("[ILI] Failed to load ilitek_iram.bin (sz=0x%X)\r\n", fwSize);
        if (fw) ExFreePoolWithTag(fw, NVT_POOL_TAG);
        IliIceModeCtrl(ctx, FALSE);
        return FALSE;
    }

    // 1. Whole reset without flash (ili_ic_whole_reset: 0x040050 <- 0xA0009878 then 0xA0019878)
    IliIceWrite(ctx, ILI_WHOLE_RST_ADDR, 0xA0009878U, 4);
    IliIceWrite(ctx, ILI_WHOLE_RST_ADDR, 0xA0019878U, 4);
    PassiveSleepMs(20);
    IliIceModeCtrl(ctx, TRUE);

    // 2. Upload AP (0x00000..0x13FFF), DATA (-> 0x20900 per 0xB0!), TUNING (-> 0x20700 per 0xB0!)
    BOOLEAN ok = TRUE;
    if (ok) ok = IliWriteIramBlock(ctx, fw + 0x00000, 0x00000, 0x14000);
    if (ok) ok = IliWriteIramBlock(ctx, fw + 0x1D000, 0x20900, 0x02000);
    if (ok) ok = IliWriteIramBlock(ctx, fw + 0x1F000, 0x20700, 0x00200);
    ExFreePoolWithTag(fw, NVT_POOL_TAG);

    ULONG verify0 = 0, verifyEnd = 0, verifyD = 0, verifyT = 0;
    IliIceRead32(ctx, 0x000000, &verify0);
    IliIceRead32(ctx, 0x013FFC, &verifyEnd);
    IliIceRead32(ctx, 0x020900, &verifyD);
    IliIceRead32(ctx, 0x020700, &verifyT);
    DiagPrintf("[ILI] IRAM ok=%u v[0]=0x%08X v[13FFC]=0x%08X v[20900]=0x%08X v[20700]=0x%08X\r\n",
        ok, verify0, verifyEnd, verifyD, verifyT);

    if (!ok) {
        IliIceModeCtrl(ctx, FALSE);
        return FALSE;
    }

    // 4. Write 0x062084 <- 0x00 + code reset (0x040040 <- 0xAE) & exit ICE mode!
    IliIceWrite(ctx, ILI_BOOT_CFG_ADDR, 0x00, 1);
    IliIceWrite(ctx, ILI_RST_REG_ADDR, 0xAE, 1);
    IliIceModeCtrl(ctx, FALSE);
    PassiveSleepMs(120);

    // 4b. Wake up ILI7807S SPI PLL clock (exact 12-byte dummy packet from ili_spi_wrapper 0x1534C!)
    UCHAR wakeCmd[12] = {
        ILI_SPI_WRITE, 0x00, 0x09,
        0xA3, 0xA3, 0xA3, 0xA3, 0xA3, 0xA3, 0xA3, 0xA3, 0xA3
    };
    MtkSpiTransfer(ctx, wakeCmd, NULL, sizeof(wakeCmd));
    PassiveSleepMs(5);

    // 5. Query FWver (0x21), ProtoVer (0x22), TpInfo (0x20), PanelInfo (0x29) BEFORE func_ctrl (exact Linux order!)
    UCHAR fwVer[10] = { 0 }, protoVer[6] = { 0 }, tpInfo[16] = { 0 }, panelInfo[8] = { 0 };
    BOOLEAN okFw = IliApQuery(ctx, 0x21, fwVer, 9, NULL, NULL);
    BOOLEAN okPr = IliApQuery(ctx, 0x22, protoVer, 4, NULL, NULL);
    BOOLEAN okTp = IliApQuery(ctx, 0x20, tpInfo, 15, NULL, NULL);
    BOOLEAN okPn = IliApQuery(ctx, 0x29, panelInfo, 6, NULL, NULL);

    // 6. Enable sensing (sense=1) & LEVEL-LOW INT9 (int_trigger=1). NEVER send sleep(0) (= SLEEP_IN!)
    IliFuncCtrl(ctx, 0x01, 0x01); // sense = 1 (sensing start)
    IliFuncCtrl(ctx, 0x1B, 0x01); // int_trigger = 1 (LEVEL-LOW held until host reads 0x83!)
    PassiveSleepMs(5);

    // 6b. Verify INT9 level-mode behavior via one quick 0x22 query (should drop 1->0 before read, 0->1 after read)
    ULONG intB = 9, intA = 9;
    UCHAR protoChk[6] = { 0 };
    IliApQuery(ctx, 0x22, protoChk, 4, &intB, &intA);

    ULONG tpMaxX = (ULONG)tpInfo[3] | ((ULONG)tpInfo[4] << 8);
    ULONG tpMaxY = (ULONG)tpInfo[5] | ((ULONG)tpInfo[6] << 8);
    ULONG pnWid  = ((ULONG)panelInfo[1] << 8) | (ULONG)panelInfo[2];
    ULONG pnHei  = ((ULONG)panelInfo[3] << 8) | (ULONG)panelInfo[4];
    UCHAR fmtByte = panelInfo[5];
    ctx->IliHighRes = ((fmtByte & 0x07) == 1);
    ctx->IliPktLen  = ctx->IliHighRes ? ILI_DEMO_HR_PKT_LEN : ILI_DEMO_PKT_LEN;
    if (ctx->IliHighRes) {
        ctx->IliMaxX = (pnWid >= 100 && pnWid <= 32768) ? pnWid : 8640;
        ctx->IliMaxY = (pnHei >= 100 && pnHei <= 32768) ? pnHei : 19680;
    } else {
        ctx->IliMaxX = (tpMaxX >= 100 && tpMaxX <= 32768) ? tpMaxX : 2048;
        ctx->IliMaxY = (tpMaxY >= 100 && tpMaxY <= 32768) ? tpMaxY : 2048;
    }

    DiagPrintf("[ILI] Boot INT9=%u (q22:%u->%u) FW(%u)=%02X.%02X.%02X.%02X Proto(%u)=%02X.%02X.%02X\r\n",
        PinIn(ctx, GPIO_TS_INT_PIN), intB, intA,
        okFw, fwVer[1], fwVer[2], fwVer[3], fwVer[4],
        okPr, protoVer[1], protoVer[2], protoVer[3]);
    DiagPrintf("[ILI] Tp(%u) max=%ux%u xch=%u ych=%u | Pn(%u) %02X%02X x %02X%02X fmt=0x%02X hr=%u pktLen=%u\r\n",
        okTp, tpMaxX, tpMaxY, tpInfo[7], tpInfo[8],
        okPn, panelInfo[1], panelInfo[2], panelInfo[3], panelInfo[4],
        fmtByte, ctx->IliHighRes, ctx->IliPktLen);

    if (!okFw) {
        UCHAR iceNoStop[5] = { ILI_SPI_WRITE, 0x1F, 0x62, 0x10, 0x18 };
        ULONG pc1 = 0, pc2 = 0, latch = 0;
        MtkSpiTransfer(ctx, iceNoStop, NULL, sizeof(iceNoStop));
        PassiveSleepMs(2);
        IliIceRead32(ctx, ILI_PC_ADDR, &pc1);
        PassiveSleepMs(2);
        IliIceRead32(ctx, ILI_PC_ADDR, &pc2);
        IliIceRead32(ctx, ILI_PC_LATCH_ADDR, &latch);
        IliIceModeCtrl(ctx, FALSE);
        DiagPrintf("[ILI] MCU diag (no-stop): PC1=0x%08X PC2=0x%08X LATCH=0x%08X\r\n", pc1, pc2, latch);
    }

    return TRUE;
}

static VOID HighResTimerCallback(_In_ PEX_TIMER Timer, _In_opt_ PVOID Context)
{
    UNREFERENCED_PARAMETER(Timer);
    PNVT_CONTEXT ctx = (PNVT_CONTEXT)Context;
    if (ctx) {
        KeSetEvent(&ctx->TickEvent, IO_NO_INCREMENT, FALSE);
    }
}

static VOID EmitUpReport(PNVT_CONTEXT ctx, const TOUCH_CONTACT* prevContacts, UCHAR prevActiveCount)
{
    if (prevActiveCount == 0) return;
    HID_TOUCH_REPORT report;
    HID_XFER_PACKET xfer;
    RtlZeroMemory(&report, sizeof(report));
    report.ReportId = 1;
    for (UCHAR p = 0; p < prevActiveCount && p < MAX_CONTACTS; p++) {
        report.Contacts[p] = prevContacts[p];
        report.Contacts[p].Flags = 0x02; // Confidence=1, TipSwitch=0
    }
    report.ScanTime = (USHORT)((KeQueryInterruptTime() / 1000ULL) & 0xFFFF);
    report.ContactCount = prevActiveCount;
    xfer.reportBuffer = (PUCHAR)&report;
    xfer.reportBufferLen = sizeof(report);
    xfer.reportId = 1;
    VhfReadReportSubmit(ctx->VhfHandle, &xfer);
}

static VOID RunIlitekPollLoop(PNVT_CONTEXT ctx)
{
    ULONG pktLen = (ctx->IliPktLen >= 43 && ctx->IliPktLen <= 122) ? ctx->IliPktLen : ILI_DEMO_PKT_LEN;
    DiagPrintf("[ILI] Entering 500Hz HighRes + EINT9 Edge-Latch loop (v1.0.0.20 pktLen=%u hr=%u max=%ux%u eint=%u)\r\n",
        pktLen, ctx->IliHighRes, ctx->IliMaxX, ctx->IliMaxY, ctx->EintBase ? 1 : 0);

    // Start true 2ms (500 Hz) high-resolution hardware timer (avoids 15.6ms Windows tick quantization!)
    KeInitializeEvent(&ctx->TickEvent, SynchronizationEvent, FALSE);
    ctx->HighResTimer = ExAllocateTimer(HighResTimerCallback, ctx, EX_TIMER_HIGH_RESOLUTION);
    if (ctx->HighResTimer) {
        ExSetTimer(ctx->HighResTimer, -20000LL, 20000LL, NULL); // 2 ms periodic
    }

    UCHAR rdTx[128];
    UCHAR rdRx[128];
    TOUCH_CONTACT prevContacts[MAX_CONTACTS];
    UCHAR prevActiveCount = 0;
    HID_TOUCH_REPORT report;
    HID_XFER_PACKET xfer;
    ULONG loggedPkts = 0;
    ULONG badAckStreak = 0;
    ULONG badCsumCount = 0;
    ULONG idleIdStreak = 0;
    ULONG pollTicks = 0;
    ULONG eintEdges = 0;
    BOOLEAN eintSeenEver = FALSE;
    ULONGLONG lastSubmitTime = 0;
    ULONGLONG lastTouchPktTime = 0;
    UCHAR lastPktId = 0xFF;

    RtlZeroMemory(rdTx, sizeof(rdTx));
    RtlZeroMemory(prevContacts, sizeof(prevContacts));
    rdTx[0] = ILI_SPI_READ;

    PVOID waitObjs[2] = { &ctx->StopEvent, &ctx->TickEvent };

    while (!ctx->Stopping) {
        if (ctx->HighResTimer) {
            NTSTATUS ws = KeWaitForMultipleObjects(2, waitObjs, WaitAny, Executive, KernelMode, FALSE, NULL, NULL);
            if (ws == STATUS_WAIT_0) break;
        } else {
            LARGE_INTEGER timeout;
            timeout.QuadPart = -20000LL;
            if (KeWaitForSingleObject(&ctx->StopEvent, Executive, KernelMode, FALSE, &timeout) == STATUS_SUCCESS) {
                break;
            }
        }
        pollTicks++;

        // Handle wake from sleep (D0Entry) or automatic hardware/clock/IRAM loss recovery
        if (InterlockedExchange(&ctx->ReinitRequested, 0) != 0 ||
            badAckStreak >= 15 ||
            PinIn(ctx, GPIO_TS_RST_PIN) == 0) {
            DiagPrintf("[ILI] Recovering touch (badAck=%u rst=%u)...\r\n",
                badAckStreak, PinIn(ctx, GPIO_TS_RST_PIN));
            if (prevActiveCount > 0) {
                EmitUpReport(ctx, prevContacts, prevActiveCount);
                prevActiveCount = 0;
                ctx->PrevHadTouch = FALSE;
            }
            MtkInitClocksAndPins(ctx);
            IliProbeAndBoot(ctx);
            pktLen = (ctx->IliPktLen >= 43 && ctx->IliPktLen <= 122) ? ctx->IliPktLen : ILI_DEMO_PKT_LEN;
            badAckStreak = 0;
            idleIdStreak = 0;
            PassiveSleepMs(50);
            continue;
        }

        ULONGLONG now100ns = KeQueryInterruptTime();
        BOOLEAN eintLatched = FALSE;
        if (ctx->EintBase && (RegRead32(ctx->EintBase, EINT_STA) & EINT_TS_BIT) != 0) {
            eintLatched = TRUE;
            RegWrite32(ctx->EintBase, EINT_ACK, EINT_TS_BIT); // clear before SPI read so next edge is never missed
            KeMemoryBarrier();
            eintEdges++;
            eintSeenEver = TRUE;
        }
        BOOLEAN intLow = (PinIn(ctx, GPIO_TS_INT_PIN) == 0);
        // If EINT9 is active: ONLY read SPI on real hardware EINT9 edges (zero stale-buffer polling!)
        // Before first EINT9 edge: poll every 4 ticks = 8.0 ms (true 125 Hz via HighRes timer!)
        BOOLEAN doRead = eintLatched || intLow || (!eintSeenEver && (pollTicks % 4) == 0);

        if (!doRead) {
            // While a finger is held down in EINT mode:
            // - Keep Windows HID touch watchdog alive every 30ms during stationary holds
            // - If NO EINT9 edge arrives for 80ms, check SPI once; if idle/0-fingers -> release!
            if (prevActiveCount > 0) {
                if ((now100ns - lastTouchPktTime) >= 800000ULL) {
                    // 80ms with zero EINT9 edges -> finger lifted! Release cleanly!
                    EmitUpReport(ctx, prevContacts, prevActiveCount);
                    if (loggedPkts < 60) {
                        loggedPkts++;
                        DiagPrintf("[ILI] T#%u t=%u EINT_TO down=%u->0 (no edge 80ms, edges=%u)\r\n",
                            loggedPkts, pollTicks, prevActiveCount, eintEdges);
                    }
                    prevActiveCount = 0;
                    ctx->PrevHadTouch = FALSE;
                } else if ((now100ns - lastSubmitTime) >= 300000ULL) {
                    // 30ms keep-alive while finger held still so Win11 never drops & re-clicks!
                    RtlZeroMemory(&report, sizeof(report));
                    report.ReportId = 1;
                    for (UCHAR p = 0; p < prevActiveCount; p++) {
                        report.Contacts[p] = prevContacts[p];
                    }
                    report.ScanTime = (USHORT)((now100ns / 1000ULL) & 0xFFFF);
                    report.ContactCount = prevActiveCount;
                    xfer.reportBuffer = (PUCHAR)&report;
                    xfer.reportBufferLen = sizeof(report);
                    xfer.reportId = 1;
                    VhfReadReportSubmit(ctx->VhfHandle, &xfer);
                    lastSubmitTime = now100ns;
                }
            }
            continue;
        }

        RtlZeroMemory(rdRx, sizeof(rdRx));
        if (!MtkSpiTransfer(ctx, rdTx, rdRx, pktLen + 3)) {
            badAckStreak++;
            continue;
        }

        UCHAR ack = rdRx[1];
        if (ack != ILI_SPI_ACK) {
            badAckStreak++;
            continue;
        }
        badAckStreak = 0;

        const UCHAR* pkt = &rdRx[3];
        if (pkt[0] == 0xB7) {
            pkt += 3;
        }

        if (pkt[0] != ILI_DEMO_PKT_ID && pkt[0] != ILI_DEMO_HR_PKT_ID) {
            if (loggedPkts < 6 && pkt[0] != lastPktId) {
                loggedPkts++;
                lastPktId = pkt[0];
                DiagPrintf("[ILI] SKIP#%u ack=%02X id=%02X (eint=%u)\r\n", loggedPkts, ack, pkt[0], eintLatched);
            }
            // Idle/non-touch packet (e.g. 0xD3) while finger was down -> finger lifted! Release after 2 idle reads!
            if (prevActiveCount > 0) {
                idleIdStreak++;
                if (idleIdStreak >= 2) {
                    EmitUpReport(ctx, prevContacts, prevActiveCount);
                    if (loggedPkts < 60) {
                        loggedPkts++;
                        DiagPrintf("[ILI] T#%u t=%u IDLE_UP id=%02X down=%u->0\r\n",
                            loggedPkts, pollTicks, pkt[0], prevActiveCount);
                    }
                    prevActiveCount = 0;
                    ctx->PrevHadTouch = FALSE;
                    idleIdStreak = 0;
                }
            }
            continue;
        }
        idleIdStreak = 0;

        // Verify Ilitek 2's-complement checksum (sum(pkt[0..pktLen-1]) & 0xFF == 0)
        UCHAR csum = 0;
        for (ULONG ci = 0; ci < pktLen; ci++) {
            csum = (UCHAR)(csum + pkt[ci]);
        }
        if (csum != 0) {
            badCsumCount++;
            if (badCsumCount <= 6) {
                DiagPrintf("[ILI] Bad csum#%u=0x%02X (%s) hdr=%02X %02X %02X %02X\r\n",
                    badCsumCount, csum, eintLatched ? "EINT" : (intLow ? "INT0" : "POLL"),
                    pkt[0], pkt[1], pkt[2], pkt[3]);
            }
            continue;
        }

        lastTouchPktTime = now100ns;

        // Decode active fingers (immediate release on curCount == 0 — NEVER discard real 0-finger lift-off packets!)
        TOUCH_CONTACT curContacts[MAX_CONTACTS];
        RtlZeroMemory(curContacts, sizeof(curContacts));
        UCHAR curCount = 0;

        BOOLEAN isHr = (pkt[0] == ILI_DEMO_HR_PKT_ID) || ctx->IliHighRes;
        if (isHr) {
            ULONG scaleX = (ctx->IliMaxX > 0) ? ctx->IliMaxX : 8640;
            ULONG scaleY = (ctx->IliMaxY > 0) ? ctx->IliMaxY : 19680;
            for (ULONG i = 0; i < MAX_CONTACTS; i++) {
                ULONG pos = 4 + 5 * i;
                UCHAR xh = pkt[pos], xl = pkt[pos + 1];
                UCHAR yh = pkt[pos + 2], yl = pkt[pos + 3];
                if (xh == 0xFF && xl == 0xFF && yh == 0xFF && yl == 0xFF) continue;

                ULONG rawX = ((ULONG)xh << 8) | xl;
                ULONG rawY = ((ULONG)yh << 8) | yl;
                if (rawX > scaleX + 64 || rawY > scaleY + 64) continue;
                ULONG x = (rawX * HID_LOGICAL_MAX_X) / scaleX;
                ULONG y = (rawY * HID_LOGICAL_MAX_Y) / scaleY;
                if (x > HID_LOGICAL_MAX_X) x = HID_LOGICAL_MAX_X;
                if (y > HID_LOGICAL_MAX_Y) y = HID_LOGICAL_MAX_Y;

                curContacts[curCount].Flags     = 0x03; // TipSwitch=1, Confidence=1
                curContacts[curCount].ContactId = (UCHAR)(i + 1);
                curContacts[curCount].X         = (USHORT)x;
                curContacts[curCount].Y         = (USHORT)y;
                curCount++;
            }
        } else {
            for (ULONG i = 0; i < MAX_CONTACTS; i++) {
                ULONG pos = 1 + 4 * i;
                UCHAR b0 = pkt[pos], b1 = pkt[pos + 1], b2 = pkt[pos + 2];
                if (b0 == 0xFF && b1 == 0xFF && b2 == 0xFF) continue;

                ULONG rawX = (((ULONG)(b0 & 0xF0)) << 4) | b1;
                ULONG rawY = (((ULONG)(b0 & 0x0F)) << 8) | b2;
                ULONG x = (rawX * HID_LOGICAL_MAX_X) / 2048;
                ULONG y = (rawY * HID_LOGICAL_MAX_Y) / 2048;
                if (x > HID_LOGICAL_MAX_X) x = HID_LOGICAL_MAX_X;
                if (y > HID_LOGICAL_MAX_Y) y = HID_LOGICAL_MAX_Y;

                curContacts[curCount].Flags     = 0x03;
                curContacts[curCount].ContactId = (UCHAR)(i + 1);
                curContacts[curCount].X         = (USHORT)x;
                curContacts[curCount].Y         = (USHORT)y;
                curCount++;
            }
        }

        // Build Windows HID parallel touch report (TipSwitch=1 while held, TipSwitch=0 immediately on release!)
        RtlZeroMemory(&report, sizeof(report));
        report.ReportId = 1;
        UCHAR repCount = 0;

        for (UCHAR i = 0; i < curCount && repCount < MAX_CONTACTS; i++) {
            report.Contacts[repCount++] = curContacts[i];
        }
        for (UCHAR p = 0; p < prevActiveCount && repCount < MAX_CONTACTS; p++) {
            BOOLEAN stillDown = FALSE;
            for (UCHAR c = 0; c < curCount; c++) {
                if (curContacts[c].ContactId == prevContacts[p].ContactId) {
                    stillDown = TRUE;
                    break;
                }
            }
            if (!stillDown) {
                TOUCH_CONTACT up = prevContacts[p];
                up.Flags = 0x02; // Confidence=1, TipSwitch=0
                report.Contacts[repCount++] = up;
            }
        }

        if (repCount > 0) {
            report.ScanTime     = (USHORT)((now100ns / 1000ULL) & 0xFFFF);
            report.ContactCount = repCount;

            xfer.reportBuffer    = (PUCHAR)&report;
            xfer.reportBufferLen = sizeof(report);
            xfer.reportId        = 1;
            NTSTATUS vst = VhfReadReportSubmit(ctx->VhfHandle, &xfer);
            lastSubmitTime = now100ns;

            BOOLEAN stateChanged = (curCount != prevActiveCount);
            if ((stateChanged && loggedPkts < 60) || loggedPkts < 10) {
                loggedPkts++;
                DiagPrintf("[ILI] T#%u t=%u %s down=%u->%u rep=%u id0=%u flg=%02X xy=(%u,%u) st=%u e=%u vhf=0x%X\r\n",
                    loggedPkts, pollTicks,
                    eintLatched ? "EINT" : (intLow ? "INT0" : "POLL"),
                    prevActiveCount, curCount, repCount,
                    report.Contacts[0].ContactId, report.Contacts[0].Flags,
                    report.Contacts[0].X, report.Contacts[0].Y,
                    report.ScanTime, eintEdges, (ULONG)vst);
            }
        }

        prevActiveCount = curCount;
        if (curCount > 0) {
            RtlCopyMemory(prevContacts, curContacts, curCount * sizeof(TOUCH_CONTACT));
        }
        ctx->PrevHadTouch = (curCount > 0);
    }

    if (ctx->HighResTimer) {
        ExDeleteTimer(ctx->HighResTimer, TRUE, TRUE, NULL);
        ctx->HighResTimer = NULL;
    }
}

// =========================================================================
// Novatek NT36672E Fallback Protocol
// =========================================================================
static BOOLEAN NvtSpiWrite(PNVT_CONTEXT ctx, UCHAR* buf, ULONG len)
{
    if (len == 0 || len > sizeof(ctx->TxBuf)) return FALSE;
    buf[0] |= 0x80;
    return MtkSpiTransfer(ctx, buf, NULL, len);
}

static BOOLEAN NvtSpiRead(PNVT_CONTEXT ctx, UCHAR* buf, ULONG len)
{
    if (len < 2 || (len + 1) > sizeof(ctx->TxBuf)) return FALSE;
    RtlZeroMemory(ctx->TxBuf, len + 1);
    ctx->TxBuf[0] = buf[0] & 0x7F;
    if (!MtkSpiTransfer(ctx, ctx->TxBuf, ctx->RxBuf, len + 1)) return FALSE;
    RtlCopyMemory(&buf[1], &ctx->RxBuf[2], len - 1);
    return TRUE;
}

static BOOLEAN NvtSetPage(PNVT_CONTEXT ctx, ULONG addr)
{
    UCHAR buf[3] = { 0xFF, (UCHAR)((addr >> 15) & 0xFF), (UCHAR)((addr >> 7) & 0xFF) };
    return NvtSpiWrite(ctx, buf, 3);
}

static BOOLEAN NvtWriteAddr(PNVT_CONTEXT ctx, ULONG addr, UCHAR data)
{
    if (!NvtSetPage(ctx, addr)) return FALSE;
    UCHAR buf[2] = { (UCHAR)(addr & 0x7F), data };
    return NvtSpiWrite(ctx, buf, 2);
}

static VOID NvtSetBldCrcBank(PNVT_CONTEXT ctx, ULONG sramAddrReg, ULONG sramAddr, ULONG lenReg, ULONG lenVal, ULONG crcReg, ULONG crcVal)
{
    UCHAR buf[5];
    NvtSetPage(ctx, sramAddrReg);
    buf[0] = (UCHAR)(sramAddrReg & 0x7F); buf[1] = (UCHAR)sramAddr; buf[2] = (UCHAR)(sramAddr >> 8); buf[3] = (UCHAR)(sramAddr >> 16);
    NvtSpiWrite(ctx, buf, 4);
    buf[0] = (UCHAR)(lenReg & 0x7F); buf[1] = (UCHAR)lenVal; buf[2] = (UCHAR)(lenVal >> 8); buf[3] = (UCHAR)((lenVal >> 16) & 1);
    NvtSpiWrite(ctx, buf, 4);
    buf[0] = (UCHAR)(crcReg & 0x7F); buf[1] = (UCHAR)crcVal; buf[2] = (UCHAR)(crcVal >> 8); buf[3] = (UCHAR)(crcVal >> 16); buf[4] = (UCHAR)(crcVal >> 24);
    NvtSpiWrite(ctx, buf, 5);
}

static BOOLEAN NvtWriteFirmware(PNVT_CONTEXT ctx, const UCHAR* data, ULONG sramAddr, ULONG len)
{
    ULONG off = 0;
    while (off < len) {
        ULONG curAddr = sramAddr + off;
        ULONG pageRem = 128 - (curAddr & 0x7F);
        ULONG chunk = len - off;
        if (chunk > 24) chunk = 24;
        if (chunk > pageRem) chunk = pageRem;
        if (!NvtSetPage(ctx, curAddr)) return FALSE;
        ctx->TxBuf[0] = (UCHAR)((curAddr & 0x7F) | 0x80);
        RtlCopyMemory(&ctx->TxBuf[1], data + off, chunk);
        if (!MtkSpiTransfer(ctx, ctx->TxBuf, NULL, chunk + 1)) return FALSE;
        off += chunk;
    }
    return TRUE;
}

static BOOLEAN NvtProbeAndBoot(PNVT_CONTEXT ctx)
{
    // Re-pulse TP_RESET for clean Novatek start
    PinOut(ctx, GPIO_TS_RST_PIN, 0);
    PassiveSleepMs(10);
    PinOut(ctx, GPIO_TS_RST_PIN, 1);
    PassiveSleepMs(20);

    NvtWriteAddr(ctx, NVT_ENG_RST_ADDR, 0x5A);
    PassiveSleepMs(12);
    NvtWriteAddr(ctx, NVT_SWRST_N8_ADDR, 0x69);
    PassiveSleepMs(5);
    NvtWriteAddr(ctx, NVT_SPI_RD_FAST_ADDR, 0x00);

    UCHAR t[8] = { (UCHAR)(NVT_TRIM_ID_ADDR & 0x7F), 0 };
    NvtSetPage(ctx, NVT_TRIM_ID_ADDR);
    NvtSpiRead(ctx, t, 7);
    DiagPrintf("[NVT] TrimID(3F004) raw=%02X %02X %02X %02X %02X %02X %02X %02X\r\n",
        ctx->RxBuf[0], ctx->RxBuf[1], ctx->RxBuf[2], ctx->RxBuf[3],
        ctx->RxBuf[4], ctx->RxBuf[5], ctx->RxBuf[6], ctx->RxBuf[7]);

    PUCHAR fw = NULL;
    ULONG fwSize = 0;
    if (!NT_SUCCESS(LoadFileToBuffer(NVT_FW_PATH, &fw, &fwSize)) || fwSize < 0x20000) {
        if (fw) ExFreePoolWithTag(fw, NVT_POOL_TAG);
        return FALSE;
    }

    ULONG ilmBinOff   = *(const ULONG*)(fw + 0x00);
    ULONG ilmSramAddr = *(const ULONG*)(fw + 0x04);
    ULONG ilmSize     = *(const ULONG*)(fw + 0x08);
    ULONG dlmBinOff   = *(const ULONG*)(fw + 0x0C);
    ULONG dlmSramAddr = *(const ULONG*)(fw + 0x10);
    ULONG dlmSize     = *(const ULONG*)(fw + 0x14);
    ULONG ilmCrc      = *(const ULONG*)(fw + 0x18);
    ULONG dlmCrc      = *(const ULONG*)(fw + 0x1C);

    NvtSetBldCrcBank(ctx, NVT_ILM_DES_ADDR, ilmSramAddr, NVT_ILM_LEN_ADDR, ilmSize, NVT_ILM_CHECKSUM_ADDR, ilmCrc);
    NvtSetBldCrcBank(ctx, NVT_DLM_DES_ADDR, dlmSramAddr, NVT_DLM_LEN_ADDR, dlmSize, NVT_DLM_CHECKSUM_ADDR, dlmCrc);

    BOOLEAN ok = NvtWriteFirmware(ctx, fw + ilmBinOff, ilmSramAddr, ilmSize + 1) &&
                 NvtWriteFirmware(ctx, fw + dlmBinOff, dlmSramAddr, dlmSize + 1);
    ExFreePoolWithTag(fw, NVT_POOL_TAG);
    if (!ok) return FALSE;

    UCHAR b[2] = { (UCHAR)(NVT_BLD_CRC_EN_ADDR & 0x7F), 0 };
    NvtSetPage(ctx, NVT_BLD_CRC_EN_ADDR);
    NvtSpiRead(ctx, b, 2);
    b[0] = (UCHAR)(NVT_BLD_CRC_EN_ADDR & 0x7F); b[1] |= 0x80;
    NvtSpiWrite(ctx, b, 2);

    UCHAR b1[7] = { 0x60, 0 };
    UCHAR b2[3] = { 0x50, 0xAE, 0x00 };
    NvtSetPage(ctx, NVT_EVENT_BUF_ADDR);
    NvtSpiWrite(ctx, b1, 7);
    NvtSpiWrite(ctx, b2, 3);
    NvtWriteAddr(ctx, NVT_BOOT_RDY_ADDR, 0x01);
    PassiveSleepMs(10);

    NvtSetPage(ctx, NVT_EVENT_BUF_ADDR);
    for (ULONG r = 0; r < 50; r++) {
        UCHAR stBuf[6] = { 0x60, 0 };
        if (NvtSpiRead(ctx, stBuf, 6) && stBuf[1] >= 0xA0 && stBuf[1] <= 0xAF) {
            DiagPrintf("[NVT] FW BOOT OK! state=0x%02X\r\n", stBuf[1]);
            return TRUE;
        }
        PassiveSleepMs(10);
    }
    DiagLog("[NVT] FW boot failed\r\n");
    return FALSE;
}

static VOID RunNovatekPollLoop(PNVT_CONTEXT ctx)
{
    NvtSetPage(ctx, NVT_EVENT_BUF_ADDR);
    UCHAR pkt[68];
    HID_TOUCH_REPORT report;
    HID_XFER_PACKET xfer;

    while (!ctx->Stopping) {
        LARGE_INTEGER timeout;
        timeout.QuadPart = -83333LL;
        if (KeWaitForSingleObject(&ctx->StopEvent, Executive, KernelMode, FALSE, &timeout) == STATUS_SUCCESS) break;

        RtlZeroMemory(pkt, sizeof(pkt));
        pkt[0] = 0x00;
        if (!NvtSpiRead(ctx, pkt, 66)) continue;
        if (pkt[1] == 0xFF && pkt[2] == 0xFF && pkt[3] == 0xFF) continue;

        RtlZeroMemory(&report, sizeof(report));
        report.ReportId = 1;
        UCHAR activeCount = 0;
        for (ULONG i = 0; i < MAX_CONTACTS; i++) {
            ULONG pos = 1 + 6 * i;
            UCHAR id = (UCHAR)(pkt[pos] >> 3);
            UCHAR st = (UCHAR)(pkt[pos] & 0x07);
            if (id == 0 || id > MAX_CONTACTS || (st != 1 && st != 2)) continue;
            ULONG x = ((ULONG)pkt[pos + 1] << 4) | ((pkt[pos + 3] >> 4) & 0x0F);
            ULONG y = ((ULONG)pkt[pos + 2] << 4) | (pkt[pos + 3] & 0x0F);
            if (x > HID_LOGICAL_MAX_X) x = HID_LOGICAL_MAX_X;
            if (y > HID_LOGICAL_MAX_Y) y = HID_LOGICAL_MAX_Y;
            report.Contacts[activeCount].Flags = 0x07;
            report.Contacts[activeCount].ContactId = (UCHAR)(id - 1);
            report.Contacts[activeCount].X = (USHORT)x;
            report.Contacts[activeCount].Y = (USHORT)y;
            activeCount++;
        }
        if (activeCount > 0 || ctx->PrevHadTouch) {
            ctx->ScanTime += 83;
            report.ScanTime = ctx->ScanTime;
            report.ContactCount = activeCount;
            xfer.reportBuffer = (PUCHAR)&report;
            xfer.reportBufferLen = sizeof(report);
            xfer.reportId = 1;
            VhfReadReportSubmit(ctx->VhfHandle, &xfer);
            ctx->PrevHadTouch = (activeCount > 0);
        }
    }
}

static VOID TouchMainThread(_In_ PVOID StartContext)
{
    PNVT_CONTEXT ctx = (PNVT_CONTEXT)StartContext;
    MtkInitClocksAndPins(ctx);

    if (IliProbeAndBoot(ctx)) {
        RunIlitekPollLoop(ctx);
    } else if (NvtProbeAndBoot(ctx)) {
        RunNovatekPollLoop(ctx);
    } else {
        DiagLog("[TP] Neither ILI7807S nor NT36672E booted\r\n");
    }

    PsTerminateSystemThread(STATUS_SUCCESS);
}

// =========================================================================
// VHF & WDF Boilerplate
// =========================================================================
static VOID NvtEvtVhfGetFeature(
    _In_ PVOID VhfClientContext,
    _In_ VHFOPERATIONHANDLE VhfOperationHandle,
    _In_opt_ PVOID VhfOperationContext,
    _In_ PHID_XFER_PACKET HidTransferPacket)
{
    UNREFERENCED_PARAMETER(VhfClientContext);
    UNREFERENCED_PARAMETER(VhfOperationContext);

    NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST;
    if (HidTransferPacket->reportId == 2) {
        if (HidTransferPacket->reportBufferLen >= 2) {
            HidTransferPacket->reportBuffer[0] = 2;
            HidTransferPacket->reportBuffer[1] = MAX_CONTACTS;
            st = STATUS_SUCCESS;
        } else if (HidTransferPacket->reportBufferLen == 1) {
            HidTransferPacket->reportBuffer[0] = MAX_CONTACTS;
            st = STATUS_SUCCESS;
        }
    } else if (HidTransferPacket->reportId == 3) {
        if (HidTransferPacket->reportBufferLen > 0) {
            RtlZeroMemory(HidTransferPacket->reportBuffer, HidTransferPacket->reportBufferLen);
            if (HidTransferPacket->reportBufferLen >= 2) HidTransferPacket->reportBuffer[0] = 3;
            st = STATUS_SUCCESS;
        }
    }
    VhfAsyncOperationComplete(VhfOperationHandle, st);
}

static VOID NvtEvtVhfGetInputReport(
    _In_ PVOID VhfClientContext,
    _In_ VHFOPERATIONHANDLE VhfOperationHandle,
    _In_opt_ PVOID VhfOperationContext,
    _In_ PHID_XFER_PACKET HidTransferPacket)
{
    UNREFERENCED_PARAMETER(VhfClientContext);
    UNREFERENCED_PARAMETER(VhfOperationContext);

    NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST;
    if (HidTransferPacket->reportId == 1 && HidTransferPacket->reportBufferLen >= sizeof(HID_TOUCH_REPORT)) {
        HID_TOUCH_REPORT* rep = (HID_TOUCH_REPORT*)HidTransferPacket->reportBuffer;
        RtlZeroMemory(rep, sizeof(HID_TOUCH_REPORT));
        rep->ReportId = 1;
        st = STATUS_SUCCESS;
    }
    VhfAsyncOperationComplete(VhfOperationHandle, st);
}

static NTSTATUS NvtPrepareHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST ResourcesRaw, _In_ WDFCMRESLIST ResourcesTranslated)
{
    UNREFERENCED_PARAMETER(ResourcesRaw);
    PNVT_CONTEXT ctx = GetNvtContext(Device);
    ctx->Device = Device;
    DiagLog("[TP] PrepareHardware enter (v1.0.0.20 ILI7807S 500Hz HighRes + EINT9 Edge-Latch + instant UP)\r\n");

    ULONG count = WdfCmResourceListGetCount(ResourcesTranslated);
    ULONG memIdx = 0;
    for (ULONG i = 0; i < count; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (desc->Type == CmResourceTypeMemory) {
            PUCHAR va = (PUCHAR)MmMapIoSpaceEx(desc->u.Memory.Start, desc->u.Memory.Length, PAGE_READWRITE | PAGE_NOCACHE);
            if (memIdx == 0)      { ctx->SpiBase   = va; ctx->SpiSize   = desc->u.Memory.Length; }
            else if (memIdx == 1) { ctx->GpioBase  = va; ctx->GpioSize  = desc->u.Memory.Length; }
            else if (memIdx == 2) { ctx->InfraBase = va; ctx->InfraSize = desc->u.Memory.Length; }
            else if (memIdx == 3) { ctx->TopCkBase = va; ctx->TopCkSize = desc->u.Memory.Length; }
            memIdx++;
        }
    }
    if (!ctx->SpiBase || !ctx->GpioBase) return STATUS_INSUFFICIENT_RESOURCES;

    PHYSICAL_ADDRESS eintPa;
    eintPa.QuadPart = PA_MTK_EINT;
    ctx->EintBase = (PUCHAR)MmMapIoSpaceEx(eintPa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);

    VHF_CONFIG vhfCfg;
    VHF_CONFIG_INIT(&vhfCfg, WdfDeviceWdmGetDeviceObject(Device), sizeof(g_TouchReportDescriptor), (PUCHAR)g_TouchReportDescriptor);
    vhfCfg.VendorID  = 0x222A;  // ILITEK
    vhfCfg.ProductID = 0x7807;  // ILI7807S
    vhfCfg.VhfClientContext = ctx;
    vhfCfg.EvtVhfAsyncOperationGetFeature     = NvtEvtVhfGetFeature;
    vhfCfg.EvtVhfAsyncOperationGetInputReport = NvtEvtVhfGetInputReport;

    NTSTATUS st = VhfCreate(&vhfCfg, &ctx->VhfHandle);
    if (!NT_SUCCESS(st)) return st;
    st = VhfStart(ctx->VhfHandle);
    if (!NT_SUCCESS(st)) return st;

    KeInitializeEvent(&ctx->StopEvent, NotificationEvent, FALSE);
    ctx->Stopping = FALSE;
    HANDLE hThread = NULL;
    st = PsCreateSystemThread(&hThread, THREAD_ALL_ACCESS, NULL, NULL, NULL, TouchMainThread, ctx);
    if (NT_SUCCESS(st) && hThread) {
        ObReferenceObjectByHandle(hThread, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID*)&ctx->PollThread, NULL);
        ZwClose(hThread);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS NvtReleaseHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST ResourcesTranslated)
{
    UNREFERENCED_PARAMETER(ResourcesTranslated);
    PNVT_CONTEXT ctx = GetNvtContext(Device);
    ctx->Stopping = TRUE;
    KeSetEvent(&ctx->StopEvent, IO_NO_INCREMENT, FALSE);
    if (ctx->PollThread) {
        KeWaitForSingleObject(ctx->PollThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(ctx->PollThread);
        ctx->PollThread = NULL;
    }
    if (ctx->VhfHandle) { VhfDelete(ctx->VhfHandle, TRUE); ctx->VhfHandle = NULL; }
    if (ctx->SpiBase)   { MmUnmapIoSpace(ctx->SpiBase,   ctx->SpiSize);   ctx->SpiBase   = NULL; }
    if (ctx->GpioBase)  { MmUnmapIoSpace(ctx->GpioBase,  ctx->GpioSize);  ctx->GpioBase  = NULL; }
    if (ctx->InfraBase) { MmUnmapIoSpace(ctx->InfraBase, ctx->InfraSize); ctx->InfraBase = NULL; }
    if (ctx->TopCkBase) { MmUnmapIoSpace(ctx->TopCkBase, ctx->TopCkSize); ctx->TopCkBase = NULL; }
    if (ctx->EintBase)  { MmUnmapIoSpace(ctx->EintBase,  0x1000);         ctx->EintBase  = NULL; }
    return STATUS_SUCCESS;
}

static NTSTATUS NvtD0Entry(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PNVT_CONTEXT ctx = GetNvtContext(Device);
    if (PreviousState != WdfPowerDeviceD3Final) {
        DiagPrintf("[TP] D0Entry wake from state=%u -> requesting touch re-init\r\n", (ULONG)PreviousState);
        InterlockedExchange(&ctx->ReinitRequested, 1);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS NvtEvtDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    UNREFERENCED_PARAMETER(Driver);
    WDF_PNPPOWER_EVENT_CALLBACKS pnpCallbacks;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCallbacks);
    pnpCallbacks.EvtDevicePrepareHardware = NvtPrepareHardware;
    pnpCallbacks.EvtDeviceReleaseHardware = NvtReleaseHardware;
    pnpCallbacks.EvtDeviceD0Entry         = NvtD0Entry;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpCallbacks);

    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, NVT_CONTEXT);
    WDFDEVICE device;
    return WdfDeviceCreate(&DeviceInit, &attrs, &device);
}

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, NvtEvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
