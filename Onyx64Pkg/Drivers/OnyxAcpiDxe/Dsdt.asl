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
                Memory32Fixed (ReadWrite, 0x11252000, 0x00001000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 235, 234, 233 }
            })
        }

        /* MT6631 Connsys Wi-Fi (AXI HIF 0x18000000 1 MiB, Connsys EMI 0xB3000000 4 MiB, Wi-Fi PDMA 0xB4000000 3 MiB, SPI 212 -> GSIV 244) */
        Device (WFI0)
        {
            Name (_HID, "MTK6631")
            Name (_UID, 0)
            Name (_CCA, 0)

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }

            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x18000000, 0x00100000)
                Memory32Fixed (ReadWrite, 0xB3000000, 0x00400000)
                Memory32Fixed (ReadWrite, 0xB4000000, 0x00300000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 244 }
            })
        }

        /* MT6631 Connsys Bluetooth (BTIF PIO 0x1100C000 4 KiB, EL2 STP handoff 0x11253000 4 KiB, SPI 56 -> GSIV 88) */
        Device (BTH0)
        {
            Name (_HID, "MTK6631B")
            Name (_UID, 0)
            Name (_CCA, 0)

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }

            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x1100C000, 0x00001000)
                Memory32Fixed (ReadWrite, 0x11253000, 0x00001000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 88 }
            })
        }

        /* EL2 Virtual Platform EC (0x11251000, trapped by hv_ec.c) */
        OperationRegion (OEC0, SystemMemory, 0x11251000, 0x0100)
        Field (OEC0, DWordAcc, NoLock, Preserve)
        {
            EMAG, 32,   /* 0x00: "ONYX" */
            BSTA, 32,   /* 0x04: ACPI _BST[0] state */
            BRAT, 32,   /* 0x08: ACPI _BST[1] rate (mA) */
            BREM, 32,   /* 0x0C: ACPI _BST[2] remaining (mAh) */
            BVOL, 32,   /* 0x10: ACPI _BST[3] voltage (mV) */
            ACOL, 32,   /* 0x14: ACPI _PSR AC online (0/1) */
            BPCT, 32,   /* 0x18: battery % */
            CINF, 32,   /* 0x1C: CPU MHz / Temp */
            BLLV, 32,   /* 0x20: backlight % (RW) */
            BLRW, 32    /* 0x24: backlight raw 0..1365 */
        }

        /* ACPI AC Adapter (Windows standard CmBatt / AC power source) */
        Device (ACAD)
        {
            Name (_HID, "ACPI0003")
            Name (_UID, 0)

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }

            Method (_PSR, 0, NotSerialized)
            {
                Return (ACOL)
            }
        }

        /* ACPI Control Method Battery (Windows standard CmBatt.sys) */
        Device (BAT0)
        {
            Name (_HID, EisaId ("PNP0C0A"))
            Name (_UID, 0)

            Method (_STA, 0, NotSerialized)
            {
                Return (0x1F)
            }

            Method (_BIF, 0, NotSerialized)
            {
                Return (Package (13)
                {
                    0x00000001,     /* Power Unit: 1 = mAh / mA */
                    4561,           /* Design Capacity (4561 mAh) */
                    4561,           /* Last Full Charge Capacity */
                    0x00000001,     /* Battery Technology: Rechargeable */
                    3850,           /* Design Voltage (3850 mV) */
                    456,            /* Design Capacity of Warning (10%) */
                    228,            /* Design Capacity of Low (5%) */
                    1,              /* Capacity Granularity 1 */
                    1,              /* Capacity Granularity 2 */
                    "ONYX-BAT",     /* Model Number */
                    "0001",         /* Serial Number */
                    "LION",         /* Battery Type */
                    "Amazon"        /* OEM Information */
                })
            }

            Name (PBST, Package (4) { 0, 0, 4561, 3850 })

            Method (_BST, 0, Serialized)
            {
                Store (BSTA, Index (PBST, 0))
                Store (BRAT, Index (PBST, 1))
                Store (BREM, Index (PBST, 2))
                Store (BVOL, Index (PBST, 3))
                Return (PBST)
            }
        }
    }
}
