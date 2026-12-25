/*
 * Windows RT 8.1 ARM32 ACPI 5.0 DSDT for Amazon Fire HD 8 (2020, onyx / MT8168)
 */
DefinitionBlock ("Dsdt.aml", "DSDT", 2, "ONYX64", "MT8168  ", 0x00000001)
{
    Scope (\_SB)
    {
        /* CPUs 0..3 (_UID = MADT AcpiProcessorUid) */
        Device (CPU0)
        {
            Name (_HID, "ACPI0007")
            Name (_UID, 0)
        }
        Device (CPU1)
        {
            Name (_HID, "ACPI0007")
            Name (_UID, 1)
        }
        Device (CPU2)
        {
            Name (_HID, "ACPI0007")
            Name (_UID, 2)
        }
        Device (CPU3)
        {
            Name (_HID, "ACPI0007")
            Name (_UID, 3)
        }

        /*
         * _HID of both xHCI nodes: the vendor part must be 4 characters long. UCX01000.SYS builds the
         * root hub's hardware IDs as "USB\ROOT_HUB30&VID%s&PID%s&REV%s#..." and puts the terminators
         * at fixed offsets made for 4 + 4 + 4 characters. With "PNP" they land inside the next ID,
         * USB\ROOT_HUB30 matches no driver, and USBHUB3 never starts. USBXHCI binds through _CID.
         */
        /* MT8168 Standard xHCI 1.10 USB Host Controller (0x11200000, 0x1000 only so MTU3/IPPC stay private; SPI 67 -> GSIV 99) */
        Device (XHCI)
        {
            Name (_HID, "ONYX0D10")
            Name (_CID, "PNP0D10")
            Name (_UID, 0)
            Name (_CCA, 0)

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }

            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x11200000, 0x00001000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 99 }
            })
        }

        /* EL2 Virtual xHCI 1.0 with Goodix GT9110 5-finger HID Touch + Mouse fallback (0x11250000, virtual GSIV 250) */
        Device (XHC1)
        {
            Name (_HID, "ONYX0D10")
            Name (_CID, "PNP0D10")
            Name (_UID, 1)
            Name (_CCA, 0)

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }

            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x11250000, 0x00001000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 250 }
            })
        }

        /* EL2 Virtual SDHCI 3.00 backed by microSD MSDC1 (0x11240000, SPI 24 -> GSIV 56; eMMC MSDC0 is hidden) */
        Device (SDH0)
        {
            Name (_HID, "PNP0D40")
            Name (_UID, 1)
            Name (_CCA, 0)

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }

            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x11240000, 0x00001000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 56 }
            })

            Device (SDM0)
            {
                Name (_ADR, 0x00000008)
                Method (_RMV, 0, NotSerialized)
                {
                    Return (0)
                }
            }
        }

        /* Arm Mali-G52 MC1 GPU (0x13040000, 16 KiB; Job SPI 203 -> GSIV 235, MMU SPI 202 -> 234, GPU SPI 201 -> 233) */
        Device (GPU0)
        {
            Name (_HID, "MTK8168")
            Name (_UID, 0)
            Name (_CCA, 0)

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }

            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x13040000, 0x00004000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 235, 234, 233 }
            })
        }
    }
}
