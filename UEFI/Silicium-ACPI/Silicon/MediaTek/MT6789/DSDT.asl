DefinitionBlock ("DSDT.aml", "DSDT", 2, "MTK   ", "MT6789 ", 3)
{
    Scope (\_SB)
    {
        Device (CPU0)
        {
            Name (_HID, "ACPI0007")
            Name (_UID, 0)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
        }

        Device (CPU1)
        {
            Name (_HID, "ACPI0007")
            Name (_UID, 1)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
        }

        Device (CPU2)
        {
            Name (_HID, "ACPI0007")
            Name (_UID, 2)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
        }

        Device (CPU3)
        {
            Name (_HID, "ACPI0007")
            Name (_UID, 3)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
        }

        Device (CPU4)
        {
            Name (_HID, "ACPI0007")
            Name (_UID, 4)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
        }

        Device (CPU5)
        {
            Name (_HID, "ACPI0007")
            Name (_UID, 5)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
        }

        Device (CPU6)
        {
            Name (_HID, "ACPI0007")
            Name (_UID, 6)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
        }

        Device (CPU7)
        {
            Name (_HID, "ACPI0007")
            Name (_UID, 7)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
        }

        Device (UFS0)
        {
            Name (_HID, "QCOM24A5")
            Name (_UID, 0)
            Name (_CCA, 0)

            Method (_STA, 0, NotSerialized) { Return (0x0F) }

            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x11270000, 0x00003000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, ,, ) { 169 }
            })
        }

        Device (TPL0)
        {
            Name (_HID, "NVT3672")
            Name (_UID, 0)
            Name (_CCA, 0)

            Method (_STA, 0, NotSerialized) { Return (0x0F) }

            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x11010000, 0x00001000) // SPI1
                Memory32Fixed (ReadWrite, 0x10005000, 0x00001000) // GPIO
                Memory32Fixed (ReadWrite, 0x10001000, 0x00001000) // InfraCfgAO
                Memory32Fixed (ReadWrite, 0x10000000, 0x00001000) // TopCkGen
            })
        }

        Device (GPU0)
        {
            Name (_HID, "MTK06789")
            Name (_UID, 0)

            Method (_STA, 0, NotSerialized) { Return (0x0F) }

            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x13000000, 0x00004000) // Mali-G57 MC2
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive)
                {
                    428,    // GPU (SPI 396 + 32)
                    429,    // MMU (SPI 397 + 32)
                    430     // JOB (SPI 398 + 32)
                }
            })
        }

        Device (WIF0)
        {
            Name (_HID, "MTK01800")
            Name (_UID, 0)
            Name (_CCA, 0)

            Method (_STA, 0, NotSerialized) { Return (0x0F) }

            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x18000000, 0x00100000) // ConnSys + Wi-Fi HIF-AXI (1MB, exclusive)
                Memory32Fixed (ReadWrite, 0x1100C000, 0x00001000) // BTIF (exclusive)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive)
                {
                    441,    // Wi-Fi HIF-AXI (SPI 409 + 32)
                    442,    // ConnSys BGF/WMT (SPI 410 + 32)
                    143,    // ConnSys WDT (SPI 111 + 32)
                    443     // ConnSys AUX (SPI 411 + 32)
                }
            })
        }
    }
}
