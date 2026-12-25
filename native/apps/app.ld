ENTRY(_start)
SECTIONS {
    . = 0;
    .text : { *(.text.entry) *(.text .text.*) *(.rodata .rodata.*) }
    .writable : { *(.data .data.* .bss .bss.* COMMON) }
    ASSERT(DEFINED(_start) && _start == 0, "ABI 1 requires entry at byte zero")
    ASSERT(SIZEOF(.writable) == 0, "ABI 1 writable data belongs on the stack")
    ASSERT(SIZEOF(.text) <= 4096, "ABI 1 image exceeds one page")
}
