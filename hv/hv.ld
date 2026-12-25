ENTRY(_image_start)
SECTIONS {
    . = 0x41000000;
    .text : {
        KEEP(*(.text.head))
        *(.text .text.*)
    }
    .rodata : ALIGN(16) {
        *(.rodata .rodata.*)
        . = ALIGN(16);
        _guest_bin_start = .;
        KEEP(*(.guest_bin))
        _guest_bin_end = .;
    }
    .data : ALIGN(16) {
        *(.data .data.*)
    }
    .bss (NOLOAD) : ALIGN(4096) {
        _bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(4096);
        _bss_end = .;
    }
    . = ALIGN(4096);
    _image_end = .;
}
ASSERT(_image_end <= 0x41200000, "hypervisor no longer fits its 2 MiB window")
